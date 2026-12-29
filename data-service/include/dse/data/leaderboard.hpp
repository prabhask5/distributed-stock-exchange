#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "dse/data/database.hpp"

/// Human accounts by return (§ Product and § Data service): over the current trading day
/// and since each was made.
namespace dse::data {

/// How often the board is worked out: 10 s, in nanoseconds.
inline constexpr std::int64_t kLeaderboardEvery = 10'000'000'000;

enum class Period : std::uint8_t { day = 0, all = 1, week = 2, month = 3 };

struct Ranked {
  /// From 1; 0 for an account that is not on the board.
  std::int64_t rank = 0;
  std::int64_t account_id = 0;
  std::string display_name;
  /// `guest` or `github`.
  std::string kind;
  std::int64_t equity = 0;
  /// Hundredths of a percent.
  std::int64_t return_bp = 0;

  friend bool operator==(const Ranked&, const Ranked&) = default;
};

struct Board {
  std::vector<Ranked> rows;
  Ranked own;
  std::int64_t accounts = 0;
  std::int64_t computed_at = 0;
};

/// Works the board out at `now`, inside a transaction of the caller's.
///
/// On it are the guest and GitHub accounts that someone can use and that
/// have traded. An account's equity is its cash and its positions at each
/// symbol's last price (the previous close until it trades today, the
/// reference price until it ever has). Its return since it was made is
/// measured against its starting balance (and those of the guests merged
/// into it); its return over the day against its equity at the first
/// working-out of the trading day, which is the day of the market with the
/// lowest id; and that over the last 7 and 30 days against its last mark from
/// before then (`fortunes.hpp`), or what it started with if it is younger.
[[nodiscard]] std::expected<void, std::string> refresh_leaderboard(Database& database,
                                                                   std::int64_t now);

/// The first `limit` of the board as last worked out, and `account_id`'s own place.
[[nodiscard]] std::expected<Board, std::string> leaderboard(Database& database, Period period,
                                                            std::int64_t account_id,
                                                            std::int64_t limit);

}  // namespace dse::data
