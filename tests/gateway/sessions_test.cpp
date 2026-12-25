#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/gateway/sessions.hpp"
#include "stand_ins.hpp"

// Spec 07, the internal session API: what every kind of client goes
// through. The engine and the data service are stood in for here; the tests
// say what they answer.

namespace dse::gateway {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(Sessions, AnAccountIsLeasedThenLoadedWithItsOpenOrdersAndThenItsSessionIsReady) {
  Gateway gateway;
  Client client;
  // It had a buy of 100 at $40 open when this gateway took it, 30 of them filled.
  wire::ExecutionReport open;
  open.market_id(1);
  open.account_id(kAccount);
  open.client_order_id(900);
  open.symbol("QUILO");
  open.side(wire::Side::BUY);
  open.price(40 * kDollar);
  open.quantity(100);
  open.leaves_quantity(70);
  gateway.open(client, {}, {open});

  EXPECT_EQ(client.readies, 1);
  EXPECT_THAT(client.ends, IsEmpty());
  const AccountRisk* const risk = gateway.sessions.risk_of(kAccount);
  ASSERT_NE(risk, nullptr);
  EXPECT_EQ(risk->cash(), 100'000 * kDollar);
  EXPECT_EQ(risk->position(symbol_key("QUILO")), 500);
  EXPECT_EQ(risk->reserved_cash(), 2'800 * kDollar) << "the open order is set aside for";
  EXPECT_EQ(gateway.sessions.open_orders(), 1U);
  EXPECT_TRUE(risk->consistent());

  // A second session of the account is ready at once: nothing more is asked.
  Client second;
  gateway.open(second, {.kind = SessionKind::web});
  EXPECT_EQ(second.readies, 1);
  EXPECT_EQ(gateway.sessions.accounts(), 1U);
}

TEST(Sessions, SaysSinceWhenTheOldestRequestHasHadNoAnswer) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  EXPECT_EQ(gateway.sessions.unanswered_since(), 0);
  const std::int64_t first = gateway.now;
  gateway.sessions.submit(session, Gateway::order(1, wire::Side::BUY, 100, 50), first);
  gateway.now += kSecond;
  gateway.sessions.submit(session, Gateway::order(2, wire::Side::BUY, 100, 50), gateway.now);
  const auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 2U);
  EXPECT_EQ(gateway.sessions.unanswered_since(), first);
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::ORDER_ACCEPTED));
  EXPECT_EQ(gateway.sessions.unanswered_since(), first + kSecond);
  gateway.sessions.on_report(Gateway::from_engine(sent[1], ExecType::ORDER_ACCEPTED));
  EXPECT_EQ(gateway.sessions.unanswered_since(), 0);
  // A cancel waits for its answer as an order does.
  gateway.now += kSecond;
  wire::OrderCancel cancel;
  cancel.client_order_id(3);
  cancel.original_client_order_id(1);
  gateway.sessions.cancel(session, cancel, gateway.now);
  EXPECT_EQ(gateway.sessions.unanswered_since(), gateway.now);
}

TEST(Sessions, AnOrderIsCheckedSetAsideForAndSentUnderTheGatewaysOwnNumber) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);

  gateway.sessions.submit(session, Gateway::order(1, wire::Side::BUY, 100, 50), gateway.now);
  const auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].protocol_version(), wire::PROTOCOL_VERSION);
  EXPECT_EQ(sent[0].market_id(), 1);
  EXPECT_EQ(sent[0].gateway_id(), kGateway);
  EXPECT_EQ(sent[0].gateway_seq(), 1U);
  const wire::OrderNew& order = sent[0].body().new_order();
  EXPECT_EQ(order.account_id(), kAccount) << "the session's account, whatever the client wrote";
  EXPECT_NE(order.client_order_id(), 1U);
  EXPECT_EQ(order.price(), 50 * kDollar);
  const AccountRisk& risk = *gateway.sessions.risk_of(kAccount);
  EXPECT_EQ(risk.reserved_cash(), 5'000 * kDollar);

  // The engine's reports reach the session under the session's own number.
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::ORDER_ACCEPTED));
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::ORDER_ACCEPTED);
  EXPECT_EQ(told[0].client_order_id(), 1U);
  EXPECT_EQ(told[0].order_id(), order.client_order_id() + 7);

  gateway.fill(sent[0], 40, 48, 60);
  EXPECT_EQ(risk.cash(), (100'000 - 1'920) * kDollar);
  EXPECT_EQ(risk.position(symbol_key("QUILO")), 540);
  EXPECT_EQ(risk.reserved_cash(), 3'000 * kDollar);
  gateway.fill(sent[0], 60, 50, 0);
  EXPECT_EQ(risk.reserved_cash(), 0);
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
  told = client.take();
  ASSERT_EQ(told.size(), 2U);
  EXPECT_EQ(told[1].client_order_id(), 1U);
  EXPECT_EQ(told[1].last_quantity(), 60);

  // The number is free again once the order is done, and each market counts its own requests.
  gateway.sessions.submit(session, Gateway::order(1, wire::Side::SELL, 10, 60), gateway.now);
  gateway.sessions.submit(session, Gateway::order(2, wire::Side::BUY, 10, 20, "NIGHT"),
                          gateway.now);
  const auto more = gateway.world.take_orders();
  ASSERT_EQ(more.size(), 2U);
  EXPECT_EQ(more[0].gateway_seq(), 2U);
  EXPECT_EQ(more[1].market_id(), 2);
  EXPECT_EQ(more[1].gateway_seq(), 1U);
  EXPECT_GT(more[1].body().new_order().client_order_id(),
            more[0].body().new_order().client_order_id());
}

