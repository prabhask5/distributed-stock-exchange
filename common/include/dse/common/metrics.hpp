#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dse {

/// A monotonically increasing count. Incrementing is one relaxed atomic add.
class Counter {
 public:
  void increment(std::uint64_t by = 1) noexcept { value_.fetch_add(by, std::memory_order_relaxed); }
  [[nodiscard]] std::uint64_t value() const noexcept {
    return value_.load(std::memory_order_relaxed);
  }

 private:
  std::atomic<std::uint64_t> value_{0};
};

/// A value that goes up and down.
class Gauge {
 public:
  void set(std::int64_t value) noexcept { value_.store(value, std::memory_order_relaxed); }
  [[nodiscard]] std::int64_t value() const noexcept {
    return value_.load(std::memory_order_relaxed);
  }

 private:
  std::atomic<std::int64_t> value_{0};
};

using MetricLabels = std::vector<std::pair<std::string, std::string>>;

/// The metrics of one process, rendered as Prometheus text on `/metrics`.
/// Metrics are registered at start-up and live as long as the registry; the
/// returned references stay valid and are safe to update from any thread.
class MetricsRegistry {
 public:
  Counter& counter(std::string_view name, std::string_view help, const MetricLabels& labels = {});
  Gauge& gauge(std::string_view name, std::string_view help, const MetricLabels& labels = {});

  /// Prometheus text exposition format 0.0.4, metrics in order of registration.
  [[nodiscard]] std::string render() const;

 private:
  enum class Kind : std::uint8_t { counter, gauge };
  struct Entry {
    Kind kind = Kind::counter;
    std::string name;
    std::string help;
    std::string labels;
    Counter counter;
    Gauge gauge;
  };

  Entry& add(Kind kind, std::string_view name, std::string_view help, const MetricLabels& labels);

  mutable std::mutex mutex_;
  std::deque<Entry> entries_;
};

}  // namespace dse
