#include "dse/data/firms.hpp"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

#include "dse/data/ledger.hpp"

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

constexpr std::int64_t kMinute = 60'000'000'000;
constexpr std::int64_t kDayLength = 86'400'000'000'000;

/// What a share of each symbol is worth now: its last price, the previous close until it trades,
/// the reference price until it ever has.
constexpr std::string_view kPrices =
    "WITH prices AS MATERIALIZED ("
    " SELECT i.symbol, CASE WHEN COALESCE(p.last, 0) > 0 THEN p.last"
    "  ELSE COALESCE(p.previous_close, i.reference_price) END AS price"
    " FROM instruments i LEFT JOIN last_prices p ON p.symbol = i.symbol)";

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

/// The accounts of the simulated traders, all of them or without the small ones.
std::expected<std::set<std::int64_t>, std::string> bot_accounts(Database& database, bool small) {
  auto bots = database.prepare(small ? "SELECT account_id FROM accounts WHERE kind = 'bot'"
                                     : "SELECT account_id FROM accounts WHERE kind = 'bot'"
                                       " AND display_name NOT LIKE 'small-%'");
  if (!bots) {
    return Error(std::move(bots.error()));
  }
  std::set<std::int64_t> accounts;
  return each(*bots, [&](const Statement& row) { accounts.insert(row.integer(0)); }).transform([&] {
    return std::move(accounts);
  });
}

/// The trading day `time` is in: the first market's, or the calendar's without a market.
class Days {
 public:
  explicit Days(Database& database) : database_(&database) {}

  [[nodiscard]] std::expected<std::int64_t, std::string> of(std::int64_t time) {
    if (!market_) {
      auto first = database_->prepare("SELECT COALESCE(MIN(market_id), 0) FROM markets");
      if (!first) {
        return Error(std::move(first.error()));
      }
      if (const auto row = first->step(); !row) {
        return Error(row.error());
      }
      market_ = first->integer(0);
    }
    // A day of a schedule begins with a full second; asked once for each that trades came in.
    const std::int64_t second = time / 1'000'000'000;
    if (const auto known = by_second_.find(second); known != by_second_.end()) {
      return known->second;
    }
    std::int64_t day = time / kDayLength;
    if (*market_ != 0) {
      const auto found = trading_day_of(*database_, *market_, time);
      if (!found) {
        return Error(found.error());
      }
      day = found->value_or(TradingDay{.day = day}).day;
    }
    by_second_.emplace(second, day);
    return day;
  }

 private:
  Database* database_;
  std::optional<std::int64_t> market_;
  std::map<std::int64_t, std::int64_t> by_second_;
};

/// One side of a trade.
struct Fill {
  std::int64_t report_seq = 0;
  std::int64_t time = 0;
  std::int64_t account_id = 0;
  std::int64_t order_id = 0;
  std::string symbol;
  std::int64_t side = 0;
  std::int64_t price = 0;
  std::int64_t quantity = 0;
  std::int64_t trade_id = 0;
};

struct Moved {
  std::int64_t trades = 0;
  std::int64_t shares = 0;
  std::int64_t quantity = 0;
  std::int64_t cash = 0;

  void add(const Fill& fill) {
    const std::int64_t bought = fill.side == code::kBuy ? 1 : -1;
    ++trades;
    shares += fill.quantity;
    quantity += bought * fill.quantity;
    cash -= bought * fill.price * fill.quantity;
  }
};

/// What a batch of fills adds up to.
struct Counted {
  /// The accounts of the simulated traders, and those of them that are firms: how people stand
  /// against the small traders is not told.
  std::set<std::int64_t> bots;
  std::set<std::int64_t> firms_of_them;
  /// By day: trades, and those with a person.
  std::map<std::int64_t, std::pair<std::int64_t, std::int64_t>> market;
  /// By day, firm and symbol.
  std::map<std::tuple<std::int64_t, std::int64_t, std::string>, Moved> firms;
  /// By firm and minute.
  std::map<std::pair<std::int64_t, std::int64_t>, std::int64_t> minutes;
  /// By day, firm and order.
  std::map<std::tuple<std::int64_t, std::int64_t, std::int64_t>, FirmOrder> orders;
  /// By day, person, firm and symbol.
  std::map<std::tuple<std::int64_t, std::int64_t, std::int64_t, std::string>, Moved> people;

