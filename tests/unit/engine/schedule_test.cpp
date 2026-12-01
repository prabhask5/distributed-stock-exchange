#include <gtest/gtest.h>

#include <chrono>

#include "dse/engine/schedule.hpp"

namespace dse::engine {
namespace {

using namespace std::chrono_literals;  // NOLINT(google-build-using-namespace)

/// A UTC date and time of day as the engine's time.
std::int64_t utc(std::chrono::year_month_day date, std::chrono::seconds time_of_day) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::sys_days(date).time_since_epoch() + time_of_day)
      .count();
}

std::int64_t days_of(std::chrono::year_month_day date) {
  return std::chrono::sys_days(date).time_since_epoch().count();
}

constexpr std::int64_t kSecond = kNanosecondsPerSecond;
constexpr std::int64_t kMinute = 60 * kSecond;

TEST(CompressedSchedule, ADayIsClosedPreOpenContinuousClosingCallInAFourHourCycle) {
  const Schedule schedule;
  const std::int64_t cycle = 240 * kMinute;
  // The tenth cycle since the epoch.
  const std::int64_t start = 10 * cycle;
  EXPECT_EQ(phase_at(schedule, start),
            (PhaseWindow{Phase::closed, start, start + (20 * kMinute), 10}));
  EXPECT_EQ(phase_at(schedule, start + (20 * kMinute) - 1).phase, Phase::closed);
  EXPECT_EQ(phase_at(schedule, start + (20 * kMinute)),
            (PhaseWindow{Phase::pre_open, start + (20 * kMinute), start + (30 * kMinute), 10}));
  EXPECT_EQ(phase_at(schedule, start + (100 * kMinute)),
            (PhaseWindow{Phase::continuous, start + (30 * kMinute), start + (230 * kMinute), 10}));
  EXPECT_EQ(phase_at(schedule, start + (239 * kMinute) + (59 * kSecond)),
            (PhaseWindow{Phase::closing_call, start + (230 * kMinute), start + cycle, 10}));
  EXPECT_EQ(phase_at(schedule, start + cycle).phase, Phase::closed);
  EXPECT_EQ(phase_at(schedule, start + cycle).trading_day, 11);
}

TEST(CompressedSchedule, EveryMomentIsInExactlyThePhaseWhoseBoundsHoldIt) {
  Schedule schedule;
  schedule.closed_seconds = 7;
  schedule.pre_open_seconds = 3;
  schedule.continuous_seconds = 11;
  schedule.closing_call_seconds = 2;
  PhaseWindow previous = phase_at(schedule, -100 * kSecond);
  for (std::int64_t second = -100; second < 200; ++second) {
    const PhaseWindow window = phase_at(schedule, (second * kSecond) + 500);
    ASSERT_LE(window.begin, second * kSecond);
    ASSERT_GT(window.end, second * kSecond);
    if (window != previous) {
      ASSERT_EQ(window.begin, previous.end) << "phases follow on without a gap";
      ASSERT_GE(window.trading_day, previous.trading_day);
    }
    previous = window;
  }
}

TEST(RealSchedule, AWinterWeekdayOpensAtHalfPastNineEasternStandardTime) {
  Schedule schedule;
  schedule.kind = ScheduleKind::real;
  schedule.continuous_seconds = (6 * 3600) + (20 * 60);
  // Wednesday 13 January 2027: Eastern is UTC-5, so 09:30 is 14:30 UTC.
  const std::chrono::year_month_day day = 2027y / 1 / 13;
  const PhaseWindow pre_open = phase_at(schedule, utc(day, 14h + 25min));
  EXPECT_EQ(pre_open.phase, Phase::pre_open);
  EXPECT_EQ(pre_open.begin, utc(day, 14h + 20min));
  EXPECT_EQ(pre_open.end, utc(day, 14h + 30min));
  EXPECT_EQ(pre_open.trading_day, days_of(day));

  const PhaseWindow continuous = phase_at(schedule, utc(day, 14h + 30min));
  EXPECT_EQ(continuous.phase, Phase::continuous);
  EXPECT_EQ(continuous.end, utc(day, 20h + 50min)) << "15:50 Eastern";

  const PhaseWindow call = phase_at(schedule, utc(day, 20h + 55min));
  EXPECT_EQ(call.phase, Phase::closing_call);
  EXPECT_EQ(call.end, utc(day, 21h)) << "the close at 16:00 Eastern";

  const PhaseWindow closed = phase_at(schedule, utc(day, 21h));
  EXPECT_EQ(closed.phase, Phase::closed);
  EXPECT_EQ(closed.begin, utc(day, 21h));
  EXPECT_EQ(closed.end, utc(2027y / 1 / 14, 14h + 20min));
  EXPECT_EQ(closed.trading_day, days_of(2027y / 1 / 14)) << "the closed phase starts the next day";
}

