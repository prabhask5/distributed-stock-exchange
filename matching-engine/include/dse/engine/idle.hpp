#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace dse::engine {

/// What a thread does when it finds nothing to do (spec 04, `DSE_IDLE`).
enum class IdleMode : std::uint8_t {
  /// Keep looking: the lowest latency, a whole core.
  spin,
  /// Look a few times, give the processor up a few times, then sleep until woken.
  adaptive,
  /// Sleep until woken at once.
  park,
};

/// The place a waiting thread sleeps and the threads that give it work wake
/// it. One per waiting thread.
///
/// The waiter calls `idle()` each time it found nothing and `worked()` each
/// time it found something; a producer calls `notify()` after it has made
/// work available. A sleep also ends by itself after `kParkLimit`, so a wake
/// that is lost to a race costs a bounded delay, never a hang.
class Idler {
 public:
  /// The longest sleep: also how late a timer can be noticed by a parked thread.
  static constexpr std::chrono::milliseconds kParkLimit{1};

  explicit Idler(IdleMode mode) noexcept : mode_(mode) {}

  /// Called by the waiting thread after a look that found nothing.
  void idle() noexcept;

  /// Called by the waiting thread after a look that found work.
  void worked() noexcept { misses_ = 0; }

  /// Called by any thread that has just made work available. Cheap when the
  /// waiter is awake: one load.
  void notify() noexcept;

  /// How many times the waiter has gone to sleep; for tests and metrics.
  [[nodiscard]] std::uint64_t parks() const noexcept {
    return parks_.load(std::memory_order_relaxed);
  }

 private:
  static constexpr std::uint32_t kSpins = 200;
  static constexpr std::uint32_t kYields = 20;

  void park() noexcept;

  IdleMode mode_;
  std::uint32_t misses_ = 0;
  /// 1 while the waiter sleeps or is about to; the futex word.
  std::atomic<std::uint32_t> sleeping_{0};
  std::atomic<std::uint64_t> parks_{0};
};

}  // namespace dse::engine
