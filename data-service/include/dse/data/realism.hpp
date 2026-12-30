#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

/// How much a day of this exchange is like a day of a real one (§ Realism): figures that are known
/// to be alike in real stock markets, worked out from a day's one-minute candles, each with the
/// range in which real ones lie. The exchange measures itself with them when a day is over, and
/// the simulator's test holds it to the same.
namespace dse::data {

/// A symbol's day of continuous trading, by the minute.
struct SymbolDay {
  /// The last price of each minute, and the shares that traded in it.
  std::vector<double> closes;
  std::vector<double> volumes;
  /// Dollars that changed hands.
  double dollars = 0;
  /// The fund that holds the others: in no figure about companies.
  bool fund = false;
};

struct RealismFigure {
  std::string_view id;
  double value = 0;
  double low = 0;
  double high = 0;

  [[nodiscard]] bool within() const noexcept { return value >= low && value <= high; }
};

/// Every figure there is enough of the day for, in the order they are shown.
[[nodiscard]] std::vector<RealismFigure> realism_of(std::span<const SymbolDay> day);

}  // namespace dse::data
