#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace dse {

/// A listen or connect address as written in configuration: `host:port`,
/// with IPv6 literals in brackets (`[::1]:8081`).
struct SocketAddress {
  std::string host;
  std::uint16_t port = 0;

  friend bool operator==(const SocketAddress&, const SocketAddress&) = default;
};

[[nodiscard]] std::expected<SocketAddress, std::string> parse_socket_address(std::string_view text);

[[nodiscard]] std::string to_string(const SocketAddress& address);

/// The address a local client uses to reach a listener bound to `address`:
/// a wildcard host becomes the loopback address of the same family.
[[nodiscard]] SocketAddress loopback_for(const SocketAddress& address);

/// The message of an `errno` value.
[[nodiscard]] std::string error_text(int error_number);

}  // namespace dse
