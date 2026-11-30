#pragma once

#include <array>
#include <string>
#include <vector>

#include "dse/engine/market.hpp"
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

/// The engine and the reference model side by side, fed the same inputs.
struct Pair {
  explicit Pair(std::uint32_t max_orders = 4096, std::size_t ladder_levels = 4096)
      : engine({.market_id = kMarketId, .max_orders = max_orders, .ladder_levels = ladder_levels},
               kInstruments, recorder),
        model(kMarketId, kInstruments) {}

  /// Gives the input to both, numbering it; returns what each put out for it.
  void process(Input input) {
    input.input_seq = ++inputs;
    recorder.outputs.clear();
    model.clear();
    engine.process(input);
    model.process(input);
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
  std::uint64_t inputs = 0;
};

}  // namespace dse::engine::test
