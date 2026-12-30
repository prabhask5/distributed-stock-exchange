#include "dse/gateway/fix_server.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "dse/dds/report_rows.hpp"
#include "dse/gateway/fix_messages.hpp"
#include "stand_ins.hpp"

// § Gateway, FIX sessions: a client's bytes in and the gateway's bytes out,
// with QuickFIX and the session API between them and the engine and the
// data service stood in for.

namespace dse::gateway::fix {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr char kSoh = '\x01';
constexpr ConnectionId kLine = 7;

/// The sockets: what the server sent on each connection, and which it closed.
struct Wire : Transport {
  void send(ConnectionId connection, std::string_view bytes) override {
    out[connection].append(bytes);
  }
  void close(ConnectionId connection) override { closed.push_back(connection); }
  [[nodiscard]] std::size_t backlog(ConnectionId connection) const override {
    const auto found = unread.find(connection);
    return found == unread.end() ? 0 : found->second;
  }

  std::unordered_map<ConnectionId, std::string> out;
  /// Bytes a client has yet to take, as the test says.
  std::unordered_map<ConnectionId, std::size_t> unread;
  std::vector<ConnectionId> closed;
};

/// The data service's desk for other questions than the sessions' own.
struct Desk : Asker {
  std::uint64_t ask(wire::ServiceRequest request) override {
    request.requester_id(kGateway);
    request.correlation_id((std::uint64_t{1} << 63) | ++last);
    asked.push_back(request);
    return request.correlation_id();
  }

  std::uint64_t last = 0;
  std::vector<wire::ServiceRequest> asked;
};

/// The books and the list of what is traded, for the server.
struct Floor : MarketView {
  [[nodiscard]] bool listed(std::string_view symbol) const override {
    return symbol == "QUILO" || symbol == "NIGHT";
  }
  [[nodiscard]] const Book* book(std::string_view symbol) const override {
    return books.find(symbol_key(symbol));
  }
  void securities(std::vector<Security>& out) const override {
    out.push_back({.symbol = "QUILO", .name = "Quilo Industries", .round_lot = 100});
    out.push_back({.symbol = "NIGHT", .name = "Night Owl", .round_lot = 1});
  }

  Books books;
};

struct Exchange {
  explicit Exchange(const ServerOptions& options = {})
      : server(options, gateway.sessions, desk, wire, &floor) {
    floor.books.listen(&server.book_events());
  }

  [[nodiscard]] std::int64_t now() const { return gateway.now; }

  /// A message of `type` from `sender`, numbered `sequence`, with `body`
  /// written with bars for the separators.
  [[nodiscard]] std::string message(std::string_view type, int sequence, std::string_view body,
                                    std::string_view sender = "TRADER1",
                                    std::string_view target = "DSE") const {
    std::string inner = "35=" + std::string{type} + "|49=" + std::string{sender} +
                        "|56=" + std::string{target} + "|34=" + std::to_string(sequence) +
                        "|52=" + time_text(now()).substr(0, 21) + "|";
    if (!body.empty()) {
      inner += std::string{body} + "|";
    }
    std::ranges::replace(inner, '|', kSoh);
    std::string text = "8=FIX.4.4" + std::string{kSoh} + "9=" + std::to_string(inner.size()) +
                       std::string{kSoh} + inner;
    unsigned sum = 0;
    for (const char c : text) {
      sum += static_cast<unsigned char>(c);
    }
    std::string check = std::to_string(sum % 256);
    check.insert(0, 3 - check.size(), '0');
    return text + "10=" + check + std::string{kSoh};
  }

  void from_client(std::string_view type, int sequence, std::string_view body,
                   ConnectionId line = kLine) {
    server.received(line, message(type, sequence, body), now());
  }

  /// What the server has sent on `line` since the last look, a message
  /// each, with bars for the separators and without what changes with the
  /// length and the time (`8`, `9`, `52`, `10`).
  std::vector<std::string> sent(ConnectionId line = kLine) {
    std::string bytes = std::exchange(wire.out[line], {});
    std::ranges::replace(bytes, kSoh, '|');
    std::vector<std::string> messages;
    std::size_t at = 0;
    while (at < bytes.size()) {
      std::size_t end = bytes.find("|10=", at);
      EXPECT_NE(end, std::string::npos) << bytes;
      if (end == std::string::npos) {
        break;
      }
      end += 8;  // "|10=nnn|"
      std::string one = bytes.substr(at, end - at);
      at = end;
      const std::size_t type = one.find("|35=");
      one = one.substr(type + 1, one.rfind("10=") - type - 1);
      const std::size_t time = one.find("|52=");
      one.erase(time, one.find('|', time + 1) - time);
      messages.push_back(one);
    }
    return messages;
  }

  /// The data service's answer about a credential.
  void credential(const wire::ServiceRequest& request, bool valid, bool cancel_on_disconnect = true,
                  wire::RpcStatus status = wire::RpcStatus::RPC_OK) {
    wire::CredentialCheckReply check;
    check.valid(valid);
    check.account_id(valid ? kAccount : 0);
    check.cancel_on_disconnect(cancel_on_disconnect);
    wire::ServiceReply reply = Gateway::reply_to(request);
    reply.status(status);
    reply.body().credential_check(check);
    EXPECT_TRUE(server.on_reply(reply, now()));
  }

  /// A client connects on `line` and logs on as `sender`; the data service
  /// knows it and its account. The logon's answer is taken.
  void log_on(ConnectionId line = kLine, bool cancel_on_disconnect = true,
              std::string_view sender = "TRADER1") {
    server.connected(line, "203.0.113.5", now());
    server.received(
        line,
        message("A", 1, "98=0|108=30|553=" + std::string{sender} + "|554=FAKEPASSWORD", sender),
        now());
    ASSERT_THAT(desk.asked, SizeIs(1));
    credential(std::exchange(desk.asked, {}).front(), true, cancel_on_disconnect);
    gateway.load();
    ASSERT_THAT(sent(line),
                ElementsAre("35=A|34=1|49=DSE|56=" + std::string{sender} + "|98=0|108=30|"));
  }

  /// The engine's report about `request`, numbered `execution`.
  void from_engine(const wire::OrderRequest& request, ExecType type, std::uint64_t execution,
                   wire::OrderStatus status = wire::OrderStatus::OPEN) {
    wire::ExecutionReport report = Gateway::from_engine(request, type);
    report.exec_id(execution);
    report.order_status(status);
    report.timestamp(now());
    if (type == ExecType::CANCELED) {
      report.leaves_quantity(0);
    }
    gateway.sessions.on_report(report);
  }

  /// The one request the engine was sent since the last look.
  wire::OrderRequest to_engine() {
    const auto orders = gateway.world.take_orders();
    EXPECT_THAT(orders, SizeIs(1));
    return orders.empty() ? wire::OrderRequest{} : orders.front();
  }

