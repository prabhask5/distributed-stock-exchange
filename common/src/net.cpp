#include "dse/common/net.hpp"

#include <algorithm>
#include <charconv>
#include <format>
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

std::string error_text(int error_number) { return std::generic_category().message(error_number); }

}  // namespace dse
