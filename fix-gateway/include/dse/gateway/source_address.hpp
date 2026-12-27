#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "dse/common/net.hpp"

/// Whose address a visitor's limits are counted against (§ Security).
namespace dse::gateway {

/// Finds the visitor behind the reverse proxies that are trusted.
class SourceAddress {
 public:
  /// The proxies as `DSE_TRUSTED_PROXIES` has them: addresses and networks. Text that is neither
  /// is trusted with nothing (the configuration refuses it).
  explicit SourceAddress(const std::vector<std::string>& trusted);

  [[nodiscard]] bool trusts(std::string_view address) const;

  /// Where a request comes from whose connection is from `peer` and whose header says
  /// `forwarded` (`203.0.113.7, 10.0.0.3`: each proxy adds whom it saw at the end). It is
  /// read from the end, for as long as who speaks is trusted: the first address that is not a
  /// proxy of ours is the visitor's, and what stands before it is what the visitor wrote.
  [[nodiscard]] std::string visitor(std::string_view peer, std::string_view forwarded) const;

 private:
  std::vector<Network> trusted_;
};

/// What an address's limits are kept under: an IPv4 address itself, and of an IPv6 address its
/// /64, which is one customer's to choose from.
[[nodiscard]] std::string limit_key(std::string_view address);
/// The neighbourhood of an address: its /24, and of an IPv6 address its /48.
[[nodiscard]] std::string network_key(std::string_view address);

}  // namespace dse::gateway
