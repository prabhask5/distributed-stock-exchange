#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <deque>
#include <random>

#include "dse/data/accounts.hpp"
#include "dse/data/leases.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service, leases: an account is active on one gateway at a time.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kMillisecond = 1'000'000;
constexpr std::int64_t kStart = 1'800'000'000 * kSecond;
constexpr std::int64_t kA = 501;
constexpr std::int64_t kB = 502;

struct Books {
  Books() : database(migrated(scratch)) {
    account =
        change_account(database, {.action = AccountAction::create_guest, .request_key = 1}, kStart)
            .value()
            .account_id;
  }

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  /// The request of `gateway` at `seconds` after the start.
  LeaseAnswer ask(LeaseAction action, std::int64_t gateway, std::int64_t seconds,
                  std::int64_t instead_of = 0) {
    const auto answer =
        lease(database, action, account, gateway, kStart + (seconds * kSecond), instead_of);
    EXPECT_TRUE(answer.has_value());
    return answer.value_or(LeaseAnswer{});
  }

  [[nodiscard]] static LeaseAnswer held_by(std::int64_t gateway, std::int64_t until_seconds,
                                           bool granted) {
    return {.granted = granted,
            .holder_gateway_id = gateway,
            .expires_at = kStart + (until_seconds * kSecond)};
  }

  Scratch scratch;
  Database database;
  std::int64_t account = 0;
};

TEST(Lease, AnAccountNobodyHoldsIsGivenAndItsHolderKeepsItByRenewing) {
  Books books;
  EXPECT_EQ(books.ask(LeaseAction::acquire, kA, 0), Books::held_by(kA, 15, true));
  EXPECT_EQ(books.ask(LeaseAction::renew, kA, 5), Books::held_by(kA, 20, true));
  EXPECT_EQ(books.ask(LeaseAction::renew, kA, 10), Books::held_by(kA, 25, true));
  // Acquiring what it holds is a renewal.
  EXPECT_EQ(books.ask(LeaseAction::acquire, kA, 12), Books::held_by(kA, 27, true));
  EXPECT_THAT(unpublished_events(books.database).value(), IsEmpty());
}

TEST(Lease, AnotherGatewayIsRefusedAndTheHolderIsToldOnceToLetGo) {
  Books books;
  ASSERT_TRUE(books.ask(LeaseAction::acquire, kA, 0).granted);
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 1, kA), Books::held_by(kA, 15, false));
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 2, kA), Books::held_by(kA, 15, false));
  EXPECT_THAT(unpublished_events(books.database).value(),
              ElementsAre(AccountEventRow{.account_id = books.account,
                                          .event_seq = 1,
                                          .kind = event_kind::kLeaseKick,
                                          .gateway_id = kA}));
  // A renewal by one that does not hold it is refused, and tells nobody.
  EXPECT_EQ(books.ask(LeaseAction::renew, 777, 3), Books::held_by(kA, 15, false));
  EXPECT_EQ(unpublished_events(books.database).value().size(), 1U);
}

TEST(Lease, TheHolderIsToldNothingByOneThatDoesNotNameIt) {
  Books books;
  ASSERT_TRUE(books.ask(LeaseAction::acquire, kA, 0).granted);
  // One that only asks who has the account, and one that means a gateway that had it before.
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 1), Books::held_by(kA, 15, false));
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 2, 777), Books::held_by(kA, 15, false));
  EXPECT_THAT(unpublished_events(books.database).value(), IsEmpty());
  EXPECT_EQ(books.ask(LeaseAction::renew, kA, 5), Books::held_by(kA, 20, true));
}

TEST(Lease, ALeaseThatIsWantedIsNotExtendedAndPassesWhenItRunsOut) {
  Books books;
  ASSERT_TRUE(books.ask(LeaseAction::acquire, kA, 0).granted);
  ASSERT_FALSE(books.ask(LeaseAction::acquire, kB, 4, kA).granted);
  // The holder never heard the kick, or ignores it: its renewals stop counting.
  EXPECT_EQ(books.ask(LeaseAction::renew, kA, 5), Books::held_by(kA, 15, false));
  EXPECT_EQ(books.ask(LeaseAction::renew, kA, 10), Books::held_by(kA, 15, false));
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 14), Books::held_by(kA, 15, false));
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 15), Books::held_by(kB, 30, true));
  // And the old holder is now the one refused.
  EXPECT_EQ(books.ask(LeaseAction::renew, kA, 16), Books::held_by(kB, 30, false));
}

TEST(Lease, AReleasedAccountIsTheNextGatewaysAtOnce) {
  Books books;
  ASSERT_TRUE(books.ask(LeaseAction::acquire, kA, 0).granted);
  ASSERT_FALSE(books.ask(LeaseAction::acquire, kB, 1, kA).granted);
  // Only the holder releases.
  EXPECT_EQ(books.ask(LeaseAction::release, kB, 2), Books::held_by(kA, 15, false));
  EXPECT_EQ(books.ask(LeaseAction::release, kA, 2), LeaseAnswer{});
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 2), Books::held_by(kB, 17, true));
  // A new holder starts with nobody wanting the account: it can renew.
  EXPECT_EQ(books.ask(LeaseAction::renew, kB, 7), Books::held_by(kB, 22, true));
  EXPECT_EQ(books.ask(LeaseAction::release, kA, 8), Books::held_by(kB, 22, false));
}

