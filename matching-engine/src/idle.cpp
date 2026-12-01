#include "dse/engine/idle.hpp"

#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <ctime>
#include <thread>

namespace dse::engine {

namespace {

/// A hint to the processor that this is a spin loop: saves power and lets a
/// sibling hyper-thread run.
void relax() noexcept {
#if defined(__x86_64__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  __asm__ __volatile__("yield");
#endif
}

}  // namespace

bool Idler::sleep_is_next() noexcept {
  switch (mode_) {
    case IdleMode::spin:
      relax();
      return false;
    case IdleMode::park:
      return true;
    case IdleMode::adaptive:
      break;
  }
  ++misses_;
  if (misses_ <= kSpins) {
    relax();
    return false;
  }
  if (misses_ <= kSpins + kYields) {
    std::this_thread::yield();
    return false;
  }
  return true;
}

void Idler::idle() noexcept {
  if (sleep_is_next()) {
    park();
  }
}

void Idler::park() noexcept {
  // A producer that publishes after the announcement sees it and wakes us.
  // One that published before it is found by the caller's next look, which
  // the time limit guarantees happens.
  announce();
  sleep(kParkLimit);
}

void Idler::announce() noexcept {
  sleeping_.store(1, std::memory_order_seq_cst);
  // With the one in `notify`: whatever the producer published before its
  // look at the word is seen by a look of ours after this, or it sees the word.
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

void Idler::retract() noexcept { sleeping_.store(0, std::memory_order_seq_cst); }

void Idler::sleep(std::chrono::nanoseconds limit) noexcept {
  parks_.fetch_add(1, std::memory_order_relaxed);
  timespec time{};
  time.tv_sec = static_cast<time_t>(limit.count() / 1'000'000'000);
  time.tv_nsec = static_cast<long>(limit.count() % 1'000'000'000);
  // Sleeps only while the word is still 1.
  syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&sleeping_), FUTEX_WAIT_PRIVATE, 1U, &time,
          nullptr, 0);
  sleeping_.store(0, std::memory_order_relaxed);
}

void Idler::notify() noexcept {
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (sleeping_.load(std::memory_order_seq_cst) != 0) {
    sleeping_.store(0, std::memory_order_seq_cst);
    syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&sleeping_), FUTEX_WAKE_PRIVATE, 1, nullptr,
            nullptr, 0);
  }
}

}  // namespace dse::engine
