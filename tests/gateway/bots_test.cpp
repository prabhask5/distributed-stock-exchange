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

using ::testing::AllOf;
using ::testing::Each;
using ::testing::Ge;
using ::testing::IsEmpty;
using ::testing::Le;

struct Playground {
  Playground() {
    wire::Instrument quilo;
    quilo.symbol("QUILO");
    quilo.market_id(1);
    quilo.reference_price(48 * kDollar);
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

  /// Every bot has its account and its session.
  void everybody_is_there() {
    std::uint64_t id = kAccount;
    for (int turn = 0; turn < 100 && !bots.running(); ++turn) {
      for (const wire::ServiceRequest& request : asked_after(6 * kSecond)) {
        answer(request, id++);
      }
      gateway.load_all(1'000'000'000);
    }
    ASSERT_TRUE(bots.running());
  }
  /// The engine's book of the symbol: nothing in it, and what it says of its price.
  void stands_at(std::int64_t last, std::int64_t previous_close) {
    wire::BookSnapshot whole;
    whole.market_id(1);
    whole.symbol("QUILO");
    whole.snapshot_id(1);
    whole.chunk_count(1);
    whole.phase(wire::Phase::CONTINUOUS);
    whole.statistics().last(last);
    whole.statistics().previous_close(previous_close);
    books.snapshot(whole);
  }
  /// The prices of the limit orders that the bots send in the next second.
  std::vector<std::int64_t> quoted() {
    std::vector<std::int64_t> prices;
    for (int step = 0; step < 100; ++step) {
      asked_after(kSecond / 100);
      for (const wire::OrderRequest& request : gateway.world.take_orders()) {
        if (request.body()._d() == wire::OrderRequestKind::NEW_ORDER &&
            request.body().new_order().type() == wire::OrderType::LIMIT) {
          prices.push_back(request.body().new_order().price());
        }
      }
    }
    return prices;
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

// People whose gateway has gone are waiting for their accounts when another begins to run the bots.
TEST(Bots, AGatewayAsksForOneAccountUntilItRunsTheBotsAndThenForAFewAtATime) {
  Playground playground;
  auto asked = playground.asked_after(0);
  ASSERT_EQ(asked.size(), 1U) << "whose bots they are is not known yet";
  std::uint64_t id = kAccount;
  playground.answer(asked[0], id);
  EXPECT_THAT(playground.asked_after(1), IsEmpty());
  EXPECT_THAT(playground.asked_after(60 * kSecond), IsEmpty()) << "another gateway has them";

  playground.gateway.load(id);
  std::size_t accounts = 1;
  while (accounts < kBots) {
    asked = playground.asked_after(1);
    ASSERT_FALSE(asked.empty());
    ASSERT_LE(asked.size(), 16U);
    for (const wire::ServiceRequest& request : asked) {
      playground.answer(request, ++id);
      ++accounts;
    }
    // Their sessions, before anybody else's account.
    ASSERT_THAT(playground.asked_after(1), IsEmpty());
    playground.gateway.load_all();
  }
  EXPECT_THAT(playground.asked_after(1), IsEmpty());
  EXPECT_THAT(playground.bots.accounts(), Each(::testing::Ne(0U)));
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

// § Simulator: a gateway that is deployed, or that takes the bots over, finds companies that have
// been trading for weeks. The price goes on from there, not from what they were once listed at.
TEST(Bots, APriceGoesOnFromWhereItIsWhenTheBotsBegin) {
  const auto around = [](std::int64_t dollars) {
    return Each(AllOf(Ge(dollars * kDollar * 98 / 100), Le(dollars * kDollar * 102 / 100)));
  };
  Playground in_the_day;
  in_the_day.everybody_is_there();
  in_the_day.asked_after(kSecond);  // there is no book yet: nothing is known of the price
  in_the_day.stands_at(41 * kDollar, 39 * kDollar);
  const auto by_day = in_the_day.quoted();
  ASSERT_FALSE(by_day.empty());
  EXPECT_THAT(by_day, around(41)) << "listed at 48";

  Playground before_a_trade;
  before_a_trade.everybody_is_there();
  before_a_trade.stands_at(0, 39 * kDollar);
  const auto by_dawn = before_a_trade.quoted();
  ASSERT_FALSE(by_dawn.empty());
  EXPECT_THAT(by_dawn, around(39));
}

// § Simulator, "Sent together": what arrives within ten milliseconds is one bundle to each engine,
// whatever the gateway's other work wakes it for, and nothing of it is left out.
TEST(Bots, WhatTheySendLeavesTogetherAHundredTimesASecond) {
  Playground there;
  there.everybody_is_there();
  there.stands_at(48 * kDollar, 48 * kDollar);
  std::size_t sent = 0;
  std::size_t times = 0;
  std::int64_t last = 0;
  for (int turn = 0; turn < 20'000; ++turn) {
    there.asked_after(kSecond / 10'000);
    if (const std::size_t now = there.gateway.world.take_orders().size(); now != 0) {
      sent += now;
      ++times;
      EXPECT_GE(there.gateway.now - last, kSecond / 100);
      last = there.gateway.now;
    }
  }
  EXPECT_GT(times, 10U);
  EXPECT_GT(sent, times) << "more than one at a time";
}

// A maker's quote stays for hours and is moved thousands of times. What each move left behind was
// kept until the order ended, and gone through each time that another did: the gateway needed more
// of the processor with every minute, 60 % of it after six.
TEST(Bots, AQuoteThatIsMovedAgainAndAgainLeavesNothingBehind) {
  Playground there;
  there.everybody_is_there();
  there.stands_at(48 * kDollar, 48 * kDollar);
  std::size_t moves = 0;
  const auto answer = [&](const wire::OrderRequest& request) {
    switch (request.body()._d()) {
      case wire::OrderRequestKind::NEW_ORDER: {
        const auto report = Gateway::from_engine(request, ExecType::ORDER_ACCEPTED);
        there.gateway.sessions.on_report(report);
        if (request.body().new_order().time_in_force() != wire::TimeInForce::DAY) {
          auto over = Gateway::from_engine(request, ExecType::EXPIRED);
          over.leaves_quantity(0);
          there.gateway.sessions.on_report(over);
        }
        break;
      }
      case wire::OrderRequestKind::REPLACE_ORDER: {
        // Every tenth is refused: the order stays as it is.
        auto report = Gateway::from_engine(
            request, ++moves % 10 == 0 ? ExecType::CANCEL_REJECTED : ExecType::REPLACED);
        report.order_id(request.body().replace().order_id());
        report.symbol(request.body().replace().symbol());
        there.gateway.sessions.on_report(report);
        break;
      }
      case wire::OrderRequestKind::CANCEL_ORDER: {
        auto report = Gateway::from_engine(request, ExecType::CANCELED);
        report.order_id(request.body().cancel().order_id());
        report.symbol(request.body().cancel().symbol());
        there.gateway.sessions.on_report(report);
        break;
      }
      default:
        break;
    }
  };
  for (int step = 0; step < 60'000 && moves < 3'000; ++step) {
    there.asked_after(kSecond / 100);
    for (const wire::OrderRequest& request : there.gateway.world.take_orders()) {
      answer(request);
    }
  }
  ASSERT_GE(moves, 3'000U);
  ASSERT_GT(there.bots.working(), 0U);
  EXPECT_LE(there.bots.remembered(), there.bots.working() * 2);
}

}  // namespace
}  // namespace dse::gateway::sim
