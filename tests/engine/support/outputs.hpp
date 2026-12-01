#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "dse/engine/types.hpp"

/// What the engine tests share: one type for any output of a market, a sink
/// that records them, and a small text form of inputs and outputs in which
/// the rule tables (tests/engine/rules) and saved failing cases are written.
namespace dse::engine::test {

using Output = std::variant<Report, Trade, LevelUpdate, Statistics, PhaseUpdate, Indicative,
                            TimerRequest, HaltUpdate>;

/// A `Market` sink that keeps everything in the order it was emitted.
struct Recorder {
  std::vector<Output> outputs;

  void report(const Report& report) { outputs.emplace_back(report); }
  void trade(const Trade& trade) { outputs.emplace_back(trade); }
  void level(const LevelUpdate& level) { outputs.emplace_back(level); }
  void statistics(const Statistics& statistics) { outputs.emplace_back(statistics); }
  void phase(const PhaseUpdate& phase) { outputs.emplace_back(phase); }
  void indicative(const Indicative& indicative) { outputs.emplace_back(indicative); }
  void halt(const HaltUpdate& halt) { outputs.emplace_back(halt); }
  /// A market's timer requests are outputs like any other to a test: it
  /// compares them, and it plays the sequencer that makes them come due.
  void timer(const TimerRequest& request) { outputs.emplace_back(request); }
};

/// One line per output, every field that is not at its default:
///
///   accepted cl=3 order=1 buy 100 ACME @10.02 leaves=100
///   trade cl=1 order=1 sell 100 ACME @10.01 leaves=0 cum=100 filled 100@10.01 trade=1
///   trade cl=3 order=2 buy 100 ACME @10.02 leaves=0 cum=100 filled 100@10.01 trade=1 aggressor
///   print ACME 100@10.01 buy trade=1
///   level ACME ask 10.01 0 0
///   statistics ACME open=10.01 high=10.01 low=10.01 last=10.01 volume=100 bands=9.50..10.50
///   phase * pre_open until=30
///   indicative ACME 10.02 matched=300 imbalance=100 buy
///   halt ACME limit_state_pause until=402.5
///   timer phase_end at=30
///   timer reopen ACME at=402.5
///
/// Times are seconds, with a fraction when there is one. A trade made by a
/// cross says which (`opening`, `closing`, `reopening`); statistics show the
/// previous close when it is not the instrument's reference price, the
/// bands' reference price (`ref=`) when it is not the previous close, and
/// `limit` in limit state. A symbol's timer names the symbol.
/// Order ids are shown without the market's high bits.
[[nodiscard]] std::string to_text(const Output& output);

/// One input per line:
///
///   new <account> <id> buy|sell <quantity> <symbol> <how> [day|gtc|ioc|fok|gtd|ato|atc] [aon]
///       [stp=newest|oldest|both|decrement] [gw=<gateway>]
///     where <how> is  @<price> | market | stop <stop price> | stop <stop price> @<price>
///   cancel <account> <id> <id of the order> <symbol> [order=<order id>] [gw=<gateway>]
///   replace <account> <id> <id of the order> <symbol> <quantity> [@<price>] [stop <stop price>]
///       [order=<order id>] [gw=<gateway>]
///   masscancel <account> <id> [<symbol>] [gw=<gateway>]
///   timer <market's 0> <timer id>
///   admin halt|resume <symbol>
///   admin halt_market|resume_market|end_day
///   admin band <symbol> <hundredths of a percent>
///   admin cancel_account <account>
///
/// Prices are dollars. Nothing when the line is not understood; `error` then says why.
[[nodiscard]] std::optional<Input> parse_input(std::string_view line, std::string& error);

/// The same input as a line `parse_input` reads back.
[[nodiscard]] std::string to_text(const Input& input);

/// A price as dollars with at least two decimals: 100200 is `10.02`, 1 is `0.0001`.
[[nodiscard]] std::string price_text(Price price);

/// A time as seconds: 30000000000 is `30`, 1500000000 is `1.5`.
[[nodiscard]] std::string time_text(std::int64_t time);

}  // namespace dse::engine::test
