#include "dse/dds/follower.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <random>
#include <vector>

// § Messaging, sequencing and gaps: a consumer's side of a stream.

namespace dse::dds {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::int64_t kSecond = 1'000'000'000;
using Stream = Follower<int>;

struct Consumer {
  /// A message whose content is its number, for the tests to tell them by.
  void take(std::uint64_t seq) {
    stream.arrive(seq, static_cast<int>(seq), [this](int message) { applied.push_back(message); });
  }

  Stream stream;
  std::vector<int> applied;
};

TEST(Follower, AStreamThatIsNotJoinedTakesNothingAndOneThatIsStartsWhereItWasJoined) {
  Consumer consumer;
  consumer.take(1);
  EXPECT_THAT(consumer.applied, IsEmpty());
  EXPECT_FALSE(consumer.stream.ask(1, 0).has_value());
  consumer.stream.join_at(40);
  consumer.take(39);
  consumer.take(40);
  consumer.take(41);
  EXPECT_THAT(consumer.applied, ElementsAre(40, 41));
  EXPECT_EQ(consumer.stream.repeats(), 1U);
  EXPECT_EQ(consumer.stream.next(), 42U);
}

TEST(Follower, WhatComesEarlyIsKeptAndTheMissingRangeAskedForOnceUntilItsTimeIsUp) {
  Consumer consumer;
  consumer.stream.join_at(1);
  consumer.take(1);
  consumer.take(4);
  consumer.take(6);
  EXPECT_THAT(consumer.applied, ElementsAre(1));
  EXPECT_EQ(consumer.stream.held(), 2U);
  // Up to the first message that is there; what lies behind it is asked for after.
  EXPECT_EQ(consumer.stream.ask(7, 10 * kSecond), (Stream::Range{.first = 2, .last = 3}));
  EXPECT_FALSE(consumer.stream.ask(8, (10 * kSecond) + (kSecond / 2)).has_value());
  // No answer in a second: asked again.
  EXPECT_EQ(consumer.stream.ask(9, 11 * kSecond), (Stream::Range{.first = 2, .last = 3}));

  // The answer, with one of the messages a second time, as a retransmission may bring it.
  consumer.take(2);
  consumer.take(2);
  consumer.take(3);
  consumer.stream.done(9);
  EXPECT_THAT(consumer.applied, ElementsAre(1, 2, 3, 4));
  EXPECT_EQ(consumer.stream.ask(10, 11 * kSecond), (Stream::Range{.first = 5, .last = 5}));
  consumer.take(5);
  consumer.stream.done(10);
  EXPECT_THAT(consumer.applied, ElementsAre(1, 2, 3, 4, 5, 6));
  EXPECT_EQ(consumer.stream.held(), 0U);
  EXPECT_FALSE(consumer.stream.ask(11, 12 * kSecond).has_value());
}

TEST(Follower, AnAnswerToAnotherRequestDoesNotEndTheOneThatIsOut) {
  Consumer consumer;
  consumer.stream.join_at(1);
  consumer.take(3);
  ASSERT_TRUE(consumer.stream.ask(5, 0).has_value());
  consumer.stream.done(4);
  EXPECT_FALSE(consumer.stream.ask(6, 1).has_value());
  consumer.stream.done(5);
  // The sender answered and sent nothing: asked again at once.
  EXPECT_EQ(consumer.stream.ask(6, 1), (Stream::Range{.first = 1, .last = 2}));
}

TEST(Follower, TheEndOfTheStreamThatSomethingElseTellsOfIsAskedFor) {
  Consumer consumer;
  consumer.stream.join_at(1);
  consumer.take(1);
  EXPECT_FALSE(consumer.stream.ask(1, 0, 1).has_value());
  EXPECT_EQ(consumer.stream.ask(1, 0, 4), (Stream::Range{.first = 2, .last = 4}));
}

TEST(Follower, WhatTheSenderNoLongerHasIsLostAndTheStreamGoesOnBehindIt) {
  Consumer consumer;
  consumer.stream.join_at(1);
  consumer.take(1);
  consumer.take(50);
  consumer.take(51);
  consumer.take(60);
  ASSERT_EQ(consumer.stream.ask(3, 0), (Stream::Range{.first = 2, .last = 49}));
  const auto apply = [&](int message) { consumer.applied.push_back(message); };
  // An answer to another request changes nothing.
  const auto lost = [&] {
    // Said before anything from behind the gap is applied.
    EXPECT_THAT(consumer.applied, ElementsAre(1));
    consumer.applied.push_back(-1);
  };
  EXPECT_EQ(consumer.stream.out_of_window(2, 50, lost, apply), 0U);
  EXPECT_THAT(consumer.applied, ElementsAre(1));
  EXPECT_EQ(consumer.stream.out_of_window(3, 50, lost, apply), 48U);
  EXPECT_THAT(consumer.applied, ElementsAre(1, -1, 50, 51));
  EXPECT_EQ(consumer.stream.ask(4, 0), (Stream::Range{.first = 52, .last = 59}));
}

TEST(Follower, MoreEarlyMessagesThanItKeepsAreDroppedAndAskedForLater) {
  Consumer consumer;
  consumer.stream = Stream{{.held_limit = 2}};
  consumer.stream.join_at(1);
  for (const std::uint64_t seq : {3U, 4U, 5U, 6U}) {
    consumer.take(seq);
  }
  EXPECT_EQ(consumer.stream.held(), 2U);
  consumer.take(1);
  consumer.take(2);
  EXPECT_THAT(consumer.applied, ElementsAre(1, 2, 3, 4));
  consumer.take(7);
  EXPECT_EQ(consumer.stream.ask(1, 0), (Stream::Range{.first = 5, .last = 6}));
}

TEST(Follower, AnyLossAndRepetitionEndsWithEveryMessageAppliedOnceInOrder) {
  std::mt19937 random{20261202};  // NOLINT(cert-msc32-c,cert-msc51-cpp): the same streams every run
  for (int run = 0; run < 200; ++run) {
    constexpr std::uint64_t kLast = 400;
    Consumer consumer;
    consumer.stream = Stream{{.held_limit = 32}};
    consumer.stream.join_at(1);
    std::uint64_t request = 0;
    std::int64_t now = 0;
    // The sender answers a request with the range, less what the network loses again.
    const auto answer = [&](const Stream::Range& range, std::uint64_t id) {
      for (std::uint64_t seq = range.first; seq <= range.last; ++seq) {
        if (random() % 4 != 0) {
          consumer.take(seq);
        }
      }
      if (random() % 4 != 0) {
        consumer.stream.done(id);
      }
    };
    for (std::uint64_t seq = 1; seq <= kLast; ++seq) {
      const unsigned fate = random() % 10;
      if (fate < 6) {
        consumer.take(seq);
      } else if (fate == 6) {
        consumer.take(seq);
        consumer.take(seq > 3 ? seq - 3 : seq);
      }
      now += kSecond / 4;
      if (const auto range = consumer.stream.ask(request + 1, now)) {
        answer(*range, ++request);
      }
    }
    // The stream has ended; its last number is known, and the consumer keeps asking.
    for (int turn = 0; turn < 10'000 && consumer.stream.next() <= kLast; ++turn) {
      now += kSecond / 4;
      if (const auto range = consumer.stream.ask(request + 1, now, kLast)) {
        answer(*range, ++request);
      }
    }
    ASSERT_EQ(consumer.applied.size(), kLast) << "run " << run;
    for (std::uint64_t seq = 1; seq <= kLast; ++seq) {
      ASSERT_EQ(consumer.applied[seq - 1], static_cast<int>(seq)) << "run " << run;
    }
  }
}

}  // namespace
}  // namespace dse::dds
