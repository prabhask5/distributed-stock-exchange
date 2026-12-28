#include "dse/gateway/sim/simulator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <map>
#include <numbers>
#include <random>
#include <utility>

namespace dse::gateway::sim {

namespace {

/// Trading days in a year: what turns a year's volatility into a day's.
constexpr double kTradingDays = 252;
/// How much of a symbol's moves its sector shares (a correlation of 0.4 within a sector).
constexpr double kSectorShare = 0.4;
/// News: about once a symbol a trading day, a move of 2 to 8 %.
constexpr double kJumpsADay = 1;
constexpr double kSmallestJump = 0.02;
constexpr double kLargestJump = 0.08;
/// While the market is closed the fair value goes back toward the last close, half the way
/// in this many seconds, so that days connect.
constexpr double kCloseHalfLife = 120;

/// The longest step the model takes at once: a gateway that was busy does not jump.
constexpr double kLongestStep = 5;

/// Of the rate (`Options::rate`), what the noise traders and the momentum traders spend.
constexpr double kNoiseShare = 0.12;
constexpr double kMomentumShare = 0.05;
/// A passive noise order is cancelled after 5 to 60 s, if it is still there.
constexpr double kShortestRest = 5;
constexpr double kLongestRest = 60;
/// Momentum: a move of more than this over the window sends orders after it.
constexpr double kMomentumMove = 0.004;
constexpr std::size_t kMomentumWindow = 30;

/// The contrarian: against a move of more than this over two minutes, and then not in the symbol
/// for a while.
constexpr double kContrarianMove = 0.01;
constexpr std::size_t kContrarianWindow = 120;
constexpr int kContrarianRest = 20;
/// At the crosses: an order this far through the last price, so that it trades at what the cross
/// comes to.
constexpr double kAuctionReach = 0.01;
/// The steady trader: a symbol in this many, for the day, one way; a piece this often.
constexpr double kSteadySymbols = 1.0 / 8;
constexpr double kSteadyBuys = 0.7;
constexpr int kSteadyEvery = 30;
constexpr std::int64_t kSteadyLots = 3;
/// Pairs: two symbols of a sector this far apart over five minutes, for about as many dollars
/// each, and then neither for a while.
constexpr double kPairsApart = 0.015;
constexpr std::size_t kPairsWindow = 300;
constexpr int kPairsRest = 45;
constexpr double kPairsDollars = 40'000;
constexpr double kPricesPerDollar = 10'000;

/// A market maker's inventory, in round lots, at which its quotes lean as far as they go.
constexpr double kInventoryLots = 60;

constexpr std::size_t kMakers = 3;
/// A maker quotes 3, 4 or 5 levels a side.
constexpr std::size_t kMostLevels = 5;

/// A pending order that has heard nothing for this long is taken to be over: a report that
/// never came must not keep a quote from being made again.
constexpr std::int64_t kForgottenAfter = 30 * kNanosecondsPerSecond;

/// Splits a 64-bit stream into numbers that are the same on every platform: the standard
/// library's distributions are not specified bit for bit, and this must be.
class Random {
 public:
  explicit Random(std::uint64_t seed) : engine_(seed) {}

  /// Uniform in [0, 1).
  double uniform() {
    constexpr int kBits = 53;
    return static_cast<double>(engine_() >> (64 - kBits)) * std::ldexp(1.0, -kBits);
  }
  /// Standard normal, by Box and Muller.
  double normal() {
    if (spare_) {
      spare_ = false;
      return saved_;
    }
    const double u = std::max(uniform(), 1e-300);
    const double v = uniform();
    const double radius = std::sqrt(-2 * std::log(u));
    saved_ = radius * std::sin(2 * std::numbers::pi * v);
    spare_ = true;
    return radius * std::cos(2 * std::numbers::pi * v);
  }
  /// True with probability `p`.
  bool chance(double p) { return uniform() < p; }
  /// Uniform in [low, high).
  double between(double low, double high) { return low + ((high - low) * uniform()); }
  /// Round lots from a heavy-tailed (Pareto, 1.5) distribution, 1 to `most`.
  std::int64_t lots(std::int64_t most) {
    const double u = std::max(uniform(), 1e-9);
    return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::pow(u, -1 / 1.5)), 1, most);
  }

