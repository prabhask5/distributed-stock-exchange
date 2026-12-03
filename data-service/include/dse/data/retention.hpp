#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include "dse/data/database.hpp"

/// What the data service lets go of (spec 06, "Retention"): guest accounts
/// nobody has used for a while, sessions nobody has used for longer, and
/// market history older than it is asked to keep. Without it a public
/// exchange's database only grows.
namespace dse::data {

inline constexpr std::int64_t kDay = 86'400'000'000'000;
/// The first pass is this long after the service starts, and then one every hour.
inline constexpr std::int64_t kFirstPruneAfter = 60'000'000'000;
inline constexpr std::int64_t kPruneEvery = 3'600'000'000'000;

struct RetentionOptions {
  /// A guest account not used for this long is deleted, with its orders,
  /// executions and credentials.
  std::int64_t guest_idle = 30 * kDay;
  /// Prints, candles and day statistics older than this are deleted.
  std::int64_t history = 365 * kDay;
  /// Candles of one second are kept this long.
  std::int64_t second_candles = 2 * kDay;
  /// Guest accounts deleted in one go at most: the writer has other work.
  std::int64_t guests_at_once = 200;
};

struct Pruned {
  std::int64_t sessions = 0;
  std::int64_t guests = 0;
  std::int64_t prints = 0;
  std::int64_t candles = 0;

  friend bool operator==(const Pruned&, const Pruned&) = default;
};

/// One pass, at `now` (Unix nanoseconds), in the caller's transaction.
///
/// A guest is idle when nothing of it is newer than `guest_idle`: when it
/// was last seen, when any of its credentials was made or last used, its
/// last execution. One that still has an order open, or that a gateway
/// holds, is left: its orders are the engines' to end. A guest that was
/// merged into a GitHub account stays for good: its trades are that
/// account's. Executions and orders of other accounts are never deleted:
/// balances are what the executions add up to.
[[nodiscard]] std::expected<Pruned, std::string> prune(Database& database, std::int64_t now,
                                                       const RetentionOptions& options);

}  // namespace dse::data
