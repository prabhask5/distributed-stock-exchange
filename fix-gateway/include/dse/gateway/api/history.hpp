#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/api/messages.hpp"
#include "dse/wire/exec.hpp"
#include "dse/wire/rpc.hpp"

/// The history endpoints of the web API (§ Web API): `GET /api/v1/candles`,
/// `/trades`, `/leaderboard`, `/orders` and `/executions`. Each is one page
/// of what the data service keeps (§ Data service), newest first; a page that has
/// more after it says `next`, which is given back as `before` to get them.
/// The structs are the contract, as in `messages.hpp`.
namespace dse::gateway::api {

struct CandleRow {
  /// When the candle starts.
  std::string time;
  std::string open;
  std::string high;
  std::string low;
  std::string close;
  std::int64_t volume = 0;
};

/// The body of `GET /api/v1/candles?symbol=&interval=&from=&to=&before=`.
struct Candles {
  int v = kVersion;
  std::string symbol;
  /// Seconds: 1, 60, 300 or 3600.
  std::uint32_t interval = 0;
  std::vector<CandleRow> candles;
  std::optional<std::string> next;
};

struct TradeRow {
  std::string trade_id;
  std::string time;
  std::string price;
  std::int64_t quantity = 0;
  /// The side that took.
  Side aggressor = Side::buy;
  TradeCondition condition = TradeCondition::regular;
};

/// The body of `GET /api/v1/trades?symbol=&before=`.
struct Trades {
  int v = kVersion;
  std::string symbol;
  std::vector<TradeRow> trades;
  std::optional<std::string> next;
};

/// The body of `GET /api/v1/orders?status=&symbol=&before=`: how each order
/// of the account stands, as the last execution report about it.
struct Orders {
  int v = kVersion;
  std::vector<Exec> orders;
  std::optional<std::string> next;
};

/// The body of `GET /api/v1/executions?before=`: the account's execution reports.
struct Executions {
  int v = kVersion;
  std::vector<Exec> executions;
  std::optional<std::string> next;
};

struct LeaderRow {
  /// From 1.
  std::uint32_t rank = 0;
  std::string name;
  /// `guest` or `github`.
  std::string kind;
  /// Cash and positions at their last prices.
  std::string equity;
  /// The return over the period, in percent with two decimals (`"12.50"`, `"-3.07"`).
  std::string return_percent;
};

/// The body of `GET /api/v1/leaderboard?period=day|week|month|all`.
struct Leaderboard {
  int v = kVersion;
  std::string period;
  /// The first 64, best first.
  std::vector<LeaderRow> rows;
  /// The asker's own place, when it is signed in and on the board.
  std::optional<LeaderRow> own;
  /// How many accounts are on the board.
  std::uint32_t accounts = 0;
  /// When it was worked out; left out before it has been.
  std::optional<std::string> computed_at;
};

/// An execution report as the API writes it, without the names a connection
/// has for its orders. `local` numbers a report of the gateway's own
/// (`exec_id` `G<local>`); `now` is its time when the report has none.
[[nodiscard]] Exec exec_of(const wire::ExecutionReport& report, std::uint64_t local,
                           std::int64_t now);

/// The bodies, from the data service's pages.
[[nodiscard]] Candles candles_of(std::string symbol, std::uint32_t interval,
                                 const wire::HistoryPage& page);
[[nodiscard]] Trades trades_of(std::string symbol, const wire::HistoryPage& page);
[[nodiscard]] Executions executions_of(const wire::HistoryPage& page);
/// The orders of the page that are of `symbol`, or all of them when it is empty.
[[nodiscard]] Orders orders_of(const wire::OrderStatusPage& page, std::string_view symbol);
[[nodiscard]] Leaderboard leaderboard_of(wire::LeaderboardPeriod period,
                                         const wire::LeaderboardPage& page);

[[nodiscard]] std::string write(const Candles& body);
[[nodiscard]] std::string write(const Trades& body);
[[nodiscard]] std::string write(const Orders& body);
[[nodiscard]] std::string write(const Executions& body);
[[nodiscard]] std::string write(const Leaderboard& body);

/// What a share of a position cost on average, to the nearest ten-thousandth
/// of a dollar; none for a position of no shares.
[[nodiscard]] std::optional<std::string> average_cost(std::int64_t quantity, std::int64_t cost);
[[nodiscard]] Side side_of(wire::Side side) noexcept;
/// Hundredths of a percent as the API writes them: `"12.50"`, `"-3.07"`.
[[nodiscard]] std::string percent_text(std::int64_t hundredths);
[[nodiscard]] TradeCondition condition_of(wire::TradeCondition condition) noexcept;
/// A time as the API writes it: RFC 3339 in UTC with microseconds.
[[nodiscard]] std::string time_text(std::int64_t unix_nanoseconds);
/// A time as a client writes it, in Unix nanoseconds: as `time_text` has it,
/// with any fraction of a second or none.
[[nodiscard]] std::optional<std::int64_t> read_time(std::string_view text);
/// The value of `name` in a request's query (`a=1&b=x%3Ay`), decoded.
[[nodiscard]] std::optional<std::string> query_value(std::string_view query, std::string_view name);

}  // namespace dse::gateway::api
