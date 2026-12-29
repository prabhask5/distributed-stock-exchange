#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <fstream>
#include <set>

#include "dse/data/migrations.hpp"
#include "dse/data/seed.hpp"
#include "support.hpp"

// § Data service: the seed is text in deploy/seed/, loaded into an empty database.
// § Product: at least 24 fictional symbols in 3 markets, from about $2 to about $900.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr std::string_view kSmall = R"(
[[market]]
id = 1
name = "main"

[[market]]
id = 2
name = "night"
schedule = "real"
closed_seconds = 100
pre_open_seconds = 20
continuous_seconds = 300
closing_call_seconds = 30
closing_cutoff_seconds = 10
max_gtc_days = 5
holidays = [20270101, 20261225, 20270101]

[[instrument]]
symbol = "AAA"
market = 1
name = "Alpha Example"
sector = "Technology"
reference_price = "48.20"

[[instrument]]
symbol = "BBB1"
market = 2
name = "Beta Example"
sector = "Energy"
tier = 2
round_lot = 10
reference_price = "0.5125"
volatility = 7000
tick_table = [{ from = "1", tick = "0.05" }, { from = "0", tick = "0.0025" }]
)";

/// The seed as a database gives it back: a company came into the index at its first price.
Seed based(Seed seed) {
  for (SeedInstrument& instrument : seed.instruments) {
    instrument.base = instrument.base > 0 ? instrument.base : instrument.reference_price;
  }
  return seed;
}

Database migrated(const Scratch& scratch) {
  Database database = std::move(*Database::open(scratch.file()));
  EXPECT_TRUE(migrate(database, built_in_migrations(), 0).has_value());
  return database;
}

