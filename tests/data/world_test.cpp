#include "dse/data/world.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>

#include "dse/data/migrations.hpp"
#include "support.hpp"

// § News: what the database has of the world around the companies.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kNow = 1'800'000'000 * kSecond;

struct World {
  World() : database(std::move(Database::open(scratch.file()).value())) {
    EXPECT_TRUE(migrate(database, built_in_migrations(), 0).has_value());
    EXPECT_TRUE(database.execute(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
        " VALUES (1, 'main', 'compressed', 3600, 1800, 22800, 600, 120, 90);"
        "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
        " reference_price, volatility) VALUES ('QUILO', 1, 'Example Q', 'Industrials', 1, 100,"
        " 500000, 2000), ('MIRRW', 1, 'Example M', 'Financials', 1, 100, 200000, 2000),"
        " ('WHOLE', 1, 'Example W', 'Fund', 1, 100, 1000000, 2000);"
        "INSERT INTO companies (symbol, shares, base, fund) VALUES ('QUILO', 1000, 500000, 0),"
        " ('MIRRW', 2500, 200000, 0), ('WHOLE', 1, 1000000, 1)"));
  }
  void price(const std::string& symbol, std::int64_t last, std::int64_t close) {
    ASSERT_TRUE(database.execute("INSERT OR REPLACE INTO last_prices (symbol, last,"
                                 " previous_close, updated_time) VALUES ('" +
                                 symbol + "', " + std::to_string(last) + ", " +
                                 std::to_string(close) + ", 1)"));
  }
  Scratch scratch;
  Database database;
};

wire::Headline headline(std::uint64_t id, const char* title) {
  wire::Headline made;
  made.id(id);
  made.kind(wire::HeadlineKind::COMPANY_NEWS);
  made.title(title);
  made.detail("What it means.");
  wire::HeadlineEffect effect;
  effect.symbol("QUILO");
  effect.shift_bp(-450);
  made.effects().push_back(effect);
  made.mood_bp(-1200);
  made.trader("fund-leveraged");
  made.forced(true);
  return made;
}

TEST(World, AHeadlineIsKeptOnceAndReadBackAsItWas) {
  World world;
  EXPECT_EQ(keep_headline(world.database, headline(7, "One"), kNow), true);
  EXPECT_EQ(keep_headline(world.database, headline(7, "One again"), kNow + 1), false);
  EXPECT_EQ(keep_headline(world.database, headline(8, "Two"), kNow + kSecond), true);
  const auto all = headlines(world.database, 10).value();
  ASSERT_THAT(all, SizeIs(2));
  wire::Headline expected = headline(7, "One");
  expected.at(kNow);
  EXPECT_TRUE(all[0] == expected);
  EXPECT_STREQ(all[1].title().c_str(), "Two");
  EXPECT_THAT(headlines(world.database, 1).value(), SizeIs(1));
}

TEST(World, TheIndexIsWhatEveryCompanyIsWorthAndTheFundIsNotOneOfThem) {
  World world;
  EXPECT_EQ(index_of(world.database)->value, 100'000);
  // Half of what all are worth goes up by a tenth, since a close at which nothing had moved.
  world.price("QUILO", 550'000, 500'000);
  world.price("WHOLE", 9'000'000, 1'000'000);
  const Index index = index_of(world.database).value();
  EXPECT_EQ(index.value, 105'000);
  EXPECT_EQ(index.close, 100'000);
  EXPECT_EQ(index.change_bp(), 500);
}

TEST(World, APauseHasItsLevelOnceADayAndEnds) {
  World world;
  EXPECT_EQ(pause_now(world.database).value(), std::nullopt);
  EXPECT_EQ(level_of(world.database, 5), 0);
  const Pause pause{.trading_day = 5, .level = 1, .at = kNow, .until = kNow + 1, .fell_bp = 712};
  ASSERT_TRUE(begin_pause(world.database, pause));
  EXPECT_EQ(pause_now(world.database).value(), pause);
  EXPECT_EQ(level_of(world.database, 5), 1);
  ASSERT_TRUE(end_pause(world.database));
  EXPECT_EQ(pause_now(world.database).value(), std::nullopt);
  EXPECT_EQ(level_of(world.database, 5), 1) << "it was reached all the same";
  EXPECT_EQ(level_of(world.database, 6), 0);
  EXPECT_LT(fall_of_level(1), fall_of_level(2));
  EXPECT_LT(fall_of_level(2), fall_of_level(3));
}

TEST(World, ARecordIsBeatenOnlyByMoreAndAFallByAFartherOne) {
  World world;
  EXPECT_THAT(records(world.database).value(), IsEmpty());
  RecordRow busiest{.record = Record::busiest_second, .value = 900, .at = kNow};
  EXPECT_EQ(beat(world.database, busiest), true);
  EXPECT_EQ(beat(world.database, busiest), false);
  busiest.value = 1'000;
  busiest.at = kNow + kSecond;
  EXPECT_EQ(beat(world.database, busiest), true);
  busiest.before = 900;
  EXPECT_THAT(records(world.database).value(), ElementsAre(busiest));
  const RecordRow fall{.record = Record::biggest_fall, .value = -500, .at = kNow, .symbol = "QUILO"};
  EXPECT_EQ(beat(world.database, fall), true);
  RecordRow less = fall;
  less.value = -300;
  EXPECT_EQ(beat(world.database, less), false);
  less.value = -900;
  EXPECT_EQ(beat(world.database, less), true);
}

}  // namespace
}  // namespace dse::data
