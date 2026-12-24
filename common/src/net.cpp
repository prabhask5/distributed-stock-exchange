#include "dse/common/net.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <span>
#include <system_error>

namespace dse {

namespace {

bool valid_host_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
         c == '-' || c == '_';
}

bool valid_ipv6_char(char c) {
  return (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || (c >= '0' && c <= '9') || c == ':' ||
         c == '.';
}

}  // namespace

std::expected<SocketAddress, std::string> parse_socket_address(std::string_view text) {
  const auto fail = [&](std::string_view why) {
    return std::unexpected(std::format("'{}' is not host:port ({})", text, why));
  };

  std::string_view host;
  std::string_view port_text;
  if (text.starts_with('[')) {
    const auto close = text.find(']');
    if (close == std::string_view::npos || close + 1 >= text.size() || text[close + 1] != ':') {
      return fail("an IPv6 address is written [address]:port");
    }
    host = text.substr(1, close - 1);
    port_text = text.substr(close + 2);
    if (host.empty() || !std::ranges::all_of(host, valid_ipv6_char)) {
      return fail("bad IPv6 address");
    }
  } else {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos) {
      return fail("missing port");
    }
    host = text.substr(0, colon);
    port_text = text.substr(colon + 1);
    if (host.empty() || host.size() > 253 || !std::ranges::all_of(host, valid_host_char)) {
      return fail("bad host");
    }
  }

  unsigned port = 0;
  const auto* const end = port_text.data() + port_text.size();
  const auto [parsed_end, error] = std::from_chars(port_text.data(), end, port);
  if (port_text.empty() || error != std::errc{} || parsed_end != end || port > 65535) {
    return fail("the port must be a number from 0 to 65535");
  }
  return SocketAddress{.host = std::string(host), .port = static_cast<std::uint16_t>(port)};
}

std::string to_string(const SocketAddress& address) {
  if (address.host.contains(':')) {
    return std::format("[{}]:{}", address.host, address.port);
  }
  return std::format("{}:{}", address.host, address.port);
}

SocketAddress loopback_for(const SocketAddress& address) {
  if (address.host == "0.0.0.0") {
    return {.host = "127.0.0.1", .port = address.port};
  }
  if (address.host == "::") {
    return {.host = "::1", .port = address.port};
  }
  return address;
}

namespace {

/// What an IPv4 address has before it as an IPv6 address (`::ffff:0:0/96`).
constexpr std::array<std::uint8_t, 12> kIpv4Prefix{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
constexpr unsigned kIpv4Offset = 96;

/// The first `bits` of an address, and zeros.
std::array<std::uint8_t, 16> first_bits(std::array<std::uint8_t, 16> bytes, unsigned bits) {
  for (std::uint8_t& byte : bytes) {
    const unsigned kept = std::min(bits, 8U);
    byte &= static_cast<std::uint8_t>(0xff00U >> kept);
    bits -= kept;
  }
  return bytes;
}

}  // namespace

std::optional<Network> Network::parse(std::string_view text) {
  const auto slash = text.find('/');
  const std::string address{text.substr(0, slash)};
  Network network;
  const bool ipv4 = !address.contains(':');
  if (ipv4) {
    std::ranges::copy(kIpv4Prefix, network.bytes_.begin());
    if (inet_pton(AF_INET, address.c_str(), &network.bytes_[kIpv4Prefix.size()]) != 1) {
      return std::nullopt;
    }
  } else if (inet_pton(AF_INET6, address.c_str(), network.bytes_.data()) != 1) {
    return std::nullopt;
  }
  if (slash == std::string_view::npos) {
    return network;
  }
  const std::string_view length = text.substr(slash + 1);
  const unsigned most = ipv4 ? kBits - kIpv4Offset : kBits;
  unsigned bits = 0;
  const auto [end, error] = std::from_chars(length.data(), length.data() + length.size(), bits);
  if (length.empty() || error != std::errc{} || end != length.data() + length.size() ||
      bits > most) {
    return std::nullopt;
  }
  return network.within(bits, bits);
}

bool Network::is_ipv4() const {
  return bits_ >= kIpv4Offset && std::ranges::equal(kIpv4Prefix, std::span{bytes_}.first(12));
}

Network Network::within(unsigned ipv4, unsigned ipv6) const {
  Network wider = *this;
  wider.bits_ = std::min(bits_, is_ipv4() ? kIpv4Offset + ipv4 : ipv6);
  wider.bytes_ = first_bits(bytes_, wider.bits_);
  return wider;
}

bool Network::holds(const Network& other) const {
  return other.bits_ >= bits_ && first_bits(other.bytes_, bits_) == bytes_;
}

std::string Network::text() const {
  std::array<char, INET6_ADDRSTRLEN> written{};
  const bool ipv4 = is_ipv4();
  inet_ntop(ipv4 ? AF_INET : AF_INET6, ipv4 ? &bytes_[kIpv4Prefix.size()] : bytes_.data(),
            written.data(), written.size());
  return bits_ == kBits ? std::string{written.data()}
                        : std::format("{}/{}", written.data(), ipv4 ? bits_ - kIpv4Offset : bits_);
}

std::string error_text(int error_number) { return std::generic_category().message(error_number); }

}  // namespace dse
