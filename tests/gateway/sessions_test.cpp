#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/dds/report_rows.hpp"
#include "dse/gateway/sessions.hpp"
#include "stand_ins.hpp"

// § Gateway, the internal session API: what every kind of client goes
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
  // (Each market was told of the account before.)
  EXPECT_EQ(sent[0].gateway_seq(), 2U);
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
  EXPECT_EQ(more[0].gateway_seq(), 3U);
  EXPECT_EQ(more[1].market_id(), 2);
  EXPECT_EQ(more[1].gateway_seq(), 2U);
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

TEST(Sessions, AnOrderThatFillsWhileItsReplacementIsRefusedIsGone) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  const wire::OrderRequest placed =
      gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 100, 50));
  wire::OrderReplace replace;
  replace.client_order_id(2);
  replace.original_client_order_id(1);
  replace.symbol("QUILO");
  replace.price(40 * kDollar);
  replace.quantity(100);
  gateway.sessions.replace(session, replace, gateway.now);
  const auto sent = gateway.world.take_orders();
  // The engine fills it, and then has nothing to replace.
  wire::ExecutionReport filled = Gateway::from_engine(placed, ExecType::TRADE);
  filled.last_quantity(100);
  filled.last_price(50 * kDollar);
  filled.leaves_quantity(0);
  gateway.sessions.on_report(filled);
  EXPECT_EQ(gateway.sessions.open_orders(), 1U) << "until the engine has said what it did";
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::CANCEL_REJECTED));
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
  const AccountRisk& risk = *gateway.sessions.risk_of(kAccount);
  EXPECT_EQ(risk.open_orders(), 0U) << "one that stayed would count against the 500";
  EXPECT_EQ(risk.reserved_cash(), 0);
}

// An engine that stood still for longer than the gateway waits: the replacement was refused to
// its session, and is made all the same.
TEST(Sessions, AReplacementThatIsMadeAfterItWasGivenUpOnChangesTheOrder) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 100, 50));
  wire::OrderReplace replace;
  replace.client_order_id(2);
  replace.original_client_order_id(1);
  replace.symbol("QUILO");
  replace.price(40 * kDollar);
  replace.quantity(200);
  gateway.sessions.replace(session, replace, gateway.now);
  const auto first = gateway.world.take_orders();
  gateway.now += 5 * kSecond;
  gateway.sessions.tick(gateway.now);
  auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCEL_REJECTED);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::EXCHANGE_BUSY);
  const AccountRisk& risk = *gateway.sessions.risk_of(kAccount);
  EXPECT_EQ(risk.reserved_cash(), 5'000 * kDollar);
  // The client asks once more, for something else.
  replace.client_order_id(3);
  replace.quantity(300);
  gateway.sessions.replace(session, replace, gateway.now);
  const auto second = gateway.world.take_orders();
  ASSERT_EQ(second.size(), 1U);

  // And the engine is back: it had made the first, and does not know the order of the second.
  wire::ExecutionReport replaced = Gateway::from_engine(first[0], ExecType::REPLACED);
  gateway.sessions.on_report(replaced);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::RESTATED) << "nobody is waiting for a replacement";
  EXPECT_EQ(told[0].client_order_id(), 1U);
  EXPECT_EQ(told[0].quantity(), 200);
  gateway.sessions.on_report(Gateway::from_engine(second[0], ExecType::CANCEL_REJECTED));
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 3U);
  EXPECT_EQ(gateway.sessions.open_orders(), 1U);
  EXPECT_EQ(risk.open_orders(), 1U);
  EXPECT_EQ(risk.reserved_cash(), 8'000 * kDollar) << "200 at $40";

  // The order is still 1 for its client, and the engine knows it by the replacement's id.
  wire::OrderCancel cancel;
  cancel.client_order_id(4);
  cancel.original_client_order_id(1);
  gateway.sessions.cancel(session, cancel, gateway.now);
  const auto canceled = gateway.world.take_orders();
  ASSERT_EQ(canceled.size(), 1U);
  EXPECT_EQ(canceled[0].body().cancel().original_client_order_id(),
            first[0].body().replace().client_order_id());
  gateway.sessions.on_report(Gateway::from_engine(canceled[0], ExecType::CANCELED));
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
  EXPECT_EQ(risk.reserved_cash(), 0);
}

