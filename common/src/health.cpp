#include "dse/common/health.hpp"

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <format>

namespace dse {

namespace {

constexpr std::string_view kTextPlain = "text/plain; charset=utf-8";
constexpr std::string_view kPrometheusText = "text/plain; version=0.0.4; charset=utf-8";
constexpr int kListenBacklog = 16;
constexpr timeval kConnectionTimeout{.tv_sec = 2, .tv_usec = 0};

std::uint16_t bound_port(int fd) {
  sockaddr_storage storage{};
  socklen_t length = sizeof storage;
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&storage), &length) != 0) {
    return 0;
  }
  if (storage.ss_family == AF_INET6) {
    return ntohs(reinterpret_cast<const sockaddr_in6*>(&storage)->sin6_port);
  }
  return ntohs(reinterpret_cast<const sockaddr_in*>(&storage)->sin_port);
}

}  // namespace

void HealthState::set_starting(std::string_view what) {
  const std::scoped_lock lock(mutex_);
  phase_ = Phase::starting;
  detail_ = what;
}

void   HealthState::set_ready()   {
  const std::scoped_lock lock(mutex_);
  phase_ = Phase::ready;
  detail_.clear();
}

void HealthState::set_degraded(std::string_view why) {
  const std::scoped_lock lock(mutex_);
  phase_ = Phase::degraded;
  detail_ = why;
}

void HealthState::beat(std::chrono::steady_clock::time_point now) {
  beat_.store(now.time_since_epoch().count(), std::memory_order_relaxed);
}

HealthState::Phase HealthState::phase() const {
  const std::scoped_lock lock(mutex_);
  return phase_;
}

HttpResponse HealthState::response(std::chrono::steady_clock::time_point now) const {
  const std::int64_t last = beat_.load(std::memory_order_relaxed);
  const std::chrono::nanoseconds since =
      last == 0 ? std::chrono::nanoseconds(0)
                : now.time_since_epoch() - std::chrono::nanoseconds(last);
  const std::scoped_lock lock(mutex_);
  switch (phase_) {
    case Phase::ready:
      if (since > kLongestTurn) {
        return {
            .status = 503,
            .body = std::format("degraded: no progress for {} s\n",
                                std::chrono::duration_cast<std::chrono::seconds>(since).count())};
      }
      return {.status = 200, .body = "ok\n"};
    case Phase::starting:
      return {.status = 503, .body = std::format("starting: {}\n", detail_)};
    case Phase::degraded:
      return {.status = 503, .body = std::format("degraded: {}\n", detail_)};
  }
  return {.status = 503, .body = "degraded: unknown state\n"};
}

std::string health_http_response(const HttpRequest& request, const HealthState& health,
                                 const MetricsRegistry& metrics) {
  switch (request.status) {
    case HttpParseStatus::complete:
      break;
    case HttpParseStatus::too_large:
      return format_http_response(431, kTextPlain, "request too large\n");
    case HttpParseStatus::incomplete:
    case HttpParseStatus::bad_request:
      return format_http_response(400, kTextPlain, "bad request\n");
  }
  if (request.path != "/health" && request.path != "/metrics") {
    return format_http_response(404, kTextPlain, "not found\n");
  }
  if (request.method != "GET") {
    return format_http_response(405, kTextPlain, "method not allowed\n");
  }
  if (request.path == "/metrics") {
    return format_http_response(200, kPrometheusText, metrics.render());
  }
  const HttpResponse response = health.response();
  return format_http_response(response.status, kTextPlain, response.body);
}

