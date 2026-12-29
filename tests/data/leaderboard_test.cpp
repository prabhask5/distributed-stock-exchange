#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>

#include "dse/data/accounts.hpp"
#include "dse/data/fortunes.hpp"
#include "dse/data/leaderboard.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Product and § Data service, the leaderboard: human accounts by return over the
// current trading day and since they were made.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::IsEmpty;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kSecond = 1'000'000'000;
// A trading day of the market is 14,400 s; this is 100 s into one.
constexpr std::int64_t kDay = 14'400 * kSecond;
constexpr std::int64_t kMorning = ((1'800'000'000 * kSecond) / kDay * kDay) + (100 * kSecond);
constexpr std::int64_t kBuy = 0;
constexpr std::int64_t kSell = 1;

/// One market and two symbols at $50 and $20; accounts trade against nobody
/// in particular, at the prices the test says.
struct Books {
  Books() : database(migrated(scratch)), ledger(with_market(database)) {}

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  [[nodiscard]] static Ledger with_market(Database& database) {
    EXPECT_TRUE(database.execute(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
        " VALUES (1, 'main', 'compressed', 600, 600, 12000, 1200, 120, 90);"
        "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
        " reference_price, volatility) VALUES ('QUILO', 1, 'Example Q', 'Industrials', 1, 100,"
        " 500000, 2000), ('MIRRW', 1, 'Example M', 'Financials', 1, 100, 200000, 2000)"));
    return std::move(Ledger::on(database).value());
  }

  std::int64_t guest() {
    return change_account(database, {.action = AccountAction::create_guest, .request_key = ++key},
                          kMorning)
        .value()
        .account_id;
  }

  std::int64_t github(const std::string& login) {
    return change_account(database,
                          {.action = AccountAction::sign_in_github,
                           .request_key = ++key,
                           .github_id = static_cast<std::int64_t>(key),
                           .github_login = login},
                          kMorning)
        .value()
        .account_id;
  }

  void trade(std::int64_t account, std::int64_t side, const std::string& symbol,
             std::int64_t quantity, std::int64_t dollars) {
    Execution e;
    e.market_id = 1;
    e.report_seq = ++report_seq;
    e.time = kMorning;
    e.account_id = account;
    e.order_id = report_seq;
    e.exec_type = code::kTrade;
    e.symbol = symbol;
    e.side = side;
    e.last_quantity = quantity;
    e.last_price = dollars * kDollar;
    e.trade_id = report_seq;
    ASSERT_EQ(ledger.apply(e), true);
  }

  /// The symbol's last trade and previous close, as its statistics say.
  void price(const std::string& symbol, std::int64_t last_dollars, std::int64_t close_dollars) {
    ASSERT_TRUE(ledger.apply(Prices{.market_id = 1,
                                    .stream_seq = ++stream_seq,
                                    .symbol = symbol,
                                    .time = kMorning,
                                    .last = last_dollars * kDollar,
                                    .previous_close = close_dollars * kDollar}));
  }

  Board board(Period period, std::int64_t seconds_later = 0, std::int64_t own = 0) {
    EXPECT_TRUE(refresh_leaderboard(database, kMorning + (seconds_later * kSecond)));
    return leaderboard(database, period, own, 64).value();
  }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::uint64_t key = 0;
  std::int64_t report_seq = 0;
  std::int64_t stream_seq = 0;
};

TEST(Leaderboard, RanksTheAccountsThatHaveTradedByTheirReturnSinceTheyWereMade) {
  Books books;
  const std::int64_t winner = books.github("octocat");
  const std::int64_t loser = books.guest();
  const std::int64_t idle = books.guest();
  // Both buy 1,000 QUILO at $50; one sells at $60, the other at $45.
  books.trade(winner, kBuy, "QUILO", 1000, 50);
  books.trade(winner, kSell, "QUILO", 1000, 60);
  books.trade(loser, kBuy, "QUILO", 1000, 50);
  books.trade(loser, kSell, "QUILO", 1000, 45);

  const Board board = books.board(Period::all, 0, loser);
  ASSERT_EQ(board.rows.size(), 2U) << "an account that has not traded is not on it";
  EXPECT_EQ(board.rows[0], (Ranked{.rank = 1,
                                   .account_id = winner,
                                   .display_name = "octocat",
                                   .kind = "github",
                                   .equity = 110'000 * kDollar,
                                   .return_bp = 1000}));
  EXPECT_EQ(board.rows[1].account_id, loser);
  EXPECT_EQ(board.rows[1].kind, "guest");
  EXPECT_EQ(board.rows[1].return_bp, -500);
  EXPECT_EQ(board.own, board.rows[1]);
  EXPECT_EQ(board.accounts, 2);
  EXPECT_EQ(board.computed_at, kMorning);
  EXPECT_EQ(books.board(Period::all, 0, idle).own.rank, 0);
}

TEST(Leaderboard, PositionsAreWorthTheirLastPriceOrThePreviousCloseOrTheReferencePrice) {
  Books books;
  const std::int64_t account = books.guest();
  books.trade(account, kBuy, "QUILO", 100, 50);
  books.trade(account, kBuy, "MIRRW", 100, 20);
  // Nothing known of either yet: the reference prices, at which it bought.
  EXPECT_EQ(books.board(Period::all).rows[0].equity, 100'000 * kDollar);
  // QUILO has traded today at $55; MIRRW has not, and closed yesterday at $18.
  books.price("QUILO", 55, 50);
  books.price("MIRRW", 0, 18);
  const Board board = books.board(Period::all);
  EXPECT_EQ(board.rows[0].equity, (100'000 + 500 - 200) * kDollar);
  EXPECT_EQ(board.rows[0].return_bp, 30);
}

TEST(Leaderboard, BotsAndAccountsNobodyCanUseAreNotOnIt) {
  Books books;
  ASSERT_TRUE(books.ledger.create_account({.account_id = 5,
                                           .kind = "bot",
                                           .display_name = "market-maker-1",
                                           .starting_balance = 100'000 * kDollar}));
  const std::int64_t github = books.github("octocat");
  const std::int64_t merged = books.guest();
  const std::int64_t closed = books.guest();
  for (const std::int64_t account : {std::int64_t{5}, github, merged, closed}) {
    books.trade(account, kBuy, "QUILO", 10, 50);
  }
  const auto merge = [&](std::int64_t guest, MergeKeep keep) {
    return change_account(books.database,
                          {.action = AccountAction::merge,
                           .request_key = ++books.key,
                           .account_id = guest,
                           .other_account_id = github,
                           .keep = keep},
                          kMorning)
        .value()
        .status;
  };
  ASSERT_EQ(merge(merged, MergeKeep::both), ChangeStatus::done);
  ASSERT_EQ(merge(closed, MergeKeep::github), ChangeStatus::done);

  books.price("QUILO", 60, 50);
  const Board board = books.board(Period::all);
  ASSERT_EQ(board.rows.size(), 1U);
  EXPECT_EQ(board.rows[0].account_id, github);
  // 20 shares up $10 each, against the starting balances of both: 0.10 %.
  EXPECT_EQ(board.rows[0].equity, (200'000 + 200) * kDollar);
  EXPECT_EQ(board.rows[0].return_bp, 10);
}

// It is worked out every ten seconds, and the leases wait for it: twenty thousand accounts once
// took it a minute (the square of their number), and nobody could trade.
TEST(Leaderboard, ManyAccountsTakeItNoLongerThanTheyAreMany) {
  Books books;
  constexpr int kAccounts = 5'000;
  ASSERT_TRUE(books.database.transaction([&]() -> std::expected<void, std::string> {
    for (int i = 0; i < kAccounts; ++i) {
      books.trade(books.guest(), code::kBuy, "QUILO", 10, 50);
    }
    return {};
  }));
  const auto began = std::chrono::steady_clock::now();
  ASSERT_TRUE(refresh_leaderboard(books.database, kMorning));
  // It took 0.01 s where it was written and 7 s before.
  EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(2));
  EXPECT_EQ(leaderboard(books.database, Period::day, 0, 64)->accounts, kAccounts);
}

TEST(Leaderboard, TheDaysReturnIsMeasuredFromTheFirstWorkingOutOfTheTradingDay) {
  Books books;
  const std::int64_t early = books.guest();
  const std::int64_t late = books.guest();
  books.trade(early, kBuy, "QUILO", 1000, 50);
  books.price("QUILO", 50, 50);
  ASSERT_EQ(books.board(Period::day).rows.size(), 1U);
  EXPECT_EQ(books.board(Period::day).rows[0].return_bp, 0) << "marked at $100,000";

  // The price goes to $55; another account starts trading at that price.
  books.price("QUILO", 55, 50);
  books.trade(late, kBuy, "QUILO", 1000, 55);
  Board day = books.board(Period::day, 20);
  ASSERT_EQ(day.rows.size(), 2U);
  EXPECT_EQ(day.rows[0].account_id, early);
  EXPECT_EQ(day.rows[0].return_bp, 500);
  EXPECT_EQ(day.rows[1].return_bp, 0) << "it was marked when it came onto the board";

  // The next trading day: everyone starts from what they have, and all time is as it was.
  books.price("QUILO", 60, 55);
  day = books.board(Period::day, 14'400);
  EXPECT_EQ(day.rows[0].return_bp, 0);
  EXPECT_EQ(day.rows[1].return_bp, 0);
  const Board all = books.board(Period::all, 14'400);
  EXPECT_EQ(all.rows[0].account_id, early);
  EXPECT_EQ(all.rows[0].return_bp, 1000);
  EXPECT_EQ(all.rows[1].return_bp, 500);
  // Later in that day the price falls back.
  books.price("QUILO", 57, 55);
  day = books.board(Period::day, 14'500);
  EXPECT_EQ(day.rows[0].return_bp, -272) << "$3,000 of the $110,000 it began the day with";
  EXPECT_EQ(day.rows[1].return_bp, -285);
}

TEST(Leaderboard, AResetStartsTheAccountsDayOver) {
  Books books;
  const std::int64_t account = books.guest();
  books.trade(account, kBuy, "QUILO", 1000, 50);
  books.price("QUILO", 50, 50);
  ASSERT_EQ(books.board(Period::day).rows[0].return_bp, 0);
  books.price("QUILO", 40, 50);
  ASSERT_EQ(books.board(Period::day, 10).rows[0].return_bp, -1000);

  ASSERT_EQ(change_account(
                books.database,
                {.action = AccountAction::reset, .request_key = ++books.key, .account_id = account},
                kMorning)
                .value()
                .status,
            ChangeStatus::done);
  const Board day = books.board(Period::day, 20);
  EXPECT_EQ(day.rows[0].equity, 100'000 * kDollar);
  EXPECT_EQ(day.rows[0].return_bp, 0);
  EXPECT_EQ(books.board(Period::all, 20).rows[0].return_bp, 0);
}

TEST(Leaderboard, EqualReturnsAreInTheOrderTheAccountsWereMadeAndTheBoardIsOnlyTheFirstAsked) {
  Books books;
  std::vector<std::int64_t> accounts;
  for (int i = 0; i < 5; ++i) {
    accounts.push_back(books.guest());
    books.trade(accounts.back(), kBuy, "QUILO", 1, 50);
  }
  EXPECT_TRUE(refresh_leaderboard(books.database, kMorning));
  const Board board = leaderboard(books.database, Period::all, accounts[4], 3).value();
  ASSERT_EQ(board.rows.size(), 3U);
  EXPECT_EQ(board.rows[0].account_id, accounts[0]);
  EXPECT_EQ(board.rows[2].rank, 3);
  EXPECT_EQ(board.own.rank, 5) << "an account's own place, though it is not among the first";
  EXPECT_EQ(board.accounts, 5);
  // Before it has ever been worked out there is nothing, not an error.
  Books fresh;
  const Board none = leaderboard(fresh.database, Period::day, 0, 64).value();
  EXPECT_THAT(none.rows, IsEmpty());
  EXPECT_EQ(none.computed_at, 0);
}

TEST(Leaderboard, TheWeekAndTheMonthAreMeasuredFromWhatItWasWorthThen) {
  Books books;
  constexpr std::int64_t kCalendarDay = 86'400;
  const std::int64_t old = books.guest();
  books.trade(old, kBuy, "QUILO", 1000, 50);
  books.price("QUILO", 50, 50);
  // $100,000 today, $110,000 in 25 days, $121,000 in 35.
  const auto on_day = [&](std::int64_t day, std::int64_t price) {
    books.price("QUILO", price, 50);
    ASSERT_TRUE(keep_fortunes(books.database, kMorning + (day * kCalendarDay * kSecond)));
  };
  on_day(0, 50);
  on_day(25, 60);
  books.price("QUILO", 71, 50);
  const std::int64_t now = 35 * kCalendarDay;
  EXPECT_EQ(books.board(Period::week, now).rows[0].return_bp, 1000) << "from $110,000";
  EXPECT_EQ(books.board(Period::month, now).rows[0].return_bp, 2100) << "from $100,000";
  EXPECT_EQ(books.board(Period::all, now).rows[0].return_bp, 2100);

  // One that is younger than a week is measured from what it started with.
  const std::int64_t young = books.guest();
  ASSERT_TRUE(books.database.execute("UPDATE accounts SET created_at = " +
                                     std::to_string(kMorning + (34 * kCalendarDay * kSecond)) +
                                     " WHERE account_id = " + std::to_string(young)));
  books.trade(young, kBuy, "QUILO", 1000, 66);
  const Board week = books.board(Period::week, now);
  ASSERT_EQ(week.rows.size(), 2U);
  EXPECT_EQ(week.rows[1].account_id, young);
  EXPECT_EQ(week.rows[1].return_bp, 500);
}

}  // namespace
}  // namespace dse::data
