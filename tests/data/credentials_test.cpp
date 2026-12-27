#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <regex>

#include "dse/data/accounts.hpp"
#include "dse/data/credentials.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service and § Security, credentials: FIX credentials and API tokens are made,
// listed, revoked and checked, and no secret is kept.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::Not;
using ::testing::StartsWith;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kNow = 1'800'000'000 * kSecond;
const std::string kPassword = "FAKE-password-0123456789";
const std::string kToken = "dse_FAKEFAKE_0123456789abcdefghijklmnopqrstuv";

struct Books {
  Books() : database(migrated(scratch)), account(guest()) {}

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  std::int64_t guest() {
    return change_account(database,
                          {.action = AccountAction::create_guest, .request_key = ++account_key},
                          kNow)
        .value()
        .account_id;
  }

  CredentialChanged change(CredentialChange asked) {
    if (asked.request_key == 0 && asked.action != CredentialAction::revoke) {
      asked.request_key = ++key;
    }
    if (asked.account_id == 0) {
      asked.account_id = account;
    }
    const auto changed = change_credential(database, asked, kNow + ++moment);
    EXPECT_TRUE(changed.has_value());
    return changed.value_or(CredentialChanged{.status = ChangeStatus::invalid});
  }

  Credential fix(const std::string& password = kPassword, bool cancel_on_disconnect = false) {
    return change({.action = CredentialAction::create_fix,
                   .secret = password,
                   .label = "trading bot",
                   .cancel_on_disconnect = cancel_on_disconnect})
        .credential;
  }

  Credential token(const std::string& secret = kToken, std::int64_t scope = scope::kRead) {
    return change({.action = CredentialAction::create_token,
                   .secret = secret,
                   .label = "dashboard",
                   .scope = scope})
        .credential;
  }

  [[nodiscard]] bool logs_on(const std::string& id, const std::string& password,
                             std::int64_t seconds = 0) {
    const auto checked = checker.fix_logon(database, id, password, kNow + (seconds * kSecond));
    EXPECT_TRUE(checked.has_value());
    return checked.has_value() && checked->valid;
  }

  [[nodiscard]] std::string text(const std::string& sql) {
    auto rows = database.prepare(sql);
    EXPECT_EQ(rows->step(), true) << sql;
    return rows->text(0);
  }

  Scratch scratch;
  Database database;
  std::uint64_t account_key = 1000;
  std::int64_t account = 0;
  CredentialChecker checker;
  std::uint64_t key = 0;
  std::int64_t moment = 0;
};

TEST(Credentials, AFixCredentialLogsOnWithItsPasswordAndNothingElse) {
  Books books;
  const Credential made = books.fix(kPassword, true);
  EXPECT_EQ(made.kind, "fix");
  EXPECT_EQ(made.account_id, books.account);
  EXPECT_TRUE(std::regex_match(made.identity, std::regex("DSE-[A-Z2-9]{10}"))) << made.identity;
  EXPECT_EQ(made.label, "trading bot");
  EXPECT_EQ(made.scope, scope::kTrade);
  EXPECT_TRUE(made.cancel_on_disconnect);
  EXPECT_FALSE(made.revoked);

  const auto checked = books.checker.fix_logon(books.database, made.identity, kPassword, kNow);
  ASSERT_TRUE(checked.has_value());
  EXPECT_TRUE(checked->valid);
  EXPECT_EQ(checked->credential, made);
  EXPECT_FALSE(books.logs_on(made.identity, kPassword + "x"));
  EXPECT_FALSE(books.logs_on(made.identity, ""));
  EXPECT_FALSE(books.logs_on("DSE-NOBODY2345", kPassword));
  EXPECT_FALSE(books.logs_on("", kPassword));

  // What is kept is an argon2id hash, not the password.
  const std::string kept = books.text("SELECT secret_hash FROM credentials");
  EXPECT_THAT(kept, StartsWith("$argon2id$"));
  EXPECT_THAT(kept, Not(::testing::HasSubstr(kPassword)));
}

TEST(Credentials, AVerifiedPasswordIsRememberedForAMinuteByItsHash) {
  Books books;
  const Credential made = books.fix();
  ASSERT_TRUE(books.logs_on(made.identity, kPassword, 0));
  ASSERT_TRUE(books.logs_on(made.identity, kPassword, 30));
  ASSERT_TRUE(books.logs_on(made.identity, kPassword, 59));
  EXPECT_EQ(books.checker.verifications(), 1U);
  // Another password is not the one remembered, and a wrong one is never remembered.
  EXPECT_FALSE(books.logs_on(made.identity, "FAKE-another-password-1", 40));
  EXPECT_FALSE(books.logs_on(made.identity, "FAKE-another-password-1", 41));
  EXPECT_EQ(books.checker.verifications(), 3U);
  // After the minute it is verified again.
  ASSERT_TRUE(books.logs_on(made.identity, kPassword, 61));
  EXPECT_EQ(books.checker.verifications(), 4U);
}

