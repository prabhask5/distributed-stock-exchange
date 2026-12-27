#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <format>
#include <random>

#include "dse/data/accounts.hpp"
#include "dse/data/rpc.hpp"
#include "dse/data/seed.hpp"
#include "support.hpp"

// § Data service: every RPC is idempotent under duplicate delivery. A reliable
// topic delivers a request again after a lost match (§ Messaging), and a gateway
// that got no answer asks again; either way a request may arrive twice, the
// second time long after the first.

namespace dse::data {
namespace {

using test::Scratch;

constexpr std::int64_t kStart = 1'800'000'000'000'000'000;
constexpr std::int64_t kSecond = 1'000'000'000;

/// A data service's answers, without the messaging: a store with reference data.
struct Service {
  Service() : store(std::move(*Store::open(scratch.file()))) {
    Seed seed;
    seed.markets.push_back({.market_id = 1, .name = "main"});
    seed.instruments.push_back({.symbol = "TESTA",
                                .market_id = 1,
                                .display_name = "Example A",
                                .sector = "Technology",
                                .reference_price = 100'000,
                                .volatility = 2000});
    EXPECT_TRUE(store->write_now(
        [&seed](Database& database) { return load_seed(database, seed).transform([](bool) {}); }));
  }

  wire::ServiceReply ask(const wire::ServiceRequest& request, std::int64_t now) {
    return answer(*store, request, now, &checker);
  }

  /// Everything a change can have changed, as text: the tables row by row.
  /// When a credential was last used, and the leases' times, are left out:
  /// a check or a renewal that comes twice is the later of the two.
  [[nodiscard]] std::string state() const {
    store->flush();
    return store->read([](Database& database) {
      std::string all;
      for (const char* const sql :
           {"SELECT 'account', account_id, kind, display_name, COALESCE(github_id, 0),"
            " github_login, starting_balance, COALESCE(merged_into, 0), closed_at IS NOT NULL,"
            " event_seq FROM accounts ORDER BY account_id",
            "SELECT 'balance', account_id, cash, 0, 0, '', 0, 0, 0, 0 FROM balances"
            " ORDER BY account_id",
            "SELECT 'adjustment', account_id, reason, cash, COALESCE(symbol, ''), '', quantity, 0,"
            " 0, 0 FROM adjustments ORDER BY adjustment_id",
            "SELECT 'request', request_key, action, account_id, existed, '', 0, 0, 0, 0"
            " FROM account_requests ORDER BY request_key",
            "SELECT 'event', account_id, event_seq, kind, other_account_id, '', gateway_id, 0, 0,"
            " 0 FROM account_events ORDER BY account_id, event_seq",
            "SELECT 'credential', credential_id, account_id, kind, identity, label, scope,"
            " cancel_on_disconnect, request_key, revoked_at IS NOT NULL FROM credentials"
            " ORDER BY credential_id",
            "SELECT 'lease', account_id, gateway_id, 0, 0, '', 0, 0, 0, 0 FROM leases"
            " ORDER BY account_id"}) {
        auto rows = database.prepare(sql);
        while (rows->step().value_or(false)) {
          for (int column = 0; column < 10; ++column) {
            all += rows->text(column) + "|";
          }
          all += "\n";
        }
      }
      return all;
    });
  }

