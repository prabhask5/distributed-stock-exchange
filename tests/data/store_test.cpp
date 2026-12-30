#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <thread>

#include "dse/data/store.hpp"
#include "support.hpp"

// § Data service: one writer thread, batched transactions (at most every 50 ms or
// 10,000 rows), immediate commits for what a user waits to see, readers on
// connections of their own.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::HasSubstr;

std::unique_ptr<Store> open(const Scratch& scratch, const StoreOptions& options = {}) {
  auto store = Store::open(scratch.file(), options);
  EXPECT_TRUE(store.has_value()) << (store ? "" : store.error());
  if (!store) {
    return nullptr;
  }
  // A table of the tests' own, beside the service's schema.
  EXPECT_TRUE((*store)->write_now([](Database& database) {
    return database.execute("CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY, n INTEGER)");
  }));
  return std::move(*store);
}

Store::Write insert(std::int64_t id) {
  return [id](Database& database) -> std::expected<void, std::string> {
    auto statement = database.prepare("INSERT INTO notes (id, n) VALUES (?, ?)");
    if (!statement) {
      return std::unexpected(statement.error());
    }
    statement->bind(1, id).bind(2, id * 10);
    return statement->run();
  };
}

std::int64_t count(Store& store) {
  return store.read([](Database& database) {
    auto rows = database.prepare("SELECT COUNT(*) FROM notes");
    EXPECT_EQ(rows->step(), true);
    return rows->integer(0);
  });
}

