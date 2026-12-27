#include "dse/engine/bitmap.hpp"

#include <array>

#if defined(__x86_64__)
#include <immintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#endif

// Scans of 64-bit words for the first or last one that is not zero (§ Matching engine,
// § Performance). One binary carries every variant its architecture has and picks at
// start: AVX2 tests four words per comparison, NEON two. There is no SSE2
// variant: measured on the CI runner it was slower than the plain loop.

namespace dse::engine {

namespace {

constexpr std::size_t npos = ScanKernel::npos;

std::size_t scalar_first(const std::uint64_t* words, std::size_t begin, std::size_t end) {
  for (std::size_t i = begin; i < end; ++i) {
    if (words[i] != 0) {
      return i;
    }
  }
  return npos;
}

std::size_t scalar_last(const std::uint64_t* words, std::size_t begin, std::size_t end) {
  for (std::size_t i = end; i > begin; --i) {
    if (words[i - 1] != 0) {
      return i - 1;
    }
  }
  return npos;
}

#if defined(__x86_64__)

__attribute__((target("avx2"))) unsigned avx2_nonzero_words(const std::uint64_t* words) {
  const __m256i four = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(words));
  const auto zero = static_cast<unsigned>(
      _mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpeq_epi64(four, _mm256_setzero_si256()))));
  return ~zero & 0xFU;
}

__attribute__((target("avx2"))) std::size_t avx2_first(const std::uint64_t* words,
                                                       std::size_t begin, std::size_t end) {
  std::size_t i = begin;
  for (; i + 4 <= end; i += 4) {
    if (const unsigned nonzero = avx2_nonzero_words(words + i); nonzero != 0) {
      return i + static_cast<std::size_t>(std::countr_zero(nonzero));
    }
  }
  return scalar_first(words, i, end);
}

__attribute__((target("avx2"))) std::size_t avx2_last(const std::uint64_t* words, std::size_t begin,
                                                      std::size_t end) {
  std::size_t i = end;
  for (; i >= begin + 4; i -= 4) {
    if (const unsigned nonzero = avx2_nonzero_words(words + i - 4); nonzero != 0) {
      return i - 4 + 31U - static_cast<std::size_t>(std::countl_zero(nonzero));
    }
  }
  return scalar_last(words, begin, i);
}

#elif defined(__aarch64__)

std::size_t neon_first(const std::uint64_t* words, std::size_t begin, std::size_t end) {
  std::size_t i = begin;
  for (; i + 2 <= end; i += 2) {
    const uint64x2_t nonzero = vtstq_u64(vld1q_u64(words + i), vld1q_u64(words + i));
    if (vgetq_lane_u64(nonzero, 0) != 0) {
      return i;
    }
    if (vgetq_lane_u64(nonzero, 1) != 0) {
      return i + 1;
    }
  }
  return scalar_first(words, i, end);
}

std::size_t neon_last(const std::uint64_t* words, std::size_t begin, std::size_t end) {
  std::size_t i = end;
  for (; i >= begin + 2; i -= 2) {
    const uint64x2_t nonzero = vtstq_u64(vld1q_u64(words + i - 2), vld1q_u64(words + i - 2));
    if (vgetq_lane_u64(nonzero, 1) != 0) {
      return i - 1;
    }
    if (vgetq_lane_u64(nonzero, 0) != 0) {
      return i - 2;
    }
  }
  return scalar_last(words, begin, i);
}

#endif

struct Kernels {
  std::array<ScanKernel, 2> available{};
  std::size_t count = 0;

  Kernels() {
    available.at(count++) = {"scalar", scalar_first, scalar_last};
#if defined(__x86_64__)
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx2")) {
      available.at(count++) = {"avx2", avx2_first, avx2_last};
    }
#elif defined(__aarch64__)
    available.at(count++) = {"neon", neon_first, neon_last};
#endif
  }
};

const Kernels& kernels() noexcept {
  static const Kernels detected;
  return detected;
}

}  // namespace

std::span<const ScanKernel> scan_kernels() noexcept {
  return {kernels().available.data(), kernels().count};
}

// The widest one is last.
const ScanKernel& scan_kernel() noexcept { return kernels().available.at(kernels().count - 1); }

}  // namespace dse::engine
