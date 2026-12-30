#include "dse/gateway/sim/simulator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <map>
#include <optional>
#include <queue>
#include <utility>

#include "dse/gateway/sim/minds.hpp"
#include "dse/gateway/sim/random.hpp"
#include "dse/world/weather.hpp"

namespace dse::gateway::sim {

namespace {

/// Trading days in a year: what turns a year's volatility into a day's.
constexpr double kTradingDays = 252;
/// The lengths below that are of a day are of one this long.
constexpr double kUsualDay = 23'400;

/// Trades a second in a symbol of ordinary size, for each message a second of the rate
/// (`Options::rate`); and how many messages the makers have for each of them.
constexpr double kTradesOfRate = 0.044;
constexpr double kQuotesPerTrade = 22;
/// A company goes on as the square root of what it is worth: a hundred times larger, ten times
/// more trades. The fund is as busy as the largest.
constexpr double kSizeOfActivity = 0.5;
constexpr double kLeastActivity = 0.12;

/// What a trade says. The makers move what they believe of a price by this much of a day's move
/// for each order that takes from them, less what they expected of who bought and sold lately: so
/// a day of ordinary trading comes to a day's move, and a price does not follow its own past.
constexpr double kLearnt = 0.95;
constexpr double kUsualLots = 2.6;
constexpr double kFlowHalfLife = 25;
constexpr double kExpected = 0.75;
/// While a headline is new and everybody takes from the same side, an order says far more.
constexpr double kLearntOfNews = 0.04;
constexpr double kLoudest = 25;
constexpr double kAlertHalfLife = 30;
constexpr double kSidedHalfLife = 6;
/// Of what is learnt of a company, the others of its industry learn this part, and all companies
/// what is learnt of the fund.
constexpr double kNeighbours = 0.22;

/// The day goes in waves: how much more goes on just after the open and just before the close than
/// in the middle of the day, and after a headline.
constexpr double kQuietMiddle = 0.65;
constexpr double kOpeningRush = 2.6;
constexpr double kClosingRush = 2.0;
constexpr double kNewsRush = 4;
constexpr double kRushHalfLife = 40;
/// And in fits: activity comes and goes over minutes and over hours, in a company and in all.
constexpr double kFitsShort = 0.55;
constexpr double kFitsLong = 0.4;
constexpr double kFitsAll = 0.35;
constexpr double kFitsShortHalfLife = 240;
constexpr double kFitsLongHalfLife = 2'400;
constexpr double kFitsAllHalfLife = 900;
/// Everybody together leans to buying or to selling for some minutes.
constexpr double kLeanHalfLife = 200;
constexpr double kLeanSize = 0.10;

/// An exchange that takes longer than this to answer a quote has more than it can do: the traders
/// of that symbol slow down by half each second, to this at least, until it answers sooner than
/// the lesser time, and come back by so much a second.
constexpr std::int64_t kTooSlow = kNanosecondsPerSecond;
constexpr std::int64_t kQuickAgain = kNanosecondsPerSecond / 2;
constexpr double kSlowestPace = 0.05;
constexpr double kPaceBack = 0.03;
/// The orders `noise` has waiting at most: an account may have 500 open.
constexpr std::size_t kMostWaiting = 450;

/// The longest step the model takes at once: a gateway that was busy does not jump.
constexpr double kLongestStep = 5;

/// Of a symbol's trades, what those who trade on impulse start; and how many orders wait for each.
constexpr double kImpulseShare = 0.42;
constexpr double kPatientShare = 0.3;
/// A passive order of theirs is cancelled after 5 to 60 s, if it is still there.
constexpr double kShortestRest = 5;
constexpr double kLongestRest = 60;
/// Momentum: a move over the window of more than this much of an ordinary day's.
constexpr double kMomentumMove = 0.16;
constexpr std::size_t kMomentumWindow = 30;

/// The contrarian: against a move over two minutes of more than this much of an ordinary day's,
/// and then not in the symbol for a while.
constexpr double kContrarianMove = 0.35;
constexpr std::size_t kContrarianWindow = 120;
constexpr int kContrarianRest = 20;
/// At the crosses: an order this far through the last price, so that it trades at what the cross
/// comes to.
constexpr double kAuctionReach = 0.01;
/// Pairs: two symbols of a sector this far apart over five minutes, for about as many dollars
/// each, and then neither for a while.
constexpr double kPairsApart = 0.015;
constexpr std::size_t kPairsWindow = 300;
constexpr int kPairsRest = 45;
constexpr double kPairsDollars = 20'000;
constexpr double kPricesPerDollar = 10'000;

/// The fund and what it holds: apart by more than this, somebody sells the dear one and buys the
/// cheap one.
constexpr double kFundApart = 0.0004;

/// A market maker's inventory, in seconds of the symbol's trading, at which its quotes lean as far
/// as they go.
constexpr double kInventorySeconds = 90;
/// Half of what a maker leaves between its bid and its offer, as a part of an ordinary day's move.
constexpr double kHalfSpread = 0.0045;

/// A lead market maker's bid and offer may be this far apart, as a part of the price.
constexpr double kDutyWidth = 0.04;

constexpr std::int64_t kQuotedLots = 3;
constexpr std::size_t kMakers = 3;
/// A maker quotes 4, 5 or 6 levels a side.
constexpr std::size_t kFewestLevels = 4;
constexpr std::size_t kMostLevels = 6;

/// A pending order that has heard nothing for this long is taken to be over: a report that
/// never came must not keep a quote from being made again.
constexpr std::int64_t kForgottenAfter = 30 * kNanosecondsPerSecond;

/// A race is told once what became of everybody's order is known.
constexpr std::int64_t kRaceSettles = kNanosecondsPerSecond;

enum class Status : std::uint8_t { none, pending, live, cancelling };

/// One price a maker quotes at.
struct Quote {
  Status status = Status::none;
  std::uint64_t tag = 0;
  Price price = 0;
  std::int64_t quantity = 0;
  std::int64_t sent_at = 0;
  /// It left the queue: not again before this.
  std::int64_t not_before = 0;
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
  /// It stays in the book until somebody takes it: what trades with it says something.
  bool rests = false;
  /// For a passive noise order: when it is cancelled if it is still there.
  std::int64_t until = 0;
  bool cancelling = false;
};

/// Something that goes back to nothing by half in `half_life` seconds and is pushed from it, with
/// a usual size of 1.
struct Drift {
  double value = 0;
  void go(double seconds, double half_life, double push) {
    const double kept = std::exp2(-seconds / half_life);
    value = (value * kept) + (std::sqrt(1 - (kept * kept)) * push);
  }
};

struct Symbol {
  Listing listing;
  std::size_t sector = 0;
  /// How much goes on in it beside the others, 1 on average; an ordinary day's move; how much it
  /// moves with the whole market; and trades a second on an ordinary moment.
  double size = 1;
  double sigma = 0.02;
  double beta = 1;
  double usual = 1;
  /// Of what its industry is worth, its part.
  double part = 1;
  /// The logarithm of what the makers take the price to be.
  double believed = 0;
  bool begun = false;
  Shown shown;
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

