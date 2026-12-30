#include "dse/data/retention.hpp"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "dse/data/credentials.hpp"
#include "dse/data/fortunes.hpp"
#include "dse/data/ledger.hpp"

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

/// Runs `sql` with the numbers bound in order; how many rows it changed.
std::expected<std::int64_t, std::string> changed(Database& database, std::string_view sql,
                                                 std::initializer_list<std::int64_t> values) {
  auto statement = database.prepare(sql);
  if (!statement) {
    return Error(std::move(statement.error()));
  }
  int index = 0;
  for (const std::int64_t value : values) {
    statement->bind(++index, value);
  }
  if (auto ran = statement->run(); !ran) {
    return Error(std::move(ran.error()));
  }
  return database.changes();
}

}  // namespace

std::expected<Pruned, std::string> prune(Database& database, std::int64_t now,
                                         const RetentionOptions& options) {
  Pruned pruned;

  // Sessions nobody has used for ninety days. The check refuses them already (§ Web API), and
  // here they stop being listed as good.
  const auto sessions =
      changed(database,
              "UPDATE credentials SET revoked_at = ?1 WHERE kind = 'token' AND label = 'session'"
              " AND revoked_at IS NULL AND MAX(created_at, last_used_at) < ?2",
              {now, now - kSessionIdle});
  if (!sessions) {
    return Error(sessions.error());
  }
  pruned.sessions = *sessions;

  // Guests nothing of which is newer than the cut, that have no order open and that no
  // gateway holds.
  auto idle = database.prepare(
      "SELECT a.account_id FROM accounts a WHERE a.kind = 'guest' AND a.merged_into IS NULL"
      " AND MAX(a.last_seen_at, COALESCE(a.closed_at, 0)) < ?1"
      " AND NOT EXISTS (SELECT 1 FROM credentials c WHERE c.account_id = a.account_id"
      "  AND MAX(c.created_at, c.last_used_at) >= ?1)"
      " AND NOT EXISTS (SELECT 1 FROM executions e WHERE e.account_id = a.account_id"
      "  AND e.time >= ?1)"
      " AND NOT EXISTS (SELECT 1 FROM orders o WHERE o.account_id = a.account_id"
      "  AND o.status IN (0, 1))"
      " AND NOT EXISTS (SELECT 1 FROM leases l WHERE l.account_id = a.account_id"
      "  AND l.expires_at > ?2)"
      " AND NOT EXISTS (SELECT 1 FROM accounts m WHERE m.merged_into = a.account_id)"
      " ORDER BY a.account_id LIMIT ?3");
  if (!idle) {
    return Error(std::move(idle.error()));
  }
  idle->bind(1, now - options.guest_idle).bind(2, now).bind(3, options.guests_at_once);
  std::vector<std::int64_t> guests;
  while (true) {
    const auto more = idle->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      break;
    }
    guests.push_back(idle->integer(0));
  }
  for (const std::int64_t guest : guests) {
    // The account last: the others name it.
    for (const std::string_view table :
         {"executions", "orders", "let_go_cash", "let_go_shares", "adjustments", "fees_due", "credentials",
          "account_events", "equity_marks", "fortunes", "firm_results", "balances", "positions",
          "leases", "account_requests", "accounts"}) {
      const auto gone = changed(
          database, std::string{"DELETE FROM "} + std::string{table} + " WHERE account_id = ?",
          {guest});
      if (!gone) {
        return Error(gone.error());
      }
    }
  }
  // The board is worked out anew within seconds; until then, without them.
  if (!guests.empty()) {
    if (auto gone = changed(database,
                            "DELETE FROM leaderboard WHERE account_id NOT IN"
                            " (SELECT account_id FROM accounts)",
                            {});
        !gone) {
      return Error(gone.error());
    }
  }
  pruned.guests = static_cast<std::int64_t>(guests.size());

  const auto days =
      changed(database, "DELETE FROM day_stats WHERE start_time < ?", {now - options.history});
  if (!days) {
    return Error(days.error());
  }
  pruned.days = *days;
  if (auto forgotten = forget_fortunes(database, now - options.history); !forgotten) {
    return Error(std::move(forgotten.error()));
  }
  return pruned;
}

