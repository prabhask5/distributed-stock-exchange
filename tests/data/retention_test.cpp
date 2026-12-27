#include "dse/data/retention.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "dse/data/accounts.hpp"
#include "dse/data/credentials.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service, retention: what the data service lets go of, and what it never does.

namespace dse::data {
namespace {

using test::Scratch;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kNow = 1'800'000'000 * kSecond;
constexpr std::int64_t kDollar = 10'000;
constexpr const char* kToken = "dse_FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAK";

struct Books {
  Books() : database(migrated(scratch)), ledger(with_a_market(database)) {}

  /// One market that trades around the clock: the prints' trading days are by its schedule.
  [[nodiscard]] static Ledger with_a_market(Database& database) {
    EXPECT_TRUE(database.execute(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days) VALUES"
        " (1, 'main', 'compressed', 1200, 600, 12000, 600, 120, 90)"));
    return std::move(Ledger::on(database).value());
  }

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  /// A guest made at `when`.
  std::int64_t guest(std::int64_t when) {
    return change_account(database, {.action = AccountAction::create_guest, .request_key = ++key},
                          when)
        .value()
        .account_id;
  }
  /// A simulated trader made at `when`.
  std::int64_t bot(std::int64_t when) {
    return change_account(
               database,
               {.action = AccountAction::create_bot, .request_key = ++key, .bot_name = "maker"},
               when)
        .value()
        .account_id;
  }
  std::int64_t github(std::int64_t when) {
    return change_account(database,
                          {.action = AccountAction::sign_in_github,
                           .request_key = ++key,
                           .github_id = 583231,
                           .github_login = "octocat"},
                          when)
        .value()
        .account_id;
  }
  /// A session of the account, made at `when`.
  Credential session(std::int64_t account, std::int64_t when, const std::string& token = kToken,
                     const std::string& label = "session") {
    return change_credential(database,
                             {.action = CredentialAction::create_token,
                              .request_key = ++key,
                              .account_id = account,
                              .secret = token,
                              .label = label},
                             when)
        .value()
        .credential;
  }
  /// The account trades at `when`; `leaves` of its order stay open.
  void trade(std::int64_t account, std::int64_t when, std::int64_t leaves = 0) {
    Execution e;
    e.market_id = 1;
    e.report_seq = ++report_seq;
    e.market_seq = report_seq;
    e.stream_seq = report_seq;
    e.time = when;
    e.account_id = account;
    e.order_id = report_seq;
    e.exec_id = report_seq;
    e.exec_type = code::kTrade;
    e.order_status = leaves == 0 ? 2 : 1;
    e.symbol = "QUILO";
    e.side = code::kBuy;
    e.quantity = 10 + leaves;
    e.last_quantity = 10;
    e.last_price = 48 * kDollar;
    e.cumulative_quantity = 10;
    e.leaves_quantity = leaves;
    e.trade_id = report_seq;
    ASSERT_EQ(ledger.apply(e), true);
  }
  [[nodiscard]] std::int64_t number(const std::string& sql) {
    auto rows = database.prepare(sql);
    EXPECT_EQ(rows->step(), true) << sql;
    return rows->integer(0);
  }
  [[nodiscard]] std::int64_t rows_of(std::int64_t account) {
    std::int64_t rows = 0;
    for (const char* table :
         {"executions", "orders", "credentials", "balances", "positions", "accounts"}) {
      rows += number(std::string{"SELECT COUNT(*) FROM "} + table +
                     " WHERE account_id = " + std::to_string(account));
    }
    return rows;
  }
  Pruned pass(std::int64_t now, const RetentionOptions& options = {}) {
    const auto pruned = prune(database, now, options);
    EXPECT_TRUE(pruned.has_value()) << pruned.error();
    return pruned.value_or(Pruned{});
  }

