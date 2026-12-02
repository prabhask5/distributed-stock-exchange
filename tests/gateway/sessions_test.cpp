#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/gateway/sessions.hpp"

// Spec 07, the internal session API: what every kind of client goes
// through. The engine and the data service are stood in for here; the tests
// say what they answer.

namespace dse::gateway {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using wire::ExecType;
using wire::RejectReason;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kStart = 1'800'000'000 * kSecond;
constexpr Money kDollar = 10'000;
constexpr std::uint64_t kGateway = 501;
constexpr std::uint64_t kAccount = 1'000'042;

/// What a session was told.
struct Client : SessionSink {
  void ready() override { ++readies; }
  void report(const wire::ExecutionReport& report) override { reports.push_back(report); }
  void ended(EndReason reason) override { ends.push_back(reason); }

  /// The reports since the last look.
  std::vector<wire::ExecutionReport> take() { return std::exchange(reports, {}); }

  int readies = 0;
  std::vector<wire::ExecutionReport> reports;
  std::vector<EndReason> ends;
};

/// The engines and the data service as the gateway sees them: what it sent
/// is kept, and the test answers.
struct World : Ports {
  bool to_engine(const wire::OrderRequest& request) override {
    if (!engine_up) {
      return false;
    }
    to_engines.push_back(request);
    return true;
  }
  void to_data_service(const wire::ServiceRequest& request) override { to_data.push_back(request); }
  [[nodiscard]] std::optional<SymbolInfo> symbol(SymbolKey symbol) const override {
    if (symbol == symbol_key("QUILO")) {
      return SymbolInfo{.market_id = 1, .far_band = quilo_band};
    }
    if (symbol == symbol_key("NIGHT")) {
      return SymbolInfo{.market_id = 2, .far_band = 30 * kDollar};
    }
    return std::nullopt;
  }

  std::vector<wire::OrderRequest> take_orders() { return std::exchange(to_engines, {}); }
  std::vector<wire::ServiceRequest> take_asked() { return std::exchange(to_data, {}); }

  bool engine_up = true;
  std::int64_t quilo_band = 55 * kDollar;
  std::vector<wire::OrderRequest> to_engines;
  std::vector<wire::ServiceRequest> to_data;
};

struct Gateway {
  Gateway() : sessions({.gateway_id = kGateway}, world) {}

  /// The data service's answer to `request`, with `body`.
  static wire::ServiceReply reply_to(const wire::ServiceRequest& request) {
    wire::ServiceReply reply;
    reply.protocol_version(wire::PROTOCOL_VERSION);
    reply.requester_id(request.requester_id());
    reply.correlation_id(request.correlation_id());
    reply.status(wire::RpcStatus::RPC_OK);
    return reply;
  }

  void grant(const wire::ServiceRequest& request, bool granted = true,
             std::uint64_t holder = kGateway) {
    wire::LeaseReply lease;
    lease.granted(granted);
    lease.holder_gateway_id(holder);
    lease.expires_at(now + (15 * kSecond));
    wire::ServiceReply reply = reply_to(request);
    reply.body().lease(lease);
    sessions.on_reply(reply, now);
  }

  /// Opens a session and lets the data service answer: the lease, the
  /// account with `dollars` and 500 QUILO, and its open orders.
  SessionId open(Client& client, SessionOptions options = {},
                 const std::vector<wire::ExecutionReport>& open_orders = {},
                 std::int64_t dollars = 100'000) {
    options.account_id = options.account_id == 0 ? kAccount : options.account_id;
    const SessionId id = sessions.open(options, client, now);
    auto asked = world.take_asked();
    if (asked.empty()) {
      return id;  // the account was loaded already
    }
    EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::ACQUIRE);
    grant(asked[0]);
    asked = world.take_asked();
    EXPECT_EQ(asked[0].body()._d(), wire::RpcKind::ACCOUNT_LOAD);
    wire::Position position;
    position.symbol("QUILO");
    position.quantity(500);
    wire::AccountPage page;
    page.account_id(options.account_id);
    page.cash(dollars * kDollar);
    page.positions({position});
    page.last_page(true);
    wire::ServiceReply reply = reply_to(asked[0]);
    reply.body().account(page);
    sessions.on_reply(reply, now);
    asked = world.take_asked();
    EXPECT_EQ(asked[0].body()._d(), wire::RpcKind::ORDER_STATUS);
    EXPECT_TRUE(asked[0].body().order_status().open_only());
    wire::OrderStatusPage orders;
    orders.orders(open_orders);
    reply = reply_to(asked[0]);
    reply.body().order_status(orders);
    sessions.on_reply(reply, now);
    return id;
  }