  [[nodiscard]] bool a_firm(std::int64_t account_id) const { return bots.contains(account_id); }

  void add(std::int64_t day, const Fill& one, const Fill& other) {
    auto& [trades, with_people] = market[day];
    ++trades;
    with_people += a_firm(one.account_id) && a_firm(other.account_id) ? 0 : 1;
    side(day, one, other);
    side(day, other, one);
  }

  void side(std::int64_t day, const Fill& fill, const Fill& against) {
    if (!a_firm(fill.account_id)) {
      if (firms_of_them.contains(against.account_id)) {
        people[{day, fill.account_id, against.account_id, fill.symbol}].add(fill);
      }
      return;
    }
    firms[{day, fill.account_id, fill.symbol}].add(fill);
    ++minutes[{fill.account_id, fill.time / kMinute}];
    FirmOrder& order = orders[{day, fill.account_id, fill.order_id}];
    order.symbol = fill.symbol;
    order.side = fill.side;
    order.quantity += fill.quantity;
    order.notional += fill.price * fill.quantity;
  }
};

/// The fills of a market from after `from`, both sides of each trade. `to` is how far it got: a
/// trade of which one side has yet to be recorded waits for the next time.
std::expected<void, std::string> count_market(Database& database, std::int64_t market,
                                              std::int64_t from, std::int64_t& to, bool& more,
                                              Days& days, Counted& counted) {
  auto fills = database.prepare(
      "SELECT report_seq, time, account_id, order_id, symbol, side, last_price, last_quantity,"
      " trade_id FROM executions WHERE market_id = ?1 AND report_seq > ?2 AND report_seq <= ?3"
      " AND exec_type = 1 ORDER BY report_seq LIMIT ?4");
  if (!fills) {
    return Error(std::move(fills.error()));
  }
  fills->bind(1, market).bind(2, from).bind(3, to).bind(4, kFirmsAtOnce);
  std::map<std::int64_t, Fill> waiting;
  std::int64_t read = 0;
  std::int64_t last = from;
  std::string failed;
  const auto done = each(*fills, [&](const Statement& row) {
    Fill fill{.report_seq = row.integer(0),
              .time = row.integer(1),
              .account_id = row.integer(2),
              .order_id = row.integer(3),
              .symbol = row.text(4),
              .side = row.integer(5),
              .price = row.integer(6),
              .quantity = row.integer(7),
              .trade_id = row.integer(8)};
    ++read;
    last = fill.report_seq;
    const auto other = waiting.find(fill.trade_id);
    if (other == waiting.end()) {
      waiting.emplace(fill.trade_id, std::move(fill));
      return;
    }
    if (const auto day = days.of(fill.time)) {
      counted.add(*day, other->second, fill);
    } else {
      failed = day.error();
    }
    waiting.erase(other);
  });
  if (!done || !failed.empty()) {
    return Error(!done ? done.error() : failed);
  }
  more = read == kFirmsAtOnce;
  if (more) {
    to = last;
  }
  // An engine tells the two sides one after the other: only the last may be without its other.
  if (!waiting.empty() && waiting.rbegin()->second.report_seq == last) {
    to = last - 1;
  }
  return {};
}

