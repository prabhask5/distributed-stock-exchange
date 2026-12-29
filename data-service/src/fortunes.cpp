#include "dse/data/fortunes.hpp"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <utility>

#include "dse/data/index.hpp"
#include "dse/data/ledger.hpp"

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

constexpr std::int64_t kDayLength = 86'400'000'000'000;

/// Every account that is shown, with its equity and what it was given. A person's is itself and
/// the guests that were merged into it, once one of them has traded; what a simulated trader was
/// given is its cash and its credits of shares at what they are worth now, since it last began: what
/// it makes is made by trading, and not by a stake that rises.
///
/// Added up in one pass over each table, like the leaderboard's.
constexpr std::string_view kWorth =
    "WITH prices AS MATERIALIZED ("
    " SELECT i.symbol, CASE WHEN COALESCE(p.last, 0) > 0 THEN p.last"
    "  ELSE COALESCE(p.previous_close, i.reference_price) END AS price"
    " FROM instruments i LEFT JOIN last_prices p ON p.symbol = i.symbol),"
    " owners AS MATERIALIZED ("
    " SELECT COALESCE(m.merged_into, m.account_id) AS account_id,"
    "  SUM(m.starting_balance) AS started,"
    "  MAX(m.kind = 'bot' OR EXISTS (SELECT 1 FROM executions e WHERE e.account_id = m.account_id"
    "   AND e.exec_type = 1) OR EXISTS (SELECT 1 FROM let_go_shares l"
    "   WHERE l.account_id = m.account_id)) AS shown"
    " FROM accounts m GROUP BY 1),"
    " holdings AS MATERIALIZED ("
    " SELECT q.account_id, SUM(q.quantity * pr.price) AS value"
    " FROM positions q JOIN prices pr ON pr.symbol = q.symbol GROUP BY 1),"
    " credits AS MATERIALIZED ("
    " SELECT j.account_id, SUM(j.cash + j.quantity * COALESCE(pr.price, 0)) AS value"
    " FROM adjustments j JOIN accounts a ON a.account_id = j.account_id AND a.kind = 'bot'"
    " LEFT JOIN prices pr ON pr.symbol = j.symbol"
    " LEFT JOIN made_before m ON m.account_id = j.account_id"
    " WHERE j.reason = 'credit' AND j.time > COALESCE(m.at, 0) GROUP BY 1),"
    " worth AS MATERIALIZED ("
    " SELECT a.account_id, a.kind, a.display_name, a.last_seen_at,"
    "  COALESCE(b.cash, 0) + COALESCE(h.value, 0) AS equity,"
    "  COALESCE(b.cash, 0) + COALESCE(h.value, 0) - o.started - COALESCE(c.value, 0)"
    "   + COALESCE(m.made, 0) AS made, COALESCE(m.times, 0) AS times"
    " FROM owners o CROSS JOIN accounts a ON a.account_id = o.account_id"
    " LEFT JOIN balances b ON b.account_id = a.account_id"
    " LEFT JOIN holdings h ON h.account_id = a.account_id"
    " LEFT JOIN credits c ON c.account_id = a.account_id"
    " LEFT JOIN made_before m ON m.account_id = a.account_id"
    " WHERE o.shown AND a.merged_into IS NULL AND a.closed_at IS NULL)";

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

/// Calls `row` with each row of the statement.
template <class Row>
std::expected<void, std::string> each(Statement& statement, Row row) {
  while (true) {
    const auto more = statement.step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return {};
    }
    row(statement);
  }
}

/// The trading day `now` is in: the first market's, or the calendar's without a market.
std::expected<std::int64_t, std::string> day_of(Database& database, std::int64_t now) {
  auto first = database.prepare("SELECT COALESCE(MIN(market_id), 0) FROM markets");
  if (!first) {
    return Error(std::move(first.error()));
  }
  if (const auto row = first->step(); !row) {
    return Error(row.error());
  }
  const TradingDay calendar{.day = now / kDayLength};
  if (first->integer(0) == 0) {
    return calendar.day;
  }
  return trading_day_of(database, first->integer(0), now)
      .transform([&](const std::optional<TradingDay>& day) { return day.value_or(calendar).day; });
}

/// The points that are told: see `kEveryDayWithin`.
std::vector<MadeBy> thinned(const std::vector<MadeBy>& all, std::int64_t now) {
  std::vector<MadeBy> old;
  std::vector<MadeBy> recent;
  for (const MadeBy& point : all) {
    if (now - point.at <= kEveryDayWithin) {
      recent.push_back(point);
    } else if (old.empty() || old.back().at / kDayLength != point.at / kDayLength) {
      old.push_back(point);
    }
  }
  if (recent.size() > kMostPoints / 2) {
    recent.erase(recent.begin(),
                 recent.end() - static_cast<std::ptrdiff_t>(kMostPoints / 2));
  }
  const std::size_t room = kMostPoints - recent.size();
  const std::size_t every = (old.size() + room - 1) / room;
  std::vector<MadeBy> told;
  for (std::size_t i = 0; i < old.size(); i += std::max<std::size_t>(every, 1)) {
    told.push_back(old[i]);
  }
  told.insert(told.end(), recent.begin(), recent.end());
  return told;
}

}  // namespace