  Trimmed trim(std::int64_t now, const RetentionOptions& options = {}, std::int64_t after = 0) {
    const auto trimmed = data::trim(database, now, options, after);
    EXPECT_TRUE(trimmed.has_value()) << trimmed.error();
    return trimmed.value_or(Trimmed{});
  }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::uint64_t key = 0;
  std::int64_t report_seq = 0;
};

TEST(Retention, AGuestNobodyHasUsedForThirtyDaysIsDeletedWithAllThatIsItsOwn) {
  Books books;
  const std::int64_t idle = books.guest(kNow);
  books.session(idle, kNow);
  books.trade(idle, kNow + kDay);
  const std::int64_t used = books.guest(kNow);
  books.session(used, kNow, "dse_FAKEOTHERFAKEOTHERFAKEOTHERFAKEOTHERFAKEOTHER");
  ASSERT_GT(books.rows_of(idle), 4);

  // Twenty-nine days after its last trade: both are there.
  EXPECT_EQ(books.pass(kNow + (30 * kDay)), Pruned{});
  // The other one is used on the thirtieth day (its session is checked).
  ASSERT_TRUE(mark_used(books.database,
                        books.number("SELECT credential_id FROM credentials"
                                     " WHERE account_id = " +
                                     std::to_string(used)),
                        kNow + (30 * kDay)));
  const Pruned pruned = books.pass(kNow + (31 * kDay) + 1);
  EXPECT_EQ(pruned.guests, 1);
  EXPECT_EQ(books.rows_of(idle), 0);
  EXPECT_GT(books.rows_of(used), 0);
  // What is left is what the accounts and executions that are left give.
  EXPECT_EQ(ledger_is_consistent(books.database), true);
  // And the print it made is the market's, not its own.
  EXPECT_EQ(books.pass(kNow + (31 * kDay) + 2).guests, 0);
}

TEST(Retention, AGuestWithAnOrderOpenOrThatAGatewayHoldsOrThatBecameSomeonesIsLeft) {
  Books books;
  const std::int64_t resting = books.guest(kNow);
  books.trade(resting, kNow, 5);  // five of its order are still open
  const std::int64_t held = books.guest(kNow);
  ASSERT_TRUE(books.database.execute(
      "INSERT INTO leases (account_id, gateway_id, expires_at)"
      " VALUES (" +
      std::to_string(held) + ", 501, " + std::to_string(kNow + (100 * kDay)) + ")"));
  const std::int64_t merged = books.guest(kNow);
  const std::int64_t person = books.github(kNow);
  ASSERT_EQ(change_account(books.database,
                           {.action = AccountAction::merge,
                            .request_key = 9'000,
                            .account_id = merged,
                            .other_account_id = person,
                            .keep = MergeKeep::both},
                           kNow)
                .value()
                .status,
            ChangeStatus::done);
  const std::int64_t gone = books.guest(kNow);

  const Pruned pruned = books.pass(kNow + (40 * kDay));
  EXPECT_EQ(pruned.guests, 1);
  EXPECT_EQ(books.rows_of(gone), 0);
  for (const std::int64_t account : {resting, held, merged, person}) {
    EXPECT_GT(books.rows_of(account), 0) << account;
  }
  // A person's account is never let go of, however long they stay away.
  EXPECT_EQ(books.pass(kNow + (4'000 * kDay)).guests, 1) << "the one a gateway held, by then";
  EXPECT_GT(books.rows_of(person), 0);
  EXPECT_GT(books.rows_of(merged), 0) << "its trades are the person's";
}

TEST(Retention, NoMoreGuestsAreDeletedInOnePassThanItIsToldTo) {
  Books books;
  for (int i = 0; i < 5; ++i) {
    books.guest(kNow);
  }
  const RetentionOptions two{.guests_at_once = 2};
  EXPECT_EQ(books.pass(kNow + (31 * kDay), two).guests, 2);
  EXPECT_EQ(books.pass(kNow + (31 * kDay), two).guests, 2);
  EXPECT_EQ(books.pass(kNow + (31 * kDay), two).guests, 1);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM accounts"), 0);
}

// § Web API: a session is good for ninety days after it was last used.
TEST(Retention, ASessionSlidesWithEveryUseAndEndsNinetyDaysAfterTheLast) {
  Books books;
  const std::int64_t person = books.github(kNow);
  const Credential session = books.session(person, kNow);
  const auto valid = [&](std::int64_t when) {
    return CredentialChecker::api_token(books.database, kToken, when).value().valid;
  };
  EXPECT_TRUE(valid(kNow + (90 * kDay)));
  EXPECT_FALSE(valid(kNow + (90 * kDay) + 1));
  // Used on the eightieth day, it is good until the hundred and seventieth.
  ASSERT_TRUE(mark_used(books.database, session.credential_id, kNow + (80 * kDay)));
  EXPECT_TRUE(valid(kNow + (170 * kDay)));
  EXPECT_FALSE(valid(kNow + (170 * kDay) + 1));
  // The pass marks it revoked, so that it is not listed as good; before that it was only
  // refused.
  EXPECT_EQ(books.pass(kNow + (170 * kDay)).sessions, 0);
  EXPECT_EQ(books.pass(kNow + (171 * kDay)).sessions, 1);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM credentials WHERE revoked_at IS NOT NULL"), 1);

  // A token its owner made for a program does not run out.
  const char* const made = "dse_FAKEPROGRAMFAKEPROGRAMFAKEPROGRAMFAKEPROGRAM";
  books.session(person, kNow, made, "notebook");
  EXPECT_TRUE(
      CredentialChecker::api_token(books.database, made, kNow + (4'000 * kDay)).value().valid);
  EXPECT_EQ(books.pass(kNow + (4'000 * kDay)).sessions, 0);
}

TEST(Retention, PrintsAndCandlesAreLetGoOfWhenTheyAreOlderThanTheyAreKeptFor) {
  Books books;
  const auto print = [&](std::int64_t id, std::int64_t when) {
    ASSERT_TRUE(books.ledger.apply(Print{.market_id = 1,
                                         .stream_seq = id,
                                         .trade_id = id,
                                         .symbol = "QUILO",
                                         .time = when,
                                         .price = 48 * kDollar,
                                         .quantity = 10}));
  };
  ASSERT_TRUE(books.database.execute(
      "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot, "
      "reference_price, volatility)"
      " VALUES ('QUILO', 1, 'Quillon Logistics', 'Industrials', 1, 100, 482000, 2200)"));
  print(1, kNow);
  print(2, kNow + (300 * kDay));
  const auto candles = [&](int interval) {
    return books.number("SELECT COUNT(*) FROM candles WHERE interval_seconds = " +
                        std::to_string(interval));
  };
  ASSERT_EQ(candles(1), 2);
  ASSERT_EQ(candles(3600), 2);

  // Two days after the second print its one-second candle goes; after a week the print.
  Trimmed trimmed = books.trim(kNow + (302 * kDay) + kSecond);
  EXPECT_EQ(trimmed.candles, 2);
  EXPECT_EQ(trimmed.prints, 1);
  EXPECT_EQ(candles(1), 0);
  EXPECT_EQ(candles(60), 2);
  EXPECT_EQ(books.trim(kNow + (307 * kDay)).prints, 0);
  EXPECT_EQ(books.trim(kNow + (307 * kDay) + 1).prints, 1);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM trades"), 0);
  // A year after the first print its candles and its day go, the second's stay.
  const std::int64_t year = kNow + (365 * kDay) + kSecond;
  EXPECT_EQ(books.trim(year).candles, 3);
  EXPECT_EQ(books.pass(year).days, 1);
  EXPECT_EQ(candles(60), 1);
  EXPECT_EQ(candles(3600), 1);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM day_stats"), 1);
  // Kept for a shorter time, those go too.
  EXPECT_EQ(books.trim(year, {.history = 30 * kDay}).candles, 3);
  EXPECT_EQ(books.pass(year, {.history = 30 * kDay}).days, 1);
}

// The simulated traders trade all day long: gigabytes a day of executions nobody asks for.
TEST(Retention, ABotsOldExecutionsAndTheOrdersTheyEndedGoAndItsBalancesStillAddUp) {
  Books books;
  const std::int64_t bot = books.bot(kNow);
  const std::int64_t person = books.guest(kNow);
  for (int hour = 0; hour < 10; ++hour) {
    books.trade(bot, kNow + (hour * kHour));
    books.trade(person, kNow + (hour * kHour));
  }
  books.trade(bot, kNow, 5);  // of an order that is still open
  const auto worth = [&](std::int64_t account) {
    return std::pair{cash_of(books.database, account), positions_of(books.database, account)};
  };
  const auto before = worth(bot);
  const std::int64_t persons_rows = books.rows_of(person);

  // Ten hours on, what is older than six goes: of hours 0 to 3, and the open order's trade.
  const Trimmed trimmed = books.trim(kNow + (10 * kHour) - 1);
  EXPECT_EQ(trimmed.executions, 5);
  EXPECT_EQ(trimmed.orders, 4);
  EXPECT_FALSE(trimmed.more);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM orders WHERE status = 1"), 1);
  EXPECT_EQ(books.rows_of(person), persons_rows) << "a person's are never let go of";
  EXPECT_EQ(worth(bot), before);
  EXPECT_EQ(ledger_is_consistent(books.database), true);
  // Made again from what is there, the balances are the same.
  ASSERT_TRUE(books.database.execute("UPDATE balances SET cash = 0; DELETE FROM positions"));
  EXPECT_EQ(ledger_is_consistent(books.database), false);
  ASSERT_TRUE(rebuild(books.database));
  EXPECT_EQ(worth(bot).first, before.first);
  ASSERT_EQ(worth(bot).second->size(), 1U);
  EXPECT_EQ(worth(bot).second->front().quantity, before.second->front().quantity);
  // And it goes on trading from there.
  books.trade(bot, kNow + (11 * kHour));
  EXPECT_EQ(books.trim(kNow + (40 * kDay)).executions, 7);
  EXPECT_EQ(
      books.number("SELECT COUNT(*) FROM executions WHERE account_id = " + std::to_string(bot)), 0);
  EXPECT_EQ(ledger_is_consistent(books.database), true);
}

TEST(Retention, OfAPersonsAccountTheNewestExecutionsAreKeptAndEveryAccountHasItsTurn) {
  Books books;
  std::vector<std::int64_t> people;
  for (int i = 0; i < 5; ++i) {
    people.push_back(books.guest(kNow));
    for (int k = 0; k < 10 * i; ++k) {
      books.trade(people.back(), kNow + k);
    }
  }
  const std::int64_t merged = people.back();  // forty trades, which become a GitHub account's
  const std::int64_t person = books.github(kNow);
  ASSERT_EQ(change_account(books.database,
                           {.action = AccountAction::merge,
                            .request_key = 9'000,
                            .account_id = merged,
                            .other_account_id = person,
                            .keep = MergeKeep::both},
                           kNow)
                .value()
                .status,
            ChangeStatus::done);
  const RetentionOptions some{.reports = 15, .accounts_at_once = 2};
  // Two accounts each time, then from the first again.
  Trimmed trimmed = books.trim(kNow + kDay, some);
  EXPECT_EQ(trimmed, (Trimmed{.after = people[1]}));
  trimmed = books.trim(kNow + kDay, some, trimmed.after);
  EXPECT_EQ(trimmed, (Trimmed{.executions = 20, .orders = 20, .after = people[3]}));
  trimmed = books.trim(kNow + kDay, some, trimmed.after);
  EXPECT_EQ(trimmed, (Trimmed{.executions = 25, .orders = 25, .after = person}));
  EXPECT_EQ(books.trim(kNow + kDay, some, trimmed.after), Trimmed{});
  EXPECT_EQ(
      books.number("SELECT MIN(time) FROM executions WHERE account_id = " + std::to_string(merged)),
      kNow + 25);
  EXPECT_EQ(ledger_is_consistent(books.database), true) << "the merged one's are the person's";
  // And with the account goes what was added up of it.
  EXPECT_EQ(books.pass(kNow + (40 * kDay)).guests, 4);
  EXPECT_EQ(ledger_is_consistent(books.database), true);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM let_go_shares"), 1);
}

TEST(Retention, ARebuildAfterATrimKeepsWhatThePositionsCost) {
  Books books;
  const std::int64_t person = books.guest(kNow);
  for (int k = 0; k < 30; ++k) {
    books.trade(person, kNow + k);
  }
  const std::int64_t cost = books.number("SELECT cost FROM positions");
  ASSERT_GT(cost, 0);
  EXPECT_EQ(books.trim(kNow + kDay, {.reports = 10}).executions, 20);
  ASSERT_TRUE(books.database.execute("UPDATE balances SET cash = 1"));
  ASSERT_EQ(ledger_is_consistent(books.database), false);
  ASSERT_TRUE(rebuild(books.database));
  EXPECT_EQ(ledger_is_consistent(books.database), true);
  EXPECT_EQ(books.number("SELECT cost FROM positions"), cost);
}

TEST(Retention, ATrimLetsGoOfNoMoreThanItIsToldToTheOldestFirst) {
  Books books;
  const std::int64_t bot = books.bot(kNow);
  for (int i = 0; i < 25; ++i) {
    books.trade(bot, kNow + (24 - i));
  }
  const RetentionOptions ten{.rows_at_once = 10};
  EXPECT_EQ(books.trim(kNow + kDay, ten), (Trimmed{.executions = 10, .orders = 10, .more = true}));
  EXPECT_EQ(books.number("SELECT MIN(time) FROM executions"), kNow + 10);
  EXPECT_TRUE(books.trim(kNow + kDay, ten).more);
  EXPECT_EQ(books.trim(kNow + kDay, ten), (Trimmed{.executions = 5, .orders = 5}));
  EXPECT_EQ(books.trim(kNow + kDay, ten), Trimmed{});
  EXPECT_EQ(ledger_is_consistent(books.database), true);
}

}  // namespace
}  // namespace dse::data