TEST(Credentials, ATokenIsKnownByItsHashAndShownByItsFirstCharacters) {
  Books books;
  const Credential made = books.token(kToken, scope::kRead);
  EXPECT_EQ(made.kind, "token");
  EXPECT_EQ(made.identity, "dse_FAKEFAKE");
  EXPECT_EQ(made.scope, scope::kRead);
  EXPECT_EQ(books.text("SELECT secret_hash FROM credentials"), sha256_hex(kToken));

  const auto checked = CredentialChecker::api_token(books.database, kToken, kNow);
  ASSERT_TRUE(checked.has_value());
  EXPECT_TRUE(checked->valid);
  EXPECT_EQ(checked->credential, made);
  std::string other = kToken;
  other.back() = 'X';
  EXPECT_FALSE(CredentialChecker::api_token(books.database, other, kNow).value().valid);
  EXPECT_FALSE(CredentialChecker::api_token(books.database, "", kNow).value().valid);
  // A token is not a FIX password, nor the other way round.
  EXPECT_FALSE(books.logs_on(made.identity, kToken));
  // The same token cannot be made twice.
  EXPECT_EQ(books.change({.action = CredentialAction::create_token, .secret = kToken}).status,
            ChangeStatus::invalid);
}

TEST(Credentials, TheSha256IsTheStandardOne) {
  EXPECT_EQ(sha256_hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(Credentials, TheSameKeyAgainIsTheSameCredential) {
  Books books;
  const CredentialChange asked{.action = CredentialAction::create_fix,
                               .request_key = 77,
                               .secret = kPassword,
                               .label = "bot"};
  const CredentialChanged first = books.change(asked);
  const CredentialChanged again = books.change(asked);
  ASSERT_EQ(first.status, ChangeStatus::done);
  EXPECT_EQ(again.credential, first.credential);
  EXPECT_EQ(books.text("SELECT COUNT(*) FROM credentials"), "1");
  // The key is that credential's: not another account's, nor a token's.
  CredentialChange elsewhere = asked;
  elsewhere.account_id = books.guest();
  EXPECT_EQ(books.change(elsewhere).status, ChangeStatus::invalid);
  CredentialChange as_token = asked;
  as_token.action = CredentialAction::create_token;
  as_token.secret = kToken;
  EXPECT_EQ(books.change(as_token).status, ChangeStatus::invalid);
}

TEST(Credentials, ACredentialThatWasRefusedIsRefusedAgainThoughItCouldBeMadeNow) {
  Books books;
  std::vector<std::int64_t> ids;
  ids.reserve(kMaxCredentials);
  for (int i = 0; i < kMaxCredentials; ++i) {
    ids.push_back(books.token(std::format("dse_FAKE{:04}_0123456789abcdefghijklmnopqrstuv", i))
                      .credential_id);
  }
  // One too many: refused. Its maker has thrown the password away.
  const CredentialChange one_more{
      .action = CredentialAction::create_fix, .request_key = 900, .secret = kPassword};
  ASSERT_EQ(books.change(one_more).status, ChangeStatus::invalid);
  // Room is made; the old request arrives again and is still refused.
  ASSERT_EQ(books.change({.action = CredentialAction::revoke, .credential_id = ids[0]}).status,
            ChangeStatus::done);
  EXPECT_EQ(books.change(one_more).status, ChangeStatus::invalid);
  EXPECT_EQ(books.text("SELECT COUNT(*) FROM credentials WHERE kind = 'fix'"), "0");
  // A key is one change's, whichever kind of change.
  EXPECT_EQ(change_account(books.database,
                           {.action = AccountAction::create_guest, .request_key = 900}, kNow)
                .value()
                .status,
            ChangeStatus::invalid);
  CredentialChange anew = one_more;
  anew.request_key = 901;
  EXPECT_EQ(books.change(anew).status, ChangeStatus::done);
}

TEST(Credentials, ARevokedCredentialIsGoodForNothingAtOnce) {
  Books books;
  const Credential made = books.fix();
  const Credential token = books.token();
  ASSERT_TRUE(books.logs_on(made.identity, kPassword));

  const CredentialChanged revoked =
      books.change({.action = CredentialAction::revoke, .credential_id = made.credential_id});
  ASSERT_EQ(revoked.status, ChangeStatus::done);
  EXPECT_TRUE(revoked.credential.revoked);
  // Although its password was verified a moment ago.
  EXPECT_FALSE(books.logs_on(made.identity, kPassword, 1));
  // Revoking again changes nothing; another account's credential is not there to revoke.
  EXPECT_EQ(books.change({.action = CredentialAction::revoke, .credential_id = made.credential_id})
                .status,
            ChangeStatus::done);
  EXPECT_EQ(books
                .change({.action = CredentialAction::revoke,
                         .account_id = books.guest(),
                         .credential_id = token.credential_id})
                .status,
            ChangeStatus::not_found);
  EXPECT_TRUE(CredentialChecker::api_token(books.database, kToken, kNow).value().valid);
  EXPECT_EQ(books.change({.action = CredentialAction::revoke, .credential_id = 999}).status,
            ChangeStatus::not_found);
}

TEST(Credentials, WhatIsNotACredentialIsRefused) {
  Books books;
  const auto refused = [&](CredentialChange asked) {
    return books.change(std::move(asked)).status;
  };
  EXPECT_EQ(refused({.action = CredentialAction::create_fix, .secret = "FAKE-short"}),
            ChangeStatus::invalid);
  EXPECT_EQ(refused({.action = CredentialAction::create_fix, .secret = "FAKE with spaces in it 1"}),
            ChangeStatus::invalid);
  EXPECT_EQ(refused({.action = CredentialAction::create_token,
                     .secret = "FAKE_0123456789abcdefghijklmnopqrstuvwxyz0123"}),
            ChangeStatus::invalid)
      << "a token begins dse_";
  EXPECT_EQ(refused({.action = CredentialAction::create_token, .secret = "dse_FAKE_too_short"}),
            ChangeStatus::invalid);
  EXPECT_EQ(
      refused({.action = CredentialAction::create_fix, .secret = kPassword, .label = "a\tlabel"}),
      ChangeStatus::invalid);
  EXPECT_EQ(refused({.action = CredentialAction::create_token, .secret = kToken, .scope = 7}),
            ChangeStatus::invalid);
  EXPECT_EQ(refused({.action = CredentialAction::create_fix, .account_id = 5, .secret = kPassword}),
            ChangeStatus::not_found);
  const auto no_key = change_credential(
      books.database,
      {.action = CredentialAction::create_fix, .account_id = books.account, .secret = kPassword},
      kNow);
  ASSERT_TRUE(no_key.has_value());
  EXPECT_EQ(no_key->status, ChangeStatus::invalid);
  EXPECT_EQ(books.text("SELECT COUNT(*) FROM credentials"), "0");
}

TEST(Credentials, AnAccountHasAtMostTwentyThatAreNotRevokedListedOldestFirst) {
  Books books;
  std::vector<std::int64_t> ids;
  for (int i = 0; i < kMaxCredentials; ++i) {
    const Credential made =
        books.token(std::format("dse_FAKE{:04}_0123456789abcdefghijklmnopqrstuv", i));
    ASSERT_NE(made.credential_id, 0);
    ids.push_back(made.credential_id);
  }
  EXPECT_EQ(books.change({.action = CredentialAction::create_fix, .secret = kPassword}).status,
            ChangeStatus::invalid);
  ASSERT_EQ(books.change({.action = CredentialAction::revoke, .credential_id = ids[3]}).status,
            ChangeStatus::done);
  EXPECT_EQ(books.change({.action = CredentialAction::create_fix, .secret = kPassword}).status,
            ChangeStatus::done);

  const auto first = list_credentials(books.database, books.account, 0, 8).value();
  ASSERT_EQ(first.size(), 8U);
  EXPECT_EQ(first[0].credential_id, ids[0]);
  EXPECT_TRUE(first[3].revoked);
  const auto rest = list_credentials(books.database, books.account, ids[7], 64).value();
  EXPECT_EQ(rest.size(), 13U);
  EXPECT_EQ(rest.back().kind, "fix");
  EXPECT_THAT(list_credentials(books.database, books.guest(), 0, 64).value(), ::testing::IsEmpty());
}

TEST(Credentials, AMergedGuestsCredentialsStopWorkingAndUseIsRecorded) {
  Books books;
  const Credential made = books.fix();
  books.token();
  ASSERT_TRUE(mark_used(books.database, made.credential_id, kNow + 5));
  EXPECT_EQ(list_credentials(books.database, books.account, 0, 1).value()[0].last_used_at,
            kNow + 5);

  const std::int64_t github = change_account(books.database,
                                             {.action = AccountAction::sign_in_github,
                                              .request_key = 5000,
                                              .github_id = 9,
                                              .github_login = "octocat"},
                                             kNow)
                                  .value()
                                  .account_id;
  ASSERT_EQ(change_account(books.database,
                           {.action = AccountAction::merge,
                            .request_key = 5001,
                            .account_id = books.account,
                            .other_account_id = github,
                            .keep = MergeKeep::both},
                           kNow)
                .value()
                .status,
            ChangeStatus::done);
  EXPECT_FALSE(books.logs_on(made.identity, kPassword));
  EXPECT_FALSE(CredentialChecker::api_token(books.database, kToken, kNow).value().valid);
  EXPECT_EQ(books.change({.action = CredentialAction::create_fix, .secret = kPassword}).status,
            ChangeStatus::not_found);
}

}  // namespace
}  // namespace dse::data
