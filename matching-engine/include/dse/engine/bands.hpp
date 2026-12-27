#pragma once

#include <cstdint>

#include "dse/engine/schedule.hpp"
#include "dse/engine/types.hpp"

/// The price bands of § Market rules (Limit Up–Limit Down, single venue) as
/// arithmetic: how wide the band around a reference price is, where its
/// edges fall on the instrument's ticks, and how long a stretch of session
/// time lasts on the wall clock.
namespace dse::engine {

/// The lowest and highest price a symbol may trade at.
struct Bands {
  Price lower = 0;
  Price upper = 0;

  friend constexpr bool operator==(const Bands&, const Bands&) = default;
};

/// A full trading session is 6 h 30 min of session time (09:30 to 16:00),
/// whatever the schedule's continuous trading and closing call take on the
/// wall clock.
inline constexpr std::int64_t kSessionSeconds = 23'400;

/// The times of § Market rules, in session-seconds: the bands are twice as wide
/// until `kNarrowAfter` from the start of continuous trading and from
/// `kWidenBefore` before its end; a limit state of `kLimitState` becomes a
/// pause of `kPause`; the reference price's trades are kept by steps of
/// `kReferenceStep`.
inline constexpr std::int64_t kNarrowAfter = 900;
inline constexpr std::int64_t kWidenBefore = 1'500;
inline constexpr std::int64_t kLimitState = 15;
inline constexpr std::int64_t kPause = 300;
inline constexpr std::int64_t kReferenceStep = 10;

/// How long `session_seconds` of session time last on the wall clock, in
/// nanoseconds: the same for the real schedule's default day, a little over
/// half under the default compressed one.
[[nodiscard]] constexpr std::int64_t wall_time(const Schedule& schedule,
                                               std::int64_t session_seconds) noexcept {
  const std::int64_t session = schedule.continuous_seconds + schedule.closing_call_seconds;
  return session_seconds * session * kNanosecondsPerSecond / kSessionSeconds;
}

/// How far each band is from the reference price (§ Market rules): 5 % for tier 1
/// and 10 % for tier 2 above $3.00; 20 % from $0.75 to $3.00; below $0.75 the
/// lesser of $0.15 and 75 %. Twice that when `doubled` (the first 15 and the
/// last 25 session-minutes of continuous trading). `override_hundredths`,
/// when not 0, is an operator's percentage for the symbol, in hundredths of a
/// percent, used instead of the table and doubled like it.
[[nodiscard]] constexpr Price band_width(Price reference, std::uint8_t tier, bool doubled,
                                         std::int64_t override_hundredths = 0) noexcept {
  constexpr Price kThreeDollars = 30'000;
  constexpr Price kSeventyFiveCents = 7'500;
  constexpr Price kFifteenCents = 1'500;
  Price width = 0;
  if (override_hundredths != 0) {
    width = reference * override_hundredths / 10'000;
  } else if (reference > kThreeDollars) {
    width = reference * (tier == 2 ? 10 : 5) / 100;
  } else if (reference >= kSeventyFiveCents) {
    width = reference * 20 / 100;
  } else {
    const Price three_quarters = reference * 75 / 100;
    width = three_quarters < kFifteenCents ? three_quarters : kFifteenCents;
  }
  return doubled ? width * 2 : width;
}

/// The bands around `reference`, on the instrument's ticks and inside the
/// width: the lower band is the lowest valid price at or above
/// `reference - width` (and at least the smallest price), the upper band the
/// highest valid price at or below `reference + width`.
[[nodiscard]] Bands bands_around(const Instrument& instrument, Price reference,
                                 Price width) noexcept;

}  // namespace dse::engine
