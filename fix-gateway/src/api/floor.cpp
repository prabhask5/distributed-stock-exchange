#include "dse/gateway/api/floor.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/reference.hpp"

namespace dse::gateway::api {
namespace {

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kPricesPerDollar = 10'000;
/// A firm that has left a symbol alone this long begins with it anew.
constexpr std::int64_t kQuiet = 120;
/// And one line of a firm's beginnings a minute: when many symbols move, it begins with all of
/// them.
constexpr std::int64_t kBetweenBeginnings = 60;
/// The half minute a move is looked for in, and what counts as one.
constexpr std::size_t kMoveSeconds = 30;
constexpr double kMove = 0.01;
/// Another symbol is the one that moves the most when it has moved this many times as far, and not
/// sooner than this after the last change: a page that follows it is not to flicker.
constexpr double kFarther = 1.25;
constexpr std::int64_t kStays = 60;
/// Of whose trades a line is made when they begin, and when they are large: the others' are what
/// goes on all the time.
[[nodiscard]] bool begins(sim::Style style) {
  return style == sim::Style::momentum || style == sim::Style::contrarian ||
         style == sim::Style::steady;
}

[[nodiscard]] std::string percent(double change) {
  return percent_text(static_cast<std::int64_t>(std::llround(change * 10'000)));
}

[[nodiscard]] std::uint32_t dollars(std::int64_t notional) {
  return static_cast<std::uint32_t>(std::min<std::int64_t>(
      notional / kPricesPerDollar, std::numeric_limits<std::uint32_t>::max()));
}

[[nodiscard]] std::uint32_t sum(std::uint32_t a, std::uint32_t b) {
  const std::uint64_t both = std::uint64_t{a} + b;
  return static_cast<std::uint32_t>(
      std::min<std::uint64_t>(both, std::numeric_limits<std::uint32_t>::max()));
}

[[nodiscard]] std::optional<std::string> name_of(std::string_view symbol) {
  return symbol == kEverySymbol ? std::nullopt : std::optional{std::string{symbol}};
}

[[nodiscard]] double change(std::int64_t from, std::int64_t to) {
  return (static_cast<double>(to) / static_cast<double>(from)) - 1;
}

}  // namespace

FirmKind kind_of(sim::Style style) noexcept {
  switch (style) {
    case sim::Style::market_maker:
      return FirmKind::market_maker;
    case sim::Style::patient:
      return FirmKind::patient;
    case sim::Style::impulsive:
      return FirmKind::impulsive;
    case sim::Style::momentum:
      return FirmKind::momentum;
    case sim::Style::contrarian:
      return FirmKind::contrarian;
    case sim::Style::auctions:
      return FirmKind::auctions;
    case sim::Style::steady:
      return FirmKind::steady;
    case sim::Style::pairs:
      return FirmKind::pairs;
    case sim::Style::high_speed:
      return FirmKind::high_speed;
    case sim::Style::news:
      return FirmKind::news;
    case sim::Style::index_fund:
      return FirmKind::index_fund;
    case sim::Style::short_seller:
      return FirmKind::short_seller;
    case sim::Style::activist:
      return FirmKind::activist;
    case sim::Style::world_events:
      return FirmKind::world_events;
    case sim::Style::value:
      return FirmKind::value;
    case sim::Style::growth:
      return FirmKind::growth;
    case sim::Style::big_blocks:
      return FirmKind::big_blocks;
    case sim::Style::cautious:
      return FirmKind::cautious;
    case sim::Style::takeovers:
      return FirmKind::takeovers;
    case sim::Style::leveraged:
      return FirmKind::leveraged;
    case sim::Style::machine:
      return FirmKind::machine;
    case sim::Style::giant:
      return FirmKind::giant;
  }
  return FirmKind::market_maker;
}

void Floor::meet(std::uint64_t account_id, std::string_view bot) {
  const auto* const firm = std::ranges::find(sim::kFirms, bot, &sim::FirmName::bot);
  if (firm != sim::kFirms.end()) {
    firms_[account_id] = static_cast<std::size_t>(firm - sim::kFirms.begin());
  } else if (bot.starts_with("small-")) {
    firms_[account_id] = kSmall;
  }
}

void Floor::add(Ring& ring, std::int64_t second, std::size_t side, const wire::FloorCell& cell) {
  Second& kept = ring.at(static_cast<std::size_t>(second) % kRing);
  if (kept.second != second) {
    kept = {.second = second};
  }
  Cell& of = kept.sides.at(side);
  of.bought = sum(of.bought, dollars(cell.bought()));
  of.sold = sum(of.sold, dollars(cell.sold()));
  of.trades = sum(of.trades, cell.trades());
}

void Floor::traded(const wire::FloorSecond& second) {
  // One from before what is shown, or from another clock, has no place in the ring.
  if (second.second() <= 0 ||
      (last_ != 0 &&
       (second.second() <= last_ - static_cast<std::int64_t>(kFloorSeconds) ||
        second.second() > last_ + static_cast<std::int64_t>(kRing - kFloorSeconds)))) {
    return;
  }
  for (const wire::FloorCell& cell : second.cells()) {
    std::size_t side = kPeople;
    if (cell.account_id() != 0) {
      const auto firm = firms_.find(cell.account_id());
      if (firm == firms_.end()) {
        continue;
      }
      side = firm->second;
    }
    add(rings_[cell.symbol().c_str()], second.second(), side, cell);
    add(rings_[std::string{kEverySymbol}], second.second(), side, cell);
  }
}

void Floor::price(std::string_view symbol, std::int64_t last) {
  const auto known = prices_.find(symbol);
  (known != prices_.end() ? known->second : prices_[std::string{symbol}]).now = last;
}

Floor::Cell Floor::at(const Ring& ring, std::int64_t second, std::size_t side) {
  const Second& kept = ring.at(static_cast<std::size_t>(second) % kRing);
  return kept.second == second ? kept.sides.at(side) : Cell{};
}

std::optional<std::string> Floor::id_of(std::size_t side) {
  if (side == kPeople) {
    return std::nullopt;
  }
  return std::string{side == kSmall ? kSmallTraders : sim::kFirms.at(side).id};
}

const Floor::Ring* Floor::ring(std::string_view symbol) const {
  const auto found = rings_.find(symbol);
  return found == rings_.end() ? nullptr : &found->second;
}

bool Floor::turn(std::int64_t now) {
  const std::int64_t due = now - kFloorLag;
  if (due <= last_) {
    return false;
  }
  if (last_ == 0 || due - last_ > static_cast<std::int64_t>(kFloorSeconds)) {
    // The first, or after a clock was set.
    last_ = due - 1;
    began_ = began_ == 0 ? due : began_;
  }
  ++last_;
  for (auto& [symbol, prices] : prices_) {
    if (prices.now > 0) {
      prices.recent.push_back(prices.now);
      if (prices.recent.size() > kFloorSeconds + 1) {
        prices.recent.pop_front();
      }
    }
  }
  look_for_events();
  look_for_moves();
  return true;
}

void Floor::say(FloorEvent event) {
  event.time = time_text(last_ * kSecond);
  news_.events.insert(news_.events.begin(), std::move(event));
  if (news_.events.size() > kFloorEvents) {
    news_.events.pop_back();
  }
}

void Floor::look_for_events() {
  std::optional<std::string> pair_bought;
  std::optional<std::string> pair_sold;
  std::uint32_t crossed = 0;
  std::size_t crosser = 0;
  std::size_t pairer = 0;
  struct Large {
    std::size_t firm = 0;
    std::string symbol;
    Side side = Side::buy;
    std::int64_t dollars = 0;
  };
  Large largest;
  for (const auto& [symbol, ring] : rings_) {
    if (symbol == kEverySymbol) {
      continue;
    }
    auto& traded_at = traded_at_[symbol];
    for (std::size_t firm = 0; firm < kSmall; ++firm) {
      const Cell cell = at(ring, last_, firm);
      if (cell.trades == 0) {
        continue;
      }
      const sim::FirmName& name = sim::kFirms.at(firm);
      const Side side = cell.bought >= cell.sold ? Side::buy : Side::sell;
      // What it traded before this gateway looked is not known: nothing begins at once.
      const bool anew = last_ - traded_at.at(firm) > kQuiet && last_ - began_ > kQuiet;
      traded_at.at(firm) = last_;
      if (name.style == sim::Style::auctions) {
        ++crossed;
        crosser = firm;
        continue;
      }
      if (name.style == sim::Style::pairs) {
        if (anew) {
          pairer = firm;
          (side == Side::buy ? pair_bought : pair_sold) = symbol;
        }
        continue;
      }
      if (begins(name.style) && anew && last_ - began_at_.at(firm) >= kBetweenBeginnings) {
        began_at_.at(firm) = last_;
        say({.firm = std::string{name.id},
             .kind = FloorEventKind::began,
             .symbol = symbol,
             .side = side});
      }
      const std::int64_t much = std::max(cell.bought, cell.sold);
      if (name.style != sim::Style::market_maker && much > largest.dollars) {
        largest = {.firm = firm, .symbol = symbol, .side = side, .dollars = much};
      }
    }
  }
  if (pair_bought && pair_sold) {
    say({.firm = std::string{sim::kFirms.at(pairer).id},
         .kind = FloorEventKind::paired,
         .symbol = pair_bought,
         .side = Side::buy,
         .sold = pair_sold});
  }
  if (crossed > 0) {
    if (last_ - crossed_at_ > kQuiet) {
      say({.firm = std::string{sim::kFirms.at(crosser).id},
           .kind = FloorEventKind::crossed,
           .symbols = crossed});
    }
    crossed_at_ = last_;
  }
  // The largest of a sliding five minutes: a queue whose amounts only go down.
  while (!biggest_.empty() &&
         biggest_.front().second <= last_ - static_cast<std::int64_t>(kFloorSeconds)) {
    biggest_.pop_front();
  }
  if (largest.dollars > 0) {
    const bool most = biggest_.empty() || largest.dollars > biggest_.front().dollars;
    while (!biggest_.empty() && biggest_.back().dollars <= largest.dollars) {
      biggest_.pop_back();
    }
    biggest_.push_back({.second = last_, .dollars = largest.dollars});
    if (most && last_ - began_ > static_cast<std::int64_t>(kFloorSeconds)) {
      say({.firm = std::string{sim::kFirms.at(largest.firm).id},
           .kind = FloorEventKind::large,
           .symbol = largest.symbol,
           .side = largest.side,
           .dollars = largest.dollars});
    }
  }
}

void Floor::look_for_moves() {
  const auto over_all = [](const Prices& prices) {
    return prices.recent.size() < 2 ? 0 : change(prices.recent.front(), prices.recent.back());
  };
  std::string farthest;
  double most = 0;
  for (const auto& [symbol, prices] : prices_) {
    if (const double moved = over_all(prices); std::abs(moved) > std::abs(most)) {
      farthest = symbol;
      most = moved;
    }
  }
  if (news_.moving && news_.moving->symbol != farthest) {
    const double still = over_all(prices_[news_.moving->symbol]);
    if (last_ - moving_since_ < kStays || std::abs(most) < std::abs(still) * kFarther) {
      farthest = news_.moving->symbol;
      most = still;
    }
  }
  if (farthest.empty()) {
    return;
  }
  if (!news_.moving || news_.moving->symbol != farthest) {
    moving_since_ = last_;
  }
  FloorMoving moving{.symbol = farthest,
                     .change_percent = percent(most),
                     .moved_at = std::nullopt,
                     .moved_percent = std::nullopt};
  // The half minute that took it the farthest, and in it the second it was halfway.
  const std::deque<std::int64_t>& recent = prices_[farthest].recent;
  double sharpest = 0;
  std::size_t from = 0;
  for (std::size_t i = 0; i + kMoveSeconds < recent.size(); ++i) {
    if (const double moved = change(recent[i], recent[i + kMoveSeconds]);
        std::abs(moved) > std::abs(sharpest)) {
      sharpest = moved;
      from = i;
    }
  }
  if (std::abs(sharpest) >= kMove) {
    std::size_t i = from;
    while (i < from + kMoveSeconds &&
           std::abs(change(recent[from], recent[i])) < std::abs(sharpest) / 2) {
      ++i;
    }
    moving.moved_at =
        time_text((last_ - static_cast<std::int64_t>(recent.size() - 1 - i)) * kSecond);
    moving.moved_percent = percent(sharpest);
  }
  news_.moving = std::move(moving);
}

FloorSnapshot Floor::snapshot(std::string_view symbol) const {
  FloorSnapshot body{.symbol = name_of(symbol), .time = time_text(last_ * kSecond)};
  if (const auto known = prices_.find(symbol); known != prices_.end()) {
    // One more is kept than is shown: what the first change is counted from.
    const std::deque<std::int64_t>& recent = known->second.recent;
    std::vector<std::string>& prices = body.prices.emplace();
    for (std::size_t i = recent.size() > kFloorSeconds ? 1 : 0; i < recent.size(); ++i) {
      prices.push_back(price_text(recent[i]));
    }
  }
  const Ring* const kept = ring(symbol);
  for (std::size_t side = 0; side < kSides; ++side) {
    FloorSide shown;
    shown.firm = id_of(side);
    for (std::size_t i = 0; i < kFloorSeconds; ++i) {
      const std::int64_t second = last_ - static_cast<std::int64_t>(kFloorSeconds - 1 - i);
      const Cell cell = kept != nullptr && second > 0 ? at(*kept, second, side) : Cell{};
      shown.bought.push_back(cell.bought);
      shown.sold.push_back(cell.sold);
      shown.trades.push_back(cell.trades);
    }
    body.sides.push_back(std::move(shown));
  }
  return body;
}

FloorUpdate Floor::update(std::string_view symbol) const {
  FloorUpdate body{.symbol = name_of(symbol), .time = time_text(last_ * kSecond)};
  if (const auto known = prices_.find(symbol);
      known != prices_.end() && !known->second.recent.empty()) {
    body.price = price_text(known->second.recent.back());
  }
  if (const Ring* const kept = ring(symbol); kept != nullptr) {
    for (std::size_t side = 0; side < kSides; ++side) {
      if (const Cell cell = at(*kept, last_, side); cell.trades > 0) {
        body.sides.push_back({.firm = id_of(side),
                              .bought = cell.bought,
                              .sold = cell.sold,
                              .trades = cell.trades});
      }
    }
  }
  return body;
}

}  // namespace dse::gateway::api
