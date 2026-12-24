#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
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

/// An address, or all that begin with the same bits: `10.0.0.2`, `10.0.0.0/8`, `fd00::/8`. An
/// IPv4 address is kept as the IPv6 address that stands for it, so both are one kind.
class Network {
 public:
  /// Nothing for text that is neither.
  [[nodiscard]] static std::optional<Network> parse(std::string_view text);

  /// Whether `other` lies in this one.
  [[nodiscard]] bool holds(const Network& other) const;
  [[nodiscard]] bool is_ipv4() const;
  /// The network of `ipv4` or `ipv6` leading bits that this address is in.
  [[nodiscard]] Network within(unsigned ipv4, unsigned ipv6) const;
  /// `10.0.0.2`, or with fewer bits than an address has `10.0.0.0/8`.
  [[nodiscard]] std::string text() const;

  friend bool operator==(const Network&, const Network&) = default;

 private:
  static constexpr unsigned kBits = 128;
  std::array<std::uint8_t, kBits / 8> bytes_{};
  unsigned bits_ = kBits;
};

/// The message of an `errno` value.
[[nodiscard]] std::string error_text(int error_number);

}  // namespace dse
