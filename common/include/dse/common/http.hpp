#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "dse/common/net.hpp"

namespace dse {

/// The largest request head the health listener reads before giving up.
inline constexpr std::size_t kMaxHttpRequestBytes = 4096;

enum class HttpParseStatus : std::uint8_t { complete, incomplete, bad_request, too_large };

/// The request line of an HTTP/1.x request. The views point into the parsed buffer.
struct HttpRequest {
  HttpParseStatus status = HttpParseStatus::incomplete;
  std::string_view method;
  /// The request target without its query string.
  std::string_view path;
};

/// Parses the head of an HTTP/1.x request from what has been received so far.
[[nodiscard]] HttpRequest parse_http_request(std::string_view received) noexcept;

struct HttpResponse {
  int status = 0;
  std::string body;
};

/// A complete `Connection: close` response.
[[nodiscard]] std::string format_http_response(int status, std::string_view content_type,
                                               std::string_view body);

/// Splits a complete response into status and body.
[[nodiscard]] std::expected<HttpResponse, std::string> parse_http_response(std::string_view text);

/// `GET path` over a new connection, reading until the server closes it.
[[nodiscard]] std::expected<HttpResponse, std::string> http_get(const SocketAddress& address,
                                                                std::string_view path,
                                                                std::chrono::milliseconds timeout);

}  // namespace dse
