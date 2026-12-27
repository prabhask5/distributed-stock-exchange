#include "dse/gateway/api/sweep.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>

#include "stand_ins.hpp"

// § Data service: a reset cancels the account's open orders first. The gateway does it as a session
// of the account would: here with the real `Sessions` and stand-ins for the engines and the
// data service.

namespace dse::gateway::api {
namespace {

using ::testing::IsEmpty;

struct Sweeper {
  Sweeper() : sweep(gateway.sessions) { sweep.tick(gateway.now); }

  void begin() {
    sweep.cancel_all(kAccount, [this](bool cancelled) { outcome = cancelled; });
  }
  void pass(std::int64_t seconds) {
    gateway.now += seconds * kSecond;
    sweep.tick(gateway.now);
  }

  Gateway gateway;
  SessionSweep sweep;
  std::optional<bool> outcome;
};

TEST(ApiSweep, AnAccountsOrdersAreCancelledThroughASessionOfItsOwnThatIsThenClosed) {
  Sweeper sweeper;
  // The account has an order open, placed by a session that has gone.
  wire::ExecutionReport open;
  open.market_id(1);
  open.gateway_id(77);
  open.account_id(kAccount);
  open.client_order_id(900);
  open.order_id(5551);
  open.symbol("QUILO");
  open.side(wire::Side::BUY);
  open.price(40 * kDollar);
  open.quantity(10);
  open.leaves_quantity(10);

  sweeper.begin();
  EXPECT_EQ(sweeper.sweep.waiting(), 1U);
  // The lease, the account, its orders: as for anyone who logs on.
  sweeper.gateway.load(kAccount, {open});
  EXPECT_THAT(sweeper.gateway.world.take_orders(), IsEmpty()) << "not from within the loading";
  sweeper.pass(0);
  const auto sent = sweeper.gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  ASSERT_EQ(sent[0].body()._d(), wire::OrderRequestKind::MASS_CANCEL);
  EXPECT_EQ(sent[0].body().mass_cancel().account_id(), kAccount);
  EXPECT_EQ(sent[0].body().mass_cancel().scope(), wire::MassCancelScope::ALL_ORDERS);
  EXPECT_EQ(sent[0].market_id(), 1);
  sweeper.pass(1);
  EXPECT_FALSE(sweeper.outcome.has_value()) << "not before the engine has said so";

  // The engine cancels the order and says it is done.
  wire::ExecutionReport canceled = open;
  canceled.gateway_id(kGateway);
  canceled.exec_type(ExecType::CANCELED);
  canceled.order_status(wire::OrderStatus::CLOSED_CANCELED);
  canceled.leaves_quantity(0);
  sweeper.gateway.sessions.on_report(canceled);
  wire::ExecutionReport done = Gateway::from_engine(sent[0], ExecType::MASS_CANCEL_DONE);
  done.affected_orders(1);
  sweeper.gateway.sessions.on_report(done);
  sweeper.gateway.world.take_asked();
  sweeper.pass(0);
  EXPECT_EQ(sweeper.outcome, true);
  EXPECT_EQ(sweeper.sweep.waiting(), 0U);
  // The session is gone and the account let go.
  const auto asked = sweeper.gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
  EXPECT_EQ(sweeper.gateway.sessions.accounts(), 0U);
}

TEST(ApiSweep, AnAccountWithoutOrdersIsSweptAtOnce) {
  Sweeper sweeper;
  sweeper.begin();
  sweeper.gateway.load();
  sweeper.pass(0);
  // Nothing to ask any engine: the sessions say it is done themselves.
  sweeper.pass(0);
  EXPECT_EQ(sweeper.outcome, true);
  EXPECT_THAT(sweeper.gateway.world.take_orders(), IsEmpty());
}

TEST(ApiSweep, ASweepThatIsNotAnsweredOrCannotBeMadeFails) {
  {
    // The data service does not give the account: five seconds, and it has failed.
    Sweeper sweeper;
    sweeper.begin();
    sweeper.pass(4);
    EXPECT_FALSE(sweeper.outcome.has_value());
    sweeper.pass(1);
    EXPECT_EQ(sweeper.outcome, false);
    EXPECT_EQ(sweeper.sweep.waiting(), 0U);
  }
  {
    // The engine does not answer the mass cancel.
    Sweeper sweeper;
    wire::ExecutionReport open;
    open.market_id(1);
    open.account_id(kAccount);
    open.client_order_id(900);
    open.symbol("QUILO");
    open.side(wire::Side::BUY);
    open.price(40 * kDollar);
    open.quantity(10);
    open.leaves_quantity(10);
    sweeper.begin();
    sweeper.gateway.load(kAccount, {open});
    sweeper.pass(0);
    EXPECT_EQ(sweeper.gateway.world.take_orders().size(), 1U);
    sweeper.pass(5);
    EXPECT_EQ(sweeper.outcome, false);
  }
  {
    // The account is taken by another gateway meanwhile.
    Sweeper sweeper;
    sweeper.begin();
    sweeper.gateway.load();
    wire::AccountEvent kick;
    kick.kind(wire::AccountEventKind::LEASE_KICK);
    kick.account_id(kAccount);
    kick.gateway_id(kGateway);
    sweeper.gateway.sessions.on_event(kick, sweeper.gateway.now);
    sweeper.pass(0);
    EXPECT_EQ(sweeper.outcome, false);
  }
}

}  // namespace
}  // namespace dse::gateway::api