TEST(Sessions, WhatIsWrongWithAnOrderIsToldAsARejectionAndNothingIsSent) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  const auto refused = [&](const wire::OrderNew& order) {
    gateway.sessions.submit(session, order, gateway.now);
    EXPECT_THAT(gateway.world.take_orders(), IsEmpty());
    const auto told = client.take();
    EXPECT_EQ(told.size(), 1U);
    if (told.empty()) {
      return RejectReason::NONE;
    }
    EXPECT_EQ(told[0].exec_type(), ExecType::REJECTED);
    EXPECT_EQ(told[0].order_status(), wire::OrderStatus::CLOSED_REJECTED);
    EXPECT_EQ(told[0].client_order_id(), order.client_order_id());
    EXPECT_EQ(told[0].account_id(), kAccount);
    EXPECT_EQ(told[0].order_id(), 0U);
    return told[0].reject_reason();
  };
  EXPECT_EQ(refused(Gateway::order(1, wire::Side::BUY, 10, 50, "NOSUCH")),
            RejectReason::UNKNOWN_SYMBOL);
  EXPECT_EQ(refused(Gateway::order(1, wire::Side::BUY, 3000, 50)),
            RejectReason::INSUFFICIENT_BUYING_POWER);
  EXPECT_EQ(refused(Gateway::order(1, wire::Side::SELL, 501, 50)),
            RejectReason::INSUFFICIENT_SHARES);
  EXPECT_EQ(refused(Gateway::order(1, wire::Side::BUY, 2'000'000, 1)),
            RejectReason::ORDER_TOO_LARGE);
  EXPECT_EQ(refused(Gateway::order(0, wire::Side::BUY, 10, 50)),
            RejectReason::DUPLICATE_CLIENT_ORDER_ID);
  gateway.placed(session, client, Gateway::order(5, wire::Side::BUY, 10, 50));
  EXPECT_EQ(refused(Gateway::order(5, wire::Side::BUY, 10, 50)),
            RejectReason::DUPLICATE_CLIENT_ORDER_ID);
  // An order without a limit is set aside at the far band: 2,000 at $55 is too much, 1,800 is not.
  wire::OrderNew market = Gateway::order(6, wire::Side::BUY, 2000, 0);
  market.type(wire::OrderType::MARKET);
  EXPECT_EQ(refused(market), RejectReason::INSUFFICIENT_BUYING_POWER);
  market.quantity(1800);
  gateway.sessions.submit(session, market, gateway.now);
  EXPECT_EQ(gateway.world.take_orders().size(), 1U);
  EXPECT_EQ(gateway.sessions.risk_of(kAccount)->reserved_cash(), (500 + 99'000) * kDollar);
  // With no band known there is nothing to set it aside at.
  gateway.world.quilo_band = 0;
  market.client_order_id(7);
  market.quantity(1);
  EXPECT_EQ(refused(market), RejectReason::EXCHANGE_BUSY);
  // The engine cannot be written to: refused, and nothing stays set aside.
  gateway.world.engine_up = false;
  const Money before = gateway.sessions.risk_of(kAccount)->reserved_cash();
  EXPECT_EQ(refused(Gateway::order(8, wire::Side::BUY, 1, 1)), RejectReason::EXCHANGE_BUSY);
  EXPECT_EQ(gateway.sessions.risk_of(kAccount)->reserved_cash(), before);
  EXPECT_TRUE(gateway.sessions.risk_of(kAccount)->consistent());
}

TEST(Sessions, ASessionThatIsNotReadyYetIsToldTheExchangeIsBusy) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  gateway.sessions.submit(session, Gateway::order(1, wire::Side::BUY, 1, 1), gateway.now);
  const auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::EXCHANGE_BUSY);
  EXPECT_EQ(client.readies, 0);
}