TEST(Sessions, ARefusalThatComesAfterTheGatewaysOwnIsNotToldAgain) {
  Gateway gateway;
  Client client;
  const SessionId session = gateway.open(client);
  gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 100, 50));
  wire::OrderCancel cancel;
  cancel.client_order_id(2);
  cancel.original_client_order_id(1);
  gateway.sessions.cancel(session, cancel, gateway.now);
  const auto sent = gateway.world.take_orders();
  gateway.sessions.tick(gateway.now + (5 * kSecond));
  EXPECT_EQ(client.take().size(), 1U);
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::CANCEL_REJECTED));
  EXPECT_THAT(client.take(), IsEmpty());
  EXPECT_EQ(gateway.sessions.open_orders(), 1U);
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

  // The engine had it after all: the order is open, and set aside for again. Whoever placed it
  // was told otherwise, so it is cancelled at once, and all of it is told to the account.
  gateway.sessions.on_report(Gateway::from_engine(sent[0], ExecType::ORDER_ACCEPTED));
  EXPECT_EQ(risk.reserved_cash(), 5'000 * kDollar);
  EXPECT_EQ(gateway.sessions.open_orders(), 1U);
  EXPECT_TRUE(risk.consistent());
  const auto withdrawn = gateway.world.take_orders();
  ASSERT_EQ(withdrawn.size(), 1U);
  ASSERT_EQ(withdrawn[0].body()._d(), wire::OrderRequestKind::CANCEL_ORDER);
  EXPECT_EQ(withdrawn[0].body().cancel().original_client_order_id(),
            sent[0].body().new_order().client_order_id());
  EXPECT_EQ(withdrawn[0].body().cancel().account_id(), kAccount);
  // Some of it was filled before the cancel came.
  gateway.fill(sent[0], 40, 50, 60);
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty()) << "asked once";
  gateway.sessions.on_report(Gateway::from_engine(withdrawn[0], ExecType::CANCELED));
  EXPECT_EQ(risk.reserved_cash(), 0);
  EXPECT_EQ(risk.cash(), 98'000 * kDollar);
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
  EXPECT_TRUE(risk.consistent());
  client.take();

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

TEST(Sessions, AReleaseIsSaidAgainUntilItIsHeardOrTheAccountIsWantedAgain) {
  Gateway gateway;
  Client client;
  gateway.sessions.close(gateway.open(client), gateway.now);
  const auto released = gateway.world.take_asked();
  ASSERT_EQ(released.size(), 1U);
  EXPECT_EQ(gateway.sessions.releasing(), 1U);
  // The data service was gone, and another takes its place.
  gateway.now += kSecond / 2;
  gateway.sessions.tick(gateway.now);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty());
  gateway.now += kSecond / 2;
  gateway.sessions.tick(gateway.now);
  const auto again = gateway.world.take_asked();
  ASSERT_EQ(again.size(), 1U);
  EXPECT_EQ(again[0], released[0]);
  wire::ServiceReply heard = Gateway::reply_to(again[0]);
  heard.body().lease(wire::LeaseReply{});
  gateway.sessions.on_reply(heard, gateway.now);
  EXPECT_EQ(gateway.sessions.releasing(), 0U);
  gateway.now += 5 * kSecond;
  gateway.sessions.tick(gateway.now);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty());

  // One whose client comes back here is not let go of once more: it would lose the account.
  Client back;
  const SessionId session = gateway.open(back);
  gateway.sessions.close(session, gateway.now);
  EXPECT_EQ(gateway.sessions.releasing(), 1U);
  gateway.world.take_asked();
  Client once_more;
  gateway.open(once_more);
  EXPECT_EQ(gateway.sessions.releasing(), 0U);

  // Nobody answers: it is said for as long as the lease can last.
  Gateway alone;
  alone.sessions.close(alone.open(client), alone.now);
  for (int second = 0; second < 15; ++second) {
    EXPECT_EQ(alone.sessions.releasing(), 1U);
    alone.now += kSecond;
    alone.sessions.tick(alone.now);
  }
  EXPECT_EQ(alone.sessions.releasing(), 0U);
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

