#include "dse/world/weather.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dse::world {
namespace {

/// The trading day from which the days are gone through to know what one is like: the same one for
/// a thousand days on end, and so long before the first of them that what it began with is
/// forgotten. So a day is the same whenever it is asked about, and is soon worked out however many
/// there have been.
[[nodiscard]] constexpr std::int64_t first_day_for(std::int64_t trading_day) noexcept {
  constexpr std::int64_t kBlock = 1'024;
  return ((trading_day / kBlock) - 1) * kBlock;
}
constexpr std::int64_t kMeetsEvery = 6;

[[nodiscard]] constexpr std::uint64_t mixed(std::uint64_t value) noexcept {
  value += 0x9E3779B97F4A7C15ULL;
  value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
  return value ^ (value >> 31U);
}

/// A number from 0 to 1 that is a day's own, one for each `what`.
[[nodiscard]] double draw(std::int64_t day, std::uint64_t what) noexcept {
  return static_cast<double>(mixed(mixed(static_cast<std::uint64_t>(day)) ^ (what * 0x5BD1E995U)) >>
                             11U) *
         0x1.0p-53;
}

[[nodiscard]] double normal(std::int64_t day, std::uint64_t what) noexcept {
  return std::sqrt(-2 * std::log(std::max(draw(day, what), 1e-12))) *
         std::cos(2 * std::numbers::pi * draw(day, what + 100));
}

/// What follows a day of a kind: each stays for a while, and a crash comes out of a slump or a
/// boom, for one day.
[[nodiscard]] Climate after(Climate climate, double chance) noexcept {
  switch (climate) {
    case Climate::calm:
      return chance < 0.86 ? Climate::calm : chance < 0.95 ? Climate::lively : Climate::boom;
    case Climate::lively:
      return chance < 0.70   ? Climate::lively
             : chance < 0.82 ? Climate::calm
             : chance < 0.90 ? Climate::boom
             : chance < 0.995 ? Climate::slump
                             : Climate::crash;
    case Climate::boom:
      return chance < 0.84 ? Climate::boom : chance < 0.992 ? Climate::lively : Climate::crash;
    case Climate::slump:
      return chance < 0.80 ? Climate::slump : chance < 0.988 ? Climate::lively : Climate::crash;
    case Climate::crash:
      return chance < 0.75 ? Climate::slump : Climate::lively;
  }
  return Climate::calm;
}

}  // namespace

Weather weather_of(std::int64_t trading_day) noexcept {
  Climate climate = Climate::calm;
  for (std::int64_t day = first_day_for(trading_day); day <= trading_day; ++day) {
    climate = after(climate, draw(day, 1));
  }
  Weather weather{.climate = climate};
  // No two calm days are quite as calm.
  const double own = std::exp(0.18 * normal(trading_day, 2));
  const double bias = 0.35 * normal(trading_day, 3);
  switch (climate) {
    case Climate::calm:
      weather.nerves = 0.75 * own;
      weather.lean = 0.08 + bias;
      break;
    case Climate::lively:
      weather.nerves = 1.15 * own;
      weather.lean = bias * 1.4;
      break;
    case Climate::boom:
      weather.nerves = 1.0 * own;
      weather.lean = 0.45 + bias;
      break;
    case Climate::slump:
      weather.nerves = 1.7 * own;
      weather.lean = -0.4 + (bias * 1.6);
      break;
    case Climate::crash:
      weather.nerves = 2.4 * own;
      weather.lean = -0.6;
      weather.breaks_at = 0.1 + (0.6 * draw(trading_day, 4));
      break;
  }
  weather.lean = std::clamp(weather.lean, -1.0, 1.0);
  return weather;
}

Economy economy_of(std::int64_t trading_day) noexcept {
  // Inflation and unemployment go back to where they usually are, slowly, and are pushed from it;
  // a high rate lowers the one and raises the other, months later.
  double inflation = 220;
  double unemployment = 450;
  Economy known;
  for (std::int64_t day = first_day_for(trading_day); day <= trading_day; ++day) {
    const auto tight = static_cast<double>(known.rate - 300);
    inflation += (0.02 * (220 - inflation)) - (0.012 * tight) + (14 * normal(day, 11));
    unemployment += (0.02 * (450 - unemployment)) + (0.008 * tight) + (9 * normal(day, 12));
    inflation = std::clamp(inflation, -150.0, 1'200.0);
    unemployment = std::clamp(unemployment, 250.0, 1'200.0);
    known.meets = day % kMeetsEvery == 0;
    if (!known.meets) {
      continue;
    }
    const double wanted =
        300 + (1.5 * (inflation - 200)) - (unemployment - 450);
    known.before = known.rate;
    constexpr double kStep = 25;
    const double steps = std::clamp(
        std::round((wanted - static_cast<double>(known.rate)) * 0.4 / kStep), -3.0, 3.0);
    known.rate = std::clamp<std::int64_t>(known.rate + static_cast<std::int64_t>(steps * kStep), 0,
                                          1'500);
  }
  known.inflation = std::llround(inflation);
  known.unemployment = std::llround(unemployment);
  return known;
}

}  // namespace dse::world
