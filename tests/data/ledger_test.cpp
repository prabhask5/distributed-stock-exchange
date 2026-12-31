#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <array>

#include <map>
#include <random>

#include "dse/data/history.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service: balances and positions are updated from execution reports,
// idempotently by the market's sequence number, and are derived state: a
// rebuild from the executions must give the same.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kSell = 1;

struct Books {
  Books() : database(migrated(scratch)), ledger(std::move(Ledger::on(database).value())) {}

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  void account(std::int64_t id, std::int64_t dollars) {
    ASSERT_TRUE(ledger.create_account({.account_id = id,
                                       .kind = "guest",
                                       .display_name = "swift-otter-" + std::to_string(id),
                                       .starting_balance = dollars * kDollar,
                                       .created_at = 5,
                                       .last_seen_at = 5}));
  }

  /// A report of market 1, numbered next, about `order_id` of `account`.
  Execution report(std::int64_t exec_type, std::int64_t account, std::int64_t order_id) {
    Execution e;
    e.market_id = 1;
    e.report_seq = ++report_seq;
    // Market data is numbered in between: the market's own count runs ahead.
    e.market_seq = report_seq * 3;
    e.stream_seq = report_seq;
    e.time = 1'000 + report_seq;
    e.gateway_id = 7;
    e.account_id = account;
    e.client_order_id = 100 + order_id;
    e.order_id = order_id;
    e.exec_id = report_seq;
    e.exec_type = exec_type;
    e.symbol = "QUILO";
    e.price = 48 * kDollar;
    e.quantity = 100;
    e.leaves_quantity = 100;
    return e;
  }

  /// A fill of `quantity` at `price` for the order.
  Execution fill(std::int64_t account, std::int64_t order_id, std::int64_t side,
                 std::int64_t quantity, std::int64_t price, std::int64_t leaves) {
    Execution e = report(code::kTrade, account, order_id);
    e.side = side;
    e.last_quantity = quantity;
    e.last_price = price;
    e.cumulative_quantity = 100 - leaves;
    e.leaves_quantity = leaves;
    e.cumulative_notional = (100 - leaves) * price;
    e.order_status = leaves == 0 ? 2 : 1;
    e.trade_id = report_seq;
    return e;
  }

  [[nodiscard]] std::int64_t count(const std::string& table) {
    auto rows = database.prepare("SELECT COUNT(*) FROM " + table);
    EXPECT_EQ(rows->step(), true);
    return rows->integer(0);
  }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::int64_t report_seq = 0;
};

