#include "dse/data/leaderboard.hpp"

#include <format>
#include <string_view>
#include <utility>

#include "dse/data/ledger.hpp"

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

constexpr std::int64_t kDayLength = 86'400'000'000'000;

/// Every account that can be on the board with its equity, what it started
/// with, and its mark of day ?1 (its equity now if it has none).
///
/// Everything is added up in one pass over each table and then joined. Asked for
/// account by account it took the square of their number: a minute with twenty
/// thousand, every ten seconds, while the leases waited (tests/data).
constexpr std::string_view kStanding =
    "WITH prices AS MATERIALIZED ("
    " SELECT i.symbol, CASE WHEN COALESCE(p.last, 0) > 0 THEN p.last"
    "  ELSE COALESCE(p.previous_close, i.reference_price) END AS price"
    " FROM instruments i LEFT JOIN last_prices p ON p.symbol = i.symbol),"
    // An account and those that were merged into it, as one, if one of them has traded.
    " owners AS MATERIALIZED ("
    " SELECT COALESCE(m.merged_into, m.account_id) AS account_id,"
    "  SUM(m.starting_balance) AS started,"
    "  MAX(EXISTS (SELECT 1 FROM executions e WHERE e.account_id = m.account_id"
    "   AND e.exec_type = 1) OR EXISTS (SELECT 1 FROM let_go_shares l"
    "   WHERE l.account_id = m.account_id)) AS traded"
    " FROM accounts m WHERE m.kind IN ('guest', 'github') GROUP BY 1),"
    " holdings AS MATERIALIZED ("
    " SELECT q.account_id, SUM(q.quantity * pr.price) AS value"
    " FROM positions q JOIN prices pr ON pr.symbol = q.symbol GROUP BY 1),"
    " worth AS MATERIALIZED ("
    " SELECT a.account_id, a.display_name, a.kind,"
    "  COALESCE(b.cash, 0) + COALESCE(h.value, 0) AS equity, o.started"
    " FROM owners o CROSS JOIN accounts a ON a.account_id = o.account_id"
    " LEFT JOIN balances b ON b.account_id = a.account_id"
    " LEFT JOIN holdings h ON h.account_id = a.account_id"
    " WHERE o.traded AND a.merged_into IS NULL AND a.closed_at IS NULL)";

std::expected<void, std::string> run(Database& database, std::string_view sql,
                                     std::initializer_list<std::int64_t> numbers) {
  auto statement = database.prepare(sql);
  if (!statement) {
    return Error(std::move(statement.error()));
  }
  int parameter = 0;
  for (const std::int64_t number : numbers) {
    statement->bind(++parameter, number);
  }
  return statement->run();
}

Ranked ranked(const Statement& row) {
  return {.rank = row.integer(0),
          .account_id = row.integer(1),
          .display_name = row.text(2),
          .kind = row.text(3),
          .equity = row.integer(4),
          .return_bp = row.integer(5)};
}

}  // namespace

