#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/data/database.hpp"
#include "support.hpp"

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::HasSubstr;

Database open(const Scratch& scratch, Database::Access access = Database::Access::read_write) {
  auto database = Database::open(scratch.file(), access);
  EXPECT_TRUE(database.has_value()) << (database ? "" : database.error());
  return std::move(*database);
}

TEST(Database, AWriterCreatesTheFileInWalModeAndReadsBackWhatItWrote) {
  const Scratch scratch;
  Database database = open(scratch);
  ASSERT_TRUE(database.execute("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT, n INTEGER)"));
  auto insert = database.prepare("INSERT INTO t (id, name, n) VALUES (?, ?, ?)");
  ASSERT_TRUE(insert.has_value()) << insert.error();
  insert->bind(1, std::int64_t{1}).bind(2, "one").bind(3, std::int64_t{-5});
  ASSERT_TRUE(insert->run());
  EXPECT_EQ(database.changes(), 1);
  insert->bind(1, std::int64_t{2}).bind(2, std::string_view("tw\0o", 4)).bind_null(3);
  ASSERT_TRUE(insert->run());

  auto select = database.prepare("SELECT id, name, n FROM t ORDER BY id");
  ASSERT_TRUE(select.has_value());
  ASSERT_EQ(select->step(), true);
  EXPECT_EQ(select->integer(0), 1);
  EXPECT_EQ(select->text(1), "one");
  EXPECT_EQ(select->integer(2), -5);
  EXPECT_FALSE(select->is_null(2));
  ASSERT_EQ(select->step(), true);
  EXPECT_EQ(select->text(1), std::string("tw\0o", 4)) << "text is its bytes, whatever they are";
  EXPECT_TRUE(select->is_null(2));
  EXPECT_EQ(select->step(), false);

  auto mode = database.prepare("PRAGMA journal_mode");
  ASSERT_TRUE(mode.has_value());
  ASSERT_EQ(mode->step(), true);
  EXPECT_EQ(mode->text(0), "wal");
  auto synchronous = database.prepare("PRAGMA synchronous");
  ASSERT_TRUE(synchronous.has_value());
  ASSERT_EQ(synchronous->step(), true);
  EXPECT_EQ(synchronous->integer(0), 1) << "NORMAL";
  EXPECT_TRUE(std::filesystem::exists(scratch.file()));
}

TEST(Database, ATransactionIsAllOrNothing) {
  const Scratch scratch;
  Database database = open(scratch);
  ASSERT_TRUE(database.execute("CREATE TABLE t (id INTEGER PRIMARY KEY)"));
  const auto count = [&] {
    auto rows = database.prepare("SELECT COUNT(*) FROM t");
    EXPECT_EQ(rows->step(), true);
    return rows->integer(0);
  };

  ASSERT_TRUE(database.transaction(
      [&] { return database.execute("INSERT INTO t VALUES (1); INSERT INTO t VALUES (2)"); }));
  EXPECT_EQ(count(), 2);

  const auto failed = database.transaction([&]() -> std::expected<void, std::string> {
    if (auto first = database.execute("INSERT INTO t VALUES (3)"); !first) {
      return first;
    }
    return database.execute("INSERT INTO t VALUES (1)");  // already there
  });
  ASSERT_FALSE(failed.has_value());
  EXPECT_THAT(failed.error(), HasSubstr("UNIQUE"));
  EXPECT_EQ(count(), 2) << "the row inserted before the failure is gone with it";

  const auto refused = database.transaction(
      []() -> std::expected<void, std::string> { return std::unexpected("changed my mind"); });
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error(), "changed my mind");
  // And the connection is out of the transaction: the next one begins.
  EXPECT_TRUE(database.transaction([&] { return database.execute("INSERT INTO t VALUES (4)"); }));
  EXPECT_EQ(count(), 3);
}

