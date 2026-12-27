#pragma once

#include <cstdint>

namespace dse {

/// What a position's shares cost after `moved` of them came (positive) or
/// went (negative) at `price`: shares that come add their price each, shares
/// that go take the same part of the cost with them as they are of the
/// shares (rounded toward nothing), and a position of no shares costs
/// nothing. The average cost of a share is the cost over the quantity.
///
/// The exchange lets nobody sell what they do not have, but the ledger does
/// not depend on that: a position below nothing costs nothing, and shares
/// that bring it above cost their price for as many as it is then above.
///
/// The data service keeps it with each position and the gateway works it out
/// from the same reports (§ Data service and § Gateway): both use this, so that they agree
/// to the last unit.
[[nodiscard]] constexpr std::int64_t cost_after(std::int64_t quantity, std::int64_t cost,
                                                std::int64_t moved, std::int64_t price) noexcept {
  const std::int64_t after = quantity + moved;
  if (after <= 0) {
    return 0;
  }
  if (moved > 0) {
    return (quantity > 0 ? cost : 0) + ((moved < after ? moved : after) * price);
  }
  // `cost * moved / quantity`, whose product a simulated trader's holdings would overflow.
  return cost + ((cost / quantity) * moved) + (((cost % quantity) * moved) / quantity);
}

}  // namespace dse