TEST(Sessions, ACancelAndAReplacementNameTheOrderByTheSessionsNumbers) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  const wire::OrderRequest placed =
      gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 100, 50));
  const std::uint64_t ours = placed.body().new_order().client_order_id();

  // Replace 1 by 2: 200 at $40.
  wire::OrderReplace replace;
  replace.client_order_id(2);
  replace.original_client_order_id(1);
  replace.symbol("QUILO");
  replace.price(40 * kDollar);
  replace.quantity(200);
  gateway.sessions.replace(session, replace, gateway.now);
  auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  const wire::OrderReplace& asked = sent[0].body().replace();
  EXPECT_EQ(asked.original_client_order_id(), ours);
  EXPECT_EQ(asked.account_id(), kAccount);
  const std::uint64_t replacement = asked.client_order_id();
  EXPECT_GT(replacement, ours);
  const AccountRisk& risk = *gateway.sessions.risk_of(kAccount);
  EXPECT_EQ(risk.reserved_cash(), 9'000 * kDollar) << "the 100 at $50 and 100 more at $40";
  // Another while it is on its way is refused here.
  replace.client_order_id(3);
  gateway.sessions.replace(session, replace, gateway.now);
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCEL_REJECTED);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::REQUEST_PENDING);
  EXPECT_EQ(told[0].client_order_id(), 3U);
  EXPECT_EQ(told[0].original_client_order_id(), 1U);

  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::REPLACED));
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 2U);
  EXPECT_EQ(told[0].original_client_order_id(), 1U);
  EXPECT_EQ(risk.reserved_cash(), 8'000 * kDollar);
  EXPECT_EQ(gateway.sessions.open_orders(), 1U);

  // The order is 2 now: 1 is not an order any more.
  wire::OrderCancel cancel;
  cancel.client_order_id(4);
  cancel.original_client_order_id(1);
  cancel.symbol("QUILO");
  gateway.sessions.cancel(session, cancel, gateway.now);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::UNKNOWN_ORDER);
  cancel.original_client_order_id(2);
  gateway.sessions.cancel(session, cancel, gateway.now);
  sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].body().cancel().original_client_order_id(), replacement);
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::CANCELED));
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCELED);
  EXPECT_EQ(told[0].client_order_id(), 4U);
  EXPECT_EQ(told[0].original_client_order_id(), 2U);
  EXPECT_EQ(risk.reserved_cash(), 0);
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
  EXPECT_TRUE(risk.consistent());
}

TEST(Sessions, AReplacementTheEngineRefusesLeavesTheOrderAsItWas) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  gateway.placed(session, client, Gateway::order(1, wire::Side::SELL, 100, 60));
  wire::OrderReplace replace;
  replace.client_order_id(2);
  replace.original_client_order_id(1);
  replace.symbol("QUILO");
  replace.price(60 * kDollar);
  replace.quantity(400);
  gateway.sessions.replace(session, replace, gateway.now);
  const auto sent = gateway.world.take_orders();
  const AccountRisk& risk = *gateway.sessions.risk_of(kAccount);
  EXPECT_EQ(risk.reserved_shares(symbol_key("QUILO")), 400);
  wire::ExecutionReport refused = Gateway::from_engine(sent[0], ExecType::CANCEL_REJECTED);
  refused.reject_reason(RejectReason::TOO_LATE_TO_CANCEL);
  gateway.sessions.on_report(refused);
  EXPECT_EQ(risk.reserved_shares(symbol_key("QUILO")), 100);
  const auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 2U);
  EXPECT_EQ(told[0].original_client_order_id(), 1U);
  // The number 2 was never an order: it can be used, and 1 can be replaced again.
  replace.quantity(200);
  gateway.sessions.replace(session, replace, gateway.now);
  EXPECT_EQ(gateway.world.take_orders().size(), 1U);
  EXPECT_THAT(client.take(), IsEmpty());
}

TEST(Sessions, ARequestTheEngineDoesNotAnswerIsAnsweredByTheGateway) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  gateway.sessions.submit(session, Gateway::order(1, wire::Side::BUY, 100, 50), gateway.now);
  const auto sent = gateway.world.take_orders();
  gateway.sessions.tick(gateway.now + (4 * kSecond));
  EXPECT_THAT(client.take(), IsEmpty());
  gateway.sessions.tick(gateway.now + (5 * kSecond));
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::REJECTED);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::EXCHANGE_BUSY);
  EXPECT_EQ(told[0].client_order_id(), 1U);
  const AccountRisk& risk = *gateway.sessions.risk_of(kAccount);
  EXPECT_EQ(risk.reserved_cash(), 0);
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);

  // The engine had it after all: the order is open, and set aside for again.
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::ORDER_ACCEPTED));
  EXPECT_EQ(risk.reserved_cash(), 5'000 * kDollar);
  EXPECT_EQ(gateway.sessions.open_orders(), 1U);
  EXPECT_TRUE(risk.consistent());

  // A cancel that gets no answer is refused the same way.
  const wire::OrderRequest placed =
      gateway.placed(session, client, Gateway::order(2, wire::Side::BUY, 10, 50));
  wire::OrderCancel cancel;
  cancel.client_order_id(3);
  cancel.original_client_order_id(2);
  gateway.sessions.cancel(session, cancel, gateway.now + (6 * kSecond));
  gateway.sessions.tick(gateway.now + (11 * kSecond));
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCEL_REJECTED);
  EXPECT_EQ(told[0].client_order_id(), 3U);
  EXPECT_EQ(told[0].original_client_order_id(), 2U);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::EXCHANGE_BUSY);
  EXPECT_EQ(placed.body().new_order().quantity(), 10);
}

