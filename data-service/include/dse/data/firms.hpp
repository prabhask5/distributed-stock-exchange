#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "dse/data/database.hpp"

/// What the simulated traders do over a trading day, and how people do against them (§ Data
/// service, "The firms"). Counted from the executions a little at a time, so that what a page
/// shows costs the same however long the day has gone on and however many look at it.
namespace dse::data {

/// How often what is new is counted and said: 10 s, in nanoseconds.
inline constexpr std::int64_t kFirmsEvery = 10'000'000'000;
/// Executions of a market counted in one go; more wait for the next.
inline constexpr std::int64_t kFirmsAtOnce = 20'000;
/// The orders of a firm that are told as its largest of a day, those that are kept for it, since
/// one that trades in pieces grows into them, and the minutes of its trades.
inline constexpr std::int64_t kFirmLargest = 8;
inline constexpr std::int64_t kFirmLargestKept = 64;
inline constexpr std::int64_t kFirmMinutes = 30;
/// The symbols of a firm's last day that are told, by what was moved.
inline constexpr std::size_t kFirmSymbols = 16;

/// Counts the executions since the last time, inside a transaction of the caller's; true when
/// there were more than it takes at once. Of a database that has never counted, it begins with
/// what comes from now on.
[[nodiscard]] std::expected<bool, std::string> count_firms(Database& database, std::int64_t now);

struct FirmHolding {
  std::string symbol;
  std::int64_t quantity = 0;
  friend bool operator==(const FirmHolding&, const FirmHolding&) = default;
};

struct FirmOrder {
  std::string symbol;
  std::int64_t side = 0;
  std::int64_t quantity = 0;
  std::int64_t notional = 0;
  friend bool operator==(const FirmOrder&, const FirmOrder&) = default;
};

struct Firm {
  std::int64_t account_id = 0;
  std::string name;
  /// The firm behind the bot now, what its page's address has, and when it began; empty and 0
  /// before there has been a night.
  std::string firm_name;
  std::string firm_id;
  std::int64_t since = 0;
  std::int64_t trades = 0;
  std::int64_t shares = 0;
  /// Today's cash flow and what it left at the last prices.
  std::int64_t made = 0;
  std::int64_t open_orders = 0;
  /// `kFirmMinutes` of them, the newest last.
  std::vector<std::int64_t> minutes;
  /// Of the last trading day that is over: the most bought first, the most sold last.
  std::vector<FirmHolding> last_day_shares;
  /// The largest first.
  std::vector<FirmOrder> last_day_largest;
};

struct Firms {
  std::int64_t day = 0;
  std::int64_t trades = 0;
  std::int64_t with_people = 0;
  std::int64_t last_minute = 0;
  std::vector<Firm> firms;
};

/// Every simulated trader as it stands at `now`, by account.
[[nodiscard]] std::expected<Firms, std::string> firms(Database& database, std::int64_t now);

struct Against {
  std::int64_t firm_id = 0;
  std::int64_t trades = 0;
  std::int64_t made = 0;
  friend bool operator==(const Against&, const Against&) = default;
};

struct Results {
  std::int64_t account_id = 0;
  std::string display_name;
  /// `guest` or `github`.
  std::string kind;
  /// By firm: those it has traded with.
  std::vector<Against> firms;
};

/// How everybody who has traded with a simulated trader today stands against each, by account, at
/// most `most` of them. A guest's that was merged into an account are that account's.
[[nodiscard]] std::expected<std::vector<Results>, std::string> firm_results(Database& database,
                                                                            std::int64_t now,
                                                                            std::int64_t most);

}  // namespace dse::data