namespace {

/// The executions of an account from before `until`, at most `most` of them, and the orders they
/// ended.
std::expected<void, std::string> trim_account(Database& database, std::int64_t account,
                                              std::int64_t until, std::int64_t most,
                                              Trimmed& trimmed) {
  auto oldest = database.prepare(
      "SELECT market_id, report_seq, order_id, symbol, side, exec_type, last_price, last_quantity"
      " FROM executions WHERE account_id = ?1 AND time < ?2 ORDER BY time LIMIT ?3");
  auto drop = database.prepare("DELETE FROM executions WHERE market_id = ?1 AND report_seq = ?2");
  // Only with its last report, which left it as it is, and never one that is still open.
  auto drop_order = database.prepare(
      "DELETE FROM orders WHERE order_id = ?1 AND market_id = ?2 AND updated_seq = ?3"
      " AND status NOT IN (0, 1)");
  auto add_cash = database.prepare(
      "INSERT INTO let_go_cash (account_id, cash) VALUES (?1, ?2)"
      " ON CONFLICT DO UPDATE SET cash = cash + excluded.cash");
  auto add_shares = database.prepare(
      "INSERT INTO let_go_shares (account_id, symbol, quantity) VALUES (?1, ?2, ?3)"
      " ON CONFLICT DO UPDATE SET quantity = quantity + excluded.quantity");
  for (auto* statement : {&oldest, &drop, &drop_order, &add_cash, &add_shares}) {
    if (!*statement) {
      return Error(std::move(statement->error()));
    }
  }

  struct Row {
    std::int64_t market_id;
    std::int64_t report_seq;
    std::int64_t order_id;
  };
  std::vector<Row> rows;
  std::int64_t cash = 0;
  std::map<std::string, std::int64_t> shares;
  oldest->bind(1, account).bind(2, until).bind(3, most);
  while (true) {
    const auto more = oldest->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      break;
    }
    rows.push_back({.market_id = oldest->integer(0),
                    .report_seq = oldest->integer(1),
                    .order_id = oldest->integer(2)});
    const std::int64_t type = oldest->integer(5);
    const std::int64_t quantity = oldest->integer(7);
    if ((type == code::kTrade || type == code::kTradeBreak) && quantity != 0) {
      // As `Ledger::apply` moved them.
      const std::int64_t bought = oldest->integer(4) == code::kBuy ? 1 : -1;
      const std::int64_t way = type == code::kTradeBreak ? -bought : bought;
      cash -= way * oldest->integer(6) * quantity;
      shares[oldest->text(3)] += way * quantity;
    }
  }
  oldest->reset();

  for (const Row& row : rows) {
    if (auto gone = drop->bind(1, row.market_id).bind(2, row.report_seq).run(); !gone) {
      return gone;
    }
    if (auto gone =
            drop_order->bind(1, row.order_id).bind(2, row.market_id).bind(3, row.report_seq).run();
        !gone) {
      return gone;
    }
    trimmed.orders += database.changes();
  }
  // An account that has traded has its shares here, be they none by now: the leaderboard asks.
  if (!shares.empty()) {
    if (auto kept = add_cash->bind(1, account).bind(2, cash).run(); !kept) {
      return kept;
    }
  }
  for (const auto& [symbol, moved] : shares) {
    if (auto kept = add_shares->bind(1, account).bind(2, symbol).bind(3, moved).run(); !kept) {
      return kept;
    }
  }
  trimmed.executions += static_cast<std::int64_t>(rows.size());
  return {};
}

/// What `read` makes of each row of a query.
template <class Read>
std::expected<std::vector<std::invoke_result_t<Read, const Statement&>>, std::string> each(
    Database& database, std::string_view sql, Read read) {
  auto statement = database.prepare(sql);
  if (!statement) {
    return Error(std::move(statement.error()));
  }
  std::vector<std::invoke_result_t<Read, const Statement&>> found;
  while (true) {
    const auto more = statement->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return found;
    }
    found.push_back(read(*statement));
  }
}

}  // namespace