// § Security: a crowd of guests, each within its own rate, is held to what all may send together;
// whoever is signed in is not counted with them.
TEST(Sessions, AllGuestsTogetherAreHeldToARateAndNoneIsLoggedOutForTheOthers) {
  Gateway gateway;
  std::array<Client, 60> crowd;
  std::vector<SessionId> guests;
  guests.reserve(crowd.size());
  for (std::size_t i = 0; i < crowd.size(); ++i) {
    guests.push_back(gateway.open(crowd[i], {.account_id = 100 + i, .kind = SessionKind::guest}));
  }
  std::uint64_t number = 0;
  for (const SessionId guest : guests) {
    for (int i = 0; i < 20; ++i) {
      gateway.sessions.submit(guest, Gateway::order(++number, wire::Side::BUY, 1, 1), gateway.now);
    }
  }
  EXPECT_EQ(gateway.world.take_orders().size(), 1000U);
  auto told = crowd.back().take();
  ASSERT_EQ(told.size(), 20U);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::RATE_LIMIT_EXCEEDED);
  for (const Client& client : crowd) {
    EXPECT_THAT(client.ends, IsEmpty());
  }
  Client person;
  const SessionId signed_in = gateway.open(person, {.account_id = 99, .kind = SessionKind::web});
  gateway.sessions.submit(signed_in, Gateway::order(1, wire::Side::BUY, 1, 1), gateway.now);
  EXPECT_EQ(gateway.world.take_orders().size(), 1U);
  // A tenth of a second later there is room for fifty.
  gateway.now += 100'000'000;
  for (const SessionId guest : guests) {
    gateway.sessions.submit(guest, Gateway::order(++number, wire::Side::BUY, 1, 1), gateway.now);
  }
  EXPECT_EQ(gateway.world.take_orders().size(), 50U);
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

