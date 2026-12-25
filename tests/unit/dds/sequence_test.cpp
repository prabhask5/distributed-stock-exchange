#include <gtest/gtest.h>

#include "dse/dds/sequence.hpp"

namespace dse::dds {
namespace {

using Kind = SequenceTracker::Kind;
using Observation = SequenceTracker::Observation;

TEST(SequenceTracker, AStreamCountsFromOne) {
  SequenceTracker tracker;
  EXPECT_EQ(tracker.next(), 1U);
  EXPECT_EQ(tracker.observe(1), Observation{});
  EXPECT_EQ(tracker.observe(2), Observation{});
  EXPECT_EQ(tracker.next(), 3U);
}

TEST(SequenceTracker, AMessageSeenBeforeIsADuplicate) {
  SequenceTracker tracker;
  ASSERT_EQ(tracker.observe(1).kind, Kind::in_order);
  ASSERT_EQ(tracker.observe(2).kind, Kind::in_order);
  EXPECT_EQ(tracker.observe(1), Observation{.kind = Kind::duplicate});
  EXPECT_EQ(tracker.observe(2), Observation{.kind = Kind::duplicate});
  EXPECT_EQ(tracker.next(), 3U);
}

TEST(SequenceTracker, AMessageAheadReportsTheMissingRange) {
  SequenceTracker tracker;
  ASSERT_EQ(tracker.observe(1).kind, Kind::in_order);
  EXPECT_EQ(tracker.observe(5),
            (Observation{.kind = Kind::gap, .first_missing = 2, .last_missing = 4}));
  EXPECT_EQ(tracker.observe(3),
            (Observation{.kind = Kind::gap, .first_missing = 2, .last_missing = 2}));
}

TEST(SequenceTracker, TheFirstMessageMayAlreadyBeAhead) {
  SequenceTracker tracker;
  EXPECT_EQ(tracker.observe(4),
            (Observation{.kind = Kind::gap, .first_missing = 1, .last_missing = 3}));
}

TEST(SequenceTracker, DoesNotMovePastAGapUntilItIsFilled) {
  SequenceTracker tracker;
  ASSERT_EQ(tracker.observe(1).kind, Kind::in_order);
  ASSERT_EQ(tracker.observe(4).kind, Kind::gap);
  EXPECT_EQ(tracker.next(), 2U);
  // The retransmitted range, then the message that was kept.
  EXPECT_EQ(tracker.observe(2).kind, Kind::in_order);
  EXPECT_EQ(tracker.observe(3).kind, Kind::in_order);
  EXPECT_EQ(tracker.observe(4).kind, Kind::in_order);
  EXPECT_EQ(tracker.next(), 5U);
}

TEST(SequenceTracker, ResumesWhereASnapshotLeavesOff) {
  SequenceTracker tracker;
  ASSERT_EQ(tracker.observe(1).kind, Kind::in_order);
  ASSERT_EQ(tracker.observe(900).kind, Kind::gap);
  tracker.resume_at(901);
  EXPECT_EQ(tracker.observe(900).kind, Kind::duplicate);
  EXPECT_EQ(tracker.observe(901).kind, Kind::in_order);
  EXPECT_EQ(tracker.next(), 902U);
}

TEST(SequenceTracker, TheLargestSequenceNumberIsStillARange) {
  SequenceTracker tracker;
  constexpr std::uint64_t last = ~std::uint64_t{0};
  EXPECT_EQ(tracker.observe(last),
            (Observation{.kind = Kind::gap, .first_missing = 1, .last_missing = last - 1}));
}

TEST(NewJournal, BeginsBeyondEverythingThatMayHaveBeenNumbered) {
  EXPECT_EQ(new_journal_after(0), 0U) << "a market's first journal";
  EXPECT_EQ(new_journal_after(1), kJournalStride);
  EXPECT_EQ(new_journal_after(kJournalStride - 1), 2 * kJournalStride)
      << "the last numbers may not have been recorded";
  EXPECT_EQ(new_journal_after(kJournalStride + 5), 2 * kJournalStride);
}

TEST(NewJournal, WhatLiesBetweenTwoJournalsIsNotMissing) {
  EXPECT_EQ(missing_between(5, 9), 4U);
  EXPECT_EQ(missing_between(9, 5), 0U);
  EXPECT_EQ(missing_between(5, kJournalStride + 1), 0U) << "all of the new one is there";
  EXPECT_EQ(missing_between(5, kJournalStride + 11), 10U) << "ten of the new one are not";
}

}  // namespace
}  // namespace dse::dds
