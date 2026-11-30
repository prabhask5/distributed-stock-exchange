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

using Output = std::variant<Report, Trade, LevelUpdate, Statistics>;

/// A `Market` sink that keeps everything in the order it was emitted.
struct Recorder {
  std::vector<Output> outputs;

  void report(const Report& report) { outputs.emplace_back(report); }
  void trade(const Trade& trade) { outputs.emplace_back(trade); }
  void level(const LevelUpdate& level) { outputs.emplace_back(level); }
  void statistics(const Statistics& statistics) { outputs.emplace_back(statistics); }
};

/// One line per output, every field that is not at its default:
///
///   accepted cl=3 order=1 buy 100 ACME @10.02 leaves=100
///   trade cl=1 order=1 sell 100 ACME @10.01 leaves=0 cum=100 filled 100@10.01 trade=1
///   trade cl=3 order=2 buy 100 ACME @10.02 leaves=0 cum=100 filled 100@10.01 trade=1 aggressor
///   print ACME 100@10.01 buy trade=1
///   level ACME ask 10.01 0 0
///   statistics ACME open=10.01 high=10.01 low=10.01 last=10.01 volume=100
///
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
///
/// Prices are dollars. Nothing when the line is not understood; `error` then says why.
[[nodiscard]] std::optional<Input> parse_input(std::string_view line, std::string& error);

/// The same input as a line `parse_input` reads back.
[[nodiscard]] std::string to_text(const Input& input);

/// A price as dollars with at least two decimals: 100200 is `10.02`, 1 is `0.0001`.
[[nodiscard]] std::string price_text(Price price);

}  // namespace dse::engine::test