TEST(Lease, ALeaseThatRanOutIsAnyonesAndTheOldHoldersToo) {
  Books books;
  ASSERT_TRUE(books.ask(LeaseAction::acquire, kA, 0).granted);
  EXPECT_EQ(books.ask(LeaseAction::renew, kA, 40), Books::held_by(kA, 55, true));
  EXPECT_EQ(books.ask(LeaseAction::acquire, kB, 60), Books::held_by(kB, 75, true));
  EXPECT_THAT(unpublished_events(books.database).value(), IsEmpty()) << "nobody was holding it";
}

TEST(Lease, OnlyAnAccountSomeoneCanUseIsHeld) {
  Books books;
  const auto unknown = lease(books.database, LeaseAction::acquire, 5, kA, kStart, 0);
  ASSERT_TRUE(unknown.has_value());
  EXPECT_FALSE(unknown->known);
  // A guest given up at sign-in is nobody's to hold.
  const std::int64_t github = change_account(books.database,
                                             {.action = AccountAction::sign_in_github,
                                              .request_key = 2,
                                              .github_id = 9,
                                              .github_login = "octocat"},
                                             kStart)
                                  .value()
                                  .account_id;
  ASSERT_EQ(change_account(books.database,
                           {.action = AccountAction::merge,
                            .request_key = 3,
                            .account_id = books.account,
                            .other_account_id = github,
                            .keep = MergeKeep::github},
                           kStart)
                .value()
                .status,
            ChangeStatus::done);
  EXPECT_FALSE(books.ask(LeaseAction::acquire, kA, 1).known);
}

// § Data service: handover between gateways never lets two accept orders for the
// account. Three gateways ask, renew and release at random; their requests
// reach the service, and its answers reach them, late by random amounts but
// in the order sent, as on a reliable topic. A gateway accepts orders while
// the last answer it has seen says the account is its own and that lease
// has not run out by the one clock they share.
TEST(Lease, HoweverTheMessagesAreDelayedOnlyOneGatewayAcceptsOrders) {
  struct Message {
    std::int64_t due = 0;
    LeaseAction action = LeaseAction::acquire;
    /// Counts the gateway's releases: an answer from before its last release is stale.
    std::uint64_t epoch = 0;
    std::int64_t instead_of = 0;
    LeaseAnswer answer;
  };
  struct Gateway {
    std::int64_t id = 0;
    std::deque<Message> requests;
    std::deque<Message> answers;
    std::uint64_t epoch = 0;
    /// Until when it believes the account is its own; 0 when it does not.
    std::int64_t mine_until = 0;
  };
  Books books;
  std::mt19937_64 random(7);
  std::array<Gateway, 3> gateways{Gateway{.id = 601}, Gateway{.id = 602}, Gateway{.id = 603}};
  std::int64_t now = kStart;
  std::int64_t last_holder = 0;
  int handovers = 0;
  int both = 0;
  const auto delay = [&] {
    // Mostly milliseconds, now and then seconds: a stalled network or process.
    return static_cast<std::int64_t>(random() % 20 == 0 ? random() % (8 * kSecond)
                                                        : random() % (20 * kMillisecond));
  };
  for (int step = 0; step < 60'000; ++step) {
    now += static_cast<std::int64_t>(random() % (300 * kMillisecond));
    for (Gateway& gateway : gateways) {
      // The service takes the requests that have arrived, in order, and answers.
      while (!gateway.requests.empty() && gateway.requests.front().due <= now) {
        Message message = gateway.requests.front();
        gateway.requests.pop_front();
        const auto answer = lease(books.database, message.action, books.account, gateway.id, now,
                                  message.instead_of);
        ASSERT_TRUE(answer.has_value());
        message.answer = *answer;
        message.due =
            std::max(now + delay(), gateway.answers.empty() ? 0 : gateway.answers.back().due);
        gateway.answers.push_back(message);
      }
      // The gateway takes the answers that have arrived.
      while (!gateway.answers.empty() && gateway.answers.front().due <= now) {
        const Message message = gateway.answers.front();
        gateway.answers.pop_front();
        if (message.epoch == gateway.epoch && message.action != LeaseAction::release) {
          const bool mine = message.answer.holder_gateway_id == gateway.id;
          gateway.mine_until = mine ? message.answer.expires_at : 0;
        }
      }
      // And does something, now and then.
      const auto send = [&](LeaseAction action) {
        gateway.requests.push_back(
            {.due = std::max(now + delay(),
                             gateway.requests.empty() ? 0 : gateway.requests.back().due),
             .action = action,
             .epoch = gateway.epoch,
             // Any of the three: the one that has it, one that had it, or itself.
             .instead_of = 601 + static_cast<std::int64_t>(random() % 3),
             .answer = {}});
      };
      switch (random() % 12) {
        case 0:
          send(LeaseAction::acquire);
          break;
        case 1:
        case 2:
          if (gateway.mine_until > now) {
            send(LeaseAction::renew);
          }
          break;
        case 3:
          if (gateway.mine_until > now && random() % 4 == 0) {
            // It stops taking orders the moment it lets go, whatever answers are still on their
            // way.
            gateway.mine_until = 0;
            ++gateway.epoch;
            send(LeaseAction::release);
          }
          break;
        default:
          break;
      }
    }
    int accepting = 0;
    for (const Gateway& gateway : gateways) {
      if (gateway.mine_until > now) {
        ++accepting;
        handovers += std::exchange(last_holder, gateway.id) != gateway.id ? 1 : 0;
      }
    }
    both += accepting > 1 ? 1 : 0;
  }
  EXPECT_EQ(both, 0) << "moments at which two gateways took the account's orders";
  EXPECT_GT(handovers, 200) << "the account did change hands";
}

}  // namespace
}  // namespace dse::data
