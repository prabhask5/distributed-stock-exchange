#pragma once

#include <array>
#include <string>
#include <vector>

#include "dse/engine/market.hpp"
#include "dse/engine/sequencer.hpp"
#include "model.hpp"
#include "outputs.hpp"

namespace dse::engine::test {

inline constexpr std::uint16_t kMarketId = 1;

/// The instruments of the engine tests: a stock around $10, one under $1
/// (the finer tick), and one around $500, far from the first two.
inline constexpr std::array<Instrument, 3> kInstruments{
    make_instrument("ACME", 100'000),
    make_instrument("PENNY", 5'000),
    make_instrument("BIG", 5'000'000),
};

/// The trading day of the engine tests, five minutes long. The day the tests
/// are in starts at 300 s: closed until 330, pre-open until 390 (the opening
/// cross a little before), continuous until 570, closing call until 600 with
/// the at-the-close cutoff at 590.
inline constexpr Schedule kTestSchedule{.kind = ScheduleKind::compressed,
                                        .closed_seconds = 30,
                                        .pre_open_seconds = 60,
                                        .continuous_seconds = 180,
                                        .closing_call_seconds = 30,
                                        .closing_cutoff_seconds = 10};

/// A moment of continuous trading on that day: where a test starts unless it says otherwise.
inline constexpr std::int64_t kTestStart = 400 * kNanosecondsPerSecond;

/// The engine and the reference model side by side, fed the same inputs, with
/// the test in the sequencer's place: it holds the clock, keeps the timers
/// the markets ask for, and gives them back as inputs when their time comes.
struct Pair {
  explicit Pair(std::uint32_t max_orders = 4096, std::size_t ladder_levels = 4096,
                std::int64_t start = kTestStart, std::uint32_t max_gtc_days = 90)
      : engine({.market_id = kMarketId,
                .max_orders = max_orders,
                .ladder_levels = ladder_levels,
                .schedule = kTestSchedule,
                .max_gtc_days = max_gtc_days},
               kInstruments, recorder),
        model(kMarketId, kInstruments, kTestSchedule, max_gtc_days),
        now(start) {
    // What the engine does for a market it has just started: one timer to wake it.
    Input wake;
    wake.kind = InputKind::timer;
    wake.client_order_id = timer_id(TimerKind::wake, 0, 0);
    process(wake);
  }

  /// Gives the input to both, numbered and stamped with the clock.
  void process(Input input) {
    input.input_seq = ++inputs;
    input.timestamp = now;
    recorder.outputs.clear();
    model.clear();
    engine.process(input);
    model.process(input);
    // The timers the model asked for; a test compares the engine's requests with them.
    for (const Output& output : model.outputs()) {
      if (const TimerRequest* const request = std::get_if<TimerRequest>(&output)) {
        if (!timers.add(*request)) {
          throw std::runtime_error("more timers than a test expects");
        }
      }
    }
  }

  /// Moves the clock towards `time`: if a timer is due by then, the clock goes
  /// to that timer and it is processed (true: look at the outputs and call
  /// again); otherwise the clock goes to `time` (false).
  [[nodiscard]] bool advance(std::int64_t time) {
    TimerRequest due;
    if (!timers.pop_due(time, due)) {
      now = std::max(now, time);
      return false;
    }
    now = std::max(now, due.due);
    last_timer = due.timer_id;
    Input input;
    input.kind = InputKind::timer;
    input.client_order_id = due.timer_id;
    process(input);
    return true;
  }

  [[nodiscard]] static std::vector<std::string> lines(const std::vector<Output>& outputs) {
    std::vector<std::string> text;
    text.reserve(outputs.size());
    for (const Output& output : outputs) {
      text.push_back(to_text(output));
    }
    return text;
  }

  Recorder recorder;
  Market<Recorder> engine;
  Model model;
  TimerQueue timers{64};
  std::int64_t now;
  std::uint64_t inputs = 0;
  /// The id of the timer `advance` last gave the markets.
  std::uint64_t last_timer = 0;
};

}  // namespace dse::engine::test
