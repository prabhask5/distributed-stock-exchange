#include "dse/data/credentials.hpp"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <utility>

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

/// Argon2id's cost for a FIX password: two passes over 19 MiB, the least
/// that OWASP's password storage guidance gives for it. The passwords are
/// ours, long and random; this is to slow down someone who has the database.
constexpr unsigned long long kOps = 2;
constexpr std::size_t kMemory = std::size_t{19} * 1024 * 1024;

constexpr std::string_view kColumns =
    "credential_id, account_id, kind, identity, label, scope, cancel_on_disconnect, created_at,"
    " last_used_at, revoked_at IS NOT NULL, secret_hash";

bool ready() { return sodium_init() >= 0; }

Credential from_row(const Statement& row) {
  return {.credential_id = row.integer(0),
          .account_id = row.integer(1),
          .kind = row.text(2),
          .identity = row.text(3),
          .label = row.text(4),
          .scope = row.integer(5),
          .cancel_on_disconnect = row.integer(6) != 0,
          .created_at = row.integer(7),
          .last_used_at = row.integer(8),
          .revoked = row.integer(9) != 0};
}

/// A SenderCompID made from the key: `DSE-` and ten letters and digits that
/// cannot be mistaken for one another.
std::string sender_comp_id(std::uint64_t key) {
  constexpr std::string_view kAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  key *= 0x9E3779B97F4A7C15ULL;
  key ^= key >> 31U;
  std::string id = "DSE-";
  for (int i = 0; i < 10; ++i) {
    id += kAlphabet.at(key % kAlphabet.size());
    key /= kAlphabet.size();
  }
  return id;
}

/// A label is what its owner typed: printable ASCII, so that it can be shown anywhere.
bool is_label(std::string_view label) {
  return label.size() <= 64 &&
         std::ranges::all_of(label, [](char c) { return c >= ' ' && c <= '~'; });
}

bool is_secret(std::string_view secret) {
  return secret.size() <= 128 &&
         std::ranges::all_of(secret, [](char c) { return c > ' ' && c <= '~'; });
}

std::expected<std::optional<Credential>, std::string> find(Database& database,
                                                           std::string_view where,
                                                           std::int64_t number,
                                                           std::string_view text,
                                                           std::string* secret_hash = nullptr) {
  auto row = database.prepare(std::format("SELECT {} FROM credentials WHERE {}", kColumns, where));
  if (!row) {
    return Error(std::move(row.error()));
  }
  if (text.empty()) {
    row->bind(1, number);
  } else {
    row->bind(1, text);
  }
  const auto found = row->step();
  if (!found) {
    return Error(found.error());
  }
  if (!*found) {
    return std::nullopt;
  }
  if (secret_hash != nullptr) {
    *secret_hash = row->text(10);
  }
  return from_row(*row);
}