  void pass(std::int64_t seconds) {
    for (std::int64_t i = 0; i < seconds; ++i) {
      gateway.now += kSecond;
      gateway.sessions.tick(now());
      // The data service renews the leases it is asked to.
      for (const wire::ServiceRequest& request : gateway.world.take_asked()) {
        if (request.body()._d() == wire::RpcKind::LEASE &&
            request.body().lease().action() == wire::LeaseAction::RENEW) {
          gateway.grant(request);
        }
      }
      server.tick(now());
    }
  }

  /// An update of QUILO's book, as its market's stream brings it.
  void level(wire::Side side, std::int64_t dollars, std::int64_t quantity) {
    wire::LevelChange change;
    change.side(side);
    change.price(dollars * kDollar);
    change.quantity(quantity);
    change.order_count(1);
    wire::MarketDataUpdate update = next_update();
    update.body().level(change);
    floor.books.update(update);
  }

  void trade(std::uint64_t id, std::int64_t dollars, std::int64_t quantity) {
    wire::TradePrint print;
    print.trade_id(id);
    print.price(dollars * kDollar);
    print.quantity(quantity);
    wire::MarketDataUpdate update = next_update();
    update.body().trade(print);
    floor.books.update(update);
  }

  wire::MarketDataUpdate next_update() {
    wire::MarketDataUpdate update;
    update.market_id(1);
    update.stream_seq(++stream);
    update.symbol("QUILO");
    return update;
  }

  /// QUILO's book is whole, and empty: from an engine's snapshot.
  void open_book() {
    floor.books.resume(1, 1);
    wire::BookSnapshot snapshot;
    snapshot.market_id(1);
    snapshot.symbol("QUILO");
    snapshot.snapshot_id(1);
    snapshot.chunk_count(1);
    floor.books.snapshot(snapshot);
  }

  Gateway gateway;
  Wire wire;
  Desk desk;
  Floor floor;
  Server server;
  std::uint64_t stream = 0;
};

// 14:40:00 UTC on 15 January 2027, the stand-ins' start.
constexpr std::string_view kNow = "20270115-08:00:00.000000";

TEST(FixServer, ALogonIsAnsweredWhenItsCredentialsAreGoodAndItsAccountIsReady) {
  Exchange exchange;
  exchange.server.connected(kLine, "203.0.113.5", exchange.now());
  exchange.from_client("A", 1, "98=0|108=30|553=TRADER1|554=FAKEPASSWORD");
  // The data service is asked; nothing is said to the client meanwhile.
  ASSERT_THAT(exchange.desk.asked, SizeIs(1));
  const wire::ServiceRequest asked = exchange.desk.asked.front();
  ASSERT_EQ(asked.body()._d(), wire::RpcKind::CREDENTIAL_CHECK);
  EXPECT_EQ(asked.body().credential_check().kind(), wire::CredentialKind::FIX_LOGON);
  EXPECT_STREQ(asked.body().credential_check().identity().c_str(), "TRADER1");
  EXPECT_STREQ(asked.body().credential_check().secret().c_str(), "FAKEPASSWORD");
  EXPECT_THAT(exchange.sent(), IsEmpty());
  EXPECT_EQ(exchange.server.logged_on(), 0U);

  // The credential is good: the account's lease is asked for, still nothing is said.
  exchange.credential(asked, true);
  EXPECT_THAT(exchange.sent(), IsEmpty());
  EXPECT_EQ(exchange.gateway.world.to_data.front().body().lease().account_id(), kAccount);

  exchange.gateway.load();
  EXPECT_THAT(exchange.sent(), ElementsAre("35=A|34=1|49=DSE|56=TRADER1|98=0|108=30|"));
  EXPECT_EQ(exchange.server.logged_on(), 1U);
  EXPECT_THAT(exchange.wire.closed, IsEmpty());
}

TEST(FixServer, AnOrderSentWithTheLogonWaitsBehindIt) {
  Exchange exchange;
  exchange.server.connected(kLine, "203.0.113.5", exchange.now());
  exchange.server.received(kLine,
                           exchange.message("A", 1, "98=0|108=30|553=TRADER1|554=FAKEPASSWORD") +
                               exchange.message("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40"),
                           exchange.now());
  exchange.credential(exchange.desk.asked.front(), true);
  EXPECT_THAT(exchange.gateway.world.take_orders(), IsEmpty());
  exchange.gateway.load();
  EXPECT_THAT(exchange.sent(), ElementsAre("35=A|34=1|49=DSE|56=TRADER1|98=0|108=30|"));
  EXPECT_THAT(exchange.gateway.world.take_orders(), SizeIs(1));
}

TEST(FixServer, ALogonWithoutGoodCredentialsIsToldSoAndNoMore) {
  struct Row {
    std::string_view body;
    std::string_view sender;
  };
  for (const Row& row : {
           Row{"98=0|108=30|554=FAKEPASSWORD", "TRADER1"},
           Row{"98=0|108=30|553=TRADER1", "TRADER1"},
           // The name must be the session's own.
           Row{"98=0|108=30|553=TRADER2|554=FAKEPASSWORD", "TRADER1"},
       }) {
    Exchange exchange;
    exchange.server.connected(kLine, "203.0.113.5", exchange.now());
    exchange.server.received(kLine, exchange.message("A", 1, row.body, row.sender), exchange.now());
    EXPECT_THAT(exchange.desk.asked, IsEmpty()) << row.body;
    EXPECT_THAT(exchange.sent(), ElementsAre("35=5|34=1|49=DSE|56=TRADER1|58=invalid credentials|"))
        << row.body;
    EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine)) << row.body;
    EXPECT_EQ(exchange.server.connections(), 0U);
  }

  // What the data service does not know gets the same words.
  Exchange exchange;
  exchange.server.connected(kLine, "203.0.113.5", exchange.now());
  exchange.from_client("A", 1, "98=0|108=30|553=TRADER1|554=FAKEWRONG");
  exchange.credential(exchange.desk.asked.front(), false);
  EXPECT_THAT(exchange.sent(), ElementsAre("35=5|34=1|49=DSE|56=TRADER1|58=invalid credentials|"));
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
  EXPECT_THAT(exchange.gateway.world.to_data, IsEmpty()) << "no account was opened";
}

