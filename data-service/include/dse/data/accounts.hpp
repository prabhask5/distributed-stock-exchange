#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "dse/data/database.hpp"

/// Accounts that change (§ Data service): guests, GitHub sign-in, reset and merge,
/// and what gateways are told of each.
namespace dse::data {

/// Play money a new account starts with: $100,000 (§ Product).
inline constexpr std::int64_t kStartingBalance = 100'000 * 10'000LL;
/// The first id given to an account made here; the ids below are for bots and seeds.
inline constexpr std::int64_t kFirstAccountId = 1'000'000;
/// How far apart the first accounts of two terms are (`Copies`).
inline constexpr std::int64_t kAccountsOfATerm = 1'000'000;
/// What a bot of the simulator starts with (§ Simulator): cash, and shares of each instrument for
/// its market makers to quote from. More than it can run out of: what a bot holds wanders by tens
/// of thousands of shares a symbol and millions of dollars a day, and one that can no longer buy or
/// sell leaves a book with one side.
inline constexpr std::int64_t kBotCash = 1'000'000'000'000 * 10'000LL;
inline constexpr std::int64_t kBotShares = 100'000'000;

/// What a simulated trader begins with, by its name: a market maker (and any other) as above; a
/// fund (`fund-…`) with a fund's money and a stake in every company, but for the one that sells
/// what it does not have and the one that lives on borrowed money; a small trader (`small-001`)
/// with a few thousand dollars and nothing else.
struct Beginnings {
  std::int64_t cash = kBotCash;
  std::int64_t shares = kBotShares;
};
[[nodiscard]] Beginnings beginnings_of(std::string_view bot_name) noexcept;

enum class AccountAction : std::uint8_t {
  create_guest,
  sign_in_github,
  reset,
  merge,
  set_self_trade_prevention,
  create_bot,
};
enum class MergeKeep : std::uint8_t { guest, github, both };

struct AccountChange {
  AccountAction action = AccountAction::create_guest;
  /// The asker's key for this change; never 0.
  std::uint64_t request_key = 0;
  std::int64_t account_id = 0;
  std::int64_t other_account_id = 0;
  std::int64_t github_id = 0;
  std::string github_login;
  MergeKeep keep = MergeKeep::guest;
  /// For `set_self_trade_prevention`: 1 to 4, the modes of § Market rules.
  std::int64_t self_trade_prevention = 0;
  /// For `create_bot`: its name.
  std::string bot_name;
};

enum class ChangeStatus : std::uint8_t {
  done,
  /// An account the change names is not there, or is no longer anyone's.
  not_found,
  /// The change cannot be made as asked: a key of 0, a key that was another
  /// change's, a merge of accounts that are not a guest and a GitHub account.
  invalid,
};

struct AccountChanged {
  ChangeStatus status = ChangeStatus::done;
  /// The account the asker goes on with.
  std::int64_t account_id = 0;
  /// For a sign-in: whether the GitHub user had an account before it.
  bool existed = false;

  friend bool operator==(const AccountChanged&, const AccountChanged&) = default;
};

/// What a key was used for and how that ended.
struct KeyOutcome {
  /// The action's number; a credential change's is from `kCredentialActions`.
  std::int64_t action = 0;
  std::int64_t account_id = 0;
  bool existed = false;
  ChangeStatus status = ChangeStatus::done;
};
inline constexpr std::int64_t kCredentialActions = 100;

/// The outcome remembered for `key`, if it has been used.
[[nodiscard]] std::expected<std::optional<KeyOutcome>, std::string> key_outcome(Database& database,
                                                                                std::uint64_t key);
/// Remembers how the change made with `key` ended, inside the change's transaction.
[[nodiscard]] std::expected<void, std::string> remember_key(Database& database, std::uint64_t key,
                                                            const KeyOutcome& outcome,
                                                            std::int64_t now);

/// Makes one change, inside a transaction of the caller's. A change whose
/// key has been seen is answered as it was the first time and changes
/// nothing, also when it was refused the first time and could be made now. `now` is Unix
/// nanoseconds. An error is the database's.
[[nodiscard]] std::expected<AccountChanged, std::string> change_account(Database& database,
                                                                        const AccountChange& change,
                                                                        std::int64_t now);

/// What gateways are told (`AccountEvent`): the kinds are the wire's numbers.
struct AccountEventRow {
  std::int64_t account_id = 0;
  std::int64_t event_seq = 0;
  std::int64_t kind = 0;
  std::int64_t other_account_id = 0;
  std::int64_t amount = 0;
  /// The gateway it is for; 0 for every gateway holding the account.
  std::int64_t gateway_id = 0;

  friend bool operator==(const AccountEventRow&, const AccountEventRow&) = default;
};
namespace event_kind {
inline constexpr std::int64_t kReset = 0;
inline constexpr std::int64_t kMerged = 1;
inline constexpr std::int64_t kCredited = 2;
/// Another gateway wants the account: the gateway named is to release it.
inline constexpr std::int64_t kLeaseKick = 3;
/// The account's cash and positions were changed by a merge: load it again.
inline constexpr std::int64_t kChanged = 4;
}  // namespace event_kind

/// Writes the account's next event, for `gateway_id` alone, inside a
/// transaction of the caller's.
[[nodiscard]] std::expected<void, std::string> tell_gateway(Database& database,
                                                            std::int64_t account_id,
                                                            std::int64_t kind,
                                                            std::int64_t gateway_id);

/// The events not yet published, each account's in order.
[[nodiscard]] std::expected<std::vector<AccountEventRow>, std::string> unpublished_events(
    Database& database);
[[nodiscard]] std::expected<void, std::string> mark_published(Database& database,
                                                              const AccountEventRow& event);

/// A generated guest name, `swift-otter-4821`, from a number.
[[nodiscard]] std::string guest_name(std::uint64_t from);

}  // namespace dse::data
