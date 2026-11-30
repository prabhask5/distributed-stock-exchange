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

void Idler::idle() noexcept {
  switch (mode_) {
    case IdleMode::spin:
      relax();
      return;
    case IdleMode::park:
      park();
      return;
    case IdleMode::adaptive:
      break;
  }
  ++misses_;
  if (misses_ <= kSpins) {
    relax();
  } else if (misses_ <= kSpins + kYields) {
    std::this_thread::yield();
  } else {
    park();
  }
}

void Idler::park() noexcept {
  // Announce the sleep first: a producer that publishes after this sees it
  // and wakes us; one that published before it is found by the caller's next
  // look, which the time limit guarantees happens.
  sleeping_.store(1, std::memory_order_seq_cst);
  parks_.fetch_add(1, std::memory_order_relaxed);
  timespec limit{};
  limit.tv_nsec = std::chrono::duration_cast<std::chrono::nanoseconds>(kParkLimit).count();
  // Sleeps only while the word is still 1.
  syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&sleeping_), FUTEX_WAIT_PRIVATE, 1U, &limit,
          nullptr, 0);
  sleeping_.store(0, std::memory_order_relaxed);
}

void Idler::notify() noexcept {
  if (sleeping_.load(std::memory_order_seq_cst) != 0) {
    sleeping_.store(0, std::memory_order_seq_cst);
    syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&sleeping_), FUTEX_WAKE_PRIVATE, 1, nullptr,
            nullptr, 0);
  }
}

}  // namespace dse::engine
