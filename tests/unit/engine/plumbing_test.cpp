#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <random>
#include <string_view>
#include <thread>
#include <vector>

#include "dse/engine/crc32c.hpp"
#include "dse/engine/idle.hpp"
#include "dse/engine/ring.hpp"
#include "dse/engine/sequencer.hpp"

namespace dse::engine {
namespace {

using ::testing::ElementsAre;

std::span<const std::byte> bytes_of(std::string_view text) {
  return std::as_bytes(std::span(text.data(), text.size()));
}

// The check value of CRC-32C and the test vectors of RFC 3720, appendix B.4.
TEST(Crc32c, MatchesThePublishedVectors) {
  EXPECT_EQ(crc32c(bytes_of("123456789")), 0xE3069283U);
  EXPECT_EQ(crc32c(bytes_of("")), 0U);
  const std::vector<std::byte> zeros(32, std::byte{0});
  EXPECT_EQ(crc32c(zeros), 0x8A9136AAU);
  const std::vector<std::byte> ones(32, std::byte{0xFF});
  EXPECT_EQ(crc32c(ones), 0x62A8AB43U);
  std::vector<std::byte> ascending(32);
  for (std::size_t i = 0; i < ascending.size(); ++i) {
    ascending[i] = static_cast<std::byte>(i);
  }
  EXPECT_EQ(crc32c(ascending), 0x46DD794EU);
}

TEST(Crc32c, TheProcessorsInstructionsAndTheTableAgreeAtEveryLength) {
  std::mt19937_64 random(6);
  std::vector<std::byte> data(300);
  for (std::byte& byte : data) {
    byte = static_cast<std::byte>(random());
  }
  for (std::size_t length = 0; length <= data.size(); ++length) {
    const auto part = std::span(data).first(length);
    ASSERT_EQ(crc32c(part), crc32c_portable(part)) << length;
  }
}

TEST(SpscRing, HoldsAPowerOfTwoAndRefusesWhenFull) {
  SpscRing<std::uint64_t> ring(5);
  EXPECT_EQ(ring.capacity(), 8U);
  for (std::uint64_t i = 0; i < 8; ++i) {
    EXPECT_TRUE(ring.try_push(i));
  }
  EXPECT_FALSE(ring.try_push(8));
  EXPECT_EQ(ring.size(), 8U);
  std::uint64_t value = 0;
  EXPECT_TRUE(ring.try_pop(value));
  EXPECT_EQ(value, 0U);
  EXPECT_TRUE(ring.try_push(8));
  for (std::uint64_t expected = 1; expected <= 8; ++expected) {
    ASSERT_TRUE(ring.try_pop(value));
    EXPECT_EQ(value, expected);
  }
  EXPECT_FALSE(ring.try_pop(value));
  EXPECT_EQ(ring.size(), 0U);
}

// One thread pushes a million numbers through a small ring while another
// pops them: every one arrives, once, in order. Under ThreadSanitizer this is
// also the check that the two sides share nothing they should not.
TEST(SpscRing, CarriesEveryRecordInOrderBetweenTwoThreads) {
  constexpr std::uint64_t kRecords = 1'000'000;
  SpscRing<std::uint64_t> ring(64);
  std::jthread producer([&ring] {
    for (std::uint64_t i = 1; i <= kRecords;) {
      if (ring.try_push(i)) {
        ++i;
      } else {
        std::this_thread::yield();
      }
    }
  });
  std::uint64_t expected = 1;
  while (expected <= kRecords) {
    std::uint64_t value = 0;
    if (ring.try_pop(value)) {
      ASSERT_EQ(value, expected);
      ++expected;
    } else {
      std::this_thread::yield();
    }
  }
  std::uint64_t value = 0;
  producer.join();
  EXPECT_FALSE(ring.try_pop(value));
}

TEST(Idler, SpinningNeverSleeps) {
  Idler idler(IdleMode::spin);
  for (int i = 0; i < 10'000; ++i) {
    idler.idle();
  }
  EXPECT_EQ(idler.parks(), 0U);
}

TEST(Idler, AdaptiveSpinsThenYieldsThenSleepsAndStartsOverAfterWork) {
  Idler idler(IdleMode::adaptive);
  for (int i = 0; i < 220; ++i) {
    idler.idle();
  }
  EXPECT_EQ(idler.parks(), 0U) << "200 spins and 20 yields come first";
  idler.idle();
  EXPECT_EQ(idler.parks(), 1U);
  idler.worked();
  idler.idle();
  EXPECT_EQ(idler.parks(), 1U);
}

TEST(Idler, ASleepEndsByItselfWithinItsLimit) {
  Idler idler(IdleMode::park);
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 20; ++i) {
    idler.idle();
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_EQ(idler.parks(), 20U);
  EXPECT_GE(elapsed, 20 * Idler::kParkLimit / 2);
  EXPECT_LT(elapsed, std::chrono::seconds(2));
}

// A parked thread costs next to nothing: over half a second of having nothing
// to do it uses a small fraction of the processor time a spinning one would.
TEST(Idler, AParkedThreadUsesAlmostNoProcessorTime) {
  Idler idler(IdleMode::adaptive);
  timespec before{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &before);
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (std::chrono::steady_clock::now() < until) {
    idler.idle();
  }
  timespec after{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &after);
  const double used = static_cast<double>(after.tv_sec - before.tv_sec) +
                      (static_cast<double>(after.tv_nsec - before.tv_nsec) / 1e9);
  EXPECT_LT(used, 0.1) << "seconds of processor time in 0.5 s of idling";
  EXPECT_GT(idler.parks(), 100U);
}

TEST(Idler, NotifyWakesASleeperLongBeforeItsLimit) {
  Idler idler(IdleMode::park);
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> turns{0};
  std::jthread sleeper([&] {
    while (!stop.load()) {
      idler.idle();
      turns.fetch_add(1);
    }
  });
  // With a wake every few microseconds the sleeper turns far more often than
  // once per limit of a millisecond.
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  while (std::chrono::steady_clock::now() < until) {
    idler.notify();
  }
  stop = true;
  idler.notify();
  sleeper.join();
  EXPECT_GT(turns.load(), 1000U);
}

// A waiter that looks again once its sleep is announced misses no wake, so
// its sleeps may be long: 20,000 pieces of work handed over one at a time,
// each of which would cost a second if its wake were lost.
TEST(Idler, AWaiterThatLooksAgainBeforeItSleepsMissesNoWake) {
  constexpr std::uint64_t kHandovers = 20'000;
  Idler idler(IdleMode::park);
  std::atomic<std::uint64_t> made{0};
  std::atomic<std::uint64_t> taken{0};
  std::jthread waiter([&] {
    while (taken.load() < kHandovers) {
      if (made.load() > taken.load()) {
        taken.fetch_add(1);
        idler.worked();
      } else {
        idler.idle(std::chrono::seconds(1), [&] { return made.load() > taken.load(); });
      }
    }
  });
  const auto start = std::chrono::steady_clock::now();
  for (std::uint64_t i = 1; i <= kHandovers; ++i) {
    made.store(i);
    idler.notify();
    while (taken.load() < i) {
      std::this_thread::yield();
    }
  }
  waiter.join();
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(20));
}

TEST(Idler, ALongSleepEndsAtItsLimitAndIsNotBegunWhenThereIsWork) {
  Idler idler(IdleMode::park);
  const auto start = std::chrono::steady_clock::now();
  idler.idle(std::chrono::milliseconds(50), [] { return false; });
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(40));
  EXPECT_EQ(idler.parks(), 1U);
  idler.idle(std::chrono::seconds(10), [] { return true; });
  idler.idle(std::chrono::seconds(0), [] { return false; });
  EXPECT_EQ(idler.parks(), 1U);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
}

