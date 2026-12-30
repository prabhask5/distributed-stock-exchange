#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace dse::data {

/// Notices when the whole process has stood still (a machine without memory or time to give, a
/// container that was paused): a thread that does nothing else wakes up late. A service that is
/// only busy is not that, for the threads of DDS go on and the others keep it.
class Standstill {
 public:
  /// Standing still for `longest` or more is noticed.
  explicit Standstill(std::chrono::milliseconds longest,
                      std::chrono::milliseconds every = std::chrono::milliseconds{250})
      : longest_(longest), every_(every), thread_([this] { run(); }) {}
  Standstill(const Standstill&) = delete;
  Standstill& operator=(const Standstill&) = delete;
  Standstill(Standstill&&) = delete;
  Standstill& operator=(Standstill&&) = delete;
  ~Standstill() {
    {
      const std::scoped_lock lock(mutex_);
      stopping_ = true;
    }
    changed_.notify_all();
    thread_.join();
  }

  /// Whether it has stood still since this was asked last. It looks at the time itself too: after
  /// a standstill nobody knows which thread goes on first.
  [[nodiscard]] bool happened() {
    const std::scoped_lock lock(mutex_);
    look();
    return std::exchange(happened_, false);
  }

 private:
  using Clock = std::chrono::steady_clock;

  void look() {
    const Clock::time_point now = Clock::now();
    happened_ = happened_ || now - looked_at_ >= longest_;
    looked_at_ = now;
  }
  void run() {
    std::unique_lock lock(mutex_);
    while (!stopping_) {
      changed_.wait_for(lock, every_);
      look();
    }
  }

  std::chrono::milliseconds longest_;
  std::chrono::milliseconds every_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool stopping_ = false;
  bool happened_ = false;
  Clock::time_point looked_at_ = Clock::now();
  std::thread thread_;
};

}  // namespace dse::data
