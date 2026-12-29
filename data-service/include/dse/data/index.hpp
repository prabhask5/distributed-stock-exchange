#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include "dse/data/database.hpp"

namespace dse::data {

/// The index (§ News): what all companies are worth at their last prices, 1,000 for what they were
/// worth when they came into it. In hundredths of a point.
struct Index {
  std::int64_t value = 0;
  /// At the last close.
  std::int64_t close = 0;

  /// How far it is from the close, in hundredths of a percent.
  [[nodiscard]] std::int64_t change_bp() const noexcept {
    return close == 0 ? 0 : (value - close) * 10'000 / close;
  }
};
[[nodiscard]] std::expected<Index, std::string> index_of(Database& database);

}  // namespace dse::data
