#include "dse/gateway/sim/minds.hpp"

#include <algorithm>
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

/// When somebody answers a headline: from and to, in seconds after it, and which way.
struct Answer {
  double from = 0;
  double to = 0;
  /// 1: with the news. -1: against it, betting that everybody else has gone too far.
  int way = 0;
  /// Orders a second in a symbol it is about, and their size in round lots at most.
  double often = 0;
  std::int64_t lots = 0;
};

/// § Simulator, "After a headline".
[[nodiscard]] constexpr Answer answer_of(Bot bot) noexcept {
  switch (bot) {
    case Bot::high_speed:
      return {.from = 0, .to = 8, .way = 1, .often = 12, .lots = 3};
    case Bot::news:
      return {.from = 0.5, .to = 14, .way = 1, .often = 5, .lots = 14};
    case Bot::world_events:
      return {.from = 4, .to = 40, .way = 1, .often = 1.6, .lots = 16};
    case Bot::growth:
    case Bot::short_seller:
      return {.from = 6, .to = 40, .way = 1, .often = 1.2, .lots = 12};
    case Bot::cautious:
    case Bot::leveraged:
      return {.from = 10, .to = 45, .way = 1, .often = 1.2, .lots = 12};
    case Bot::value:
      return {.from = 35, .to = 120, .way = -1, .often = 0.8, .lots = 12};
    default:
      return {};
  }
}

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

Minds::Minds(std::size_t symbols, std::uint64_t seed, double rate)
    : random_(seed ^ 0x9E3779B97F4A7C15ULL),
      rate_(rate / kUsualRate),
      purses_(kBots),
      closed_out_(symbols, false) {
  for (Purse& purse : purses_) {
    purse.shares.resize(symbols);
  }
}

void Minds::news(const News& news, std::int64_t now) {
  mood_ = std::clamp(mood_ + news.mood, -1.0, 1.0);
  told_.push_back({.news = news, .at = now});
  if (news.forced && !news.effects.empty()) {
    // One company after another, the one that is hit hardest first.
    const auto worst = std::ranges::min_element(news.effects, {}, &News::Effect::shift);
    plans_.at(index_of(Bot::leveraged)) = {.on = true,
                                           .symbol = worst->symbol,
                                           .side = Side::sell,
                                           .lots_left = 400,
                                           .lots = 10,
                                           .every = 1};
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

std::size_t Minds::any_symbol(std::span<const Seen> seen) {
  double all = 0;
  for (const Seen& symbol : seen) {
    all += symbol.busy;
  }
  double at = random_.uniform() * all;
  for (std::size_t i = 0; i < seen.size(); ++i) {
    at -= seen[i].busy;
    if (at <= 0) {
      return i;
    }
  }
  return seen.size() - 1;
}

void Minds::act(std::int64_t now, double seconds, std::span<const Seen> seen, const Ask& wish) {
  if (seen.empty()) {
    return;
  }
  std::erase_if(told_, [now](const Told& told) {
    return static_cast<double>(now - told.at) > static_cast<double>(kTradedOn) * kSecond;
  });
  mood_ *= std::exp2(-seconds / kMoodHalfLife);
  after_the_news(now, seconds, seen, wish);
  high_speed(seconds, seen, wish);
  planned(seconds, seen, wish);
  at_the_close(seen, wish);
  small(now, seconds, seen, wish);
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
      for (const Bot bot :
           {Bot::high_speed, Bot::news, Bot::world_events, Bot::growth, Bot::short_seller,
            Bot::cautious, Bot::leveraged, Bot::value, Bot::takeovers}) {
        Answer answer = answer_of(bot);
        if (bot == Bot::takeovers) {
          if (!told.news.takeover) {
            continue;
          }
          answer = {.from = 1, .to = 60, .way = 1, .often = 3, .lots = 14};
        }
        // Who follows the whole world answers what moves more than one company.
        if ((bot == Bot::world_events && told.news.effects.size() < 2) ||
            (bot == Bot::growth && effect.shift < 0) ||
            ((bot == Bot::short_seller || bot == Bot::cautious) && effect.shift > 0) ||
            age < answer.from || age >= answer.to) {
          continue;
        }
        // With the news for as long as the price has not followed it; against it once it has.
        const bool left = symbol.gap * effect.shift > 0 && std::abs(symbol.gap) > 0.002;
        if ((answer.way > 0) != left ||
            !random_.chance(std::min(0.9, answer.often * seconds * std::sqrt(rate_)))) {
          continue;
        }
        wish({.bot = bot,
              .symbol = effect.symbol,
              .side = towards(effect.shift * answer.way),
              .quantity = symbol.round_lot * random_.lots(answer.lots),
              .why = answer.way > 0     ? Why::news
                     : effect.shift < 0 ? Why::cheap
                                        : Why::dear});
      }
    }
  }
}

