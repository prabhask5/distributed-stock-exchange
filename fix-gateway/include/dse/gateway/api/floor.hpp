#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/sim/firms.hpp"
#include "dse/wire/firms.hpp"

/// The floor (§ Web API): who traded what in each of the last three hundred seconds, which symbol
/// moves the most, and what a firm did that is worth a line. From what the data service pushes and
/// the prices of the gateway's own books; nobody who looks at it costs the exchange a question.
namespace dse::gateway::api {

inline constexpr std::size_t kFloorSeconds = 300;
/// A second is told this long after it began: what traded in it has been recorded and sent by then.
inline constexpr std::int64_t kFloorLag = 3;
inline constexpr std::size_t kFloorEvents = 12;
/// What the small traders are together, as a side of the floor.
inline constexpr std::string_view kSmallTraders = "small-traders";
/// The channel of every symbol together.
inline constexpr std::string_view kEverySymbol = "*";

/// Single-threaded. Times are seconds since the Unix epoch.
class Floor {
 public:
  /// The account `account_id` is the simulated trader known by `bot`; one this version does not
  /// know is on the floor as nobody.
  /// `id` is what its page's address has now; empty for the first of its kind.
  void meet(std::uint64_t account_id, std::string_view bot, std::string_view id = {});
  void traded(const wire::FloorSecond& second);
  /// The last price of a symbol, told as often as it is asked for: `turn` keeps one a second.
  void price(std::string_view symbol, std::int64_t last);

  /// The time. True when another second is to be told, which `last` then is; asked again, it goes
  /// on to the next.
  bool turn(std::int64_t now);
  /// The last second that was told; 0 before the first.
  [[nodiscard]] std::int64_t last() const noexcept { return last_; }

  /// `symbol` or `kEverySymbol`: the last 300 seconds, and the last one alone.
  [[nodiscard]] FloorSnapshot snapshot(std::string_view symbol) const;
  [[nodiscard]] FloorUpdate update(std::string_view symbol) const;
  [[nodiscard]] const FloorNews& news() const noexcept { return news_; }

 private:
  /// The firms in the order of `sim::kFirms`, the small traders together, and people.
  static constexpr std::size_t kSmall = sim::kFirms.size();
  static constexpr std::size_t kPeople = kSmall + 1;
  static constexpr std::size_t kSides = kPeople + 1;
  struct Cell {
    std::uint32_t bought = 0;
    std::uint32_t sold = 0;
    std::uint32_t trades = 0;
  };
  /// What traded in a second; the ring has one more than are shown for each that is yet to be told.
  static constexpr std::size_t kRing = kFloorSeconds + 8;
  struct Second {
    std::int64_t second = 0;
    std::array<Cell, kSides> sides{};
  };
  using Ring = std::array<Second, kRing>;
  struct Prices {
    std::int64_t now = 0;
    /// One a second, the newest last.
    std::deque<std::int64_t> recent;
  };
  struct Biggest {
    std::int64_t second = 0;
    std::int64_t dollars = 0;
  };

  static void add(Ring& ring, std::int64_t second, std::size_t side, const wire::FloorCell& cell);
  [[nodiscard]] static Cell at(const Ring& ring, std::int64_t second, std::size_t side);
  /// The id of a side; none for people.
  [[nodiscard]] std::optional<std::string> id_of(std::size_t side) const;
  [[nodiscard]] const Ring* ring(std::string_view symbol) const;
  void look_for_events();
  void look_for_moves();
  void say(FloorEvent event);

  std::map<std::uint64_t, std::size_t> firms_;
  /// What the page of each firm has in its address, once it is not that of the first of its kind.
  std::array<std::string, sim::kFirms.size()> ids_;
  std::map<std::string, Ring, std::less<>> rings_;
  std::map<std::string, Prices, std::less<>> prices_;
  std::int64_t last_ = 0;
  /// When each firm last traded each symbol, and last traded in a cross.
  std::map<std::string, std::array<std::int64_t, kSides>, std::less<>> traded_at_;
  /// When a line was last made of each firm's beginning with a symbol.
  std::array<std::int64_t, kSides> began_at_{};
  std::int64_t crossed_at_ = 0;
  std::deque<Biggest> biggest_;
  std::int64_t began_ = 0;
  std::int64_t moving_since_ = 0;
  FloorNews news_;
};

[[nodiscard]] FirmKind kind_of(sim::Style style) noexcept;

}  // namespace dse::gateway::api