TEST(FixServer, ALogonToAnotherCompIdOrWithAHeartbeatOutOfRangeIsTurnedAway) {
  Exchange exchange;
  exchange.server.connected(kLine, "203.0.113.5", exchange.now());
  exchange.server.received(
      kLine,
      exchange.message("A", 1, "98=0|108=30|553=TRADER1|554=FAKEPASSWORD", "TRADER1", "NYSE"),
      exchange.now());
  EXPECT_THAT(exchange.sent(), ElementsAre("35=5|34=1|49=DSE|56=TRADER1|58=unknown TargetCompID|"));
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));

  for (const std::string_view interval : {"0", "4", "301"}) {
    Exchange other;
    other.server.connected(kLine, "203.0.113.5", other.now());
    other.from_client("A", 1,
                      "98=0|108=" + std::string{interval} + "|553=TRADER1|554=FAKEPASSWORD");
    EXPECT_THAT(other.sent(),
                ElementsAre("35=5|34=1|49=DSE|56=TRADER1|58=HeartBtInt not accepted|"))
        << interval;
    EXPECT_THAT(other.desk.asked, IsEmpty());
  }
}

TEST(FixServer, AConnectionWhoseFirstMessageIsNoLogonIsClosedWithoutAWord) {
  Exchange exchange;
  exchange.server.connected(kLine, "203.0.113.5", exchange.now());
  exchange.from_client("D", 1, "11=A1|55=QUILO|54=1|38=100|40=2|44=10");
  EXPECT_THAT(exchange.sent(), IsEmpty());
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));

  // Another version of FIX.
  exchange.server.connected(8, "203.0.113.5", exchange.now());
  std::string old = exchange.message("A", 1, "98=0|108=30|553=TRADER1|554=FAKEPASSWORD");
  old.replace(old.find("FIX.4.4"), 7, "FIX.4.2");
  exchange.server.received(8, old, exchange.now());
  EXPECT_THAT(exchange.sent(8), IsEmpty());
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine, 8));

  // Nothing at all for ten seconds.
  exchange.server.connected(9, "203.0.113.5", exchange.now());
  exchange.pass(9);
  EXPECT_EQ(exchange.server.connections(), 1U);
  exchange.pass(1);
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine, 8, 9));
  EXPECT_EQ(exchange.server.connections(), 0U);
}

TEST(FixServer, AnAddressThatTriesTooOftenIsShutOutForFifteenMinutes) {
  Exchange exchange;
  ConnectionId line = 100;
  const auto attempt = [&](std::string_view address) {
    ++line;
    exchange.server.connected(line, address, exchange.now());
    exchange.from_client("A", 1, "98=0|108=30|553=TRADER1|554=FAKEWRONG", line);
    if (!exchange.desk.asked.empty()) {
      exchange.credential(std::exchange(exchange.desk.asked, {}).front(), false);
    }
    return exchange.sent(line);
  };
  for (int i = 0; i < 10; ++i) {
    EXPECT_THAT(attempt("203.0.113.5"), SizeIs(1)) << i;
  }
  // The eleventh in the minute is not looked at, nor asked about.
  EXPECT_THAT(attempt("203.0.113.5"), IsEmpty());
  EXPECT_EQ(exchange.wire.closed.back(), line);
  // Another address is not held to that.
  EXPECT_THAT(attempt("203.0.113.6"), SizeIs(1));
  // Nor is the first, a quarter of an hour on; just before, it is.
  exchange.pass(899);
  EXPECT_THAT(attempt("203.0.113.5"), IsEmpty());
  exchange.pass(1);
  EXPECT_THAT(attempt("203.0.113.5"), SizeIs(1));
}

TEST(FixServer, ACredentialTheDataServiceDoesNotAnswerForIsToldTheExchangeIsBusy) {
  Exchange exchange;
  exchange.server.connected(kLine, "203.0.113.5", exchange.now());
  exchange.from_client("A", 1, "98=0|108=30|553=TRADER1|554=FAKEPASSWORD");
  exchange.pass(4);
  EXPECT_THAT(exchange.sent(), IsEmpty());
  exchange.pass(1);
  EXPECT_THAT(exchange.sent(), ElementsAre("35=5|34=1|49=DSE|56=TRADER1|58=exchange busy|"));
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
  // The answer that comes after all is for no one.
  wire::ServiceReply late = Gateway::reply_to(exchange.desk.asked.front());
  late.body().credential_check({});
  EXPECT_FALSE(exchange.server.on_reply(late, exchange.now()));
  EXPECT_THAT(exchange.gateway.world.to_data, IsEmpty());
}

TEST(FixServer, ACredentialIsLoggedOnOnceAtATime) {
  Exchange exchange;
  exchange.log_on();
  exchange.server.connected(8, "203.0.113.9", exchange.now());
  exchange.from_client("A", 1, "98=0|108=30|553=TRADER1|554=FAKEPASSWORD", 8);
  EXPECT_THAT(exchange.sent(8), ElementsAre("35=5|34=1|49=DSE|56=TRADER1|58=already logged on|"));
  EXPECT_THAT(exchange.wire.closed, ElementsAre(8));
  EXPECT_EQ(exchange.server.logged_on(), 1U);
}

TEST(FixServer, AnOrderGoesToTheEngineAndItsReportsComeBackUnderTheClientsOwnIds) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40|59=0");
  const wire::OrderRequest placed = exchange.to_engine();
  ASSERT_EQ(placed.body()._d(), wire::OrderRequestKind::NEW_ORDER);
  EXPECT_EQ(placed.body().new_order().account_id(), kAccount);
  EXPECT_EQ(placed.body().new_order().quantity(), 100);
  EXPECT_EQ(placed.body().new_order().price(), 40 * kDollar);
  EXPECT_THAT(exchange.sent(), IsEmpty());

  const std::string order_id = std::to_string(placed.body().new_order().client_order_id() + 7);
  exchange.from_engine(placed, ExecType::ORDER_ACCEPTED, 31);
  EXPECT_THAT(
      exchange.sent(),
      ElementsAre("35=8|34=2|49=DSE|56=TRADER1|6=0.00|11=ord-1|14=0|17=E1-31|37=" + order_id +
                  "|38=100|39=0|40=2|44=40.00|54=1|55=QUILO|59=0|60=" + std::string{kNow} +
                  "|150=0|151=100|"));

  // Replaced by ord-2, which is then what a cancel names.
  exchange.from_client("G", 3, "11=ord-2|41=ord-1|55=QUILO|54=1|38=80|40=2|44=41");
  const wire::OrderRequest replacement = exchange.to_engine();
  ASSERT_EQ(replacement.body()._d(), wire::OrderRequestKind::REPLACE_ORDER);
  EXPECT_EQ(replacement.body().replace().original_client_order_id(),
            placed.body().new_order().client_order_id());
  exchange.from_engine(replacement, ExecType::REPLACED, 32);
  auto sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::StartsWith("35=8|34=3|49=DSE|56=TRADER1|6=0.00|11=ord-2|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|38=80|39=0|40=2|41=ord-1|44=41.00|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|150=5|151=80|"));

  // The old id is the order's no more.
  exchange.from_client("F", 4, "11=can-0|41=ord-1|55=QUILO|54=1");
  EXPECT_THAT(exchange.gateway.world.take_orders(), IsEmpty());
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=9|34=4|49=DSE|56=TRADER1|11=can-0|37=NONE|39=8|41=ord-1|"
                          "58=unknown order|60=" +
                          std::string{kNow} + "|102=1|434=1|"));

  exchange.from_client("F", 5, "11=can-1|41=ord-2|55=QUILO|54=1");
  const wire::OrderRequest cancel = exchange.to_engine();
  ASSERT_EQ(cancel.body()._d(), wire::OrderRequestKind::CANCEL_ORDER);
  EXPECT_EQ(cancel.body().cancel().original_client_order_id(),
            replacement.body().replace().client_order_id());
  exchange.from_engine(cancel, ExecType::CANCELED, 33, wire::OrderStatus::CLOSED_CANCELED);
  sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::StartsWith("35=8|34=5|49=DSE|56=TRADER1|6=0.00|11=can-1|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|39=4|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|41=ord-2|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|150=4|151=0|"));

  // Every id is free again once its order is over.
  exchange.from_client("D", 6, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  EXPECT_EQ(exchange.to_engine().body()._d(), wire::OrderRequestKind::NEW_ORDER);
}