TEST(Ledger, AnAccountStartsWithItsStartingBalanceAsCash) {
  Books books;
  ASSERT_TRUE(books.ledger.create_account({.account_id = 4,
                                           .kind = "github",
                                           .display_name = "octo",
                                           .github_id = 99,
                                           .github_login = "octo",
                                           .self_trade_prevention = 3,
                                           .starting_balance = 100'000 * kDollar,
                                           .created_at = 11,
                                           .last_seen_at = 12}));
  const auto found = find_account(books.database, 4);
  ASSERT_TRUE(found.has_value() && found->has_value());
  const Account account = found->value_or(Account{});
  EXPECT_EQ(account.kind, "github");
  EXPECT_EQ(account.github_id, 99);
  EXPECT_EQ(account.self_trade_prevention, 3);
  EXPECT_EQ(account.starting_balance, 100'000 * kDollar);
  EXPECT_EQ(cash_of(books.database, 4), 100'000 * kDollar);
  EXPECT_THAT(*positions_of(books.database, 4), IsEmpty());
  EXPECT_FALSE(find_account(books.database, 5)->has_value());
  EXPECT_EQ(ledger_is_consistent(books.database), true);

  // The same account again is refused, by its id and by its GitHub id.
  EXPECT_FALSE(books.ledger.create_account({.account_id = 4, .display_name = "again"}));
  EXPECT_FALSE(
      books.ledger.create_account({.account_id = 6, .display_name = "twin", .github_id = 99}));
}

// Four of five reports are about a quote that a simulated trader put, moved or pulled. Kept, they
// were most of what the disk had to do, and nobody ever asked for them.
TEST(Ledger, OfASimulatedTraderOnlyItsTradesAreKeptAndItsOrdersWhileTheyAreOpen) {
  Books books;
  ASSERT_TRUE(books.ledger.create_account({.account_id = 1,
                                           .kind = "bot",
                                           .display_name = "maker",
                                           .starting_balance = 100'000 * kDollar,
                                           .created_at = 5,
                                           .last_seen_at = 5}));
  books.account(2, 100'000);
  EXPECT_EQ(books.ledger.apply(books.report(code::kOrderAccepted, 1, 11)), true);
  Execution moved = books.report(code::kReplaced, 1, 11);
  moved.price = 47 * kDollar;
  moved.display_quantity = 40;
  EXPECT_EQ(books.ledger.apply(moved), true);
  EXPECT_EQ(books.count("executions"), 0);

  // The order is there as it is now, which is what a gateway that takes over the traders, or an
  // engine without its journal, goes on from.
  const auto open = [&] { return order_status(books.database, 1, true, 0, 10).value().rows; };
  ASSERT_EQ(open().size(), 1U);
  const Execution now = open().front();
  EXPECT_EQ(now.order_id, 11);
  EXPECT_EQ(now.report_seq, moved.report_seq);
  EXPECT_EQ(now.price, 47 * kDollar);
  EXPECT_EQ(now.symbol, "QUILO");
  EXPECT_EQ(now.leaves_quantity, 100);
  EXPECT_EQ(now.client_order_id, 111);
  EXPECT_EQ(now.gateway_id, 7);
  EXPECT_EQ(open_orders(books.database, 0, 0, 10).value().rows, open());

  // Partly filled it is still open, and the trade is kept; filled or pulled, it is gone.
  EXPECT_EQ(books.ledger.apply(books.fill(1, 11, code::kBuy, 60, 47 * kDollar, 40)), true);
  EXPECT_EQ(books.count("executions"), 1);
  ASSERT_EQ(open().size(), 1U);
  EXPECT_EQ(open().front().leaves_quantity, 40);
  EXPECT_EQ(open().front().last_quantity, 60);
  EXPECT_EQ(books.ledger.apply(books.fill(1, 11, code::kBuy, 40, 47 * kDollar, 0)), true);
  EXPECT_EQ(books.count("executions"), 2);
  EXPECT_EQ(books.count("orders"), 0);
  EXPECT_EQ(books.ledger.apply(books.report(code::kOrderAccepted, 1, 12)), true);
  Execution pulled = books.report(code::kCanceled, 1, 12);
  pulled.order_status = 3;
  pulled.leaves_quantity = 0;
  EXPECT_EQ(books.ledger.apply(pulled), true);
  EXPECT_EQ(books.count("orders"), 0);
  EXPECT_EQ(books.count("executions"), 2);
  EXPECT_EQ(ledger_is_consistent(books.database), true);

  // Every report is counted all the same, so that none is asked for again; a person's are kept.
  EXPECT_EQ(applied_to(books.database, 1)->report_seq, pulled.report_seq);
  Execution persons = books.report(code::kOrderAccepted, 2, 13);
  EXPECT_EQ(books.ledger.apply(persons), true);
  persons = books.report(code::kCanceled, 2, 13);
  persons.order_status = 3;
  EXPECT_EQ(books.ledger.apply(persons), true);
  EXPECT_EQ(books.count("executions"), 4);
  EXPECT_EQ(books.count("orders"), 1);
}

TEST(Ledger, ATradeMovesCashAndSharesAndTheOrderFollowsItsReports) {
  Books books;
  books.account(1, 100'000);
  books.account(2, 100'000);
  Execution accepted = books.report(code::kOrderAccepted, 1, 11);
  EXPECT_EQ(books.ledger.apply(accepted), true);
  EXPECT_EQ(cash_of(books.database, 1), 100'000 * kDollar) << "an order alone moves nothing";

  // Account 1 buys 60 at $48.10 from account 2, then 40 at $48.20.
  ASSERT_EQ(books.ledger.apply(books.fill(2, 12, kSell, 60, 481'000, 40)), true);
  ASSERT_EQ(books.ledger.apply(books.fill(1, 11, code::kBuy, 60, 481'000, 40)), true);
  ASSERT_EQ(books.ledger.apply(books.fill(2, 12, kSell, 40, 482'000, 0)), true);
  ASSERT_EQ(books.ledger.apply(books.fill(1, 11, code::kBuy, 40, 482'000, 0)), true);

  const std::int64_t paid = 48'140'000;  // 60 at $48.10 and 40 at $48.20
  EXPECT_EQ(cash_of(books.database, 1), (100'000 * kDollar) - paid);
  EXPECT_EQ(cash_of(books.database, 2), (100'000 * kDollar) + paid);
  // The shares cost what was paid for them; those that are owed, less than nothing: what they
  // brought.
  EXPECT_THAT(*positions_of(books.database, 1), ElementsAre(Position{"QUILO", 100, paid}));
  EXPECT_THAT(*positions_of(books.database, 2), ElementsAre(Position{"QUILO", -100, -paid}));

  auto order = books.database.prepare(
      "SELECT status, cumulative_quantity, leaves_quantity, cumulative_notional, created_time,"
      " updated_time, updated_seq, client_order_id FROM orders WHERE order_id = 11");
  ASSERT_EQ(order->step(), true);
  EXPECT_EQ(order->integer(0), 2) << "filled";
  EXPECT_EQ(order->integer(1), 100);
  EXPECT_EQ(order->integer(2), 0);
  EXPECT_EQ(order->integer(3), 100 * 482'000) << "as the last report said";
  EXPECT_EQ(order->integer(4), 1'001) << "when its first report came";
  EXPECT_EQ(order->integer(5), 1'005);
  EXPECT_EQ(order->integer(6), 5);
  EXPECT_EQ(order->integer(7), 111);
  EXPECT_EQ(books.count("executions"), 5);
  EXPECT_EQ(books.count("orders"), 2);
  EXPECT_EQ(applied_to(books.database, 1), (AppliedTo{.report_seq = 5}));
  EXPECT_EQ(ledger_is_consistent(books.database), true);
}

TEST(Ledger, AReportAlreadyAppliedChangesNothing) {
  Books books;
  books.account(1, 1'000);
  const Execution bought = books.fill(1, 11, code::kBuy, 10, 480'000, 90);
  ASSERT_EQ(books.ledger.apply(bought), true);
  const std::int64_t cash = *cash_of(books.database, 1);

  // The same report again, and an older one that was never seen, as a
  // retransmission after a restart may bring them.
  EXPECT_EQ(books.ledger.apply(bought), false);
  Execution older = bought;
  older.report_seq = 0;
  older.last_quantity = 500;
  EXPECT_EQ(books.ledger.apply(older), false);
  EXPECT_EQ(cash_of(books.database, 1), cash);
  EXPECT_THAT(*positions_of(books.database, 1), ElementsAre(Position{"QUILO", 10, 4'800'000}));
  EXPECT_EQ(books.count("executions"), 1);

  // Another market counts for itself.
  Execution elsewhere = bought;
  elsewhere.market_id = 2;
  elsewhere.symbol = "NIMBQ";
  EXPECT_EQ(books.ledger.apply(elsewhere), true);
  EXPECT_EQ(applied_to(books.database, 2)->report_seq, 1);
  EXPECT_EQ(applied_to(books.database, 3), AppliedTo{});
  EXPECT_EQ(ledger_is_consistent(books.database), true);
}

TEST(Ledger, APositionThatComesToNothingIsGone) {
  Books books;
  books.account(1, 1'000);
  ASSERT_EQ(books.ledger.apply(books.fill(1, 11, code::kBuy, 30, 480'000, 70)), true);
  ASSERT_EQ(books.ledger.apply(books.fill(1, 12, kSell, 10, 490'000, 90)), true);
  // A third of the shares went, and a third of what the thirty cost with them, whatever
  // they were sold at.
  EXPECT_THAT(*positions_of(books.database, 1), ElementsAre(Position{"QUILO", 20, 9'600'000}));
  ASSERT_EQ(books.ledger.apply(books.fill(1, 12, kSell, 20, 490'000, 70)), true);
  EXPECT_THAT(*positions_of(books.database, 1), IsEmpty());
  EXPECT_EQ(ledger_is_consistent(books.database), true) << "no position is what is expected too";
  EXPECT_EQ(cash_of(books.database, 1), (1'000 * kDollar) + (30 * std::int64_t{10'000}));
  // And through nothing to the other side: sold short.
  ASSERT_EQ(books.ledger.apply(books.fill(1, 12, kSell, 5, 490'000, 65)), true);
  EXPECT_THAT(*positions_of(books.database, 1), ElementsAre(Position{"QUILO", -5, -2'450'000}));
  EXPECT_EQ(ledger_is_consistent(books.database), true);
}

TEST(Ledger, EveryKindOfReportIsKeptAndOnlyThoseAboutAnOrderChangeIt) {
  Books books;
  books.account(1, 1'000);
  ASSERT_EQ(books.ledger.apply(books.report(code::kOrderAccepted, 1, 11)), true);

  // Replaced under a new id and with a new price: the order has both now.
  Execution replaced = books.report(code::kReplaced, 1, 11);
  replaced.client_order_id = 555;
  replaced.original_client_order_id = 111;
  replaced.price = 49 * kDollar;
  replaced.quantity = 80;
  replaced.leaves_quantity = 80;
  ASSERT_EQ(books.ledger.apply(replaced), true);
  // Brought to the band.
  Execution restated = books.report(code::kRestated, 1, 11);
  restated.client_order_id = 555;
  restated.price = 485'000;
  restated.quantity = 80;
  restated.leaves_quantity = 80;
  ASSERT_EQ(books.ledger.apply(restated), true);

  // A cancel that was refused, a rejected new order and the end of a mass cancel: kept, no order.
  Execution cancel_rejected = books.report(7, 1, 0);
  cancel_rejected.reject_reason = 10;
  ASSERT_EQ(books.ledger.apply(cancel_rejected), true);
  Execution rejected = books.report(code::kRejected, 1, 0);
  rejected.reject_reason = 5;
  rejected.order_status = 4;
  ASSERT_EQ(books.ledger.apply(rejected), true);
  Execution mass_done = books.report(8, 1, 0);
  mass_done.affected_orders = 3;
  ASSERT_EQ(books.ledger.apply(mass_done), true);
  EXPECT_EQ(books.count("orders"), 1);
  EXPECT_EQ(books.count("executions"), 6);

  // Cancelled: answered under the cancel request's id, the order keeps its own.
  Execution canceled = books.report(code::kCanceled, 1, 11);
  canceled.client_order_id = 900;
  canceled.original_client_order_id = 555;
  canceled.price = 485'000;
  canceled.quantity = 80;
  canceled.leaves_quantity = 0;
  canceled.order_status = 3;
  ASSERT_EQ(books.ledger.apply(canceled), true);
  auto order = books.database.prepare(
      "SELECT client_order_id, price, quantity, leaves_quantity, status FROM orders");
  ASSERT_EQ(order->step(), true);
  EXPECT_EQ(order->integer(0), 555);
  EXPECT_EQ(order->integer(1), 485'000);
  EXPECT_EQ(order->integer(2), 80);
  EXPECT_EQ(order->integer(3), 0);
  EXPECT_EQ(order->integer(4), 3);

  auto kept = books.database.prepare(
      "SELECT exec_type, reject_reason, affected_orders FROM executions ORDER BY report_seq");
  std::vector<std::int64_t> types;
  while (kept->step().value_or(false)) {
    types.push_back(kept->integer(0));
  }
  EXPECT_THAT(types, ElementsAre(0, 3, 6, 7, 4, 8, 2));
  EXPECT_EQ(cash_of(books.database, 1), 1'000 * kDollar);
}

TEST(Ledger, ThatAGatewayTookAnAccountIsCountedAndNotKept) {
  Books books;
  books.account(41, 100'000);
  EXPECT_EQ(books.ledger.apply(books.report(code::kOrdersTaken, 41, 0)), true);
  EXPECT_EQ(books.count("executions"), 0);
  auto applied = books.database.prepare("SELECT report_seq FROM applied WHERE market_id = 1");
  ASSERT_EQ(applied->step(), true);
  EXPECT_EQ(applied->integer(0), 1);
}

TEST(Ledger, ABrokenTradeGivesBackWhatTheTradeMoved) {
  Books books;
  books.account(1, 1'000);
  ASSERT_EQ(books.ledger.apply(books.fill(1, 11, code::kBuy, 30, 480'000, 70)), true);
  Execution broken = books.fill(1, 11, code::kBuy, 30, 480'000, 100);
  broken.exec_type = code::kTradeBreak;
  ASSERT_EQ(books.ledger.apply(broken), true);
  EXPECT_EQ(cash_of(books.database, 1), 1'000 * kDollar);
  EXPECT_THAT(*positions_of(books.database, 1), IsEmpty());
  const auto consistent = ledger_is_consistent(books.database);
  ASSERT_TRUE(consistent.has_value()) << consistent.error();
  EXPECT_TRUE(*consistent);
}

TEST(Ledger, PrintsAndLastPricesAreKeptOnce) {
  Books books;
  const Print print{.market_id = 1,
                    .stream_seq = 4,
                    .trade_id = 9,
                    .symbol = "QUILO",
                    .time = 77,
                    .price = 481'000,
                    .quantity = 60,
                    .aggressor = 0,
                    .condition = 1};
  ASSERT_TRUE(books.ledger.apply(print));
  Print again = print;
  again.price = 1;
  ASSERT_TRUE(books.ledger.apply(again)) << "the print that is there stays as it is";
  auto trade =
      books.database.prepare("SELECT symbol, time, price, quantity, condition FROM trades");
  ASSERT_EQ(trade->step(), true);
  EXPECT_EQ(trade->text(0), "QUILO");
  EXPECT_EQ(trade->integer(2), 481'000);
  EXPECT_EQ(trade->integer(4), 1);
  EXPECT_EQ(trade->step(), false);

  const auto prices = [&] {
    auto row = books.database.prepare("SELECT last, previous_close FROM last_prices");
    EXPECT_EQ(row->step(), true);
    return std::pair(row->integer(0), row->integer(1));
  };
  ASSERT_TRUE(books.ledger.apply(Prices{.market_id = 1,
                                        .stream_seq = 5,
                                        .symbol = "QUILO",
                                        .time = 78,
                                        .last = 481'000,
                                        .previous_close = 482'000}));
  EXPECT_EQ(prices(), std::pair(std::int64_t{481'000}, std::int64_t{482'000}));
  // The day ends: statistics without a last trade leave the last price and bring the new close.
  ASSERT_TRUE(books.ledger.apply(Prices{.market_id = 1,
                                        .stream_seq = 9,
                                        .symbol = "QUILO",
                                        .time = 99,
                                        .last = 0,
                                        .previous_close = 481'000}));
  EXPECT_EQ(prices(), std::pair(std::int64_t{481'000}, std::int64_t{481'000}));
  EXPECT_EQ(applied_to(books.database, 1), (AppliedTo{.md_stream_seq = 9}));
  // The place in the market data never goes back.
  ASSERT_TRUE(books.ledger.apply(print));
  EXPECT_EQ(applied_to(books.database, 1)->md_stream_seq, 9);
}

TEST(Ledger, ThePrintsOfAMarketWhoseDataWasLostAreMadeOfItsReports) {
  Books books;
  books.account(1, 1'000'000);
  books.account(2, 1'000'000);
  const auto trade = [&](std::int64_t trade_id, std::int64_t aggressor, std::int64_t condition) {
    for (const std::int64_t account : {1, 2}) {
      const std::int64_t order = account == 1 ? 11 : 12;
      const std::int64_t shares = trade_id;
      Execution side = books.fill(account, order, account == 1 ? code::kBuy : kSell, shares,
                                  (40 + trade_id) * kDollar, 0);
      side.trade_id = trade_id;
      side.aggressor = account == aggressor ? 1 : 0;
      side.trade_condition = condition;
      side.time = 1'000 * trade_id;
      ASSERT_EQ(books.ledger.apply(side), true);
    }
  };
  trade(1, 1, 0);
  trade(2, 2, 0);
  trade(3, 0, 1);  // of an auction
  const Print printed{.market_id = 1,
                      .stream_seq = 4,
                      .trade_id = 1,
                      .symbol = "QUILO",
                      .time = 1'000,
                      .price = 41 * kDollar,
                      .quantity = 1,
                      .aggressor = 0,
                      .condition = 0};
  ASSERT_TRUE(books.ledger.apply(printed));
  EXPECT_EQ(books.ledger.print_what_was_reported(1), 2);
  auto prints = books.database.prepare(
      "SELECT trade_id, time, price, quantity, aggressor, condition FROM trades ORDER BY trade_id");
  std::vector<std::array<std::int64_t, 6>> all;
  while (prints->step().value_or(false)) {
    all.push_back({prints->integer(0), prints->integer(1), prints->integer(2), prints->integer(3),
                   prints->integer(4), prints->integer(5)});
  }
  EXPECT_THAT(all, ElementsAre(std::array<std::int64_t, 6>{1, 1'000, 41 * kDollar, 1, 0, 0},
                               std::array<std::int64_t, 6>{2, 2'000, 42 * kDollar, 2, 1, 0},
                               std::array<std::int64_t, 6>{3, 3'000, 43 * kDollar, 3, 0, 1}));
  // The candles have each of them once, and the market's data was read no further by it.
  auto candle = books.database.prepare(
      "SELECT volume, close FROM candles WHERE interval_seconds = 3600 AND symbol = 'QUILO'");
  ASSERT_EQ(candle->step(), true);
  EXPECT_EQ(candle->integer(0), 6);
  EXPECT_EQ(candle->integer(1), 43 * kDollar);
  EXPECT_EQ(applied_to(books.database, 1)->md_stream_seq, 4);
  // Another time there is nothing more to print; nor for a market without reports.
  EXPECT_EQ(books.ledger.print_what_was_reported(1), 0);
  EXPECT_EQ(books.ledger.print_what_was_reported(2), 0);
}

TEST(Ledger, RebuildMakesTheDerivedStateAgainFromAccountsAndExecutions) {
  Books books;
  books.account(1, 1'000);
  books.account(2, 2'000);
  ASSERT_EQ(books.ledger.apply(books.fill(1, 11, code::kBuy, 30, 480'000, 70)), true);
  ASSERT_EQ(books.ledger.apply(books.fill(2, 12, kSell, 30, 480'000, 70)), true);
  // An account nobody created trades too (a test's, or one lost): it counts from nothing.
  ASSERT_EQ(books.ledger.apply(books.fill(9, 13, kSell, 5, 470'000, 95)), true);
  ASSERT_EQ(ledger_is_consistent(books.database), true);
  const std::int64_t cash = *cash_of(books.database, 1);

  // Damage of every kind: a wrong amount, a row too many, a row missing.
  ASSERT_TRUE(
      books.database.execute("UPDATE balances SET cash = cash + 1 WHERE account_id = 1;"
                             "INSERT INTO positions (account_id, symbol, quantity)"
                             " VALUES (2, 'NIMBQ', 3);"
                             "DELETE FROM positions WHERE account_id = 9;"
                             "DELETE FROM balances WHERE account_id = 2"));
  EXPECT_EQ(ledger_is_consistent(books.database), false);
  ASSERT_TRUE(rebuild(books.database));
  EXPECT_EQ(ledger_is_consistent(books.database), true);
  EXPECT_EQ(cash_of(books.database, 1), cash);
  EXPECT_EQ(cash_of(books.database, 2), (2'000 * kDollar) + std::int64_t{14'400'000});
  EXPECT_EQ(cash_of(books.database, 9), 2'350'000);
  EXPECT_THAT(*positions_of(books.database, 2), ElementsAre(Position{"QUILO", -30, -14'400'000}));
  EXPECT_THAT(*positions_of(books.database, 9), ElementsAre(Position{"QUILO", -5, -2'350'000}));
}

// Random trading between a few accounts, with every report offered more than
// once and in bursts of repeats, against arithmetic done the plain way.
TEST(Ledger, RandomTradingWithRepeatsAgreesWithPlainArithmeticAndWithARebuild) {
  Books books;
  std::mt19937_64 random(17);
  const std::array<std::string, 3> symbols{"QUILO", "NIMBQ", "PEBLQ"};
  std::map<std::int64_t, std::int64_t> cash;
  std::map<std::pair<std::int64_t, std::string>, std::int64_t> shares;
  std::map<std::pair<std::int64_t, std::string>, std::int64_t> costs;
  for (std::int64_t account = 1; account <= 5; ++account) {
    books.account(account, 50'000);
    cash[account] = 50'000 * kDollar;
  }
  std::vector<Execution> sent;
  for (int i = 0; i < 3'000; ++i) {
    const auto account = static_cast<std::int64_t>(1 + (random() % 6));  // 6 was never created
    const std::int64_t side = random() % 2 == 0 ? code::kBuy : kSell;
    const auto quantity = static_cast<std::int64_t>(1 + (random() % 200));
    const auto price = static_cast<std::int64_t>(20'000 + (random() % 500'000));
    Execution e = books.fill(account, static_cast<std::int64_t>(1 + (random() % 40)), side,
                             quantity, price, 0);
    e.symbol = symbols.at(random() % symbols.size());
    if (random() % 10 == 0) {
      e.exec_type = code::kCanceled;  // not a trade: nothing moves
    } else {
      cash[account] += (side == code::kBuy ? -1 : 1) * price * quantity;
      // What the shares held cost, in plain arithmetic: shares that add to a position, on either
      // side of nothing, cost their price; shares that take from it take their part of the cost;
      // and those that take it through nothing cost their price for as many as are then left.
      std::int64_t& held = shares[{account, e.symbol}];
      std::int64_t& cost = costs[{account, e.symbol}];
      const std::int64_t after = held + (side == code::kBuy ? quantity : -quantity);
      const std::int64_t moved = after - held;
      if (after == 0) {
        cost = 0;
      } else if (held == 0 || (held > 0) != (after > 0)) {
        cost = after * price;
      } else if ((moved > 0) == (held > 0)) {
        cost += moved * price;
      } else {
        cost += (cost / held * moved) + ((cost % held) * moved / held);
      }
      held = after;
    }
    sent.push_back(e);
    ASSERT_EQ(books.ledger.apply(e), true);
    // What a retransmission brings: some of the recent reports again.
    for (int repeat = 0; repeat < 3 && random() % 4 == 0; ++repeat) {
      ASSERT_EQ(books.ledger.apply(
                    sent.at(sent.size() - 1 - (random() % std::min<std::size_t>(sent.size(), 20)))),
                false);
    }
  }
  for (const auto& [account, expected] : cash) {
    EXPECT_EQ(cash_of(books.database, account), expected) << "account " << account;
  }
  for (std::int64_t account = 1; account <= 6; ++account) {
    std::vector<Position> expected;
    for (const std::string& symbol :
         {std::string("NIMBQ"), std::string("PEBLQ"), std::string("QUILO")}) {
      if (const std::int64_t held = shares[{account, symbol}]; held != 0) {
        expected.push_back({symbol, held, costs[{account, symbol}]});
      }
    }
    EXPECT_EQ(*positions_of(books.database, account), expected) << "account " << account;
  }
  EXPECT_EQ(books.count("executions"), 3'000);
  EXPECT_EQ(ledger_is_consistent(books.database), true);
  // And made again from the executions alone, the costs with the rest.
  std::map<std::int64_t, std::vector<Position>> before;
  for (std::int64_t account = 1; account <= 6; ++account) {
    before[account] = *positions_of(books.database, account);
  }
  ASSERT_TRUE(books.database.execute("UPDATE positions SET cost = 7"));
  ASSERT_TRUE(rebuild(books.database));
  for (std::int64_t account = 1; account <= 6; ++account) {
    EXPECT_EQ(*positions_of(books.database, account), before[account]) << "account " << account;
  }
}

}  // namespace
}  // namespace dse::data