  static wire::OrderNew order(std::uint64_t id, wire::Side side, std::int64_t quantity,
                              std::int64_t dollars, const char* symbol = "QUILO") {
    wire::OrderNew order;
    order.account_id(666);  // not the session's: the gateway puts the right one
    order.client_order_id(id);
    order.symbol(symbol);
    order.side(side);
    order.type(wire::OrderType::LIMIT);
    order.price(dollars * kDollar);
    order.quantity(quantity);
    return order;
  }

  /// The engine's report about the order of `request`.
  [[nodiscard]] static wire::ExecutionReport from_engine(const wire::OrderRequest& request,
                                                         ExecType type) {
    wire::ExecutionReport report;
    report.market_id(request.market_id());
    report.gateway_id(request.gateway_id());
    report.exec_type(type);
    switch (request.body()._d()) {
      case wire::OrderRequestKind::NEW_ORDER: {
        const wire::OrderNew& order = request.body().new_order();
        report.account_id(order.account_id());
        report.client_order_id(order.client_order_id());
        report.symbol(order.symbol());
        report.side(order.side());
        report.price(order.price());
        report.quantity(order.quantity());
        report.leaves_quantity(order.quantity());
        report.order_id(order.client_order_id() + 7);
        break;
      }
      case wire::OrderRequestKind::CANCEL_ORDER:
        report.account_id(request.body().cancel().account_id());
        report.client_order_id(request.body().cancel().client_order_id());
        report.original_client_order_id(request.body().cancel().original_client_order_id());
        break;
      case wire::OrderRequestKind::REPLACE_ORDER:
        report.account_id(request.body().replace().account_id());
        report.client_order_id(request.body().replace().client_order_id());
        report.original_client_order_id(request.body().replace().original_client_order_id());
        report.price(request.body().replace().price());
        report.quantity(request.body().replace().quantity());
        report.leaves_quantity(request.body().replace().quantity());
        break;
      default:
        report.account_id(request.body().mass_cancel().account_id());
        report.client_order_id(request.body().mass_cancel().client_order_id());
        break;
    }
    return report;
  }

  /// A fill of `quantity` at `dollars` of the order of `request`.
  void fill(const wire::OrderRequest& request, std::int64_t quantity, std::int64_t dollars,
            std::int64_t leaves) {
    wire::ExecutionReport report = from_engine(request, ExecType::TRADE);
    report.last_quantity(quantity);
    report.last_price(dollars * kDollar);
    report.leaves_quantity(leaves);
    sessions.on_report(report);
  }

  /// Places an order and has the engine accept it. Returns what went to the engine.
  wire::OrderRequest placed(SessionId session, Client& client, const wire::OrderNew& order) {
    sessions.submit(session, order, now);
    const auto sent = world.take_orders();
    EXPECT_EQ(sent.size(), 1U);
    if (sent.empty()) {
      return {};
    }
    sessions.on_report(from_engine(sent[0], ExecType::ORDER_ACCEPTED));
    client.take();
    return sent[0];
  }

  World world;
  Sessions sessions;
  std::int64_t now = kStart;
};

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
  wire::ExecutionReport done = Gateway::from_engine(sent[1], ExecType::MASS_CANCEL_DONE);
  done.affected_orders(1);
  gateway.sessions.on_report(done);
  told = client.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 4U);
  EXPECT_EQ(told[0].affected_orders(), 1U);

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

}  // namespace
}  // namespace dse::gateway
