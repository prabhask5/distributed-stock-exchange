#include <gtest/gtest.h>

#include <random>
#include <set>
#include <vector>

#include "dse/engine/bitmap.hpp"

namespace dse::engine {
namespace {

constexpr std::size_t npos = ScanKernel::npos;

TEST(ScanKernels, TheScalarKernelIsAlwaysThereAndTheWidestIsChosen) {
  const auto kernels = scan_kernels();
  ASSERT_FALSE(kernels.empty());
  EXPECT_EQ(kernels.front().name, "scalar");
  EXPECT_EQ(scan_kernel().name, kernels.back().name);
#if defined(__aarch64__)
  EXPECT_EQ(scan_kernel().name, "neon");
#elif defined(__x86_64__)
  // Every x86-64 processor has SSE2.
  EXPECT_NE(scan_kernel().name, "scalar");
#endif
}

// Every kernel this processor can run, against the obvious loop: every range
// of sparse and dense arrays, so that each position in a vector and each
// leftover tail is the answer at some point.
TEST(ScanKernels, EveryKernelFindsTheSameWordsAsTheObviousLoop) {
  std::mt19937_64 random(1);
  for (const ScanKernel& kernel : scan_kernels()) {
    SCOPED_TRACE(kernel.name);
    for (int round = 0; round < 200; ++round) {
      const std::size_t size = random() % 40;
      std::vector<std::uint64_t> words(size + 1, 0);
      const std::uint64_t density = 1 + (random() % 8);
      for (std::size_t i = 0; i < size; ++i) {
        words[i] = random() % density == 0 ? (random() | 1U) << (random() % 64) : 0;
      }
      for (std::size_t begin = 0; begin <= size; ++begin) {
        for (std::size_t end = begin; end <= size; ++end) {
          std::size_t first = npos;
          std::size_t last = npos;
          for (std::size_t i = begin; i < end; ++i) {
            if (words[i] != 0) {
              first = first == npos ? i : first;
              last = i;
            }
          }
          ASSERT_EQ(kernel.first_nonzero(words.data(), begin, end), first)
              << "[" << begin << ", " << end << ") of " << size;
          ASSERT_EQ(kernel.last_nonzero(words.data(), begin, end), last)
              << "[" << begin << ", " << end << ") of " << size;
        }
      }
    }
  }
}

TEST(OccupancyBitmap, ItsSizeIsRoundedUpToWholeSummaryWords) {
  EXPECT_EQ(OccupancyBitmap(1).size(), 4096U);
  EXPECT_EQ(OccupancyBitmap(4096).size(), 4096U);
  EXPECT_EQ(OccupancyBitmap(4097).size(), 8192U);
}

TEST(OccupancyBitmap, AnEmptyBitmapHasNoNeighbours) {
  const OccupancyBitmap bitmap(8192);
  EXPECT_EQ(bitmap.next_at_or_above(0), OccupancyBitmap::npos);
  EXPECT_EQ(bitmap.prev_at_or_below(8191), OccupancyBitmap::npos);
  EXPECT_EQ(bitmap.next_at_or_above(8192), OccupancyBitmap::npos);
  EXPECT_TRUE(bitmap.consistent());
}

// Against a std::set of the same bits, through many sets and clears, at
// densities from a single bit to nearly full.
TEST(OccupancyBitmap, FindsTheSameNeighboursAsASetOfBits) {
  std::mt19937_64 random(2);
  // Three summary words, so that a search crosses from one to another.
  constexpr std::size_t kBits = std::size_t{3} * 4096;
  for (const std::size_t population : {1U, 3U, 40U, 2000U, 12000U}) {
    SCOPED_TRACE(population);
    OccupancyBitmap bitmap(kBits);
    std::set<std::size_t> bits;
    for (int step = 0; step < 6000; ++step) {
      const std::size_t bit = random() % kBits;
      if (bits.size() < population && random() % 3 != 0) {
        bitmap.set(bit);
        bits.insert(bit);
      } else {
        const std::size_t victim =
            bits.empty() ? bit : *bits.lower_bound(bit % (*bits.rbegin() + 1));
        bitmap.clear(victim);
        bits.erase(victim);
      }
      const std::size_t from = step % 7 == 0 ? (random() % 2) * (kBits - 1) : random() % kBits;
      const auto above = bits.lower_bound(from);
      ASSERT_EQ(bitmap.next_at_or_above(from),
                above == bits.end() ? OccupancyBitmap::npos : *above);
      const auto below = bits.upper_bound(from);
      ASSERT_EQ(bitmap.prev_at_or_below(from),
                below == bits.begin() ? OccupancyBitmap::npos : *std::prev(below));
      ASSERT_EQ(bitmap.test(bit), bits.contains(bit));
    }
    EXPECT_TRUE(bitmap.consistent());
  }
}

}  // namespace
}  // namespace dse::engine
