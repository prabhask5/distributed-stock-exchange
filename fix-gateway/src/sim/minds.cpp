#include "dse/gateway/sim/minds.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace dse::gateway::sim {
namespace {

constexpr double kPerDollar = 10'000;
constexpr double kSecond = 1e9;
/// A headline is something to trade on for this long.
constexpr std::int64_t kTradedOn = 120;
/// How the mood goes back to calm: half the way in four minutes.
constexpr double kMoodHalfLife = 240;
/// The rate the numbers here are for (`Options::rate`): twice the rate, twice as often.
constexpr double kUsualRate = 100;

/// The funds with opinions of their own (§ Simulator, "The funds").
constexpr std::array<Trait, 13> kTraits{{
    {.bot = Bot::news,
     .plans = 2,
     .minutes = 8,
     .share = 0.05,
     .threshold = 0.35,
     .misreads = 0.3,
     .from = 0,
     .to = 20,
     .often = 6},
    {.bot = Bot::world_events,
     .plans = 4,
     .minutes = 45,
     .share = 0.05,
     .threshold = 0.5,
     .misreads = 0.45,
     .from = 3,
     .to = 60,
     .often = 1.6,
     .reckons = 0.4,
     .pays = 0},
    {.bot = Bot::value,
     .plans = 5,
     .minutes = 90,
     .share = 0.05,
     .threshold = 0.9,
     .misreads = 0.35,
     .from = 40,
     .to = 150,
     .often = 1.2,
     .reckons = 1,
     .pays = -0.12},
    {.bot = Bot::growth,
     .plans = 5,
     .minutes = 60,
     .share = 0.05,
     .threshold = 0.45,
     .misreads = 0.6,
     .from = 5,
     .to = 60,
     .often = 1.4,
     .reckons = 0.4,
     .pays = 0.25,
     .follows = 0.5},
    {.bot = Bot::activist,
     .plans = 1,
     .minutes = 240,
     .share = 0.08,
     .threshold = 1.2,
     .misreads = 0.4,
     .from = 60,
     .to = 120,
     .often = 0.6,
     .reckons = 0.8,
     .pays = 0.05},
    {.bot = Bot::short_seller,
     .plans = 3,
     .minutes = 50,
     .share = 0.05,
     .threshold = 0.7,
     .misreads = 0.5,
     .from = 4,
     .to = 60,
     .often = 1.4,
     .reckons = 0.6,
     .pays = -0.1,
     .only = -1},
    {.bot = Bot::big_blocks,
     .plans = 6,
     .minutes = 35,
     .share = 0.06,
     .threshold = 0,
     .misreads = 0.4,
     .from = 20,
     .to = 60,
     .often = 0.6,
     .for_others = true},
    {.bot = Bot::steady,
     .plans = 4,
     .minutes = 150,
     .share = 0.04,
     .threshold = 0,
     .misreads = 0.4,
     .from = 0,
     .to = 0,
     .often = 0,
     .for_others = true},
    {.bot = Bot::cautious,
     .plans = 3,
     .minutes = 80,
     .share = 0.03,
     .threshold = 0.6,
     .misreads = 0.35,
     .from = 10,
     .to = 60,
     .often = 1.0,
     .reckons = 0.6,
     .pays = -0.05},
    {.bot = Bot::takeovers,
     .plans = 2,
     .minutes = 60,
     .share = 0.05,
     .threshold = 0.8,
     .misreads = 0.2,
     .from = 1,
     .to = 60,
     .often = 1.5,
     .reckons = 0.5,
     .pays = 0.05},
    {.bot = Bot::leveraged,
     .plans = 3,
     .minutes = 25,
     .share = 0.05,
     .threshold = 0.3,
     .misreads = 0.7,
     .from = 6,
     .to = 60,
     .often = 1.4,
     .follows = 0.9},
    {.bot = Bot::machine,
     .plans = 6,
     .minutes = 6,
     .share = 0.05,
     .threshold = 0.2,
     .misreads = 0.3,
     .from = 0.2,
     .to = 30,
     .often = 1.6,
     .follows = -0.3},
    {.bot = Bot::giant,
     .plans = 2,
     .minutes = 200,
     .share = 0.09,
     .threshold = 0.6,
     .misreads = 0.3,
     .from = 90,
     .to = 120,
     .often = 0.4,
     .reckons = 0.8,
     .pays = 0.1},
}};
/// A fund changes its mind: half the way to where the price is in this many days, and by this much
/// of an ordinary day's move on its own.
constexpr double kMindHalfLife = 2.5;
constexpr double kResearch = 0.35;
/// Of what it is worth, a fund has this much in one company at most.
constexpr double kMostInOne = 0.3;
/// The minutes above are of a day this long.
constexpr double kUsualDay = 23'400;

/// How a small trader answers one, and how often it trades on an ordinary day.
struct Habit {
  double from = 0;
  double to = 0;
  int way = 0;
  /// Orders a minute: on an ordinary moment, and while it answers.
  double calm = 0;
  double stirred = 0;
  /// The part of its money that goes into one trade.
  double stake = 0;
};
[[nodiscard]] constexpr Habit habit_of(SmallKind kind) noexcept {
  switch (kind) {
    case SmallKind::dip_buyer:
      return {.from = 18, .to = 80, .way = -1, .calm = 1.5, .stirred = 25, .stake = 0.05};
    case SmallKind::chaser:
      return {.from = 14, .to = 60, .way = 1, .calm = 2, .stirred = 30, .stake = 0.10};
    case SmallKind::panicker:
      return {.from = 10, .to = 60, .way = 1, .calm = 1, .stirred = 30, .stake = 0.10};
    case SmallKind::holder:
      return {.calm = 0.15, .stake = 0.10};
    case SmallKind::day_trader:
      return {.from = 8, .to = 90, .way = 1, .calm = 8, .stirred = 30, .stake = 0.05};
    case SmallKind::rumour_follower:
      return {.from = 20, .to = 70, .way = 1, .calm = 1.5, .stirred = 20, .stake = 0.08};
    case SmallKind::superfan:
      return {.calm = 0.5, .stake = 0.03};
    case SmallKind::chart_reader:
      return {.calm = 4, .stake = 0.05};
    case SmallKind::penny_hunter:
      return {.calm = 3, .stake = 0.04};
    case SmallKind::copycat:
      return {.from = 25, .to = 80, .way = 1, .calm = 1.5, .stirred = 20, .stake = 0.08};
    case SmallKind::gambler:
      return {.from = 12, .to = 50, .way = 1, .calm = 0.5, .stirred = 15, .stake = 0.8};
    case SmallKind::saver:
      return {.calm = 0.5, .stake = 0.01};
  }
  return {};
}

[[nodiscard]] std::size_t index_of(Bot bot) noexcept { return static_cast<std::size_t>(bot); }

[[nodiscard]] Side towards(double way) noexcept { return way > 0 ? Side::buy : Side::sell; }

[[nodiscard]] double dollars(Price price) noexcept {
  return static_cast<double>(price) / kPerDollar;
}

[[nodiscard]] bool open(const Seen& symbol) noexcept {
  return symbol.shown.phase == Phase::continuous;
}

}  // namespace