std::expected<std::unique_ptr<HealthServer>, std::string> HealthServer::start(
    const SocketAddress& address, const HealthState& health, MetricsRegistry& metrics) {
  const auto fail = [&](std::string_view what, std::string_view why) {
    return std::unexpected(std::format("{} {}: {}", what, to_string(address), why));
  };

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  addrinfo* resolved = nullptr;
  const std::string port = std::to_string(address.port);
  if (const int code = ::getaddrinfo(address.host.c_str(), port.c_str(), &hints, &resolved);
      code != 0) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): gai_strerror returns a constant string
    return fail("cannot resolve", ::gai_strerror(code));
  }

  const int listen_fd =
      ::socket(resolved->ai_family, resolved->ai_socktype | SOCK_CLOEXEC, resolved->ai_protocol);
  if (listen_fd < 0) {
    ::freeaddrinfo(resolved);
    return fail("cannot create a socket for", error_text(errno));
  }
  const int enable = 1;
  ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof enable);
  const bool bound = ::bind(listen_fd, resolved->ai_addr, resolved->ai_addrlen) == 0 &&
                     ::listen(listen_fd, kListenBacklog) == 0;
  const int bind_error = errno;
  ::freeaddrinfo(resolved);
  if (!bound) {
    ::close(listen_fd);
    return fail("cannot listen on", error_text(bind_error));
  }

  std::array<int, 2> wake{};
  if (::pipe2(wake.data(), O_CLOEXEC) != 0) {
    const int pipe_error = errno;
    ::close(listen_fd);
    return fail("cannot start the listener on", error_text(pipe_error));
  }
  return std::unique_ptr<HealthServer>(
      new HealthServer(listen_fd, wake[0], wake[1], bound_port(listen_fd), health, metrics));
}

HealthServer::HealthServer(int listen_fd, int wake_read_fd, int wake_write_fd, std::uint16_t port,
                           const HealthState& health, MetricsRegistry& metrics)
    : listen_fd_(listen_fd),
      wake_read_fd_(wake_read_fd),
      wake_write_fd_(wake_write_fd),
      port_(port),
      health_(health),
      metrics_(metrics),
      requests_(metrics.counter("dse_health_http_requests_total",
                                "Requests answered by the health and metrics listener")),
      thread_([this] { serve(); }) {}

HealthServer::~HealthServer() {
  const char byte = 0;
  [[maybe_unused]] const ssize_t written = ::write(wake_write_fd_, &byte, 1);
  thread_.join();
  ::close(listen_fd_);
  ::close(wake_read_fd_);
  ::close(wake_write_fd_);
}

void HealthServer::serve() {
  std::array<pollfd, 2> watched{{
      {.fd = listen_fd_, .events = POLLIN, .revents = 0},
      {.fd = wake_read_fd_, .events = POLLIN, .revents = 0},
  }};
  while (true) {
    if (::poll(watched.data(), watched.size(), -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      return;
    }
    if (watched[1].revents != 0) {
      return;
    }
    if ((watched[0].revents & POLLIN) == 0) {
      continue;
    }
    const int connection_fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
    if (connection_fd < 0) {
      continue;
    }
    handle(connection_fd);
    ::close(connection_fd);
  }
}

void HealthServer::handle(int connection_fd) {
  ::setsockopt(connection_fd, SOL_SOCKET, SO_RCVTIMEO, &kConnectionTimeout,
               sizeof kConnectionTimeout);
  ::setsockopt(connection_fd, SOL_SOCKET, SO_SNDTIMEO, &kConnectionTimeout,
               sizeof kConnectionTimeout);

  std::array<char, kMaxHttpRequestBytes> buffer{};
  std::size_t used = 0;
  HttpRequest request;
  while (request.status == HttpParseStatus::incomplete && used < buffer.size()) {
    const ssize_t received = ::recv(connection_fd, buffer.data() + used, buffer.size() - used, 0);
    if (received <= 0) {
      return;
    }
    used += static_cast<std::size_t>(received);
    request = parse_http_request(std::string_view(buffer.data(), used));
  }

  requests_.increment();
  const std::string response = health_http_response(request, health_, metrics_);
  std::string_view unsent = response;
  while (!unsent.empty()) {
    const ssize_t sent = ::send(connection_fd, unsent.data(), unsent.size(), MSG_NOSIGNAL);
    if (sent <= 0) {
      return;
    }
    unsent.remove_prefix(static_cast<std::size_t>(sent));
  }
}

}  // namespace dse
