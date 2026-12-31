#include "dse/data/history.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <utility>

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

/// The columns of `executions` in the order of `Execution`'s members, for alias `e`.
constexpr std::string_view kExecutionColumns =
    "e.market_id, e.report_seq, e.market_seq, e.stream_seq, e.time, e.gateway_id, e.account_id,"
    " e.client_order_id, e.original_client_order_id, e.order_id, e.exec_id, e.exec_type,"
    " e.order_status, e.reject_reason, e.symbol, e.side, e.type, e.time_in_force, e.price,"
    " e.stop_price, e.quantity, e.last_price, e.last_quantity, e.cumulative_quantity,"
    " e.leaves_quantity, e.cumulative_notional, e.trade_id, e.aggressor, e.trade_condition,"
    " e.affected_orders, e.fee, e.display, e.display_quantity";
constexpr int kExecutionColumnCount = 33;

/// The same of an order `o` as it is now, from the last report `e` about it or, when that was not
/// kept (a simulated trader's, `Ledger::apply`), from the order: what it has of its last trade and
/// of the request it answered is then 0.
constexpr std::string_view kOrderColumns =
    "o.market_id, o.updated_seq, COALESCE(e.market_seq, 0), COALESCE(e.stream_seq, 0),"
    " o.updated_time, COALESCE(e.gateway_id, o.gateway_id), o.account_id,"
    " COALESCE(e.client_order_id, o.client_order_id), COALESCE(e.original_client_order_id, 0),"
    " o.order_id, COALESCE(e.exec_id, 0), COALESCE(e.exec_type, 0), o.status,"
    " COALESCE(e.reject_reason, 0), o.symbol, o.side, o.type, o.time_in_force, o.price,"
    " o.stop_price, o.quantity, COALESCE(e.last_price, 0), COALESCE(e.last_quantity, 0),"
    " o.cumulative_quantity, o.leaves_quantity, o.cumulative_notional, COALESCE(e.trade_id, 0),"
    " COALESCE(e.aggressor, 0), COALESCE(e.trade_condition, 0), COALESCE(e.affected_orders, 0),"
    " COALESCE(e.fee, 0), COALESCE(e.display, o.display),"
    " COALESCE(e.display_quantity, o.display_quantity)";

/// The account and the guests merged into it.
constexpr std::string_view kMembers =
    "(SELECT ?1 UNION SELECT account_id FROM accounts WHERE merged_into = ?1)";

Execution execution_of(const Statement& row) {
  Execution e;
  int column = 0;
  for (std::int64_t* const field :
       {&e.market_id, &e.report_seq, &e.market_seq, &e.stream_seq, &e.time, &e.gateway_id,
        &e.account_id, &e.client_order_id, &e.original_client_order_id, &e.order_id, &e.exec_id,
        &e.exec_type, &e.order_status, &e.reject_reason}) {
    *field = row.integer(column++);
  }
  e.symbol = row.text(column++);
  for (std::int64_t* const field :
       {&e.side, &e.type, &e.time_in_force, &e.price, &e.stop_price, &e.quantity, &e.last_price,
        &e.last_quantity, &e.cumulative_quantity, &e.leaves_quantity, &e.cumulative_notional,
        &e.trade_id, &e.aggressor, &e.trade_condition, &e.affected_orders, &e.fee, &e.display,
        &e.display_quantity}) {
    *field = row.integer(column++);
  }
  return e;
}

std::int64_t upper(const Window& window) noexcept {
  return window.to_time == 0 ? std::numeric_limits<std::int64_t>::max() : window.to_time;
}

/// Steps through `rows`, keeping `limit` of them; one more says another page follows.
template <class Row, class Read>
std::expected<bool, std::string> take(Statement& rows, std::size_t limit, std::vector<Row>& into,
                                      Read read) {
  while (true) {
    const auto more = rows.step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return false;
    }
    if (into.size() == limit) {
      return true;
    }
    into.push_back(read(rows));
  }
}

