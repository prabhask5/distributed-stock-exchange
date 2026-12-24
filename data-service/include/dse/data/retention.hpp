#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include "dse/data/database.hpp"

/// What the data service lets go of (spec 06, "Retention"): guest accounts
/// nobody has used for a while, sessions nobody has used for longer, market
/// history older than it is asked to keep, and what the simulated traders did
/// some hours ago. Without it a public exchange's database only grows, by
/// gigabytes a day.
namespace dse::data {

inline constexpr std::int64_t kDay = 86'400'000'000'000;
inline constexpr std::int64_t kHour = kDay / 24;
/// The first pass is this long after the service starts, and then one every hour.
inline constexpr std::int64_t kFirstPruneAfter = 60'000'000'000;
inline constexpr std::int64_t kPruneEvery = 3'600'000'000'000;
/// A trim is this long after the one before, or the shorter time while there is more to do.
inline constexpr std::int64_t kTrimEvery = 10'000'000'000;
inline constexpr std::int64_t kTrimOnAfter = 1'000'000'000;

struct RetentionOptions {
  /// A guest account not used for this long is deleted, with its orders,
  /// executions and credentials.
  std::int64_t guest_idle = 30 * kDay;
  /// Candles and day statistics older than this are deleted.
  std::int64_t history = 365 * kDay;
  /// Candles of one second are kept this long.
  std::int64_t second_candles = 2 * kDay;
  /// Prints are kept this long.
  std::int64_t prints = 7 * kDay;
  /// The simulated traders' executions, and their orders that are over.
  std::int64_t bots = 6 * kHour;
  /// Rows of each kind a trim deletes at most: recording waits meanwhile.
  std::int64_t rows_at_once = 5'000;
  /// Guest accounts deleted in one go at most: the writer has other work.
  std::int64_t guests_at_once = 200;
};

struct Pruned {
  std::int64_t sessions = 0;
  std::int64_t guests = 0;
  std::int64_t days = 0;

  friend bool operator==(const Pruned&, const Pruned&) = default;
};

/// One pass, at `now` (Unix nanoseconds), in the caller's transaction: idle guests, sessions
/// and day statistics.
///
/// A guest is idle when nothing of it is newer than `guest_idle`: when it
/// was last seen, when any of its credentials was made or last used, its
/// last execution. One that still has an order open, or that a gateway
/// holds, is left: its orders are the engines' to end. A guest that was
/// merged into a GitHub account stays for good: its trades are that
/// account's. Executions and orders of people's accounts are never deleted
/// but with the account: balances are what the executions add up to.
[[nodiscard]] std::expected<Pruned, std::string> prune(Database& database, std::int64_t now,
                                                       const RetentionOptions& options);

struct Trimmed {
  std::int64_t executions = 0;
  std::int64_t orders = 0;
  std::int64_t prints = 0;
  std::int64_t candles = 0;
  /// `rows_at_once` was reached: there is more to let go of.
  bool more = false;

  friend bool operator==(const Trimmed&, const Trimmed&) = default;
};

/// What comes in all day long, let go of a little at a time, in the caller's
/// transaction: the simulated traders' executions, and with an order's last one
/// the order; prints; candles. The oldest go first. What a bot's executions came
/// to is kept (`let_go_cash`, `let_go_shares`), so its balances still add up.
[[nodiscard]] std::expected<Trimmed, std::string> trim(Database& database, std::int64_t now,
                                                       const RetentionOptions& options);

}  // namespace dse::data