 private:
  std::mt19937_64 engine_;
  double saved_ = 0;
  bool spare_ = false;
};

enum class Status : std::uint8_t { none, pending, live, cancelling };

/// One price a maker quotes at.
struct Quote {
  Status status = Status::none;
  std::uint64_t tag = 0;
  Price price = 0;
  std::int64_t quantity = 0;
  std::int64_t sent_at = 0;
};

/// A maker's quotes in one symbol, and what it holds of it.
struct Maker {
  std::array<std::array<Quote, kMostLevels>, 2> quotes{};
  /// Shares bought less shares sold since it began.
  std::int64_t inventory = 0;
  /// Whether it has sent its order for the cross of the call it is in.
  bool crossed = false;
};

/// What an order of a bot is, to know what its events mean.
struct Ref {
  std::size_t symbol = 0;
  Side side = Side::buy;
  /// For a maker's quote: which.
  std::size_t maker = 0;
  std::size_t level = 0;
  bool quote = false;
  /// For a passive noise order: when it is cancelled if it is still there.
  std::int64_t until = 0;
  bool cancelling = false;
};

struct Symbol {
  Listing listing;
  std::size_t sector = 0;
  /// The log of the fair value.
  double log_fair = 0;
  Shown shown;
  /// The last close, toward which the fair value goes while closed.
  double log_close = 0;
  Phase was = Phase::closed;
  std::array<Maker, kMakers> makers{};
  /// The last price each second, newest last, for those who go by what the price did.
  std::deque<Price> recent;
  /// Seconds until the contrarian, and the pairs trader, look at it again.
  int contrarian_rests = 0;
  int pairs_rests = 0;
  /// The order for the cross of the call it is in has been sent.
  bool in_cross = false;
  /// What the steady trader does in it today, once that is settled, and the seconds to its next
  /// piece.
  enum class Steady : std::uint8_t { unsettled, no, buys, sells };
  Steady steady = Steady::unsettled;
  int steady_due = 0;

  /// How much the price has moved over the last `seconds`; 0 while that is not known.
  [[nodiscard]] double moved(std::size_t seconds) const {
    if (recent.size() <= seconds) {
      return 0;
    }
    return (static_cast<double>(recent.back()) /
            static_cast<double>(recent[recent.size() - 1 - seconds])) -
           1;
  }
  double tokens = 0;
  /// Seconds to the noise traders' next order in it.
  double noise_due = 0;
};

[[nodiscard]] std::size_t side_index(Side side) { return side == Side::buy ? 0 : 1; }

[[nodiscard]] bool trading(Phase phase) {
  return phase == Phase::pre_open || phase == Phase::continuous || phase == Phase::closing_call;
}

}  // namespace

const char* bot_name(Bot bot) noexcept {
  switch (bot) {
    case Bot::maker_1:
      return "maker-1";
    case Bot::maker_2:
      return "maker-2";
    case Bot::maker_3:
      return "maker-3";
    case Bot::noise:
      return "noise";
    case Bot::taker:
      return "taker";
    case Bot::momentum:
      return "momentum";
    case Bot::contrarian:
      return "contrarian";
    case Bot::auctions:
      return "auctions";
    case Bot::steady:
      return "steady";
    case Bot::pairs:
      return "pairs";
  }
  return "noise";
}

Price tick_at(const Listing& listing, Price price) {
  Price tick = listing.ticks.empty() ? 100 : listing.ticks.front().second;
  for (const auto& [from, step] : listing.ticks) {
    if (price >= from) {
      tick = step;
    }
  }
  return std::max<Price>(tick, 1);
}