TEST(Sessions, TheLeaseIsRenewedAndAnAccountThatLosesItIsLetGo) {
  Gateway gateway;
  Client client;
  gateway.open(client);
  gateway.sessions.tick(gateway.now + (4 * kSecond));
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty());
  gateway.sessions.tick(gateway.now + (5 * kSecond));
  auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RENEW);
  EXPECT_EQ(asked[0].body().lease().account_id(), kAccount);
  EXPECT_EQ(asked[0].body().lease().gateway_id(), kGateway);
  gateway.now += 5 * kSecond;
  gateway.grant(asked[0]);  // until 20 s after the start

  // The next renewal is refused: another gateway has asked for the account.
  gateway.sessions.tick(gateway.now + (5 * kSecond));
  asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  gateway.grant(asked[0], false);
  EXPECT_THAT(client.ends, ElementsAre(EndReason::kicked));
  // It is released at once, so that the other need not wait for it to run out.
  asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
  EXPECT_EQ(gateway.sessions.accounts(), 0U);
  EXPECT_EQ(gateway.sessions.risk_of(kAccount), nullptr);
}

TEST(Sessions, ALeaseThatIsNotRenewedInTimeIsTakenToBeLostBeforeItRunsOut) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 1, 1));
  // The data service answers nothing. The lease runs to 15 s; two seconds before, it is given up.
  gateway.sessions.tick(gateway.now + (12 * kSecond));
  EXPECT_THAT(client.ends, IsEmpty());
  gateway.sessions.tick(gateway.now + (13 * kSecond));
  EXPECT_THAT(client.ends, ElementsAre(EndReason::lease_lost));
  EXPECT_EQ(gateway.sessions.open_orders(), 0U) << "its orders are the next gateway's to know";
  // Nothing more is taken from the session.
  gateway.world.take_orders();
  gateway.sessions.submit(session, Gateway::order(2, wire::Side::BUY, 1, 1),
                          gateway.now + (13 * kSecond));
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty());
}

TEST(Sessions, AnAccountAnotherGatewayHoldsIsAskedForUntilItIsGiven) {
  Gateway gateway;
  Client client;
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  gateway.grant(asked[0], false, 777);
  EXPECT_EQ(client.readies, 0);
  gateway.sessions.tick(gateway.now + (kSecond / 4));
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty());
  gateway.sessions.tick(gateway.now + (kSecond / 2));
  asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::ACQUIRE);
  gateway.grant(asked[0]);
  EXPECT_EQ(gateway.world.take_asked()[0].body()._d(), wire::RpcKind::ACCOUNT_LOAD);

  // One that is never given ends the session after twenty seconds.
  Gateway other;
  Client waiting;
  other.sessions.open({.account_id = kAccount}, waiting, other.now);
  other.sessions.tick(other.now + (19 * kSecond));
  EXPECT_THAT(waiting.ends, IsEmpty());
  other.sessions.tick(other.now + (20 * kSecond));
  EXPECT_THAT(waiting.ends, ElementsAre(EndReason::lease_lost));
}

TEST(Sessions, AnAccountThatIsNotThereEndsItsSession) {
  Gateway gateway;
  Client client;
  gateway.sessions.open({.account_id = 5}, client, gateway.now);
  wire::ServiceReply reply = Gateway::reply_to(gateway.world.take_asked()[0]);
  reply.status(wire::RpcStatus::RPC_NOT_FOUND);
  reply.body().lease(wire::LeaseReply{});
  gateway.sessions.on_reply(reply, gateway.now);
  EXPECT_THAT(client.ends, ElementsAre(EndReason::no_account));
  EXPECT_EQ(gateway.sessions.accounts(), 0U);
}

TEST(Sessions, AGatewayThatIsToldToLetGoReleasesTheAccountAndEndsItsSessions) {
  Gateway gateway;
  Client client;
  Client tab;
  gateway.open(client);
  gateway.open(tab, {.kind = SessionKind::web});
  wire::AccountEvent kick;
  kick.kind(wire::AccountEventKind::LEASE_KICK);
  kick.account_id(kAccount);
  kick.gateway_id(999);
  gateway.sessions.on_event(kick, gateway.now);
  EXPECT_THAT(client.ends, IsEmpty()) << "a kick of another gateway";
  kick.gateway_id(kGateway);
  gateway.sessions.on_event(kick, gateway.now);
  EXPECT_THAT(client.ends, ElementsAre(EndReason::kicked));
  EXPECT_THAT(tab.ends, ElementsAre(EndReason::kicked));
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
}

TEST(Sessions, CancelOnDisconnectCancelsTheAccountsOrdersAndTheLastSessionReleasesTheLease) {
  Gateway gateway;
  Client client;
  Client tab;
  const SessionId fix = gateway.open(client, {.cancel_on_disconnect = true});
  const SessionId web = gateway.open(tab, {.kind = SessionKind::web});
  gateway.placed(fix, client, Gateway::order(1, wire::Side::BUY, 10, 50));
  gateway.placed(fix, client, Gateway::order(2, wire::Side::BUY, 10, 20, "NIGHT"));

  gateway.sessions.close(fix, gateway.now);
  const auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 2U) << "a mass cancel to each market it has orders in";
  EXPECT_EQ(sent[0].body().mass_cancel().scope(), wire::MassCancelScope::ALL_ORDERS);
  EXPECT_EQ(sent[0].body().mass_cancel().account_id(), kAccount);
  EXPECT_EQ(sent[0].market_id(), 1);
  EXPECT_EQ(sent[1].market_id(), 2);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty()) << "the account still has a session";

  // A session without the option leaves the orders; being the last, it releases the lease.
  gateway.sessions.close(web, gateway.now);
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty());
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
  EXPECT_EQ(gateway.sessions.accounts(), 0U);
  EXPECT_THAT(client.ends, IsEmpty()) << "a session that closes is not told that it ended";
}

