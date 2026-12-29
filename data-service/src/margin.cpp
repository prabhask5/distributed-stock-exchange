#include "dse/data/margin.hpp"

#include <utility>

namespace dse::data {

std::expected<std::vector<MarginCall>, std::string> margin_calls(Database& database,
                                                                 std::int64_t now) {
  // Only who owes is looked at: the many who do not cost nothing.
  auto rows = database.prepare(
      "WITH debtors AS MATERIALIZED (SELECT account_id FROM balances WHERE cash < 0"
      " UNION SELECT account_id FROM positions WHERE quantity < 0),"
      " worth AS (SELECT q.account_id,"
      "  SUM(CASE WHEN q.quantity > 0 THEN q.quantity * p.price ELSE 0 END) AS held,"
      "  SUM(CASE WHEN q.quantity < 0 THEN -q.quantity * p.price ELSE 0 END) AS owed"
      "  FROM debtors d JOIN positions q ON q.account_id = d.account_id JOIN"
      "  (SELECT i.symbol, CASE WHEN COALESCE(l.last, 0) > 0 THEN l.last"
      "    ELSE COALESCE(l.previous_close, i.reference_price) END AS price"
      "   FROM instruments i LEFT JOIN last_prices l ON l.symbol = i.symbol) p"
      "  ON p.symbol = q.symbol GROUP BY q.account_id)"
      " SELECT d.account_id, COALESCE(b.cash, 0) + COALESCE(w.held, 0) - COALESCE(w.owed, 0),"
      "  COALESCE(w.held, 0) / 4 + COALESCE(w.owed, 0) / 10 * 3,"
      "  COALESCE((SELECT gateway_id FROM leases s WHERE s.account_id = d.account_id"
      "   AND s.expires_at > ?1), 0)"
      " FROM debtors d LEFT JOIN balances b ON b.account_id = d.account_id"
      " LEFT JOIN worth w ON w.account_id = d.account_id ORDER BY d.account_id");
  if (!rows) {
    return std::unexpected(std::move(rows.error()));
  }
  rows->bind(1, now);
  std::vector<MarginCall> calls;
  while (true) {
    const auto more = rows->step();
    if (!more) {
      return std::unexpected(more.error());
    }
    if (!*more) {
      return calls;
    }
    const MarginCall call{.account_id = rows->integer(0),
                          .equity = rows->integer(1),
                          .needed = rows->integer(2),
                          .gateway_id = rows->integer(3)};
    if (call.equity < call.needed) {
      calls.push_back(call);
    }
  }
}

}  // namespace dse::data
