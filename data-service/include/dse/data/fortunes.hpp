#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "dse/data/database.hpp"

/// The exchange and everybody on it over time (§ Data service, "Over time"): what each account had
/// made when each trading day began, and what the exchange did on each, for as long as days are
/// kept. A row an account a day, so that a year of it costs little.
namespace dse::data {

/// How often what everybody has made is worked out and said: a minute, in nanoseconds.
inline constexpr std::int64_t kFortunesEvery = 60'000'000'000;
/// Every day of the last two weeks is told; of those before, the first of each day of the calendar,
/// and fewer when that is more than there is room for.
inline constexpr std::int64_t kEveryDayWithin = 14 * std::int64_t{86'400} * 1'000'000'000;
inline constexpr std::size_t kMostPoints = 400;

struct MadeBy {
  std::int64_t at = 0;
  std::int64_t made = 0;
  friend bool operator==(const MadeBy&, const MadeBy&) = default;
};

struct Fortune {
  std::int64_t account_id = 0;
  /// `guest`, `github` or `bot`.
  std::string kind;
  std::string name;
  std::int64_t equity = 0;
  /// Since it was made: for a simulated trader, across every time it began anew.
  std::int64_t made = 0;
  /// How many times it did.
  std::int64_t times_broke = 0;
  /// The oldest first.
  std::vector<MadeBy> days;
  friend bool operator==(const Fortune&, const Fortune&) = default;
};

/// Keeps what everybody has made at `now` for the trading day it is in, unless that day has it
/// already, and the index with it. Inside a transaction of the caller's.
[[nodiscard]] std::expected<void, std::string> keep_fortunes(Database& database, std::int64_t now);

/// Before a simulated trader's cash and shares are set back to what it began with.
[[nodiscard]] std::expected<void, std::string> went_broke(Database& database,
                                                          std::int64_t account_id,
                                                          std::int64_t now);

/// Every simulated trader, and the `people` who were last seen of those who have traded.
[[nodiscard]] std::expected<std::vector<Fortune>, std::string> fortunes(Database& database,
                                                                        std::int64_t now,
                                                                        std::int64_t people);

struct ExchangeDay {
  std::int64_t at = 0;
  std::int64_t trades = 0;
  /// Those with a person on a side.
  std::int64_t with_people = 0;
  /// Sum of price × quantity.
  std::int64_t notional = 0;
  /// When it began, in hundredths of a point.
  std::int64_t index = 0;
  friend bool operator==(const ExchangeDay&, const ExchangeDay&) = default;
};
/// The days that are kept, the oldest first, at most `most` of them; the last one goes on.
[[nodiscard]] std::expected<std::vector<ExchangeDay>, std::string> exchange_days(Database& database,
                                                                                 std::int64_t most);

/// Lets go of what is from before `until`.
[[nodiscard]] std::expected<void, std::string> forget_fortunes(Database& database,
                                                               std::int64_t until);

}  // namespace dse::data
