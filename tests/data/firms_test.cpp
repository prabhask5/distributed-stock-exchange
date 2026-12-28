#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <string>

#include "dse/data/accounts.hpp"
#include "dse/data/firms.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service, "The firms": what the simulated traders do over a trading day and how people do
// against them, counted from the executions a little at a time.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kSecond = 1'000'000'000;
// A trading day of the market is 14,400 s; this is 2,000 s into one.
constexpr std::int64_t kDay = 14'400 * kSecond;
constexpr std::int64_t kMorning = ((1'800'000'000 * kSecond) / kDay * kDay) + (2'000 * kSecond);

struct Floor {
  Floor()
      : database(std::move(Database::open(scratch.file()).value())),
        ledger(made(database)),
        maker(bot("maker-1")),
        taker(bot("taker")),
        alice(guest()),
        bob(guest()) {
    // It counts what comes after it has first looked.
    count();
  }

  static Ledger made(Database& database) {
    EXPECT_TRUE(migrate(database, built_in_migrations(), 0).has_value());
    EXPECT_TRUE(database.execute(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
        " VALUES (1, 'main', 'compressed', 600, 600, 12000, 1200, 120, 90);"
        "INSERT INTO applied (market_id, report_seq) VALUES (1, 0);"
        "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
        " reference_price, volatility) VALUES ('QUILO', 1, 'Example Q', 'Industrials', 1, 100,"
        " 500000, 2000), ('MIRRW', 1, 'Example M', 'Financials', 1, 100, 200000, 2000)"));
    return std::move(Ledger::on(database).value());
  }

  std::int64_t bot(const std::string& name) {
    return change_account(
               database,
               {.action = AccountAction::create_bot, .request_key = ++key, .bot_name = name},
               kMorning)
        .value()
        .account_id;
  }
  std::int64_t guest() {
    return change_account(database, {.action = AccountAction::create_guest, .request_key = ++key},
                          kMorning)
        .value()
        .account_id;
  }

  void side(std::int64_t account, std::int64_t buy_or_sell, const std::string& symbol,
            std::int64_t quantity, std::int64_t dollars, std::int64_t time, std::int64_t order) {
    Execution e;
    e.market_id = 1;
    e.report_seq = ++report_seq;
    e.time = time;
    e.account_id = account;
    e.order_id = order;
    e.exec_type = code::kTrade;
    e.order_status = 2;
    e.symbol = symbol;
    e.side = buy_or_sell;
    e.last_quantity = quantity;
    e.last_price = dollars * kDollar;
    e.trade_id = trade;
    ASSERT_EQ(ledger.apply(e), true);
  }
  /// Both sides of a trade, as an engine tells them: one after the other.
  void trades(std::int64_t buyer, std::int64_t seller, const std::string& symbol,
              std::int64_t quantity, std::int64_t dollars, std::int64_t time = kMorning) {
    ++trade;
    side(buyer, code::kBuy, symbol, quantity, dollars, time, 1000 + (2 * trade));
    side(seller, 1, symbol, quantity, dollars, time, 1001 + (2 * trade));
  }
  void price(const std::string& symbol, std::int64_t dollars) {
    ASSERT_TRUE(ledger.apply(Prices{.market_id = 1,
                                    .stream_seq = ++stream_seq,
                                    .symbol = symbol,
                                    .time = kMorning,
                                    .last = dollars * kDollar,
                                    .previous_close = dollars * kDollar}));
  }

  void count(std::int64_t now = kMorning) {
    while (count_firms(database, now).value()) {
    }
  }
  Firm firm(std::int64_t account, std::int64_t now = kMorning) {
    const Firms all = firms(database, now).value();
    return *std::ranges::find(all.firms, account, &Firm::account_id);
  }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::uint64_t key = 0;
  std::int64_t report_seq = 0;
  std::int64_t stream_seq = 0;
  std::int64_t trade = 0;
  std::int64_t maker = 0;
  std::int64_t taker = 0;
  std::int64_t alice = 0;
  std::int64_t bob = 0;
};

TEST(Firms, AFirmHasMadeWhatItsTradesBroughtInAndWhatTheyLeftItAtTheLastPrice) {
  Floor floor;
  floor.trades(floor.taker, floor.maker, "QUILO", 100, 50);
  floor.trades(floor.maker, floor.taker, "QUILO", 300, 49);
  floor.price("QUILO", 51);
  floor.count();

  const Firms all = firms(floor.database, kMorning).value();
  ASSERT_EQ(all.firms.size(), 2U) << "people are not firms";
  EXPECT_EQ(all.trades, 2);
  EXPECT_EQ(all.with_people, 0);
  const Firm maker = floor.firm(floor.maker);
  EXPECT_EQ(maker.name, "maker-1");
  EXPECT_EQ(maker.trades, 2);
  EXPECT_EQ(maker.shares, 400);
  // +$5,000 - $14,700, and 200 shares worth $51.
  EXPECT_EQ(maker.made, 500 * kDollar);
  EXPECT_EQ(floor.firm(floor.taker).made, -500 * kDollar) << "one's gain is the other's loss";
  EXPECT_EQ(maker.minutes.back(), 2);
  EXPECT_EQ(std::ranges::count(maker.minutes, 0), kFirmMinutes - 1);
}

TEST(Firms, EachExecutionIsCountedOnceHoweverOftenItIsAsked) {
  Floor floor;
  floor.trades(floor.taker, floor.maker, "QUILO", 100, 50);
  floor.count();
  floor.count();
  floor.trades(floor.taker, floor.maker, "QUILO", 100, 50);
  floor.count();
  floor.count();
  EXPECT_EQ(floor.firm(floor.maker).trades, 2);
  EXPECT_EQ(firms(floor.database, kMorning).value().trades, 2);
}

TEST(Firms, ATradeOfWhichOneSideIsRecordedWaitsForTheOther) {
  Floor floor;
  floor.trades(floor.taker, floor.maker, "QUILO", 100, 50);
  ++floor.trade;
  floor.side(floor.alice, code::kBuy, "QUILO", 100, 50, kMorning, 9000);
  floor.count();
  EXPECT_EQ(floor.firm(floor.maker).trades, 1);
  floor.side(floor.maker, 1, "QUILO", 100, 50, kMorning, 9001);
  floor.count();
  EXPECT_EQ(floor.firm(floor.maker).trades, 2);
  EXPECT_EQ(firms(floor.database, kMorning).value().with_people, 1);
}

TEST(Firms, WhatWasThereBeforeItFirstLookedIsNotCounted) {
  Floor floor;
  ASSERT_TRUE(floor.database.execute("DELETE FROM firms_counted"));
  floor.trades(floor.taker, floor.maker, "QUILO", 100, 50);
  floor.count();
  EXPECT_EQ(floor.firm(floor.maker).trades, 0);
  floor.trades(floor.taker, floor.maker, "QUILO", 100, 50);
  floor.count();
  EXPECT_EQ(floor.firm(floor.maker).trades, 1);
}

TEST(Firms, WhatAFirmBoughtAndSoldIsToldWhenTheDayIsOver) {
  Floor floor;
  floor.trades(floor.taker, floor.maker, "QUILO", 100, 50);
  floor.trades(floor.maker, floor.taker, "MIRRW", 400, 20);
  floor.count();
  EXPECT_THAT(floor.firm(floor.maker).last_day_shares, IsEmpty()) << "the day goes on";
  EXPECT_THAT(floor.firm(floor.maker).last_day_largest, IsEmpty());

  const std::int64_t next = kMorning + kDay;
  floor.count(next);
  const Firm maker = floor.firm(floor.maker, next);
  EXPECT_THAT(maker.last_day_shares,
              ElementsAre(FirmHolding{"MIRRW", 400}, FirmHolding{"QUILO", -100}));
  EXPECT_THAT(maker.last_day_largest, ElementsAre(FirmOrder{"MIRRW", 0, 400, 8'000 * kDollar},
                                                  FirmOrder{"QUILO", 1, 100, 5'000 * kDollar}));
  EXPECT_EQ(maker.trades, 0) << "today it has yet to trade";
  EXPECT_EQ(maker.made, 0);

  // A day later still nobody has traded: the last day with a trade is still the last.
  floor.count(next + kDay);
  EXPECT_EQ(floor.firm(floor.maker, next + kDay).last_day_shares.size(), 2U);
  // And after a day with trades, that one is.
  floor.trades(floor.maker, floor.taker, "QUILO", 200, 50, next + (2 * kDay));
  floor.count(next + (3 * kDay));
  EXPECT_THAT(floor.firm(floor.maker, next + (3 * kDay)).last_day_shares,
              ElementsAre(FirmHolding{"QUILO", 200}));
}

TEST(Firms, TheLargestOrdersAreByWhatOfThemTraded) {
  Floor floor;
  for (std::int64_t i = 1; i <= 12; ++i) {
    floor.trades(floor.taker, floor.maker, "QUILO", i * 100, 50);
  }
  // One order that trades in three pieces is one, and the largest.
  for (int piece = 0; piece < 3; ++piece) {
    ++floor.trade;
    floor.side(floor.taker, code::kBuy, "MIRRW", 1000, 25, kMorning, 77'777);
    floor.side(floor.maker, 1, "MIRRW", 1000, 25, kMorning, 88'000 + piece);
    floor.count();
  }
  const std::int64_t next = kMorning + kDay;
  floor.count(next);
  const Firm taker = floor.firm(floor.taker, next);
  ASSERT_EQ(taker.last_day_largest.size(), static_cast<std::size_t>(kFirmLargest));
  EXPECT_EQ(taker.last_day_largest.front(), (FirmOrder{"MIRRW", 0, 3000, 75'000 * kDollar}));
  EXPECT_EQ(taker.last_day_largest[1], (FirmOrder{"QUILO", 0, 1200, 60'000 * kDollar}));
}

TEST(Firms, APersonStandsAgainstEachFirmTheyHaveTradedWithToday) {
  Floor floor;
  floor.trades(floor.alice, floor.maker, "QUILO", 100, 50);
  floor.trades(floor.taker, floor.alice, "QUILO", 100, 53);
  floor.trades(floor.bob, floor.alice, "QUILO", 10, 50);
  floor.trades(floor.bob, floor.maker, "MIRRW", 100, 20);
  floor.price("QUILO", 52);
  floor.price("MIRRW", 19);
  floor.count();

  const auto people = firm_results(floor.database, kMorning, 100).value();
  ASSERT_EQ(people.size(), 2U);
  EXPECT_EQ(people[0].account_id, floor.alice);
  EXPECT_EQ(people[0].kind, "guest");
  EXPECT_FALSE(people[0].display_name.empty());
  // Bought at 50 of the maker and worth 52; sold at 53 to the taker.
  EXPECT_THAT(people[0].firms, ElementsAre(Against{floor.maker, 1, 200 * kDollar},
                                           Against{floor.taker, 1, 100 * kDollar}));
  EXPECT_THAT(people[1].firms, ElementsAre(Against{floor.maker, 1, -100 * kDollar}))
      << "a trade between people is against no firm";
  EXPECT_EQ(firms(floor.database, kMorning).value().with_people, 4);
  EXPECT_EQ(firm_results(floor.database, kMorning, 1).value().size(), 1U);
  EXPECT_THAT(firm_results(floor.database, kMorning + kDay, 100).value(), IsEmpty())
      << "each day begins anew";
}

TEST(Firms, AResetBeginsAnewAndAMergeTakesTheGuestsResultsAlong) {
  Floor floor;
  const std::int64_t octocat = change_account(floor.database,
                                              {.action = AccountAction::sign_in_github,
                                               .request_key = 1001,
                                               .github_id = 7,
                                               .github_login = "octocat"},
                                              kMorning)
                                   .value()
                                   .account_id;
  floor.trades(floor.alice, floor.maker, "QUILO", 100, 50);
  floor.trades(floor.bob, floor.maker, "QUILO", 100, 50);
  floor.count();
  ASSERT_TRUE(
      change_account(floor.database,
                     {.action = AccountAction::reset, .request_key = 1002, .account_id = floor.bob},
                     kMorning)
          .has_value());
  ASSERT_TRUE(change_account(floor.database,
                             {.action = AccountAction::merge,
                              .request_key = 1003,
                              .account_id = floor.alice,
                              .other_account_id = octocat,
                              .keep = MergeKeep::both},
                             kMorning)
                  .has_value());
  // What the guest's open orders still trade is the account's.
  floor.trades(floor.alice, floor.maker, "QUILO", 100, 50);
  floor.count();
  const auto people = firm_results(floor.database, kMorning, 100).value();
  ASSERT_EQ(people.size(), 1U);
  EXPECT_EQ(people[0].account_id, octocat);
  EXPECT_EQ(people[0].display_name, "octocat");
  EXPECT_EQ(people[0].firms.at(0).trades, 2);
}

}  // namespace
}  // namespace dse::data
