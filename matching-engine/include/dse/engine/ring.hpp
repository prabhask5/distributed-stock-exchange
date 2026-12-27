#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace dse::engine {

/// The size of a cache line on the processors this runs on.
inline constexpr std::size_t kCacheLine = 64;

/// A bounded queue from one thread to one other (§ Matching engine): fixed-size records
/// in a ring allocated once, no locks, no allocation. The producer's and the
/// consumer's positions are on cache lines of their own, and each side keeps
/// its last view of the other's, so the common case touches one shared line.
///
/// `try_push` fails when the ring is full: the caller decides what that means
/// (the listener rejects the order as `exchange busy` rather than wait).
///
/// The padding the analyzer would remove is the point of the layout.
template <class T>
class SpscRing {  // NOLINT(clang-analyzer-optin.performance.Padding)
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  /// Room for at least `capacity` records (rounded up to a power of two).
  explicit SpscRing(std::size_t capacity)
      : mask_(std::bit_ceil(capacity < 2 ? std::size_t{2} : capacity) - 1), slots_(mask_ + 1) {}

  [[nodiscard]] std::size_t capacity() const noexcept { return mask_ + 1; }

  /// Producer: false when there is no room.
  [[nodiscard]] bool try_push(const T& record) noexcept {
    const std::uint64_t tail = tail_.load(std::memory_order_relaxed);
    if (tail - head_seen_ > mask_) {
      head_seen_ = head_.load(std::memory_order_acquire);
      if (tail - head_seen_ > mask_) {
        return false;
      }
    }
    slots_[tail & mask_] = record;
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  /// Consumer: false when there is nothing.
  [[nodiscard]] bool try_pop(T& record) noexcept {
    const std::uint64_t head = head_.load(std::memory_order_relaxed);
    if (head == tail_seen_) {
      tail_seen_ = tail_.load(std::memory_order_acquire);
      if (head == tail_seen_) {
        return false;
      }
    }
    record = slots_[head & mask_];
    head_.store(head + 1, std::memory_order_release);
    return true;
  }

  /// Either side: how many records are waiting, as of a moment ago.
  [[nodiscard]] std::size_t size() const noexcept {
    return static_cast<std::size_t>(tail_.load(std::memory_order_acquire) -
                                    head_.load(std::memory_order_acquire));
  }

 private:
  std::size_t mask_;
  std::vector<T> slots_;
  alignas(kCacheLine) std::atomic<std::uint64_t> tail_{0};
  /// The producer's last view of `head_`.
  std::uint64_t head_seen_ = 0;
  alignas(kCacheLine) std::atomic<std::uint64_t> head_{0};
  /// The consumer's last view of `tail_`.
  std::uint64_t tail_seen_ = 0;
  // Keeps whatever follows the ring off the consumer's line.
  alignas(kCacheLine) char padding_ = 0;
};

}  // namespace dse::engine
