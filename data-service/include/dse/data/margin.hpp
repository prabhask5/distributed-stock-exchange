#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "dse/data/database.hpp"

namespace dse::data {

/// How often it is looked at who owes too much: 5 s, in nanoseconds.
inline constexpr std::int64_t kMarginEvery = 5'000'000'000;

/// An account that owes money or shares and has less of its own than § Gateway, "Borrowing" asks:
/// a quarter of the shares it has and three tenths of those it owes.
struct MarginCall {
  std::int64_t account_id = 0;
  std::int64_t equity = 0;
  std::int64_t needed = 0;
  /// The gateway that has the account; 0 for none.
  std::int64_t gateway_id = 0;
  friend bool operator==(const MarginCall&, const MarginCall&) = default;
};
[[nodiscard]] std::expected<std::vector<MarginCall>, std::string> margin_calls(Database& database,
                                                                               std::int64_t now);

}  // namespace dse::data