std::expected<void, std::string> keep(Database& database, const Counted& counted) {
  auto market = database.prepare(
      "INSERT INTO firm_market (day, trades, with_people) VALUES (?1, ?2, ?3)"
      " ON CONFLICT (day) DO UPDATE SET trades = trades + ?2, with_people = with_people + ?3");
  auto shares = database.prepare(
      "INSERT INTO firm_shares (day, account_id, symbol, trades, shares, quantity, cash)"
      " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) ON CONFLICT (day, account_id, symbol) DO UPDATE SET"
      " trades = trades + ?4, shares = shares + ?5, quantity = quantity + ?6, cash = cash + ?7");
  auto minutes = database.prepare(
      "INSERT INTO firm_minutes (account_id, minute, trades) VALUES (?1, ?2, ?3)"
      " ON CONFLICT (account_id, minute) DO UPDATE SET trades = trades + ?3");
  auto largest = database.prepare(
      "INSERT INTO firm_largest (day, account_id, order_id, symbol, side, quantity, notional)"
      " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) ON CONFLICT (day, account_id, order_id) DO UPDATE SET"
      " quantity = quantity + ?6, notional = notional + ?7");
  // Its cash and shares are the account's that the person has now (§ Data service, merges).
  auto results = database.prepare(
      "INSERT INTO firm_results (day, account_id, firm_id, symbol, trades, quantity, cash)"
      " VALUES (?1, COALESCE((SELECT merged_into FROM accounts WHERE account_id = ?2), ?2), ?3,"
      "  ?4, ?5, ?6, ?7)"
      " ON CONFLICT (day, account_id, firm_id, symbol) DO UPDATE SET trades = trades + ?5,"
      " quantity = quantity + ?6, cash = cash + ?7");
  for (auto* statement : {&market, &shares, &minutes, &largest, &results}) {
    if (!*statement) {
      return Error(std::move(statement->error()));
    }
  }
  for (const auto& [day, trades] : counted.market) {
    if (auto kept = market->bind(1, day).bind(2, trades.first).bind(3, trades.second).run();
        !kept) {
      return kept;
    }
  }
  for (const auto& [key, moved] : counted.firms) {
    const auto& [day, firm, symbol] = key;
    if (auto kept = shares->bind(1, day)
                        .bind(2, firm)
                        .bind(3, symbol)
                        .bind(4, moved.trades)
                        .bind(5, moved.shares)
                        .bind(6, moved.quantity)
                        .bind(7, moved.cash)
                        .run();
        !kept) {
      return kept;
    }
  }
  for (const auto& [key, trades] : counted.minutes) {
    if (auto kept = minutes->bind(1, key.first).bind(2, key.second).bind(3, trades).run(); !kept) {
      return kept;
    }
  }
  // Of the batch's orders only what can be among the largest of the day is written.
  std::map<std::pair<std::int64_t, std::int64_t>, std::vector<std::pair<std::int64_t, FirmOrder>>>
      by_firm;
  for (const auto& [key, order] : counted.orders) {
    const auto& [day, firm, order_id] = key;
    by_firm[{day, firm}].emplace_back(order_id, order);
  }
  for (auto& [key, orders] : by_firm) {
    std::ranges::sort(orders, [](const auto& a, const auto& b) {
      return std::pair{-a.second.notional, a.first} < std::pair{-b.second.notional, b.first};
    });
    if (std::cmp_greater(orders.size(), kFirmLargestKept)) {
      orders.resize(static_cast<std::size_t>(kFirmLargestKept));
    }
    for (const auto& [order_id, order] : orders) {
      if (auto kept = largest->bind(1, key.first)
                          .bind(2, key.second)
                          .bind(3, order_id)
                          .bind(4, order.symbol)
                          .bind(5, order.side)
                          .bind(6, order.quantity)
                          .bind(7, order.notional)
                          .run();
          !kept) {
        return kept;
      }
    }
    if (auto gone = run(database,
                        "DELETE FROM firm_largest WHERE day = ?1 AND account_id = ?2"
                        " AND order_id NOT IN (SELECT order_id FROM firm_largest WHERE day = ?1"
                        "  AND account_id = ?2 ORDER BY notional DESC, order_id LIMIT ?3)",
                        {key.first, key.second, kFirmLargestKept});
        !gone) {
      return gone;
    }
  }
  for (const auto& [key, moved] : counted.people) {
    const auto& [day, person, firm, symbol] = key;
    if (auto kept = results->bind(1, day)
                        .bind(2, person)
                        .bind(3, firm)
                        .bind(4, symbol)
                        .bind(5, moved.trades)
                        .bind(6, moved.quantity)
                        .bind(7, moved.cash)
                        .run();
        !kept) {
      return kept;
    }
  }
  return {};
}

/// The last day before `day` that had a trade; -1 for none.
std::expected<std::int64_t, std::string> last_day(Database& database, std::int64_t day) {
  auto last = database.prepare("SELECT COALESCE(MAX(day), -1) FROM firm_market WHERE day < ?");
  if (!last) {
    return Error(std::move(last.error()));
  }
  if (const auto row = last->bind(1, day).step(); !row) {
    return Error(row.error());
  }
  return last->integer(0);
}

}  // namespace