void Minds::high_speed(double seconds, std::span<const Seen> seen, const Ask& wish) {
  // Hundreds of tiny trades, in and out: it buys what it has sold and sells what it has bought.
  constexpr double kOften = 1.2;
  const Purse& purse = purses_.at(index_of(Bot::high_speed));
  for (std::size_t i = 0; i < seen.size(); ++i) {
    if (!open(seen[i]) || !random_.chance(std::min(0.9, kOften * rate_ * seconds * seen[i].busy))) {
      continue;
    }
    const double held = static_cast<double>(purse.shares.at(i)) /
                        static_cast<double>(std::max<std::int64_t>(seen[i].round_lot, 1));
    const double tilt = std::clamp(held / 20, -0.4, 0.4);
    wish({.bot = Bot::high_speed,
          .symbol = i,
          .side = random_.chance(0.5 - tilt) ? Side::buy : Side::sell,
          .quantity = seen[i].round_lot * random_.lots(3),
          .why = Why::impulse});
  }
}

void Minds::planned(double seconds, std::span<const Seen> seen, const Ask& wish) {
  const bool is_open = std::ranges::any_of(seen, open);
  if (is_open && !was_open_) {
    machine_ = static_cast<int>(random_.uniform() * 3);
  }
  was_open_ = is_open;
  if (!is_open) {
    return;
  }
  const auto plan = [&](Bot bot) -> Plan& { return plans_.at(index_of(bot)); };
  // Begins something new about once every `every` seconds, when it has nothing on.
  const auto begin = [&](Bot bot, double every, const auto& make) {
    Plan& now = plan(bot);
    if (!now.on && random_.chance(seconds / every)) {
      now = make();
      now.on = open(seen[now.symbol]);
    }
  };
  const auto extreme = [&](bool highest) {
    std::size_t found = 0;
    for (std::size_t i = 0; i < seen.size(); ++i) {
      if (highest ? seen[i].today > seen[found].today : seen[i].today < seen[found].today) {
        found = i;
      }
    }
    return found;
  };
  begin(Bot::big_blocks, 60, [&] {
    return Plan{.symbol = any_symbol(seen),
                .side = random_.chance(0.5) ? Side::buy : Side::sell,
                .lots_left = 100 + (random_.lots(20) * 20),
                .lots = 6,
                .every = 4};
  });
  begin(Bot::activist, 600, [&] {
    return Plan{.symbol = any_symbol(seen),
                .side = random_.chance(0.8) ? Side::buy : Side::sell,
                .lots_left = 300,
                .lots = 5,
                .every = 10};
  });
  begin(Bot::short_seller, 400, [&] {
    // What has risen the most, and what it owes of another when it owes more than it likes.
    const Purse& purse = purses_.at(index_of(Bot::short_seller));
    const auto owed = std::ranges::min_element(purse.shares);
    const auto most = static_cast<std::size_t>(owed - purse.shares.begin());
    const bool back = *owed < -300 * seen[most].round_lot;
    return Plan{.symbol = back ? most : extreme(true),
                .side = back ? Side::buy : Side::sell,
                .lots_left = 150,
                .lots = 6,
                .every = 5};
  });
  begin(Bot::giant, 3000, [&] {
    return Plan{.symbol = any_symbol(seen),
                .side = random_.chance(0.6) ? Side::buy : Side::sell,
                .lots_left = 500,
                .lots = 25,
                .every = 2};
  });
  begin(Bot::growth, 120, [&] {
    return Plan{.symbol = extreme(true), .side = Side::buy, .lots_left = 40, .lots = 4, .every = 4};
  });
  begin(Bot::leveraged, 150, [&] {
    const bool out = purses_.at(index_of(Bot::leveraged)).cash < 0;
    return Plan{.symbol = out ? any_symbol(seen) : extreme(mood_ >= -0.2),
                .side = out || mood_ < -0.2 ? Side::sell : Side::buy,
                .lots_left = 80,
                .lots = 8,
                .every = 4};
  });
  begin(Bot::cautious, 180, [&] {
    return Plan{.symbol = any_symbol(seen),
                .side = mood_ < -0.25 ? Side::sell : Side::buy,
                .lots_left = 30,
                .lots = 3,
                .every = 6};
  });
  begin(Bot::value, 90, [&] {
    const std::size_t low = extreme(false);
    const std::size_t high = extreme(true);
    const bool cheap = std::abs(seen[low].today) > std::abs(seen[high].today);
    return Plan{.symbol = cheap ? low : high,
                .side = cheap ? Side::buy : Side::sell,
                .lots_left = 30,
                .lots = 3,
                .every = 5};
  });
  begin(Bot::machine, 30, [&] {
    const std::size_t symbol = any_symbol(seen);
    const bool up = seen[symbol].moved > 0;
    const bool buy = machine_ == 0 ? up : machine_ == 1 ? !up : random_.chance(0.5);
    return Plan{.symbol = symbol,
                .side = buy ? Side::buy : Side::sell,
                .lots_left = 24,
                .lots = 4,
                .every = 2};
  });
  for (std::size_t firm = 0; firm < plans_.size(); ++firm) {
    Plan& now = plans_.at(firm);
    if (!now.on || !open(seen[now.symbol])) {
      now.on = now.on && seen[now.symbol].shown.phase != Phase::closed;
      continue;
    }
    now.due -= seconds;
    if (now.due > 0) {
      continue;
    }
    now.due = now.every / std::sqrt(std::max(rate_, 0.01)) * random_.between(0.6, 1.4);
    const std::int64_t lots = std::min(now.lots, now.lots_left);
    now.lots_left -= lots;
    now.on = now.lots_left > 0;
    const auto bot = static_cast<Bot>(firm);
    wish({.bot = bot,
          .symbol = now.symbol,
          .side = now.side,
          .quantity = lots * seen[now.symbol].round_lot,
          .why = bot == Bot::leveraged && now.lots_left + lots > 80 ? Why::forced
                 : bot == Bot::value ? (now.side == Side::buy ? Why::cheap : Why::dear)
                 : bot == Bot::growth || (bot == Bot::leveraged && now.side == Side::buy)
                     ? Why::rise
                     : Why::plan});
  }
}

void Minds::at_the_close(std::span<const Seen> seen, const Ask& wish) {
  // The index fund: one order in each company at the closing cross, a little more bought than sold.
  for (std::size_t i = 0; i < seen.size(); ++i) {
    const bool call = seen[i].shown.phase == Phase::closing_call;
    if (call && !closed_out_.at(i) && seen[i].shown.last > 0) {
      wish({.bot = Bot::index_fund,
            .symbol = i,
            .side = random_.chance(0.65) ? Side::buy : Side::sell,
            .quantity = seen[i].round_lot * (10 + random_.lots(40)),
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
    const double a_minute = stirred ? habit.stirred : habit.calm * (1 + std::abs(mood_));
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
  double way = random_.chance(0.55 + (0.2 * mood_)) ? 1 : -1;
  Why why = Why::impulse;
  const double moved =
      std::abs(symbol.lately) > std::abs(symbol.moved) ? symbol.lately : symbol.moved;
  if (told != nullptr) {
    const double shift = shift_of(told->news, at);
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
