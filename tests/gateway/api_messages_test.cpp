#include "dse/gateway/api/messages.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <fstream>
#include <set>
#include <string>
#include <variant>

// The WebSocket messages of the public API (§ Web API): what is sent for each, and what is
// taken. The JSON here is the contract as a client sees it; changing a line is changing the API.

namespace dse::gateway::api {
namespace {

using ::testing::HasSubstr;

/// The body of a message that was read, which must be a `Body`.
template <class Body>
Body as(const std::expected<ClientMessage, Error>& read_message) {
  EXPECT_TRUE(read_message.has_value()) << (read_message ? "" : read_message.error().text);
  const Body* const body = read_message ? std::get_if<Body>(&*read_message) : nullptr;
  EXPECT_NE(body, nullptr);
  return body != nullptr ? *body : Body{};
}

TEST(ApiMessages, EveryRequestIsReadFromItsJson) {
  const auto subscribe = as<Subscribe>(
      read(R"({"type":"subscribe","v":1,"id":"s1","channels":["book:QUILO:20","account"]})"));
  EXPECT_EQ(subscribe.id, "s1");
  EXPECT_THAT(subscribe.channels, ::testing::ElementsAre("book:QUILO:20", "account"));
  EXPECT_THAT(
      as<Unsubscribe>(read(R"({"type":"unsubscribe","v":1,"id":"u1","channels":["trades:QUILO"]})"))
          .channels,
      ::testing::ElementsAre("trades:QUILO"));

  const auto order = as<OrderNew>(read(
      R"({"type":"order.new","v":1,"id":"o1","client_id":"mine-7","symbol":"QUILO","side":"sell",)"
      R"("order_type":"stop_limit","time_in_force":"gtd","quantity":300,"price":"48.25",)"
      R"("stop_price":"48.50","expire_time":"2026-12-03T21:00:00.000000Z","self_trade":"cancel_both"})"));
  EXPECT_EQ(order.client_id, "mine-7");
  EXPECT_EQ(order.symbol, "QUILO");
  EXPECT_EQ(order.side, Side::sell);
  EXPECT_EQ(order.order_type, OrderType::stop_limit);
  EXPECT_EQ(order.time_in_force, TimeInForce::gtd);
  EXPECT_EQ(order.quantity, 300);
  EXPECT_EQ(order.price, "48.25");
  EXPECT_EQ(order.stop_price, "48.50");
  EXPECT_EQ(order.expire_time, "2026-12-03T21:00:00.000000Z");
  EXPECT_EQ(order.self_trade, SelfTrade::cancel_both);

  // The least an order needs: what may be left out is.
  const auto least = as<OrderNew>(read(
      R"({"type":"order.new","v":1,"id":"o2","symbol":"QUILO","side":"buy","order_type":"market",)"
      R"("time_in_force":"ioc","quantity":10})"));
  EXPECT_FALSE(least.client_id.has_value());
  EXPECT_FALSE(least.price.has_value());
  EXPECT_FALSE(least.self_trade.has_value());

  EXPECT_EQ(as<OrderCancel>(
                read(R"({"type":"order.cancel","v":1,"id":"c1","order_id":"281474976710657"})"))
                .order_id,
            "281474976710657");
  EXPECT_EQ(as<OrderCancel>(read(R"({"type":"order.cancel","v":1,"id":"c2","client_id":"mine-7"})"))
                .client_id,
            "mine-7");
  const auto replace = as<OrderReplace>(read(
      R"({"type":"order.replace","v":1,"id":"r1","client_id":"mine-7","new_client_id":"mine-8",)"
      R"("quantity":200,"price":"48.30"})"));
  EXPECT_EQ(replace.new_client_id, "mine-8");
  EXPECT_EQ(replace.quantity, 200);
  EXPECT_EQ(replace.price, "48.30");
  EXPECT_EQ(
      as<OrderMassCancel>(read(R"({"type":"order.mass_cancel","v":1,"id":"m1","symbol":"QUILO"})"))
          .symbol,
      "QUILO");
  EXPECT_FALSE(as<OrderMassCancel>(read(R"({"type":"order.mass_cancel","v":1,"id":"m2"})"))
                   .symbol.has_value());
  EXPECT_EQ(as<Ping>(read(R"({"type":"ping","v":1,"id":"p1"})")).id, "p1");
}

TEST(ApiMessages, MembersAClientAddsArePassedOverAndTheirOrderDoesNotMatter) {
  const auto order = as<OrderNew>(read(
      R"({"quantity":5,"note":{"any":["thing"]},"side":"buy","id":"o1","v":1,"symbol":"QUILO",)"
      R"("time_in_force":"day","order_type":"limit","price":"48.00","type":"order.new"})"));
  EXPECT_EQ(order.quantity, 5);
  EXPECT_EQ(order.price, "48.00");
}

TEST(ApiMessages, WhatCannotBeReadIsAnErrorThatSaysWhich) {
  const auto code_of = [](std::string_view json) {
    const auto message = read(json);
    return message ? std::string{"read"} : message.error().code;
  };
  EXPECT_EQ(code_of("not json at all"), "bad_message");
  EXPECT_EQ(code_of(R"(["type","ping"])"), "bad_message");
  EXPECT_EQ(code_of(R"({"v":1,"id":"p1"})"), "unknown_type") << "no type at all";
  EXPECT_EQ(code_of(R"({"type":"order.amend","v":1,"id":"x"})"), "unknown_type");
  // A message of the server's is not one a client may send.
  EXPECT_EQ(code_of(R"({"type":"ack","v":1,"id":"x"})"), "unknown_type");
  // A member that must be there, and one of the wrong kind.
  EXPECT_EQ(code_of(R"({"type":"ping","v":1})"), "bad_message");
  // What can be told of the request is: its id comes back with the refusal.
  const auto named = read(R"({"type":"order.new","v":1,"id":"o77","symbol":"QUILO"})");
  ASSERT_FALSE(named.has_value());
  EXPECT_EQ(named.error().id, "o77");
  EXPECT_EQ(read(R"({"type":"order.amend","v":1,"id":"o78"})").error().id, "o78");
  EXPECT_EQ(code_of(R"({"type":"order.new","v":1,"id":"o","symbol":"QUILO","side":"buy"})"),
            "bad_message");
  EXPECT_EQ(code_of(R"({"type":"order.new","v":1,"id":"o","symbol":"QUILO","side":"hold",)"
                    R"("order_type":"limit","time_in_force":"day","quantity":1})"),
            "bad_message");
  EXPECT_EQ(code_of(R"({"type":"order.new","v":1,"id":"o","symbol":"QUILO","side":"buy",)"
                    R"("order_type":"limit","time_in_force":"day","quantity":"ten"})"),
            "bad_message");
  EXPECT_EQ(code_of(R"({"type":"order.new","v":1,"id":"o","symbol":"QUILO","side":"buy",)"
                    R"("order_type":"limit","time_in_force":"day","quantity":1,"price":48.25})"),
            "bad_message")
      << "a price is text, never a number";

  // Another version of the API: the answer names the request.
  const auto versioned = read(R"({"type":"ping","v":2,"id":"p9"})");
  ASSERT_FALSE(versioned.has_value());
  EXPECT_EQ(versioned.error().code, "unsupported_version");
  EXPECT_EQ(versioned.error().id, "p9");

  // 16 KB and no more (§ Security).
  std::string large = R"({"type":"ping","v":1,"id":"p1","pad":")";
  large.append(kMaxMessageBytes, 'x');
  large += "\"}";
  EXPECT_EQ(code_of(large), "too_large");
}

// Each message of the server as it is sent. The members are in the order of the struct; one
// without a value is left out.
TEST(ApiMessages, EveryMessageOfTheServerIsWrittenAsItsJson) {
  EXPECT_EQ(write(ServerMessage{Ack{.id = "o1"}}), R"({"type":"ack","v":1,"id":"o1"})");
  EXPECT_EQ(
      write(ServerMessage{Error{.id = "o1", .code = "rate_limit", .text = "rate limit exceeded"}}),
      R"({"type":"error","v":1,"id":"o1","code":"rate_limit","text":"rate limit exceeded"})");
  EXPECT_EQ(write(ServerMessage{Error{.code = "bad_message", .text = "not JSON"}}),
            R"({"type":"error","v":1,"code":"bad_message","text":"not JSON"})");
  EXPECT_EQ(write(ServerMessage{Pong{.id = "p1"}}), R"({"type":"pong","v":1,"id":"p1"})");
  EXPECT_EQ(write(ServerMessage{
                BookSnapshot{.symbol = "QUILO",
                             .seq = 41,
                             .bids = {{.price = "48.20", .quantity = 300, .orders = 2}},
                             .asks = {{.price = "48.25", .quantity = 100, .orders = 1}}}}),
            R"({"type":"book.snapshot","v":1,"symbol":"QUILO","seq":41,)"
            R"("bids":[{"price":"48.20","quantity":300,"orders":2}],)"
            R"("asks":[{"price":"48.25","quantity":100,"orders":1}]})");
  EXPECT_EQ(write(ServerMessage{BookUpdate{.symbol = "QUILO",
                                           .seq = 42,
                                           .bids = {{.price = "48.20", .quantity = 0, .orders = 0}},
                                           .asks = {}}}),
            R"({"type":"book.update","v":1,"symbol":"QUILO","seq":42,)"
            R"("bids":[{"price":"48.20","quantity":0,"orders":0}],"asks":[]})");
  EXPECT_EQ(
      write(ServerMessage{Trade{.symbol = "QUILO",
                                .trade_id = "9001",
                                .price = "48.25",
                                .quantity = 100,
                                .time = "2026-12-02T14:30:00.123456Z",
                                .aggressor = Side::buy,
                                .condition = TradeCondition::opening_cross}}),
      R"({"type":"trade","v":1,"symbol":"QUILO","trade_id":"9001","price":"48.25","quantity":100,)"
      R"("time":"2026-12-02T14:30:00.123456Z","aggressor":"buy","condition":"opening_cross"})");
  EXPECT_EQ(
      write(ServerMessage{Stats{.symbol = "QUILO",
                                .last = "48.25",
                                .open = "48.00",
                                .high = "48.40",
                                .low = "47.90",
                                .previous_close = "48.20",
                                .volume = 12'300,
                                .lower_band = "43.38",
                                .upper_band = "53.02"}}),
      R"({"type":"stats","v":1,"symbol":"QUILO","last":"48.25","open":"48.00","high":"48.40",)"
      R"("low":"47.90","previous_close":"48.20","volume":12300,"lower_band":"43.38",)"
      R"("upper_band":"53.02"})");
  // Before the day's first trade there is no last, open, high or low.
  EXPECT_EQ(write(ServerMessage{Stats{.symbol = "QUILO",
                                      .previous_close = "48.20",
                                      .lower_band = "43.38",
                                      .upper_band = "53.02"}}),
            R"({"type":"stats","v":1,"symbol":"QUILO","previous_close":"48.20","volume":0,)"
            R"("lower_band":"43.38","upper_band":"53.02"})");
  EXPECT_EQ(
      write(ServerMessage{Candle{.symbol = "QUILO",
                                 .interval = 60,
                                 .time = "2026-12-02T14:30:00.000000Z",
                                 .open = "48.00",
                                 .high = "48.40",
                                 .low = "47.90",
                                 .close = "48.25",
                                 .volume = 900}}),
      R"({"type":"candle","v":1,"symbol":"QUILO","interval":60,"time":"2026-12-02T14:30:00.000000Z",)"
      R"("open":"48.00","high":"48.40","low":"47.90","close":"48.25","volume":900})");
  EXPECT_EQ(
      write(ServerMessage{PhaseChange{
          .market = "main", .phase = Phase::closing_call, .until = "2026-12-02T21:00:00.000000Z"}}),
      R"({"type":"phase","v":1,"market":"main","phase":"closing_call",)"
      R"("until":"2026-12-02T21:00:00.000000Z"})");
  EXPECT_EQ(write(ServerMessage{
                PhaseChange{.market = "main", .symbol = "QUILO", .phase = Phase::halted}}),
            R"({"type":"phase","v":1,"market":"main","symbol":"QUILO","phase":"halted"})");
  EXPECT_EQ(write(ServerMessage{Imbalance{.symbol = "QUILO",
                                          .price = "48.20",
                                          .matched = 5'000,
                                          .imbalance = 700,
                                          .side = Side::sell}}),
            R"({"type":"imbalance","v":1,"symbol":"QUILO","price":"48.20","matched":5000,)"
            R"("imbalance":700,"side":"sell"})");
  EXPECT_EQ(
      write(ServerMessage{Exec{.exec_type = ExecKind::trade,
                               .exec_id = "E1-77",
                               .order_id = "281474976710657",
                               .client_id = "mine-7",
                               .symbol = "QUILO",
                               .side = Side::sell,
                               .order_type = OrderType::limit,
                               .time_in_force = TimeInForce::gtc,
                               .status = OrderState::partially_filled,
                               .quantity = 300,
                               .price = "48.25",
                               .leaves = 200,
                               .filled = 100,
                               .average_price = "48.25",
                               .last_price = "48.25",
                               .last_quantity = 100,
                               .trade_id = "9001",
                               .time = "2026-12-02T14:30:00.123456Z"}}),
      R"({"type":"exec","v":1,"exec_type":"trade","exec_id":"E1-77","order_id":"281474976710657",)"
      R"("client_id":"mine-7","symbol":"QUILO","side":"sell","order_type":"limit",)"
      R"("time_in_force":"gtc","status":"partially_filled","quantity":300,"price":"48.25",)"
      R"("leaves":200,"filled":100,"average_price":"48.25","last_price":"48.25",)"
      R"("last_quantity":100,"trade_id":"9001","time":"2026-12-02T14:30:00.123456Z"})");
  // A refusal by the gateway itself: no order id, and the reason both ways.
  EXPECT_EQ(write(ServerMessage{Exec{.exec_type = ExecKind::rejected,
                                     .exec_id = "G12",
                                     .client_id = "mine-9",
                                     .symbol = "QUILO",
                                     .side = Side::buy,
                                     .order_type = OrderType::market,
                                     .time_in_force = TimeInForce::ioc,
                                     .status = OrderState::rejected,
                                     .quantity = 10,
                                     .reason = "insufficient_buying_power",
                                     .text = "insufficient buying power",
                                     .time = "2026-12-02T14:30:01.000000Z"}}),
            R"({"type":"exec","v":1,"exec_type":"rejected","exec_id":"G12","client_id":"mine-9",)"
            R"("symbol":"QUILO","side":"buy","order_type":"market","time_in_force":"ioc",)"
            R"("status":"rejected","quantity":10,"leaves":0,"filled":0,)"
            R"("reason":"insufficient_buying_power","text":"insufficient buying power",)"
            R"("time":"2026-12-02T14:30:01.000000Z"})");
  EXPECT_EQ(
      write(ServerMessage{Account{
          .cash = "100000.00",
          .buying_power = "95180.00",
          .positions =
              {{.symbol = "QUILO", .quantity = 300, .reserved = 100, .average_cost = "48.10"}}}}),
      R"({"type":"account","v":1,"cash":"100000.00","buying_power":"95180.00",)"
      R"("positions":[{"symbol":"QUILO","quantity":300,"reserved":100,"average_cost":"48.10"}]})");
  EXPECT_EQ(write(ServerMessage{Kick{.reason = KickReason::signed_in_elsewhere}}),
            R"({"type":"kick","v":1,"reason":"signed_in_elsewhere"})");
}

TEST(ApiMessages, WhatIsWrittenIsReadBackTheSame) {
  const ServerMessage exec{Exec{.exec_type = ExecKind::replaced,
                                .exec_id = "E1-78",
                                .order_id = "281474976710657",
                                .client_id = "mine-8",
                                .original_client_id = "mine-7",
                                .symbol = "QUILO",
                                .side = Side::sell,
                                .status = OrderState::open,
                                .quantity = 200,
                                .price = "48.30",
                                .leaves = 200,
                                .time = "2026-12-02T14:31:00.000000Z"}};
  const auto back = read_server(write(exec));
  ASSERT_TRUE(back.has_value()) << back.error();
  EXPECT_EQ(write(*back), write(exec));

  const ClientMessage order{OrderNew{.id = "o1",
                                     .symbol = "QUILO",
                                     .side = Side::buy,
                                     .order_type = OrderType::limit,
                                     .time_in_force = TimeInForce::fok,
                                     .quantity = 100,
                                     .price = "48.20"}};
  const auto read_back = read(write(order));
  ASSERT_TRUE(read_back.has_value()) << read_back.error().text;
  EXPECT_EQ(write(*read_back), write(order));
}

// tests/contract/ws-examples.json has one message or more of every type as it is on the wire.
// The TypeScript side holds the same file to the generated types and schema (tests/web); here
// each is read into its struct and written back, and must come out as it went in.
TEST(ApiMessages, EveryExampleOfTheContractIsReadAndWrittenBackTheSame) {
  std::ifstream file(DSE_SOURCE_DIR "/tests/contract/ws-examples.json");
  ASSERT_TRUE(file.good());
  std::set<std::size_t> client_types;
  std::set<std::size_t> server_types;
  bool client = false;
  for (std::string line; std::getline(file, line);) {
    if (line.find("\"client\": [") != std::string::npos) {
      client = true;
    } else if (line.find("\"server\": [") != std::string::npos) {
      client = false;
    }
    const auto begin = line.find('{');
    if (begin == std::string::npos || begin == 0) {
      continue;
    }
    const std::string json = line.substr(begin, line.rfind('}') - begin + 1);
    if (client) {
      const auto message = read(json);
      ASSERT_TRUE(message.has_value()) << json << ": " << message.error().text;
      EXPECT_EQ(write(*message), json);
      client_types.insert(message->index());
    } else {
      const auto message = read_server(json);
      ASSERT_TRUE(message.has_value()) << json << ": " << message.error();
      EXPECT_EQ(write(*message), json);
      server_types.insert(message->index());
    }
  }
  EXPECT_EQ(client_types.size(), std::variant_size_v<ClientMessage>) << "a type has no example";
  EXPECT_EQ(server_types.size(), std::variant_size_v<ServerMessage>) << "a type has no example";
}

TEST(ApiMessages, TheSchemaNamesEveryTypeOfMessage) {
  const std::string document = schema();
  for (const char* type : {"subscribe",    "unsubscribe",   "order.new",
                           "order.cancel", "order.replace", "order.mass_cancel",
                           "ping",         "ack",           "error",
                           "pong",         "book.snapshot", "book.update",
                           "trade",        "stats",         "candle",
                           "phase",        "imbalance",     "exec",
                           "account",      "kick"}) {
    EXPECT_THAT(document, HasSubstr(std::string{R"("const":")"} + type + "\"")) << type;
  }
}

// Found by the `api_message` fuzz target: the answer to a message that could not be read
// quoted a piece of it, which need not be text, and a browser ends a connection that is sent
// a text frame that is not UTF-8.
TEST(ApiMessages, NoAnswerQuotesWhatCouldNotBeReadAndWhatIsNotUtf8IsNotTaken) {
  const auto refused = [](std::string_view text) {
    const auto message = read(text);
    EXPECT_FALSE(message.has_value()) << text;
    return message ? Error{} : message.error();
  };
  // Not UTF-8 at all: a lone continuation byte, an overlong form, a surrogate, a cut-off
  // character, a byte there is none of.
  for (const std::string_view bytes :
       {std::string_view{"\x80"}, std::string_view{"\xC0\xAF"}, std::string_view{"\xED\xA0\x80"},
        std::string_view{"\xE2\x82"}, std::string_view{"\xFF"},
        std::string_view{"\xF4\x90\x80\x80"}}) {
    const std::string text = R"({"type":"ping","v":1,"id":")" + std::string{bytes} + R"("})";
    const Error error = refused(text);
    EXPECT_EQ(error.code, code::kBadMessage);
    EXPECT_EQ(error.text, "the message is not UTF-8");
    EXPECT_FALSE(error.id.has_value());
  }
  // Text that is no message: the answer says so in words of its own.
  for (const char* text : {"order.new please <script>", "[1,2,3]", R"({"type":)", ""}) {
    const Error error = refused(text);
    EXPECT_EQ(error.code, code::kBadMessage) << text;
    EXPECT_EQ(error.text, "the message is not a JSON object") << text;
  }
  const Error missing = refused(R"({"type":"subscribe","v":1,"id":"s1"})");
  EXPECT_EQ(missing.text, "a member of the message is missing or is not what it must be");
  EXPECT_EQ(missing.id, "s1");
  // What a client names things by comes back to it, so none of it may have a control
  // character in it (a NUL in an id was written back as `\0`, which is not JSON): refused,
  // without the id when it is the id.
  const Error nul = refused(R"({"type":"ping","v":1,"id":"p\u0000"})");
  EXPECT_EQ(nul.code, code::kBadMessage);
  EXPECT_EQ(nul.text, "an id, a name or a channel has a control character in it");
  EXPECT_FALSE(nul.id.has_value());
  for (const char* text :
       {R"({"type":"subscribe","v":1,"id":"s1","channels":["book:QUILO","trades:\n"]})",
        R"({"type":"order.cancel","v":1,"id":"s1","client_id":"a\tb"})",
        R"({"type":"order.mass_cancel","v":1,"id":"s1","symbol":"Q\u007f"})",
        R"({"type":"order.new","v":1,"id":"s1","symbol":"QUILO","side":"buy",)"
        R"("order_type":"limit","time_in_force":"day","quantity":1,"price":"1\r"})"}) {
    const Error error = refused(text);
    EXPECT_EQ(error.text, "an id, a name or a channel has a control character in it") << text;
    EXPECT_EQ(error.id, "s1") << text;
    EXPECT_TRUE(read_server(write(ServerMessage{error})).has_value());
  }
  // Found by the fuzz targets too: a message cut short, in a buffer that ends where it does
  // (glaze reads on unless it is told that nothing says where the text ends).
  for (const std::string_view whole :
       {std::string_view{R"({"type":"ping","v":1,"id":"p1"})"}, std::string_view{R"({")"}}) {
    for (std::size_t length = 0; length <= whole.size(); ++length) {
      // A buffer of exactly that many bytes: a sanitizer sees a read beyond it.
      const std::vector<char> exact(whole.begin(), whole.begin() + static_cast<long>(length));
      const auto message = read(std::string_view{exact.data(), exact.size()});
      EXPECT_EQ(message.has_value(), length == whole.size() && whole.size() > 2) << length;
    }
  }
  // What is UTF-8 is taken as it is.
  const auto taken =
      read("{\"type\":\"ping\",\"v\":1,\"id\":\"caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x99\x82\"}");
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(std::get<Ping>(*taken).id, "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x99\x82");
}

}  // namespace
}  // namespace dse::gateway::api