Price on_grid(const Listing& listing, Price price, Side side) {
  const Price tick = tick_at(listing, price);
  const Price down = (price / tick) * tick;
  const Price grid = side == Side::buy || down == price ? down : down + tick;
  return std::max(grid, tick);
}

struct Simulator::State {
  State(std::vector<Listing> listings, Options chosen, Desk& to)
      : options(chosen), desk(&to), random(chosen.seed) {
    std::vector<std::string> sectors;
    for (Listing& listing : listings) {
      Symbol symbol;
      const auto known = std::ranges::find(sectors, listing.sector);
      symbol.sector = static_cast<std::size_t>(known - sectors.begin());
      if (known == sectors.end()) {
        sectors.push_back(listing.sector);
      }
      symbol.log_fair = std::log(static_cast<double>(std::max<Price>(listing.start, 1)));
      symbol.log_close = symbol.log_fair;
      symbol.listing = std::move(listing);
      book.push_back(std::move(symbol));
    }
    sector_shocks.resize(sectors.size());
  }

  Options options;
  Desk* desk;
  Random random;
  std::vector<Symbol> book;
  std::vector<double> sector_shocks;
  std::int64_t last = 0;
  std::int64_t last_second = 0;
  std::array<std::uint64_t, kBots> tags{};
  /// Every order of every bot that is not over, by bot and tag.
  std::map<std::pair<Bot, std::uint64_t>, Ref> open;

  [[nodiscard]] static double fair(const Symbol& symbol) { return std::exp(symbol.log_fair); }

