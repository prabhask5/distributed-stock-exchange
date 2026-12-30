#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "dse/wire/copy.hpp"

namespace dse::data {

/// What a leading copy says goes through here, and is said again from a thread of its own while the
/// service waits for its disk (§ Data service, "Copies"): a leader that is busy is not gone. One
/// that has not come back after `longest` is let go of.
class LeaderPulse {
 public:
  using Send = std::function<void(const wire::CopyMessage&)>;

  struct Options {
    std::chrono::milliseconds every{250};
    std::chrono::milliseconds longest{15'000};
  };

  explicit LeaderPulse(Send send) : LeaderPulse(std::move(send), Options{}) {}
  LeaderPulse(Send send, Options options)
      : send_(std::move(send)), options_(options), thread_([this] { run(); }) {}
  LeaderPulse(const LeaderPulse&) = delete;
  LeaderPulse& operator=(const LeaderPulse&) = delete;
  LeaderPulse(LeaderPulse&&) = delete;
  LeaderPulse& operator=(LeaderPulse&&) = delete;
  ~LeaderPulse() {
    {
      const std::scoped_lock lock(mutex_);
      stopping_ = true;
    }
    changed_.notify_all();
    thread_.join();
  }

  /// Sends what the service says, on the service's own thread.
  void say(const wire::CopyMessage& message) {
    const std::scoped_lock lock(mutex_);
    send_(message);
    said_at_ = own_at_ = Clock::now();
    switch (message.body()._d()) {
      case wire::CopyKind::COPY_LEADS:
        leads_ = message;
        break;
      case wire::CopyKind::COPY_STANDS:
      case wire::CopyKind::COPY_LEAVES:
        leads_.reset();  // it leads no more
        break;
      default:
        break;
    }
  }

 private:
  using Clock = std::chrono::steady_clock;

  void run() {
    std::unique_lock lock(mutex_);
    while (!stopping_) {
      changed_.wait_for(lock, options_.every);
      const Clock::time_point now = Clock::now();
      if (!stopping_ && leads_ && now - said_at_ >= 2 * options_.every &&
          now - own_at_ < options_.longest) {
        send_(*leads_);
        said_at_ = now;
      }
    }
  }

  Send send_;
  Options options_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool stopping_ = false;
  std::optional<wire::CopyMessage> leads_;
  /// When anything was said last, and when by the service itself.
  Clock::time_point said_at_;
  Clock::time_point own_at_;
  std::thread thread_;
};

}  // namespace dse::data