std::expected<CredentialChanged, std::string> create(Database& database,
                                                     const CredentialChange& change,
                                                     std::int64_t now) {
  const bool fix = change.action == CredentialAction::create_fix;
  const auto key = static_cast<std::int64_t>(change.request_key);
  // The key's credential, if it has made one: the same again.
  auto before = find(database, "request_key = ?", key, "");
  if (!before) {
    return Error(before.error());
  }
  if (const std::optional<Credential>& made = *before; made.has_value()) {
    if (made->account_id != change.account_id || made->kind != (fix ? "fix" : "token")) {
      return CredentialChanged{.status = ChangeStatus::invalid};
    }
    return CredentialChanged{.credential = *made};
  }

  const bool good_secret =
      is_secret(change.secret) &&
      (fix ? change.secret.size() >= kMinPassword
           : change.secret.size() >= kMinToken && change.secret.starts_with("dse_"));
  if (!good_secret || !is_label(change.label) ||
      (change.scope != scope::kRead && change.scope != scope::kTrade)) {
    return CredentialChanged{.status = ChangeStatus::invalid};
  }
  auto account = database.prepare(
      "SELECT (SELECT COUNT(*) FROM credentials c WHERE c.account_id = a.account_id"
      "  AND c.revoked_at IS NULL) FROM accounts a WHERE a.account_id = ?"
      " AND a.merged_into IS NULL AND a.closed_at IS NULL");
  if (!account) {
    return Error(std::move(account.error()));
  }
  const auto known = account->bind(1, change.account_id).step();
  if (!known) {
    return Error(known.error());
  }
  if (!*known) {
    return CredentialChanged{.status = ChangeStatus::not_found};
  }
  if (account->integer(0) >= kMaxCredentials) {
    return CredentialChanged{.status = ChangeStatus::invalid};
  }

  if (!ready()) {
    return Error("credentials: the hashing library did not start");
  }
  std::string hash;
  if (fix) {
    std::array<char, crypto_pwhash_STRBYTES> text{};
    if (crypto_pwhash_str_alg(text.data(), change.secret.data(), change.secret.size(), kOps,
                              kMemory, crypto_pwhash_ALG_ARGON2ID13) != 0) {
      return Error("credentials: out of memory hashing a password");
    }
    hash = text.data();
  } else {
    hash = sha256_hex(change.secret);
  }
  auto insert = database.prepare(
      "INSERT INTO credentials (account_id, kind, identity, secret_hash, label, scope,"
      " cancel_on_disconnect, request_key, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
  if (!insert) {
    return Error(std::move(insert.error()));
  }
  // A FIX credential trades; cancel on disconnect is a FIX session's.
  insert->bind(1, change.account_id)
      .bind(2, std::string_view(fix ? "fix" : "token"))
      .bind(3, fix ? sender_comp_id(change.request_key) : change.secret.substr(0, kTokenPrefix))
      .bind(4, hash)
      .bind(5, change.label)
      .bind(6, fix ? scope::kTrade : change.scope)
      .bind(7, std::int64_t{fix && change.cancel_on_disconnect ? 1 : 0})
      .bind(8, key)
      .bind(9, now);
  if (auto inserted = insert->run(); !inserted) {
    // The same token twice, or a SenderCompID that is taken: another key will do.
    return CredentialChanged{.status = ChangeStatus::invalid};
  }
  auto made = find(database, "request_key = ?", key, "");
  if (!made) {
    return Error(made.error());
  }
  return CredentialChanged{.credential = made->value_or(Credential{})};
}

std::expected<CredentialChanged, std::string> revoke(Database& database,
                                                     const CredentialChange& change,
                                                     std::int64_t now) {
  auto mark = database.prepare(
      "UPDATE credentials SET revoked_at = COALESCE(revoked_at, ?3)"
      " WHERE credential_id = ?1 AND account_id = ?2");
  if (!mark) {
    return Error(std::move(mark.error()));
  }
  if (auto marked =
          mark->bind(1, change.credential_id).bind(2, change.account_id).bind(3, now).run();
      !marked) {
    return Error(std::move(marked.error()));
  }
  auto row = find(database, "credential_id = ?", change.credential_id, "");
  if (!row) {
    return Error(row.error());
  }
  const std::optional<Credential>& credential = *row;
  if (!credential.has_value() || credential->account_id != change.account_id) {
    return CredentialChanged{.status = ChangeStatus::not_found};
  }
  return CredentialChanged{.credential = *credential};
}

/// Whether the account can still be used: a merged or closed guest's credentials are dead.
std::expected<bool, std::string> account_is_live(Database& database, std::int64_t account_id) {
  auto account = database.prepare(
      "SELECT 1 FROM accounts WHERE account_id = ? AND merged_into IS NULL"
      " AND closed_at IS NULL");
  if (!account) {
    return Error(std::move(account.error()));
  }
  return account->bind(1, account_id).step();
}

}  // namespace

std::string sha256_hex(std::string_view text) {
  std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
  crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(text.data()),
                     text.size());
  std::string hex;
  hex.reserve(digest.size() * 2);
  for (const unsigned char byte : digest) {
    hex += std::format("{:02x}", byte);
  }
  return hex;
}