  Scratch scratch;
  std::unique_ptr<Store> store;
  CredentialChecker checker;
};

struct Sent {
  wire::ServiceRequest request;
  wire::ServiceReply first_answer;
  /// A request whose answer does not depend on when it is asked: a change made with a key.
  bool keyed = false;
};

wire::ServiceRequest envelope(std::uint64_t correlation) {
  wire::ServiceRequest request;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.requester_id(77);
  request.correlation_id(correlation);
  return request;
}

TEST(RpcProperty, ARequestDeliveredAgainChangesNothingAndAChangeIsAnsweredAsBefore) {
  for (const std::uint64_t seed : {11U, 12U, 13U}) {
    // `twice` gets requests again at random; `once` gets each exactly once.
    Service twice;
    Service once;
    std::mt19937_64 random(seed);
    std::vector<Sent> sent;
    std::vector<std::uint64_t> accounts;
    std::vector<std::uint64_t> credentials;
    // The keyed changes that were refused, by their place in `sent`.
    std::vector<std::size_t> refused;
    int was_refused = 0;
    std::int64_t now = kStart;
    std::uint64_t key = 0;
    int repeats = 0;

    for (int step = 0; step < 800; ++step) {
      now += static_cast<std::int64_t>(random() % (3 * kSecond));
      const auto any_account = [&]() -> std::uint64_t {
        // Now and then one that is not there.
        return accounts.empty() || random() % 12 == 0 ? 5 : accounts[random() % accounts.size()];
      };
      wire::ServiceRequest request = envelope(static_cast<std::uint64_t>(step) + 1);
      bool keyed = false;
      switch (random() % 14) {
        case 0:
        case 1: {
          wire::AccountChangeRequest body;
          body.action(wire::AccountAction::CREATE_GUEST);
          body.request_key(++key);
          request.body().account_change(body);
          keyed = true;
          break;
        }
        case 2: {
          wire::AccountChangeRequest body;
          body.action(wire::AccountAction::SIGN_IN_GITHUB);
          body.request_key(++key);
          body.github_id(1 + (random() % 4));
          body.github_login(std::format("user-{}", body.github_id()));
          body.account_id(random() % 2 == 0 ? any_account() : 0);
          request.body().account_change(body);
          keyed = true;
          break;
        }
        case 3: {
          wire::AccountChangeRequest body;
          body.action(wire::AccountAction::RESET);
          body.request_key(++key);
          body.account_id(any_account());
          request.body().account_change(body);
          keyed = true;
          break;
        }
        case 4:
        case 12:
        case 13: {
          wire::AccountChangeRequest body;
          body.action(wire::AccountAction::MERGE);
          body.request_key(++key);
          body.account_id(any_account());
          body.other_account_id(any_account());
          body.keep(static_cast<wire::MergeKeep>(static_cast<std::uint32_t>(random() % 3)));
          request.body().account_change(body);
          keyed = true;
          break;
        }
        case 5: {
          wire::CredentialChangeRequest body;
          const bool fix = random() % 2 == 0;
          body.action(fix ? wire::CredentialAction::CREATE_FIX_CREDENTIAL
                          : wire::CredentialAction::CREATE_API_TOKEN);
          body.request_key(++key);
          body.account_id(any_account());
          body.secret(fix ? std::format("FAKE-password-{:010}", key)
                          : std::format("dse_FAKE{:06}_0123456789abcdefghijklmnopqrst", key));
          body.label("bot");
          body.scope(wire::TokenScope::SCOPE_TRADE);
          request.body().credential_change(body);
          keyed = true;
          break;
        }
        case 6: {
          wire::CredentialChangeRequest body;
          body.action(wire::CredentialAction::REVOKE_CREDENTIAL);
          body.account_id(any_account());
          // One that is there, or one that never will be.
          body.credential_id(credentials.empty() ? 999'999
                                                 : credentials[random() % credentials.size()]);
          request.body().credential_change(body);
          break;
        }
        case 7: {
          wire::LeaseRequest body;
          body.action(static_cast<wire::LeaseAction>(static_cast<std::uint32_t>(random() % 3)));
          body.account_id(any_account());
          body.gateway_id(501 + (random() % 2));
          body.instead_of_gateway_id(501 + (random() % 3));
          request.body().lease(body);
          break;
        }
        case 8: {
          wire::AccountLoadRequest body;
          body.account_id(any_account());
          request.body().account_load(body);
          break;
        }
        case 9: {
          wire::CredentialCheckRequest body;
          body.kind(wire::CredentialKind::FIX_LOGON);
          body.identity("DSE-NOBODY2345");
          body.secret("FAKE-password-0000000001");
          request.body().credential_check(body);
          break;
        }
        case 10: {
          wire::HistoryRequest body;
          body.kind(wire::HistoryKind::EXECUTIONS);
          body.account_id(any_account());
          request.body().history(body);
          break;
        }
        default: {
          wire::LeaderboardRequest body;
          body.period(wire::LeaderboardPeriod::PERIOD_ALL);
          request.body().leaderboard(body);
          break;
        }
      }

      const wire::ServiceReply answered = twice.ask(request, now);
      const wire::ServiceReply same = once.ask(request, now);
      ASSERT_TRUE(answered == same) << "seed " << seed << " step " << step
                                    << ": the two services had the same requests so far";
      const bool lease = request.body()._d() == wire::RpcKind::LEASE;
      if (lease && random() % 2 == 0) {
        // A lease request is a request at a moment: delivered twice at that
        // moment it is one request. (Delivered again later it would be a new
        // one, which its sender does not know of for at most the 15 s of a lease.)
        ASSERT_TRUE(twice.ask(request, now) == answered);
        ++repeats;
      }
      if (answered.status() == wire::RpcStatus::RPC_OK) {
        if (answered.body()._d() == wire::RpcKind::ACCOUNT_CHANGE) {
          const std::uint64_t account = answered.body().account_change().account_id();
          if (std::ranges::find(accounts, account) == accounts.end()) {
            accounts.push_back(account);
          }
        }
        if (answered.body()._d() == wire::RpcKind::CREDENTIAL_CHANGE &&
            !answered.body().credentials().credentials().empty()) {
          credentials.push_back(answered.body().credentials().credentials()[0].credential_id());
        }
      }
      if (!lease) {
        sent.push_back({.request = request, .first_answer = answered, .keyed = keyed});
      }
      if (!lease && keyed && answered.status() != wire::RpcStatus::RPC_OK) {
        refused.push_back(sent.size() - 1);
      }

      // A request from before arrives again, some time after it was first answered.
      // Half the time one that was refused: by now it might be possible.
      if (random() % 2 == 0 && !sent.empty()) {
        const Sent& again = !refused.empty() && random() % 2 == 0
                                ? sent[refused[random() % refused.size()]]
                                : sent[random() % sent.size()];
        was_refused +=
            again.keyed && again.first_answer.status() != wire::RpcStatus::RPC_OK ? 1 : 0;
        const wire::ServiceReply second = twice.ask(again.request, now);
        ++repeats;
        const bool made_a_credential =
            again.first_answer.status() == wire::RpcStatus::RPC_OK &&
            again.first_answer.body()._d() == wire::RpcKind::CREDENTIAL_CHANGE;
        if (made_a_credential) {
          // The same credential, as it is now: it may have been revoked since.
          ASSERT_EQ(second.status(), wire::RpcStatus::RPC_OK);
          const wire::CredentialInfo& before =
              again.first_answer.body().credentials().credentials()[0];
          const wire::CredentialInfo& after = second.body().credentials().credentials()[0];
          EXPECT_EQ(after.credential_id(), before.credential_id());
          EXPECT_STREQ(after.identity().c_str(), before.identity().c_str());
        } else if (again.keyed) {
          ASSERT_TRUE(second == again.first_answer)
              << "seed " << seed << " step " << step << ": request "
              << again.request.correlation_id() << " was answered otherwise the second time: kind "
              << static_cast<int>(again.request.body()._d()) << ", status "
              << static_cast<int>(again.first_answer.status()) << " then "
              << static_cast<int>(second.status());
        }
        EXPECT_EQ(second.correlation_id(), again.request.correlation_id());
        EXPECT_EQ(second.body()._d(), again.request.body()._d());
      }
    }
    EXPECT_GT(repeats, 300);
    EXPECT_GT(was_refused, 100) << "changes that were refused and came again";
    EXPECT_GT(accounts.size(), 20U);
    EXPECT_GT(credentials.size(), 5U);
    // Whatever arrived twice was done once: the two services hold the same.
    EXPECT_EQ(twice.state(), once.state()) << "seed " << seed;
  }
}

}  // namespace
}  // namespace dse::data