std::expected<bool, std::string> count_firms(Database& database, std::int64_t now) {
  struct Market {
    std::int64_t market_id;
    std::int64_t applied;
    std::int64_t counted;
  };
  std::vector<Market> markets;
  {
    auto known = database.prepare(
        "SELECT a.market_id, a.report_seq, COALESCE(c.report_seq, -1) FROM applied a"
        " LEFT JOIN firms_counted c ON c.market_id = a.market_id ORDER BY a.market_id");
    if (!known) {
      return Error(std::move(known.error()));
    }
    if (auto read = each(*known,
                         [&](const Statement& row) {
                           markets.push_back({.market_id = row.integer(0),
                                              .applied = row.integer(1),
                                              .counted = row.integer(2)});
                         });
        !read) {
      return Error(std::move(read.error()));
    }
  }
  bool more = false;
  Days days(database);
  auto bots = bot_accounts(database, true);
  auto big = bot_accounts(database, false);
  if (!bots || !big) {
    return Error(!bots ? std::move(bots.error()) : std::move(big.error()));
  }
  Counted counted;
  counted.bots = std::move(*bots);
  counted.firms_of_them = std::move(*big);
  for (const Market& market : markets) {
    std::int64_t to = market.applied;
    if (market.counted >= 0) {
      if (to == market.counted) {
        continue;
      }
      bool more_of_it = false;
      if (auto done = count_market(database, market.market_id, market.counted, to, more_of_it, days,
                                   counted);
          !done) {
        return Error(std::move(done.error()));
      }
      more = more || more_of_it;
    }
    if (auto set = run(database,
                       "INSERT INTO firms_counted (market_id, report_seq) VALUES (?1, ?2)"
                       " ON CONFLICT (market_id) DO UPDATE SET report_seq = ?2",
                       {market.market_id, to});
        !set) {
      return Error(std::move(set.error()));
    }
  }
  if (auto kept = keep(database, counted); !kept) {
    return Error(std::move(kept.error()));
  }
  // What is no longer shown goes; a day's trades stay as long as the day (`forget_fortunes`).
  const auto today = days.of(now);
  if (!today) {
    return Error(today.error());
  }
  const auto before = last_day(database, *today);
  if (!before) {
    return Error(before.error());
  }
  for (const std::string_view table : {"firm_shares", "firm_largest"}) {
    if (auto gone =
            run(database, std::string{"DELETE FROM "} + std::string{table} + " WHERE day < ?",
                {*before});
        !gone) {
      return Error(std::move(gone.error()));
    }
  }
  return run(database, "DELETE FROM firm_results WHERE day < ?", {*today})
      .and_then([&] {
        return run(database, "DELETE FROM firm_minutes WHERE minute <= ?",
                   {(now / kMinute) - kFirmMinutes});
      })
      .transform([&] { return more; });
}

