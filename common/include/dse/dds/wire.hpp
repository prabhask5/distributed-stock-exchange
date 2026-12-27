#pragma once

#include "dse/wire/md.hpp"
#include "dse/wire/orders.hpp"
#include "dse/wire/ref.hpp"
#include "dse/wire/retransmit.hpp"
#include "dse/wire/rpc.hpp"

/// What a decoded sample must satisfy before its fields are read (§ Messaging).
///
/// A union can arrive holding a discriminator and nothing else. Fast DDS
/// decodes it with no branch selected, while its `_d()` still names the first
/// branch; reading that branch throws. `well_formed` tells such a sample from
/// one whose unions all hold a branch, and a `Reader` hands out only those.
namespace dse::dds {

/// True when `value` holds one of its branches.
template <class Union>
[[nodiscard]] bool has_branch(const Union& value) {
  // The only observable difference: a union without a branch equals another without one.
  static const Union kWithoutBranch = [] {
    Union made;
    made._default();
    return made;
  }();
  return !(value == kWithoutBranch);
}

/// A type without unions is well formed as soon as it decodes.
template <class T>
[[nodiscard]] constexpr bool well_formed(const T& /*sample*/) noexcept {
  return true;
}

[[nodiscard]] inline bool well_formed(const wire::OrderRequest& sample) {
  return has_branch(sample.body());
}

[[nodiscard]] inline bool well_formed(const wire::MarketDataUpdate& sample) {
  return has_branch(sample.body());
}

[[nodiscard]] inline bool well_formed(const wire::RetransmitReply& sample) {
  return has_branch(sample.body()) &&
         (sample.body()._d() != wire::RetransmitKind::MARKET_DATA_MESSAGE ||
          well_formed(sample.body().update()));
}

[[nodiscard]] inline bool well_formed(const wire::ReferenceRecord& sample) {
  return has_branch(sample.body());
}

[[nodiscard]] inline bool well_formed(const wire::ServiceRequest& sample) {
  return has_branch(sample.body());
}

[[nodiscard]] inline bool well_formed(const wire::ServiceReply& sample) {
  return has_branch(sample.body()) && (sample.body()._d() != wire::RpcKind::HISTORY ||
                                       has_branch(sample.body().history().rows()));
}

}  // namespace dse::dds