// An account that a gateway takes: what happens to its orders is told to the gateway that had them
// until their engine has heard of the new one, and from then on to that one. So the engines are
// told first, and the account is loaded when the data service counts all that was told elsewhere.
struct Taking : ::testing::Test {
  /// The account as the data service has it when it counts market 1's reports up to `counts`.
  void account(std::uint64_t counts, std::int64_t dollars, std::int64_t shares) {
    const auto asked = gateway.world.take_asked();
    ASSERT_EQ(asked.size(), 1U);
    ASSERT_EQ(asked[0].body()._d(), wire::RpcKind::ACCOUNT_LOAD);
    wire::Position position;
    position.symbol("QUILO");
    position.quantity(shares);
    wire::AccountPage page;
    page.account_id(kAccount);
    page.cash(dollars * kDollar);
    page.positions({position});
    page.last_page(true);
    page.counted({counted(1, counts), counted(2, 1'000)});
    wire::ServiceReply reply = Gateway::reply_to(asked[0]);
    reply.body().account(page);
    gateway.sessions.on_reply(reply, gateway.now);
  }
  void open_orders(std::uint64_t counts, const std::vector<wire::ExecutionReport>& orders) {
    const auto asked = gateway.world.take_asked();
    ASSERT_EQ(asked.size(), 1U);
    ASSERT_EQ(asked[0].body()._d(), wire::RpcKind::ORDER_STATUS);
    wire::OrderStatusPage page;
    for (const wire::ExecutionReport& order : orders) {
      dds::put_report(page.orders(), page.more(), order);
    }
    page.counted({counted(1, counts), counted(2, 1'000)});
    wire::ServiceReply reply = Gateway::reply_to(asked[0]);
    reply.body().order_status(page);
    gateway.sessions.on_reply(reply, gateway.now);
  }
  static wire::Counted counted(std::uint16_t market_id, std::uint64_t report_seq) {
    wire::Counted market;
    market.market_id(market_id);
    market.report_seq(report_seq);
    return market;
  }
  /// The account's buy of 100 QUILO at $40, as market 1's report `seq` leaves it: open for
  /// `leaves` after a fill of `last`.
  static wire::ExecutionReport bought(std::uint64_t seq, std::int64_t last, std::int64_t leaves) {
    wire::ExecutionReport report;
    report.market_id(1);
    report.report_seq(seq);
    report.gateway_id(kGateway);
    report.account_id(kAccount);
    report.client_order_id(900);
    report.order_id(5551);
    report.exec_type(last > 0 ? ExecType::TRADE : ExecType::ORDER_ACCEPTED);
    report.symbol("QUILO");
    report.side(wire::Side::BUY);
    report.price(40 * kDollar);
    report.quantity(100);
    report.last_quantity(last);
    report.last_price(last > 0 ? 40 * kDollar : 0);
    report.leaves_quantity(leaves);
    return report;
  }
  [[nodiscard]] const AccountRisk& risk() const { return *gateway.sessions.risk_of(kAccount); }

  Gateway gateway;
  Client client;
};

TEST_F(Taking, EachEngineAtWorkIsToldBeforeTheAccountIsAskedFor) {
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  // The lease is given, and nothing is answered by the engines yet.
  wire::LeaseReply lease;
  lease.granted(true);
  lease.expires_at(gateway.now + (15 * kSecond));
  wire::ServiceReply reply = Gateway::reply_to(gateway.world.take_asked().at(0));
  reply.body().lease(lease);
  gateway.sessions.on_reply(reply, gateway.now);
  ASSERT_EQ(gateway.world.to_engines.size(), 2U);
  EXPECT_EQ(gateway.world.to_engines[0].body().take().account_id(), kAccount);
  EXPECT_EQ(gateway.world.to_engines[0].market_id() + gateway.world.to_engines[1].market_id(), 3);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty());
  gateway.taken();
  account(0, 100'000, 500);
  open_orders(0, {});
  EXPECT_EQ(client.readies, 1);
  EXPECT_THAT(client.take(), IsEmpty()) << "no session's affair";
}

TEST_F(Taking, TheAccountIsAskedForUntilWhatWasToldElsewhereIsCounted) {
  // The order was filled for 30 and then for 50 before the engine heard of this gateway (report
  // 12), and the data service has counted only the first of the two when it is asked.
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  gateway.grant(gateway.world.take_asked().at(0));
  // (The stand-in's engines answered with no number; market 1's says it again with its own.)
  wire::ExecutionReport taken;
  taken.market_id(1);
  taken.gateway_id(kGateway);
  taken.account_id(kAccount);
  taken.client_order_id(std::numeric_limits<std::uint64_t>::max());  // asked again since
  taken.exec_type(ExecType::ORDERS_TAKEN);
  taken.affected_orders(1);
  taken.report_seq(12);
  gateway.world.take_asked();
  gateway.sessions.on_report(taken);
  account(11, 98'800, 530);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty()) << "not at once";
  gateway.now += 10'000'000;
  gateway.sessions.tick(gateway.now);
  account(12, 96'800, 580);
  open_orders(12, {bought(11, 50, 20)});
  EXPECT_EQ(client.readies, 1);
  EXPECT_EQ(risk().cash(), 96'800 * kDollar);
  EXPECT_EQ(risk().reserved_cash(), 800 * kDollar);
  EXPECT_EQ(risk().position(symbol_key("QUILO")), 580);
}

TEST_F(Taking, AFillWhileTheAccountIsLoadedIsCountedOnce) {
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  gateway.grant(gateway.world.take_asked().at(0));
  // Three fills are told while the account is being loaded. The cash the data service gives counts
  // the first, its open order the first two.
  gateway.sessions.on_report(bought(20, 10, 90));
  gateway.sessions.on_report(bought(21, 20, 70));
  gateway.sessions.on_report(bought(22, 30, 40));
  account(20, 99'600, 510);
  EXPECT_THAT(client.take(), IsEmpty());
  open_orders(21, {bought(21, 20, 70)});
  EXPECT_EQ(client.readies, 1);
  EXPECT_EQ(risk().cash(), 97'600 * kDollar) << "$100,000 less 60 at $40";
  EXPECT_EQ(risk().position(symbol_key("QUILO")), 560);
  EXPECT_EQ(risk().reserved_cash(), 1'600 * kDollar);
  // The session is told of the one that what it began with did not have.
  const auto told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].report_seq(), 22U);
}

TEST_F(Taking, AnOrderThatEndedMeanwhileIsNotOpen) {
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  gateway.grant(gateway.world.take_asked().at(0));
  gateway.sessions.on_report(bought(20, 100, 0));
  account(20, 96'000, 600);
  open_orders(20, {});
  EXPECT_EQ(risk().cash(), 96'000 * kDollar);
  EXPECT_EQ(risk().buying_power(), 96'000 * kDollar);
  EXPECT_EQ(gateway.sessions.open_orders(), 0U);
}

TEST_F(Taking, AFillThatTheCashAskedForAgainDoesNotCountStays) {
  gateway.open(client, {}, {bought(0, 0, 100)});
  gateway.sessions.on_report(bought(30, 10, 90));
  wire::AccountEvent credit;
  credit.kind(wire::AccountEventKind::ACCOUNT_CREDITED);
  credit.account_id(kAccount);
  gateway.sessions.on_event(credit, gateway.now);
  // Behind what was applied here already: asked again.
  account(29, 150'000, 500);
  EXPECT_EQ(risk().cash(), 99'600 * kDollar);
  gateway.now += 10'000'000;
  gateway.sessions.tick(gateway.now);
  // A fill while it is asked, which the answer does not count; and one that it counts, whose report
  // comes after it.
  gateway.sessions.on_report(bought(31, 10, 80));
  account(30, 149'600, 510);
  EXPECT_EQ(risk().cash(), 149'200 * kDollar);
  gateway.sessions.on_event(credit, gateway.now);
  account(32, 158'800, 530);
  gateway.sessions.on_report(bought(32, 10, 70));
  EXPECT_EQ(risk().cash(), 158'800 * kDollar);
  EXPECT_EQ(risk().position(symbol_key("QUILO")), 530);
  EXPECT_EQ(risk().reserved_cash(), 2'800 * kDollar);
}

TEST_F(Taking, AChangeWhileItIsBeingLoadedAgainHasItLoadedOnceMore) {
  gateway.open(client);
  wire::AccountEvent credit;
  credit.kind(wire::AccountEventKind::ACCOUNT_CREDITED);
  credit.account_id(kAccount);
  gateway.sessions.on_event(credit, gateway.now);
  gateway.sessions.on_event(credit, gateway.now);
  account(1, 110'000, 500);
  account(1, 120'000, 500);
  EXPECT_EQ(risk().cash(), 120'000 * kDollar);
  EXPECT_THAT(gateway.world.take_asked(), IsEmpty());
}

// A client that goes and comes back at once: the engine's answer to the first time arrives while
// the account is asked for again, and what is reported until it is given is heard by nobody.
TEST_F(Taking, AnAnswerFromBeforeTheAccountWasLetGoDoesNotCount) {
  gateway.world.at_work = {1};
  const auto grant = [&](const wire::ServiceRequest& asked) {
    wire::LeaseReply lease;
    lease.granted(true);
    lease.expires_at(gateway.now + (15 * kSecond));
    wire::ServiceReply reply = Gateway::reply_to(asked);
    reply.body().lease(lease);
    gateway.sessions.on_reply(reply, gateway.now);
  };
  const auto answer = [&](const wire::OrderRequest& take, std::uint64_t seq,
                          std::uint32_t affected) {
    wire::ExecutionReport report;
    report.market_id(1);
    report.gateway_id(kGateway);
    report.account_id(kAccount);
    report.client_order_id(take.body().take().client_order_id());
    report.exec_type(ExecType::ORDERS_TAKEN);
    report.affected_orders(affected);
    report.report_seq(seq);
    gateway.sessions.on_report(report);
  };
  const SessionId first = gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  grant(gateway.world.take_asked().at(0));
  const auto before = gateway.world.take_orders();
  ASSERT_EQ(before.size(), 1U);
  gateway.sessions.close(first, gateway.now);
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 2U) << "it is given back, and asked for";
  answer(before[0], 10, 1);
  gateway.sessions.on_report(bought(11, 30, 70));
  grant(asked[1]);
  const auto after = gateway.world.take_orders();
  ASSERT_EQ(after.size(), 1U);
  answer(after[0], 12, 0);
  // The data service has not counted the fill, nor has the gateway: it is asked again.
  account(10, 100'000, 500);
  gateway.now += kSecond;
  gateway.sessions.tick(gateway.now);
  EXPECT_EQ(client.readies, 0);
  account(12, 98'800, 530);
  open_orders(12, {bought(11, 30, 70)});
  EXPECT_EQ(client.readies, 1);
  EXPECT_EQ(risk().cash(), 98'800 * kDollar);
}

TEST_F(Taking, ALeaseThatRanOutWhileTheGatewayStoodStillIsNotToldToTheEngines) {
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  const auto asked = gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  wire::LeaseReply lease;
  lease.granted(true);
  lease.holder_gateway_id(kGateway);
  lease.expires_at(gateway.now + (15 * kSecond));
  wire::ServiceReply reply = Gateway::reply_to(asked[0]);
  reply.body().lease(lease);
  // The answer was there at once, and is read half a minute later.
  gateway.now += 31 * kSecond;
  gateway.sessions.on_reply(reply, gateway.now);
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty()) << "the account may be another's since";
  const auto again = gateway.world.take_asked();
  ASSERT_EQ(again.size(), 1U);
  EXPECT_EQ(again[0].body().lease().action(), wire::LeaseAction::ACQUIRE);
  gateway.grant(again[0]);
  account(0, 100'000, 500);
  open_orders(0, {});
  EXPECT_EQ(client.readies, 1);
}

TEST_F(Taking, AnEngineThatWasToldOtherwiseSaysSoAndTheAccountIsLoadedAnew) {
  const SessionId session = gateway.open(client);
  gateway.placed(session, client, Gateway::order(1, wire::Side::BUY, 10, 50));
  const auto keep = [&](std::int64_t seconds) {
    for (std::int64_t i = 0; i < seconds; ++i) {
      gateway.now += kSecond;
      gateway.sessions.tick(gateway.now);
      for (const wire::ServiceRequest& request : gateway.world.take_asked()) {
        if (request.body()._d() == wire::RpcKind::LEASE &&
            request.body().lease().action() == wire::LeaseAction::RENEW) {
          wire::LeaseReply lease;
          lease.granted(true);
          lease.expires_at(gateway.now + (15 * kSecond));
          wire::ServiceReply reply = Gateway::reply_to(request);
          reply.body().lease(lease);
          gateway.sessions.on_reply(reply, gateway.now);
        }
      }
    }
  };
  keep(20);
  EXPECT_THAT(gateway.world.take_orders(), IsEmpty());
  keep(12);
  // The engine of the market it has an order in, and no other; it knows, and nothing changes.
  ASSERT_EQ(gateway.world.to_engines.size(), 1U);
  EXPECT_EQ(gateway.world.to_engines[0].market_id(), 1);
  gateway.taken();
  EXPECT_THAT(client.ends, IsEmpty());
  // Another gateway, that thought the account its own, has taken them meanwhile.
  keep(30);
  gateway.taken(1);
  EXPECT_THAT(client.ends, ::testing::ElementsAre(EndReason::lease_lost));
}

TEST_F(Taking, AnEngineThatDoesNotAnswerIsNotWaitedForAndItsMarketIsMadeSureOfLater) {
  gateway.sessions.open({.account_id = kAccount}, client, gateway.now);
  wire::LeaseReply lease;
  lease.granted(true);
  lease.expires_at(gateway.now + (60 * kSecond));
  wire::ServiceReply reply = Gateway::reply_to(gateway.world.take_asked().at(0));
  reply.body().lease(lease);
  gateway.sessions.on_reply(reply, gateway.now);
  gateway.world.take_orders();  // lost, both of them
  gateway.now += kSecond;
  gateway.sessions.tick(gateway.now);
  account(5, 100'000, 500);
  open_orders(5, {bought(4, 0, 100)});
  EXPECT_EQ(client.readies, 1);
  // Told again every five seconds until they answer.
  for (int again = 0; again < 2; ++again) {
    gateway.now += 5 * kSecond;
    gateway.sessions.tick(gateway.now);
    gateway.world.take_asked();
    EXPECT_GE(gateway.world.to_engines.size(), 2U);
    if (again == 0) {
      gateway.world.take_orders();
    }
  }
  // The account has no order in the second market: its cash is asked for once more, no more. In the
  // first it has one, and what became of it meanwhile was told to nobody: the account is let go,
  // and loaded whole when its client is back.
  gateway.taken(0, 9);
  EXPECT_THAT(client.ends, ElementsAre(EndReason::lease_lost));
  EXPECT_EQ(gateway.sessions.accounts(), 0U);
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

// § Market rules: an order that does not say what is to happen when it meets the account's own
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