std::expected<Trimmed, std::string> trim(Database& database, std::int64_t now,
                                         const RetentionOptions& options, std::int64_t after) {
  Trimmed trimmed;
  const std::int64_t most = options.rows_at_once;
  const auto bots = each(database, "SELECT account_id FROM accounts WHERE kind = 'bot'",
                         [](const Statement& row) { return row.integer(0); });
  if (!bots) {
    return Error(bots.error());
  }
  for (const std::int64_t bot : *bots) {
    if (auto done =
            trim_account(database, bot, now - options.bots, most - trimmed.executions, trimmed);
        !done) {
      return Error(std::move(done.error()));
    }
  }

  // People's accounts, some of them each time: when the last that is kept was, nothing for an
  // account with fewer.
  auto turn = database.prepare(
      "SELECT a.account_id, COALESCE((SELECT e.time FROM executions e"
      "  WHERE e.account_id = a.account_id ORDER BY e.time DESC LIMIT 1 OFFSET ?3), 0)"
      " FROM accounts a WHERE a.account_id > ?1 AND a.kind != 'bot' ORDER BY a.account_id LIMIT "
      "?2");
  if (!turn) {
    return Error(std::move(turn.error()));
  }
  turn->bind(1, after).bind(2, options.accounts_at_once).bind(3, options.reports - 1);
  std::vector<std::pair<std::int64_t, std::int64_t>> people;
  while (true) {
    const auto more = turn->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      break;
    }
    people.emplace_back(turn->integer(0), turn->integer(1));
  }
  turn->reset();
  trimmed.after = after;
  for (const auto& [person, until] : people) {
    if (until != 0) {
      if (auto done = trim_account(database, person, until, most - trimmed.executions, trimmed);
          !done) {
        return Error(std::move(done.error()));
      }
    }
    if (trimmed.executions == most) {
      break;  // the next trim goes on with this one
    }
    trimmed.after = person;
  }
  if (trimmed.executions < most && std::cmp_less(people.size(), options.accounts_at_once)) {
    trimmed.after = 0;  // all have had their turn
  }
  trimmed.more = trimmed.executions == most;

  // A market numbers its trades as they happen: the lowest numbers are the oldest.
  const auto markets = each(database, "SELECT market_id FROM markets",
                            [](const Statement& row) { return row.integer(0); });
  auto prints = database.prepare(
      "DELETE FROM trades WHERE market_id = ?1 AND time < ?2 AND trade_id IN"
      " (SELECT trade_id FROM trades WHERE market_id = ?1 ORDER BY trade_id LIMIT ?3)");
  const auto symbols = each(database, "SELECT symbol FROM instruments",
                            [](const Statement& row) { return row.text(0); });
  auto candles = database.prepare(
      "DELETE FROM candles WHERE symbol = ?1 AND interval_seconds = ?2 AND start_time IN"
      " (SELECT start_time FROM candles WHERE symbol = ?1 AND interval_seconds = ?2"
      "  AND start_time < ?3 ORDER BY start_time LIMIT ?4)");
  if (!markets || !symbols) {
    return Error(!markets ? markets.error() : symbols.error());
  }
  if (!prints || !candles) {
    return Error(!prints ? prints.error() : candles.error());
  }
  for (const std::int64_t market : *markets) {
    if (auto gone = prints->bind(1, market).bind(2, now - options.prints).bind(3, most).run();
        !gone) {
      return Error(std::move(gone.error()));
    }
    trimmed.prints += database.changes();
    trimmed.more = trimmed.more || database.changes() == most;
  }
  for (const std::string& symbol : *symbols) {
    for (const int interval : {1, 60, 300, 3600}) {
      const std::int64_t kept =
          interval == 1 ? std::min(options.second_candles, options.history) : options.history;
      if (auto gone = candles->bind(1, std::string_view{symbol})
                          .bind(2, std::int64_t{interval})
                          .bind(3, now - kept)
                          .bind(4, most)
                          .run();
          !gone) {
        return Error(std::move(gone.error()));
      }
      trimmed.candles += database.changes();
      trimmed.more = trimmed.more || database.changes() == most;
    }
  }
  return trimmed;
}

}  // namespace dse::data
