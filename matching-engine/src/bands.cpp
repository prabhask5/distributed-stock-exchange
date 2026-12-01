#include "dse/engine/bands.hpp"

#include <algorithm>

namespace dse::engine {

namespace {

/// The tick in force at `price`.
TickRule rule_at(const Instrument& instrument, Price price) noexcept {
  TickRule rule = instrument.tick_table.at(0);
  for (std::size_t i = 1; i < instrument.tick_rules; ++i) {
    if (price >= instrument.tick_table.at(i).from_price) {
      rule = instrument.tick_table.at(i);
    }
  }
  return rule;
}

/// The highest valid price at or below `price`.
Price round_down(const Instrument& instrument, Price price) noexcept {
  const TickRule rule = rule_at(instrument, price);
  return price - ((price - rule.from_price) % rule.tick);
}

}  // namespace

Bands bands_around(const Instrument& instrument, Price reference, Price width) noexcept {
  const Price smallest = instrument.tick_table.at(0).tick;
  const Price low = std::max(reference - width, smallest);
  Price lower = round_down(instrument, low);
  if (lower < low) {
    // The next valid price up: a tick further, in whichever rule that lands in.
    lower += rule_at(instrument, lower).tick;
    lower = round_down(instrument, lower);
  }
  const Price upper = round_down(instrument, std::min(reference + width, kMaxPrice));
  return {.lower = std::max(lower, smallest), .upper = std::max(upper, lower)};
}

}  // namespace dse::engine