  /// A year's volatility as a fraction of a day's, for a step of `seconds` in a day of the
  /// listing's length.
  [[nodiscard]] static double day_volatility(const Listing& listing) {
    return (listing.volatility / 10'000.0) / std::sqrt(kTradingDays);
  }

  void move(Symbol& symbol, double seconds) {
    const Listing& listing = symbol.listing;
    if (symbol.shown.phase == Phase::closed) {
      const double kept = std::exp(-seconds * std::numbers::ln2 / kCloseHalfLife);
      symbol.log_fair = symbol.log_close + ((symbol.log_fair - symbol.log_close) * kept);
      return;
    }
    const double day = static_cast<double>(std::max<std::int64_t>(listing.day_seconds, 1));
    const double sigma = day_volatility(listing) * std::sqrt(seconds / day);
    const double shock = (std::sqrt(kSectorShare) * sector_shocks[symbol.sector]) +
                         (std::sqrt(1 - kSectorShare) * random.normal());
    symbol.log_fair += (sigma * shock) - (0.5 * sigma * sigma);
    if (random.chance(kJumpsADay * seconds / day)) {
      const double size = random.between(kSmallestJump, kLargestJump);
      symbol.log_fair += std::log(random.chance(0.5) ? 1 + size : 1 - size);
    }
  }

  // --- what the bots send ---------------------------------------------------------------

  std::uint64_t send(Bot bot, const Order& made, Ref ref) {
    Order order = made;
    order.bot = bot;
    order.tag = ++tags.at(static_cast<std::size_t>(bot));
    open.emplace(std::pair{bot, order.tag}, ref);
    desk->place(order);
    return order.tag;
  }

  /// What a bid or an offer may be: on the grid, and inside the bands when they are known.
  [[nodiscard]] static Price fit(const Symbol& symbol, double price, Side side) {
    Price fitted = on_grid(symbol.listing, static_cast<Price>(std::llround(price)), side);
    if (symbol.shown.upper_band > 0 && side == Side::buy) {
      fitted = std::min(fitted, symbol.shown.upper_band);
    }
    if (symbol.shown.lower_band > 0 && side == Side::sell) {
      fitted = std::max(fitted, symbol.shown.lower_band);
    }
    return fitted;
  }

  // --- market makers ----------------------------------------------------------------------

  /// What a maker wants to do about one of its quotes.
  struct Want {
    /// A level that is not there comes first (the nearest first), then one that has drifted
    /// furthest from where it should be, as a share of how far it may drift.
    double urgency = 0;
    std::size_t maker = 0;
    Side side = Side::buy;
    std::size_t level = 0;
    Price price = 0;
  };

  void make(std::size_t index, std::int64_t now) {
    Symbol& symbol = book[index];
    const Listing& listing = symbol.listing;
    // Quotes stand while the symbol trades and nothing is at a band (§ Simulator: pulled during
    // limit states and halts).
    const bool quoting = trading(symbol.shown.phase) && !symbol.shown.limit_state;
    const double fair_value = fair(symbol);
    const auto tick = static_cast<double>(tick_at(listing, static_cast<Price>(fair_value)));
    std::vector<Want> wants;
    std::array<double, kMakers> halves{};
    for (std::size_t m = 0; m < kMakers; ++m) {
      Maker& maker = symbol.makers.at(m);
      const auto bot = static_cast<Bot>(m);
      const std::size_t levels = 3 + m;
      const double lean = std::clamp(static_cast<double>(maker.inventory) /
                                         (kInventoryLots * static_cast<double>(listing.round_lot)),
                                     -1.0, 1.0);
      // Half the spread: wider with volatility, with how much it holds, and for each maker,
      // at least half a tick, which on the grid is two ticks across.
      const double half =
          std::max(0.5 * tick / fair_value, 0.0002 + (0.03 * day_volatility(listing))) *
          (1 + (0.25 * static_cast<double>(m))) * (1 + (0.5 * std::abs(lean)));
      halves.at(m) = half;
      const double step = std::max(tick, 0.5 * half * fair_value);
      // Holding too much, it bids lower and offers lower; short, both higher.
      const double centre = fair_value * (1 - (lean * half));
      for (const Side side : {Side::buy, Side::sell}) {
        for (std::size_t level = 0; level < kMostLevels; ++level) {
          Quote& quote = maker.quotes.at(side_index(side)).at(level);
          if ((quote.status == Status::pending || quote.status == Status::cancelling) &&
              now - quote.sent_at > kForgottenAfter) {
            open.erase({bot, quote.tag});
            quote = Quote{};
          }
          if (!quoting || level >= levels) {
            // Pulled at once, whatever the budget: a quote must not stand where it should not.
            if (quote.status == Status::live) {
              quote.status = Status::cancelling;
              quote.sent_at = now;
              desk->cancel(bot, quote.tag);
            }
            continue;
          }
          const double away = (half * fair_value) + (static_cast<double>(level) * step);
          const Price price = fit(symbol, side == Side::buy ? centre - away : centre + away, side);
          if (quote.status == Status::none) {
            wants.push_back({.urgency = 1000.0 - static_cast<double>(level),
                             .maker = m,
                             .side = side,
                             .level = level,
                             .price = price});
          } else if (quote.status == Status::live) {
            // A deeper level may drift further before it is moved.
            const double allowed =
                std::max(tick, 0.6 * half * fair_value) * static_cast<double>(1 + level);
            const double drift = static_cast<double>(std::abs(quote.price - price)) / allowed;
            if (drift >= 1) {
              wants.push_back(
                  {.urgency = drift, .maker = m, .side = side, .level = level, .price = price});
            }
          }
        }
      }
    }
    std::ranges::stable_sort(wants,
                             [](const Want& a, const Want& b) { return a.urgency > b.urgency; });
    for (const Want& want : wants) {
      Quote& quote = symbol.makers.at(want.maker).quotes.at(side_index(want.side)).at(want.level);
      const auto bot = static_cast<Bot>(want.maker);
      const bool missing = quote.status == Status::none;
      // The best level of each side is placed whatever the budget: the book is two-sided first.
      if (symbol.tokens < 1 && (!missing || want.level != 0)) {
        break;
      }
      symbol.tokens -= 1;
      if (missing) {
        const std::int64_t quantity =
            listing.round_lot * static_cast<std::int64_t>(1 + ((want.level + want.maker) % 4) +
                                                          (random.chance(0.5) ? 1 : 0));
        quote = Quote{
            .status = Status::pending, .price = want.price, .quantity = quantity, .sent_at = now};
        quote.tag = send(bot,
                         {.symbol = index,
                          .side = want.side,
                          .kind = Kind::limit,
                          .stands = Stands::day,
                          .price = want.price,
                          .quantity = quantity},
                         {.symbol = index,
                          .side = want.side,
                          .maker = want.maker,
                          .level = want.level,
                          .quote = true});
      } else {
        quote.status = Status::pending;
        quote.sent_at = now;
        desk->replace(bot, quote.tag, want.price, std::max(quote.quantity, listing.round_lot));
      }
    }
    // The crosses: maker 1 sends one order each way at the open and at the close.
    Maker& first = symbol.makers.front();
    const bool call =
        symbol.shown.phase == Phase::pre_open || symbol.shown.phase == Phase::closing_call;
    if (call && !first.crossed && symbol.tokens >= 2) {
      first.crossed = true;
      const Stands stands =
          symbol.shown.phase == Phase::pre_open ? Stands::at_the_open : Stands::at_the_close;
      const double away = halves.front() * fair_value;
      for (const Side side : {Side::buy, Side::sell}) {
        symbol.tokens -= 1;
        send(Bot::maker_1,
             {.symbol = index,
              .side = side,
              .kind = Kind::limit,
              .stands = stands,
              .price = fit(symbol, side == Side::buy ? fair_value - away : fair_value + away, side),
              .quantity = 2 * listing.round_lot},
             {.symbol = index, .side = side});
      }
    }
    if (!call) {
      first.crossed = false;
    }
  }

  // --- noise traders ------------------------------------------------------------------------

  void noise(std::size_t index, double seconds, std::int64_t now) {
    Symbol& symbol = book[index];
    const Listing& listing = symbol.listing;
    const Shown& shown = symbol.shown;
    // Passive orders that have rested long enough go.
    for (auto& [key, ref] : open) {
      if (key.first == Bot::noise && ref.symbol == index && ref.until != 0 && !ref.cancelling &&
          now >= ref.until) {
        ref.cancelling = true;
        desk->cancel(Bot::noise, key.second);
      }
    }
    if (shown.phase != Phase::continuous && shown.phase != Phase::pre_open) {
      return;
    }
    // Poisson arrivals: the time to the next is exponential, at `kNoiseShare` of the rate.
    const double arrivals = kNoiseShare * options.rate;
    symbol.noise_due -= seconds;
    while (symbol.noise_due <= 0) {
      symbol.noise_due += -std::log(std::max(random.uniform(), 1e-12)) / arrivals;
      const double fair_value = fair(symbol);
      const Price mid = shown.best_bid > 0 && shown.best_ask > 0
                            ? (shown.best_bid + shown.best_ask) / 2
                            : static_cast<Price>(fair_value);
      // A little more often toward where the value is: what makes prices follow it.
      const double tilt = std::clamp(
          (fair_value - static_cast<double>(mid)) / static_cast<double>(mid) * 20, -0.3, 0.3);
      const Side side = random.chance(0.5 + tilt) ? Side::buy : Side::sell;
      const std::int64_t quantity = listing.round_lot * random.lots(50);
      const Price tick = tick_at(listing, mid);
      const double kind = random.uniform();
      if (kind < 0.5 && shown.phase == Phase::continuous) {
        // Marketable: crosses the spread, never beyond the band.
        const Price touch = side == Side::buy ? shown.best_ask : shown.best_bid;
        if (touch == 0) {
          continue;
        }
        const Price price = fit(
            symbol,
            static_cast<double>(side == Side::buy ? touch + (2 * tick) : touch - (2 * tick)), side);
        send(Bot::taker,
             {.symbol = index,
              .side = side,
              .kind = Kind::limit,
              .stands = Stands::ioc,
              .price = price,
              .quantity = quantity},
             {.symbol = index, .side = side});
      } else if (kind < 0.95 || shown.phase != Phase::continuous) {
        // Passive: behind the best by a few ticks, or near the value when there is none.
        const Price best = side == Side::buy ? shown.best_bid : shown.best_ask;
        const double from = best > 0 ? static_cast<double>(best) : fair_value;
        const double behind = static_cast<double>(tick) * std::floor(random.between(0, 8));
        const Price price = fit(symbol, side == Side::buy ? from - behind : from + behind, side);
        send(
            Bot::noise,
            {.symbol = index,
             .side = side,
             .kind = Kind::limit,
             .stands = Stands::day,
             .price = price,
             .quantity = quantity},
            {.symbol = index,
             .side = side,
             .until = now + static_cast<std::int64_t>(random.between(kShortestRest, kLongestRest) *
                                                      static_cast<double>(kNanosecondsPerSecond))});
      } else if (shown.last > 0) {
        // Now and then a stop, a percent away from the last price.
        const double away = 0.01 * static_cast<double>(shown.last);
        const Price stop = fit(symbol,
                               side == Side::buy ? static_cast<double>(shown.last) + away
                                                 : static_cast<double>(shown.last) - away,
                               side == Side::buy ? Side::sell : Side::buy);
        send(
            Bot::noise,
            {.symbol = index,
             .side = side,
             .kind = Kind::stop,
             .stands = Stands::day,
             .stop = stop,
             .quantity = quantity},
            {.symbol = index,
             .side = side,
             .until = now + static_cast<std::int64_t>(random.between(kShortestRest, kLongestRest) *
                                                      static_cast<double>(kNanosecondsPerSecond))});
      }
    }
  }

  // --- momentum traders ---------------------------------------------------------------------

  /// The last price, once a second.
  static void remember(Symbol& symbol) {
    if (symbol.shown.last > 0) {
      symbol.recent.push_back(symbol.shown.last);
      if (symbol.recent.size() > kPairsWindow + 1) {
        symbol.recent.pop_front();
      }
    }
  }

  /// An order that trades at once or not at all, a few ticks through the best price.
  void take(Bot bot, std::size_t index, Side side, std::int64_t lots) {
    const Symbol& symbol = book[index];
    const Price touch = side == Side::buy ? symbol.shown.best_ask : symbol.shown.best_bid;
    if (touch == 0) {
      return;
    }
    const Price through = 2 * tick_at(symbol.listing, touch);
    send(bot,
         {.symbol = index,
          .side = side,
          .kind = Kind::limit,
          .stands = Stands::ioc,
          .price =
              fit(symbol,
                  static_cast<double>(side == Side::buy ? touch + through : touch - through), side),
          .quantity = symbol.listing.round_lot * lots},
         {.symbol = index, .side = side});
  }

  /// Once a second: a symbol that moved more than `kMomentumMove` over the window draws
  /// orders the same way, so news spreads and bands are sometimes reached.
  void momentum(std::size_t index) {
    Symbol& symbol = book[index];
    const Shown& shown = symbol.shown;
    if (shown.phase != Phase::continuous || symbol.recent.size() < kMomentumWindow) {
      return;
    }
    const double moved = symbol.moved(kMomentumWindow - 1);
    if (std::abs(moved) < kMomentumMove ||
        !random.chance(std::min(1.0, kMomentumShare * options.rate))) {
      return;
    }
    const Side side = moved > 0 ? Side::buy : Side::sell;
    const Price touch = side == Side::buy ? shown.best_ask : shown.best_bid;
    if (touch == 0) {
      return;
    }
    const Price tick = tick_at(symbol.listing, touch);
    const Price price =
        fit(symbol,
            static_cast<double>(side == Side::buy ? touch + (3 * tick) : touch - (3 * tick)), side);
    send(Bot::momentum,
         {.symbol = index,
          .side = side,
          .kind = Kind::limit,
          .stands = Stands::ioc,
          .price = price,
          .quantity = symbol.listing.round_lot * random.lots(20) * 2},
         {.symbol = index, .side = side});
  }

  // --- the others who go by what the prices do ------------------------------------------------

  /// Once a second: against a move that has gone far, and then not again for a while.
  void contrarian(std::size_t index) {
    Symbol& symbol = book[index];
    if (symbol.contrarian_rests > 0) {
      --symbol.contrarian_rests;
      return;
    }
    const double moved = symbol.moved(kContrarianWindow);
    if (symbol.shown.phase == Phase::continuous && std::abs(moved) > kContrarianMove) {
      symbol.contrarian_rests = kContrarianRest;
      take(Bot::contrarian, index, moved > 0 ? Side::sell : Side::buy, 2 * random.lots(20));
    }
  }

  /// One order in each symbol for each cross.
  void auctions(std::size_t index) {
    Symbol& symbol = book[index];
    const Shown& shown = symbol.shown;
    if (shown.phase != Phase::pre_open && shown.phase != Phase::closing_call) {
      symbol.in_cross = false;
      return;
    }
    if (symbol.in_cross || shown.last == 0) {
      return;
    }
    symbol.in_cross = true;
    const Side side = random.chance(0.5) ? Side::buy : Side::sell;
    const double reach = side == Side::buy ? 1 + kAuctionReach : 1 - kAuctionReach;
    send(Bot::auctions,
         {.symbol = index,
          .side = side,
          .kind = Kind::limit,
          .stands = shown.phase == Phase::pre_open ? Stands::at_the_open : Stands::at_the_close,
          .price = fit(symbol, static_cast<double>(shown.last) * reach, side),
          .quantity = symbol.listing.round_lot * (4 + random.lots(30))},
         {.symbol = index, .side = side});
  }

  /// A few symbols a day, a small piece at a time.
  void steady(std::size_t index) {
    Symbol& symbol = book[index];
    using Steady = Symbol::Steady;
    if (symbol.shown.phase == Phase::closed) {
      symbol.steady = Steady::unsettled;
      return;
    }
    if (symbol.shown.phase != Phase::continuous) {
      return;
    }
    if (symbol.steady == Steady::unsettled) {
      symbol.steady = !random.chance(kSteadySymbols) ? Steady::no
                      : random.chance(kSteadyBuys)   ? Steady::buys
                                                     : Steady::sells;
      symbol.steady_due = kSteadyEvery;
    }
    if (symbol.steady == Steady::no || --symbol.steady_due > 0) {
      return;
    }
    symbol.steady_due = kSteadyEvery;
    take(Bot::steady, index, symbol.steady == Steady::buys ? Side::buy : Side::sell, kSteadyLots);
  }

  /// In each sector: the symbol that did best over the window is sold and the one that did worst
  /// bought, when they have come far enough apart.
  void pairs() {
    struct Ends {
      std::size_t best = 0;
      std::size_t worst = 0;
      double most = 0;
      double least = 0;
      std::size_t symbols = 0;
    };
    std::vector<Ends> sectors(sector_shocks.size());
    for (std::size_t index = 0; index < book.size(); ++index) {
      Symbol& symbol = book[index];
      if (symbol.pairs_rests > 0) {
        --symbol.pairs_rests;
        continue;
      }
      if (symbol.shown.phase != Phase::continuous || symbol.recent.size() <= kPairsWindow) {
        continue;
      }
      const double moved = symbol.moved(kPairsWindow);
      Ends& ends = sectors[symbol.sector];
      if (ends.symbols == 0 || moved > ends.most) {
        ends.most = moved;
        ends.best = index;
      }
      if (ends.symbols == 0 || moved < ends.least) {
        ends.least = moved;
        ends.worst = index;
      }
      ++ends.symbols;
    }
    for (const Ends& ends : sectors) {
      if (ends.symbols < 2 || ends.most - ends.least < kPairsApart) {
        continue;
      }
      for (const std::size_t index : {ends.best, ends.worst}) {
        Symbol& symbol = book[index];
        symbol.pairs_rests = kPairsRest;
        const double lot = static_cast<double>(symbol.shown.last) / kPricesPerDollar *
                           static_cast<double>(symbol.listing.round_lot);
        take(Bot::pairs, index, index == ends.best ? Side::sell : Side::buy,
             std::clamp<std::int64_t>(static_cast<std::int64_t>(kPairsDollars / lot), 1, 50));
      }
    }
  }
};

Simulator::Simulator(std::vector<Listing> listings, Options options, Desk& desk)
    : state_(std::make_unique<State>(std::move(listings), options, desk)) {}

Simulator::~Simulator() = default;

void Simulator::tick(std::int64_t now) {
  State& s = *state_;
  if (s.last == 0) {
    s.last = now;
    s.last_second = now;
    return;
  }
  const double seconds =
      std::clamp(static_cast<double>(now - s.last) / static_cast<double>(kNanosecondsPerSecond),
                 0.0, kLongestStep);
  if (seconds <= 0) {
    return;
  }
  s.last = now;
  for (double& shock : s.sector_shocks) {
    shock = s.random.normal();
  }
  const bool second = now - s.last_second >= kNanosecondsPerSecond;
  if (second) {
    s.last_second = now;
  }
  for (std::size_t index = 0; index < s.book.size(); ++index) {
    Symbol& symbol = s.book[index];
    s.move(symbol, seconds);
    symbol.tokens = std::min(symbol.tokens + (s.options.rate * seconds), 2 * s.options.rate);
    s.make(index, now);
    s.noise(index, seconds, now);
    if (second) {
      State::remember(symbol);
      s.momentum(index);
      s.contrarian(index);
      s.auctions(index);
      s.steady(index);
    }
  }
  if (second) {
    s.pairs();
  }
}

void Simulator::state(std::size_t index, const Shown& shown) {
  Symbol& symbol = state_->book.at(index);
  if (shown.phase == Phase::closed && symbol.was != Phase::closed) {
    // The day is over: what it closed at is where the value goes back to overnight.
    const Price close = shown.last > 0 ? shown.last : static_cast<Price>(State::fair(symbol));
    symbol.log_close = std::log(static_cast<double>(std::max<Price>(close, 1)));
    symbol.recent.clear();
  }
  symbol.was = shown.phase;
  symbol.shown = shown;
}

void Simulator::event(const Event& event) {
  State& s = *state_;
  const auto found = s.open.find({event.bot, event.tag});
  if (found == s.open.end()) {
    return;
  }
  const Ref ref = found->second;
  Quote* quote = nullptr;
  Maker* maker = nullptr;
  if (ref.quote) {
    maker = &s.book.at(ref.symbol).makers.at(ref.maker);
    quote = &maker->quotes.at(side_index(ref.side)).at(ref.level);
    if (quote->tag != event.tag) {
      quote = nullptr;
    }
  }
  switch (event.what) {
    case Event::What::open:
      if (quote != nullptr && quote->status != Status::cancelling) {
        quote->status = Status::live;
        quote->price = event.price;
        quote->quantity = event.quantity;
      }
      break;
    case Event::What::fill:
      if (maker != nullptr) {
        maker->inventory += ref.side == Side::buy ? event.quantity : -event.quantity;
      }
      if (quote != nullptr) {
        quote->quantity = std::max<std::int64_t>(0, quote->quantity - event.quantity);
      }
      break;
    case Event::What::done:
      if (quote != nullptr) {
        *quote = Quote{};
      }
      s.open.erase(found);
      break;
  }
}

std::size_t Simulator::symbols() const noexcept { return state_->book.size(); }

const Listing& Simulator::listing(std::size_t index) const {
  return state_->book.at(index).listing;
}

Price Simulator::fair(std::size_t index) const {
  return static_cast<Price>(std::llround(State::fair(state_->book.at(index))));
}

std::size_t Simulator::working() const noexcept { return state_->open.size(); }

}  // namespace dse::gateway::sim