TEST(FixServer, AFillIsToldUnderTheOrdersIdWithWhatTraded) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=2|38=100|40=2|44=40");
  const wire::OrderRequest placed = exchange.to_engine();
  exchange.from_engine(placed, ExecType::ORDER_ACCEPTED, 31);
  exchange.sent();

  wire::ExecutionReport fill = Gateway::from_engine(placed, ExecType::TRADE);
  fill.exec_id(32);
  fill.timestamp(exchange.now());
  fill.order_status(wire::OrderStatus::FILLED);
  fill.last_quantity(100);
  fill.last_price(40 * kDollar);
  fill.cumulative_quantity(100);
  fill.cumulative_notional(Money{4'000} * kDollar);
  fill.leaves_quantity(0);
  fill.trade_id(900);
  exchange.gateway.sessions.on_report(fill);
  const auto sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0],
              ::testing::StartsWith("35=8|34=3|49=DSE|56=TRADER1|6=40.00|11=ord-1|14=100|17=E1-32|"
                                    "31=40.00|32=100|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|39=2|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|150=F|151=0|851=1|880=900|"));
  // The order is over: its id can be an order again, and is no order to cancel.
  exchange.from_client("F", 3, "11=can-1|41=ord-1|55=QUILO|54=2");
  EXPECT_THAT(exchange.sent().front(), ::testing::HasSubstr("|58=unknown order|"));
}

TEST(FixServer, WhatIsWrongWithARequestIsAnsweredAsFixHasIt) {
  Exchange exchange;
  exchange.log_on();
  // A limit order without a price: a business reject that names the field.
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2");
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=j|34=2|49=DSE|56=TRADER1|45=2|"
                          "58=conditionally required field missing (44)|372=D|379=ord-1|380=5|"));
  // No shares: the exchange's refusal, with what was asked.
  exchange.from_client("D", 3, "11=ord-2|55=QUILO|54=2|38=0|40=2|44=40");
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=8|34=3|49=DSE|56=TRADER1|6=0.00|11=ord-2|14=0|17=G1|37=NONE|38=0|"
                          "39=8|40=2|44=40.00|54=2|55=QUILO|58=invalid quantity|59=0|60=" +
                          std::string{kNow} + "|103=13|150=8|151=0|"));
  // An id too long to keep: QuickFIX's reject of the field.
  exchange.from_client("D", 4, "11=" + std::string(33, 'x') + "|55=QUILO|54=1|38=1|40=1");
  auto sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::StartsWith("35=3|34=4|49=DSE|56=TRADER1|45=4|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|371=11|372=D|373=5|"));
  // A value the dictionary does not have, likewise.
  exchange.from_client("D", 5, "11=ord-3|55=QUILO|54=6|38=1|40=1");
  sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|371=54|372=D|373=5|"));
  // A message of FIX 4.4 that the exchange does not take, and one that only it sends.
  exchange.from_client("E", 6, "66=L1|394=1|68=1");
  sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::StartsWith("35=3|34=6|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|373=11|"));
  exchange.from_client("j", 7, "372=D|380=0");
  sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::StartsWith("35=j|34=7|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|372=j|380=3|"));
  // None of it reached the engine, and the session goes on.
  EXPECT_THAT(exchange.gateway.world.take_orders(), IsEmpty());
  exchange.from_client("D", 8, "11=ord-4|55=QUILO|54=1|38=1|40=2|44=40");
  EXPECT_THAT(exchange.gateway.world.take_orders(), SizeIs(1));
}

TEST(FixServer, AnIdThatAnOpenOrderHasCannotBeUsedAgain) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  exchange.from_engine(exchange.to_engine(), ExecType::ORDER_ACCEPTED, 31);
  exchange.sent();
  exchange.from_client("D", 3, "11=ord-1|55=QUILO|54=1|38=5|40=2|44=41");
  auto sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|58=duplicate client order id|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|103=6|150=8|"));
  // Nor by a cancel of it, which leaves the order as it is: its id and state are told.
  exchange.from_client("F", 4, "11=ord-1|41=ord-1|55=QUILO|54=1");
  sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::StartsWith("35=9|34=4|49=DSE|56=TRADER1|11=ord-1|37="));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|39=0|41=ord-1|58=duplicate client order id|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|102=6|434=1|"));
  EXPECT_THAT(exchange.gateway.world.take_orders(), IsEmpty());
}

TEST(FixServer, TheGatewaysOwnRefusalSaysWhatWasRefused) {
  Exchange exchange;
  exchange.log_on();
  // $100,000 does not buy 3,000 at $40.
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=3000|40=2|44=40|59=1");
  EXPECT_THAT(exchange.gateway.world.take_orders(), IsEmpty());
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=8|34=2|49=DSE|56=TRADER1|6=0.00|11=ord-1|14=0|17=G1|37=NONE|"
                          "38=3000|39=8|40=2|44=40.00|54=1|55=QUILO|58=insufficient buying power|"
                          "59=1|60=" +
                          std::string{kNow} + "|103=3|150=8|151=0|"));
  // The id is free: the order never was.
  exchange.from_client("D", 3, "11=ord-1|55=QUILO|54=1|38=30|40=2|44=40");
  EXPECT_THAT(exchange.gateway.world.take_orders(), SizeIs(1));
}

