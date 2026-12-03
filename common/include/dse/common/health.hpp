#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "dse/common/http.hpp"
#include "dse/common/metrics.hpp"
#include "dse/common/net.hpp"

namespace dse {

/// What `GET /health` answers (spec 02). Safe to update from any thread.
class HealthState {
 public:
  /// Not ready yet, waiting for `what`.
  void set_starting(std::string_view what);
  void set_ready();
  /// Running but impaired because of `why`.
  void set_degraded(std::string_view why);

  /// `200 ok`, `503 starting: <what>` or `503 degraded: <why>`.
  [[nodiscard]] HttpResponse response() const;

  enum class Phase : std::uint8_t { starting, ready, degraded };
  /// Which of the three it is now.
  [[nodiscard]] Phase phase() const;

 private:
  mutable std::mutex mutex_;
  Phase phase_ = Phase::starting;
  std::string detail_ = "startup";
};

/// Answers one already-parsed request: the routing of the health listener.
[[nodiscard]] std::string health_http_response(const HttpRequest& request,
                                               const HealthState& health,
                                               const MetricsRegistry& metrics);

/// The health and metrics HTTP listener: `GET /health` and `GET /metrics`,
/// served from its own thread, one connection at a time.
class HealthServer {
 public:
  /// Binds and starts serving. `health` and `metrics` must outlive the server.
  [[nodiscard]] static std::expected<std::unique_ptr<HealthServer>, std::string> start(
      const SocketAddress& address, const HealthState& health, MetricsRegistry& metrics);

  HealthServer(const HealthServer&) = delete;
  HealthServer& operator=(const HealthServer&) = delete;
  HealthServer(HealthServer&&) = delete;
  HealthServer& operator=(HealthServer&&) = delete;
  ~HealthServer();

  /// The bound port (the real one when the address asked for port 0).
  [[nodiscard]] std::uint16_t port() const { return port_; }

 private:
  HealthServer(int listen_fd, int wake_read_fd, int wake_write_fd, std::uint16_t port,
               const HealthState& health, MetricsRegistry& metrics);

  void serve();
  void handle(int connection_fd);

  int listen_fd_;
  int wake_read_fd_;
  int wake_write_fd_;
  std::uint16_t port_;
  const HealthState& health_;
  const MetricsRegistry& metrics_;
  Counter& requests_;
  std::jthread thread_;
};

}  // namespace dse
