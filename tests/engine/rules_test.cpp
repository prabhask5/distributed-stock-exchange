#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <toml++/toml.hpp>

#include "markets.hpp"

// Spec 05 as a table: tests/engine/rules/*.toml. Each case sets a book up,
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
// The lines are those of tests/engine/support/outputs.hpp. Accounts, ids and
// order numbers are small integers; the market is ACME ($10), PENNY ($0.50)
// and BIG ($500).

namespace dse::engine::test {
namespace {

struct Case {
  std::string file;
  std::string name;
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

  Pair pair;
  std::vector<std::string> from_engine;
  std::vector<std::string> from_model;
  const auto give = [&](const std::string& line, bool checked) {
    std::string error;
    const auto input = parse_input(line, error);
    ASSERT_TRUE(input.has_value()) << error;
    pair.process(input.value_or(Input{}));
    ASSERT_TRUE(pair.engine.check_invariants()) << "after: " << line;
    if (checked) {
      std::ranges::move(Pair::lines(pair.recorder.outputs), std::back_inserter(from_engine));
      std::ranges::move(Pair::lines(pair.model.outputs()), std::back_inserter(from_model));
    }
  };
  for (const std::string& line : rule.setup) {
    give(line, false);
  }
  for (const std::string& line : rule.when) {
    give(line, true);
  }
  EXPECT_THAT(from_engine, ::testing::ElementsAreArray(rule.then)) << "the engine";
  EXPECT_THAT(from_model, ::testing::ElementsAreArray(rule.then)) << "the reference model";
}

std::string case_name(const ::testing::TestParamInfo<Case>& info) {
  std::string name;
  for (const char c :
       info.param.file.substr(0, info.param.file.find('.')) + " " + info.param.name) {
    name += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';
  }
  return name;
}

INSTANTIATE_TEST_SUITE_P(Spec05, Rules, ::testing::ValuesIn(load_cases()), case_name);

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
