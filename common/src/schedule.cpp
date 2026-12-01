#include "dse/common/schedule.hpp"

#include <algorithm>
#include <chrono>

namespace dse::trading {

namespace {

using std::chrono::days;
using std::chrono::sys_days;

constexpr std::int64_t kSecondsPerDay = 86'400;
constexpr std::int64_t kSecondsPerHour = 3600;
constexpr std::int64_t kOpenSecondOfDay = (9 * 3600) + (30 * 60);  // 09:30

/// Floor division: for times before the epoch too.
constexpr std::int64_t floor_div(std::int64_t value, std::int64_t divisor) noexcept {
  return (value / divisor) - ((value % divisor != 0 && (value < 0) != (divisor < 0)) ? 1 : 0);
}

/// The n-th `weekday` of a month, as days since the epoch.
std::int64_t nth_weekday(std::chrono::year year, std::chrono::month month, unsigned n,
                         std::chrono::weekday weekday) noexcept {
  return sys_days(year / month / weekday[n]).time_since_epoch().count();
}

/// Seconds to add to UTC for Eastern time at `utc_seconds`: -4 h from the
/// second Sunday of March at 02:00 standard time to the first Sunday of
/// November at 02:00 daylight time, -5 h otherwise.
std::int64_t eastern_offset(std::int64_t utc_seconds) noexcept {
  const sys_days day{days{floor_div(utc_seconds, kSecondsPerDay)}};
  const std::chrono::year year = std::chrono::year_month_day{day}.year();
  const std::int64_t starts =
      (nth_weekday(year, std::chrono::March, 2, std::chrono::Sunday) * kSecondsPerDay) +
      (7 * kSecondsPerHour);
  const std::int64_t ends =
      (nth_weekday(year, std::chrono::November, 1, std::chrono::Sunday) * kSecondsPerDay) +
      (6 * kSecondsPerHour);
  return utc_seconds >= starts && utc_seconds < ends ? -4 * kSecondsPerHour : -5 * kSecondsPerHour;
}

/// The UTC second at which Eastern local second-of-day `second` of local day `day` falls.
std::int64_t eastern_to_utc(std::int64_t day, std::int64_t second) noexcept {
  const std::int64_t local = (day * kSecondsPerDay) + second;
  // The offset at about that moment; sessions are nowhere near the 02:00 changes.
  return local - eastern_offset(local + (5 * kSecondsPerHour));
}

bool trades_on(const Schedule& schedule, std::int64_t day) noexcept {
  const sys_days date{days{day}};
  const std::chrono::weekday weekday{date};
  if (weekday == std::chrono::Saturday || weekday == std::chrono::Sunday) {
    return false;
  }
  const std::chrono::year_month_day ymd{date};
  const std::uint32_t yyyymmdd =
      (static_cast<std::uint32_t>(static_cast<int>(ymd.year())) * 10'000) +
      (static_cast<unsigned>(ymd.month()) * 100) + static_cast<unsigned>(ymd.day());
  const auto* const end = schedule.holidays.begin() + schedule.holiday_count;
  return std::find(schedule.holidays.begin(), end, yyyymmdd) == end;
}

PhaseWindow compressed(const Schedule& schedule, std::int64_t seconds) noexcept {
  const std::int64_t cycle = schedule.closed_seconds + schedule.pre_open_seconds +
                             schedule.continuous_seconds + schedule.closing_call_seconds;
  PhaseWindow window;
  window.trading_day = floor_div(seconds, cycle);
  const std::int64_t start = window.trading_day * cycle;
  const std::int64_t into = seconds - start;
  std::int64_t begin = 0;
  for (const auto& [phase, length] :
       {std::pair{Phase::closed, schedule.closed_seconds},
        std::pair{Phase::pre_open, schedule.pre_open_seconds},
        std::pair{Phase::continuous, schedule.continuous_seconds},
        std::pair{Phase::closing_call, schedule.closing_call_seconds}}) {
    if (into < begin + length) {
      window.phase = phase;
      window.begin = start + begin;
      window.end = start + begin + length;
      break;
    }
    begin += length;
  }
  return window;
}

PhaseWindow real(const Schedule& schedule, std::int64_t seconds) noexcept {
  // The session of an Eastern calendar day: [pre_open, open, call, close) in UTC seconds.
  const auto session = [&](std::int64_t day) {
    const std::int64_t open = eastern_to_utc(day, kOpenSecondOfDay);
    const std::int64_t call = open + schedule.continuous_seconds;
    return std::array<std::int64_t, 4>{open - schedule.pre_open_seconds, open, call,
                                       call + schedule.closing_call_seconds};
  };
  const std::int64_t today = floor_div(seconds + eastern_offset(seconds), kSecondsPerDay);

  PhaseWindow window;
  if (trades_on(schedule, today)) {
    const std::array<std::int64_t, 4> bounds = session(today);
    const std::array<Phase, 3> phases{Phase::pre_open, Phase::continuous, Phase::closing_call};
    for (std::size_t i = 0; i < phases.size(); ++i) {
      if (seconds >= bounds.at(i) && seconds < bounds.at(i + 1)) {
        window.phase = phases.at(i);
        window.begin = bounds.at(i);
        window.end = bounds.at(i + 1);
        window.trading_day = today;
        return window;
      }
    }
  }
  // Closed: from the last session's close to the next session's pre-open.
  std::int64_t next = today;
  while (!trades_on(schedule, next) || session(next).at(0) <= seconds) {
    ++next;
  }
  std::int64_t previous = next - 1;
  while (!trades_on(schedule, previous)) {
    --previous;
  }
  window.phase = Phase::closed;
  window.begin = session(previous).at(3);
  window.end = session(next).at(0);
  window.trading_day = next;
  return window;
}

}  // namespace

std::int64_t opening_cross_time(const PhaseWindow& pre_open, std::uint16_t market_id) noexcept {
  constexpr std::int64_t kLast = 15 * kNanosecondsPerSecond;
  const std::int64_t span = std::min(kLast, pre_open.end - pre_open.begin);
  // Scattered over the span by the day and the market (the 64-bit finalizer of MurmurHash3).
  std::uint64_t scatter = (static_cast<std::uint64_t>(pre_open.trading_day) << 16U) ^ market_id;
  scatter ^= scatter >> 33U;
  scatter *= 0xff51afd7ed558ccdULL;
  scatter ^= scatter >> 33U;
  scatter *= 0xc4ceb9fe1a85ec53ULL;
  scatter ^= scatter >> 33U;
  return pre_open.end - static_cast<std::int64_t>(scatter % static_cast<std::uint64_t>(span));
}

PhaseWindow phase_at(const Schedule& schedule, std::int64_t time) noexcept {
  const std::int64_t seconds = floor_div(time, kNanosecondsPerSecond);
  PhaseWindow window =
      schedule.kind == ScheduleKind::real ? real(schedule, seconds) : compressed(schedule, seconds);
  window.begin *= kNanosecondsPerSecond;
  window.end *= kNanosecondsPerSecond;
  return window;
}

}  // namespace dse::trading