std::expected<Firms, std::string> firms(Database& database, std::int64_t now) {
  Days days(database);
  const auto today = days.of(now);
  if (!today) {
    return Error(today.error());
  }
  const auto before = last_day(database, *today);
  if (!before) {
    return Error(before.error());
  }
  Firms all{.day = *today, .last_minute = now / kMinute};
  auto market = database.prepare("SELECT trades, with_people FROM firm_market WHERE day = ?");
  auto every = database.prepare(
      std::string{kPrices} +
      " SELECT a.account_id, a.display_name, COALESCE(SUM(s.trades), 0),"
      " COALESCE(SUM(s.shares), 0), COALESCE(SUM(s.cash + s.quantity * p.price), 0),"
      " (SELECT COUNT(*) FROM orders o WHERE o.account_id = a.account_id AND o.status IN (0, 1)),"
      " COALESCE(l.name, ''), COALESCE(l.id, ''), COALESCE(l.began, 0)"
      " FROM accounts a LEFT JOIN firm_shares s ON s.day = ?1 AND s.account_id = a.account_id"
      " LEFT JOIN prices p ON p.symbol = s.symbol"
      " LEFT JOIN firm_lives l ON l.bot = a.display_name AND l.ended IS NULL"
      " WHERE a.kind = 'bot' GROUP BY a.account_id ORDER BY a.account_id");
  auto minutes = database.prepare("SELECT minute, trades FROM firm_minutes WHERE account_id = ?1");
  auto held = database.prepare(
      std::string{kPrices} +
      " SELECT s.symbol, s.quantity FROM firm_shares s JOIN prices p ON p.symbol = s.symbol"
      " WHERE s.day = ?1 AND s.account_id = ?2 AND s.quantity != 0"
      " ORDER BY ABS(s.quantity * p.price) DESC, s.symbol LIMIT ?3");
  auto largest = database.prepare(
      "SELECT symbol, side, quantity, notional FROM firm_largest WHERE day = ?1 AND account_id = ?2"
      " ORDER BY notional DESC, order_id LIMIT ?3");
  for (auto* statement : {&market, &every, &minutes, &held, &largest}) {
    if (!*statement) {
      return Error(std::move(statement->error()));
    }
  }
  const auto counted = market->bind(1, *today).step();
  if (!counted) {
    return Error(counted.error());
  }
  if (*counted) {
    all.trades = market->integer(0);
    all.with_people = market->integer(1);
  }
  every->bind(1, *today);
  if (auto read = each(*every,
                       [&](const Statement& row) {
                         all.firms.push_back({.account_id = row.integer(0),
                                              .name = row.text(1),
                                              .firm_name = row.text(6),
                                              .firm_id = row.text(7),
                                              .since = row.integer(8),
                                              .trades = row.integer(2),
                                              .shares = row.integer(3),
                                              .made = row.integer(4),
                                              .open_orders = row.integer(5),
                                              .minutes = std::vector<std::int64_t>(
                                                  static_cast<std::size_t>(kFirmMinutes), 0),
                                              .last_day_shares = {},
                                              .last_day_largest = {}});
                       });
      !read) {
    return Error(std::move(read.error()));
  }
  for (Firm& firm : all.firms) {
    minutes->bind(1, firm.account_id);
    auto read = each(*minutes, [&](const Statement& row) {
      const std::int64_t ago = all.last_minute - row.integer(0);
      if (ago >= 0 && ago < kFirmMinutes) {
        firm.minutes.at(static_cast<std::size_t>(kFirmMinutes - 1 - ago)) = row.integer(1);
      }
    });
    minutes->reset();
    held->bind(1, *before)
        .bind(2, firm.account_id)
        .bind(3, static_cast<std::int64_t>(kFirmSymbols));
    if (read) {
      read = each(*held, [&](const Statement& row) {
        firm.last_day_shares.push_back({.symbol = row.text(0), .quantity = row.integer(1)});
      });
    }
    held->reset();
    std::ranges::sort(firm.last_day_shares, [](const FirmHolding& a, const FirmHolding& b) {
      return std::tuple{-a.quantity, a.symbol} < std::tuple{-b.quantity, b.symbol};
    });
    largest->bind(1, *before).bind(2, firm.account_id).bind(3, kFirmLargest);
    if (read) {
      read = each(*largest, [&](const Statement& row) {
        firm.last_day_largest.push_back({.symbol = row.text(0),
                                         .side = row.integer(1),
                                         .quantity = row.integer(2),
                                         .notional = row.integer(3)});
      });
    }
    largest->reset();
    if (!read) {
      return Error(std::move(read.error()));
    }
  }
  return all;
}

std::expected<std::vector<Results>, std::string> firm_results(Database& database, std::int64_t now,
                                                              std::int64_t most) {
  Days days(database);
  const auto today = days.of(now);
  if (!today) {
    return Error(today.error());
  }
  auto rows = database.prepare(
      std::string{kPrices} +
      ", standing AS MATERIALIZED ("
      " SELECT COALESCE(a.merged_into, a.account_id) AS person, r.firm_id,"
      "  SUM(r.trades) AS trades, SUM(r.cash + r.quantity * COALESCE(p.price, 0)) AS made"
      " FROM firm_results r JOIN accounts a ON a.account_id = r.account_id"
      " LEFT JOIN prices p ON p.symbol = r.symbol WHERE r.day = ?1 GROUP BY 1, 2)"
      " SELECT s.person, a.display_name, a.kind, s.firm_id, s.trades, s.made FROM standing s"
      " JOIN accounts a ON a.account_id = s.person WHERE a.closed_at IS NULL"
      " ORDER BY s.person, s.firm_id");
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  std::vector<Results> people;
  rows->bind(1, *today);
  while (true) {
    const auto more = rows->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return people;
    }
    const std::int64_t person = rows->integer(0);
    if (people.empty() || people.back().account_id != person) {
      if (std::cmp_equal(people.size(), most)) {
        return people;
      }
      people.push_back({.account_id = person,
                        .display_name = rows->text(1),
                        .kind = rows->text(2),
                        .firms = {}});
    }
    people.back().firms.push_back(
        {.firm_id = rows->integer(3), .trades = rows->integer(4), .made = rows->integer(5)});
  }
}

}  // namespace dse::data
