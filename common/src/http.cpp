#include "dse/common/http.hpp"

#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <format>

namespace dse {

namespace {

constexpr std::size_t kMaxMethodLength = 16;
constexpr std::size_t kMaxResponseBytes = 1U << 20U;

std::string_view reason_phrase(int status) {
  switch (status) {
    case 200:
      return "OK";
    case 400:
      return "Bad Request";
    case 404:
      return "Not Found";
    case 405:
      return "Method Not Allowed";
    case 431:
      return "Request Header Fields Too Large";
    case 503:
      return "Service Unavailable";
    default:
      return "Unknown";
  }
}

class Socket {
 public:
  explicit Socket(int fd) : fd_(fd) {}
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  Socket(Socket&&) = delete;
  Socket& operator=(Socket&&) = delete;
  ~Socket() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  [[nodiscard]] int fd() const { return fd_; }

 private:
  int fd_;
};

}  // namespace

HttpRequest parse_http_request(std::string_view received) noexcept {
  const auto with_status = [](HttpParseStatus status) { return HttpRequest{.status = status}; };

  const auto head_end = received.find("\r\n\r\n");
  if (head_end == std::string_view::npos) {
    return with_status(received.size() >= kMaxHttpRequestBytes ? HttpParseStatus::too_large
                                                               : HttpParseStatus::incomplete);
  }
  if (head_end + 4 > kMaxHttpRequestBytes) {
    return with_status(HttpParseStatus::too_large);
  }

  const std::string_view line = received.substr(0, received.find("\r\n"));
  const auto first_space = line.find(' ');
  const auto last_space = line.rfind(' ');
  if (first_space == std::string_view::npos || first_space == last_space) {
    return with_status(HttpParseStatus::bad_request);
  }
  const std::string_view method = line.substr(0, first_space);
  const std::string_view target = line.substr(first_space + 1, last_space - first_space - 1);
  const std::string_view version = line.substr(last_space + 1);

  const auto is_upper = [](char c) { return c >= 'A' && c <= 'Z'; };
  const auto is_target_char = [](char c) { return c > ' ' && c < 0x7f; };
  if (method.empty() || method.size() > kMaxMethodLength ||
      !std::ranges::all_of(method, is_upper) || !target.starts_with('/') ||
      !std::ranges::all_of(target, is_target_char) ||
      (version != "HTTP/1.1" && version != "HTTP/1.0")) {
    return with_status(HttpParseStatus::bad_request);
  }
  return {.status = HttpParseStatus::complete,
          .method = method,
          .path = target.substr(0, target.find('?'))};
}

std::string format_http_response(int status, std::string_view content_type, std::string_view body) {
  return std::format(
      "HTTP/1.1 {} {}\r\nContent-Type: {}\r\nContent-Length: {}\r\n{}Connection: close\r\n\r\n{}",
      status, reason_phrase(status), content_type, body.size(),
      status == 405 ? "Allow: GET\r\n" : "", body);
}

std::expected<HttpResponse, std::string> parse_http_response(std::string_view text) {
  constexpr std::string_view prefix = "HTTP/1.1 ";
  const auto head_end = text.find("\r\n\r\n");
  if (!text.starts_with(prefix) || head_end == std::string_view::npos ||
      text.size() < prefix.size() + 3) {
    return std::unexpected("not an HTTP response");
  }
  int status = 0;
  const char* const begin = text.data() + prefix.size();
  const auto [end, error] = std::from_chars(begin, begin + 3, status);
  if (error != std::errc{} || end != begin + 3) {
    return std::unexpected("not an HTTP response");
  }
  return HttpResponse{.status = status, .body = std::string(text.substr(head_end + 4))};
}

std::expected<HttpResponse, std::string> http_get(const SocketAddress& address,
                                                  std::string_view path,
                                                  std::chrono::milliseconds timeout) {
  const auto fail = [&](std::string_view what, std::string_view why) {
    return std::unexpected(std::format("{} {}: {}", what, to_string(address), why));
  };

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* resolved = nullptr;
  const std::string port = std::to_string(address.port);
  if (const int code = ::getaddrinfo(address.host.c_str(), port.c_str(), &hints, &resolved);
      code != 0) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): gai_strerror returns a constant string
    return fail("cannot resolve", ::gai_strerror(code));
  }
  const Socket socket(::socket(resolved->ai_family, resolved->ai_socktype, resolved->ai_protocol));
  if (socket.fd() < 0) {
    ::freeaddrinfo(resolved);
    return fail("cannot create a socket for", error_text(errno));
  }

  timeval limit{};
  limit.tv_sec = static_cast<time_t>(timeout.count() / 1000);
  limit.tv_usec = static_cast<suseconds_t>((timeout.count() % 1000) * 1000);
  ::setsockopt(socket.fd(), SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
  ::setsockopt(socket.fd(), SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);

  const int connected = ::connect(socket.fd(), resolved->ai_addr, resolved->ai_addrlen);
  const int connect_error = errno;
  ::freeaddrinfo(resolved);
  if (connected != 0) {
    return fail("cannot connect to", error_text(connect_error));
  }

  const std::string request =
      std::format("GET {} HTTP/1.1\r\nHost: {}\r\nConnection: close\r\n\r\n", path, address.host);
  std::string_view unsent = request;
  while (!unsent.empty()) {
    const ssize_t sent = ::send(socket.fd(), unsent.data(), unsent.size(), MSG_NOSIGNAL);
    if (sent <= 0) {
      return fail("cannot send to", error_text(errno));
    }
    unsent.remove_prefix(static_cast<std::size_t>(sent));
  }

  std::string response;
  std::array<char, 4096> buffer{};
  while (response.size() < kMaxResponseBytes) {
    const ssize_t received = ::recv(socket.fd(), buffer.data(), buffer.size(), 0);
    if (received < 0) {
      return fail("no response from", error_text(errno));
    }
    if (received == 0) {
      break;
    }
    response.append(buffer.data(), static_cast<std::size_t>(received));
  }
  auto parsed = parse_http_response(response);
  if (!parsed) {
    return fail("bad response from", parsed.error());
  }
  return parsed;
}

}  // namespace dse