TEST(Store, OpensAtTheLatestSchemaAndOpensAgain) {
  const Scratch scratch;
  {
    const auto store = open(scratch, {.now = 1'765'000'000});
    ASSERT_NE(store, nullptr);
    const std::int64_t tables = store->read([](Database& database) {
      auto found = database.prepare(
          "SELECT COUNT(*) FROM sqlite_master WHERE name IN ('markets', 'instruments')");
      EXPECT_EQ(found->step(), true);
      return found->integer(0);
    });
    EXPECT_EQ(tables, 2);
    store->write(insert(1));
  }
  // Closing committed what was queued; the next start finds it, and the schema as it left it.
  const auto again = open(scratch);
  ASSERT_NE(again, nullptr);
  EXPECT_EQ(count(*again), 1);
}

TEST(Store, WhatIsReadTogetherIsOfOneMoment) {
  const Scratch scratch;
  const auto store = open(scratch);
  ASSERT_NE(store, nullptr);
  EXPECT_TRUE(store->write_now(insert(1)));
  const auto [before, after] = store->read([&](Database& database) {
    const auto counted = [&] {
      auto rows = database.prepare("SELECT COUNT(*) FROM notes");
      EXPECT_EQ(rows->step(), true);
      return rows->integer(0);
    };
    const std::int64_t first = counted();
    // Committed between two statements of the reader.
    EXPECT_TRUE(store->write_now(insert(2)));
    return std::pair{first, counted()};
  });
  EXPECT_EQ(before, 1);
  EXPECT_EQ(after, 1);
  EXPECT_EQ(count(*store), 2);
}

TEST(Store, WritesAreCommittedInBatchesInTheOrderQueued) {
  const Scratch scratch;
  // An interval long enough that the writer is still gathering when all are queued.
  const auto store = open(scratch, {.batch_interval = std::chrono::milliseconds(200)});
  ASSERT_NE(store, nullptr);
  const std::uint64_t batches_before = store->counters().batches;
  for (std::int64_t id = 1; id <= 500; ++id) {
    store->write(insert(id));
  }
  // The same id again would fail if order were not kept: delete, then insert it again.
  store->write(
      [](Database& database) { return database.execute("DELETE FROM notes WHERE id = 7"); });
  store->write(insert(7));
  store->flush();
  EXPECT_EQ(count(*store), 500);
  const Store::Counters counters = store->counters();
  EXPECT_EQ(counters.failed_writes, 0U);
  EXPECT_EQ(counters.queued, 0U);
  EXPECT_LE(counters.batches - batches_before, 3U)
      << "502 writes and the flush took a few transactions, not 503";
}

TEST(Store, ABatchIsCommittedWhenItsIntervalHasPassedWithoutAnyoneWaiting) {
  const Scratch scratch;
  const auto store = open(scratch, {.batch_interval = std::chrono::milliseconds(20)});
  ASSERT_NE(store, nullptr);
  store->write(insert(1));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (count(*store) == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(count(*store), 1);
}

TEST(Store, AFullBatchIsCommittedWithoutWaitingForItsInterval) {
  const Scratch scratch;
  const auto store = open(scratch, {.batch_interval = std::chrono::hours(1), .batch_rows = 100});
  ASSERT_NE(store, nullptr);
  for (std::int64_t id = 1; id <= 100; ++id) {
    store->write(insert(id));
  }
  // The hundredth row fills the batch: it is committed, an hour early.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (count(*store) < 100 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(count(*store), 100);
  // One write that counts for many rows fills a batch by itself.
  store->write(insert(1000), 100);
  while (count(*store) < 101 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(count(*store), 101);
}

TEST(Store, AnImmediateWriteIsCommittedWhenItReturnsAndSoIsEverythingBeforeIt) {
  const Scratch scratch;
  const auto store = open(scratch, {.batch_interval = std::chrono::hours(1)});
  ASSERT_NE(store, nullptr);
  store->write(insert(1));
  store->write(insert(2));
  ASSERT_TRUE(store->write_now(insert(3)));
  EXPECT_EQ(count(*store), 3);

  const auto failed = store->write_now(insert(3));
  ASSERT_FALSE(failed.has_value());
  EXPECT_THAT(failed.error(), HasSubstr("UNIQUE"));
  EXPECT_EQ(count(*store), 3);
  EXPECT_EQ(store->counters().failed_writes, 1U);
}

// The writer has no part in it, for moving waits for the disk: the file alone, without its log, has
// what was committed, soon and while the store is open.
TEST(Store, WhatIsCommittedGoesFromTheLogIntoTheFileByItself) {
  const Scratch scratch;
  const auto store = open(scratch);
  ASSERT_NE(store, nullptr);
  ASSERT_TRUE(store->write_now(insert(1)));
  const std::filesystem::path alone = scratch.file().string() + ".alone";
  const auto in_the_file = [&] {
    std::filesystem::copy_file(scratch.file(), alone,
                               std::filesystem::copy_options::overwrite_existing);
    auto database = Database::open(alone, Database::Access::read_write);
    auto row = database->prepare("SELECT COUNT(*) FROM notes");
    return row && row->step().value_or(false) ? row->integer(0) : 0;
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (in_the_file() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  EXPECT_EQ(in_the_file(), 1);
}

TEST(Store, AFailingWriteLosesOnlyItselfNotItsBatch) {
  const Scratch scratch;
  const auto store = open(scratch, {.batch_interval = std::chrono::milliseconds(200)});
  ASSERT_NE(store, nullptr);
  for (const std::int64_t id : {1, 2, 2, 3, 1, 4}) {
    store->write(insert(id));
  }
  store->flush();
  EXPECT_EQ(count(*store), 4) << "1, 2, 3 and 4; the second 2 and the second 1 failed";
  const Store::Counters counters = store->counters();
  EXPECT_EQ(counters.failed_writes, 2U);
}

// What someone was told they have is on the disk before they are told, and nothing else waits for
// the disk: the engines' output can be had again.
TEST(Store, OnlyWhatIsForGoodIsSyncedToTheDisk) {
  const Scratch scratch;
  const auto store = open(scratch);
  ASSERT_NE(store, nullptr);
  std::int64_t level = -1;
  const auto look = [&level](Database& database) -> std::expected<void, std::string> {
    auto row = database.prepare("PRAGMA synchronous");
    EXPECT_EQ(row->step(), true);
    level = row->integer(0);
    return {};
  };
  ASSERT_TRUE(store->write_now(look));
  EXPECT_EQ(level, 1) << "NORMAL";
  ASSERT_TRUE(store->write_for_good(look));
  EXPECT_EQ(level, 2) << "FULL";
  store->write(look);
  store->flush();
  EXPECT_EQ(level, 1);
  // One that fails leaves the next as they were.
  EXPECT_FALSE(store->write_for_good([](Database& database) { return database.execute("no"); }));
  ASSERT_TRUE(store->write_now(look));
  EXPECT_EQ(level, 1);
}

// A full disk is not the write's mistake. A later report recorded over a missing one would hide
// it for good: the stream's place is that of the last one recorded.
TEST(Store, WhenTheDiskIsFullNothingMoreIsWrittenUntilItIsOpenedAgain) {
  const Scratch scratch;
  std::int64_t kept = 0;
  {
    const auto store = open(scratch);
    ASSERT_NE(store, nullptr);
    ASSERT_TRUE(store->write_now(insert(1)));
    EXPECT_FALSE(store->broken());
    std::atomic<std::int64_t> pages{0};
    ASSERT_TRUE(store->write_now([&](Database& database) -> std::expected<void, std::string> {
      auto count = database.prepare("PRAGMA page_count");
      EXPECT_EQ(count->step(), true);
      pages = count->integer(0);
      return {};
    }));
    // SQLite says "database or disk is full" at this size as it does on a disk without room.
    ASSERT_TRUE(store->write_now([&](Database& database) {
      return database.execute("PRAGMA max_page_count = " + std::to_string(pages + 2));
    }));
    std::int64_t id = 2;
    while (!store->broken() && id < 100'000) {
      store->write(insert(id++));
      store->write(insert(id++));
      store->flush();
    }
    ASSERT_TRUE(store->broken());
    EXPECT_THAT(store->counters().last_error, HasSubstr("full"));
    kept = count(*store);
    // Room again, and all the same nothing: what failed is missing.
    const auto refused = store->write_now(
        [](Database& database) { return database.execute("PRAGMA max_page_count = 100000"); });
    ASSERT_FALSE(refused.has_value());
    EXPECT_THAT(refused.error(), HasSubstr("full"));
    store->write(insert(200'000));
    store->flush();
    EXPECT_EQ(count(*store), kept);
  }
  const auto again = open(scratch);
  ASSERT_NE(again, nullptr);
  EXPECT_FALSE(again->broken());
  EXPECT_EQ(count(*again), kept);
  EXPECT_TRUE(again->write_now(insert(200'000)));
}

TEST(Store, ReadersDoNotWaitForTheWriterAndShareTheirConnections) {
  const Scratch scratch;
  const auto store = open(scratch, {.readers = 2});
  ASSERT_NE(store, nullptr);
  ASSERT_TRUE(store->write_now(insert(1)));

  // The writer is held inside a transaction; readers go on reading what was committed.
  std::atomic<bool> writer_inside{false};
  std::atomic<bool> release{false};
  store->write([&](Database& database) -> std::expected<void, std::string> {
    auto wrote = database.execute("INSERT INTO notes (id, n) VALUES (2, 20)");
    writer_inside = true;
    while (!release) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return wrote;
  });
  while (!writer_inside) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // More readers than connections, all at once.
  std::atomic<int> saw_one{0};
  std::vector<std::thread> readers;
  readers.reserve(8);
  for (int i = 0; i < 8; ++i) {
    readers.emplace_back([&] {
      for (int j = 0; j < 50; ++j) {
        saw_one += count(*store) == 1 ? 1 : 0;
      }
    });
  }
  for (std::thread& reader : readers) {
    reader.join();
  }
  EXPECT_EQ(saw_one, 400) << "every read saw the committed row and not the uncommitted one";
  release = true;
  store->flush();
  EXPECT_EQ(count(*store), 2);
}

TEST(Store, ADatabaseFromANewerServiceThatNeedsItIsRefused) {
  const Scratch scratch;
  {
    Database database = std::move(*Database::open(scratch.file()));
    ASSERT_TRUE(database.execute(
        "CREATE TABLE schema_version (version INTEGER PRIMARY KEY, name TEXT NOT NULL,"
        " runs_with INTEGER NOT NULL, applied_at INTEGER NOT NULL);"
        "INSERT INTO schema_version VALUES (9999, 'from the future', 9999, 0)"));
  }
  const auto store = Store::open(scratch.file());
  ASSERT_FALSE(store.has_value());
  EXPECT_THAT(store.error(), HasSubstr("the database is at schema 9999"));
  EXPECT_THAT(store.error(), HasSubstr(scratch.file().string()));
}

}  // namespace
}  // namespace dse::data
