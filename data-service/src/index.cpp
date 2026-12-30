#include "dse/data/index.hpp"

#include <cmath>
#include <utility>

namespace dse::data {

using Error = std::unexpected<std::string>;

std::expected<Index, std::string> index_of(Database& database) {
  auto worth = database.prepare(
      "SELECT SUM(c.shares * CASE WHEN COALESCE(p.last, 0) > 0 THEN p.last"
      "  ELSE COALESCE(p.previous_close, c.base) END),"
      " SUM(c.shares * COALESCE(p.previous_close, c.base)), SUM(c.shares * c.base)"
      " FROM companies c LEFT JOIN last_prices p ON p.symbol = c.symbol WHERE c.fund = 0"
      " AND c.status != 2");
  if (!worth) {
    return Error(std::move(worth.error()));
  }
  const auto row = worth->step();
  if (!row) {
    return Error(row.error());
  }
  Index index;
  if (*row && worth->integer(2) > 0) {
    constexpr double kPoints = 100'000;
    const auto base = static_cast<double>(worth->integer(2));
    index.value = std::llround(static_cast<double>(worth->integer(0)) / base * kPoints);
    index.close = std::llround(static_cast<double>(worth->integer(1)) / base * kPoints);
  }
  return index;
}

}  // namespace dse::data
