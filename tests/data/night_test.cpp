#include "dse/data/night.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "dse/data/accounts.hpp"
#include "dse/data/fortunes.hpp"
#include "dse/data/index.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "dse/data/seed.hpp"
#include "support.hpp"

// § Data service, "The night": what is settled between two trading days.

namespace dse::data {
namespace {

using test::Scratch;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kLength = 28'800 * kSecond;
constexpr std::int64_t kFirst = 62'000;
constexpr std::int64_t kSell = 1;

/// An exchange with the companies of the public instance, some traders and a person.
struct Exchange {
  Exchange() : database(std::move(Database::open(scratch.file()).value())) {
    EXPECT_TRUE(migrate(database, built_in_migrations(), 0).has_value());
    const auto seed = read_seed(std::string(DSE_SOURCE_DIR) + "/deploy/seed");
    EXPECT_TRUE(seed.has_value());
    EXPECT_TRUE(load_seed(database, *seed).value());
    ledger.emplace(std::move(Ledger::on(database).value()));
    for (const char* name : {"maker-1", "taker", "fund-value", "fund-leveraged", "small-003"}) {
      bots.push_back(change({.action = AccountAction::create_bot, .bot_name = name}));
    }
    person = change({.action = AccountAction::create_guest});
  }
  std::int64_t change(AccountChange asked) {
    asked.request_key = ++key;
    return change_account(database, asked, now()).value().account_id;
  }
  [[nodiscard]] std::int64_t now() const { return (day * kLength) + (60 * kSecond); }