TEST(Database, ATransactionInsideAnotherIsPartOfIt) {
  const Scratch scratch;
  Database database = open(scratch);
  ASSERT_TRUE(database.execute("CREATE TABLE t (id INTEGER PRIMARY KEY)"));
  EXPECT_FALSE(database.in_transaction());
  // The inner one succeeds, the outer one fails afterwards: all of it is rolled back.
  const auto outer = database.transaction([&]() -> std::expected<void, std::string> {
    EXPECT_TRUE(database.in_transaction());
    const auto inner =
        database.transaction([&] { return database.execute("INSERT INTO t VALUES (1)"); });
    EXPECT_TRUE(inner.has_value());
    EXPECT_TRUE(database.in_transaction()) << "the inner one did not commit";
    return std::unexpected("after all, no");
  });
  EXPECT_FALSE(outer.has_value());
  EXPECT_FALSE(database.in_transaction());
  auto rows = database.prepare("SELECT COUNT(*) FROM t");
  ASSERT_EQ(rows->step(), true);
  EXPECT_EQ(rows->integer(0), 0);

  // An inner failure is the outer one's to act on: returned, it rolls everything back.
  const auto failing = database.transaction([&]() -> std::expected<void, std::string> {
    if (auto first = database.execute("INSERT INTO t VALUES (2)"); !first) {
      return first;
    }
    return database.transaction(
        []() -> std::expected<void, std::string> { return std::unexpected("inner"); });
  });
  ASSERT_FALSE(failing.has_value());
  EXPECT_EQ(failing.error(), "inner");
  rows->reset();
  ASSERT_EQ(rows->step(), true);
  EXPECT_EQ(rows->integer(0), 0);
}

TEST(Database, AReaderSeesWhatIsCommittedAndCannotWrite) {
  const Scratch scratch;
  Database writer = open(scratch);
  ASSERT_TRUE(writer.execute("CREATE TABLE t (id INTEGER PRIMARY KEY); INSERT INTO t VALUES (1)"));
  Database reader = open(scratch, Database::Access::read_only);
  auto count = reader.prepare("SELECT COUNT(*) FROM t");
  ASSERT_TRUE(count.has_value()) << count.error();
  ASSERT_EQ(count->step(), true);
  EXPECT_EQ(count->integer(0), 1);
  count->reset();

  // Inside the writer's open transaction the reader still sees the old state, and is not blocked.
  ASSERT_TRUE(writer.execute("BEGIN IMMEDIATE; INSERT INTO t VALUES (2)"));
  ASSERT_EQ(count->step(), true);
  EXPECT_EQ(count->integer(0), 1);
  count->reset();
  ASSERT_TRUE(writer.execute("COMMIT"));
  ASSERT_EQ(count->step(), true);
  EXPECT_EQ(count->integer(0), 2);

  const auto written = reader.execute("INSERT INTO t VALUES (3)");
  ASSERT_FALSE(written.has_value());
  EXPECT_THAT(written.error(), HasSubstr("readonly"));
}

TEST(Database, MistakesAreErrorsThatSayWhatIsWrong) {
  const Scratch scratch;
  Database database = open(scratch);
  const auto bad = database.prepare("SELEC 1");
  ASSERT_FALSE(bad.has_value());
  EXPECT_THAT(bad.error(), HasSubstr("syntax error"));
  EXPECT_THAT(bad.error(), HasSubstr("SELEC 1"));
  const auto missing = database.execute("INSERT INTO nowhere VALUES (1)");
  ASSERT_FALSE(missing.has_value());
  EXPECT_THAT(missing.error(), HasSubstr("no such table"));

  const auto unopened =
      Database::open(scratch.directory() / "absent" / "dse.db", Database::Access::read_write);
  ASSERT_FALSE(unopened.has_value());
  EXPECT_THAT(unopened.error(), HasSubstr("cannot open"));
  const auto no_file = Database::open(scratch.file("other.db"), Database::Access::read_only);
  EXPECT_FALSE(no_file.has_value()) << "a reader does not create the file";
}

}  // namespace
}  // namespace dse::data