TEST(Sessions, AWebSessionIsToldOfAllItsAccountsOrdersAndAFixSessionOfItsOwn) {
  Gateway gateway;
  Client fix_client;
  Client other_fix;
  Client tab;
  const SessionId fix = gateway.open(fix_client);
  gateway.open(other_fix);
  gateway.open(tab, {.kind = SessionKind::web});
  gateway.sessions.submit(fix, Gateway::order(1, wire::Side::BUY, 10, 50), gateway.now);
  const auto sent = gateway.world.take_orders();
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::ORDER_ACCEPTED));
  ASSERT_EQ(fix_client.reports.size(), 1U);
  EXPECT_EQ(fix_client.reports[0].client_order_id(), 1U);
  EXPECT_THAT(other_fix.reports, IsEmpty());
  ASSERT_EQ(tab.reports.size(), 1U);
  EXPECT_EQ(tab.reports[0].client_order_id(), 0U) << "not its own number: it knows the order id";
  EXPECT_EQ(tab.reports[0].order_id(), fix_client.reports[0].order_id());
}

TEST(Sessions, ASessionBeyondItsRateIsRefusedAndOneThatKeepsAtItIsEnded) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client, {.kind = SessionKind::guest});
  for (std::uint64_t id = 1; id <= 20; ++id) {
    gateway.sessions.submit(session, Gateway::order(id, wire::Side::BUY, 1, 1), gateway.now);
  }
  EXPECT_EQ(gateway.world.take_orders().size(), 20U);
  gateway.sessions.submit(session, Gateway::order(21, wire::Side::BUY, 1, 1), gateway.now);
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::RATE_LIMIT_EXCEEDED);
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty());
  // Cancels count too.
  wire::OrderCancel cancel;
  cancel.client_order_id(22);
  cancel.original_client_order_id(1);
  for (int i = 0; i < 39; ++i) {
    gateway.sessions.cancel(session, cancel, gateway.now);
  }
  EXPECT_THAT(client.ends, IsEmpty());
  gateway.sessions.cancel(session, cancel, gateway.now);
  EXPECT_THAT(client.ends, ElementsAre(EndReason::rate_limit));
  EXPECT_EQ(gateway.sessions.accounts(), 0U) << "it was the account's only session";
}

TEST(Sessions, AnAccountThatWasResetIsLoadedAgainWithItsOrdersAsTheyAre) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 100, 50));
  wire::AccountEvent reset;
  reset.kind(wire::AccountEventKind::ACCOUNT_RESET);
  reset.account_id(kAccount);
  gateway.sessions.on_event(reset, gateway.now);
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  ASSERT_EQ(asked[0].body()._d(), wire::RpcKind::ACCOUNT_LOAD);
  wire::AccountPage page;
  page.cash(250'000 * kDollar);
  page.last_page(true);
  wire::ServiceReply reply = Gateway::reply_to(asked[0]);
  reply.body().account(page);
  gateway.sessions.on_reply(reply, gateway.now);
  const AccountRisk& risk = *gateway.sessions.risk_of(kAccount);
  EXPECT_EQ(risk.cash(), 250'000 * kDollar);
  EXPECT_EQ(risk.position(symbol_key("QUILO")), 0);
  EXPECT_EQ(risk.reserved_cash(), 5'000 * kDollar);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty()) << "its orders are not asked for again";

  // Merged into another account, it is nobody's here.
  wire::AccountEvent merged;
  merged.kind(wire::AccountEventKind::ACCOUNT_MERGED);
  merged.account_id(kAccount);
  gateway.sessions.on_event(merged, gateway.now);
  EXPECT_THAT(client.ends, ElementsAre(EndReason::no_account));
}

TEST(Sessions, AnOrderNoSessionPlacedIsToldToAFixSessionAndCancelledByTheExchangesId) {
  Gateway gateway;
  Client client;
  // A buy of 10 at $40 was open when the gateway took the account: an earlier session's.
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
  const SessionId session = gateway.open(client, {.kind = SessionKind::fix}, {open});
  ASSERT_EQ(gateway.sessions.open_orders(), 1U);

  // A fill of it is told to the FIX session, which has no number of its own for it.
  wire::ExecutionReport fill = open;
  fill.gateway_id(kGateway);
  fill.exec_type(ExecType::TRADE);
  fill.last_quantity(4);
  fill.last_price(40 * kDollar);
  fill.leaves_quantity(6);
  gateway.sessions.on_report(fill);
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 0U);
  EXPECT_EQ(told[0].order_id(), 5551U);

  // It is cancelled by the exchange's id; an id that is no order of the account's is not.
  wire::OrderCancel cancel;
  cancel.client_order_id(1);
  cancel.order_id(4444);
  cancel.symbol("QUILO");
  gateway.sessions.cancel(session, cancel, gateway.now);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::UNKNOWN_ORDER);
  cancel.client_order_id(2);
  cancel.order_id(5551);
  gateway.sessions.cancel(session, cancel, gateway.now);
  const auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  ASSERT_EQ(sent[0].body()._d(), wire::OrderRequestKind::CANCEL_ORDER);
  EXPECT_EQ(sent[0].body().cancel().original_client_order_id(), 900U);
  wire::ExecutionReport cancelled = Gateway::from_engine(sent[0], ExecType::CANCELED);
  cancelled.order_id(5551);
  cancelled.order_status(wire::OrderStatus::CLOSED_CANCELED);
  gateway.sessions.on_report(cancelled);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCELED);
  EXPECT_EQ(told[0].client_order_id(), 2U);
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
}

