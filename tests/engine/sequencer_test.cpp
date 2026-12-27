#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <vector>

#include "dse/engine/sequencer.hpp"

// § Matching engine, the sequencer: stamps, journals, and hands on only what is durable.

namespace dse::engine {
namespace {

using ::testing::ElementsAre;

/// A sequencer with its journal, two markets on one engine ring, two input
/// rings, and a clock the test moves.
struct Rig {
  explicit Rig(std::size_t engine_ring = 8192)
      : directory(std::filesystem::temp_directory_path() /
                  ("dse-sequencer-" + std::to_string(::getpid()) + "-" +
                   ::testing::UnitTest::GetInstance()->current_test_info()->name())),
        to_engine(engine_ring) {
    std::filesystem::remove_all(directory);
    journal = Journal::open({.directory = directory,
                             .sync = JournalSync::none,
                             .segment_records = Journal::kMaxBatch},
                            0, [](const JournalRecord&) {})
                  .value();
  }
  ~Rig() { std::filesystem::remove_all(directory); }
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;
  Rig(Rig&&) = delete;
  Rig& operator=(Rig&&) = delete;

  auto sequencer() {
    return Sequencer(*journal,
                     {{.market_id = 1, .to_engine = &to_engine},
                      {.market_id = 2, .next_input_seq = 50, .to_engine = &to_engine}},
                     {&from_gateway_a, &from_gateway_b}, {&timer_requests}, timers,
                     [this] { return now; });
  }

  static Routed order(std::uint16_t market, std::uint64_t client_order_id) {
    Routed routed;
    routed.market_id = market;
    routed.input.client_order_id = client_order_id;
    return routed;
  }

  std::vector<Routed> delivered() {
    std::vector<Routed> all;
    Routed record;
    while (to_engine.try_pop(record)) {
      all.push_back(record);
    }
    return all;
  }

  std::filesystem::path directory;
  std::unique_ptr<Journal> journal;
  SpscRing<Routed> to_engine;
  SpscRing<Routed> from_gateway_a{64};
  SpscRing<Routed> from_gateway_b{64};
  SpscRing<TimerRequest> timer_requests{64};
  TimerQueue timers{64};
  std::int64_t now = 1000;
};

TEST(Sequencer, StampsEachMarketsInputsWithItsOwnCountAndTheSessionTime) {
  Rig rig;
  auto sequencer = rig.sequencer();
  ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(1, 11)));
  ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(2, 12)));
  ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(1, 13)));
  EXPECT_GT(sequencer.poll(), 0U);

  const std::vector<Routed> delivered = rig.delivered();
  ASSERT_EQ(delivered.size(), 3U);
  EXPECT_EQ(delivered[0].input.input_seq, 1U);
  EXPECT_EQ(delivered[1].input.input_seq, 50U) << "market 2 was recovered at input 50";
  EXPECT_EQ(delivered[2].input.input_seq, 2U);
  for (const Routed& record : delivered) {
    EXPECT_EQ(record.input.timestamp, 1000);
  }
  EXPECT_EQ(sequencer.next_input_seq(1), 3U);
  EXPECT_EQ(sequencer.next_input_seq(2), 51U);
  EXPECT_EQ(sequencer.next_input_seq(9), 0U);
  EXPECT_EQ(sequencer.poll(), 0U) << "nothing left to do";
  EXPECT_TRUE(sequencer.settled());
}

TEST(Sequencer, AnInputReachesItsMarketOnlyAfterItsBatchIsInTheJournal) {
  Rig rig;
  auto sequencer = rig.sequencer();
  for (std::uint64_t i = 1; i <= 40; ++i) {
    ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(1, i)));
  }
  sequencer.poll();
  // Whatever has been delivered is durable, and it is everything.
  EXPECT_EQ(rig.journal->last_durable(), 40U);
  EXPECT_EQ(rig.journal->pending(), 0U);
  EXPECT_EQ(rig.delivered().size(), 40U);
  EXPECT_EQ(sequencer.commits(), 1U) << "one commit for all that had arrived: a group commit";
}

