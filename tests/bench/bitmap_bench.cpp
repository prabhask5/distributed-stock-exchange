// dse-bench-bitmap: each word-scan kernel this processor has (§ Matching engine), and
// the occupancy bitmap that uses the chosen one, on a ladder's worth of
// levels. Informative: nothing in budgets.toml depends on it.

#include <benchmark/benchmark.h>

#include <random>
#include <vector>

#include "dse/engine/bitmap.hpp"

namespace dse::engine {
namespace {

// 64 summary words: a ladder of 262,144 levels with a single order at its far end.
void scan_summary(benchmark::State& state, const ScanKernel& kernel) {
  std::vector<std::uint64_t> words(64, 0);
  words.back() = 1;
  while (state.KeepRunning()) {
    benchmark::DoNotOptimize(words.data());
    benchmark::DoNotOptimize(kernel.first_nonzero(words.data(), 0, words.size()));
    benchmark::DoNotOptimize(kernel.last_nonzero(words.data() + 1, 0, words.size() - 1));
  }
}

// The next occupied level from a random level of a 4,096-level ladder in
// which one level in `state.range(0)` is occupied.
void next_level(benchmark::State& state) {
  constexpr std::size_t kLevels = 4096;
  OccupancyBitmap bitmap(kLevels);
  std::mt19937_64 random(1);
  for (std::size_t level = 0; level < kLevels; ++level) {
    if (random() % static_cast<std::uint64_t>(state.range(0)) == 0) {
      bitmap.set(level);
    }
  }
  std::size_t from = 0;
  while (state.KeepRunning()) {
    from = (from * 2654435761U + 1) % kLevels;
    benchmark::DoNotOptimize(bitmap.next_at_or_above(from));
    benchmark::DoNotOptimize(bitmap.prev_at_or_below(from));
  }
}
BENCHMARK(next_level)->Arg(1)->Arg(16)->Arg(1024);

}  // namespace
}  // namespace dse::engine

int main(int argc, char** argv) {
  for (const dse::engine::ScanKernel& kernel : dse::engine::scan_kernels()) {
    benchmark::RegisterBenchmark(
        "scan_summary/" + std::string(kernel.name),
        [&kernel](benchmark::State& state) { dse::engine::scan_summary(state, kernel); });
  }
  benchmark::Initialize(&argc, argv);
  benchmark::RunSpecifiedBenchmarks();
  return 0;
}