TEST(Seed, ReadsMarketsAndInstrumentsWithTheirDefaults) {
  const auto seed = parse_seed(kSmall, "small.toml");
  ASSERT_TRUE(seed.has_value()) << ::testing::PrintToString(seed.error());
  ASSERT_EQ(seed->markets.size(), 2U);
  const SeedMarket& main = seed->markets[0];
  EXPECT_EQ(main.market_id, 1);
  EXPECT_EQ(main.name, "main");
  // A trading day of eight hours, with a session as long as a real one.
  EXPECT_EQ(main.schedule_kind, "compressed");
  EXPECT_EQ(main.closed_seconds + main.pre_open_seconds + main.continuous_seconds +
                main.closing_call_seconds,
            8 * 3600);
  EXPECT_EQ(main.continuous_seconds + main.closing_call_seconds, (6 * 3600) + (30 * 60));
  EXPECT_EQ(main.closing_cutoff_seconds, 120);
  EXPECT_EQ(main.max_gtc_days, 90);
  EXPECT_TRUE(main.holidays.empty());

  const SeedMarket& night = seed->markets[1];
  EXPECT_EQ(night.schedule_kind, "real");
  EXPECT_EQ(night.continuous_seconds, 300);
  EXPECT_EQ(night.max_gtc_days, 5);
  EXPECT_THAT(night.holidays, ElementsAre(2026'12'25, 2027'01'01)) << "in order, each once";

  ASSERT_EQ(seed->instruments.size(), 2U);
  const SeedInstrument& first = seed->instruments[0];
  EXPECT_EQ(first.symbol, "AAA");
  EXPECT_EQ(first.display_name, "Alpha Example");
  EXPECT_EQ(first.reference_price, 482'000);
  EXPECT_EQ(first.tier, 1);
  EXPECT_EQ(first.round_lot, 100);
  EXPECT_EQ(first.volatility, 3000);
  EXPECT_TRUE(first.tick_table.empty());

  const SeedInstrument& second = seed->instruments[1];
  EXPECT_EQ(second.reference_price, 5'125);
  EXPECT_EQ(second.tier, 2);
  EXPECT_EQ(second.round_lot, 10);
  EXPECT_THAT(second.tick_table, ElementsAre(SeedTickRule{0, 25}, SeedTickRule{10'000, 500}));
}

TEST(Seed, EveryMistakeIsReportedWithWhatItIsAbout) {
  const auto seed = parse_seed(R"(
[[market]]
id = 1
name = "main"
closing_call_seconds = 60
closing_cutoff_seconds = 90
schedule = "lunar"
holidays = [20261332]
colour = "blue"

[[market]]
id = 1
name = "main"

[[instrument]]
symbol = "abc"
market = 1
name = "Lower Case"
sector = "None"
reference_price = 48.2

[[instrument]]
symbol = "TOOLONGSYM"
market = 7
name = ""
sector = "Energy"
tier = 3
reference_price = "10.005"

[[instrument]]
symbol = "TICK"
market = 1
name = "Tick"
sector = "Energy"
reference_price = "0.123456"

[[extra]]
x = 1
)",
                               "bad.toml");
  ASSERT_FALSE(seed.has_value());
  const std::vector<std::string>& errors = seed.error();
  const std::string not_a_price =
      " reference_price must be dollars as text with at most four decimals, like \"48.20\"";
  const std::vector<std::string> expected_errors{
      "bad.toml: unknown table 'extra'",
      "bad.toml: market 1: unknown key 'colour'",
      R"(bad.toml: market 1: schedule must be "compressed" or "real")",
      "bad.toml: market 1: closing_cutoff_seconds must not be longer than the closing call",
      "bad.toml: market 1: a holiday is a day as yyyymmdd",
      "bad.toml: instrument abc: a symbol is capital letters and digits",
      "bad.toml: instrument abc:" + not_a_price,
      "bad.toml: instrument TOOLONGSYM: symbol must be text of 1 to 8 characters",
      "bad.toml: instrument TOOLONGSYM: name must be text of 1 to 64 characters",
      "bad.toml: instrument TOOLONGSYM: tier must be a whole number from 1 to 2",
      "bad.toml: instrument TOOLONGSYM: reference_price is not a price its tick table allows",
      "bad.toml: instrument TICK:" + not_a_price,
  };
  for (const std::string& expected : expected_errors) {
    EXPECT_THAT(errors, Contains(expected));
  }
}

TEST(Seed, WhatIsWrongWithTheSeedAsAWholeIsReportedToo) {
  const auto seed = parse_seed(R"(
[[market]]
id = 1
name = "main"
[[market]]
id = 1
name = "other"
[[market]]
id = 2
name = "main"
[[instrument]]
symbol = "AAA"
market = 1
name = "A"
sector = "S"
reference_price = "1.00"
[[instrument]]
symbol = "AAA"
market = 9
name = "A"
sector = "S"
reference_price = "1.00"
)",
                               "whole.toml");
  ASSERT_FALSE(seed.has_value());
  EXPECT_THAT(seed.error(),
              ElementsAre("market 1 is there twice", "two markets are named 'main'",
                          "instrument AAA is there twice", "instrument AAA: there is no market 9"));

  const auto empty = parse_seed("", "empty.toml");
  ASSERT_FALSE(empty.has_value());
  EXPECT_THAT(empty.error(), ElementsAre("a seed needs at least one market"));
  const auto not_toml = parse_seed("[[market]\n", "broken.toml");
  ASSERT_FALSE(not_toml.has_value());
  ASSERT_EQ(not_toml.error().size(), 1U);
  EXPECT_THAT(not_toml.error()[0], HasSubstr("broken.toml: line 1"));
}

TEST(Seed, IsLoadedIntoAnEmptyDatabaseOnceAndReadBackTheSame) {
  const Scratch scratch;
  Database database = migrated(scratch);
  const Seed seed = *parse_seed(kSmall, "small.toml");
  EXPECT_EQ(load_seed(database, seed), true);

  const auto read = read_reference_data(database);
  ASSERT_TRUE(read.has_value()) << read.error();
  EXPECT_EQ(*read, based(seed));

  // A database that has reference data keeps it: an operator's changes are not overwritten.
  Seed other = seed;
  other.markets[0].name = "renamed";
  other.instruments.pop_back();
  EXPECT_EQ(load_seed(database, other), false);
  EXPECT_EQ(*read_reference_data(database), based(seed));
}

TEST(Seed, AFailedLoadLeavesNothingBehind) {
  const Scratch scratch;
  Database database = migrated(scratch);
  Seed seed = *parse_seed(kSmall, "small.toml");
  // Past the parser's checks on purpose: the database's own constraints refuse it.
  seed.instruments[1].market_id = 9;
  const auto loaded = load_seed(database, seed);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_THAT(loaded.error(), HasSubstr("FOREIGN KEY"));
  const Seed nothing = *read_reference_data(database);
  EXPECT_TRUE(nothing.markets.empty());
  EXPECT_TRUE(nothing.instruments.empty());
}

TEST(Seed, ADirectoryOfFilesIsOneSeed) {
  const Scratch scratch;
  std::ofstream(scratch.directory() / "10-markets.toml") << "[[market]]\nid = 1\nname = \"main\"\n";
  std::ofstream(scratch.directory() / "20-instruments.toml")
      << "[[instrument]]\nsymbol = \"AAA\"\nmarket = 1\nname = \"A\"\nsector = \"S\"\n"
         "reference_price = \"3.50\"\n";
  std::ofstream(scratch.directory() / "notes.txt") << "not a seed file";
  const auto seed = read_seed(scratch.directory());
  ASSERT_TRUE(seed.has_value()) << ::testing::PrintToString(seed.error());
  EXPECT_EQ(seed->markets.size(), 1U);
  ASSERT_EQ(seed->instruments.size(), 1U);
  EXPECT_EQ(seed->instruments[0].reference_price, 35'000);

  std::ofstream(scratch.directory() / "30-broken.toml") << "[[instrument]]\nsymbol = \"BBB\"\n";
  const auto broken = read_seed(scratch.directory());
  ASSERT_FALSE(broken.has_value());
  EXPECT_THAT(broken.error(), Contains(HasSubstr("30-broken.toml: instrument BBB: market")));

  const auto missing = read_seed(scratch.directory() / "absent");
  ASSERT_FALSE(missing.has_value());
  EXPECT_THAT(missing.error()[0], HasSubstr("cannot read the seed directory"));
  const Scratch empty;
  const auto none = read_seed(empty.directory());
  ASSERT_FALSE(none.has_value());
  EXPECT_THAT(none.error()[0], HasSubstr("no seed files"));
}

// The seed the repository ships (§ Product).
TEST(Seed, TheRepositorysSeedIsValidAndWhatTheProductPromises) {
  const auto seed = read_seed(DSE_SOURCE_DIR "/deploy/seed");
  ASSERT_TRUE(seed.has_value()) << ::testing::PrintToString(seed.error());
  EXPECT_EQ(seed->markets.size(), 3U);
  EXPECT_GE(seed->instruments.size(), 24U);

  std::set<std::uint16_t> markets_used;
  std::int64_t lowest = seed->instruments.front().reference_price;
  std::int64_t highest = lowest;
  bool tier_one = false;
  bool tier_two = false;
  for (const SeedInstrument& instrument : seed->instruments) {
    markets_used.insert(instrument.market_id);
    lowest = std::min(lowest, instrument.reference_price);
    highest = std::max(highest, instrument.reference_price);
    tier_one = tier_one || instrument.tier == 1;
    tier_two = tier_two || instrument.tier == 2;
    EXPECT_GT(instrument.volatility, 0) << instrument.symbol;
  }
  EXPECT_EQ(markets_used.size(), 3U) << "every market has instruments";
  // From about $2 to about $900, so that every band rule above $0.75 is seen.
  EXPECT_LE(lowest, 30'000);
  EXPECT_GE(lowest, 15'000);
  EXPECT_GE(highest, 8'000'000);
  EXPECT_LE(highest, 10'000'000);
  EXPECT_TRUE(tier_one && tier_two);

  const Scratch scratch;
  Database database = migrated(scratch);
  ASSERT_EQ(load_seed(database, *seed), true);
  Seed sorted = based(*seed);
  std::ranges::sort(sorted.instruments, {}, &SeedInstrument::symbol);
  EXPECT_EQ(*read_reference_data(database), sorted);
}

}  // namespace
}  // namespace dse::data