TEST(Sessions, AnAccountTakenWithOpenOrdersTellsTheirEnginesThatTheyAreThisGatewaysNow) {
  Gateway gateway;
  Client client;
  // Orders in two markets were open when the gateway took the account.
  wire::ExecutionReport first;
  first.market_id(1);
  first.account_id(kAccount);
  first.client_order_id(900);
  first.order_id(5551);
  first.symbol("QUILO");
  first.side(wire::Side::BUY);
  first.price(40 * kDollar);
  first.quantity(10);
  first.leaves_quantity(10);
  wire::ExecutionReport second = first;
  second.market_id(2);
  second.client_order_id(901);
  second.order_id(5552);
  second.symbol("NIGHT");
  second.price(20 * kDollar);
  const SessionId session = gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  auto asked = gateway.world.take_asked();
  gateway.grant(asked[0]);
  asked = gateway.world.take_asked();
  wire::AccountPage page;
  page.account_id(kAccount);
  page.cash(100'000 * kDollar);
  page.last_page(true);
  wire::ServiceReply reply = Gateway::reply_to(asked[0]);
  reply.body().account(page);
  gateway.sessions.on_reply(reply, gateway.now);
  asked = gateway.world.take_asked();
  wire::OrderStatusPage orders;
  orders.orders({first, second});
  reply = Gateway::reply_to(asked[0]);
  reply.body().order_status(orders);
  gateway.sessions.on_reply(reply, gateway.now);
  EXPECT_EQ(client.readies, 1);
  static_cast<void>(session);

  // Each market's engine is told once.
  auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 2U);
  for (const wire::OrderRequest& request : sent) {
    ASSERT_EQ(request.body()._d(), wire::OrderRequestKind::TAKE_ORDERS);
    EXPECT_EQ(request.body().take().account_id(), kAccount);
  }
  EXPECT_EQ(sent[0].market_id() + sent[1].market_id(), 3);
  // One answers. The other does not, and is told again when its time is up, and again.
  wire::ExecutionReport taken;
  taken.market_id(sent[0].market_id());
  taken.gateway_id(kGateway);
  taken.account_id(kAccount);
  taken.client_order_id(sent[0].body().take().client_order_id());
  taken.exec_type(ExecType::ORDERS_TAKEN);
  taken.affected_orders(1);
  gateway.sessions.on_report(taken);
  EXPECT_THAT(client.take(), IsEmpty()) << "no session's affair";
  for (int again = 0; again < 2; ++again) {
    gateway.now += 6 * kSecond;
    gateway.sessions.tick(gateway.now);
    const auto retried = gateway.world.take_orders();
    ASSERT_EQ(retried.size(), 1U);
    EXPECT_EQ(retried[0].body()._d(), wire::OrderRequestKind::TAKE_ORDERS);
    EXPECT_EQ(retried[0].market_id(), sent[1].market_id());
    gateway.world.take_asked();
  }
  EXPECT_THAT(client.take(), IsEmpty());
}

TEST(Sessions, WhenReportsAreLostForGoodEveryAccountIsLetGo) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 10, 50));
  gateway.sessions.reports_lost(gateway.now);
  // Its session is over, its lease given back; nothing of it is kept, and its order stays
  // where it is: the data service has every report, and the next logon loads the account.
  EXPECT_THAT(client.ends, ElementsAre(EndReason::lease_lost));
  EXPECT_EQ(gateway.sessions.accounts(), 0U);
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty());
}