  /// Round lots that were bought, less those that were sold, by those who took since the last step.
  double taken = 0;
  /// What the makers expect of who takes, in orders of the usual size a second.
  double flow = 0;
  /// How one-sided the last trades were, from -1 to 1.
  double sided = 0;
  /// A headline is new.
  double alert = 0;
  /// How large the last headline sounded, against what the price moves on an ordinary day.
  double loud = 1;
  double stirred = 0;
  /// Seconds of trading that its lead maker has had, and of those with both its quotes near the
  /// price, and with one at the best; and how far apart they were.
  double watched = 0;
  double present = 0;
  double at_best = 0;
  double apart = 0;
  Drift fits_short;
  Drift fits_long;
  std::int64_t raced_at = 0;

  /// How much the price has moved over the last `seconds`; 0 while that is not known.
  [[nodiscard]] double moved(std::size_t seconds) const {
    if (recent.size() <= seconds) {
      return 0;
    }
    return (static_cast<double>(recent.back()) /
            static_cast<double>(recent[recent.size() - 1 - seconds])) -
           1;
  }
  /// Seconds of continuous trading so far today.
  double traded_for = 0;
  double tokens = 0;
  double spare = 0;
  /// How much of what they would do the traders do, for the exchange to keep up; and the longest
  /// that a quote has waited for its answer since that was last looked at.
  double pace = 1;
  std::int64_t longest_wait = 0;

