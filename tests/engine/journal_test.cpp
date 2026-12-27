#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <random>
#include <vector>

#include "dse/engine/journal.hpp"
#include "dse/engine/snapshot.hpp"

// § Matching engine, the journal: what is committed is read back exactly, a batch torn
// by a crash is cut off, and damage to what was durable is refused by name.

namespace dse::engine {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr std::uint64_t kSmallSegment = Journal::kMaxBatch;  // 512 KB a file

class JournalTest : public ::testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::temp_directory_path() /
                 ("dse-journal-" + std::to_string(::getpid()) + "-" +
                  ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::remove_all(directory());
  }
  void TearDown() override { std::filesystem::remove_all(directory()); }

  [[nodiscard]] JournalConfig config(JournalSync sync = JournalSync::batch) const {
    return {.directory = directory(), .sync = sync, .segment_records = kSmallSegment};
  }

  /// The input every test writes as record `seq`: different in every field that matters.
  static Input input(std::uint64_t seq) {
    Input made;
    made.input_seq = seq;
    made.timestamp = static_cast<std::int64_t>(seq) * 1000;
    made.account_id = seq % 7;
    made.client_order_id = seq * 3;
    made.price = static_cast<Price>(100'000 + seq);
    made.quantity = static_cast<Quantity>((seq % 500) + 1);
    made.symbol = Symbol("ACME");
    made.side = seq % 2 == 0 ? Side::buy : Side::sell;
    return made;
  }

  /// Opens the journal and returns the records it replays after `after_seq`.
  std::expected<std::unique_ptr<Journal>, std::string> open(std::vector<JournalRecord>& replayed,
                                                            std::uint64_t after_seq = 0) {
    replayed.clear();
    return Journal::open(config(), after_seq,
                         [&](const JournalRecord& record) { replayed.push_back(record); });
  }

  /// Writes records 1..count in batches of `batch` and closes the journal.
  void write(std::uint64_t count, std::size_t batch = 100) {
    std::vector<JournalRecord> none;
    auto journal = open(none);
    ASSERT_TRUE(journal.has_value()) << journal.error();
    for (std::uint64_t seq = (*journal)->last_appended() + 1; seq <= count; ++seq) {
      ASSERT_EQ((*journal)->append(3, input(seq)), seq);
      if ((*journal)->pending() == batch || seq == count) {
        ASSERT_TRUE((*journal)->commit().has_value());
      }
    }
  }

  [[nodiscard]] std::filesystem::path segment(std::uint64_t first_seq) const {
    return directory() / std::format("journal-{:020}.seg", first_seq);
  }

  /// Overwrites `size` bytes at `offset` of a segment with `byte`.
  void damage(std::uint64_t first_seq, std::uint64_t offset, std::size_t size, char byte) const {
    std::fstream file(segment(first_seq), std::ios::in | std::ios::out | std::ios::binary);
    ASSERT_TRUE(file.good());
    file.seekp(static_cast<std::streamoff>(offset));
    const std::vector<char> bytes(size, byte);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }

 private:
  std::filesystem::path directory_;
};

TEST_F(JournalTest, ANewJournalIsEmptyAndStartsAtOne) {
  std::vector<JournalRecord> replayed;
  const auto journal = open(replayed);
  ASSERT_TRUE(journal.has_value()) << journal.error();
  EXPECT_TRUE(replayed.empty());
  EXPECT_EQ((*journal)->last_appended(), 0U);
  EXPECT_EQ((*journal)->last_durable(), 0U);
  EXPECT_TRUE(std::filesystem::exists(segment(1)));
  EXPECT_EQ(std::filesystem::file_size(segment(1)), kSmallSegment * sizeof(JournalRecord));
}

TEST_F(JournalTest, ARecordIsDurableOnlyOnceItsBatchIsCommitted) {
  std::vector<JournalRecord> replayed;
  {
    auto journal = open(replayed);
    ASSERT_TRUE(journal.has_value()) << journal.error();
    EXPECT_EQ((*journal)->append(3, input(1)), 1U);
    EXPECT_EQ((*journal)->append(3, input(2)), 2U);
    EXPECT_EQ((*journal)->pending(), 2U);
    EXPECT_EQ((*journal)->last_appended(), 2U);
    EXPECT_EQ((*journal)->last_durable(), 0U);
    ASSERT_TRUE((*journal)->commit().has_value());
    EXPECT_EQ((*journal)->last_durable(), 2U);
    EXPECT_EQ((*journal)->pending(), 0U);
    // Appended and never committed: this one is lost with the process.
    (*journal)->append(3, input(3));
  }
  const auto reopened = open(replayed);
  ASSERT_TRUE(reopened.has_value()) << reopened.error();
  ASSERT_EQ(replayed.size(), 2U);
  EXPECT_EQ((*reopened)->last_appended(), 2U);
}

TEST_F(JournalTest, WhatWasCommittedIsReplayedExactlyAndInOrderAcrossSegments) {
  constexpr std::uint64_t kRecords = (2 * kSmallSegment) + 1000;
  write(kRecords, 777);
  EXPECT_TRUE(std::filesystem::exists(segment(1)));
  EXPECT_TRUE(std::filesystem::exists(segment(kSmallSegment + 1)));
  EXPECT_TRUE(std::filesystem::exists(segment((2 * kSmallSegment) + 1)));

  std::vector<JournalRecord> replayed;
  const auto journal = open(replayed);
  ASSERT_TRUE(journal.has_value()) << journal.error();
  ASSERT_EQ(replayed.size(), kRecords);
  for (std::uint64_t seq = 1; seq <= kRecords; ++seq) {
    const JournalRecord& record = replayed[seq - 1];
    ASSERT_EQ(record.journal_seq, seq);
    ASSERT_EQ(record.market_id, 3);
    ASSERT_EQ(record.input, input(seq));
  }
  EXPECT_EQ((*journal)->last_appended(), kRecords);
  // And it carries on where it ended.
  EXPECT_EQ((*journal)->append(3, input(kRecords + 1)), kRecords + 1);
}

TEST_F(JournalTest, ReplayStartsAfterTheRecordASnapshotCovers) {
  write(kSmallSegment + 500);
  std::vector<JournalRecord> replayed;
  const auto journal = open(replayed, kSmallSegment + 100);
  ASSERT_TRUE(journal.has_value()) << journal.error();
  ASSERT_EQ(replayed.size(), 400U);
  EXPECT_EQ(replayed.front().journal_seq, kSmallSegment + 101);
  EXPECT_EQ(replayed.back().journal_seq, kSmallSegment + 500);
}

TEST_F(JournalTest, SegmentsWhollyBeforeASnapshotCanBeDiscarded) {
  write((2 * kSmallSegment) + 10);
  std::vector<JournalRecord> replayed;
  {
    auto journal = open(replayed);
    ASSERT_TRUE(journal.has_value()) << journal.error();
    (*journal)->discard_before(kSmallSegment + 5);
    EXPECT_FALSE(std::filesystem::exists(segment(1)));
    EXPECT_TRUE(std::filesystem::exists(segment(kSmallSegment + 1)));
  }
  const auto after = open(replayed, kSmallSegment + 4);
  ASSERT_TRUE(after.has_value()) << after.error();
  EXPECT_EQ(replayed.front().journal_seq, kSmallSegment + 5);

  // Without the snapshot the discarded records are missed, by name.
  const auto from_start = open(replayed);
  ASSERT_FALSE(from_start.has_value());
  EXPECT_THAT(from_start.error(), HasSubstr("record 1 is missing"));
}

// A crash while a batch is being written can leave any part of it: every
// record of the last batch is damaged in turn, alone and together with all
// that follow it, and the journal must end just before the first damaged one.
TEST_F(JournalTest, ATornLastBatchIsCutOffWhereverItTore) {
  constexpr std::uint64_t kDurable = 300;
  constexpr std::uint64_t kBatch = 40;
  for (std::uint64_t torn = 1; torn <= kBatch; torn += 3) {
    for (const bool rest_survives : {true, false}) {
      SCOPED_TRACE(std::format("record {} of the batch, rest {}", torn,
                               rest_survives ? "written" : "not written"));
      std::filesystem::remove_all(directory());
      write(kDurable, 100);
      write(kDurable + kBatch, kBatch);
      const std::uint64_t first_lost = kDurable + torn;
      const std::uint64_t offset = (first_lost - 1) * sizeof(JournalRecord);
      if (rest_survives) {
        // Half a record: its tail is still zero.
        damage(1, offset + 64, 64, '\0');
      } else {
        damage(1, offset + 17, ((kDurable + kBatch - first_lost + 1) * sizeof(JournalRecord)) - 17,
               '\0');
      }

      std::vector<JournalRecord> replayed;
      {
        auto journal = open(replayed);
        ASSERT_TRUE(journal.has_value()) << journal.error();
        ASSERT_EQ(replayed.size(), first_lost - 1);
        EXPECT_EQ((*journal)->last_appended(), first_lost - 1);
        // The journal goes on from there, over whatever the torn batch left.
        ASSERT_EQ((*journal)->append(3, input(first_lost)), first_lost);
        ASSERT_TRUE((*journal)->commit().has_value());
      }
      const auto again = open(replayed);
      ASSERT_TRUE(again.has_value()) << again.error();
      ASSERT_EQ(replayed.size(), first_lost) << "nothing of the torn batch came back";
      EXPECT_EQ(replayed.back().input, input(first_lost));
    }
  }
}

TEST_F(JournalTest, ATornBatchThatReachedTheNextSegmentIsCutOffToo) {
  // 200 records before the end of the first segment, then a batch across it.
  write(kSmallSegment - 200, 500);
  write(kSmallSegment + 300, 500);
  ASSERT_TRUE(std::filesystem::exists(segment(kSmallSegment + 1)));
  damage(1, (kSmallSegment - 100) * sizeof(JournalRecord), 8, 'x');

  std::vector<JournalRecord> replayed;
  const auto journal = open(replayed);
  ASSERT_TRUE(journal.has_value()) << journal.error();
  EXPECT_EQ(replayed.size(), kSmallSegment - 100);
  EXPECT_FALSE(std::filesystem::exists(segment(kSmallSegment + 1)))
      << "the part of the torn batch in the next segment is gone";
}

TEST_F(JournalTest, DamageToWhatWasDurableIsAnErrorThatNamesTheFileAndOffset) {
  write((2 * kSmallSegment) + 100, 1000);
  damage(1, (50 * sizeof(JournalRecord)) + 20, 1, 'x');
  std::vector<JournalRecord> replayed;
  const auto journal = open(replayed);
  ASSERT_FALSE(journal.has_value());
  EXPECT_THAT(journal.error(), HasSubstr(segment(1).string()));
  EXPECT_THAT(journal.error(), HasSubstr("offset 6400 (record 51)"));
  EXPECT_THAT(journal.error(), HasSubstr("intact records after it"));
  EXPECT_EQ(replayed.size(), 50U);
}

TEST_F(JournalTest, AMissingSegmentInTheMiddleIsAnError) {
  write((3 * kSmallSegment) + 10, 1000);
  std::filesystem::remove(segment(kSmallSegment + 1));
  std::vector<JournalRecord> replayed;
  const auto journal = open(replayed);
  ASSERT_FALSE(journal.has_value());
  EXPECT_THAT(journal.error(), HasSubstr(std::format("the records end at {}", kSmallSegment)));
  EXPECT_TRUE(std::filesystem::exists(segment((2 * kSmallSegment) + 1))) << "nothing is deleted";
}

TEST_F(JournalTest, AFileThatIsNotASegmentOfThisJournalIsRefused) {
  write(10);
  std::ofstream(directory() / "journal-00000000000000000007.seg") << "x";
  std::vector<JournalRecord> replayed;
  const auto journal = open(replayed);
  ASSERT_FALSE(journal.has_value());
  EXPECT_THAT(journal.error(), HasSubstr("is not a segment of this journal"));
}

TEST_F(JournalTest, WithoutSyncACommitStillReachesTheFile) {
  {
    auto journal = Journal::open(config(JournalSync::none), 0, [](const JournalRecord&) {});
    ASSERT_TRUE(journal.has_value()) << journal.error();
    (*journal)->append(1, input(1));
    ASSERT_TRUE((*journal)->commit().has_value());
  }
  std::vector<JournalRecord> replayed;
  ASSERT_TRUE(open(replayed).has_value());
  EXPECT_EQ(replayed.size(), 1U);
}

TEST_F(JournalTest, TheNewestWholeSnapshotIsReadAndOlderOnesArePruned) {
  const std::filesystem::path snapshots = directory() / "snapshots";
  EXPECT_FALSE(read_newest_snapshot(snapshots).has_value());
  const auto state = [](char fill) {
    return std::vector<std::byte>(1000, static_cast<std::byte>(fill));
  };
  ASSERT_TRUE(write_snapshot(snapshots, 100, state('a')).has_value());
  ASSERT_TRUE(write_snapshot(snapshots, 200, state('b')).has_value());
  ASSERT_TRUE(write_snapshot(snapshots, 300, state('c')).has_value());
  EXPECT_THAT(list_snapshots(snapshots), ElementsAre(200, 300)) << "the newest and the one before";

  Snapshot newest = read_newest_snapshot(snapshots).value_or(Snapshot{});
  EXPECT_EQ(newest.journal_seq, 300U);
  EXPECT_EQ(newest.state, state('c'));
  EXPECT_EQ(read_earlier_snapshot(snapshots).value_or(Snapshot{}).state, state('b'));

  // A snapshot that is damaged is passed over for the one before it.
  std::fstream file(snapshots / "snapshot-00000000000000000300.snap",
                    std::ios::in | std::ios::out | std::ios::binary);
  file.seekp(500);
  file.put('x');
  file.close();
  newest = read_newest_snapshot(snapshots).value_or(Snapshot{});
  EXPECT_EQ(newest.journal_seq, 200U);
  EXPECT_EQ(newest.state, state('b'));
  EXPECT_EQ(read_earlier_snapshot(snapshots).value_or(Snapshot{}).journal_seq, 200U)
      << "the only whole one";
}

}  // namespace
}  // namespace dse::engine
