#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "markets.hpp"

// What the rule tables cannot say in their own words: the limits of the
// engine's fixed memory, and how its ids are made.

namespace dse::engine::test {
namespace {

using ::testing::ElementsAre;

Input read(const std::string& line) {
  std::string error;
  const auto input = parse_input(line, error);
  EXPECT_TRUE(input.has_value()) << error;
  Input made = input.value_or(Input{});
  // In the continuous trading of the default schedule's first day.
  made.timestamp = 3600 * kNanosecondsPerSecond;
  return made;
}

TEST(Market, AnOrderWhenThePoolIsFullIsRefusedAsExchangeBusyAndRoomComesBack) {
  Recorder recorder;
  Market<Recorder> market({.market_id = kMarketId, .max_orders = 2}, kInstruments, recorder);
  market.process(read("new 1 1 buy 10 ACME @9.99"));
  market.process(read("new 1 2 buy 10 ACME @9.98"));
  EXPECT_EQ(market.open_orders(), 2U);

  recorder.outputs.clear();
  market.process(read("new 1 3 buy 10 ACME @9.97"));
  EXPECT_THAT(Pair::lines(recorder.outputs),
              ElementsAre("rejected cl=3 buy 10 ACME @9.97 reason=exchange_busy"));

  market.process(read("cancel 1 4 1 ACME"));
  recorder.outputs.clear();
  market.process(read("new 1 5 buy 10 ACME @9.97"));
  EXPECT_THAT(Pair::lines(recorder.outputs),
              ElementsAre("accepted cl=5 order=3 buy 10 ACME @9.97 leaves=10 open",
                          "level ACME bid 9.97 10 1"));
  EXPECT_TRUE(market.check_invariants());
}

TEST(Market, AnOrderThatOnlyPassesThroughNeedsRoomToo) {
  Recorder recorder;
  Market<Recorder> market({.market_id = kMarketId, .max_orders = 1}, kInstruments, recorder);
  market.process(read("new 1 1 sell 10 ACME @10.00"));
  recorder.outputs.clear();
  market.process(read("new 2 2 buy 10 ACME market"));
  EXPECT_THAT(Pair::lines(recorder.outputs),
              ElementsAre("rejected cl=2 buy 10 ACME market reason=exchange_busy"));
}

TEST(Market, OrderIdsCarryTheMarketAndCountFromOneWhileReportsAndTradesCountOnTheirOwn) {
  Recorder recorder;
  Market<Recorder> market({.market_id = 7, .max_orders = 16}, kInstruments, recorder);
  market.process(read("new 1 1 sell 10 ACME @10.00"));
  market.process(read("new 2 2 buy 10 ACME @10.00"));

  std::vector<std::uint64_t> order_ids;
  std::vector<std::uint64_t> exec_ids;
  std::vector<std::uint64_t> trade_ids;
  for (const Output& output : recorder.outputs) {
    if (const Report* const report = std::get_if<Report>(&output)) {
      exec_ids.push_back(report->exec_id);
      if (report->exec_type == ExecType::order_accepted) {
        order_ids.push_back(report->order_id);
      }
    } else if (const Trade* const trade = std::get_if<Trade>(&output)) {
      trade_ids.push_back(trade->trade_id);
    }
  }
  EXPECT_THAT(order_ids, ElementsAre((7ULL << 48U) | 1U, (7ULL << 48U) | 2U));
  EXPECT_THAT(exec_ids, ElementsAre(1, 2, 3, 4));
  EXPECT_THAT(trade_ids, ElementsAre(1));
}

TEST(Market, ALadderOfAnyWindowSizeGivesTheSameAnswers) {
  // The same stream through windows that put most prices inside and most outside.
  std::vector<std::string> small_window;
  std::vector<std::string> large_window;
  for (const std::size_t levels : {std::size_t{4096}, std::size_t{65536}}) {
    Recorder recorder;
    Market<Recorder> market({.market_id = kMarketId, .max_orders = 64, .ladder_levels = levels},
                            kInstruments, recorder);
    for (const char* const line : {"new 1 1 buy 10 ACME @0.50", "new 2 2 buy 10 ACME @35.00",
                                   "new 3 3 sell 10 ACME @80.00", "new 4 4 sell 10 ACME @10.00",
                                   "new 5 5 sell 30 ACME @0.50", "new 6 6 buy 30 ACME market"}) {
      market.process(read(line));
      ASSERT_TRUE(market.check_invariants());
    }
    (levels == 4096 ? small_window : large_window) = Pair::lines(recorder.outputs);
  }
  EXPECT_EQ(small_window, large_window);
  EXPECT_FALSE(small_window.empty());
}

}  // namespace
}  // namespace dse::engine::test