  void keep_pace() {
    if (longest_wait > kTooSlow) {
      pace = std::max(kSlowestPace, pace / 2);
    } else if (longest_wait < kQuickAgain) {
      pace = std::min(1.0, pace + kPaceBack);
    }
    longest_wait = 0;
  }
  /// Seconds to the noise traders' next orders in it.
  double impulse_due = 0;
  double patient_due = 0;
};

[[nodiscard]] std::size_t side_index(Side side) { return side == Side::buy ? 0 : 1; }
[[nodiscard]] double way_of(Side side) { return side == Side::buy ? 1 : -1; }

[[nodiscard]] bool trading(Phase phase) {
  return phase == Phase::pre_open || phase == Phase::continuous || phase == Phase::closing_call;
}

/// What a bot sends, and when it would arrive.
struct Message {
  enum class What : std::uint8_t { place, replace, cancel };
  std::int64_t at = 0;
  std::uint64_t number = 0;
  What what = What::place;
  Order order;
};
struct Later {
  bool operator()(const Message& a, const Message& b) const {
    return std::pair{a.at, a.number} > std::pair{b.at, b.number};
  }
};

/// A race that is not over, with whose message each runner's is.
struct Running {
  Race race;
  std::vector<std::uint64_t> tags;
  /// Of a quote that its maker wanted to pull: how much of it was taken first.
  std::vector<std::int64_t> taken;
};

}  // namespace

std::string bot_name(Bot bot) {
  const auto index = static_cast<std::size_t>(bot);
  return is_small(bot) ? small_bot(index - kFirms.size()) : std::string{kFirms.at(index).bot};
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
      : options(chosen),
        desk(&to),
        random(chosen.seed),
        minds(listings.size(), chosen.seed, chosen.rate) {
    std::vector<std::string> sectors;
    for (Listing& listing : listings) {
      Symbol symbol;
      const auto known = std::ranges::find(sectors, listing.sector);
      symbol.sector = static_cast<std::size_t>(known - sectors.begin());
      if (known == sectors.end()) {
        sectors.push_back(listing.sector);
      }
      symbol.believed = std::log(static_cast<double>(std::max<Price>(listing.start, 1)));
      symbol.log_close = symbol.believed;
      symbol.sigma = std::max(1.0, static_cast<double>(listing.volatility)) / 10'000.0 /
                     std::sqrt(kTradingDays);
      symbol.listing = std::move(listing);
      symbol.fits_short.value = random.normal();
      symbol.fits_long.value = random.normal();
      book.push_back(std::move(symbol));
    }
    sectors_known = sectors.size();
    weigh();
    for (std::size_t index = 0; index < book.size(); ++index) {
      minds.begin(index, book[index].listing.start, book[index].sigma);
    }
    seen.resize(book.size());
  }

  /// How large each is beside the others: what goes on in it, and how it moves with them.
  void weigh() {
    std::vector<double> in_sector(sectors_known, 0);
    double all = 0;
    double most = 0;
    for (Symbol& symbol : book) {
      const double worth = symbol.listing.fund ? 0 : worth_of(symbol);
      in_sector[symbol.sector] += worth;
      symbol.size = worth > 0 ? std::pow(worth, kSizeOfActivity) : 0;
      most = std::max(most, symbol.size);
    }
    for (Symbol& symbol : book) {
      // Nothing is known of what some are worth: as large as any.
      symbol.size = most <= 0 ? 1 : symbol.listing.fund ? most : symbol.size;
      all += symbol.size;
    }
    const auto count = static_cast<double>(book.size());
    for (Symbol& symbol : book) {
      symbol.size = std::max(kLeastActivity, symbol.size * count / all);
      symbol.usual = std::max(0.01, kTradesOfRate * options.rate * symbol.size);
      symbol.part = in_sector[symbol.sector] > 0 ? worth_of(symbol) / in_sector[symbol.sector] : 0;
      // The nervous ones move more with the whole market, and none twice as much.
      symbol.beta = symbol.listing.fund ? 1 : std::clamp(0.45 + (symbol.sigma * 24), 0.6, 1.8);
    }
  }
  [[nodiscard]] static double worth_of(const Symbol& symbol) {
    return static_cast<double>(symbol.listing.shares) * std::exp(symbol.believed) / 1e10;
  }

  Options options;
  Desk* desk;
  Random random;
  Minds minds;
  std::vector<Seen> seen;
  std::vector<Symbol> book;
  std::size_t sectors_known = 0;
  std::size_t waiting = 0;
  std::int64_t last = 0;
  std::int64_t last_second = 0;
  std::array<std::uint64_t, kBots> tags{};
  /// Every order of every bot that is not over, by bot and tag.
  std::map<std::pair<Bot, std::uint64_t>, Ref> open;
  std::priority_queue<Message, std::vector<Message>, Later> under_way;
  std::uint64_t numbered = 0;
  std::vector<Running> races;

  std::optional<std::int64_t> trading_day;
  world::Weather weather;
  /// While the market breaks, from 0 to 1; and after it, how much it has come back from.
  double breaking = 0;
  Drift lean;
  Drift fits_all;
  std::int64_t fund_rests = 0;

  // --- what the bots send ---------------------------------------------------------------

  /// When a message that a bot sends now arrives: each is as far away as it is, and no two of its
  /// messages take the same time.
  std::int64_t arrives(Bot bot, std::int64_t now) {
    return now + static_cast<std::int64_t>(static_cast<double>(distance(bot)) *
                                           std::exp(0.3 * random.normal()));
  }
  std::int64_t post(Message message, std::size_t index, std::int64_t now) {
    const std::int64_t at = arrives(message.order.bot, now);
    // Each company has a moment of its own in a step, so that what is done in one is not sent all
    // at once. Among the messages about a company nothing changes.
    message.at = at + (options.spread * static_cast<std::int64_t>(index) /
                       static_cast<std::int64_t>(std::max<std::size_t>(book.size(), 1)));
    message.number = ++numbered;
    under_way.push(message);
    return at;
  }
  /// What has arrived by `until` goes out, in that order.
  void deliver(std::int64_t until) {
    while (!under_way.empty() && under_way.top().at <= until) {
      const Message message = under_way.top();
      under_way.pop();
      const Order& order = message.order;
      switch (message.what) {
        case Message::What::place:
          desk->place(order);
          break;
        case Message::What::replace:
          if (open.contains({order.bot, order.tag})) {
            desk->replace(order.bot, order.tag, order.price, order.quantity);
          }
          break;
        case Message::What::cancel:
          if (open.contains({order.bot, order.tag})) {
            desk->cancel(order.bot, order.tag);
          }
          break;
      }
    }
  }

  std::uint64_t send(Bot bot, const Order& made, Ref ref) {
    Order order = made;
    order.bot = bot;
    order.borrow = !is_small(bot);
    order.tag = ++tags.at(static_cast<std::size_t>(bot));
    open.emplace(std::pair{bot, order.tag}, ref);
    sent_at = post({.what = Message::What::place, .order = order}, order.symbol, last);
    return order.tag;
  }
  void change(Bot bot, std::uint64_t tag, Price price, std::int64_t quantity) {
    sent_at = post({.what = Message::What::replace,
                    .order = {.bot = bot, .tag = tag, .price = price, .quantity = quantity}},
                   symbol_of(bot, tag), last);
  }
  void pull(Bot bot, std::uint64_t tag) {
    sent_at = post({.what = Message::What::cancel, .order = {.bot = bot, .tag = tag}},
                   symbol_of(bot, tag), last);
  }
  [[nodiscard]] std::size_t symbol_of(Bot bot, std::uint64_t tag) const {
    const auto known = open.find({bot, tag});
    return known == open.end() ? 0 : known->second.symbol;
  }
  /// When the last message sent arrives.
  std::int64_t sent_at = 0;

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

  // --- how much goes on ----------------------------------------------------------------------

  /// How much more goes on now than on an ordinary moment.
  [[nodiscard]] double busy(const Symbol& symbol) const {
    const double day = static_cast<double>(std::max<std::int64_t>(symbol.listing.day_seconds, 1));
    const double gone = std::clamp(symbol.traded_for / day, 0.0, 1.0);
    const double wave = kQuietMiddle + (kOpeningRush * std::exp(-gone * 20)) +
                        (kClosingRush * std::exp(-(1 - gone) * 14));
    const double fits = (kFitsShort * symbol.fits_short.value) +
                        (kFitsLong * symbol.fits_long.value) + (kFitsAll * fits_all.value);
    constexpr double kUsualFits =
        0.5 * ((kFitsShort * kFitsShort) + (kFitsLong * kFitsLong) + (kFitsAll * kFitsAll));
    return symbol.pace * std::min(12.0, (weather.nerves * wave * std::exp(fits - kUsualFits)) +
                                            (kNewsRush * symbol.stirred) + (2 * breaking));
  }

  /// The day's length against the usual one: what takes minutes of a long day takes seconds of a
  /// short one.
  [[nodiscard]] static double scale(const Symbol& symbol) {
    return static_cast<double>(std::max<std::int64_t>(symbol.listing.day_seconds, 1)) / kUsualDay;
  }

  void go_on(double seconds) {
    const double shorter = book.empty() ? 1 : scale(book.front());
    fits_all.go(seconds, kFitsAllHalfLife * shorter, random.normal());
    lean.go(seconds, kLeanHalfLife * shorter, random.normal());
    breaking = 0;
    double gone = 0;
    for (Symbol& symbol : book) {
      const double by = scale(symbol);
      symbol.fits_short.go(seconds, kFitsShortHalfLife * by, random.normal());
      symbol.fits_long.go(seconds, kFitsLongHalfLife * by, random.normal());
      symbol.stirred *= std::exp2(-seconds / kRushHalfLife);
      symbol.alert *= std::exp2(-seconds / kAlertHalfLife);
      if (symbol.shown.phase == Phase::continuous) {
        symbol.traded_for += seconds;
      } else if (symbol.shown.phase == Phase::closed) {
        symbol.traded_for = 0;
      }
      gone = std::max(gone, symbol.traded_for / static_cast<double>(std::max<std::int64_t>(
                                                    symbol.listing.day_seconds, 1)));
    }
    if (weather.breaks_at > 0) {
      constexpr double kLasts = 0.05;
      const double into = (gone - weather.breaks_at) / kLasts;
      breaking = into > 0 && into < 1 ? std::sin(into * 3.14159265) : 0;
    }
    minds.panic(breaking);
  }

  // --- what the makers learn ------------------------------------------------------------------

  /// What was taken since the last step, by whomever: the makers move with it.
  void learn(double seconds) {
    std::vector<double> neighbours(sectors_known, 0);
    double everybody = 0;
    for (Symbol& symbol : book) {
      const double expected = symbol.flow * seconds;
      const double lots = std::exchange(symbol.taken, 0);
      const double said =
          lots == 0 ? 0 : std::copysign(std::sqrt(std::abs(lots) / kUsualLots), lots);
      symbol.flow += (1 - std::exp2(-seconds / kFlowHalfLife)) * ((said / seconds) - symbol.flow);
      const double one_way = std::exp2(-(std::abs(said) + (seconds * 0.2)) / kSidedHalfLife);
      symbol.sided =
          (symbol.sided * one_way) + ((said == 0 ? 0 : std::copysign(1.0, said)) * (1 - one_way));
      if (symbol.shown.phase != Phase::continuous || !symbol.begun) {
        continue;
      }
      const double day = static_cast<double>(std::max<std::int64_t>(symbol.listing.day_seconds, 1));
      const double of_a_trade = kLearnt * symbol.sigma * std::sqrt(std::max(weather.nerves, 0.5)) /
                                std::sqrt(day * symbol.usual);
      const double of_news = kLearntOfNews * symbol.loud * symbol.sigma * symbol.alert *
                             symbol.sided * symbol.sided * (said * symbol.sided > 0 ? 1 : 0);
      const double step = ((of_a_trade * (said - (kExpected * expected))) + (of_news * said));
      if (symbol.listing.fund) {
        everybody += step;
      } else {
        symbol.believed += step;
        neighbours[symbol.sector] += kNeighbours * step * symbol.part;
      }
    }
    for (Symbol& symbol : book) {
      if (!symbol.listing.fund) {
        symbol.believed += neighbours[symbol.sector] + (symbol.beta * everybody);
      }
    }
    value_the_fund();
  }

  /// The fund is worth what it holds: a hundred dollars when the index is 1,000.
  void value_the_fund() {
    double worth = 0;
    double base = 0;
    for (const Symbol& symbol : book) {
      if (!symbol.listing.fund && symbol.listing.base > 0) {
        worth += static_cast<double>(symbol.listing.shares) * std::exp(symbol.believed);
        base +=
            static_cast<double>(symbol.listing.shares) * static_cast<double>(symbol.listing.base);
      }
    }
    constexpr double kHundredDollars = 1'000'000;
    for (Symbol& symbol : book) {
      if (symbol.listing.fund && base > 0) {
        symbol.believed = std::log(kHundredDollars * worth / base);
      }
    }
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

  [[nodiscard]] std::int64_t quoted(const Symbol& symbol, std::size_t level) {
    // More in a large company, more behind the best price, less when frightened.
    const double much = static_cast<double>(kQuotedLots) * std::sqrt(symbol.size) *
                        (0.6 + (0.5 * static_cast<double>(level))) * random.between(0.5, 1.5) /
                        (1 + (2 * symbol.alert) + breaking);
    return symbol.listing.round_lot * std::max<std::int64_t>(1, std::llround(much));
  }

  void make(std::size_t index, std::int64_t now) {
    Symbol& symbol = book[index];
    const Listing& listing = symbol.listing;
    // Quotes stand while the symbol trades and nothing is at a band (§ Simulator: pulled during
    // limit states and halts).
    const bool quoting = symbol.begun && trading(symbol.shown.phase) && !symbol.shown.limit_state;
    const double value = std::exp(symbol.believed);
    const auto tick = static_cast<double>(tick_at(listing, static_cast<Price>(value)));
    std::vector<Want> wants;
    double nearest = 0;
    // Wider for a small company, on a nervous day, while a headline is new and while everybody
    // takes from one side.
    const double fear = (1 + (6 * symbol.alert) + (4 * breaking) +
                         (1.5 * std::max(0.0, std::abs(symbol.sided) - 0.6))) *
                        std::sqrt(std::max(weather.nerves, 0.6));
    const double usual = kHalfSpread * symbol.sigma * fear / std::pow(symbol.size, 0.35);
    for (std::size_t m = 0; m < kMakers; ++m) {
      Maker& maker = symbol.makers.at(m);
      const auto bot = static_cast<Bot>(m);
      const std::size_t levels = kFewestLevels + m;
      const double full =
          kInventorySeconds * symbol.usual * kUsualLots * static_cast<double>(listing.round_lot);
      const double tilt = std::clamp(static_cast<double>(maker.inventory) / full, -1.0, 1.0);
      const double half =
          std::max(0.05 * tick / value, usual * (1 + (0.3 * static_cast<double>(m)))) *
          (1 + (0.5 * std::abs(tilt)));
      if (m == 0) {
        nearest = half;
      }
      const double step = std::max(tick, 0.6 * half * value);
      // Holding too much, it bids lower and offers lower; short, both higher.
      const double centre = value * (1 - (tilt * std::max(half, 0.6 * tick / value)));
      for (const Side side : {Side::buy, Side::sell}) {
        for (std::size_t level = 0; level < kMostLevels; ++level) {
          Quote& quote = maker.quotes.at(side_index(side)).at(level);
          if (quote.status == Status::pending || quote.status == Status::cancelling) {
            symbol.longest_wait = std::max(symbol.longest_wait, now - quote.sent_at);
            if (now - quote.sent_at > kForgottenAfter) {
              open.erase({bot, quote.tag});
              quote = Quote{};
            }
          }
          if (!quoting || level >= levels) {
            // Pulled at once, whatever the budget: a quote must not stand where it should not.
            if (quote.status == Status::live) {
              quote.status = Status::cancelling;
              quote.sent_at = now;
              pull(bot, quote.tag);
            }
            continue;
          }
          const auto deep = static_cast<double>(level);
          const double away = (half * value) + (deep * step * (1 + (0.25 * deep)));
          const Price price = fit(symbol, side == Side::buy ? centre - away : centre + away, side);
          if (quote.status == Status::none) {
            if (now >= quote.not_before) {
              wants.push_back({.urgency = 1000.0 - deep,
                               .maker = m,
                               .side = side,
                               .level = level,
                               .price = price});
            }
          } else if (quote.status == Status::live) {
            // It keeps its place in the queue while the price is about right; a deeper level may
            // drift further before it is moved.
            const double allowed = std::max(tick, 0.7 * half * value) * (1 + (0.7 * deep));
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
      const bool missing =
          symbol.makers.at(want.maker).quotes.at(side_index(want.side)).at(want.level).status ==
          Status::none;
      // The best level of each side is placed whatever the budget: the book is two-sided first.
      if (symbol.tokens < 1 && (!missing || want.level != 0)) {
        break;
      }
      symbol.tokens -= 1;
      quote_at(index, want, now);
    }
    fidget(index, now);
    cross(index, nearest);
  }

  /// Puts a quote where it should be: a new one, or the one that is there.
  void quote_at(std::size_t index, const Want& want, std::int64_t now) {
    Symbol& symbol = book[index];
    Quote& quote = symbol.makers.at(want.maker).quotes.at(side_index(want.side)).at(want.level);
    const auto bot = static_cast<Bot>(want.maker);
    const std::int64_t quantity = quoted(symbol, want.level);
    if (quote.status == Status::none) {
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
                        .quote = true,
                        .rests = true});
      return;
    }
    quote.status = Status::pending;
    quote.sent_at = now;
    change(bot, quote.tag, want.price, quantity);
  }

  /// What the makers do between moves of the price: a little more or less at a price, and out of
  /// the queue where what stands with them has gone and the price is about to follow.
  void fidget(std::size_t index, std::int64_t now) {
    Symbol& symbol = book[index];
    const Shown& shown = symbol.shown;
    if (shown.phase != Phase::continuous || shown.limit_state) {
      return;
    }
    while (symbol.spare >= 1 && symbol.tokens >= 1) {
      symbol.spare -= 1;
      const auto m = static_cast<std::size_t>(random.uniform() * static_cast<double>(kMakers));
      const Side side = random.chance(0.5) ? Side::buy : Side::sell;
      // Mostly at the best prices.
      const double u = random.uniform();
      const auto level = static_cast<std::size_t>(u * u * static_cast<double>(kFewestLevels + m));
      Quote& quote = symbol.makers.at(m).quotes.at(side_index(side)).at(level);
      if (quote.status != Status::live) {
        continue;
      }
      symbol.tokens -= 1;
      const auto bot = static_cast<Bot>(m);
      const std::int64_t mine = side == Side::buy ? shown.bid_size : shown.ask_size;
      const std::int64_t theirs = side == Side::buy ? shown.ask_size : shown.bid_size;
      const Price best = side == Side::buy ? shown.best_bid : shown.best_ask;
      // The lead maker stays: it has to.
      if (m != lead_of(index) && quote.price == best && mine * 4 < theirs) {
        quote.status = Status::cancelling;
        quote.sent_at = now;
        quote.not_before =
            now + static_cast<std::int64_t>(random.between(0.2, 1.5) *
                                            static_cast<double>(kNanosecondsPerSecond));
        pull(bot, quote.tag);
        continue;
      }
      // Fewer shares keep the place in the queue, more lose it.
      const std::int64_t quantity = quoted(symbol, level);
      if (quantity == quote.quantity) {
        continue;
      }
      quote.status = Status::pending;
      quote.sent_at = now;
      change(bot, quote.tag, quote.price, quantity);
    }
  }

  /// The crosses: maker 1 sends one order each way at the open and at the close.
  void cross(std::size_t index, double half) {
    Symbol& symbol = book[index];
    Maker& first = symbol.makers.front();
    const bool call =
        symbol.shown.phase == Phase::pre_open || symbol.shown.phase == Phase::closing_call;
    if (!call) {
      first.crossed = false;
      return;
    }
    if (first.crossed || symbol.tokens < 2 || !symbol.begun) {
      return;
    }
    first.crossed = true;
    const Stands stands =
        symbol.shown.phase == Phase::pre_open ? Stands::at_the_open : Stands::at_the_close;
    const double value = std::exp(symbol.believed);
    for (const Side side : {Side::buy, Side::sell}) {
      symbol.tokens -= 1;
      send(Bot::maker_1,
           {.symbol = index,
            .side = side,
            .kind = Kind::limit,
            .stands = stands,
            .price = fit(symbol, value * (1 - (way_of(side) * half)), side),
            .quantity = 2 * symbol.listing.round_lot *
                        std::max<std::int64_t>(1, std::llround(symbol.size * 4))},
           {.symbol = index, .side = side});
    }
  }

  /// Each company has one of the makers as its lead: which quotes in it almost always, and near the
  /// price, whatever happens.
  [[nodiscard]] static std::size_t lead_of(std::size_t index) { return index % kMakers; }

  /// Once a second: whether the lead maker does what it has to.
  void watch_the_lead(std::size_t index) {
    Symbol& symbol = book[index];
    const Shown& shown = symbol.shown;
    if (shown.phase == Phase::closed) {
      symbol.watched = symbol.present = symbol.at_best = symbol.apart = 0;
    }
    if (shown.phase != Phase::continuous || shown.limit_state || shown.last <= 0) {
      return;
    }
    std::array<Price, 2> nearest{0, 0};
    for (const Side side : {Side::buy, Side::sell}) {
      Price& best = nearest.at(side_index(side));
      for (const Quote& quote : symbol.makers.at(lead_of(index)).quotes.at(side_index(side))) {
        const bool stands =
            (quote.status == Status::live || quote.status == Status::pending) && quote.price > 0;
        if (stands &&
            (best == 0 || (side == Side::buy ? quote.price > best : quote.price < best))) {
          best = quote.price;
        }
      }
    }
    const auto [bid, ask] = nearest;
    if (bid != 0 && ask != 0 && ask <= bid) {
      return;  // on its way to another price: one side is there and the other is not yet
    }
    symbol.watched += 1;
    const auto last_price = static_cast<double>(shown.last);
    if (bid == 0 || ask == 0 || static_cast<double>(ask - bid) > kDutyWidth * last_price) {
      return;
    }
    symbol.present += 1;
    symbol.apart += static_cast<double>(ask - bid) / last_price;
    // Of both sides, half each.
    symbol.at_best += (bid >= shown.best_bid ? 0.5 : 0) + (ask <= shown.best_ask ? 0.5 : 0);
  }

  // --- races ----------------------------------------------------------------------------------

  /// An offer below what everybody can see it is worth, or a bid above it: whoever is quick runs
  /// for it, and whoever it is runs to pull it.
  void race(std::size_t index, std::int64_t now) {
    Symbol& symbol = book[index];
    const Shown& shown = symbol.shown;
    if (shown.phase != Phase::continuous || shown.limit_state || shown.best_bid == 0 ||
        shown.best_ask == 0 || now - symbol.raced_at < 6 * kNanosecondsPerSecond) {
      return;
    }
    const double value = std::exp(symbol.believed);
    const double worth_it = 0.3 * static_cast<double>(tick_at(symbol.listing, shown.best_ask));
    Side side = Side::buy;
    if (value > static_cast<double>(shown.best_ask) + worth_it) {
      side = Side::buy;
    } else if (value < static_cast<double>(shown.best_bid) - worth_it) {
      side = Side::sell;
    } else {
      return;
    }
    const Price price = side == Side::buy ? shown.best_ask : shown.best_bid;
    Running running{.race = {.symbol = index, .at = now, .side = side, .price = price},
                    .tags = {},
                    .taken = {}};
    const auto runs = [&](Bot bot, bool pulls, std::uint64_t tag) {
      running.race.runners.push_back({.bot = bot, .pulls = pulls, .nanoseconds = sent_at - now});
      running.tags.push_back(tag);
      running.taken.push_back(0);
    };
    // Those whose quote it is. It is moved here, and not a second time by `make`.
    const Side quoted_side = side == Side::buy ? Side::sell : Side::buy;
    for (std::size_t m = 0; m < kMakers; ++m) {
      for (std::size_t level = 0; level < kMostLevels; ++level) {
        Quote& quote = symbol.makers.at(m).quotes.at(side_index(quoted_side)).at(level);
        if (quote.status != Status::live || quote.price != price) {
          continue;
        }
        quote.status = Status::cancelling;
        quote.sent_at = now;
        symbol.tokens -= 1;
        pull(static_cast<Bot>(m), quote.tag);
        runs(static_cast<Bot>(m), true, quote.tag);
        break;
      }
    }
    if (running.race.runners.empty()) {
      return;  // it is a person's, or a slow trader's: nobody hurries to pull it
    }
    symbol.raced_at = now;
    for (const auto& [bot, often] :
         {std::pair{Bot::high_speed, 0.8}, std::pair{Bot::machine, 0.45},
          std::pair{Bot::news, 0.35}, std::pair{Bot::pairs, 0.3}, std::pair{Bot::momentum, 0.2}}) {
      if (!random.chance(often)) {
        continue;
      }
      const std::uint64_t tag =
          send(bot,
               {.symbol = index,
                .side = side,
                .kind = Kind::limit,
                .stands = Stands::ioc,
                .price = price,
                .quantity = symbol.listing.round_lot *
                            std::max<std::int64_t>(
                                1, std::llround(std::sqrt(symbol.size) * random.between(1, 4))),
                .why = Why::impulse},
               {.symbol = index, .side = side});
      runs(bot, false, tag);
    }
    if (running.race.runners.size() > 1) {
      races.push_back(std::move(running));
    }
  }

  /// What became of an order that is in a race.
  void in_race(Bot bot, std::uint64_t tag, std::int64_t filled) {
    for (Running& running : races) {
      for (std::size_t i = 0; i < running.tags.size(); ++i) {
        if (running.tags[i] == tag && running.race.runners[i].bot == bot) {
          running.taken[i] += filled;
        }
      }
    }
  }
  void settle(std::int64_t now) {
    std::erase_if(races, [&](Running& running) {
      if (now - running.race.at < kRaceSettles) {
        return false;
      }
      for (std::size_t i = 0; i < running.tags.size(); ++i) {
        Race::Runner& runner = running.race.runners[i];
        runner.quantity = running.taken[i];
        runner.won = runner.pulls ? running.taken[i] == 0 : running.taken[i] > 0;
      }
      std::ranges::stable_sort(running.race.runners, {}, &Race::Runner::nanoseconds);
      desk->raced(running.race);
      return true;
    });
  }

  /// The fund at one price and what it holds at another: whoever sees it first sells the dear one
  /// and buys the cheap one.
  void fund_against_members(std::int64_t now) {
    if (now < fund_rests) {
      return;
    }
    double worth = 0;
    double base = 0;
    std::size_t fund = book.size();
    for (std::size_t i = 0; i < book.size(); ++i) {
      const Symbol& symbol = book[i];
      if (symbol.shown.phase != Phase::continuous || symbol.shown.best_bid == 0 ||
          symbol.shown.best_ask == 0) {
        return;
      }
      if (symbol.listing.fund) {
        fund = i;
      } else if (symbol.listing.base > 0) {
        const auto shares = static_cast<double>(symbol.listing.shares);
        worth += shares * static_cast<double>(symbol.shown.best_bid + symbol.shown.best_ask) / 2;
        base += shares * static_cast<double>(symbol.listing.base);
      }
    }
    if (fund == book.size() || base <= 0) {
      return;
    }
    const Shown& shown = book[fund].shown;
    constexpr double kHundredDollars = 1'000'000;
    const double held = kHundredDollars * worth / base;
    const double dear = (static_cast<double>(shown.best_bid) / held) - 1;
    const double cheap = 1 - (static_cast<double>(shown.best_ask) / held);
    if (std::max(dear, cheap) < kFundApart) {
      return;
    }
    fund_rests = now + (kNanosecondsPerSecond / 2);
    const Side side = dear > cheap ? Side::sell : Side::buy;
    take(Bot::high_speed, fund, side, 1 + random.lots(4), Why::pair);
    for (int leg = 0; leg < 3; ++leg) {
      std::size_t most = fund;
      double best = 0;
      for (std::size_t i = 0; i < book.size(); ++i) {
        const double drawn = i == fund ? 0 : book[i].size * random.uniform();
        if (drawn > best) {
          best = drawn;
          most = i;
        }
      }
      if (most != fund) {
        take(Bot::high_speed, most, side == Side::buy ? Side::sell : Side::buy, 1, Why::pair);
      }
    }
  }

  // --- noise traders ------------------------------------------------------------------------

  /// Passive orders that have rested long enough go.
  void let_go(std::int64_t now) {
    waiting = 0;
    for (auto& [key, ref] : open) {
      if (key.first != Bot::noise) {
        continue;
      }
      ++waiting;
      if (ref.until != 0 && !ref.cancelling && now >= ref.until) {
        ref.cancelling = true;
        pull(Bot::noise, key.second);
      }
    }
  }

  /// Which way somebody goes who has no reason of its own: with everybody else, a little.
  [[nodiscard]] double buys(const Symbol& symbol) const {
    const double together = (kLeanSize * lean.value) + (0.05 * weather.lean) - (0.42 * breaking);
    const double chased = 0.06 * std::tanh(symbol.moved(kMomentumWindow) / (0.2 * symbol.sigma));
    return std::clamp(0.5 + (symbol.listing.fund ? 1.6 * together : 0.35 * together) + chased, 0.04,
                      0.96);
  }

  void noise(std::size_t index, double seconds, std::int64_t now) {
    Symbol& symbol = book[index];
    const Shown& shown = symbol.shown;
    if (!symbol.begun || (shown.phase != Phase::continuous && shown.phase != Phase::pre_open)) {
      return;
    }
    // Poisson arrivals: the time to the next is exponential.
    const double arrivals = symbol.usual * busy(symbol);
    const auto next = [&](double share) {
      return -std::log(std::max(random.uniform(), 1e-12)) / std::max(arrivals * share, 1e-6);
    };
    if (shown.phase == Phase::continuous) {
      symbol.impulse_due -= seconds;
      while (symbol.impulse_due <= 0) {
        symbol.impulse_due += next(kImpulseShare);
        take(Bot::taker, index, random.chance(buys(symbol)) ? Side::buy : Side::sell,
             random.lots(40), Why::impulse);
      }
    }
    symbol.patient_due -= seconds;
    while (symbol.patient_due <= 0) {
      symbol.patient_due += next(kPatientShare);
      if (waiting < kMostWaiting) {
        ++waiting;
        wait_for_it(index, now);
      }
    }
  }

  /// An order that waits for somebody: at the best price or a few ticks behind it, now and then a
  /// stop.
  void wait_for_it(std::size_t index, std::int64_t now) {
    Symbol& symbol = book[index];
    const Shown& shown = symbol.shown;
    const double value = std::exp(symbol.believed);
    const Side side = random.chance(buys(symbol)) ? Side::buy : Side::sell;
    const std::int64_t quantity = symbol.listing.round_lot * random.lots(50);
    const Price tick = tick_at(symbol.listing, static_cast<Price>(value));
    const std::int64_t until =
        now + static_cast<std::int64_t>(random.between(kShortestRest, kLongestRest) *
                                        static_cast<double>(kNanosecondsPerSecond));
    if (random.chance(0.08) && shown.last > 0 && shown.phase == Phase::continuous) {
      // A stop, a part of a day's move from the last price.
      const double away = 0.4 * symbol.sigma * static_cast<double>(shown.last);
      const Price stop = fit(symbol, static_cast<double>(shown.last) + (way_of(side) * away),
                             side == Side::buy ? Side::sell : Side::buy);
      send(Bot::noise,
           {.symbol = index,
            .side = side,
            .kind = Kind::stop,
            .stands = Stands::day,
            .stop = stop,
            .quantity = quantity,
            .why = Why::impulse},
           {.symbol = index, .side = side, .until = until});
      return;
    }
    const Price best = side == Side::buy ? shown.best_bid : shown.best_ask;
    const double from = best > 0 ? static_cast<double>(best) : value;
    const double u = random.uniform();
    const double behind = static_cast<double>(tick) * std::floor(u * u * 9);
    send(Bot::noise,
         {.symbol = index,
          .side = side,
          .kind = Kind::limit,
          .stands = Stands::day,
          .price = fit(symbol, from - (way_of(side) * behind), side),
          .quantity = quantity,
          .why = Why::impulse},
         {.symbol = index, .side = side, .rests = true, .until = until});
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
  void take(Bot bot, std::size_t index, Side side, std::int64_t lots, Why why) {
    take_shares(bot, index, side, book[index].listing.round_lot * lots, why);
  }
  void take_shares(Bot bot, std::size_t index, Side side, std::int64_t quantity, Why why) {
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
          .quantity = quantity,
          .why = why},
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
    if (std::abs(moved) < kMomentumMove * symbol.sigma ||
        !random.chance(
            std::min(0.9, 0.25 * std::sqrt(options.rate / 100) * std::sqrt(symbol.size)))) {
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
          .quantity = symbol.listing.round_lot * random.lots(12),
          .why = moved > 0 ? Why::rise : Why::fall},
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
    if (symbol.shown.phase == Phase::continuous &&
        std::abs(moved) > kContrarianMove * symbol.sigma) {
      symbol.contrarian_rests = kContrarianRest;
      take(Bot::contrarian, index, moved > 0 ? Side::sell : Side::buy, 2 * random.lots(12),
           moved > 0 ? Why::dear : Why::cheap);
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
          .quantity = symbol.listing.round_lot * (4 + random.lots(30)),
          .why = Why::auction},
         {.symbol = index, .side = side});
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
    std::vector<Ends> sectors(sectors_known);
    for (std::size_t index = 0; index < book.size(); ++index) {
      Symbol& symbol = book[index];
      if (symbol.pairs_rests > 0) {
        --symbol.pairs_rests;
        continue;
      }
      if (symbol.listing.fund || symbol.shown.phase != Phase::continuous ||
          symbol.recent.size() <= kPairsWindow) {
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
             std::clamp<std::int64_t>(static_cast<std::int64_t>(kPairsDollars / lot), 1, 50),
             Why::pair);
      }
    }
  }

  // --- everybody else: `Minds` says what they want ------------------------------------------

  void others(std::int64_t now, double seconds) {
    double day = 1;
    for (std::size_t index = 0; index < book.size(); ++index) {
      const Symbol& symbol = book[index];
      const double close = std::exp(symbol.log_close);
      day = static_cast<double>(std::max<std::int64_t>(symbol.listing.day_seconds, 1));
      seen[index] = {
          .shown = symbol.shown,
          .sector = symbol.sector,
          .round_lot = symbol.listing.round_lot,
          .lately = symbol.moved(kMomentumWindow),
          .moved = symbol.moved(kContrarianWindow),
          .today = symbol.shown.last > 0 ? (static_cast<double>(symbol.shown.last) / close) - 1 : 0,
          .sigma = symbol.sigma,
          .flow = symbol.usual * kUsualLots,
          .busy = busy(symbol),
          .fund = symbol.listing.fund};
    }
    minds.act(now, seconds, day, seen, [this](const Wish& wish) {
      if (wish.stands == Stands::ioc) {
        take_shares(wish.bot, wish.symbol, wish.side, wish.quantity, wish.why);
        return;
      }
      const Symbol& symbol = book[wish.symbol];
      const double reach = 1 + (way_of(wish.side) * kAuctionReach);
      send(wish.bot,
           {.symbol = wish.symbol,
            .side = wish.side,
            .kind = Kind::limit,
            .stands = wish.stands,
            .price = fit(symbol, static_cast<double>(symbol.shown.last) * reach, wish.side),
            .quantity = wish.quantity,
            .why = wish.why},
           {.symbol = wish.symbol, .side = wish.side});
    });
  }
};

/// How far away each is, in nanoseconds: next door to the exchange, across town, or on a phone.
std::int64_t Simulator::distance(Bot bot) noexcept {
  constexpr std::int64_t kMicro = 1'000;
  constexpr std::int64_t kMilli = 1'000'000;
  if (is_small(bot)) {
    return (60 + (static_cast<std::int64_t>(bot) * 7 % 190)) * kMilli;
  }
  switch (bot) {
    case Bot::high_speed:
      return 7 * kMicro;
    case Bot::maker_1:
      return 9 * kMicro;
    case Bot::maker_2:
      return 11 * kMicro;
    case Bot::machine:
      return 12 * kMicro;
    case Bot::maker_3:
      return 15 * kMicro;
    case Bot::news:
      return 18 * kMicro;
    case Bot::pairs:
      return 26 * kMicro;
    case Bot::momentum:
      return 70 * kMicro;
    case Bot::contrarian:
      return 400 * kMicro;
    case Bot::taker:
    case Bot::auctions:
      return 900 * kMicro;
    case Bot::world_events:
    case Bot::short_seller:
    case Bot::leveraged:
      return 2 * kMilli;
    case Bot::noise:
    case Bot::growth:
    case Bot::takeovers:
    case Bot::big_blocks:
      return 4 * kMilli;
    default:
      return 12 * kMilli;
  }
}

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
  const std::int64_t before = std::exchange(s.last, now);
  const bool second = now - s.last_second >= kNanosecondsPerSecond;
  if (second) {
    s.last_second = now;
  }
  s.go_on(seconds);
  s.let_go(now);
  s.learn(seconds);
  for (std::size_t index = 0; index < s.book.size(); ++index) {
    Symbol& symbol = s.book[index];
    const double busy = s.busy(symbol);
    const double quotes =
        kQuotesPerTrade * symbol.usual * std::sqrt(std::max(busy, 0.05)) * symbol.pace;
    symbol.tokens = std::min(symbol.tokens + (quotes * seconds), std::max(2 * quotes, 4.0));
    symbol.spare = std::min(symbol.spare + (0.6 * quotes * seconds), std::max(quotes, 1.0));
    s.race(index, now);
    s.make(index, now);
    s.noise(index, seconds, now);
    if (second) {
      symbol.keep_pace();
      State::remember(symbol);
      s.watch_the_lead(index);
      s.momentum(index);
      s.contrarian(index);
      s.auctions(index);
    }
  }
  if (second) {
    s.pairs();
  }
  s.fund_against_members(now);
  s.others(now, seconds);
  s.settle(now);
  if (s.options.spread == 0) {
    // What arrives before the next step is under way already.
    s.deliver(now + (now - before));
  }
}

