#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "dse/data/database.hpp"
#include "dse/data/ledger.hpp"

/// What has happened, read back a page at a time, newest first (§ Data service):
/// candles, day statistics, prints, an account's executions, and the latest
/// state of its orders. For a read connection.
namespace dse::data {

/// Rows with a time in [from_time, to_time), in Unix nanoseconds; a
/// `to_time` of 0 is no upper bound. `cursor` is the `next_cursor` of the
/// page before, 0 for the first.
struct Window {
  std::int64_t from_time = 0;
  std::int64_t to_time = 0;
  std::uint64_t cursor = 0;
};

template <class Row>
struct Page {
  std::vector<Row> rows;
  /// What to ask the next page with; 0 when this is the last.
  std::uint64_t next_cursor = 0;
};

struct CandleRow {
  std::int64_t start_time = 0;
  std::int64_t open = 0;
  std::int64_t high = 0;
  std::int64_t low = 0;
  std::int64_t close = 0;
  std::int64_t volume = 0;
  std::int64_t notional = 0;

  friend bool operator==(const CandleRow&, const CandleRow&) = default;
};

struct TradeRow {
  std::int64_t trade_id = 0;
  std::int64_t time = 0;
  std::int64_t price = 0;
  std::int64_t quantity = 0;
  std::int64_t aggressor = 0;
  std::int64_t condition = 0;

  friend bool operator==(const TradeRow&, const TradeRow&) = default;
};

/// Whether candles of this many seconds are kept.
[[nodiscard]] bool is_candle_interval(std::int64_t interval_seconds) noexcept;

/// A symbol's candles of one interval, by their start.
[[nodiscard]] std::expected<Page<CandleRow>, std::string> candles(Database& database,
                                                                  std::string_view symbol,
                                                                  std::int64_t interval_seconds,
                                                                  const Window& window,
                                                                  std::size_t limit);

/// A symbol's trading days, by their start.
[[nodiscard]] std::expected<Page<CandleRow>, std::string> day_stats(Database& database,
                                                                    std::string_view symbol,
                                                                    const Window& window,
                                                                    std::size_t limit);

/// A symbol's prints.
[[nodiscard]] std::expected<Page<TradeRow>, std::string> trades(Database& database,
                                                                std::string_view symbol,
                                                                const Window& window,
                                                                std::size_t limit);

/// An account's execution reports, with those of the guests merged into it;
/// of one symbol, or of all when `symbol` is empty.
[[nodiscard]] std::expected<Page<Execution>, std::string> executions(Database& database,
                                                                     std::int64_t account_id,
                                                                     std::string_view symbol,
                                                                     const Window& window,
                                                                     std::size_t limit);

/// The latest state of an account's orders, each as the last report that
/// changed it, by order id from the lowest; of its open orders only, or of
/// all. With those of the guests merged into the account.
[[nodiscard]] std::expected<Page<Execution>, std::string> order_status(Database& database,
                                                                       std::int64_t account_id,
                                                                       bool open_only,
                                                                       std::uint64_t cursor,
                                                                       std::size_t limit);

/// Every account's open orders in a market, as `order_status` gives them, each with the gateway
/// that holds the lease of its account now, or the one it came from when none does.
[[nodiscard]] std::expected<Page<Execution>, std::string> open_orders(Database& database,
                                                                      std::uint16_t market_id,
                                                                      std::uint64_t cursor,
                                                                      std::size_t limit);

/// The greatest of the numbers a market's recorded reports and market data have (`report_seq`,
/// `stream_seq`, `market_seq`); 0 when nothing of it is recorded.
[[nodiscard]] std::expected<std::uint64_t, std::string> recorded(Database& database,
                                                                 std::uint16_t market_id);

}  // namespace dse::data