  void trade(std::int64_t account, std::int64_t side, const std::string& symbol,
             std::int64_t quantity, std::int64_t price, std::int64_t fee = 0) {
    Execution e;
    e.market_id = 1;
    e.report_seq = ++report_seq;
    e.time = now() + (3'600 * kSecond);
    e.account_id = account;
    e.order_id = report_seq;
    e.exec_type = code::kTrade;
    e.symbol = symbol;
    e.side = side;
    e.last_quantity = quantity;
    e.last_price = price;
    e.trade_id = report_seq;
    e.fee = fee;
    ASSERT_EQ(ledger->apply(e), true);
  }
  void price(const std::string& symbol, std::int64_t last) {
    ASSERT_TRUE(database.execute(
        "INSERT INTO last_prices (symbol, last, previous_close, updated_time) VALUES ('" + symbol +
        "', " + std::to_string(last) + ", " + std::to_string(last) +
        ", 1) ON CONFLICT (symbol) DO UPDATE SET last = excluded.last,"
        " previous_close = excluded.previous_close"));
  }
  std::int64_t number(const std::string& sql) {
    auto row = database.prepare(sql).value();
    return row.step().value() ? row.integer(0) : 0;
  }
  std::map<std::string, std::int64_t> prices() {
    std::map<std::string, std::int64_t> all;
    auto rows = database
                    .prepare("SELECT i.symbol, COALESCE(NULLIF(p.last, 0), i.reference_price) FROM"
                             " instruments i JOIN companies c ON c.symbol = i.symbol LEFT JOIN"
                             " last_prices p ON p.symbol = i.symbol WHERE c.status != 2")
                    .value();
    while (rows.step().value()) {
      all[rows.text(0)] = rows.integer(1);
    }
    return all;
  }
  Night night() {
    ++day;
    Night settled;
    EXPECT_TRUE(database.transaction([&]() -> std::expected<void, std::string> {
      auto done = settle_the_night(database, day, now());
      if (!done) {
        ADD_FAILURE() << done.error();
        return std::unexpected(done.error());
      }
      settled = std::move(*done);
      return {};
    }));
    return settled;
  }
  std::int64_t made(std::int64_t account) {
    const auto all = fortunes(database, now(), 100).value();
    const auto found = std::ranges::find(all, account, &Fortune::account_id);
    return found == all.end() ? 0 : found->made;
  }
  std::int64_t cash(std::int64_t account) {
    return number("SELECT cash FROM balances WHERE account_id = " + std::to_string(account));
  }

  Scratch scratch;
  Database database;
  std::optional<Ledger> ledger;
  std::vector<std::int64_t> bots;
  std::int64_t person = 0;
  std::uint64_t key = 0;
  std::int64_t report_seq = 0;
  std::int64_t day = kFirst;
};

TEST(Night, ComesOnceAndPaysFeesAndRewards) {
  Exchange exchange;
  exchange.night();
  const std::int64_t before = exchange.cash(exchange.person);
  exchange.trade(exchange.person, code::kBuy, "QUILO", 100, 48 * kDollar, 3'000);
  exchange.trade(exchange.bots[0], kSell, "QUILO", 100, 48 * kDollar, -2'000);
  EXPECT_EQ(exchange.cash(exchange.person), before - (4'800 * kDollar)) << "not before the night";
  const std::int64_t rewarded = exchange.cash(exchange.bots[0]);
  ASSERT_TRUE(exchange.night().done);
  EXPECT_EQ(exchange.cash(exchange.person), before - (4'800 * kDollar) - 3'000);
  EXPECT_EQ(exchange.cash(exchange.bots[0]), rewarded + 2'000);
  EXPECT_FALSE(settle_the_night(exchange.database, exchange.day, exchange.now())->done);
  EXPECT_EQ(ledger_is_consistent(exchange.database), true);
}

TEST(Night, ADividendIsPaidToWhoeverHasTheShareAndByWhoeverOwesIt) {
  Exchange exchange;
  exchange.night();
  exchange.price("QUILO", 50 * kDollar);
  exchange.trade(exchange.person, code::kBuy, "QUILO", 100, 50 * kDollar);
  exchange.trade(exchange.bots[4], kSell, "QUILO", 40, 50 * kDollar);
  const std::int64_t person = exchange.cash(exchange.person);
  ASSERT_TRUE(exchange.database.execute(
      "UPDATE companies SET dividend = 2500, dividend_day = " + std::to_string(exchange.day + 1) +
      " WHERE symbol = 'QUILO'"));
  exchange.night();
  EXPECT_EQ(exchange.cash(exchange.person), person + (100 * 2'500));
  EXPECT_EQ(exchange.number("SELECT cash FROM adjustments WHERE reason = 'dividend' AND"
                            " account_id = " +
                            std::to_string(exchange.bots[4])),
            -40 * 2'500);
  EXPECT_EQ(exchange.prices()["QUILO"], (50 * kDollar) - 2'500);
}

TEST(Night, ASplitChangesTheNumberOfSharesAndNothingElse) {
  Exchange exchange;
  exchange.night();
  const std::int64_t value = exchange.bots[2];
  exchange.price("DRAXL", 900 * kDollar);
  exchange.trade(exchange.person, code::kBuy, "DRAXL", 7, 900 * kDollar);
  exchange.trade(value, kSell, "DRAXL", 1'000, 880 * kDollar);
  const std::int64_t person = exchange.made(exchange.person);
  const std::int64_t fund = exchange.made(value);
  const std::int64_t index = index_of(exchange.database)->value;
  const std::int64_t held = exchange.number(
      "SELECT quantity FROM positions WHERE symbol = 'DRAXL' AND account_id = " +
      std::to_string(value));
  ASSERT_TRUE(exchange.database.execute("UPDATE companies SET split_into = 10, split_from = 1,"
                                        " split_day = " +
                                        std::to_string(exchange.day + 1) +
                                        " WHERE symbol = 'DRAXL'"));
  EXPECT_TRUE(exchange.night().listing_changed);
  EXPECT_EQ(exchange.prices()["DRAXL"], 90 * kDollar);
  EXPECT_EQ(exchange.number("SELECT quantity FROM positions WHERE symbol = 'DRAXL' AND"
                            " account_id = " +
                            std::to_string(value)),
            held * 10);
  EXPECT_EQ(exchange.made(exchange.person), person);
  EXPECT_EQ(exchange.made(value), fund);
  EXPECT_NEAR(static_cast<double>(index_of(exchange.database)->value), static_cast<double>(index),
              3);
  EXPECT_EQ(ledger_is_consistent(exchange.database), true);
}

TEST(Night, WhoOwesPaysForItAndTheLastSharesToBorrowCostTheMost) {
  EXPECT_EQ(lending_rate(0, 1'000), 30);
  EXPECT_LT(lending_rate(500, 1'000), 200);
  EXPECT_GT(lending_rate(990, 1'000), 7'000);
  EXPECT_EQ(lending_rate(5, 0), 8'030);
  Exchange exchange;
  exchange.night();
  const std::int64_t small = exchange.bots[4];
  exchange.trade(small, kSell, "QUILO", 100, 50 * kDollar);
  exchange.night();
  EXPECT_LT(exchange.number("SELECT COALESCE(SUM(cash), 0) FROM adjustments WHERE reason ="
                            " 'interest' AND account_id = " +
                            std::to_string(small)),
            0);
}

TEST(Night, AFirmWithATrillionGetsAFirmsMoneyAndKeepsWhatItMade) {
  Exchange exchange;
  // As an exchange of before this release has them: with more than any firm has.
  const std::int64_t taker = exchange.bots[1];
  const std::string id = std::to_string(taker);
  ASSERT_TRUE(exchange.database.execute(
      "UPDATE accounts SET starting_balance = 10000000000000000 WHERE account_id = " + id +
      "; UPDATE balances SET cash = 10000000000000000 WHERE account_id = " + id +
      "; INSERT INTO adjustments (account_id, time, reason, cash, symbol, quantity) VALUES (" + id +
      ", 1, 'credit', 0, 'QUILO', 100000000); INSERT INTO positions (account_id, symbol, quantity,"
      " cost) VALUES (" +
      id + ", 'QUILO', 100000000, 0)"));
  exchange.price("QUILO", 50 * kDollar);
  exchange.trade(taker, code::kBuy, "QUILO", 1'000, 48 * kDollar);
  const std::int64_t made = exchange.made(taker);
  EXPECT_EQ(made, 2'000 * kDollar);
  exchange.night();
  EXPECT_EQ(exchange.cash(taker), 600 * 1'000'000 * kDollar);
  EXPECT_EQ(exchange.made(taker), made);
  exchange.price("QUILO", 80 * kDollar);
  EXPECT_EQ(exchange.made(taker), made) << "it has none of it any more";
  EXPECT_EQ(ledger_is_consistent(exchange.database), true);
}

TEST(Night, AFirmThatHasLostNearlyEverythingIsFollowedByAnother) {
  Exchange exchange;
  exchange.night();
  const std::int64_t leveraged = exchange.bots[3];
  // $60 million, and it buys for 55 what is worth nothing much soon after.
  exchange.trade(leveraged, code::kBuy, "QUILO", 1'100'000, 50 * kDollar);
  exchange.price("QUILO", kDollar);
  const Night night = exchange.night();
  EXPECT_TRUE(std::ranges::any_of(night.headlines, [](const wire::Headline& headline) {
    return headline.kind() == wire::HeadlineKind::TRADER_NEWS;
  }));
  EXPECT_EQ(exchange.cash(leveraged), 60 * 1'000'000 * kDollar);
  EXPECT_EQ(exchange.made(leveraged), 0) << "the new firm has made nothing yet";
  const wire::ClosedFirms closed = closed_firms(exchange.database).value();
  ASSERT_EQ(closed.firms().size(), 1U);
  EXPECT_EQ(closed.firms()[0].name(), "fund-leveraged");
  EXPECT_LT(closed.firms()[0].made(), -50 * 1'000'000 * kDollar);
  EXPECT_EQ(exchange.number("SELECT COUNT(*) FROM firm_lives WHERE bot = 'fund-leveraged' AND"
                            " ended IS NULL AND name LIKE '% Capital'"),
            1);
  EXPECT_EQ(ledger_is_consistent(exchange.database), true);
}

TEST(Night, CustomersBringMoneyToWhoTradesForThemAndOwnersTakeSomeOfPlenty) {
  Exchange exchange;
  exchange.night();
  const std::int64_t taker = exchange.bots[1];
  const std::int64_t maker = exchange.bots[0];
  constexpr std::int64_t kMillion = 1'000'000 * kDollar;
  // The one that trades for others loses 100 of its 600 million, the maker as much of its 900.
  exchange.trade(taker, code::kBuy, "QUILO", 2'000'000, 50 * kDollar);
  exchange.trade(maker, code::kBuy, "MIRRW", 2'000'000, 50 * kDollar);
  exchange.price("QUILO", kDollar / 100);
  exchange.price("MIRRW", kDollar / 100);
  const std::int64_t lost = exchange.made(taker);
  exchange.night();
  EXPECT_NEAR(static_cast<double>(exchange.cash(taker)) / kMillion, 525, 1);
  EXPECT_EQ(exchange.made(taker), lost) << "what is brought is not made";
  EXPECT_NEAR(static_cast<double>(exchange.cash(maker)) / kMillion, 800, 1);
  // Three times what it began with is more than its owners leave in it.
  exchange.trade(maker, kSell, "MIRRW", 2'000'000, 1'000 * kDollar);
  exchange.night();
  EXPECT_LT(static_cast<double>(exchange.cash(maker)) / kMillion, 2'750);
  EXPECT_GT(static_cast<double>(exchange.cash(maker)) / kMillion, 2'650);
  EXPECT_EQ(ledger_is_consistent(exchange.database), true);
}

TEST(Night, ACompanyHasABusinessBeforeTheFirstNightAndKeepsItInIt) {
  Exchange exchange;
  const auto about = [&](std::string_view symbol) {
    for (const wire::Company& one : companies_of(exchange.database, exchange.day).value()) {
      if (symbol == one.symbol().c_str()) {
        return one;
      }
    }
    return wire::Company{};
  };
  EXPECT_EQ(about("QUILO").sales(), 0);
  ASSERT_TRUE(begin_businesses(exchange.database, exchange.day, exchange.now()).has_value());
  const wire::Company begun = about("QUILO");
  EXPECT_GT(begun.sales(), 0);
  EXPECT_GE(begun.results_day(), exchange.day);
  EXPECT_EQ(about("WHOLE").sales(), 0);
  // Asked again, nothing changes.
  ASSERT_TRUE(begin_businesses(exchange.database, exchange.day, exchange.now()).has_value());
  EXPECT_EQ(about("QUILO"), begun);
}

// Two years of nights, with prices that wander and people who trade: money and shares add up on
// every one, the index does not move for a company that comes or leaves, and there are never more
// companies than there may be.
TEST(Night, HundredsOfThemKeepTheBooks) {
  Exchange exchange;
  std::mt19937_64 random(5);
  std::normal_distribution<double> normal;
  std::size_t left = 0;
  std::size_t came = 0;
  std::size_t split = 0;
  std::size_t paid = 0;
  constexpr int kNights = 700;
  for (int night = 0; night < kNights; ++night) {
    auto prices = exchange.prices();
    for (auto& [symbol, price] : prices) {
      const double sigma = symbol == "WHOLE" ? 0.01 : 0.045;
      price = std::max<std::int64_t>(
          1'00, std::llround(static_cast<double>(price) * std::exp(sigma * normal(random))) / 100 * 100);
      exchange.price(symbol, price);
      if (random() % 4 == 0) {
        const std::int64_t quantity = 1 + static_cast<std::int64_t>(random() % 900);
        const bool buys = random() % 2 == 0;
        const std::int64_t who = random() % 3 == 0 ? exchange.person : exchange.bots[random() % 5];
        exchange.trade(who, buys ? code::kBuy : kSell, symbol, quantity, price,
                       random() % 2 == 0 ? 30 * quantity : -20 * quantity);
      }
    }
    const std::int64_t index = index_of(exchange.database)->value;
    const Night settled = exchange.night();
    ASSERT_TRUE(settled.done);
    bool pays = false;
    for (const wire::Headline& headline : settled.headlines) {
      const std::string title = headline.title().c_str();
      left += title.ends_with("has left the exchange") ? 1 : 0;
      came += title.ends_with("trades for the first time") ? 1 : 0;
      split += title.contains(" is split:") || title.contains("shares together into one") ? 1 : 0;
      pays = pays || title.ends_with("pays its dividend");
    }
    paid += pays ? 1 : 0;
    if (!pays) {
      ASSERT_NEAR(static_cast<double>(index_of(exchange.database)->value),
                  static_cast<double>(index), static_cast<double>(index) * 0.001)
          << "night " << night;
    }
    if (night % 20 == 0) {
      ASSERT_EQ(ledger_is_consistent(exchange.database), true) << "night " << night;
    }
    ASSERT_LE(exchange.number("SELECT COUNT(*) FROM companies WHERE status != 2"), kMostCompanies);
    ASSERT_LE(exchange.number("SELECT COALESCE(MAX(n), 0) FROM (SELECT COUNT(*) AS n FROM"
                              " instruments i JOIN companies c ON c.symbol = i.symbol WHERE"
                              " c.status != 2 GROUP BY i.sector)"),
              kMostOfASector);
  }
  RecordProperty("left", static_cast<int>(left));
  RecordProperty("came", static_cast<int>(came));
  RecordProperty("split", static_cast<int>(split));
  RecordProperty("paid", static_cast<int>(paid));
  std::printf("left %zu, came %zu, split %zu, nights with a dividend %zu, listed now %lld\n", left,
              came, split, paid,
              static_cast<long long>(
                  exchange.number("SELECT COUNT(*) FROM companies WHERE status != 2")));
  EXPECT_GE(left, 3U);
  EXPECT_GE(came + 6, 2 * left) << "two for each, but for the last ones that are on their way";
  EXPECT_GE(split, 1U);
  EXPECT_GE(paid, 100U);
}

}  // namespace
}  // namespace dse::data