TEST(Sessions, AMassCancelGoesToTheSymbolsMarketOrToEveryMarketTheAccountIsIn) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  wire::OrderMassCancel all;
  all.client_order_id(1);
  all.scope(wire::MassCancelScope::ALL_ORDERS);
  // With no orders anywhere it is done at once.
  gateway.sessions.mass_cancel(session, all, gateway.now);
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::MASS_CANCEL_DONE);
  EXPECT_EQ(told[0].affected_orders(), 0U);
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty());

  gateway.placed(session, client, Gateway::order(2, wire::Side::BUY, 10, 50));
  gateway.placed(session, client, Gateway::order(3, wire::Side::BUY, 10, 20, "NIGHT"));
  all.client_order_id(4);
  gateway.sessions.mass_cancel(session, all, gateway.now);
  auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 2U);
  // It is answered once, when both markets have answered, with what they cancelled together.
  wire::ExecutionReport done = Gateway::from_engine(sent[1], ExecType::MASS_CANCEL_DONE);
  done.affected_orders(1);
  gateway.sessions.on_report(done);
  EXPECT_THAT(client.take(), IsEmpty());
  done = Gateway::from_engine(sent[0], ExecType::MASS_CANCEL_DONE);
  done.affected_orders(2);
  gateway.sessions.on_report(done);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::MASS_CANCEL_DONE);
  EXPECT_EQ(told[0].client_order_id(), 4U);
  EXPECT_EQ(told[0].affected_orders(), 3U);

  // A market that does not answer: refused once, when its time is up, though the other answered.
  all.client_order_id(8);
  gateway.sessions.mass_cancel(session, all, gateway.now);
  sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 2U);
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::MASS_CANCEL_DONE));
  EXPECT_THAT(client.take(), IsEmpty());
  gateway.now += 6 * kSecond;
  gateway.sessions.tick(gateway.now);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCEL_REJECTED);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::EXCHANGE_BUSY);
  EXPECT_EQ(told[0].client_order_id(), 8U);
  gateway.world.take_asked();

  // The engine names the mass cancel in the report of each order it cancels,
  // and then says it is done: the session is told of its order under the
  // order's own number, and then of the mass cancel.
  const wire::OrderRequest resting =
      gateway.placed(session, client, Gateway::order(6, wire::Side::BUY, 10, 50));
  all.client_order_id(7);
  gateway.sessions.mass_cancel(session, all, gateway.now);
  sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 2U);
  wire::ExecutionReport cancelled = Gateway::from_engine(sent[0], ExecType::CANCELED);
  cancelled.original_client_order_id(resting.body().new_order().client_order_id());
  cancelled.order_status(wire::OrderStatus::CLOSED_CANCELED);
  gateway.sessions.on_report(cancelled);
  done = Gateway::from_engine(sent[0], ExecType::MASS_CANCEL_DONE);
  done.affected_orders(1);
  gateway.sessions.on_report(done);
  gateway.sessions.on_report(Gateway::from_engine(sent[1], ExecType::MASS_CANCEL_DONE));
  told = client.take();
  ASSERT_EQ(told.size(), 2U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCELED);
  EXPECT_EQ(told[0].client_order_id(), 6U);
  EXPECT_EQ(told[0].original_client_order_id(), 0U);
  EXPECT_EQ(told[1].exec_type(), ExecType::MASS_CANCEL_DONE);
  EXPECT_EQ(told[1].client_order_id(), 7U);
  EXPECT_EQ(gateway.sessions.open_orders(), 2U) << "the two that no report said were cancelled";

  wire::OrderMassCancel one;
  one.client_order_id(5);
  one.scope(wire::MassCancelScope::SYMBOL_ORDERS);
  one.symbol("NIGHT");
  gateway.sessions.mass_cancel(session, one, gateway.now);
  sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].market_id(), 2);
  EXPECT_STREQ(sent[0].body().mass_cancel().symbol().c_str(), "NIGHT");
  one.symbol("NOSUCH");
  gateway.sessions.mass_cancel(session, one, gateway.now);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::UNKNOWN_SYMBOL);
}

TEST(Sessions, ARequestToTheDataServiceThatIsNotAnsweredIsAskedAgain) {
  Gateway gateway;
  Client client;
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  const auto first = gateway.world.take_asked();
  gateway.sessions.tick(gateway.now + kSecond);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty());
  gateway.sessions.tick(gateway.now + (2 * kSecond));
  const auto again = gateway.world.take_asked();
  ASSERT_EQ(again.size(), 1U);
  EXPECT_TRUE(again[0] == first[0]) << "the same request: the data service answers it the same";
}

// A web connection made after the order was placed (the page was loaded again) names it by
// the exchange's id, and need not say what it is of.
TEST(Sessions, AnOrderOfAnEarlierSessionIsReplacedByTheExchangesIdAndIsTheReplacersFromThenOn) {
  Gateway gateway;
  Client client;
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
  const SessionId session = gateway.open(client, {.kind = SessionKind::web}, {open});

  // An id that is no order of the account's is not replaced.
  wire::OrderReplace replace;
  replace.client_order_id(1);
  replace.order_id(4444);
  replace.price(41 * kDollar);
  replace.quantity(20);
  gateway.sessions.replace(session, replace, gateway.now);
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCEL_REJECTED);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::UNKNOWN_ORDER);

  replace.client_order_id(2);
  replace.order_id(5551);
  gateway.sessions.replace(session, replace, gateway.now);
  auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].market_id(), 1);
  const wire::OrderReplace asked = sent[0].body().replace();
  EXPECT_EQ(asked.original_client_order_id(), 900U);
  EXPECT_STREQ(asked.symbol().c_str(), "QUILO") << "the order's own symbol";
  EXPECT_EQ(asked.quantity(), 20);

  wire::ExecutionReport replaced = Gateway::from_engine(sent[0], ExecType::REPLACED);
  replaced.order_id(5551);
  gateway.sessions.on_report(replaced);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::REPLACED);
  EXPECT_EQ(told[0].client_order_id(), 2U);
  EXPECT_EQ(told[0].original_client_order_id(), 0U) << "it had no number of the session's";
  EXPECT_EQ(gateway.sessions.risk_of(kAccount)->reserved_cash(), 820 * kDollar);

  // It is the session's own now, by the number the replacement gave it: a fill is told
  // under it, and it is cancelled by it.
  wire::ExecutionReport fill = replaced;
  fill.exec_type(ExecType::TRADE);
  fill.client_order_id(asked.client_order_id());
  fill.original_client_order_id(0);
  fill.last_quantity(5);
  fill.last_price(41 * kDollar);
  fill.leaves_quantity(15);
  gateway.sessions.on_report(fill);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 2U);
  wire::OrderCancel cancel;
  cancel.client_order_id(3);
  cancel.original_client_order_id(2);
  gateway.sessions.cancel(session, cancel, gateway.now);
  sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].body().cancel().original_client_order_id(), asked.client_order_id());
  EXPECT_STREQ(sent[0].body().cancel().symbol().c_str(), "QUILO");
  EXPECT_TRUE(gateway.sessions.risk_of(kAccount)->consistent());
}

