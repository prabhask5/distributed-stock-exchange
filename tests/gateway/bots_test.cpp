// § Simulator: the simulator's accounts, which the data service makes and may lose.

#include "dse/gateway/sim/bots.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "stand_ins.hpp"

namespace dse::gateway::sim {
namespace {

using ::testing::Each;
using ::testing::IsEmpty;

struct Playground {
  Playground() {
    wire::Instrument quilo;
    quilo.symbol("QUILO");
    quilo.market_id(1);
    listed.push_back(quilo);
  }

  std::vector<wire::ServiceRequest> asked_after(std::int64_t nanoseconds) {
    gateway.now += nanoseconds;
    bots.tick(gateway.now, books, listed, {});
    return std::exchange(asked, {});
  }
  /// The data service's answer: the account `id`, or that it cannot be made.
  void answer(const wire::ServiceRequest& request, std::uint64_t id) {
    wire::ServiceReply reply = Gateway::reply_to(request);
    if (id == 0) {
      reply.status(wire::RpcStatus::RPC_INVALID);
    } else {
      wire::AccountChangeReply made;
      made.account_id(id);
      reply.body().account_change(made);
    }
    EXPECT_TRUE(bots.on_reply(reply, gateway.now));
  }

  Gateway gateway;
  Books books;
  std::vector<wire::Instrument> listed;
  std::vector<wire::ServiceRequest> asked;
  Bots bots{gateway.sessions,
            [this](wire::ServiceRequest request) {
              request.correlation_id(++number);
              asked.push_back(std::move(request));
              return number;
            },
            {}};
  std::uint64_t number = 0;
};

TEST(Bots, WhoCannotHaveAnAccountAsksAgainAfterAWhileAndNotAtOnce) {
  Playground playground;
  const auto first = playground.asked_after(0);
  ASSERT_FALSE(first.empty());
  for (const wire::ServiceRequest& request : first) {
    playground.answer(request, 0);
  }
  EXPECT_THAT(playground.asked_after(1'000'000), IsEmpty());
  EXPECT_THAT(playground.asked_after(kSecond), IsEmpty());
  EXPECT_EQ(playground.asked_after(5 * kSecond).size(), first.size());
}

TEST(Bots, WhoseAccountIsGoneIsGivenAnother) {
  Playground playground;
  std::uint64_t id = kAccount;
  for (const wire::ServiceRequest& request : playground.asked_after(0)) {
    playground.answer(request, id++);
  }
  // The first bot's session asks for its account's lease, and there is no such account: the data
  // service has lost its disk since.
  EXPECT_THAT(playground.asked_after(1), IsEmpty());
  const auto lease = playground.gateway.world.take_asked();
  ASSERT_EQ(lease.size(), 1U);
  wire::ServiceReply gone = Gateway::reply_to(lease[0]);
  gone.status(wire::RpcStatus::RPC_NOT_FOUND);
  playground.gateway.sessions.on_reply(gone, playground.gateway.now);
  EXPECT_THAT(playground.asked_after(1), IsEmpty()) << "after a while";
  EXPECT_THAT(playground.bots.accounts(), Each(0U));
  EXPECT_FALSE(playground.asked_after(6 * kSecond).empty());
}

}  // namespace
}  // namespace dse::gateway::sim