std::expected<void, std::string> refresh_leaderboard(Database& database, std::int64_t now) {
  // The day of the first market; without a market, of the calendar.
  auto first = database.prepare("SELECT MIN(market_id) FROM markets");
  if (!first) {
    return Error(std::move(first.error()));
  }
  const auto has_market = first->step();
  if (!has_market) {
    return Error(has_market.error());
  }
  std::int64_t day = now / kDayLength;
  if (*has_market && !first->is_null(0)) {
    const auto of_market = trading_day_of(database, first->integer(0), now);
    if (!of_market) {
      return Error(of_market.error());
    }
    day = of_market->value_or(TradingDay{.day = day}).day;
  }
  first->reset();

  // The marks of another day are done with; an account without one gets its equity now.
  return run(database, "DELETE FROM equity_marks WHERE day != ?", {day})
      .and_then([&] {
        return run(database,
                   std::format("{} INSERT OR IGNORE INTO equity_marks (account_id, day, equity)"
                               " SELECT account_id, ?1, equity FROM worth",
                               kStanding),
                   {day});
      })
      .and_then([&] { return run(database, "DELETE FROM leaderboard", {}); })
      .and_then([&] {
        // Best first; of equal returns the older account first.
        return run(
            database,
            std::format(
                "{}, returns AS ("
                " SELECT w.account_id, w.display_name, w.kind, w.equity,"
                "  CASE WHEN m.equity > 0 THEN (w.equity - m.equity) * 10000 / m.equity"
                "   ELSE 0 END AS of_day,"
                "  CASE WHEN w.started > 0 THEN (w.equity - w.started) * 10000 / w.started"
                "   ELSE 0 END AS of_all"
                " FROM worth w JOIN equity_marks m ON m.account_id = w.account_id),"
                // Against what it was worth a week and a month ago: the last mark from before
                // then, what it started with if it is younger, the first mark there is if not.
                " since (period, at) AS (VALUES (2, ?1), (3, ?2)),"
                " lately AS ("
                " SELECT s.period, w.account_id, w.display_name, w.kind, w.equity, COALESCE("
                "  (SELECT f.equity FROM fortunes f WHERE f.account_id = w.account_id"
                "   AND f.at <= s.at ORDER BY f.day DESC LIMIT 1),"
                "  CASE WHEN (SELECT created_at FROM accounts a WHERE a.account_id = w.account_id)"
                "   > s.at THEN w.started END,"
                "  (SELECT f.equity FROM fortunes f WHERE f.account_id = w.account_id"
                "   ORDER BY f.day LIMIT 1), w.started) AS was"
                " FROM worth w JOIN since s)"
                " INSERT INTO leaderboard (period, rank, account_id, display_name, kind, equity,"
                "  return_bp)"
                " SELECT 0, ROW_NUMBER() OVER (ORDER BY of_day DESC, account_id), account_id,"
                "  display_name, kind, equity, of_day FROM returns"
                " UNION ALL"
                " SELECT 1, ROW_NUMBER() OVER (ORDER BY of_all DESC, account_id), account_id,"
                "  display_name, kind, equity, of_all FROM returns"
                " UNION ALL"
                " SELECT period, ROW_NUMBER() OVER (PARTITION BY period ORDER BY CASE WHEN was > 0"
                "  THEN (equity - was) * 10000 / was ELSE 0 END DESC, account_id), account_id,"
                "  display_name, kind, equity, CASE WHEN was > 0"
                "  THEN (equity - was) * 10000 / was ELSE 0 END FROM lately",
                kStanding),
            {now - (7 * kDayLength), now - (30 * kDayLength)});
      })
      .and_then([&] {
        return run(database,
                   "INSERT INTO leaderboard_run (only_row, computed_at, day, accounts)"
                   " VALUES (1, ?1, ?2, (SELECT COUNT(*) FROM leaderboard WHERE period = 1))"
                   " ON CONFLICT (only_row) DO UPDATE SET computed_at = excluded.computed_at,"
                   " day = excluded.day, accounts = excluded.accounts",
                   {now, day});
      });
}

std::expected<Board, std::string> leaderboard(Database& database, Period period,
                                              std::int64_t account_id, std::int64_t limit) {
  constexpr std::string_view kColumns =
      "rank, account_id, display_name, kind, equity, return_bp FROM leaderboard";
  auto top =
      database.prepare(std::format("SELECT {} WHERE period = ? ORDER BY rank LIMIT ?", kColumns));
  auto own =
      database.prepare(std::format("SELECT {} WHERE period = ? AND account_id = ?", kColumns));
  auto when = database.prepare("SELECT computed_at, accounts FROM leaderboard_run");
  if (!top || !own || !when) {
    return Error(!top ? top.error() : !own ? own.error() : when.error());
  }
  Board board;
  const auto number = static_cast<std::int64_t>(period);
  top->bind(1, number).bind(2, limit);
  while (true) {
    const auto more = top->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      break;
    }
    board.rows.push_back(ranked(*top));
  }
  const auto mine = own->bind(1, number).bind(2, account_id).step();
  const auto run_row = when->step();
  if (!mine || !run_row) {
    return Error(!mine ? mine.error() : run_row.error());
  }
  if (*mine) {
    board.own = ranked(*own);
  }
  if (*run_row) {
    board.computed_at = when->integer(0);
    board.accounts = when->integer(1);
  }
  return board;
}

}  // namespace dse::data