TEST(Sessions, AReplacementByTheExchangesIdThatIsRefusedLeavesTheOrderAsItWas) {
  Gateway gateway;
  Client client;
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
  const SessionId session = gateway.open(client, {.kind = SessionKind::web}, {open});
  wire::OrderReplace replace;
  replace.client_order_id(1);
  replace.order_id(5551);
  replace.price(41 * kDollar);
  replace.quantity(20);
  gateway.sessions.replace(session, replace, gateway.now);
  const auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  wire::ExecutionReport refused = Gateway::from_engine(sent[0], ExecType::CANCEL_REJECTED);
  refused.reject_reason(RejectReason::TOO_LATE_TO_CANCEL);
  gateway.sessions.on_report(refused);
  const auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 1U);
  EXPECT_EQ(gateway.sessions.risk_of(kAccount)->reserved_cash(), 400 * kDollar);
  // The number is free again, and the order can be asked about again.
  gateway.sessions.replace(session, replace, gateway.now);
  EXPECT_EQ(gateway.world.take_orders().size(), 1U);
  EXPECT_THAT(client.take(), IsEmpty());
}

TEST(Sessions, ASessionIsToldWhenItsAccountWasChangedFromOutside) {
  struct Watching : Client {
    void changed() override { ++changes; }
    int changes = 0;
  };
  Gateway gateway;
  Watching client;
  gateway.open(client);
  wire::AccountEvent reset;
  reset.kind(wire::AccountEventKind::ACCOUNT_RESET);
  reset.account_id(kAccount);
  gateway.sessions.on_event(reset, gateway.now);
  EXPECT_EQ(client.changes, 0) << "not before what it has now is known";
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  wire::AccountPage page;
  page.cash(250'000 * kDollar);
  page.last_page(true);
  wire::ServiceReply reply = Gateway::reply_to(asked[0]);
  reply.body().account(page);
  gateway.sessions.on_reply(reply, gateway.now);
  EXPECT_EQ(client.changes, 1);
}

// Spec 05: an order that does not say what is to happen when it meets the account's own
// has what the account's owner chose.
TEST(Sessions, AnOrderThatNamesNoSelfTradePreventionHasTheAccountsOwn) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  // An account that has chosen nothing: the order goes as it came, and the engine decides.
  gateway.sessions.submit(session, Gateway::order(1, wire::Side::BUY, 10, 50), gateway.now);
  auto sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].body().new_order().self_trade_prevention(),
            wire::SelfTradePrevention::ACCOUNT_DEFAULT);

  // The owner chooses; the data service says the account has changed, and it is loaded again.
  wire::AccountEvent changed;
  changed.kind(wire::AccountEventKind::ACCOUNT_CHANGED);
  changed.account_id(kAccount);
  gateway.sessions.on_event(changed, gateway.now);
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  wire::AccountPage page;
  page.cash(100'000 * kDollar);
  page.self_trade_prevention(wire::SelfTradePrevention::CANCEL_OLDEST);
  page.last_page(true);
  wire::ServiceReply reply = Gateway::reply_to(asked[0]);
  reply.body().account(page);
  gateway.sessions.on_reply(reply, gateway.now);

  gateway.sessions.submit(session, Gateway::order(2, wire::Side::BUY, 10, 50), gateway.now);
  sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].body().new_order().self_trade_prevention(),
            wire::SelfTradePrevention::CANCEL_OLDEST);
  // An order that says goes as it says.
  wire::OrderNew own = Gateway::order(3, wire::Side::BUY, 10, 50);
  own.self_trade_prevention(wire::SelfTradePrevention::CANCEL_BOTH);
  gateway.sessions.submit(session, own, gateway.now);
  sent = gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].body().new_order().self_trade_prevention(),
            wire::SelfTradePrevention::CANCEL_BOTH);
}

}  // namespace
}  // namespace dse::gateway