TEST(FixServer, AMassCancelIsAnsweredWithAReport) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  exchange.from_engine(exchange.to_engine(), ExecType::ORDER_ACCEPTED, 31);
  exchange.sent();
  exchange.from_client("q", 3, "11=all-1|530=1|55=QUILO");
  const wire::OrderRequest asked = exchange.to_engine();
  ASSERT_EQ(asked.body()._d(), wire::OrderRequestKind::MASS_CANCEL);
  wire::ExecutionReport done = Gateway::from_engine(asked, ExecType::MASS_CANCEL_DONE);
  done.exec_id(40);
  done.timestamp(exchange.now());
  done.symbol("QUILO");
  done.affected_orders(1);
  exchange.gateway.sessions.on_report(done);
  EXPECT_THAT(exchange.sent(), ElementsAre("35=r|34=3|49=DSE|56=TRADER1|11=all-1|37=E1-40|"
                                           "55=QUILO|60=" +
                                           std::string{kNow} + "|530=1|531=1|533=1|"));
}

TEST(FixServer, HeartbeatsAreSentAndASilentClientIsTestedAndThenLetGo) {
  Exchange exchange;
  exchange.log_on();
  // Thirty seconds of nothing to say: a heartbeat.
  exchange.pass(29);
  EXPECT_THAT(exchange.sent(), IsEmpty());
  exchange.pass(1);
  EXPECT_THAT(exchange.sent(), ElementsAre("35=0|34=2|49=DSE|56=TRADER1|"));
  // A test request is answered with its id.
  exchange.from_client("1", 2, "112=are-you-there");
  EXPECT_THAT(exchange.sent(), ElementsAre("35=0|34=3|49=DSE|56=TRADER1|112=are-you-there|"));
  // The client says nothing for longer than its interval allows: it is asked, and then let go.
  exchange.pass(40);
  std::vector<std::string> sent = exchange.sent();
  ASSERT_FALSE(sent.empty());
  EXPECT_THAT(sent, ::testing::Contains(::testing::StartsWith("35=1|")));
  EXPECT_THAT(exchange.wire.closed, IsEmpty());
  exchange.pass(40);
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
  EXPECT_EQ(exchange.server.connections(), 0U);
}

TEST(FixServer, WhatAClientMissedIsSentAgainWhenItAsks) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  exchange.from_engine(exchange.to_engine(), ExecType::ORDER_ACCEPTED, 31);
  const std::vector<std::string> first = exchange.sent();
  ASSERT_THAT(first, SizeIs(1));
  // Everything from the logon on: the logon is passed over, the report comes again as it was.
  exchange.from_client("2", 3, "7=1|16=0");
  const std::vector<std::string> again = exchange.sent();
  ASSERT_THAT(again, SizeIs(2));
  EXPECT_THAT(again[0], ::testing::StartsWith("35=4|34=1|43=Y|49=DSE|56=TRADER1|"));
  EXPECT_THAT(again[0], ::testing::HasSubstr("|36=2|123=Y|"));
  EXPECT_THAT(again[1], ::testing::StartsWith("35=8|34=2|43=Y|49=DSE|56=TRADER1|"));
  EXPECT_THAT(again[1], ::testing::HasSubstr("|11=ord-1|"));
  EXPECT_THAT(again[1], ::testing::HasSubstr("|150=0|151=100|"));
}

TEST(FixServer, AMessageNumberedLowerThanExpectedEndsTheSession) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("0", 2, "");
  exchange.from_client("0", 2, "");
  const std::vector<std::string> sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_EQ(sent[0],
            "35=5|34=2|49=DSE|56=TRADER1|58=MsgSeqNum too low, expecting 3 but received 2|");
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
}

TEST(FixServer, AMessageNumberedHigherThanExpectedIsAskedForAgain) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("0", 5, "");
  EXPECT_THAT(exchange.sent(), ElementsAre("35=2|34=2|49=DSE|56=TRADER1|7=2|16=0|"));
  EXPECT_THAT(exchange.wire.closed, IsEmpty());
}

TEST(FixServer, WhatIsNoMessageIsPassedOverAndTooMuchOfItClosesTheConnection) {
  Exchange exchange;
  exchange.log_on();
  // Noise between two messages, and a message with a wrong checksum: the session goes on.
  std::string spoiled = exchange.message("0", 2, "");
  spoiled[spoiled.size() - 2] = spoiled[spoiled.size() - 2] == '9' ? '8' : '9';
  exchange.server.received(kLine, "not fix at all" + spoiled, exchange.now());
  exchange.from_client("1", 2, "112=still-here");
  EXPECT_THAT(exchange.sent(), ElementsAre("35=0|34=2|49=DSE|56=TRADER1|112=still-here|"));
  EXPECT_THAT(exchange.wire.closed, IsEmpty());

  // A message of more than four thousand bytes.
  exchange.from_client("1", 3, "112=" + std::string(4100, 'x'));
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));

  // And bytes that never become one.
  exchange.log_on(8, true, "TRADER2");
  exchange.server.received(8, std::string(8000, 'x'), exchange.now());
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
  exchange.server.received(8, std::string(200, 'x'), exchange.now());
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine, 8));
}

TEST(FixServer, ALogoutIsAnsweredAndTheAccountsOrdersAreCancelledIfTheCredentialSaysSo) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  exchange.from_engine(exchange.to_engine(), ExecType::ORDER_ACCEPTED, 31);
  exchange.sent();
  exchange.from_client("5", 3, "");
  EXPECT_THAT(exchange.sent(), ElementsAre("35=5|34=3|49=DSE|56=TRADER1|"));
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
  EXPECT_EQ(exchange.server.connections(), 0U);
  const auto orders = exchange.gateway.world.take_orders();
  ASSERT_THAT(orders, SizeIs(1));
  EXPECT_EQ(orders[0].body()._d(), wire::OrderRequestKind::MASS_CANCEL);

  // The same credential can log on again, on a new connection, from number one.
  exchange.log_on(8);
}

TEST(FixServer, AClientThatGoesWithoutAWordLeavesItsOrdersUnlessTheCredentialSaysOtherwise) {
  Exchange exchange;
  exchange.log_on(kLine, false);
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  exchange.from_engine(exchange.to_engine(), ExecType::ORDER_ACCEPTED, 31);
  exchange.server.disconnected(kLine, exchange.now());
  EXPECT_THAT(exchange.gateway.world.take_orders(), IsEmpty());
  EXPECT_THAT(exchange.wire.closed, IsEmpty()) << "it was the client that closed";
  EXPECT_EQ(exchange.server.connections(), 0U);

  Exchange other;
  other.log_on(kLine, true);
  other.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  other.from_engine(other.to_engine(), ExecType::ORDER_ACCEPTED, 31);
  other.server.disconnected(kLine, other.now());
  EXPECT_THAT(other.gateway.world.take_orders(), SizeIs(1));
}

TEST(FixServer, AnAccountTakenByAnotherGatewayLogsItsSessionOutWithTheReason) {
  Exchange exchange;
  exchange.log_on();
  wire::AccountEvent kick;
  kick.kind(wire::AccountEventKind::LEASE_KICK);
  kick.account_id(kAccount);
  kick.gateway_id(kGateway);
  exchange.gateway.sessions.on_event(kick, exchange.now());
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=5|34=2|49=DSE|56=TRADER1|58=account in use elsewhere|"));
  // The client answers the logout and the connection is closed; or it does not, and it is anyway.
  exchange.pass(3);
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
  EXPECT_EQ(exchange.server.connections(), 0U);
}

