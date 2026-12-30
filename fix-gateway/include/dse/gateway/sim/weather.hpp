#pragma once

#include <cstdint>
#include <string_view>

/// What the whole market is like for days on end (§ Simulator, "The weather"), and what the
/// invented central bank makes of it (§ News, "The central bank"). A function of the trading day:
/// every gateway works out the same, and one that begins in the middle goes on where it was.
namespace dse::gateway::sim {

enum class Climate : std::uint8_t { calm, lively, boom, slump, crash };

struct Weather {
  Climate climate = Climate::calm;
  /// How much more than on an ordinary day the prices move.
  double nerves = 1;
  /// Where most of those who trade the whole market lean, from -1 (sell) to 1.
  double lean = 0;
  /// Of a day on which it breaks: when, as a share of its continuous trading; 0 on any other.
  double breaks_at = 0;
};

[[nodiscard]] Weather weather_of(std::int64_t trading_day) noexcept;

/// The invented economy as it is known on a day, in hundredths of a percent.
struct Economy {
  /// How fast prices in the shops rise, and how many are out of work.
  std::int64_t inflation = 200;
  std::int64_t unemployment = 450;
  /// The central bank's rate, and what it was until its last meeting.
  std::int64_t rate = 300;
  std::int64_t before = 300;
  /// The bank meets on this day.
  bool meets = false;
};

/// The bank meets every sixth trading day, and goes by a rule that real ones are described with:
/// the rate it wants is its neutral one, more for inflation above 2 % and less for people out of
/// work, and it goes there in steps of a quarter percent, at most three at once.
[[nodiscard]] Economy economy_of(std::int64_t trading_day) noexcept;

}  // namespace dse::gateway::sim
