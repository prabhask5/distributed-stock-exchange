#include "dse/world/weather.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <map>

// § Simulator, "The weather", and § News, "The central bank".

namespace dse::world {
namespace {

TEST(Weather, ADayIsTheSameWheneverItIsAskedAbout) {
  for (const std::int64_t day : {20'800LL, 62'000LL, 9'223'646LL}) {
    const Weather one = weather_of(day);
    const Weather other = weather_of(day);
    EXPECT_EQ(one.climate, other.climate);
    EXPECT_EQ(one.nerves, other.nerves);
    EXPECT_EQ(one.lean, other.lean);
    EXPECT_EQ(economy_of(day).rate, economy_of(day).rate);
  }
}

TEST(Weather, MostDaysAreCalmAndNowAndThenItBreaks) {
  constexpr int kDays = 20'000;
  std::map<Climate, int> days;
  for (std::int64_t day = 60'000; day < 60'000 + kDays; ++day) {
    const Weather weather = weather_of(day);
    ++days[weather.climate];
    EXPECT_GT(weather.nerves, 0.2);
    EXPECT_LT(weather.nerves, 6);
    EXPECT_LE(std::abs(weather.lean), 1);
    EXPECT_EQ(weather.breaks_at > 0, weather.climate == Climate::crash);
  }
  EXPECT_GT(days[Climate::calm], kDays / 4);
  EXPECT_GT(days[Climate::boom], kDays / 40);
  EXPECT_GT(days[Climate::slump], kDays / 40);
  EXPECT_GT(days[Climate::crash], kDays / 600);
  EXPECT_LT(days[Climate::crash], kDays / 120);
}

TEST(Economy, TheBankMovesInStepsWhenItMeetsAndAtNoOtherTime) {
  std::int64_t rate = economy_of(60'000).rate;
  int meetings = 0;
  int moves = 0;
  std::int64_t lowest = rate;
  std::int64_t highest = rate;
  // Over the border of a thousand days too, where the days are gone through from another one.
  for (std::int64_t day = 60'001; day < 66'000; ++day) {
    const Economy economy = economy_of(day);
    if (economy.meets) {
      ++meetings;
      EXPECT_EQ(economy.before, rate) << day;
      EXPECT_EQ(std::abs(economy.rate - rate) % 25, 0) << day;
      EXPECT_LE(std::abs(economy.rate - rate), 75) << day;
      moves += economy.rate != rate ? 1 : 0;
    } else {
      EXPECT_EQ(economy.rate, rate) << day;
    }
    rate = economy.rate;
    lowest = std::min(lowest, rate);
    highest = std::max(highest, rate);
    EXPECT_GT(economy.inflation, -200);
    EXPECT_LT(economy.inflation, 1'300);
  }
  EXPECT_EQ(meetings, 999);
  EXPECT_GT(moves, 150);
  EXPECT_LT(moves, 900);
  EXPECT_GE(lowest, 0);
  EXPECT_LT(lowest, 200) << "money is cheap sometimes";
  EXPECT_GT(highest, 450) << "and dear at others";
}

}  // namespace
}  // namespace dse::world
