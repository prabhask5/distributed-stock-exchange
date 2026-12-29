#include <gtest/gtest.h>

#include "dse/engine/bands.hpp"

namespace dse::engine {
namespace {

// Prices in ticks of 1/10,000 dollar: $10.00 is 100'000.

TEST(Bands, AboveThreeDollarsTheWidthIsFiveOrTenPercentByTier) {
  EXPECT_EQ(band_width(100'000, 1, false), 5'000);
  EXPECT_EQ(band_width(100'000, 2, false), 10'000);
  EXPECT_EQ(band_width(30'001, 1, false), 1'500) << "just above $3.00 (rounded down to a tick)";
}

TEST(Bands, FromSeventyFiveCentsToThreeDollarsTheWidthIsTwentyPercentForEveryTier) {
  EXPECT_EQ(band_width(30'000, 1, false), 6'000) << "$3.00 itself";
  EXPECT_EQ(band_width(30'000, 2, false), 6'000);
  EXPECT_EQ(band_width(7'500, 1, false), 1'500) << "$0.75 itself";
}

TEST(Bands, BelowSeventyFiveCentsTheWidthIsTheLesserOfFifteenCentsAndSeventyFivePercent) {
  EXPECT_EQ(band_width(7'499, 1, false), 1'500) << "75 % would be more than $0.15";
  EXPECT_EQ(band_width(2'000, 1, false), 1'500) << "75 % of $0.20 is exactly $0.15";
  EXPECT_EQ(band_width(1'000, 1, false), 750) << "75 % of $0.10";
}

TEST(Bands, TheWidthDoublesAtTheStartAndEndOfContinuousTradingAndAnOperatorCanSetIt) {
  EXPECT_EQ(band_width(100'000, 1, true), 10'000);
  EXPECT_EQ(band_width(5'000, 1, true), 3'000);
  // 2.50 %, in hundredths of a percent.
  EXPECT_EQ(band_width(100'000, 1, false, 250), 2'500);
  EXPECT_EQ(band_width(100'000, 2, true, 250), 5'000);
}

TEST(Bands, TheEdgesAreOnTheTickAndInsideTheWidth) {
  const Instrument acme = make_instrument("ACME", 100'000);
  EXPECT_EQ(bands_around(acme, 100'000, 5'000), (Bands{95'000, 105'000}));
  // $10.03 ± 5 % is 9.5285 to 10.5315: the cents inside that.
  EXPECT_EQ(bands_around(acme, 100'300, 5'015), (Bands{95'300, 105'300}));
}

TEST(Bands, ABandThatCrossesADollarUsesTheTickOnEachSide) {
  const Instrument penny = make_instrument("PENNY", 9'000);
  // $0.90 ± 20 %: 0.72 to 1.08; below a dollar the tick is $0.0001, above it a cent.
  EXPECT_EQ(bands_around(penny, 9'000, 1'800), (Bands{7'200, 10'800}));
  // $0.9955 ± 20 % is 0.7964 to 1.1946: the upper edge falls back to $1.19.
  EXPECT_EQ(bands_around(penny, 9'955, 1'991), (Bands{7'964, 11'900}));
}

TEST(Bands, TheLowerBandIsNeverBelowTheSmallestPrice) {
  const Instrument penny = make_instrument("PENNY", 5'000);
  EXPECT_EQ(bands_around(penny, 100, 1'500).lower, 1);
  EXPECT_EQ(bands_around(penny, 100, 75), (Bands{25, 175}));
}

TEST(SessionTime, ASessionIsSixAndAHalfHoursWhateverTheWallClockTakes) {
  Schedule real;
  real.kind = ScheduleKind::real;
  real.continuous_seconds = 22'800;  // 6 h 20 min
  real.closing_call_seconds = 600;
  EXPECT_EQ(wall_time(real, 15), 15 * kNanosecondsPerSecond);
  EXPECT_EQ(wall_time(real, 300), 300 * kNanosecondsPerSecond);

  // The default compressed day has a session as long as a real one.
  Schedule compressed;
  EXPECT_EQ(wall_time(compressed, 300), 300 * kNanosecondsPerSecond);
  // One of 210 minutes of wall clock for 390 of session.
  compressed.continuous_seconds = 12'000;
  compressed.closing_call_seconds = 600;
  EXPECT_EQ(wall_time(compressed, kSessionSeconds), 12'600 * kNanosecondsPerSecond);
  EXPECT_EQ(wall_time(compressed, 13), 7 * kNanosecondsPerSecond);
}

}  // namespace
}  // namespace dse::engine