TEST(Sequencer, ABatchIsClosedWhenItIsFullEvenWhileInputsKeepComing) {
  Rig rig(16384);
  SpscRing<Routed> busy(8192);
  Sequencer sequencer(*rig.journal, {{.market_id = 1, .to_engine = &rig.to_engine}}, {&busy}, {},
                      rig.timers, [&rig] { return rig.now; });
  for (std::uint64_t i = 1; i <= 5000; ++i) {
    ASSERT_TRUE(busy.try_push(Rig::order(1, i)));
  }
  sequencer.poll();
  EXPECT_EQ(rig.journal->last_durable(), Journal::kMaxBatch);
  sequencer.poll();
  EXPECT_EQ(rig.journal->last_durable(), 5000U);
  EXPECT_EQ(sequencer.commits(), 2U);
  const std::vector<Routed> delivered = rig.delivered();
  ASSERT_EQ(delivered.size(), 5000U);
  for (std::uint64_t i = 0; i < delivered.size(); ++i) {
    ASSERT_EQ(delivered[i].input.input_seq, i + 1);
    ASSERT_EQ(delivered[i].input.client_order_id, i + 1);
  }
}

TEST(Sequencer, TakesFromEveryGatewayInTurn) {
  Rig rig;
  auto sequencer = rig.sequencer();
  for (std::uint64_t i = 1; i <= 3; ++i) {
    ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(1, 100 + i)));
    ASSERT_TRUE(rig.from_gateway_b.try_push(Rig::order(1, 200 + i)));
  }
  sequencer.poll();
  std::vector<std::uint64_t> order;
  for (const Routed& record : rig.delivered()) {
    order.push_back(record.input.client_order_id);
  }
  EXPECT_THAT(order, ElementsAre(101, 201, 102, 202, 103, 203));
}

TEST(Sequencer, ATimerComesDueAsAJournaledInputOfItsMarket) {
  Rig rig;
  auto sequencer = rig.sequencer();
  ASSERT_TRUE(rig.timer_requests.try_push({.due = 5000, .timer_id = 7, .market_id = 2}));
  ASSERT_TRUE(rig.timer_requests.try_push({.due = 3000, .timer_id = 8, .market_id = 1}));
  sequencer.poll();
  EXPECT_TRUE(rig.delivered().empty()) << "neither is due at 1000";
  EXPECT_EQ(rig.timers.size(), 2U);

  rig.now = 3000;
  sequencer.poll();
  std::vector<Routed> delivered = rig.delivered();
  ASSERT_EQ(delivered.size(), 1U);
  EXPECT_EQ(delivered[0].market_id, 1);
  EXPECT_EQ(delivered[0].input.kind, InputKind::timer);
  EXPECT_EQ(delivered[0].input.client_order_id, 8U);
  EXPECT_EQ(delivered[0].input.input_seq, 1U);
  EXPECT_EQ(delivered[0].input.timestamp, 3000);

  rig.now = 9000;
  sequencer.poll();
  delivered = rig.delivered();
  ASSERT_EQ(delivered.size(), 1U);
  EXPECT_EQ(delivered[0].market_id, 2);
  EXPECT_EQ(delivered[0].input.client_order_id, 7U);
  EXPECT_EQ(delivered[0].input.input_seq, 50U);
  EXPECT_EQ(rig.journal->last_durable(), 2U) << "timers are journaled like orders";
}

TEST(Sequencer, AnInputForAMarketThisEngineDoesNotOwnIsDroppedAndCounted) {
  Rig rig;
  auto sequencer = rig.sequencer();
  ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(9, 1)));
  ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(1, 2)));
  sequencer.poll();
  EXPECT_EQ(sequencer.misrouted(), 1U);
  EXPECT_EQ(rig.delivered().size(), 1U);
  EXPECT_EQ(rig.journal->last_durable(), 1U);
}

TEST(Sequencer, HoldsWhatAFullEngineRingCannotTakeAndDeliversItInOrderLater) {
  Rig rig(4);
  auto sequencer = rig.sequencer();
  for (std::uint64_t i = 1; i <= 10; ++i) {
    ASSERT_TRUE(rig.from_gateway_a.try_push(Rig::order(1, i)));
  }
  sequencer.poll();
  EXPECT_EQ(rig.journal->last_durable(), 10U);
  EXPECT_FALSE(sequencer.settled());
  std::vector<std::uint64_t> order;
  for (int turn = 0; turn < 10 && order.size() < 10; ++turn) {
    for (const Routed& record : rig.delivered()) {
      order.push_back(record.input.input_seq);
    }
    sequencer.poll();
  }
  EXPECT_THAT(order, ElementsAre(1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
  EXPECT_TRUE(sequencer.settled());
}

}  // namespace
}  // namespace dse::engine
