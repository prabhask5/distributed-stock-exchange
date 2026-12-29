#include "dse/data/fortunes.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <string>

#include "dse/data/accounts.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service, "Over time": what every account has made, day by day, and what the exchange did.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kSecond = 1'000'000'000;
// A trading day of the market is 28,800 s.
constexpr std::int64_t kTradingDay = 28'800 * kSecond;
constexpr std::int64_t kStart = 1'800'000'000 * kSecond / kTradingDay * kTradingDay;

struct Exchange {
  Exchange()
      : database(std::move(Database::open(scratch.file()).value())), ledger(made(database)) {}

  static Ledger made(Database& database) {
    EXPECT_TRUE(migrate(database, built_in_migrations(), 0).has_value());
    EXPECT_TRUE(database.execute(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
        " VALUES (1, 'main', 'compressed', 3600, 1800, 22800, 600, 120, 90);"
        "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
        " reference_price, volatility) VALUES ('QUILO', 1, 'Example Q', 'Industrials', 1, 100,"
        " 500000, 2000);"
        "INSERT INTO companies (symbol, shares, base) VALUES ('QUILO', 1000, 500000)"));
    return std::move(Ledger::on(database).value());
  }

  AccountChanged change(AccountChange asked, std::int64_t now = kStart) {
    asked.request_key = ++key;
    return change_account(database, asked, now).value();
  }
  std::int64_t guest() { return change({.action = AccountAction::create_guest}).account_id; }
  std::int64_t bot(const std::string& name) {
    return change({.action = AccountAction::create_bot, .bot_name = name}).account_id;
  }

  void trade(std::int64_t account, std::int64_t side, std::int64_t quantity, std::int64_t dollars) {
    Execution e;
    e.market_id = 1;
    e.report_seq = ++report_seq;
    e.time = kStart;
    e.account_id = account;
    e.order_id = report_seq;
    e.exec_type = code::kTrade;
    e.symbol = "QUILO";
    e.side = side;
    e.last_quantity = quantity;
    e.last_price = dollars * kDollar;
    e.trade_id = report_seq;
    ASSERT_EQ(ledger.apply(e), true);
  }
  void price(std::int64_t dollars) {
    ASSERT_TRUE(ledger.apply(Prices{.market_id = 1,
                                    .stream_seq = ++stream_seq,
                                    .symbol = "QUILO",
                                    .time = kStart,
                                    .last = dollars * kDollar,
                                    .previous_close = 50 * kDollar}));
  }
  Fortune of(std::int64_t account, std::int64_t now = kStart) {
    const auto all = fortunes(database, now, 100).value();
    const auto found = std::ranges::find(all, account, &Fortune::account_id);
    return found == all.end() ? Fortune{} : *found;
  }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::uint64_t key = 0;
  std::int64_t report_seq = 0;
  std::int64_t stream_seq = 0;
};

TEST(Fortunes, ADayIsKeptOnceAsItBeganAndWhatIsMadeIsCountedFromTheBeginning) {
  Exchange exchange;
  const std::int64_t trader = exchange.guest();
  const std::int64_t idle = exchange.guest();
  exchange.trade(trader, code::kBuy, 100, 50);
  exchange.price(50);
  ASSERT_TRUE(keep_fortunes(exchange.database, kStart));
  exchange.price(60);
  ASSERT_TRUE(keep_fortunes(exchange.database, kStart + kSecond)) << "that day is there already";
  ASSERT_TRUE(keep_fortunes(exchange.database, kStart + kTradingDay));
  exchange.price(45);

  const Fortune made = exchange.of(trader, kStart + kTradingDay);
  EXPECT_EQ(made.made, -500 * kDollar);
  EXPECT_EQ(made.equity, 99'500 * kDollar);
  EXPECT_THAT(made.days,
              ElementsAre(MadeBy{kStart, 0}, MadeBy{kStart + kTradingDay, 1'000 * kDollar}));
  EXPECT_EQ(exchange.of(idle).account_id, 0) << "nothing is told of who has not traded";

  const auto days = exchange_days(exchange.database, 10).value();
  ASSERT_THAT(days, SizeIs(2));
  EXPECT_EQ(days[0].index, 100'000);
  EXPECT_EQ(days[1].index, 120'000);
  EXPECT_THAT(exchange_days(exchange.database, 1).value(), ElementsAre(days[1])) << "the newest";
}

TEST(Fortunes, ASimulatedTradersSharesAreGivenAndThatItWentBrokeStaysWithIt) {
  Exchange exchange;
  const std::int64_t maker = exchange.bot("maker-1");
  EXPECT_EQ(exchange.of(maker).made, 0) << "the shares it began with are not earned";
  EXPECT_EQ(exchange.of(maker).kind, "bot");
  exchange.price(51);
  EXPECT_EQ(exchange.of(maker).made, 0) << "nor is what they rise";
  exchange.trade(maker, code::kBuy, 10, 50);
  EXPECT_EQ(exchange.of(maker).made, 10 * kDollar);

  const std::int64_t small = exchange.bot("small-001");
  const std::int64_t began_with = exchange.of(small).equity;
  exchange.trade(small, code::kBuy, 10, 51);
  exchange.price(40);
  EXPECT_EQ(exchange.of(small).made, -110 * kDollar);
  exchange.change({.action = AccountAction::reset, .account_id = small}, kStart + kSecond);
  const Fortune anew = exchange.of(small);
  EXPECT_EQ(anew.equity, began_with);
  EXPECT_EQ(anew.made, -110 * kDollar);
  EXPECT_EQ(anew.times_broke, 1);
}

TEST(Fortunes, APersonWhoBeginsAnewDoesSoInAll) {
  Exchange exchange;
  const std::int64_t person = exchange.guest();
  exchange.trade(person, code::kBuy, 100, 50);
  exchange.price(40);
  ASSERT_TRUE(keep_fortunes(exchange.database, kStart));
  exchange.change({.action = AccountAction::reset, .account_id = person}, kStart + kSecond);
  EXPECT_EQ(exchange.of(person).made, 0);
  EXPECT_THAT(exchange.of(person).days, IsEmpty());
}

TEST(Fortunes, AYearFitsWithEveryDayOfTheLastTwoWeeks) {
  Exchange exchange;
  const std::int64_t person = exchange.guest();
  exchange.trade(person, code::kBuy, 1, 50);
  ASSERT_TRUE(exchange.database.transaction([&]() -> std::expected<void, std::string> {
    for (std::int64_t day = 0; day < std::int64_t{3} * 365; ++day) {
      if (auto kept = keep_fortunes(exchange.database, kStart + (day * kTradingDay)); !kept) {
        return kept;
      }
    }
    return {};
  }));
  const std::int64_t last = kStart + (((3 * 365) - 1) * kTradingDay);
  const auto days = exchange.of(person, last).days;
  EXPECT_LE(days.size(), kMostPoints);
  EXPECT_GT(days.size(), 300U);
  EXPECT_TRUE(std::ranges::is_sorted(days, {}, &MadeBy::at));
  EXPECT_EQ(days.front().at, kStart);
  EXPECT_EQ(days.back().at, last);
  EXPECT_EQ(days[days.size() - 2].at, last - kTradingDay);

  ASSERT_TRUE(forget_fortunes(exchange.database, last));
  EXPECT_THAT(exchange.of(person, last).days, SizeIs(1));
  EXPECT_THAT(exchange_days(exchange.database, 10).value(), SizeIs(1));
}

}  // namespace
}  // namespace dse::data
