#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace dse::test {

/// The seconds of continuous trading of a market that is open for as long as a test runs, with a
/// second each of closed, pre-open and closing call. A day of 24 hours will not do: days are
/// counted from the epoch (§ Market rules), so it is closed for some seconds of each, at a time of
/// day that moves. This one is half over at `now` (see open-day.sh, which says the same).
constexpr std::int64_t open_day(std::int64_t now) noexcept {
  return (2 * now / ((2 * (now / 86'000)) + 1)) - 3;
}

namespace detail {
/// How far into its day such a market is at `now`, in hours.
constexpr std::int64_t hours_into(std::int64_t now) noexcept {
  return now % (open_day(now) + 3) / 3600;
}
}  // namespace detail

// 2026-12-24 17:20:33 UTC, when a day of 24 hours and 3 seconds began and a test found it closed.
static_assert(detail::hours_into(1'798'132'833) >= 11 && detail::hours_into(1'798'132'833) <= 18);

/// The market's trading day as lines of a seed file.
inline std::string open_all_day() {
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
  return "closed_seconds = 1\npre_open_seconds = 1\ncontinuous_seconds = " +
         std::to_string(open_day(now)) + "\nclosing_call_seconds = 1\nclosing_cutoff_seconds = 0\n";
}

}  // namespace dse::test
