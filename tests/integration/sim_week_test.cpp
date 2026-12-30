// What § Simulator promises, measured: the simulator's bots against the real matching
// engine, in process, for a simulated week of compressed days. Six symbols of the seed's kinds
// (a penny stock, a dear one, sectors shared and not); only bots trade.
//
//   - every symbol has a two-sided book within 10 s of the open, and during at least 99 % of
//     continuous trading (while it is not paused, halted or at a band),
//   - spreads and the day's range stay within what § Simulator sets,
//   - at least one limit state in the week, across the symbols,
//   - the engine refuses almost nothing the bots send.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "sim_exchange.hpp"

namespace dse {
namespace {

using engine::Input;
using engine::InputKind;
using engine::kNanosecondsPerSecond;
using engine::Phase;
using engine::Schedule;
using engine::ScheduleKind;
using engine::Symbol;
using gateway::sim::Listing;
using gateway::sim::Price;
using gateway::sim::Shown;
using gateway::sim::Simulator;

constexpr std::int64_t kSecond = kNanosecondsPerSecond;

/// A compressed day of 34 minutes: closed 2, pre-open 1, continuous 30, closing call 1.
constexpr Schedule kDay{.kind = ScheduleKind::compressed,
                        .closed_seconds = 120,
                        .pre_open_seconds = 60,
                        .continuous_seconds = 1800,
                        .closing_call_seconds = 60,
                        .closing_cutoff_seconds = 10};
constexpr std::int64_t kCycle = 120 + 60 + 1800 + 60;
#ifdef DSE_SANITIZED
constexpr int kDays = 2;
#else
constexpr int kDays = 5;
#endif

const std::vector<test::Seeded> kSymbols{
    {"QUILO", "Industrials", 482'000, 3000},
    {"ZEPHA", "Industrials", 8'725'000, 2500},
    {"NIMBQ", "Technology", 231'800, 5000},
    {"WYNDL", "Technology", 94'400, 4500},
    {"TALLO", "Materials", 21'000, 6000},
    {"MIRRW", "Financials", 1'124'000, 2000},
};

TEST(SimulatedWeek, EverySymbolIsTwoSidedSpreadsAreNarrowAndBandsAreSometimesReached) {
  test::Harness harness(kSymbols, kDay);
  std::vector<Listing> listings;
  listings.reserve(kSymbols.size());
  for (const test::Seeded& seeded : kSymbols) {
    listings.push_back({.symbol = seeded.symbol,
                        .sector = seeded.sector,
                        .start = seeded.price,
                        .volatility = seeded.volatility,
                        .ticks = {{0, 1}, {10'000, 100}},
                        .day_seconds = kDay.continuous_seconds});
  }
  Simulator simulator(std::move(listings), {.seed = 42, .rate = 20}, harness);

  // The funds have money and shares, the small traders a little of both.
  for (std::size_t bot = 0; bot < gateway::sim::kBots; ++bot) {
    const auto who = static_cast<gateway::sim::Bot>(bot);
    const bool small = gateway::sim::is_small(who);
    simulator.has(who, small ? 20'000 : 500'000'000,
                  std::vector<std::int64_t>(kSymbols.size(), small ? 20 : 200'000));
  }

  // From the start of a day's cycle, as the engine counts them.
  const std::int64_t start = ((1'800'000'000 / kCycle) + 1) * kCycle * kSecond;
  harness.now = start;
  harness.view.seed(harness.market);
  Input wake;
  wake.kind = InputKind::timer;
  wake.client_order_id = engine::timer_id(engine::TimerKind::wake, 0, 0);
  harness.process(wake);

  struct Tally {
    std::int64_t seconds = 0;
    std::int64_t two_sided = 0;
    std::int64_t late_opens = 0;
    std::vector<double> spreads;
    /// Each spread as a share of what is allowed at its price.
    std::vector<double> allowed;
    Price high = 0;
    Price low = 0;
    std::vector<double> ranges;
    /// When it last traded, and for how many seconds nobody has while it was open.
    std::int64_t traded = 0;
    std::int64_t silent = 0;
    std::int64_t longest_silence = 0;
  };
  std::vector<Tally> tallies(kSymbols.size());

  const std::int64_t end = start + (kDays * kCycle * kSecond);
  std::int64_t continuous_since = -1;
  std::int64_t last_second = start;
  constexpr std::size_t kOffered = 1;
  bool offered = false;
  for (std::int64_t now = start; now < end; now += kSecond / 10) {
    harness.advance(now);
    harness.tell(simulator);
    for (std::size_t index = 0; index < kSymbols.size(); ++index) {
      simulator.state(index, harness.shown(index));
    }
    simulator.tick(now);
    harness.tell(simulator);

    const bool continuous = harness.view.phase() == Phase::continuous;
    if (continuous && continuous_since < 0) {
      continuous_since = now;
    }
    // On the last day somebody offers to buy one of the companies, for a third more than it trades
    // at: that is what takes a price to its band.
    if (!offered && continuous && now > start + ((kDays - 1) * kCycle * kSecond) &&
        now > continuous_since + (kDay.continuous_seconds * kSecond / 2)) {
      offered = true;
      simulator.news(
          {.effects = {{.symbol = kOffered, .shift = 0.33}}, .mood = 0.1, .takeover = true});
    }
    if (!continuous && continuous_since >= 0) {
      // The day's continuous trading is over: its range, for each symbol.
      for (Tally& tally : tallies) {
        if (tally.low > 0) {
          tally.ranges.push_back(
              (static_cast<double>(tally.high) / static_cast<double>(tally.low)) - 1);
        }
        tally.high = 0;
        tally.low = 0;
      }
      continuous_since = -1;
    }
    if (now - last_second < kSecond) {
      continue;
    }
    last_second = now;
    for (std::size_t index = 0; index < kSymbols.size(); ++index) {
      Tally& tally = tallies[index];
      const Shown shown = harness.shown(index);
      if (!continuous || shown.phase != gateway::sim::Phase::continuous || shown.limit_state) {
        continue;
      }
      if (shown.last > 0) {
        tally.high = std::max(tally.high, shown.last);
        tally.low = tally.low == 0 ? shown.last : std::min(tally.low, shown.last);
      }
      const bool two_sided = shown.best_bid > 0 && shown.best_ask > 0;
      const std::int64_t into = now - continuous_since;
      if (into >= 10 * kSecond && into < 11 * kSecond && !two_sided) {
        ++tally.late_opens;
      }
      if (into < 10 * kSecond) {
        continue;
      }
      ++tally.seconds;
      // Seconds in which nobody traded though the symbol was open; a pause is not of them.
      const std::int64_t traded = harness.sink.last_trade[Symbol(kSymbols.at(index).symbol).key];
      tally.silent = traded > tally.traded ? 0 : tally.silent + 1;
      tally.traded = traded;
      tally.longest_silence = std::max(tally.longest_silence, tally.silent);
      if (two_sided) {
        ++tally.two_sided;
        const double mid = static_cast<double>(shown.best_bid + shown.best_ask) / 2;
        const auto spread = static_cast<double>(shown.best_ask - shown.best_bid);
        tally.spreads.push_back(spread / mid);
        // Against what § Simulator allows at this price: 1 % of it, or three ticks.
        const double tick = mid < 10'000 ? 1 : 100;
        tally.allowed.push_back(spread / std::max(0.01 * mid, 3 * tick));
      }
    }
  }

  const std::int64_t limit_states = harness.sink.limit_states;
  for (std::size_t index = 0; index < kSymbols.size(); ++index) {
    Tally& tally = tallies[index];
    SCOPED_TRACE(kSymbols.at(index).symbol);
    ASSERT_GT(tally.seconds, 0);
    EXPECT_EQ(tally.late_opens, 0) << "two-sided within 10 s of the open";
    EXPECT_GE(static_cast<double>(tally.two_sided) / static_cast<double>(tally.seconds), 0.99);
    std::ranges::sort(tally.spreads);
    const double median = tally.spreads.at(tally.spreads.size() / 2);
    const double worst = tally.spreads.at(tally.spreads.size() * 99 / 100);
    // The ranges of § Simulator: a median spread under 1 % of the price or three ticks, whichever
    // is wider (a cent is half a percent of a $2 stock), and the 99th percentile under 5 %.
    std::ranges::sort(tally.allowed);
    EXPECT_LE(tally.allowed.at(tally.allowed.size() / 2), 1.0) << "median spread " << median;
    EXPECT_LT(worst, 0.05) << "99th percentile of the spread";
    // A day's range between 0.2 % and 25 %: the market moves, and not without bound.
    for (const double range : tally.ranges) {
      EXPECT_GT(range, 0.002);
      // But for the company that somebody offered a third more for.
      EXPECT_LT(range, index == kOffered ? 0.5 : 0.25);
    }
    RecordProperty(
        std::string(kSymbols.at(index).symbol) + ".two_sided",
        std::to_string(static_cast<double>(tally.two_sided) / static_cast<double>(tally.seconds)));
    RecordProperty(std::string(kSymbols.at(index).symbol) + ".median_spread",
                   std::to_string(median));
    // A symbol is not quoted and untraded, at a fifth of the usual pace too.
    EXPECT_LT(tally.longest_silence, 60) << "seconds without a trade";
    RecordProperty(std::string(kSymbols.at(index).symbol) + ".quiet",
                   std::to_string(tally.longest_silence));
  }
  EXPECT_GE(limit_states, 1) << "at least one limit state in the week";
  EXPECT_LT(static_cast<double>(harness.refused), 0.02 * static_cast<double>(harness.sent))
      << harness.refused << " of " << harness.sent << " refused";
  RecordProperty("limit_states", std::to_string(limit_states));
  RecordProperty("messages", std::to_string(harness.sent));
}

}  // namespace
}  // namespace dse