void Simulator::deliver(std::int64_t now) { state_->deliver(now); }

void Simulator::day(std::int64_t trading_day) {
  State& s = *state_;
  if (s.trading_day != trading_day) {
    s.trading_day = trading_day;
    s.weather = world::weather_of(trading_day);
    s.weigh();
  }
}

void Simulator::begin(std::size_t index, Price price) {
  Symbol& symbol = state_->book.at(index);
  symbol.believed = std::log(static_cast<double>(std::max<Price>(price, 1)));
  symbol.log_close = symbol.believed;
  symbol.begun = true;
  state_->minds.begin(index, price, symbol.sigma);
}

void Simulator::business(std::size_t index, Price earns, std::int64_t rate) {
  state_->minds.business(index, earns, rate);
}

Duty Simulator::duty(std::size_t index) const {
  const Symbol& symbol = state_->book.at(index);
  const double watched = std::max(symbol.watched, 1.0);
  return {.lead = static_cast<Bot>(State::lead_of(index)),
          .present = symbol.present / watched,
          .at_best = symbol.at_best / watched,
          .apart = symbol.present > 0 ? symbol.apart / symbol.present : 0};
}

void Simulator::state(std::size_t index, const Shown& shown) {
  Symbol& symbol = state_->book.at(index);
  if (!symbol.begun && shown.phase != Phase::closed) {
    symbol.begun = true;  // where it was listed, when nobody says otherwise
  }
  if (shown.phase == Phase::closed && symbol.was != Phase::closed) {
    // The day is over: what it closed at is what tomorrow is measured from.
    if (shown.last > 0) {
      symbol.log_close = std::log(static_cast<double>(shown.last));
    }
    symbol.recent.clear();
    symbol.flow = 0;
    symbol.sided = 0;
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
    case Event::What::fill: {
      s.minds.filled(event.bot, ref.symbol, ref.side, event.quantity, event.price);
      s.in_race(event.bot, event.tag, event.quantity);
      Symbol& symbol = s.book.at(ref.symbol);
      if (ref.rests) {
        // Whoever took it, a person too: it says which way somebody wanted to go.
        symbol.taken -= way_of(ref.side) * static_cast<double>(event.quantity) /
                        static_cast<double>(std::max<std::int64_t>(symbol.listing.round_lot, 1));
      }
      if (maker != nullptr) {
        maker->inventory += ref.side == Side::buy ? event.quantity : -event.quantity;
      }
      if (quote != nullptr) {
        quote->quantity = std::max<std::int64_t>(0, quote->quantity - event.quantity);
      }
      break;
    }
    case Event::What::done:
      if (quote != nullptr) {
        *quote = Quote{.not_before = quote->not_before};
      }
      s.open.erase(found);
      break;
  }
}

