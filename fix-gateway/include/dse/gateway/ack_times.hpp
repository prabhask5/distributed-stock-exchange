#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace dse::gateway {

/// How long a market's engine took to acknowledge each of the last orders this gateway sent it:
/// from when the gateway sent the order to when it read the first report of it. Adding one is one
/// store, for the order path; a percentile is worked out when someone asks.
class AckTimes {
 public:
  static constexpr std::size_t kKept = 1024;
  /// What took longer is no measure of the exchange: the report was lost and asked for again.
  static constexpr std::int64_t kLongest = 10'000'000'000;

  /// One acknowledgement that took `nanoseconds`.
  void add(std::int64_t nanoseconds) noexcept {
    if (nanoseconds < 0 || nanoseconds > kLongest) {
      return;
    }
    microseconds_.at(next_) = static_cast<std::uint32_t>(nanoseconds / 1000);
    next_ = (next_ + 1) % kKept;
    kept_ = std::min(kept_ + 1, kKept);
    ++timed_;
  }

  /// All that were ever added.
  [[nodiscard]] std::uint64_t timed() const noexcept { return timed_; }

  /// Those kept, in no order in particular.
  [[nodiscard]] std::span<const std::uint32_t> kept() const noexcept {
    return std::span(microseconds_).first(kept_);
  }

 private:
  std::array<std::uint32_t, kKept> microseconds_{};
  std::size_t next_ = 0;
  std::size_t kept_ = 0;
  std::uint64_t timed_ = 0;
};

/// The least of `times` that `percent` in a hundred of them are not above; 0 of none.
/// It puts them in another order.
[[nodiscard]] inline std::uint32_t percentile(std::vector<std::uint32_t>& times,
                                              std::size_t percent) {
  if (times.empty()) {
    return 0;
  }
  const std::size_t rank = std::max<std::size_t>(1, (times.size() * percent + 99) / 100);
  const auto at = times.begin() + static_cast<std::ptrdiff_t>(rank - 1);
  std::ranges::nth_element(times, at);
  return *at;
}

}  // namespace dse::gateway
