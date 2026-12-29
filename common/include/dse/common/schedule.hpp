#pragma once

#include <array>
#include <cstdint>

/// A market's trading day (§ Market rules): its phases and when each begins and
/// ends. The engine runs by it, and the data service tells by it which
/// trading day a trade belongs to.
namespace dse::trading {

/// Where a market, or one of its symbols, is in the trading day (§ Market rules).
/// The values are the wire's (idl/common.idl).
enum class Phase : std::uint8_t {
  closed,
  pre_open,
  continuous,
  closing_call,
  /// One symbol, after a limit state that did not clear: reopens with a cross.
  paused,
  /// One symbol or the market, by an operator: no automatic end.
  halted,
};

enum class ScheduleKind : std::uint8_t {
  /// A whole trading day in a repeating cycle of wall-clock time.
  compressed,
  /// US Eastern time, Monday to Friday, less the holidays.
  real,
};

inline constexpr std::int64_t kNanosecondsPerSecond = 1'000'000'000;

/// A market's trading day (§ Market rules): how long each phase lasts. Times
/// everywhere else are nanoseconds since the Unix epoch, the sequencer's
/// stamp; a schedule is in seconds.
struct Schedule {
  ScheduleKind kind = ScheduleKind::compressed;
  std::int64_t closed_seconds = 3600;
  std::int64_t pre_open_seconds = 1800;
  std::int64_t continuous_seconds = 22'800;
  std::int64_t closing_call_seconds = 600;
  /// At-the-close orders are taken, and may be cancelled, until this long before the closing cross.
  std::int64_t closing_cutoff_seconds = 120;
  /// Days without trading under the real schedule, as yyyymmdd; the first `holiday_count` count.
  std::array<std::uint32_t, 64> holidays{};
  std::size_t holiday_count = 0;
};

/// The phase the schedule puts a moment in, and that phase's bounds.
struct PhaseWindow {
  /// `closed`, `pre_open`, `continuous` or `closing_call`.
  Phase phase = Phase::closed;
  /// The phase lasts from `begin` until just before `end`.
  std::int64_t begin = 0;
  std::int64_t end = 0;
  /// Counts trading days: the same for a day's closed phase (which comes
  /// first), its pre-open, its continuous trading and its closing call. Under
  /// the compressed schedule, the number of the cycle; under the real one,
  /// the Eastern calendar date of the session as days since 1970-01-01.
  std::int64_t trading_day = 0;

  friend bool operator==(const PhaseWindow&, const PhaseWindow&) = default;
};

/// The phase at `time`.
///
/// Compressed: the cycle is closed, pre-open, continuous, closing call, and
/// cycles are counted from the epoch, so every engine with the same schedule
/// is in the same phase at the same moment.
///
/// Real: continuous trading starts at 09:30 Eastern on every weekday that is
/// not a holiday, pre-open ends there, and the closing call follows
/// continuous trading (with the default lengths, 09:20, 09:30 to 15:50, and
/// the close at 16:00). Everything else is the closed phase of the next
/// trading day. Eastern time follows the United States' daylight-saving rule
/// in force since 2007.
[[nodiscard]] PhaseWindow phase_at(const Schedule& schedule, std::int64_t time) noexcept;

/// When a pre-open's opening cross happens (§ Market rules): at a moment in its last
/// 15 seconds that nobody is told beforehand, yet fixed by the trading day
/// and the market, so that a replay of the journal finds it again.
[[nodiscard]] std::int64_t opening_cross_time(const PhaseWindow& pre_open,
                                              std::uint16_t market_id) noexcept;

}  // namespace dse::trading
