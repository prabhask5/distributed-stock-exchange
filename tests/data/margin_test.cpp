#include "dse/data/margin.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Gateway, "Borrowing": who owes more than what they have of their own allows.

namespace dse::data {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(Margin, WhoOwesAndHasTooLittleIsNamedWithTheGatewayThatHasThem) {
  const test::Scratch scratch;
  Database database = std::move(Database::open(scratch.file()).value());
  ASSERT_TRUE(migrate(database, built_in_migrations(), 0));
  ASSERT_TRUE(database.execute(
      "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
      " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
      " VALUES (1, 'main', 'compressed', 3600, 1800, 22800, 600, 120, 90);"
      "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
      " reference_price, volatility) VALUES ('QUILO', 1, 'Example Q', 'Industrials', 1, 100,"
      " 500000, 2000);"
      // One with a loan of $10,000 on 400 shares, one that owes 200, and one that owes nothing.
      "INSERT INTO balances (account_id, cash) VALUES (1, -100000000), (2, 200000000), (3, 5);"
      "INSERT INTO positions (account_id, symbol, quantity) VALUES (1, 'QUILO', 400),"
      " (2, 'QUILO', -200), (3, 'QUILO', 1);"
      "INSERT INTO leases (account_id, gateway_id, expires_at) VALUES (1, 77, 100), (2, 78, 5)"));
  EXPECT_THAT(margin_calls(database, 50).value(), IsEmpty());
  const auto price = [&](std::int64_t dollars) {
    ASSERT_TRUE(database.execute("INSERT OR REPLACE INTO last_prices (symbol, last,"
                                 " previous_close, updated_time) VALUES ('QUILO', " +
                                 std::to_string(dollars * 10'000) + ", 500000, 1)"));
  };
  price(33);
  EXPECT_THAT(margin_calls(database, 50).value(),
              ElementsAre(MarginCall{1, 32'000'000, 33'000'000, 77}));
  price(81);
  EXPECT_THAT(margin_calls(database, 50).value(),
              ElementsAre(MarginCall{2, 38'000'000, 48'600'000, 0}))
      << "its lease has run out: no gateway has it";
}

}  // namespace
}  // namespace dse::data
