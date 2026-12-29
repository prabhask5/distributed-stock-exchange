#pragma once

#include <cstdint>

namespace dse {

/// What a position's shares cost after `moved` of them came (positive) or
/// went (negative) at `price`: shares that come add their price each, shares
/// that go take the same part of the cost with them as they are of the
/// shares (rounded toward nothing), and a position of no shares costs
/// nothing. The average cost of a share is the cost over the quantity.
///
/// A position below nothing, of shares that were borrowed and sold, costs less than nothing: what
/// its shares were sold for. Selling more of them adds to that, buying some back takes their part
/// of it away, and shares that take a position through nothing cost their price for as many as
/// there are then on the other side.
///
/// The data service keeps it with each position and the gateway works it out
/// from the same reports (§ Data service and § Gateway): both use this, so that they agree
/// to the last unit.
[[nodiscard]] constexpr std::int64_t cost_after(std::int64_t quantity, std::int64_t cost,
                                                std::int64_t moved, std::int64_t price) noexcept {
  const std::int64_t after = quantity + moved;
  if (after == 0) {
    return 0;
  }
  if (quantity == 0 || (quantity > 0) != (after > 0)) {
    return after * price;
  }
  if ((moved > 0) == (quantity > 0)) {
    return cost + (moved * price);
  }
  // `cost * moved / quantity`, whose product a simulated trader's holdings would overflow.
  return cost + ((cost / quantity) * moved) + (((cost % quantity) * moved) / quantity);
}

}  // namespace dse
