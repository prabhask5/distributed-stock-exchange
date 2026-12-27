#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "dse/data/accounts.hpp"
#include "dse/data/database.hpp"

/// FIX credentials and API tokens (§ Data service): made, listed, revoked and
/// checked. No secret is kept, only its hash.
namespace dse::data {

/// An account's credentials that are not revoked, at most.
inline constexpr std::int64_t kMaxCredentials = 20;
/// A FIX password is at least this long; a token, which begins `dse_`, at least `kMinToken`.
inline constexpr std::size_t kMinPassword = 16;
inline constexpr std::size_t kMinToken = 40;
/// How many characters of a token are kept for showing which one it is.
inline constexpr std::size_t kTokenPrefix = 12;
/// How long a password that was verified is taken as verified again.
inline constexpr std::int64_t kVerifiedFor = 60'000'000'000;
/// The label of the API token that a web session is (§ Web API), and how long
/// such a token is good for after it was last used: ninety days.
inline constexpr std::string_view kSessionLabel = "session";
inline constexpr std::int64_t kSessionIdle = 90LL * 86'400'000'000'000;

enum class CredentialAction : std::uint8_t { create_fix, create_token, revoke };
namespace scope {
inline constexpr std::int64_t kRead = 0;
inline constexpr std::int64_t kTrade = 1;
}  // namespace scope

struct CredentialChange {
  CredentialAction action = CredentialAction::create_fix;
  std::uint64_t request_key = 0;
  std::int64_t account_id = 0;
  std::int64_t credential_id = 0;
  std::string secret;
  std::string label;
  std::int64_t scope = scope::kTrade;
  bool cancel_on_disconnect = false;
};

struct Credential {
  std::int64_t credential_id = 0;
  std::int64_t account_id = 0;
  /// `fix` or `token`.
  std::string kind;
  /// A FIX credential's SenderCompID; of a token, its first characters.
  std::string identity;
  std::string label;
  std::int64_t scope = scope::kTrade;
  bool cancel_on_disconnect = false;
  std::int64_t created_at = 0;
  std::int64_t last_used_at = 0;
  bool revoked = false;

  friend bool operator==(const Credential&, const Credential&) = default;
};

struct CredentialChanged {
  ChangeStatus status = ChangeStatus::done;
  Credential credential;
};

/// Makes or revokes a credential, inside a transaction of the caller's. The
/// same key again gives the credential it gave before. An error is the
/// database's, or the hashing's.
[[nodiscard]] std::expected<CredentialChanged, std::string> change_credential(
    Database& database, const CredentialChange& change, std::int64_t now);

/// The account's credentials after `after_credential_id`, oldest first, at most `limit`.
[[nodiscard]] std::expected<std::vector<Credential>, std::string> list_credentials(
    Database& database, std::int64_t account_id, std::int64_t after_credential_id,
    std::int64_t limit);

/// Checks what a client presents. Verifying a password takes tens of
/// milliseconds on purpose, so one that was verified is remembered, by its
/// hash, for `kVerifiedFor`. One thread uses a checker.
class CredentialChecker {
 public:
  struct Checked {
    bool valid = false;
    Credential credential;
  };

  /// A FIX logon: the SenderCompID and its password.
  [[nodiscard]] std::expected<Checked, std::string> fix_logon(Database& database,
                                                              std::string_view sender_comp_id,
                                                              std::string_view password,
                                                              std::int64_t now);
  /// An API token, whole. A session's token that was not used for
  /// `kSessionIdle` is not valid any more.
  [[nodiscard]] static std::expected<Checked, std::string> api_token(Database& database,
                                                                     std::string_view token,
                                                                     std::int64_t now);

  /// How many passwords were verified the long way; for tests and metrics.
  [[nodiscard]] std::uint64_t verifications() const noexcept { return verifications_; }

 private:
  struct Verified {
    std::string secret_digest;
    std::int64_t until = 0;
  };
  std::unordered_map<std::int64_t, Verified> verified_;
  std::uint64_t verifications_ = 0;
};

/// Says that the credential was used at `now`.
[[nodiscard]] std::expected<void, std::string> mark_used(Database& database,
                                                         std::int64_t credential_id,
                                                         std::int64_t now);

/// The SHA-256 of `text`, in hexadecimal.
[[nodiscard]] std::string sha256_hex(std::string_view text);

}  // namespace dse::data
