#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include "dse/data/database.hpp"

/// Which gateway may take an account's orders (§ Data service): one at a time.
namespace dse::data {

/// How long a lease lasts from when it is given or renewed: 15 s, in nanoseconds.
inline constexpr std::int64_t kLeaseTime = 15'000'000'000;

enum class LeaseAction : std::uint8_t { acquire, renew, release };

struct LeaseAnswer {
  /// False with `known` false: there is no such account to hold.
  bool known = true;
  bool granted = false;
  /// Who holds the account after this; 0 for nobody.
  std::int64_t holder_gateway_id = 0;
  /// Until when, in Unix nanoseconds; 0 when nobody holds it.
  std::int64_t expires_at = 0;

  friend bool operator==(const LeaseAnswer&, const LeaseAnswer&) = default;
};

/// One lease request at `now`, inside a transaction of the caller's.
///
/// An account nobody holds, or whose lease has run out, is given to whoever
/// acquires or renews it. The holder's renewal extends its lease, unless
/// another gateway has asked for the account: then it is refused, so that the
/// account changes hands at the latest when the lease runs out. An
/// acquisition of an account that another gateway holds is refused, and the
/// first one from a gateway that names the holder in `instead_of` tells that
/// one to let go (`LEASE_KICK`).
[[nodiscard]] std::expected<LeaseAnswer, std::string> lease(Database& database, LeaseAction action,
                                                            std::int64_t account_id,
                                                            std::int64_t gateway_id,
                                                            std::int64_t now,
                                                            std::int64_t instead_of);

}  // namespace dse::data