std::span<const Trait> traits() noexcept { return kTraits; }

Minds::Minds(std::size_t symbols, std::uint64_t seed, double rate)
    : random_(seed ^ 0x9E3779B97F4A7C15ULL),
      rate_(rate / kUsualRate),
      purses_(kBots),
      opinions_(kTraits.size(), std::vector<double>(symbols, 0)),
      sigmas_(symbols, 0),
      reckoned_(symbols, 0),
      closed_out_(symbols, false) {
  for (Purse& purse : purses_) {
    purse.shares.resize(symbols);
  }
  for (const Trait& trait : kTraits) {
    plans_.emplace_back(static_cast<std::size_t>(trait.plans));
  }
}

void Minds::begin(std::size_t symbol, Price price, double sigma) {
  sigmas_.at(symbol) = sigma;
  for (std::vector<double>& opinions : opinions_) {
    opinions.at(symbol) =
        std::log(static_cast<double>(std::max<Price>(price, 1))) + (sigma * random_.normal());
  }
}

void Minds::business(std::size_t symbol, Price earns, std::int64_t rate) {
  // Twenty times what a share earns in a year when the bank's rate is three percent, fewer when
  // money costs more. Who loses money is worth what somebody hopes: nobody can reckon it.
  const double times = std::clamp(1 / (0.02 + (static_cast<double>(rate) / 10'000)), 8.0, 34.0);
  reckoned_.at(symbol) = earns <= 0 ? 0 : std::log(static_cast<double>(earns) * times);
}

Price Minds::opinion(Bot bot, std::size_t symbol) const {
  const auto* const trait = std::ranges::find(kTraits, bot, &Trait::bot);
  if (trait == kTraits.end()) {
    return 0;
  }
  const double thought = opinions_[static_cast<std::size_t>(trait - kTraits.begin())].at(symbol);
  return thought == 0 ? 0 : static_cast<Price>(std::llround(std::exp(thought)));
}

void Minds::news(const News& news, std::int64_t now) {
  mood_ = std::clamp(mood_ + news.mood, -1.0, 1.0);
  told_.push_back({.news = news, .at = now});
  for (const News::Effect& effect : news.effects) {
    const double shift = std::log1p(std::max(effect.shift, -0.9));
    for (std::size_t fund = 0; fund < kTraits.size(); ++fund) {
      // The same words, and nobody makes the same of them.
      const double reading = std::max(-0.3, 1 + (kTraits.at(fund).misreads * random_.normal()));
      opinions_[fund].at(effect.symbol) += shift * reading;
    }
  }
  if (news.forced && !news.effects.empty()) {
    // One company after another, the one that is hit hardest first.
    const auto worst = std::ranges::min_element(news.effects, {}, &News::Effect::shift);
    const auto* const borrower = std::ranges::find(kTraits, Bot::leveraged, &Trait::bot);
    plans_[static_cast<std::size_t>(borrower - kTraits.begin())].front() = {.on = true,
                                                                            .symbol = worst->symbol,
                                                                            .side = Side::sell,
                                                                            .left = 400,
                                                                            .share = 0.6,
                                                                            .forced = true};
  }
}

void Minds::has(Bot bot, double cash, std::span<const std::int64_t> shares) {
  Purse& purse = purses_.at(index_of(bot));
  purse.cash = cash;
  purse.known = true;
  std::ranges::fill(purse.shares, 0);
  std::ranges::copy(shares.first(std::min(shares.size(), purse.shares.size())),
                    purse.shares.begin());
}

void Minds::filled(Bot bot, std::size_t symbol, Side side, std::int64_t quantity, Price price) {
  Purse& purse = purses_.at(index_of(bot));
  const std::int64_t way = side == Side::buy ? 1 : -1;
  purse.cash -= static_cast<double>(way * quantity) * dollars(price);
  purse.shares.at(symbol) += way * quantity;
}

double Minds::shift_of(const News& news, std::size_t symbol) {
  const auto effect = std::ranges::find(news.effects, symbol, &News::Effect::symbol);
  return effect == news.effects.end() ? 0 : effect->shift;
}

const Minds::Told* Minds::about(std::size_t symbol, std::int64_t now) const {
  const Told* most = nullptr;
  for (const Told& told : told_) {
    if (now >= told.at && shift_of(told.news, symbol) != 0 &&
        (most == nullptr ||
         std::abs(shift_of(told.news, symbol)) > std::abs(shift_of(most->news, symbol)))) {
      most = &told;
    }
  }
  return most;
}

/// Most look where most goes on.
std::size_t Minds::any_symbol(std::span<const Seen> seen) {
  double all = 0;
  for (const Seen& symbol : seen) {
    all += symbol.busy * symbol.flow;
  }
  double at = random_.uniform() * all;
  for (std::size_t i = 0; i < seen.size(); ++i) {
    at -= seen[i].busy * seen[i].flow;
    if (at <= 0) {
      return i;
    }
  }
  return seen.size() - 1;
}

void Minds::act(std::int64_t now, double seconds, double day_seconds, std::span<const Seen> seen,
                const Ask& wish) {
  if (seen.empty()) {
    return;
  }
  std::erase_if(told_, [now](const Told& told) {
    return static_cast<double>(now - told.at) > static_cast<double>(kTradedOn) * kSecond;
  });
  mood_ *= std::exp2(-seconds / kMoodHalfLife);
  thought_ += seconds;
  if (thought_ >= 1) {
    think(std::exchange(thought_, 0), day_seconds, seen);
  }
  after_the_news(now, seconds, seen, wish);
  high_speed(seconds, seen, wish);
  large_orders(seconds, day_seconds, seen, wish);
  at_the_close(day_seconds, seen, wish);
  small(now, seconds, seen, wish);
}

double Minds::wants(std::size_t fund, std::size_t symbol, const Seen& seen) const {
  const double opinion = opinions_[fund][symbol];
  const Price price = seen.shown.last;
  if (opinion == 0 || price <= 0 || seen.sigma <= 0) {
    return 0;
  }
  const Trait& trait = kTraits.at(fund);
  const double gap = (opinion - std::log(static_cast<double>(price))) / seen.sigma;
  return gap + (trait.follows * (seen.moved / seen.sigma) * 2) - (panic_ * 1.5);
}

double Minds::room(Bot bot, std::size_t symbol, Side side, std::span<const Seen> seen) const {
  const Purse& purse = purses_.at(index_of(bot));
  if (!purse.known) {
    return 1;
  }
  double worth = purse.cash;
  for (std::size_t i = 0; i < seen.size(); ++i) {
    worth += static_cast<double>(purse.shares[i]) * dollars(seen[i].shown.last);
  }
  if (worth <= 0) {
    return side == Side::sell && purse.shares[symbol] > 0 ? 1 : 0;
  }
  const double held = static_cast<double>(purse.shares[symbol]) * dollars(seen[symbol].shown.last);
  const double after = side == Side::buy ? held : -held;
  return std::clamp(2 * (1 - (after / (kMostInOne * worth))), 0.0, 1.0);
}

/// Once a second: their opinions drift on their own, and toward what the price says.
void Minds::think(double seconds, double day_seconds, std::span<const Seen> seen) {
  const double step = seconds / day_seconds;
  const double toward = 1 - std::exp2(-step / kMindHalfLife);
  for (std::size_t i = 0; i < seen.size(); ++i) {
    if (!open(seen[i]) || seen[i].shown.last <= 0) {
      continue;
    }
    const double price = std::log(static_cast<double>(seen[i].shown.last));
    const double own = kResearch * seen[i].sigma * std::sqrt(step);
    for (std::size_t fund = 0; fund < opinions_.size(); ++fund) {
      double& opinion = opinions_[fund][i];
      if (opinion == 0) {
        continue;
      }
      // The price makes most change their minds in the end; what a company earns, those who reckon.
      const Trait& trait = kTraits.at(fund);
      const double by_business = reckoned_[i] == 0 ? 0 : 0.35 * trait.reckons;
      const double anchor =
          ((1 - by_business) * price) + (by_business * (reckoned_[i] + trait.pays));
      opinion += (toward * (anchor - opinion)) + (own * random_.normal());
    }
  }
}

void Minds::after_the_news(std::int64_t now, double seconds, std::span<const Seen> seen,
                           const Ask& wish) {
  for (const Told& told : told_) {
    const double age = static_cast<double>(now - told.at) / kSecond;
    for (const News::Effect& effect : told.news.effects) {
      if (effect.symbol >= seen.size() || !open(seen[effect.symbol])) {
        continue;
      }
      const Seen& symbol = seen[effect.symbol];
      for (std::size_t fund = 0; fund < kTraits.size(); ++fund) {
        const Trait& trait = kTraits.at(fund);
        // Who follows the whole world answers what moves more than one company.
        if (age < trait.from || age >= trait.to ||
            (trait.bot == Bot::world_events && told.news.effects.size() < 2) ||
            (trait.bot == Bot::takeovers && !told.news.takeover)) {
          continue;
        }
        const double want = wants(fund, effect.symbol, symbol);
        constexpr double kWorthIt = 0.15;
        if (std::abs(want) < kWorthIt || (trait.only != 0 && want * trait.only < 0) ||
            !random_.chance(std::min(
                0.9, trait.often * seconds * std::sqrt(rate_) * std::min(1.0, std::abs(want))))) {
          continue;
        }
        const Side side = towards(want);
        const double most =
            std::max(1.0, symbol.flow * 2.5) * room(trait.bot, effect.symbol, side, seen);
        if (most < 1) {
          continue;
        }
        const bool with = want * effect.shift > 0;
        wish({.bot = trait.bot,
              .symbol = effect.symbol,
              .side = side,
              .quantity = symbol.round_lot * random_.lots(static_cast<std::int64_t>(most) + 2),
              .why = with       ? Why::news
                     : want > 0 ? Why::cheap
                                : Why::dear});
      }
    }
  }
}

void Minds::large_orders(double seconds, double day_seconds, std::span<const Seen> seen,
                         const Ask& wish) {
  const double pace = day_seconds / kUsualDay;
  for (std::size_t fund = 0; fund < kTraits.size(); ++fund) {
    const Trait& trait = kTraits.at(fund);
    const double length = trait.minutes * 60 * pace;
    for (Plan& plan : plans_[fund]) {
      if (!plan.on) {
        // Something new, once in a while.
        if (!random_.chance(seconds / (0.35 * length))) {
          continue;
        }
        const std::size_t at = any_symbol(seen);
        if (!open(seen[at]) || (seen[at].fund && trait.bot != Bot::world_events &&
                                !trait.for_others && trait.bot != Bot::cautious)) {
          continue;
        }
        double want = wants(fund, at, seen[at]);
        if (trait.for_others) {
          const double buys = trait.bot == Bot::steady ? 0.6 : 0.5 + (0.12 * mood_);
          want = random_.chance(buys - (0.4 * panic_)) ? 1 : -1;
        }
        if (std::abs(want) <= trait.threshold || (trait.only != 0 && want * trait.only < 0)) {
          // Who has sold what it does not have buys it back when it is no longer dear.
          const bool back =
              trait.only < 0 && want > 0 && purses_.at(index_of(trait.bot)).shares[at] < 0;
          if (!back) {
            continue;
          }
        }
        plan = {.on = true,
                .symbol = at,
                .side = towards(want),
                .left = length * random_.between(0.4, 1.6),
                .due = 0,
                .share = trait.share * random_.between(0.5, 1.5)};
      }
      const Seen& symbol = seen[plan.symbol];
      if (!open(symbol)) {
        plan.on = symbol.shown.phase != Phase::closed;
        continue;
      }
      plan.left -= seconds;
      const double want = wants(fund, plan.symbol, symbol);
      const bool enough =
          !trait.for_others && !plan.forced && want * (plan.side == Side::buy ? 1 : -1) < 0.1;
      if (plan.left <= 0 || enough) {
        plan.on = false;
        continue;
      }
      plan.due -= seconds;
      if (plan.due > 0) {
        continue;
      }
      // Its part of what trades: more often when more goes on, in pieces that do not stand out.
      const double a_second = plan.share * symbol.flow * symbol.busy;
      constexpr double kPiece = 2.2;
      const double wait = std::clamp(kPiece / std::max(a_second, 1e-6), 0.3, 60.0);
      plan.due = wait * random_.between(0.5, 1.5);
      const double much = a_second * wait * room(trait.bot, plan.symbol, plan.side, seen);
      if (much < 0.3) {
        continue;
      }
      const std::int64_t lots = std::max<std::int64_t>(
          1, static_cast<std::int64_t>(std::lround(much * random_.between(0.5, 1.5))));
      wish({.bot = trait.bot,
            .symbol = plan.symbol,
            .side = plan.side,
            .quantity = lots * symbol.round_lot,
            .why = plan.forced || (trait.bot == Bot::leveraged && panic_ > 0) ? Why::forced
                   : trait.for_others                                         ? Why::plan
                   : trait.follows > 0 && symbol.moved * (plan.side == Side::buy ? 1 : -1) > 0
                       ? (plan.side == Side::buy ? Why::rise : Why::fall)
                   : plan.side == Side::buy ? Why::cheap
                                            : Why::dear});
    }
  }
}

void Minds::high_speed(double seconds, std::span<const Seen> seen, const Ask& wish) {
  // Hundreds of tiny trades, in and out: it buys what it has sold and sells what it has bought.
  constexpr double kOften = 0.08;
  const Purse& purse = purses_.at(index_of(Bot::high_speed));
  for (std::size_t i = 0; i < seen.size(); ++i) {
    if (!open(seen[i]) ||
        !random_.chance(std::min(0.9, kOften * seen[i].flow * seconds * seen[i].busy))) {
      continue;
    }
    const double held = static_cast<double>(purse.shares.at(i)) /
                        static_cast<double>(std::max<std::int64_t>(seen[i].round_lot, 1));
    const double tilt = std::clamp(held / 20, -0.45, 0.45);
    wish({.bot = Bot::high_speed,
          .symbol = i,
          .side = random_.chance(0.5 - tilt) ? Side::buy : Side::sell,
          .quantity = seen[i].round_lot * random_.lots(3),
          .why = Why::impulse});
  }
}

void Minds::at_the_close(double day_seconds, std::span<const Seen> seen, const Ask& wish) {
  // The index fund trades once in each company, at the closing cross, and there much: what it is
  // measured by is the closing price.
  for (std::size_t i = 0; i < seen.size(); ++i) {
    const bool call = seen[i].shown.phase == Phase::closing_call;
    if (call && !closed_out_.at(i) && seen[i].shown.last > 0) {
      const double usual = seen[i].flow * day_seconds;
      const double lots = usual * random_.between(0.015, 0.04);
      const Side side = random_.chance(0.55 + (0.1 * mood_)) ? Side::buy : Side::sell;
      wish({.bot = Bot::index_fund,
            .symbol = i,
            .side = side,
            .quantity = seen[i].round_lot * std::max<std::int64_t>(1, std::llround(lots)),
            .stands = Stands::at_the_close,
            .why = Why::auction});
      // And the bank finds it somebody for the other side.
      wish({.bot = Bot::big_blocks,
            .symbol = i,
            .side = side == Side::buy ? Side::sell : Side::buy,
            .quantity = seen[i].round_lot *
                        std::max<std::int64_t>(1, std::llround(lots * random_.between(0.75, 1.1))),
            .stands = Stands::at_the_close,
            .why = Why::auction});
    }
    closed_out_.at(i) = call;
  }
}

void Minds::small(std::int64_t now, double seconds, std::span<const Seen> seen, const Ask& wish) {
  double shaken = 0;
  auto youngest = static_cast<double>(kTradedOn);
  for (const Told& told : told_) {
    youngest = std::min(youngest, static_cast<double>(now - told.at) / kSecond);
    for (const News::Effect& effect : told.news.effects) {
      shaken = std::max(shaken, std::abs(effect.shift));
    }
  }
  for (std::size_t index = 0; index < kCrowd; ++index) {
    const Habit habit = habit_of(small_kind(index));
    const bool stirred =
        habit.stirred > 0 && shaken > 0.015 && youngest >= habit.from && youngest < habit.to;
    // A mood, good or bad, makes everybody trade more.
    const double a_minute =
        stirred ? habit.stirred : habit.calm * (1 + std::abs(mood_) + (4 * panic_));
    if (random_.chance(std::min(0.9, a_minute / 60 * seconds * rate_))) {
      small_one(index, now, seen, wish);
    }
  }
}

void Minds::small_one(std::size_t index, std::int64_t now, std::span<const Seen> seen,
                      const Ask& wish) {
  const Bot bot = small_trader(index);
  const SmallKind kind = small_kind(index);
  const Habit habit = habit_of(kind);
  const Purse& purse = purses_.at(index_of(bot));
  if (!purse.known) {
    return;
  }
  std::size_t at = any_symbol(seen);
  if (kind == SmallKind::superfan) {
    at = (index / kSmallKinds * 7) % seen.size();
  } else if (kind == SmallKind::penny_hunter) {
    // The cheapest of a few.
    for (int tries = 0; tries < 4; ++tries) {
      const auto other =
          static_cast<std::size_t>(random_.uniform() * static_cast<double>(seen.size()));
      at = seen[other].shown.last < seen[at].shown.last ? other : at;
    }
  }
  const Seen& symbol = seen[at];
  if (!open(symbol) || symbol.shown.last <= 0) {
    return;
  }
  const Told* told = habit.way != 0 ? about(at, now) : nullptr;
  if (told != nullptr && static_cast<double>(now - told->at) / kSecond < habit.from) {
    told = nullptr;  // it has not read it yet
  }
  double way = random_.chance(0.55 + (0.2 * mood_) - (0.4 * panic_)) ? 1 : -1;
  Why why = Why::impulse;
  const double moved =
      std::abs(symbol.lately) > std::abs(symbol.moved) ? symbol.lately : symbol.moved;
  if (told != nullptr) {
    // One in seven has it the wrong way round.
    const double shift = shift_of(told->news, at) * (random_.chance(0.14) ? -1 : 1);
    way = shift * habit.way;
    why = kind == SmallKind::rumour_follower ? Why::rumour
          : habit.way > 0                    ? Why::news
          : shift < 0                        ? Why::cheap
                                             : Why::dear;
  } else {
    switch (kind) {
      case SmallKind::dip_buyer:
        way = moved < 0 ? 1 : -1;
        why = way > 0 ? Why::cheap : Why::dear;
        break;
      case SmallKind::chaser:
      case SmallKind::gambler:
        way = moved >= 0 ? 1 : -1;
        why = way > 0 ? Why::rise : Why::fall;
        break;
      case SmallKind::panicker:
        way = symbol.today < 0 ? -1 : 1;
        why = way < 0 ? Why::fall : Why::impulse;
        break;
      case SmallKind::rumour_follower:
      case SmallKind::copycat:
        why = Why::rumour;
        break;
      case SmallKind::holder:
      case SmallKind::saver:
      case SmallKind::superfan:
        way = random_.chance(0.9) ? 1 : -1;
        why = Why::habit;
        break;
      case SmallKind::day_trader:
      case SmallKind::chart_reader:
      case SmallKind::penny_hunter:
        break;
    }
  }
  const double price = dollars(symbol.shown.last);
  const std::int64_t held = std::max<std::int64_t>(purse.shares.at(at), 0);
  // Out of money, it sells something of what it has; with none of it, it cannot sell.
  if (way > 0 && purse.cash < price * 1.05) {
    way = -1;
  }
  if (way < 0 && held == 0) {
    if (purse.cash < price * 1.05) {
      return;
    }
    way = 1;
    why = why == Why::news || why == Why::fall ? Why::cheap : why;
  }
  std::int64_t quantity = held;
  if (way > 0) {
    quantity =
        static_cast<std::int64_t>(purse.cash * habit.stake / price * random_.between(0.4, 1.2));
    quantity = std::clamp<std::int64_t>(
        quantity, 1,
        std::max<std::int64_t>(1, static_cast<std::int64_t>(purse.cash * 0.95 / price)));
  } else if (kind != SmallKind::panicker && kind != SmallKind::gambler) {
    quantity = std::max<std::int64_t>(1, held / 3);
  }
  wish({.bot = bot,
        .symbol = at,
        .side = towards(way),
        .quantity = std::min<std::int64_t>(quantity, 100'000),
        .why = why});
}

}  // namespace dse::gateway::sim