// § Deployment: a gateway that is told to stop says so to its clients and takes no more.
TEST(FixServer, ADrainLogsEveryClientOutWithTheReasonAndTakesNoMore) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  exchange.from_engine(exchange.to_engine(), ExecType::ORDER_ACCEPTED, 31);
  exchange.sent();
  EXPECT_FALSE(exchange.server.drained());

  exchange.server.drain(exchange.now());
  EXPECT_THAT(exchange.sent(), ElementsAre("35=5|34=3|49=DSE|56=TRADER1|58=gateway restarting|"));
  EXPECT_FALSE(exchange.server.drained());
  // Whoever connects now is not answered.
  constexpr ConnectionId kLate = 77;
  exchange.server.connected(kLate, "10.0.0.9", exchange.now());
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLate));
  exchange.wire.closed.clear();

  // The client answers the logout: its session is over as if it had logged out itself, with
  // the cancel of its orders that its credential asks for, and the account is let go.
  exchange.from_client("5", 3, "");
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kLine));
  EXPECT_TRUE(exchange.server.drained());
  const auto orders = exchange.gateway.world.take_orders();
  ASSERT_THAT(orders, SizeIs(1));
  EXPECT_EQ(orders[0].body()._d(), wire::OrderRequestKind::MASS_CANCEL);
  EXPECT_EQ(exchange.gateway.sessions.accounts(), 0U);
}

TEST(FixServer, ADrainDoesNotWaitForAClientThatDoesNotAnswerOrHasNotLoggedOn) {
  Exchange exchange;
  exchange.log_on();
  constexpr ConnectionId kSilent = 78;
  exchange.server.connected(kSilent, "10.0.0.9", exchange.now());
  exchange.sent();
  exchange.server.drain(exchange.now());
  EXPECT_THAT(exchange.sent(), ElementsAre("35=5|34=2|49=DSE|56=TRADER1|58=gateway restarting|"));
  // The one that had said nothing yet is closed at once; the other when it has had its time.
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kSilent));
  exchange.pass(3);
  EXPECT_THAT(exchange.wire.closed, ElementsAre(kSilent, kLine));
  EXPECT_TRUE(exchange.server.drained());
}

TEST(FixServer, ASessionThatKeepsSendingBeyondItsRateIsLoggedOut) {
  Exchange exchange;
  exchange.log_on();
  int sequence = 1;
  bool logged_out = false;
  for (int i = 0; i < 400 && !logged_out; ++i) {
    ++sequence;
    exchange.from_client("D", sequence,
                         "11=o" + std::to_string(i) + "|55=QUILO|54=1|38=1|40=2|44=40");
    for (const std::string& sent : exchange.sent()) {
      logged_out = logged_out || sent.starts_with("35=5|");
      if (sent.starts_with("35=5|")) {
        EXPECT_THAT(sent, ::testing::HasSubstr("|58=rate limit exceeded|"));
      }
    }
  }
  EXPECT_TRUE(logged_out);
  // A hundred at once are taken (the burst), and the refusals that follow say why.
  const auto orders = exchange.gateway.world.take_orders();
  EXPECT_EQ(std::ranges::count_if(orders,
                                  [](const wire::OrderRequest& request) {
                                    return request.body()._d() == wire::OrderRequestKind::NEW_ORDER;
                                  }),
            100);
}

TEST(FixServer, ASubscriptionIsSentTheBookAndThenEveryChangeToIt) {
  Exchange exchange;
  exchange.open_book();
  exchange.level(wire::Side::BUY, 40, 100);
  exchange.log_on();
  exchange.from_client("V", 2, "262=md-1|263=1|264=5|265=1|267=3|269=0|269=1|269=2|146=1|55=QUILO");
  EXPECT_THAT(exchange.sent(), ElementsAre("35=W|34=2|49=DSE|56=TRADER1|55=QUILO|262=md-1|268=1|"
                                           "269=0|270=40.00|271=100|346=1|"));
  // Each update is told as it comes: a client that keeps up sees every one.
  exchange.level(wire::Side::SELL, 41, 30);
  exchange.level(wire::Side::BUY, 40, 60);
  exchange.trade(9, 40, 40);
  exchange.level(wire::Side::BUY, 40, 0);
  EXPECT_THAT(exchange.sent(), ElementsAre("35=X|34=3|49=DSE|56=TRADER1|262=md-1|268=1|"
                                           "279=0|269=1|55=QUILO|270=41.00|271=30|346=1|",
                                           "35=X|34=4|49=DSE|56=TRADER1|262=md-1|268=1|"
                                           "279=1|269=0|55=QUILO|270=40.00|271=60|346=1|",
                                           "35=X|34=5|49=DSE|56=TRADER1|262=md-1|268=1|"
                                           "279=0|269=2|278=9|55=QUILO|270=40.00|271=40|",
                                           "35=X|34=6|49=DSE|56=TRADER1|262=md-1|268=1|"
                                           "279=2|269=0|55=QUILO|270=40.00|"));
  // The request is ended: no more of it.
  exchange.from_client("V", 3, "262=md-1|263=2|264=0|267=1|269=0|146=1|55=QUILO");
  exchange.level(wire::Side::BUY, 39, 5);
  EXPECT_THAT(exchange.sent(), IsEmpty());
  exchange.from_client("V", 4, "262=md-1|263=2|264=0|267=1|269=0|146=1|55=QUILO");
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=Y|34=7|49=DSE|56=TRADER1|58=unknown MDReqID|262=md-1|"));
}

TEST(FixServer, ASnapshotRequestIsAnsweredOnceAndABookThatIsNotThereYetWhenItIs) {
  Exchange exchange;
  exchange.log_on();
  // No snapshot of the book has come from the engine: the client waits for it.
  exchange.from_client("V", 2, "262=snap-1|263=0|264=1|267=2|269=0|269=1|146=1|55=QUILO");
  EXPECT_THAT(exchange.sent(), IsEmpty());
  exchange.open_book();
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=W|34=2|49=DSE|56=TRADER1|55=QUILO|262=snap-1|268=0|"));
  // And that was all it asked for; its id is free again.
  exchange.level(wire::Side::BUY, 40, 100);
  EXPECT_THAT(exchange.sent(), IsEmpty());
  exchange.from_client("V", 3, "262=snap-1|263=0|264=1|267=2|269=0|269=1|146=1|55=QUILO");
  EXPECT_THAT(exchange.sent(), ElementsAre("35=W|34=3|49=DSE|56=TRADER1|55=QUILO|262=snap-1|268=1|"
                                           "269=0|270=40.00|271=100|346=1|"));
}