std::expected<Page<CandleRow>, std::string> bars(Database& database, const std::string& sql,
                                                 std::string_view symbol, std::int64_t interval,
                                                 const Window& window, std::size_t limit) {
  auto rows = database.prepare(sql);
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  // Newest first: a page continues below the start of the last candle of the one before.
  const std::int64_t below =
      window.cursor == 0 ? upper(window)
                         : std::min(upper(window), static_cast<std::int64_t>(window.cursor));
  rows->bind(1, symbol)
      .bind(2, window.from_time)
      .bind(3, below)
      .bind(4, static_cast<std::int64_t>(limit) + 1)
      .bind(5, interval);
  Page<CandleRow> page;
  const auto more = take(*rows, limit, page.rows, [](const Statement& row) {
    return CandleRow{row.integer(0), row.integer(1), row.integer(2), row.integer(3),
                     row.integer(4), row.integer(5), row.integer(6)};
  });
  if (!more) {
    return Error(more.error());
  }
  if (*more) {
    page.next_cursor = static_cast<std::uint64_t>(page.rows.back().start_time);
  }
  return page;
}

}  // namespace

bool is_candle_interval(std::int64_t interval_seconds) noexcept {
  return std::ranges::find(kCandleIntervals, interval_seconds) != kCandleIntervals.end();
}

std::expected<Page<CandleRow>, std::string> candles(Database& database, std::string_view symbol,
                                                    std::int64_t interval_seconds,
                                                    const Window& window, std::size_t limit) {
  return bars(database,
              "SELECT start_time, open, high, low, close, volume, notional FROM candles"
              " WHERE symbol = ?1 AND interval_seconds = ?5 AND start_time >= ?2"
              " AND start_time < ?3 ORDER BY start_time DESC LIMIT ?4",
              symbol, interval_seconds, window, limit);
}

std::expected<Page<CandleRow>, std::string> day_stats(Database& database, std::string_view symbol,
                                                      const Window& window, std::size_t limit) {
  return bars(database,
              "SELECT start_time, open, high, low, close, volume, notional FROM day_stats"
              " WHERE symbol = ?1 AND start_time >= ?2 AND start_time < ?3 AND ?5 = 0"
              " ORDER BY start_time DESC LIMIT ?4",
              symbol, 0, window, limit);
}

std::expected<Page<TradeRow>, std::string> trades(Database& database, std::string_view symbol,
                                                  const Window& window, std::size_t limit) {
  // A market's trade ids rise with time, and a symbol is one market's.
  auto rows = database.prepare(
      "SELECT trade_id, time, price, quantity, aggressor, condition FROM trades"
      " WHERE symbol = ?1 AND time >= ?2 AND time < ?3 AND trade_id < ?4"
      " ORDER BY trade_id DESC LIMIT ?5");
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  rows->bind(1, symbol)
      .bind(2, window.from_time)
      .bind(3, upper(window))
      .bind(4, window.cursor == 0 ? std::numeric_limits<std::int64_t>::max()
                                  : static_cast<std::int64_t>(window.cursor))
      .bind(5, static_cast<std::int64_t>(limit) + 1);
  Page<TradeRow> page;
  const auto more = take(*rows, limit, page.rows, [](const Statement& row) {
    return TradeRow{row.integer(0), row.integer(1), row.integer(2),
                    row.integer(3), row.integer(4), row.integer(5)};
  });
  if (!more) {
    return Error(more.error());
  }
  if (*more) {
    page.next_cursor = static_cast<std::uint64_t>(page.rows.back().trade_id);
  }
  return page;
}

std::expected<Page<Execution>, std::string> executions(Database& database, std::int64_t account_id,
                                                       std::string_view symbol,
                                                       const Window& window, std::size_t limit) {
  // Newest first, and among reports of one moment the later market and
  // number first. A cursor names the last report of the page before, by its
  // market (the high 16 bits) and its number in that market.
  std::int64_t before_time = upper(window);
  std::int64_t before_market = 0;
  std::int64_t before_seq = 0;
  if (window.cursor != 0) {
    before_market = static_cast<std::int64_t>(window.cursor >> 48U);
    before_seq = static_cast<std::int64_t>(window.cursor & ((std::uint64_t{1} << 48U) - 1));
    auto last =
        database.prepare("SELECT time FROM executions WHERE market_id = ? AND report_seq = ?");
    if (!last) {
      return Error(std::move(last.error()));
    }
    const auto found = last->bind(1, before_market).bind(2, before_seq).step();
    if (!found) {
      return Error(found.error());
    }
    if (!*found) {
      return Page<Execution>{};
    }
    before_time = last->integer(0);
  }
  auto rows = database.prepare(
      std::format("SELECT {} FROM executions e WHERE e.account_id IN {} AND e.time >= ?2"
                  " AND (e.time, e.market_id, e.report_seq) < (?3, ?4, ?5) AND e.time < ?6"
                  " AND (?7 = '' OR e.symbol = ?7)"
                  " ORDER BY e.time DESC, e.market_id DESC, e.report_seq DESC LIMIT ?8",
                  kExecutionColumns, kMembers));
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  rows->bind(1, account_id).bind(2, window.from_time).bind(3, before_time);
  if (window.cursor == 0) {
    // No report is at or past these: the whole of the last moment is before them.
    rows->bind(4, std::numeric_limits<std::int64_t>::max())
        .bind(5, std::numeric_limits<std::int64_t>::max());
  } else {
    rows->bind(4, before_market).bind(5, before_seq);
  }
  rows->bind(6, upper(window)).bind(7, symbol).bind(8, static_cast<std::int64_t>(limit) + 1);
  Page<Execution> page;
  const auto more = take(*rows, limit, page.rows, execution_of);
  if (!more) {
    return Error(more.error());
  }
  if (*more) {
    const Execution& last = page.rows.back();
    page.next_cursor = (static_cast<std::uint64_t>(last.market_id) << 48U) |
                       static_cast<std::uint64_t>(last.report_seq);
  }
  return page;
}