std::expected<void, std::string> keep_fortunes(Database& database, std::int64_t now) {
  const auto day = day_of(database, now);
  if (!day) {
    return Error(day.error());
  }
  const auto index = index_of(database);
  if (!index) {
    return Error(index.error());
  }
  return run(database,
             std::format("{} INSERT OR IGNORE INTO fortunes (account_id, day, at, equity, made)"
                         " SELECT account_id, ?1, ?2, equity, made FROM worth",
                         kWorth),
             {*day, now})
      .and_then([&] {
        return run(database,
                   "INSERT OR IGNORE INTO exchange_days (day, at, index_value) VALUES (?, ?, ?)",
                   {*day, now, index->value});
      });
}

std::expected<void, std::string> went_broke(Database& database, std::int64_t account_id,
                                            std::int64_t now) {
  return run(database,
             std::format("{} INSERT INTO made_before (account_id, made, at, times)"
                         " SELECT account_id, made, ?2, 1 FROM worth"
                         "  WHERE account_id = ?1 AND kind = 'bot'"
                         " ON CONFLICT (account_id) DO UPDATE SET made = excluded.made,"
                         " at = excluded.at, times = times + 1",
                         kWorth),
             {account_id, now});
}

std::expected<std::vector<Fortune>, std::string> fortunes(Database& database, std::int64_t now,
                                                          std::int64_t people) {
  auto every = database.prepare(
      std::format("{} SELECT account_id, kind, display_name, equity, made, times FROM worth"
                  " WHERE kind = 'bot' OR account_id IN (SELECT account_id FROM worth"
                  "  WHERE kind != 'bot' ORDER BY last_seen_at DESC, account_id LIMIT ?1)"
                  " ORDER BY account_id",
                  kWorth));
  auto days = database.prepare("SELECT at, made FROM fortunes WHERE account_id = ? ORDER BY at");
  if (!every || !days) {
    return Error(!every ? std::move(every.error()) : std::move(days.error()));
  }
  std::vector<Fortune> all;
  every->bind(1, people);
  if (auto read = each(*every,
                       [&](const Statement& row) {
                         all.push_back({.account_id = row.integer(0),
                                        .kind = row.text(1),
                                        .name = row.text(2),
                                        .equity = row.integer(3),
                                        .made = row.integer(4),
                                        .times_broke = row.integer(5),
                                        .days = {}});
                       });
      !read) {
    return Error(std::move(read.error()));
  }
  std::vector<MadeBy> points;
  for (Fortune& fortune : all) {
    points.clear();
    days->bind(1, fortune.account_id);
    if (auto read = each(*days,
                         [&](const Statement& row) {
                           points.push_back({.at = row.integer(0), .made = row.integer(1)});
                         });
        !read) {
      return Error(std::move(read.error()));
    }
    days->reset();
    fortune.days = thinned(points, now);
  }
  return all;
}

std::expected<std::vector<ExchangeDay>, std::string> exchange_days(Database& database,
                                                                   std::int64_t most) {
  auto rows = database.prepare(
      "SELECT d.at, COALESCE(m.trades, 0), COALESCE(m.with_people, 0),"
      " COALESCE((SELECT SUM(s.notional) FROM day_stats s WHERE s.trading_day = d.day), 0),"
      " d.index_value FROM exchange_days d LEFT JOIN firm_market m ON m.day = d.day"
      " ORDER BY d.day DESC LIMIT ?");
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  std::vector<ExchangeDay> days;
  return each(rows->bind(1, most),
              [&](const Statement& row) {
                days.push_back({.at = row.integer(0),
                                .trades = row.integer(1),
                                .with_people = row.integer(2),
                                .notional = row.integer(3),
                                .index = row.integer(4)});
              })
      .transform([&] {
        std::ranges::reverse(days);
        return std::move(days);
      });
}

std::expected<void, std::string> forget_fortunes(Database& database, std::int64_t until) {
  return run(database, "DELETE FROM fortunes WHERE at < ?", {until})
      .and_then([&] {
        return run(database,
                   "DELETE FROM firm_market WHERE day IN (SELECT day FROM exchange_days"
                   " WHERE at < ?)",
                   {until});
      })
      .and_then(
          [&] { return run(database, "DELETE FROM exchange_days WHERE at < ?", {until}); });
}

}  // namespace dse::data
