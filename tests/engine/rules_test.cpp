#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <toml++/toml.hpp>

#include "markets.hpp"

// § Market rules as a table: tests/engine/rules/*.toml. Each case sets a book up,
// gives it one or more inputs, and says exactly what those must put out. The
// engine and the reference model each have to match the table, so the table,
// not either of them, is what says how the exchange behaves.
//
//   [[case]]
//   name  = "what the rule is, as a sentence"
//   setup = ["new 1 1 sell 100 ACME @10.02"]   # inputs whose outputs are not checked
//   when  = ["new 2 2 buy 100 ACME @10.02"]    # the inputs under test
//   then  = ["accepted cl=2 …", "trade …"]     # every output of `when`, in order
//
// A line `at <seconds>` moves the clock; the timers that come due on the way
// are inputs too, and what they cause is output like any other. The trading
// day is that of tests/engine/support/markets.hpp, and a case starts at 400 s,
// in continuous trading, unless it says `start = <seconds>`. `{open}` stands
// for the moment of the opening cross and `{before-open}` for the nanosecond
// before it; `max_gtc_days = <n>` shortens the life of good-till-cancel orders.
//
// The lines are those of tests/engine/support/outputs.hpp. Accounts, ids and
// order numbers are small integers; the market is ACME ($10), PENNY ($0.50)
// and BIG ($500).

namespace dse::engine::test {
namespace {

struct Case {
  std::string file;
  std::string name;
  /// When the case begins, in seconds, and how long a good-till-cancel order lasts in it.
  double start = 400;
  std::uint32_t max_gtc_days = 90;
  std::vector<std::string> setup;
  std::vector<std::string> when;
  std::vector<std::string> then;
};

std::vector<std::string> strings(const toml::table& table, std::string_view key) {
  std::vector<std::string> values;
  if (const toml::array* const array = table[key].as_array()) {
    for (const toml::node& node : *array) {
      values.push_back(node.value_or(std::string{}));
    }
  }
  return values;
}

std::vector<Case> load_cases() {
  std::vector<Case> cases;
  std::vector<std::filesystem::path> files;
  for (const auto& entry :
       std::filesystem::directory_iterator(DSE_SOURCE_DIR "/tests/engine/rules")) {
    if (entry.path().extension() == ".toml") {
      files.push_back(entry.path());
    }
  }
  std::ranges::sort(files);
  for (const std::filesystem::path& file : files) {
    const toml::table document = toml::parse_file(file.string());
    const toml::array* const listed = document["case"].as_array();
    if (listed == nullptr) {
      continue;
    }
    for (const toml::node& node : *listed) {
      const toml::table& table = *node.as_table();
      cases.push_back({.file = file.filename().string(),
                       .name = table["name"].value_or(std::string{}),
                       .start = table["start"].value_or(400.0),
                       .max_gtc_days = table["max_gtc_days"].value_or(std::uint32_t{90}),
                       .setup = strings(table, "setup"),
                       .when = strings(table, "when"),
                       .then = strings(table, "then")});
    }
  }
  return cases;
}

class Rules : public ::testing::TestWithParam<Case> {};

TEST_P(Rules, EngineAndModelDoWhatTheTableSays) {
  const Case& rule = GetParam();
  ASSERT_FALSE(rule.name.empty());
  ASSERT_FALSE(rule.when.empty()) << "a case needs `when`";

  const auto start = static_cast<std::int64_t>(rule.start * 1e9);
  Pair pair(4096, 4096, start, rule.max_gtc_days);
  // `{open}` in a line is the moment of the opening cross of the first
  // pre-open at or after the case's start, which nobody is told beforehand.
  // `{before-open}` is the nanosecond before it.
  PhaseWindow pre_open = phase_at(kTestSchedule, start);
  while (pre_open.phase != Phase::pre_open) {
    pre_open = phase_at(kTestSchedule, pre_open.end);
  }
  const std::int64_t open = opening_cross_time(pre_open, kMarketId);
  const auto with_times = [open](std::string line) {
    for (const auto& [token, time] : {std::pair{std::string("{open}"), open},
                                      std::pair{std::string("{before-open}"), open - 1}}) {
      for (auto at = line.find(token); at != std::string::npos; at = line.find(token)) {
        line.replace(at, token.size(), time_text(time));
      }
    }
    return line;
  };
  std::vector<std::string> from_engine;
  std::vector<std::string> from_model;
  const auto collect = [&](const std::string& line, bool checked) {
    ASSERT_TRUE(pair.engine.check_invariants()) << "after: " << line;
    ASSERT_TRUE(pair.view_is_the_book()) << "the market data up to: " << line;
    if (checked) {
      std::ranges::move(Pair::lines(pair.recorder.outputs), std::back_inserter(from_engine));
      std::ranges::move(Pair::lines(pair.model.outputs()), std::back_inserter(from_model));
    }
  };
  const auto give = [&](const std::string& written, bool checked) {
    const std::string line = with_times(written);
    if (line.starts_with("at ")) {
      // The clock moves on to that second; every timer due on the way comes due.
      const std::int64_t time = static_cast<std::int64_t>(std::stod(line.substr(3)) * 1e9);
      while (pair.advance(time)) {
        collect(line, checked);
      }
      return;
    }
    std::string error;
    const auto input = parse_input(line, error);
    ASSERT_TRUE(input.has_value()) << error;
    pair.process(input.value_or(Input{}));
    collect(line, checked);
  };
  for (const std::string& line : rule.setup) {
    give(line, false);
  }
  for (const std::string& line : rule.when) {
    give(line, true);
  }
  std::vector<std::string> expected;
  expected.reserve(rule.then.size());
  for (const std::string& line : rule.then) {
    expected.push_back(with_times(line));
  }
  EXPECT_THAT(from_engine, ::testing::ElementsAreArray(expected)) << "the engine";
  EXPECT_THAT(from_model, ::testing::ElementsAreArray(expected)) << "the reference model";
}

std::string case_name(const ::testing::TestParamInfo<Case>& info) {
  std::string name;
  for (const char c :
       info.param.file.substr(0, info.param.file.find('.')) + " " + info.param.name) {
    name += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';
  }
  return name;
}

INSTANTIATE_TEST_SUITE_P(Table, Rules, ::testing::ValuesIn(load_cases()), case_name);

TEST(RulesTable, EveryCaseHasAUniqueName) {
  std::vector<std::string> names;
  for (const Case& rule : load_cases()) {
    names.push_back(rule.file + ": " + rule.name);
  }
  ASSERT_GE(names.size(), 30U);
  std::ranges::sort(names);
  EXPECT_EQ(std::ranges::adjacent_find(names), names.end());
}

}  // namespace
}  // namespace dse::engine::test
