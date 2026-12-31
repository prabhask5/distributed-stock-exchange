#include "dse/data/ledger.hpp"

#include "dse/common/cost.hpp"
#include "dse/common/schedule.hpp"

#include <array>
#include <map>
#include <string>
#include <utility>

namespace dse::data {

namespace {

/// The ledger's statements, in the order `Ledger::on` prepares them.
enum Sql : std::uint8_t {
  kGetApplied,
  kSetApplied,
  kSetStream,
  kInsertExecution,
  kUpsertOrder,
  kDropOrder,
  kIsBot,
  kMoveCash,
  kGetOwner,
  kGetPosition,
  kMoveShares,
  kDropEmptyPosition,
  kInsertPrint,
  kUpsertPrices,
  kInsertAccount,
  kInsertBalance,
  kAddToCandle,
  kAddToDay,
  kAddToFees,
  kStatements,
};

constexpr std::array<std::string_view, kStatements> kSql{
    "SELECT report_seq FROM applied WHERE market_id = ?",
    "INSERT INTO applied (market_id, report_seq) VALUES (?1, ?2)"
    " ON CONFLICT (market_id) DO UPDATE SET report_seq = ?2",
    "INSERT INTO applied (market_id, md_stream_seq) VALUES (?1, ?2)"
    " ON CONFLICT (market_id) DO UPDATE SET md_stream_seq = ?2 WHERE md_stream_seq < ?2",
    "INSERT INTO executions (market_id, report_seq, market_seq, stream_seq, time, gateway_id,"
    " account_id,"
    " client_order_id, original_client_order_id, order_id, exec_id, exec_type, order_status,"
    " reject_reason, symbol, side, type, time_in_force, price, stop_price, quantity, last_price,"
    " last_quantity, cumulative_quantity, leaves_quantity, cumulative_notional, trade_id,"
    " aggressor, trade_condition, affected_orders, fee, display, display_quantity) VALUES (?, ?, ?,"
    " ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
    // The order as the report describes it; the first report of an order is when it was made.
    "INSERT INTO orders (order_id, market_id, account_id, gateway_id, client_order_id, symbol,"
    " side, type, time_in_force, price, stop_price, quantity, cumulative_quantity,"
    " leaves_quantity, cumulative_notional, status, created_time, updated_time, updated_seq,"
    " display, display_quantity) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13,"
    " ?14, ?15, ?16, ?17, ?17, ?18, ?19, ?20)"
    " ON CONFLICT (order_id) DO UPDATE SET gateway_id = ?4, client_order_id = ?5, price = ?10,"
    " stop_price = ?11, quantity = ?12, cumulative_quantity = ?13, leaves_quantity = ?14,"
    " cumulative_notional = ?15, status = ?16, updated_time = ?17, updated_seq = ?18",
    "DELETE FROM orders WHERE order_id = ?1",
    "SELECT kind = 'bot' FROM accounts WHERE account_id = ?1",
    "INSERT INTO balances (account_id, cash) VALUES (?1, ?2)"
    " ON CONFLICT (account_id) DO UPDATE SET cash = cash + ?2",
    // The account whose cash and shares an account's trades move: itself,
    // unless it was merged into another.
    "SELECT COALESCE((SELECT merged_into FROM accounts WHERE account_id = ?1), ?1)",
    "SELECT quantity FROM positions WHERE account_id = ? AND symbol = ?",
    // A position that would come to nothing is first written as the amount
    // moved, which is never 0, and then dropped by the next statement.
    // The cost as `cost_after` has it; both are worked out from the row as it was.
    "INSERT INTO positions (account_id, symbol, quantity, cost)"
    " VALUES (?1, ?2, ?3, ?3 * ?4)"
    " ON CONFLICT (account_id, symbol) DO UPDATE SET quantity ="
    " CASE WHEN quantity + ?3 = 0 THEN ?3 ELSE quantity + ?3 END,"
    " cost = CASE WHEN quantity + ?3 = 0 THEN 0"
    " WHEN (quantity > 0) != (quantity + ?3 > 0) THEN (quantity + ?3) * ?4"
    " WHEN (?3 > 0) = (quantity > 0) THEN cost + ?3 * ?4"
    " ELSE cost + (cost / quantity) * ?3 + ((cost % quantity) * ?3) / quantity END",
    "DELETE FROM positions WHERE account_id = ?1 AND symbol = ?2 AND quantity = ?3 AND ?4 = 0",
    "INSERT OR IGNORE INTO trades (market_id, trade_id, symbol, time, price, quantity, aggressor,"
    " condition) VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
    "INSERT INTO last_prices (symbol, last, previous_close, updated_time) VALUES (?1, ?2, ?3, ?4)"
    " ON CONFLICT (symbol) DO UPDATE SET"
    " last = CASE WHEN ?2 = 0 THEN last ELSE ?2 END, previous_close = ?3, updated_time = ?4",
    "INSERT INTO accounts (account_id, kind, display_name, github_id, github_login,"
    " self_trade_prevention, starting_balance, created_at, last_seen_at)"
    " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
    "INSERT INTO balances (account_id, cash) VALUES (?, ?)",
    // A print opens its candle or adds to it: prints come in the order they happened.
    "INSERT INTO candles (symbol, interval_seconds, start_time, open, high, low, close, volume,"
    " notional) VALUES (?1, ?2, ?3, ?4, ?4, ?4, ?4, ?5, ?4 * ?5)"
    " ON CONFLICT (symbol, interval_seconds, start_time) DO UPDATE SET high = MAX(high, ?4),"
    " low = MIN(low, ?4), close = ?4, volume = volume + ?5, notional = notional + ?4 * ?5",
    "INSERT INTO day_stats (symbol, trading_day, start_time, open, high, low, close, volume,"
    " notional) VALUES (?1, ?2, ?3, ?4, ?4, ?4, ?4, ?5, ?4 * ?5)"
    " ON CONFLICT (symbol, trading_day) DO UPDATE SET high = MAX(high, ?4),"
    " low = MIN(low, ?4), close = ?4, volume = volume + ?5, notional = notional + ?4 * ?5",
    "INSERT INTO fees_due (account_id, amount) VALUES (?1, ?2)"
    " ON CONFLICT (account_id) DO UPDATE SET amount = amount + ?2",
};

constexpr std::int64_t kNanoseconds = 1'000'000'000;
constexpr std::int64_t kSecondsPerDay = 86'400;

/// The day `time` is in under the schedule, by the engine's own reckoning.
TradingDay day_under(const trading::Schedule& schedule, std::int64_t time) {
  const trading::PhaseWindow window = trading::phase_at(schedule, time);
  const std::int64_t length = schedule.kind == trading::ScheduleKind::real
                                  ? kSecondsPerDay
                                  : schedule.closed_seconds + schedule.pre_open_seconds +
                                        schedule.continuous_seconds + schedule.closing_call_seconds;
  return {.day = window.trading_day, .start_time = window.trading_day * length * kNanoseconds};
}

std::expected<std::vector<std::pair<std::int64_t, trading::Schedule>>, std::string> read_schedules(
    Database& database) {
  auto markets = database.prepare(
      "SELECT market_id, schedule_kind, closed_seconds, pre_open_seconds, continuous_seconds,"
      " closing_call_seconds, closing_cutoff_seconds FROM markets ORDER BY market_id");
  auto holidays = database.prepare("SELECT day FROM holidays WHERE market_id = ? ORDER BY day");
  if (!markets || !holidays) {
    return std::unexpected(!markets ? markets.error() : holidays.error());
  }
  std::vector<std::pair<std::int64_t, trading::Schedule>> schedules;
  while (true) {
    const auto more = markets->step();
    if (!more) {
      return std::unexpected(more.error());
    }
    if (!*more) {
      return schedules;
    }
    trading::Schedule schedule;
    schedule.kind = markets->text(1) == "real" ? trading::ScheduleKind::real
                                               : trading::ScheduleKind::compressed;
    schedule.closed_seconds = markets->integer(2);
    schedule.pre_open_seconds = markets->integer(3);
    schedule.continuous_seconds = markets->integer(4);
    schedule.closing_call_seconds = markets->integer(5);
    schedule.closing_cutoff_seconds = markets->integer(6);
    holidays->bind(1, markets->integer(0));
    while (true) {
      const auto day = holidays->step();
      if (!day) {
        return std::unexpected(day.error());
      }
      if (!*day || schedule.holiday_count == schedule.holidays.size()) {
        break;
      }
      schedule.holidays.at(schedule.holiday_count++) =
          static_cast<std::uint32_t>(holidays->integer(0));
    }
    holidays->reset();
    schedules.emplace_back(markets->integer(0), schedule);
  }
}

/// What balances and positions should be, as a query: every account's
/// starting balance, and the cash and shares its trades moved (a broken
/// trade moves them back), those that are no longer kept among them.
constexpr std::string_view kExpectedBalances =
    "SELECT account_id, SUM(cash) AS cash FROM ("
    " SELECT COALESCE(merged_into, account_id) AS account_id, starting_balance AS cash"
    " FROM accounts"
    " UNION ALL"
    " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = e.account_id),"
    "  e.account_id),"
    "  (CASE WHEN side = 0 THEN -1 ELSE 1 END) * (CASE WHEN exec_type = 9 THEN -1 ELSE 1 END)"
    "  * last_price * last_quantity"
    " FROM executions e WHERE exec_type IN (1, 9)"
    " UNION ALL"
    " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = j.account_id),"
    "  j.account_id), j.cash FROM adjustments j"
    " UNION ALL"
    " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = l.account_id),"
    "  l.account_id), l.cash FROM let_go_cash l"
    ") GROUP BY account_id";

// The sum has a name of its own: `quantity` in HAVING would be the report's column.
constexpr std::string_view kExpectedPositions =
    "SELECT account_id, symbol, SUM(moved) AS held FROM ("
    " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = e.account_id),"
    "  e.account_id) AS account_id, symbol,"
    "  (CASE WHEN side = 0 THEN 1 ELSE -1 END) * (CASE WHEN exec_type = 9 THEN -1 ELSE 1 END)"
    "  * last_quantity AS moved"
    " FROM executions e WHERE exec_type IN (1, 9)"
    " UNION ALL"
    " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = j.account_id),"
    "  j.account_id), j.symbol, j.quantity FROM adjustments j WHERE j.symbol IS NOT NULL"
    " UNION ALL"
    " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = l.account_id),"
    "  l.account_id), l.symbol, l.quantity FROM let_go_shares l"
    ") GROUP BY account_id, symbol HAVING held != 0";

/// One number from a statement that returns one row of one column; `otherwise` for no row.
std::expected<std::int64_t, std::string> one_number(Statement& statement, std::int64_t otherwise) {
  const auto row = statement.step();
  if (!row) {
    return std::unexpected(row.error());
  }
  const std::int64_t value = *row ? statement.integer(0) : otherwise;
  statement.reset();
  return value;
}

}  // namespace

std::expected<Ledger, std::string> Ledger::on(Database& database) {
  Ledger ledger;
  ledger.statements_.reserve(kStatements);
  for (const std::string_view sql : kSql) {
    auto statement = database.prepare(sql);
    if (!statement) {
      return std::unexpected(std::move(statement.error()));
    }
    ledger.statements_.push_back(std::move(*statement));
  }
  auto schedules = read_schedules(database);
  if (!schedules) {
    return std::unexpected(std::move(schedules.error()));
  }
  ledger.schedules_ = std::move(*schedules);
  ledger.database_ = &database;
  return ledger;
}

std::expected<void, std::string> Ledger::add_to_candles(const Print& print) {
  for (const std::int64_t interval : kCandleIntervals) {
    const std::int64_t length = interval * kNanoseconds;
    // Times are after the epoch; the remainder is of a positive number.
    if (auto added = statements_[kAddToCandle]
                         .bind(1, print.symbol)
                         .bind(2, interval)
                         .bind(3, print.time - (print.time % length))
                         .bind(4, print.price)
                         .bind(5, print.quantity)
                         .run();
        !added) {
      return added;
    }
  }
  const auto schedule = std::ranges::find(schedules_, print.market_id,
                                          &std::pair<std::int64_t, trading::Schedule>::first);
  if (schedule == schedules_.end()) {
    // A market the reference data does not have: its prints are kept, its days are not.
    return {};
  }
  const TradingDay day = day_under(schedule->second, print.time);
  return statements_[kAddToDay]
      .bind(1, print.symbol)
      .bind(2, day.day)
      .bind(3, day.start_time)
      .bind(4, print.price)
      .bind(5, print.quantity)
      .run();
}

std::expected<void, std::string> Ledger::create_account(const Account& account) {
  Statement& insert = statements_[kInsertAccount];
  insert.bind(1, account.account_id).bind(2, account.kind).bind(3, account.display_name);
  if (account.github_id) {
    insert.bind(4, *account.github_id);
  } else {
    insert.bind_null(4);
  }
  insert.bind(5, account.github_login)
      .bind(6, account.self_trade_prevention)
      .bind(7, account.starting_balance)
      .bind(8, account.created_at)
      .bind(9, account.last_seen_at);
  if (auto inserted = insert.run(); !inserted) {
    return inserted;
  }
  return statements_[kInsertBalance]
      .bind(1, account.account_id)
      .bind(2, account.starting_balance)
      .run();
}

std::expected<void, std::string> Ledger::market_data_read_to(std::int64_t market_id,
                                                             std::int64_t stream_seq) {
  return statements_[kSetStream].bind(1, market_id).bind(2, stream_seq).run();
}

std::expected<bool, std::string> Ledger::is_bot(std::int64_t account_id) {
  if (const auto known = bots_.find(account_id); known != bots_.end()) {
    return known->second;
  }
  statements_[kIsBot].bind(1, account_id);
  const auto bot = one_number(statements_[kIsBot], -1);
  if (!bot) {
    return std::unexpected(bot.error());
  }
  if (*bot >= 0) {
    bots_.emplace(account_id, *bot == 1);
  }
  return *bot == 1;
}

std::expected<void, std::string> Ledger::keep(const Execution& e) {
  Statement& insert = statements_[kInsertExecution];
  int parameter = 0;
  for (const std::int64_t value :
       {e.market_id, e.report_seq, e.market_seq, e.stream_seq, e.time, e.gateway_id, e.account_id,
        e.client_order_id, e.original_client_order_id, e.order_id, e.exec_id, e.exec_type,
        e.order_status, e.reject_reason}) {
    insert.bind(++parameter, value);
  }
  insert.bind(++parameter, e.symbol);
  for (const std::int64_t value :
       {e.side, e.type, e.time_in_force, e.price, e.stop_price, e.quantity, e.last_price,
        e.last_quantity, e.cumulative_quantity, e.leaves_quantity, e.cumulative_notional,
        e.trade_id, e.aggressor, e.trade_condition, e.affected_orders, e.fee, e.display,
        e.display_quantity}) {
    insert.bind(++parameter, value);
  }
  return insert.run();
}

std::expected<void, std::string> Ledger::bring_order_up_to_date(const Execution& e, bool bot) {
  // A report about an order says what the order is now. A rejected new order
  // has no order id, and the answers to cancels and mass cancels are not
  // about one order's state.
  const bool about_an_order =
      e.order_id != 0 && (e.exec_type == code::kOrderAccepted || e.exec_type == code::kTrade ||
                          e.exec_type == code::kCanceled || e.exec_type == code::kReplaced ||
                          e.exec_type == code::kExpired || e.exec_type == code::kRestated);
  if (!about_an_order) {
    return {};
  }
  if (bot && e.order_status > code::kLastOpenStatus) {
    return statements_[kDropOrder].bind(1, e.order_id).run();
  }
  Statement& order = statements_[kUpsertOrder];
  order.bind(1, e.order_id)
      .bind(2, e.market_id)
      .bind(3, e.account_id)
      .bind(4, e.gateway_id)
      // A cancel is answered under the request's id; the order keeps its own.
      .bind(5, e.exec_type == code::kCanceled && e.original_client_order_id != 0
                   ? e.original_client_order_id
                   : e.client_order_id)
      .bind(6, e.symbol)
      .bind(7, e.side)
      .bind(8, e.type)
      .bind(9, e.time_in_force)
      .bind(10, e.price)
      .bind(11, e.stop_price)
      .bind(12, e.quantity)
      .bind(13, e.cumulative_quantity)
      .bind(14, e.leaves_quantity)
      .bind(15, e.cumulative_notional)
      .bind(16, e.order_status)
      .bind(17, e.time)
      .bind(18, e.report_seq)
      .bind(19, e.display)
      .bind(20, e.display_quantity);
  return order.run();
}

std::expected<bool, std::string> Ledger::apply(const Execution& e) {
  statements_[kGetApplied].bind(1, e.market_id);
  const auto applied = one_number(statements_[kGetApplied], 0);
  if (!applied) {
    return std::unexpected(applied.error());
  }
  if (e.report_seq <= *applied) {
    return false;
  }
  const auto counted = [&] {
    return statements_[kSetApplied].bind(1, e.market_id).bind(2, e.report_seq).run();
  };
  if (e.exec_type == code::kOrdersTaken) {
    // That a gateway took an account is between it and the engine, and no part of the account's
    // history: each sign-in would leave one for every market.
    if (auto set = counted(); !set) {
      return std::unexpected(std::move(set.error()));
    }
    return true;
  }

  const auto bot = is_bot(e.account_id);
  if (!bot) {
    return std::unexpected(bot.error());
  }
  if (!*bot || e.exec_type == code::kTrade || e.exec_type == code::kTradeBreak) {
    if (auto kept = keep(e); !kept) {
      return std::unexpected(std::move(kept.error()));
    }
  }
  if (auto done = bring_order_up_to_date(e, *bot); !done) {
    return std::unexpected(std::move(done.error()));
  }

  if ((e.exec_type == code::kTrade || e.exec_type == code::kTradeBreak) && e.last_quantity != 0) {
    // A buy pays and receives shares; a sale the other way; a broken trade undoes it.
    const std::int64_t bought = e.side == code::kBuy ? 1 : -1;
    const std::int64_t way = e.exec_type == code::kTradeBreak ? -bought : bought;
    const std::int64_t shares = way * e.last_quantity;
    statements_[kGetOwner].bind(1, e.account_id);
    const auto owner = one_number(statements_[kGetOwner], e.account_id);
    if (!owner) {
      return std::unexpected(owner.error());
    }
    if (auto moved = statements_[kMoveCash]
                         .bind(1, *owner)
                         .bind(2, -way * e.last_price * e.last_quantity)
                         .run();
        !moved) {
      return std::unexpected(std::move(moved.error()));
    }
    if (e.fee != 0) {
      // Paid in the night (§ Data service, "The night").
      if (auto due = statements_[kAddToFees]
                         .bind(1, *owner)
                         .bind(2, e.exec_type == code::kTradeBreak ? -e.fee : e.fee)
                         .run();
          !due) {
        return std::unexpected(std::move(due.error()));
      }
    }
    // Whether the position comes to nothing has to be known before it is written.
    statements_[kGetPosition].bind(1, *owner).bind(2, e.symbol);
    const auto held = one_number(statements_[kGetPosition], 0);
    if (!held) {
      return std::unexpected(held.error());
    }
    if (auto moved = statements_[kMoveShares]
                         .bind(1, *owner)
                         .bind(2, e.symbol)
                         .bind(3, shares)
                         .bind(4, e.last_price)
                         .run();
        !moved) {
      return std::unexpected(std::move(moved.error()));
    }
    if (auto dropped = statements_[kDropEmptyPosition]
                           .bind(1, *owner)
                           .bind(2, e.symbol)
                           .bind(3, shares)
                           .bind(4, *held + shares)
                           .run();
        !dropped) {
      return std::unexpected(std::move(dropped.error()));
    }
  }

  if (auto set = counted(); !set) {
    return std::unexpected(std::move(set.error()));
  }
  return true;
}

std::expected<bool, std::string> Ledger::keep(const Print& print) {
  if (auto inserted = statements_[kInsertPrint]
                          .bind(1, print.market_id)
                          .bind(2, print.trade_id)
                          .bind(3, print.symbol)
                          .bind(4, print.time)
                          .bind(5, print.price)
                          .bind(6, print.quantity)
                          .bind(7, print.aggressor)
                          .bind(8, print.condition)
                          .run();
      !inserted) {
    return std::unexpected(std::move(inserted.error()));
  }
  // A print that was there already has been counted.
  if (database_->changes() != 1) {
    return false;
  }
  return add_to_candles(print).transform([] { return true; });
}

std::expected<void, std::string> Ledger::apply(const Print& print) {
  if (auto kept = keep(print); !kept) {
    return std::unexpected(std::move(kept.error()));
  }
  return market_data_read_to(print.market_id, print.stream_seq);
}

std::expected<std::int64_t, std::string> Ledger::print_what_was_reported(std::int64_t market_id) {
  // The two sides of a trade are two reports, one of them the aggressor's; none is in an auction.
  // More reports than this do not get lost between two reads of the market's data.
  auto trades = database_->prepare(
      "SELECT trade_id, symbol, MIN(time), last_price, last_quantity,"
      " MAX(CASE WHEN aggressor = 1 THEN side ELSE 0 END), trade_condition FROM"
      " (SELECT * FROM executions WHERE market_id = ?1 ORDER BY report_seq DESC LIMIT 20000)"
      " WHERE exec_type = ?2 AND last_quantity > 0 AND trade_id >"
      " COALESCE((SELECT MAX(trade_id) FROM trades WHERE market_id = ?1), 0)"
      " GROUP BY trade_id ORDER BY trade_id");
  if (!trades) {
    return std::unexpected(std::move(trades.error()));
  }
  trades->bind(1, market_id).bind(2, code::kTrade);
  std::vector<Print> missing;
  while (true) {
    const auto more = trades->step();
    if (!more) {
      return std::unexpected(more.error());
    }
    if (!*more) {
      break;
    }
    missing.push_back({.market_id = market_id,
                       .stream_seq = 0,
                       .trade_id = trades->integer(0),
                       .symbol = trades->text(1),
                       .time = trades->integer(2),
                       .price = trades->integer(3),
                       .quantity = trades->integer(4),
                       .aggressor = trades->integer(5),
                       .condition = trades->integer(6)});
  }
  for (const Print& print : missing) {
    if (auto kept = keep(print); !kept) {
      return std::unexpected(std::move(kept.error()));
    }
  }
  return static_cast<std::int64_t>(missing.size());
}

std::expected<void, std::string> Ledger::apply(const Prices& prices) {
  if (auto set = statements_[kUpsertPrices]
                     .bind(1, prices.symbol)
                     .bind(2, prices.last)
                     .bind(3, prices.previous_close)
                     .bind(4, prices.time)
                     .run();
      !set) {
    return set;
  }
  return market_data_read_to(prices.market_id, prices.stream_seq);
}

std::expected<AppliedTo, std::string> applied_to(Database& database, std::int64_t market_id) {
  auto statement =
      database.prepare("SELECT report_seq, md_stream_seq FROM applied WHERE market_id = ?");
  if (!statement) {
    return std::unexpected(std::move(statement.error()));
  }
  statement->bind(1, market_id);
  const auto row = statement->step();
  if (!row) {
    return std::unexpected(row.error());
  }
  return *row ? AppliedTo{statement->integer(0), statement->integer(1)} : AppliedTo{};
}

std::expected<std::optional<Account>, std::string> find_account(Database& database,
                                                                std::int64_t account_id) {
  auto statement = database.prepare(
      "SELECT account_id, kind, display_name, github_id, github_login, self_trade_prevention,"
      " starting_balance, created_at, last_seen_at FROM accounts WHERE account_id = ?");
  if (!statement) {
    return std::unexpected(std::move(statement.error()));
  }
  statement->bind(1, account_id);
  const auto row = statement->step();
  if (!row) {
    return std::unexpected(row.error());
  }
  if (!*row) {
    return std::nullopt;
  }
  Account account;
  account.account_id = statement->integer(0);
  account.kind = statement->text(1);
  account.display_name = statement->text(2);
  if (!statement->is_null(3)) {
    account.github_id = statement->integer(3);
  }
  account.github_login = statement->text(4);
  account.self_trade_prevention = statement->integer(5);
  account.starting_balance = statement->integer(6);
  account.created_at = statement->integer(7);
  account.last_seen_at = statement->integer(8);
  return account;
}

std::expected<std::int64_t, std::string> cash_of(Database& database, std::int64_t account_id) {
  auto statement = database.prepare("SELECT cash FROM balances WHERE account_id = ?");
  if (!statement) {
    return std::unexpected(std::move(statement.error()));
  }
  statement->bind(1, account_id);
  return one_number(*statement, 0);
}

std::expected<std::vector<Position>, std::string> positions_of(Database& database,
                                                               std::int64_t account_id) {
  auto statement = database.prepare(
      "SELECT symbol, quantity, cost FROM positions WHERE account_id = ? ORDER BY symbol");
  if (!statement) {
    return std::unexpected(std::move(statement.error()));
  }
  statement->bind(1, account_id);
  std::vector<Position> positions;
  while (true) {
    const auto row = statement->step();
    if (!row) {
      return std::unexpected(row.error());
    }
    if (!*row) {
      return positions;
    }
    positions.push_back({statement->text(0), statement->integer(1), statement->integer(2)});
  }
}

std::expected<bool, std::string> ledger_is_consistent(Database& database) {
  // Rows that are in one of the two and not in the other, either way round.
  const std::string differences =
      std::string("SELECT (SELECT COUNT(*) FROM (SELECT account_id, cash FROM balances EXCEPT ") +
      std::string(kExpectedBalances) + ")) + (SELECT COUNT(*) FROM (" +
      std::string(kExpectedBalances) +
      " EXCEPT SELECT account_id, cash FROM balances)) +"
      " (SELECT COUNT(*) FROM (SELECT account_id, symbol, quantity FROM positions EXCEPT " +
      std::string(kExpectedPositions) + ")) + (SELECT COUNT(*) FROM (" +
      std::string(kExpectedPositions) +
      " EXCEPT SELECT account_id, symbol, quantity FROM positions))";
  auto statement = database.prepare(differences);
  if (!statement) {
    return std::unexpected(std::move(statement.error()));
  }
  const auto count = one_number(*statement, 0);
  if (!count) {
    return std::unexpected(count.error());
  }
  return *count == 0;
}

namespace {

/// Works out every position's cost again from the executions and the adjustments, each
/// account's in the order they happened.
std::expected<void, std::string> cost_positions(Database& database) {
  // Every move of shares, each account's in the order they happened: a trade at its price
  // (a broken one the other way), an adjustment at no price. Within one moment, a market's
  // reports are in their own order, and an adjustment comes after them.
  auto moves = database.prepare(
      "SELECT owner, symbol, moved, price FROM ("
      " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = e.account_id),"
      "  e.account_id) AS owner, symbol,"
      "  (CASE WHEN side = 0 THEN 1 ELSE -1 END) * (CASE WHEN exec_type = 9 THEN -1 ELSE 1 END)"
      "  * last_quantity AS moved, last_price AS price, time AS at, 0 AS kind,"
      "  market_id AS tie, report_seq AS then_by"
      " FROM executions e WHERE exec_type IN (1, 9) AND last_quantity != 0"
      " UNION ALL"
      " SELECT COALESCE((SELECT merged_into FROM accounts a WHERE a.account_id = j.account_id),"
      "  j.account_id), j.symbol, j.quantity, 0, j.time, 1, j.adjustment_id, 0"
      " FROM adjustments j WHERE j.symbol IS NOT NULL"
      ") ORDER BY at, kind, tie, then_by");
  auto set =
      database.prepare("UPDATE positions SET cost = ?3 WHERE account_id = ?1 AND symbol = ?2");
  if (!moves || !set) {
    return std::unexpected(!moves ? moves.error() : set.error());
  }
  struct Held {
    std::int64_t quantity = 0;
    std::int64_t cost = 0;
  };
  std::map<std::pair<std::int64_t, std::string>, Held> held;
  while (true) {
    const auto row = moves->step();
    if (!row) {
      return std::unexpected(row.error());
    }
    if (!*row) {
      break;
    }
    Held& position = held[{moves->integer(0), moves->text(1)}];
    const std::int64_t moved = moves->integer(2);
    position.cost = cost_after(position.quantity, position.cost, moved, moves->integer(3));
    position.quantity += moved;
  }
  for (const auto& [key, position] : held) {
    if (position.quantity == 0) {
      continue;
    }
    if (auto written = set->bind(1, key.first).bind(2, key.second).bind(3, position.cost).run();
        !written) {
      return written;
    }
  }
  return {};
}

}  // namespace

std::expected<void, std::string> rebuild(Database& database) {
  return database.transaction([&]() -> std::expected<void, std::string> {
    return database
        // What a position cost cannot be worked out from executions that are no longer kept:
        // one that comes out as it was keeps what it had.
        .execute(std::string("CREATE TEMP TABLE had AS SELECT * FROM positions;"
                             " DELETE FROM balances; DELETE FROM positions;"
                             " INSERT INTO balances (account_id, cash) ") +
                 std::string(kExpectedBalances) +
                 "; INSERT INTO positions (account_id, symbol, quantity) " +
                 std::string(kExpectedPositions))
        .and_then([&] { return cost_positions(database); })
        .and_then([&] {
          return database.execute(
              "UPDATE positions SET cost = had.cost FROM temp.had WHERE"
              " had.account_id = positions.account_id AND had.symbol = positions.symbol"
              " AND had.quantity = positions.quantity AND EXISTS (SELECT 1 FROM let_go_shares l"
              "  WHERE l.symbol = positions.symbol AND COALESCE((SELECT merged_into FROM accounts a"
              "   WHERE a.account_id = l.account_id), l.account_id) = positions.account_id);"
              " DROP TABLE temp.had");
        });
  });
}

std::expected<std::optional<TradingDay>, std::string> trading_day_of(Database& database,
                                                                     std::int64_t market_id,
                                                                     std::int64_t time) {
  const auto schedules = read_schedules(database);
  if (!schedules) {
    return std::unexpected(schedules.error());
  }
  const auto schedule =
      std::ranges::find(*schedules, market_id, &std::pair<std::int64_t, trading::Schedule>::first);
  if (schedule == schedules->end()) {
    return std::nullopt;
  }
  return day_under(schedule->second, time);
}

}  // namespace dse::data