TEST(TimerQueue, SaysWhenItsSoonestTimerIsDue) {
  TimerQueue queue(8);
  EXPECT_EQ(queue.next_due(), std::numeric_limits<std::int64_t>::max());
  ASSERT_TRUE(queue.add({.due = 5000, .timer_id = 1, .market_id = 1}));
  ASSERT_TRUE(queue.add({.due = 3000, .timer_id = 2, .market_id = 1}));
  EXPECT_EQ(queue.next_due(), 3000);
}

TimerRequest timer(std::int64_t due, std::uint64_t id, std::uint16_t market = 1) {
  return {.due = due, .timer_id = id, .market_id = market};
}

std::vector<std::uint64_t> due_at(TimerQueue& queue, std::int64_t now) {
  std::vector<std::uint64_t> ids;
  TimerRequest request;
  while (queue.pop_due(now, request)) {
    ids.push_back(request.timer_id);
  }
  return ids;
}

TEST(TimerQueue, GivesTimersSoonestFirstAndInTheOrderAskedWhenDueTogether) {
  TimerQueue queue(8);
  for (const TimerRequest& request :
       {timer(300, 1), timer(100, 2), timer(200, 3), timer(100, 4), timer(100, 5)}) {
    ASSERT_TRUE(queue.add(request));
  }
  EXPECT_THAT(due_at(queue, 99), ElementsAre());
  EXPECT_THAT(due_at(queue, 100), ElementsAre(2, 4, 5));
  EXPECT_THAT(due_at(queue, 1000), ElementsAre(3, 1));
  EXPECT_TRUE(queue.empty());
}

TEST(TimerQueue, IsFullAtItsCapacityAndForgetsAFiredTimer) {
  TimerQueue queue(2);
  EXPECT_TRUE(queue.add(timer(10, 1)));
  EXPECT_TRUE(queue.add(timer(20, 2, 7)));
  EXPECT_TRUE(queue.full());
  EXPECT_FALSE(queue.add(timer(30, 3)));
  EXPECT_FALSE(queue.remove(1, 2)) << "timer 2 belongs to market 7";
  EXPECT_TRUE(queue.remove(7, 2));
  EXPECT_THAT(queue.waiting(), ElementsAre(timer(10, 1)));
  EXPECT_THAT(due_at(queue, 100), ElementsAre(1));
}

}  // namespace
}  // namespace dse::engine
