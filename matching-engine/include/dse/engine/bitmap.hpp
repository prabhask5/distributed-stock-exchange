#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace dse::engine {

/// Finds the first, or the last, word that is not zero in `words[begin, end)`;
/// `end`, or `begin - 1` as an unsigned value wrapped to `npos`, when all are zero.
struct ScanKernel {
  static constexpr std::size_t npos = ~std::size_t{0};

  std::string_view name;
  /// The index of the first non-zero word at or after `begin`, or `npos`.
  std::size_t (*first_nonzero)(const std::uint64_t* words, std::size_t begin, std::size_t end);
  /// The index of the last non-zero word before `end` and not before `begin`, or `npos`.
  std::size_t (*last_nonzero)(const std::uint64_t* words, std::size_t begin, std::size_t end);
};

/// Every kernel this processor can run: `scalar` always, then `avx2` on an
/// x86-64 processor that has it, or `neon` on arm64. Tests and benchmarks run
/// each of them.
[[nodiscard]] std::span<const ScanKernel> scan_kernels() noexcept;

/// The fastest kernel this processor can run, chosen once at start.
[[nodiscard]] const ScanKernel& scan_kernel() noexcept;

/// One bit per price level of a ladder (§ Matching engine), with a summary bit per
/// 64 levels, so that the next occupied level is found by looking at the
/// level's own word and then scanning the summary instead of the levels.
class OccupancyBitmap {
 public:
  static constexpr std::size_t npos = ScanKernel::npos;

  /// `bits` is rounded up to a multiple of 4,096 so that the summary is whole words.
  explicit OccupancyBitmap(std::size_t bits)
      : bits_((bits + 4095) / 4096 * 4096), words_(bits_ / 64, 0), summary_(bits_ / 4096, 0) {}

  [[nodiscard]] std::size_t size() const noexcept { return bits_; }

  void set(std::size_t bit) noexcept {
    words_[bit >> 6U] |= std::uint64_t{1} << (bit & 63U);
    summary_[bit >> 12U] |= std::uint64_t{1} << ((bit >> 6U) & 63U);
  }

  void clear(std::size_t bit) noexcept {
    std::uint64_t& word = words_[bit >> 6U];
    word &= ~(std::uint64_t{1} << (bit & 63U));
    if (word == 0) {
      summary_[bit >> 12U] &= ~(std::uint64_t{1} << ((bit >> 6U) & 63U));
    }
  }

  [[nodiscard]] bool test(std::size_t bit) const noexcept {
    return (words_[bit >> 6U] >> (bit & 63U) & 1U) != 0;
  }

  /// The lowest set bit at or above `from`, or `npos`. `from` may be `size()`.
  [[nodiscard]] std::size_t next_at_or_above(std::size_t from) const noexcept {
    if (from >= bits_) {
      return npos;
    }
    std::size_t word = from >> 6U;
    if (const std::uint64_t rest = words_[word] >> (from & 63U); rest != 0) {
      return from + static_cast<std::size_t>(std::countr_zero(rest));
    }
    // The other words of this summary word, then the summary words after it.
    std::size_t group = word >> 6U;
    const std::uint64_t later = (word & 63U) == 63U ? 0 : summary_[group] >> ((word & 63U) + 1);
    if (later != 0) {
      word += 1 + static_cast<std::size_t>(std::countr_zero(later));
    } else {
      group = kernel_->first_nonzero(summary_.data(), group + 1, summary_.size());
      if (group == npos) {
        return npos;
      }
      word = (group << 6U) + static_cast<std::size_t>(std::countr_zero(summary_[group]));
    }
    return (word << 6U) + static_cast<std::size_t>(std::countr_zero(words_[word]));
  }

  /// The highest set bit at or below `from`, or `npos`.
  [[nodiscard]] std::size_t prev_at_or_below(std::size_t from) const noexcept {
    if (from >= bits_) {
      from = bits_ - 1;
    }
    std::size_t word = from >> 6U;
    if (const std::uint64_t rest = words_[word] << (63U - (from & 63U)); rest != 0) {
      return from - static_cast<std::size_t>(std::countl_zero(rest));
    }
    std::size_t group = word >> 6U;
    const std::uint64_t earlier = (word & 63U) == 0 ? 0 : summary_[group] << (64U - (word & 63U));
    if (earlier != 0) {
      word -= 1 + static_cast<std::size_t>(std::countl_zero(earlier));
    } else {
      group = kernel_->last_nonzero(summary_.data(), 0, group);
      if (group == npos) {
        return npos;
      }
      word = (group << 6U) + 63U - static_cast<std::size_t>(std::countl_zero(summary_[group]));
    }
    return (word << 6U) + 63U - static_cast<std::size_t>(std::countl_zero(words_[word]));
  }

  /// Whether the summary agrees with the bits; for the invariant checks.
  [[nodiscard]] bool consistent() const noexcept {
    for (std::size_t word = 0; word < words_.size(); ++word) {
      const bool summarized = (summary_[word >> 6U] >> (word & 63U) & 1U) != 0;
      if (summarized != (words_[word] != 0)) {
        return false;
      }
    }
    return true;
  }

 private:
  std::size_t bits_;
  std::vector<std::uint64_t> words_;
  std::vector<std::uint64_t> summary_;
  const ScanKernel* kernel_ = &scan_kernel();
};

}  // namespace dse::engine