TEST(FixServer, AClientThatIsBehindIsToldOnceHowToCatchUpAndAFastOneEverything) {
  Exchange exchange;
  exchange.open_book();
  exchange.log_on();
  exchange.log_on(8, true, "TRADER2");
  for (const ConnectionId line : {kLine, ConnectionId{8}}) {
    exchange.server.received(
        line,
        exchange.message("V", 2, "262=md|263=1|264=3|267=3|269=0|269=1|269=2|146=1|55=QUILO",
                         line == kLine ? "TRADER1" : "TRADER2"),
        exchange.now());
    ASSERT_THAT(exchange.sent(line), SizeIs(1));
  }
  // The second client stops reading: more waits for it than the gateway lets pile up.
  exchange.wire.unread[8] = 100'000;
  for (std::int64_t i = 0; i < 500; ++i) {
    exchange.level(wire::Side::BUY, 40, 100 + i);
    exchange.level(wire::Side::SELL, 41 + (i % 5), 10 + i);
    exchange.trade(static_cast<std::uint64_t>(i) + 1, 40, 1);
  }
  // The first was told of every update to what it is shown, one by one: 500 to the bid, 500
  // trades, and the 300 of the offers that are among the best three (those at $44 and $45 are
  // not). Nothing was sent to the second.
  EXPECT_THAT(exchange.sent(), SizeIs(1300));
  EXPECT_THAT(exchange.sent(8), IsEmpty());
  // It catches up: one message takes it from what it had to what is (a bid and three offers),
  // with every one of the 500 trades.
  exchange.wire.unread[8] = 0;
  exchange.pass(1);
  const std::vector<std::string> caught_up = exchange.sent(8);
  ASSERT_THAT(caught_up, SizeIs(1));
  EXPECT_THAT(caught_up[0], ::testing::StartsWith("35=X|34=3|49=DSE|56=TRADER2|262=md|268=504|"
                                                  "279=0|269=0|55=QUILO|270=40.00|271=599|346=1|"));
  EXPECT_THAT(caught_up[0], ::testing::HasSubstr("|279=0|269=2|278=500|55=QUILO|"));
  EXPECT_EQ(exchange.server.logged_on(), 2U);
}

TEST(FixServer, AClientTenThousandTradesBehindIsLoggedOutWithTheReason) {
  Exchange exchange;
  exchange.open_book();
  exchange.log_on();
  exchange.from_client("V", 2, "262=md|263=1|264=1|267=1|269=2|146=1|55=QUILO");
  exchange.sent();
  exchange.wire.unread[kLine] = 100'000;
  for (std::uint64_t i = 1; i <= 10'000; ++i) {
    exchange.trade(i, 40, 1);
  }
  EXPECT_THAT(exchange.sent(), IsEmpty());
  exchange.trade(10'001, 40, 1);
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=5|34=3|49=DSE|56=TRADER1|58=market data too far behind|"));
  // Its orders are cancelled as when any session ends, and nothing more is sent to it.
  exchange.trade(10'002, 40, 1);
  EXPECT_THAT(exchange.sent(), IsEmpty());
}

TEST(FixServer, ABookMadeAnewIsSentWholeAgain) {
  Exchange exchange;
  exchange.open_book();
  exchange.level(wire::Side::BUY, 40, 100);
  exchange.log_on();
  exchange.from_client("V", 2, "262=md|263=1|264=5|267=1|269=0|146=1|55=QUILO");
  exchange.sent();
  // Updates were lost for good; the next snapshot makes the book again.
  exchange.floor.books.resume(1, 50);
  exchange.stream = 49;
  exchange.level(wire::Side::BUY, 39, 7);
  EXPECT_THAT(exchange.sent(), IsEmpty()) << "a book that is not whole is not shown";
  wire::BookSnapshot snapshot;
  snapshot.market_id(1);
  snapshot.symbol("QUILO");
  snapshot.snapshot_id(2);
  snapshot.md_stream_seq(49);
  snapshot.chunk_count(1);
  exchange.floor.books.snapshot(snapshot);
  EXPECT_THAT(exchange.sent(), ElementsAre("35=W|34=3|49=DSE|56=TRADER1|55=QUILO|262=md|268=1|"
                                           "269=0|270=39.00|271=7|346=1|"));
}

TEST(FixServer, AMarketDataRequestThatCannotBeIsRejectedWithItsReason) {
  ServerOptions options;
  options.max_subscriptions = 2;
  Exchange exchange(options);
  exchange.open_book();
  exchange.log_on();
  const auto rejected = [&](int sequence, std::string_view body) {
    exchange.from_client("V", sequence, body);
    const std::vector<std::string> sent = exchange.sent();
    return sent.size() == 1 ? sent[0].substr(sent[0].find("|56=TRADER1|") + 12) : std::string{};
  };
  EXPECT_EQ(rejected(2, "262=a|263=1|264=1|267=1|269=0|146=1|55=NOSUCH"),
            "58=unknown symbol|262=a|281=0|");
  EXPECT_EQ(rejected(3, "262=a|263=1|264=99|267=1|269=0|146=1|55=QUILO"),
            "58=MarketDepth is 0 (the whole book shown) or 1 to 50|262=a|281=5|");
  exchange.from_client("V", 4, "262=a|263=1|264=1|267=1|269=0|146=1|55=QUILO");
  exchange.sent();
  EXPECT_EQ(rejected(5, "262=a|263=1|264=1|267=1|269=0|146=1|55=QUILO"),
            "58=MDReqID in use|262=a|281=1|");
  exchange.from_client("V", 6, "262=b|263=1|264=1|267=1|269=0|146=1|55=QUILO");
  exchange.sent();
  EXPECT_EQ(rejected(7, "262=c|263=1|264=1|267=1|269=0|146=1|55=QUILO"),
            "58=too many subscriptions|262=c|");
}

TEST(FixServer, TheSecurityListIsEverySecurityOrTheOneAskedFor) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("x", 2, "320=list-1|559=4");
  EXPECT_THAT(exchange.sent(), ElementsAre("35=y|34=2|49=DSE|56=TRADER1|146=2|"
                                           "55=NIGHT|107=Night Owl|15=USD|561=1|"
                                           "55=QUILO|107=Quilo Industries|15=USD|561=100|"
                                           "320=list-1|322=1|393=2|560=0|893=Y|"));
  exchange.from_client("x", 3, "320=list-2|559=0|55=NIGHT");
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=y|34=3|49=DSE|56=TRADER1|146=1|55=NIGHT|107=Night Owl|15=USD|561=1|"
                          "320=list-2|322=2|393=1|560=0|893=Y|"));
  exchange.from_client("x", 4, "320=list-3|559=0|55=NOSUCH");
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=y|34=4|49=DSE|56=TRADER1|320=list-3|322=3|393=0|560=2|893=Y|"));
}