std::expected<CredentialChanged, std::string> change_credential(Database& database,
                                                                const CredentialChange& change,
                                                                std::int64_t now) {
  if (change.action == CredentialAction::revoke) {
    return revoke(database, change, now);
  }
  if (change.request_key == 0) {
    return CredentialChanged{.status = ChangeStatus::invalid};
  }
  // A key that was refused is refused again; one that was an account change's is not this one's.
  const auto action = kCredentialActions + std::int64_t{std::to_underlying(change.action)};
  const auto seen = key_outcome(database, change.request_key);
  if (!seen) {
    return Error(seen.error());
  }
  if (const std::optional<KeyOutcome>& before = *seen; before.has_value()) {
    return CredentialChanged{.status =
                                 before->action == action ? before->status : ChangeStatus::invalid};
  }
  const auto made =
      find(database, "request_key = ?", static_cast<std::int64_t>(change.request_key), "");
  if (!made) {
    return Error(made.error());
  }
  auto changed = create(database, change, now);
  // What made a credential is remembered by the credential; what was refused, here.
  if (changed && changed->status != ChangeStatus::done && !made->has_value()) {
    if (auto remembered = remember_key(database, change.request_key,
                                       {.action = action, .status = changed->status}, now);
        !remembered) {
      return Error(std::move(remembered.error()));
    }
  }
  return changed;
}

std::expected<std::vector<Credential>, std::string> list_credentials(
    Database& database, std::int64_t account_id, std::int64_t after_credential_id,
    std::int64_t limit) {
  auto rows = database.prepare(
      std::format("SELECT {} FROM credentials WHERE account_id = ? AND credential_id > ?"
                  " ORDER BY credential_id LIMIT ?",
                  kColumns));
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  rows->bind(1, account_id).bind(2, after_credential_id).bind(3, limit);
  std::vector<Credential> credentials;
  while (true) {
    const auto more = rows->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return credentials;
    }
    credentials.push_back(from_row(*rows));
  }
}

std::expected<CredentialChecker::Checked, std::string> CredentialChecker::fix_logon(
    Database& database, std::string_view sender_comp_id, std::string_view password,
    std::int64_t now) {
  if (sender_comp_id.empty() || !is_secret(password) || !ready()) {
    return Checked{};
  }
  std::string hash;
  auto row = find(database, "kind = 'fix' AND revoked_at IS NULL AND identity = ?", 0,
                  sender_comp_id, &hash);
  if (!row) {
    return Error(row.error());
  }
  const std::optional<Credential>& credential = *row;
  if (!credential.has_value()) {
    return Checked{};
  }
  const auto live = account_is_live(database, credential->account_id);
  if (!live) {
    return Error(live.error());
  }
  if (!*live) {
    return Checked{};
  }
  const std::string digest = sha256_hex(password);
  if (const auto seen = verified_.find(credential->credential_id);
      seen != verified_.end() && seen->second.until > now && seen->second.secret_digest == digest) {
    return Checked{.valid = true, .credential = *credential};
  }
  ++verifications_;
  if (crypto_pwhash_str_verify(hash.c_str(), password.data(), password.size()) != 0) {
    return Checked{};
  }
  verified_[credential->credential_id] = {.secret_digest = digest, .until = now + kVerifiedFor};
  return Checked{.valid = true, .credential = *credential};
}

std::expected<CredentialChecker::Checked, std::string> CredentialChecker::api_token(
    Database& database, std::string_view token, std::int64_t now) {
  if (token.size() < kMinToken || !is_secret(token) || !ready()) {
    return Checked{};
  }
  auto row = find(database, "kind = 'token' AND revoked_at IS NULL AND secret_hash = ?", 0,
                  sha256_hex(token));
  if (!row) {
    return Error(row.error());
  }
  const std::optional<Credential>& credential = *row;
  if (!credential.has_value()) {
    return Checked{};
  }
  // A session slides: every use gives it ninety days more, and one left alone that long
  // is over (spec 08). A token its owner made on the Developers page does not run out.
  if (credential->label == kSessionLabel &&
      now - std::max(credential->created_at, credential->last_used_at) > kSessionIdle) {
    return Checked{};
  }
  const auto live = account_is_live(database, credential->account_id);
  if (!live) {
    return Error(live.error());
  }
  return Checked{.valid = *live, .credential = *live ? *credential : Credential{}};
}

std::expected<void, std::string> mark_used(Database& database, std::int64_t credential_id,
                                           std::int64_t now) {
  auto mark = database.prepare("UPDATE credentials SET last_used_at = ?2 WHERE credential_id = ?1");
  if (!mark) {
    return Error(std::move(mark.error()));
  }
  return mark->bind(1, credential_id).bind(2, now).run();
}

}  // namespace dse::data
