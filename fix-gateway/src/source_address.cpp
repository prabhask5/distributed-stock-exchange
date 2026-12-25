#include "dse/gateway/source_address.hpp"

#include <algorithm>
#include <optional>

namespace dse::gateway {

namespace {

constexpr unsigned kIpv4Bits = 32;
constexpr unsigned kIpv4Neighbours = 24;
constexpr unsigned kIpv6Customer = 64;
constexpr unsigned kIpv6Neighbours = 48;

std::string_view trimmed(std::string_view text) {
  while (text.starts_with(' ') || text.starts_with('\t')) {
    text.remove_prefix(1);
  }
  while (text.ends_with(' ') || text.ends_with('\t')) {
    text.remove_suffix(1);
  }
  return text;
}

/// An address, and not a network.
std::optional<Network> address_of(std::string_view text) {
  return text.contains('/') ? std::nullopt : Network::parse(text);
}

std::string key(std::string_view address, unsigned ipv4, unsigned ipv6) {
  const auto parsed = address_of(address);
  return parsed ? parsed->within(ipv4, ipv6).text() : std::string{address};
}

}  // namespace

SourceAddress::SourceAddress(const std::vector<std::string>& trusted) {
  for (const std::string& text : trusted) {
    if (const auto network = Network::parse(text)) {
      trusted_.push_back(*network);
    }
  }
}

bool SourceAddress::trusts(std::string_view address) const {
  if (trusted_.empty()) {
    return false;
  }
  const auto parsed = address_of(address);
  return parsed && std::ranges::any_of(
                       trusted_, [&](const Network& network) { return network.holds(*parsed); });
}

std::string SourceAddress::visitor(std::string_view peer, std::string_view forwarded) const {
  std::string_view speaker = peer;
  while (!forwarded.empty() && trusts(speaker)) {
    const auto comma = forwarded.rfind(',');
    const std::string_view said =
        trimmed(comma == std::string_view::npos ? forwarded : forwarded.substr(comma + 1));
    if (!address_of(said)) {
      break;
    }
    speaker = said;
    forwarded = comma == std::string_view::npos ? std::string_view{} : forwarded.substr(0, comma);
  }
  return std::string{speaker};
}

std::string limit_key(std::string_view address) { return key(address, kIpv4Bits, kIpv6Customer); }

std::string network_key(std::string_view address) {
  return key(address, kIpv4Neighbours, kIpv6Neighbours);
}

}  // namespace dse::gateway
