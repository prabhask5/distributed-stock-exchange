#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>

#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service: migrations are applied in order at start inside a transaction and
// recorded; a database from a newer service starts only if what was added
// since still runs with this binary's schema.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::HasSubstr;

constexpr std::array<Migration, 3> kThree{{
    {.version = 1,
     .name = "first",
     .runs_with = 0,
     .sql = "CREATE TABLE a (id INTEGER PRIMARY KEY)"},
    {.version = 2,
     .name = "second",
     .runs_with = 1,
     .sql = "ALTER TABLE a ADD COLUMN note TEXT; CREATE TABLE b (id INTEGER PRIMARY KEY)"},
    // Not additive: a binary that knows only schema 2 cannot run on it.
    {.version = 3, .name = "third", .runs_with = 3, .sql = "ALTER TABLE b RENAME TO c"},
}};

Database open(const Scratch& scratch) {
  auto database = Database::open(scratch.file());
  EXPECT_TRUE(database.has_value());
  return std::move(*database);
}

bool has_table(Database& database, std::string_view name) {
  auto found = database.prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?");
  found->bind(1, name);
  return found->step().value_or(false);
}

TEST(Migrations, AnEmptyDatabaseGetsEveryMigrationInOrderAndRecordsThem) {
  const Scratch scratch;
  Database database = open(scratch);
  EXPECT_EQ(schema_version(database), 0);
  EXPECT_EQ(migrate(database, kThree, 1'700'000'000), 3);
  EXPECT_EQ(schema_version(database), 3);
  EXPECT_TRUE(has_table(database, "a"));
  EXPECT_TRUE(has_table(database, "c"));
  EXPECT_FALSE(has_table(database, "b"));

  auto rows = database.prepare(
      "SELECT version, name, runs_with, applied_at FROM schema_version ORDER BY version");
  for (const Migration& migration : kThree) {
    ASSERT_EQ(rows->step(), true);
    EXPECT_EQ(rows->integer(0), migration.version);
    EXPECT_EQ(rows->text(1), migration.name);
    EXPECT_EQ(rows->integer(2), migration.runs_with);
    EXPECT_EQ(rows->integer(3), 1'700'000'000);
  }
  EXPECT_EQ(rows->step(), false);
}

TEST(Migrations, EachVersionIsBroughtToTheNextAndADatabaseUpToDateIsLeftAlone) {
  const Scratch scratch;
  Database database = open(scratch);
  // N-1 to N, for each N, with data that has to survive.
  ASSERT_EQ(migrate(database, std::span(kThree).first(1), 10), 1);
  ASSERT_TRUE(database.execute("INSERT INTO a (id) VALUES (7)"));
  ASSERT_EQ(migrate(database, std::span(kThree).first(2), 20), 1);
  ASSERT_TRUE(database.execute("UPDATE a SET note = 'kept' WHERE id = 7"));
  ASSERT_EQ(migrate(database, kThree, 30), 1);
  EXPECT_EQ(migrate(database, kThree, 40), 0) << "nothing left to apply";
  EXPECT_EQ(schema_version(database), 3);

  auto row = database.prepare("SELECT note FROM a WHERE id = 7");
  ASSERT_EQ(row->step(), true);
  EXPECT_EQ(row->text(0), "kept");
  auto applied = database.prepare("SELECT applied_at FROM schema_version ORDER BY version");
  for (const std::int64_t when : {10, 20, 30}) {
    ASSERT_EQ(applied->step(), true);
    EXPECT_EQ(applied->integer(0), when);
  }
}

TEST(Migrations, AFailingMigrationLeavesTheDatabaseAsItWas) {
  const Scratch scratch;
  Database database = open(scratch);
  ASSERT_EQ(migrate(database, std::span(kThree).first(1), 10), 1);
  constexpr std::array<Migration, 3> broken{{
      kThree[0],
      {.version = 2, .name = "fine", .runs_with = 1, .sql = "CREATE TABLE fine (id INTEGER)"},
      {.version = 3, .name = "broken", .runs_with = 2, .sql = "CREATE TABLE a (id INTEGER)"},
  }};
  const auto result = migrate(database, broken, 20);
  ASSERT_FALSE(result.has_value());
  EXPECT_THAT(result.error(), HasSubstr("migration 3 (broken)"));
  EXPECT_THAT(result.error(), HasSubstr("already exists"));
  EXPECT_EQ(schema_version(database), 1) << "the migration before the broken one is undone too";
  EXPECT_FALSE(has_table(database, "fine"));
}

TEST(Migrations, AnOlderBinaryRunsOnANewerDatabaseOnlyIfWhatWasAddedAllowsIt) {
  const Scratch scratch;
  Database database = open(scratch);
  // The service at schema 2, rolled back to the binary that knows schema 1: additive, so it runs.
  ASSERT_EQ(migrate(database, std::span(kThree).first(2), 10), 2);
  EXPECT_EQ(migrate(database, std::span(kThree).first(1), 20), 0);
  EXPECT_EQ(schema_version(database), 2) << "and it changes nothing";
  ASSERT_TRUE(database.execute("INSERT INTO a (id) VALUES (1)")) << "its statements still work";

  // At schema 3, which renamed a table: the binaries for 1 and 2 must not start.
  ASSERT_EQ(migrate(database, kThree, 30), 1);
  for (const std::size_t known : {std::size_t{1}, std::size_t{2}}) {
    const auto refused = migrate(database, std::span(kThree).first(known), 40);
    ASSERT_FALSE(refused.has_value());
    EXPECT_THAT(refused.error(), HasSubstr("the database is at schema 3"));
    EXPECT_THAT(refused.error(), HasSubstr("needs a service that knows schema 3"));
    EXPECT_THAT(refused.error(), HasSubstr(std::format("this one knows {}", known)));
  }
  EXPECT_EQ(migrate(database, kThree, 50), 0);
}

TEST(Migrations, AGapInTheNumbersIsRefused) {
  const Scratch scratch;
  Database database = open(scratch);
  constexpr std::array<Migration, 2> gap{{kThree[0], kThree[2]}};
  const auto result = migrate(database, gap, 10);
  ASSERT_FALSE(result.has_value());
  EXPECT_THAT(result.error(), HasSubstr("does not follow schema 1"));
  EXPECT_EQ(schema_version(database), 0);
}

// The migrations the service is built with: numbered from 1, each additive
// unless it says otherwise, and they bring an empty database to a schema
// with the reference tables.
TEST(Migrations, TheBuiltInOnesApplyToAnEmptyDatabase) {
  const std::span<const Migration> built_in = built_in_migrations();
  ASSERT_FALSE(built_in.empty());
  for (std::size_t i = 0; i < built_in.size(); ++i) {
    EXPECT_EQ(built_in[i].version, static_cast<int>(i) + 1);
    EXPECT_FALSE(built_in[i].name.empty());
    EXPECT_LE(built_in[i].runs_with, built_in[i].version);
  }
  EXPECT_EQ(built_in[0].name, "schema");

  const Scratch scratch;
  Database database = open(scratch);
  ASSERT_EQ(migrate(database, built_in, 10), static_cast<int>(built_in.size()));
  for (const std::string_view table : {"markets", "holidays", "instruments", "tick_rules"}) {
    EXPECT_TRUE(has_table(database, table)) << table;
  }
  // Each step from one version to the next, on a second database.
  Database stepwise = std::move(*Database::open(scratch.file("stepwise.db")));
  for (std::size_t known = 1; known <= built_in.size(); ++known) {
    EXPECT_EQ(migrate(stepwise, built_in.first(known), 10), 1) << "to schema " << known;
  }
}

}  // namespace
}  // namespace dse::data
