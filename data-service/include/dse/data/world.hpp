#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "dse/data/database.hpp"
#include "dse/data/index.hpp"
#include "dse/wire/news.hpp"

/// The world around the companies (§ News) as the database has it: the headlines, the index, the
/// pauses of the whole market, the records, and the day that is over.
namespace dse::data {

/// The last headlines a gateway is told of again when another data service leads, and how long
/// they are kept: 30 days, in nanoseconds.
inline constexpr std::int64_t kHeadlinesTold = 64;
inline constexpr std::int64_t kHeadlinesKept = 30 * std::int64_t{86'400} * 1'000'000'000;

/// Keeps a headline, out at `now`, inside a transaction of the caller's; false when one with its id
/// is there already.
[[nodiscard]] std::expected<bool, std::string> keep_headline(Database& database,
                                                             const wire::Headline& headline,
                                                             std::int64_t now);
/// The newest `most`, the oldest of them first.
[[nodiscard]] std::expected<std::vector<wire::Headline>, std::string> headlines(Database& database,
                                                                                std::int64_t most);

/// § Market rules, "The whole market": how far the index is to have fallen for each level.
inline constexpr std::int64_t kLevels = 3;
[[nodiscard]] std::int64_t fall_of_level(std::int64_t level) noexcept;

struct Pause {
  std::int64_t trading_day = 0;
  std::int64_t level = 0;
  std::int64_t at = 0;
  /// 0 when trading does not go on that day.
  std::int64_t until = 0;
  std::int64_t fell_bp = 0;

  friend bool operator==(const Pause&, const Pause&) = default;
};
/// The pause that goes on, if there is one.
[[nodiscard]] std::expected<std::optional<Pause>, std::string> pause_now(Database& database);
/// The highest level reached on a trading day; 0 for none.
[[nodiscard]] std::expected<std::int64_t, std::string> level_of(Database& database,
                                                                std::int64_t trading_day);
[[nodiscard]] std::expected<void, std::string> begin_pause(Database& database, const Pause& pause);
[[nodiscard]] std::expected<void, std::string> end_pause(Database& database);

/// What there is a record of (§ News, records).
enum class Record : std::uint8_t {
  /// Trades.
  busiest_second = 1,
  busiest_minute,
  /// Price × quantity of one trade.
  largest_trade,
  /// What a trader made in a day, and lost.
  best_day,
  worst_day,
  /// The index, and what a company rose or fell in a day, in hundredths of a percent.
  highest_index,
  biggest_rise,
  biggest_fall,
};
struct RecordRow {
  Record record = Record::busiest_second;
  std::int64_t value = 0;
  std::int64_t at = 0;
  std::int64_t before = 0;
  std::string trader;
  std::string symbol;

  friend bool operator==(const RecordRow&, const RecordRow&) = default;
};
[[nodiscard]] std::expected<std::vector<RecordRow>, std::string> records(Database& database);
/// Keeps `row` if it beats what is there, with what was; whether it did.
[[nodiscard]] std::expected<bool, std::string> beat(Database& database, const RecordRow& row);

/// The last trading day that is over at `now` and had a trade.
[[nodiscard]] std::expected<std::optional<wire::DayReport>, std::string> last_day_report(
    Database& database, std::int64_t now);

}  // namespace dse::data