TEST(FixServer, AMassStatusRequestTellsHowEveryOpenOrderOfTheAccountStands) {
  Exchange exchange;
  // An order of an earlier session is open when the account is loaded.
  wire::ExecutionReport earlier;
  earlier.market_id(1);
  earlier.account_id(kAccount);
  earlier.client_order_id(900);
  earlier.order_id(5551);
  earlier.symbol("QUILO");
  earlier.side(wire::Side::SELL);
  earlier.type(wire::OrderType::LIMIT);
  earlier.price(45 * kDollar);
  earlier.quantity(10);
  earlier.leaves_quantity(6);
  earlier.cumulative_quantity(4);
  earlier.cumulative_notional(Money{180} * kDollar);
  earlier.order_status(wire::OrderStatus::PARTIALLY_FILLED);
  earlier.exec_type(ExecType::TRADE);
  earlier.timestamp(exchange.now());
  exchange.server.connected(kLine, "203.0.113.5", exchange.now());
  exchange.from_client("A", 1, "98=0|108=30|553=TRADER1|554=FAKEPASSWORD");
  exchange.credential(std::exchange(exchange.desk.asked, {}).front(), true, false);
  exchange.gateway.load(kAccount, {earlier});
  ASSERT_THAT(exchange.sent(), SizeIs(1));
  // And one of this session's.
  exchange.from_client("D", 2, "11=ord-1|55=QUILO|54=1|38=100|40=2|44=40");
  const wire::OrderRequest placed = exchange.to_engine();
  exchange.from_engine(placed, ExecType::ORDER_ACCEPTED, 31);
  const std::uint64_t mine = placed.body().new_order().client_order_id() + 7;
  exchange.sent();

  exchange.from_client("AF", 3, "584=status-1|585=7");
  ASSERT_THAT(exchange.desk.asked, SizeIs(1));
  const wire::ServiceRequest asked = std::exchange(exchange.desk.asked, {}).front();
  ASSERT_EQ(asked.body()._d(), wire::RpcKind::ORDER_STATUS);
  EXPECT_EQ(asked.body().order_status().account_id(), kAccount);
  EXPECT_TRUE(asked.body().order_status().open_only());
  // The data service's record of the two.
  wire::ExecutionReport own = Gateway::from_engine(placed, ExecType::ORDER_ACCEPTED);
  own.order_id(mine);
  own.type(wire::OrderType::LIMIT);
  own.timestamp(exchange.now());
  wire::OrderStatusPage page;
  dds::put_report(page.orders(), page.more(), earlier);
  dds::put_report(page.orders(), page.more(), own);
  wire::ServiceReply reply = Gateway::reply_to(asked);
  reply.body().order_status(page);
  EXPECT_TRUE(exchange.server.on_reply(reply, exchange.now()));
  // The earlier session's order by the exchange's id alone; this session's under its own too.
  EXPECT_THAT(
      exchange.sent(),
      ElementsAre("35=8|34=3|49=DSE|56=TRADER1|6=45.00|14=4|17=G1|37=5551|38=10|39=1|"
                  "40=2|44=45.00|54=2|55=QUILO|59=0|60=" +
                      std::string{kNow} + "|150=I|151=6|584=status-1|911=2|",
                  "35=8|34=4|49=DSE|56=TRADER1|6=0.00|11=ord-1|14=0|17=G2|37=" +
                      std::to_string(mine) + "|38=100|39=0|40=2|44=40.00|54=1|55=QUILO|" +
                      "59=0|60=" + std::string{kNow} + "|150=I|151=100|584=status-1|911=2|912=Y|"));

  // The earlier order is cancelled by the exchange's id; `41` has to be there and says nothing.
  exchange.from_client("F", 4, "11=can-1|41=NONE|37=5551|55=QUILO|54=2");
  const wire::OrderRequest cancel = exchange.to_engine();
  ASSERT_EQ(cancel.body()._d(), wire::OrderRequestKind::CANCEL_ORDER);
  EXPECT_EQ(cancel.body().cancel().original_client_order_id(), 900U);
  wire::ExecutionReport cancelled = Gateway::from_engine(cancel, ExecType::CANCELED);
  cancelled.exec_id(40);
  cancelled.order_id(5551);
  cancelled.symbol("QUILO");
  cancelled.side(wire::Side::SELL);
  cancelled.order_status(wire::OrderStatus::CLOSED_CANCELED);
  cancelled.timestamp(exchange.now());
  exchange.gateway.sessions.on_report(cancelled);
  const std::vector<std::string> sent = exchange.sent();
  ASSERT_THAT(sent, SizeIs(1));
  EXPECT_THAT(sent[0], ::testing::StartsWith("35=8|34=5|49=DSE|56=TRADER1|6=0.00|11=can-1|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|37=5551|"));
  EXPECT_THAT(sent[0], ::testing::HasSubstr("|150=4|"));
  // An id of the exchange's that is no order of the account is no order.
  exchange.from_client("F", 5, "11=can-2|41=NONE|37=424242|55=QUILO|54=2");
  EXPECT_THAT(exchange.sent().front(), ::testing::HasSubstr("|58=unknown order|"));
}

TEST(FixServer, AMassStatusRequestWithNoOrdersOrNoAnswerSaysSo) {
  Exchange exchange;
  exchange.log_on();
  exchange.from_client("AF", 2, "584=status-1|585=1|55=QUILO");
  wire::ServiceReply reply = Gateway::reply_to(std::exchange(exchange.desk.asked, {}).front());
  reply.body().order_status({});
  EXPECT_TRUE(exchange.server.on_reply(reply, exchange.now()));
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=8|34=2|49=DSE|56=TRADER1|6=0.00|14=0|17=G1|37=NONE|38=0|39=8|"
                          "40=2|54=1|55=QUILO|58=unknown order|59=0|60=" +
                          std::string{kNow} + "|103=5|150=I|151=0|584=status-1|911=0|912=Y|"));

  // One at a time; and when the data service does not answer, the client is told.
  exchange.from_client("AF", 3, "584=status-2|585=7");
  exchange.from_client("AF", 4, "584=status-3|585=7");
  EXPECT_THAT(exchange.sent(),
              ElementsAre("35=j|34=3|49=DSE|56=TRADER1|45=4|"
                          "58=a mass status request is being answered|372=AF|379=status-3|380=0|"));
  exchange.pass(5);
  EXPECT_THAT(exchange.sent(), ElementsAre("35=j|34=4|49=DSE|56=TRADER1|58=exchange busy|372=AF|"
                                           "379=status-2|380=4|"));
  // It may ask again.
  exchange.desk.asked.clear();
  exchange.from_client("AF", 5, "584=status-4|585=7");
  EXPECT_THAT(exchange.desk.asked, SizeIs(1));
}

}  // namespace
}  // namespace dse::gateway::fix
