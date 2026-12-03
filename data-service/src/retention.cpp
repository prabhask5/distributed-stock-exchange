#include "dse/data/retention.hpp"

#include <initializer_list>
#include <string_view>
#include <vector>

#include "dse/data/credentials.hpp"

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

  // Sessions nobody has used for ninety days. The check refuses them already (spec 08), and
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
         {"executions", "orders", "adjustments", "credentials", "account_events", "equity_marks",
          "leaderboard", "balances", "positions", "leases", "account_requests", "accounts"}) {
      const auto gone = changed(
          database, std::string{"DELETE FROM "} + std::string{table} + " WHERE account_id = ?",
          {guest});
      if (!gone) {
        return Error(gone.error());
      }
    }
  }
  pruned.guests = static_cast<std::int64_t>(guests.size());

  const auto prints =
      changed(database, "DELETE FROM trades WHERE time < ?", {now - options.history});
  const auto seconds =
      changed(database, "DELETE FROM candles WHERE interval_seconds = 1 AND start_time < ?",
              {now - options.second_candles});
  const auto candles =
      changed(database, "DELETE FROM candles WHERE start_time < ?", {now - options.history});
  const auto days =
      changed(database, "DELETE FROM day_stats WHERE start_time < ?", {now - options.history});
  for (const auto* result : {&prints, &seconds, &candles, &days}) {
    if (!*result) {
      return Error(result->error());
    }
  }
  pruned.prints = *prints;
  pruned.candles = *seconds + *candles + *days;
  return pruned;
}

}  // namespace dse::data