TEST(RealSchedule, InSummerEasternIsFourHoursBehindAndTheChangeIsOnTheSecondSundayOfMarch) {
  Schedule schedule;
  schedule.kind = ScheduleKind::real;
  // Friday 12 March 2027 is standard time; Monday 15 March is daylight time.
  EXPECT_EQ(phase_at(schedule, utc(2027y / 3 / 12, 14h + 30min)).begin,
            utc(2027y / 3 / 12, 14h + 30min));
  const PhaseWindow monday = phase_at(schedule, utc(2027y / 3 / 15, 13h + 30min));
  EXPECT_EQ(monday.phase, Phase::continuous);
  EXPECT_EQ(monday.begin, utc(2027y / 3 / 15, 13h + 30min)) << "09:30 Eastern daylight time";
  // And back on the first Sunday of November: Monday 8 November 2027 opens at 14:30 UTC.
  EXPECT_EQ(phase_at(schedule, utc(2027y / 11 / 5, 13h + 30min)).phase, Phase::continuous);
  EXPECT_EQ(phase_at(schedule, utc(2027y / 11 / 8, 13h + 30min)).phase, Phase::closed);
  EXPECT_EQ(phase_at(schedule, utc(2027y / 11 / 8, 14h + 30min)).phase, Phase::continuous);
}

TEST(RealSchedule, WeekendsAndHolidaysAreClosedUntilTheNextTradingDaysPreOpen) {
  Schedule schedule;
  schedule.kind = ScheduleKind::real;
  schedule.continuous_seconds = (6 * 3600) + (20 * 60);
  // Friday 15 January 2027; Monday 18 January is a holiday in this calendar.
  schedule.holidays.at(0) = 20270118;
  schedule.holiday_count = 1;
  const std::int64_t friday_close = utc(2027y / 1 / 15, 21h);
  const std::int64_t tuesday_pre_open = utc(2027y / 1 / 19, 14h + 20min);
  for (const std::int64_t moment : {friday_close, utc(2027y / 1 / 16, 15h), utc(2027y / 1 / 17, 3h),
                                    utc(2027y / 1 / 18, 15h), tuesday_pre_open - 1}) {
    const PhaseWindow window = phase_at(schedule, moment);
    EXPECT_EQ(window.phase, Phase::closed);
    EXPECT_EQ(window.begin, friday_close);
    EXPECT_EQ(window.end, tuesday_pre_open);
    EXPECT_EQ(window.trading_day, days_of(2027y / 1 / 19));
  }
  EXPECT_EQ(phase_at(schedule, tuesday_pre_open).phase, Phase::pre_open);
  // Without the holiday the Monday trades.
  schedule.holiday_count = 0;
  EXPECT_EQ(phase_at(schedule, utc(2027y / 1 / 18, 15h)).phase, Phase::continuous);
}

TEST(RealSchedule, EarlyOnATradingDayIsStillTheClosedPhaseBeforeItsPreOpen) {
  Schedule schedule;
  schedule.kind = ScheduleKind::real;
  const PhaseWindow window = phase_at(schedule, utc(2027y / 1 / 13, 8h));
  EXPECT_EQ(window.phase, Phase::closed);
  EXPECT_EQ(window.end, utc(2027y / 1 / 13, 14h + 20min));
  EXPECT_EQ(window.trading_day, days_of(2027y / 1 / 13));
}

}  // namespace
}  // namespace dse::engine