double Simulator::heard_as(std::size_t index, const News& news) const {
  // But for an offer to buy it, which is what it is, and what shakes everybody.
  constexpr double kShakes = 0.14;
  return news.takeover || std::abs(news.mood) >= kShakes
             ? 1
             : std::clamp(state_->book.at(index).sigma / 0.055, 0.2, 1.0);
}

void Simulator::news(const News& news) {
  State& s = *state_;
  News heard = news;
  std::erase_if(heard.effects,
                [&](const News::Effect& effect) { return effect.symbol >= s.book.size(); });
  // What is said of the fund is said of the whole market: each company, as far as it goes with it.
  for (const News::Effect& effect : std::vector<News::Effect>(heard.effects)) {
    if (!s.book[effect.symbol].listing.fund) {
      continue;
    }
    for (std::size_t index = 0; index < s.book.size(); ++index) {
      if (!s.book[index].listing.fund) {
        heard.effects.push_back({.symbol = index, .shift = effect.shift * s.book[index].beta});
      }
    }
  }
  const bool of_everything = heard.effects.size() > news.effects.size();
  for (News::Effect& effect : heard.effects) {
    Symbol& symbol = s.book[effect.symbol];
    // An offer has a price, and a company that cannot pay has next to none: the makers go there by
    // themselves, and most of the way at once. All else they learn from who trades with them.
    constexpr double kSaysIt = 0.3;
    if (news.exact || news.takeover || std::abs(effect.shift) >= kSaysIt) {
      const double most = news.exact ? 1 : 0.85;
      const double way = std::log1p(std::max(effect.shift, -0.95)) * most;
      if (news.exact || std::abs(effect.shift) >= kSaysIt / 3) {
        symbol.believed += way;
      }
    }
    if (news.exact) {
      continue;
    }
    if (!of_everything) {
      effect.shift *= heard_as(effect.symbol, news);
    }
    symbol.stirred = std::min(1.0, symbol.stirred + (std::abs(effect.shift) / symbol.sigma * 0.4));
    // That something was said everybody sees, and what it is worth nobody knows yet.
    // But everybody can tell a small story from one that changes the company.
    symbol.loud = std::clamp(std::abs(effect.shift) / symbol.sigma,
                             1.0 + ((symbol.loud - 1) * symbol.alert), kLoudest);
    symbol.alert = 1;
  }
  s.minds.news(heard, s.last);
}

void Simulator::has(Bot bot, double cash, std::span<const std::int64_t> shares) {
  state_->minds.has(bot, cash, shares);
}

double Simulator::mood() const noexcept { return state_->minds.mood(); }

std::size_t Simulator::symbols() const noexcept { return state_->book.size(); }

const Listing& Simulator::listing(std::size_t index) const {
  return state_->book.at(index).listing;
}

Price Simulator::believed(std::size_t index) const {
  return static_cast<Price>(std::llround(std::exp(state_->book.at(index).believed)));
}

std::size_t Simulator::working() const noexcept { return state_->open.size(); }

}  // namespace dse::gateway::sim