std::expected<Page<Execution>, std::string> order_status(Database& database,
                                                         std::int64_t account_id, bool open_only,
                                                         std::uint64_t cursor, std::size_t limit) {
  auto rows = database.prepare(
      std::format("SELECT {} FROM orders o LEFT JOIN executions e ON e.market_id = o.market_id"
                  " AND e.report_seq = o.updated_seq WHERE o.account_id IN {} AND o.order_id > ?2"
                  "{} ORDER BY o.order_id LIMIT ?3",
                  kOrderColumns, kMembers,
                  // Written out, so that SQLite sees that its index of open orders serves.
                  open_only ? " AND o.status IN (0, 1)" : ""));
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  rows->bind(1, account_id)
      .bind(2, static_cast<std::int64_t>(cursor))
      .bind(3, static_cast<std::int64_t>(limit) + 1);
  Page<Execution> page;
  const auto more = take(*rows, limit, page.rows, execution_of);
  if (!more) {
    return Error(more.error());
  }
  if (*more) {
    page.next_cursor = static_cast<std::uint64_t>(page.rows.back().order_id);
  }
  return page;
}

std::expected<Page<Execution>, std::string> open_orders(Database& database, std::uint16_t market_id,
                                                        std::uint64_t cursor, std::size_t limit) {
  // A market's order ids are its id in the high 16 bits and a number: a range of the key.
  const auto first = static_cast<std::uint64_t>(market_id) << 48U;
  auto rows = database.prepare(std::format(
      "SELECT {}, COALESCE((SELECT l.gateway_id FROM leases l WHERE l.account_id ="
      " COALESCE((SELECT a.merged_into FROM accounts a WHERE a.account_id = o.account_id),"
      " o.account_id)), o.gateway_id)"
      " FROM orders o LEFT JOIN executions e ON e.market_id = o.market_id"
      " AND e.report_seq = o.updated_seq"
      " WHERE o.order_id > ?1 AND o.order_id < ?2 AND o.status IN (0, 1)"
      " ORDER BY o.order_id LIMIT ?3",
      kOrderColumns));
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  rows->bind(1, static_cast<std::int64_t>(std::max(cursor, first)))
      .bind(2, static_cast<std::int64_t>(first + (std::uint64_t{1} << 48U)))
      .bind(3, static_cast<std::int64_t>(limit) + 1);
  Page<Execution> page;
  const auto more = take(*rows, limit, page.rows, [](const Statement& row) {
    Execution order = execution_of(row);
    order.gateway_id = row.integer(kExecutionColumnCount);
    return order;
  });
  if (!more) {
    return Error(more.error());
  }
  if (*more) {
    page.next_cursor = static_cast<std::uint64_t>(page.rows.back().order_id);
  }
  return page;
}

std::expected<std::uint64_t, std::string> recorded(Database& database, std::uint16_t market_id) {
  auto row = database.prepare(
      "SELECT MAX(COALESCE((SELECT MAX(report_seq, md_stream_seq) FROM applied"
      " WHERE market_id = ?1), 0), COALESCE((SELECT market_seq FROM executions"
      " WHERE market_id = ?1 ORDER BY report_seq DESC LIMIT 1), 0))");
  if (!row) {
    return Error(std::move(row.error()));
  }
  if (const auto found = row->bind(1, std::int64_t{market_id}).step(); !found) {
    return Error(found.error());
  }
  return static_cast<std::uint64_t>(row->integer(0));
}

}  // namespace dse::data
