#include "dse/gateway/api/stream.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

// The WebSocket in the gateway's core (spec 08): what a connection is told, and what is
// broadcast to whoever subscribed, written out as the JSON a client gets.

namespace dse::gateway::api {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::uint16_t kMain = 1;
constexpr WsId kOne = 11;
constexpr WsId kTwo = 12;

/// Stands in for the listener: what the core does with it, in order.
struct Wire : WsSender {
  void send(WsId connection, std::string text) override {
    did.push_back("send " + std::to_string(connection) + " " + text);
  }
  void close(WsId connection, std::string text) override {
    did.push_back("close " + std::to_string(connection) + " " + text);
  }
  void subscribe(WsId connection, std::string topic) override {
    did.push_back("subscribe " + std::to_string(connection) + " " + topic);
  }
  void unsubscribe(WsId connection, std::string topic) override {
    did.push_back("unsubscribe " + std::to_string(connection) + " " + topic);
  }
  void broadcast(std::string topic, std::string text) override {
    did.push_back("broadcast " + topic + " " + text);
  }
  /// What was done since the last look.
  std::vector<std::string> take() { return std::exchange(did, {}); }

  std::vector<std::string> did;
};

struct Desk : WsMarket {
  Desk() : api(wire, *this) { books.listen(&api); }

  [[nodiscard]] bool listed(std::string_view symbol) const override {
    // And a hundred more, S00 to S99, for the test that needs many.
    return symbol == "QUILO" || symbol == "ZEPHA" || (symbol.size() == 3 && symbol[0] == 'S');
  }
  [[nodiscard]] const Book* book(std::string_view symbol) const override {
    return books.find(symbol_key(symbol));
  }
  [[nodiscard]] std::string market_name(std::uint16_t market_id) const override {
    return market_id == kMain ? "main" : "";
  }
  [[nodiscard]] bool has_market(std::string_view name) const override { return name == "main"; }

  void connect(WsId id, std::string address = "198.51.100.7") {
    WsOpened opened;
    opened.id = id;
    opened.address = std::move(address);
    api.opened(opened);
  }

  /// The engine's snapshot of QUILO: the gateway's book is whole from here.
  void snapshot(const std::vector<BookLevel>& bids, const std::vector<BookLevel>& asks) {
    books.resume(kMain, 1);
    wire::BookSnapshot chunk;
    chunk.market_id(kMain);
    chunk.symbol("QUILO");
    chunk.md_stream_seq(next_ - 1);
    chunk.snapshot_id(++snapshots_);
    chunk.chunk(0);
    chunk.chunk_count(1);
    chunk.phase(wire::Phase::CONTINUOUS);
    wire::Statistics said;
    said.previous_close(482'000);
    said.lower_band(433'800);
    said.upper_band(530'200);
    chunk.statistics(said);
    const auto add = [&](const std::vector<BookLevel>& side, wire::Side which) {
      for (const BookLevel& level : side) {
        wire::LevelChange change;
        change.side(which);
        change.price(level.price);
        change.quantity(level.quantity);
        change.order_count(level.orders);
        chunk.levels().push_back(change);
      }
    };
    add(bids, wire::Side::BUY);
    add(asks, wire::Side::SELL);
    books.snapshot(chunk);
  }

  /// The next update of the market's stream about QUILO.
  void update(const std::function<void(wire::MarketDataBody&)>& fill) {
    wire::MarketDataUpdate update;
    update.market_id(kMain);
    update.stream_seq(next_);
    update.market_seq(next_);
    ++next_;
    update.symbol("QUILO");
    // 2026-12-02T14:30:00.123456Z
    update.timestamp(1'796'221'800'123'456'000);
    fill(update.body());
    books.update(update);
  }
  void level(wire::Side side, std::int64_t price, std::int64_t quantity, std::uint32_t orders) {
    update([&](wire::MarketDataBody& body) {
      wire::LevelChange change;
      change.side(side);
      change.price(price);
      change.quantity(quantity);
      change.order_count(orders);
      body.level(change);
    });
  }

  Wire wire;
  Books books;
  WebSocketApi api;
  std::uint64_t next_ = 1;
  std::uint64_t snapshots_ = 0;
};

TEST(ApiStream, ATimeIsRfc3339InUtcWithMicroseconds) {
  EXPECT_EQ(time_text(1'796'221'800'123'456'000), "2026-12-02T14:30:00.123456Z");
  EXPECT_EQ(time_text(0), "1970-01-01T00:00:00.000000Z");
}

TEST(ApiStream, APingIsAnsweredAndWhatCannotBeReadIsSaidToBe) {
  Desk desk;
  desk.connect(kOne);
  desk.api.message(kOne, R"({"type":"ping","v":1,"id":"p1"})");
  EXPECT_THAT(desk.wire.take(), ElementsAre(R"(send 11 {"type":"pong","v":1,"id":"p1"})"));
  desk.api.message(kOne, R"({"type":"order.amend","v":1,"id":"x1"})");
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(send 11 {"type":"error","v":1,"id":"x1","code":"unknown_type",)"
                          R"("text":"there is no such type of message"})"));
  // A connection the core does not have is not answered.
  desk.api.message(99, R"({"type":"ping","v":1,"id":"p1"})");
  EXPECT_THAT(desk.wire.take(), IsEmpty());
}

TEST(ApiStream, ABookSubscriptionStartsWithASnapshotAndGoesOnWithNumberedUpdates) {
  Desk desk;
  desk.snapshot({{.price = 482'000, .quantity = 300, .orders = 2},
                 {.price = 481'900, .quantity = 100, .orders = 1}},
                {{.price = 482'500, .quantity = 100, .orders = 1}});
  desk.wire.take();
  desk.connect(kOne);
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["book:QUILO:1"]})");
  // The ack, the book to the depth asked for, and only then the subscription: no update
  // from before the snapshot reaches the client, and none after it is missed.
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"s1"})",
                          R"(send 11 {"type":"book.snapshot","v":1,"symbol":"QUILO","seq":1,)"
                          R"("bids":[{"price":"48.20","quantity":300,"orders":2}],)"
                          R"("asks":[{"price":"48.25","quantity":100,"orders":1}]})",
                          "subscribe 11 book:QUILO"));

  desk.level(wire::Side::BUY, 482'000, 200, 1);
  desk.level(wire::Side::SELL, 482'500, 0, 0);
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(broadcast book:QUILO {"type":"book.update","v":1,"symbol":"QUILO","seq":2,)"
                  R"("bids":[{"price":"48.20","quantity":200,"orders":1}],"asks":[]})",
                  R"(broadcast book:QUILO {"type":"book.update","v":1,"symbol":"QUILO","seq":3,)"
                  R"("bids":[],"asks":[{"price":"48.25","quantity":0,"orders":0}]})"));

  // Another client, later, at the default depth: the book as it is now, at the same number.
  desk.connect(kTwo);
  desk.api.message(kTwo, R"({"type":"subscribe","v":1,"id":"s2","channels":["book:QUILO"]})");
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(send 12 {"type":"ack","v":1,"id":"s2"})",
                          R"(send 12 {"type":"book.snapshot","v":1,"symbol":"QUILO","seq":3,)"
                          R"("bids":[{"price":"48.20","quantity":200,"orders":1},)"
                          R"({"price":"48.19","quantity":100,"orders":1}],"asks":[]})",
                          "subscribe 12 book:QUILO"));
}

TEST(ApiStream, TradesStatsPhasesAndImbalancesAreBroadcastOnTheirChannels) {
  Desk desk;
  desk.snapshot({}, {});
  desk.wire.take();
  desk.update([](wire::MarketDataBody& body) {
    wire::TradePrint print;
    print.trade_id(9001);
    print.price(482'500);
    print.quantity(100);
    print.aggressor(wire::Side::BUY);
    print.condition(wire::TradeCondition::REGULAR);
    body.trade(print);
  });
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(
          R"(broadcast trades:QUILO {"type":"trade","v":1,"symbol":"QUILO","trade_id":"9001",)"
          R"("price":"48.25","quantity":100,"time":"2026-12-02T14:30:00.123456Z",)"
          R"("aggressor":"buy","condition":"regular"})"));
  desk.update([](wire::MarketDataBody& body) {
    wire::Statistics said;
    said.previous_close(482'000);
    said.open(480'000);
    said.high(484'000);
    said.low(479'000);
    said.last(482'500);
    said.volume(12'300);
    said.lower_band(433'800);
    said.upper_band(530'200);
    body.statistics(said);
  });
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(broadcast stats:QUILO {"type":"stats","v":1,"symbol":"QUILO","last":"48.25",)"
                  R"("open":"48.00","high":"48.40","low":"47.90","previous_close":"48.20",)"
                  R"("volume":12300,"lower_band":"43.38","upper_band":"53.02"})"));
  desk.update([](wire::MarketDataBody& body) {
    wire::AuctionIndicative said;
    said.has_price(true);
    said.price(482'000);
    said.matched_quantity(5'000);
    said.imbalance_quantity(700);
    said.imbalance_side(wire::Side::SELL);
    body.indicative(said);
  });
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(
          R"(broadcast stats:QUILO {"type":"imbalance","v":1,"symbol":"QUILO","price":"48.20",)"
          R"("matched":5000,"imbalance":700,"side":"sell"})"));
  desk.update([](wire::MarketDataBody& body) {
    wire::PhaseChange change;
    change.phase(wire::Phase::CLOSING_CALL);
    // 2026-12-02T21:00:00Z
    change.scheduled_end(1'796'245'200'000'000'000);
    body.phase(change);
  });
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(broadcast market:main {"type":"phase","v":1,"market":"main","symbol":"QUILO",)"
                  R"("phase":"closing_call","until":"2026-12-02T21:00:00.000000Z"})"));
}

TEST(ApiStream, ASubscriptionToStatsIsToldTheDaysFiguresAtOnceAndOneBeforeTheBookIsThereWhenItIs) {
  Desk desk;
  desk.connect(kOne);
  // Nothing of ZEPHA yet: the request is taken, and there is nothing to tell.
  desk.api.message(
      kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["stats:QUILO","book:QUILO"]})");
  EXPECT_THAT(desk.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"s1"})",
                                            "subscribe 11 stats:QUILO", "subscribe 11 book:QUILO"));
  // The book arrives: everyone subscribed is sent it whole, and the figures.
  desk.snapshot({{.price = 482'000, .quantity = 300, .orders = 2}}, {});
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(
          R"(broadcast book:QUILO {"type":"book.snapshot","v":1,"symbol":"QUILO","seq":1,)"
          R"("bids":[{"price":"48.20","quantity":300,"orders":2}],"asks":[]})",
          R"(broadcast stats:QUILO {"type":"stats","v":1,"symbol":"QUILO",)"
          R"("previous_close":"48.20","volume":0,"lower_band":"43.38","upper_band":"53.02"})"));
  // One who subscribes now is told at once.
  desk.connect(kTwo);
  desk.api.message(kTwo, R"({"type":"subscribe","v":1,"id":"s2","channels":["stats:QUILO"]})");
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(send 12 {"type":"ack","v":1,"id":"s2"})",
                  R"(send 12 {"type":"stats","v":1,"symbol":"QUILO","previous_close":"48.20",)"
                  R"("volume":0,"lower_band":"43.38","upper_band":"53.02"})",
                  "subscribe 12 stats:QUILO"));
}

TEST(ApiStream, AChannelThereIsNotOrThatNeedsAnAccountIsRefusedAndNothingOfTheRequestIsDone) {
  Desk desk;
  desk.connect(kOne);
  for (const char* channel :
       {"book:NOSUCH", "book:QUILO:0", "book:QUILO:51", "book:QUILO:ten", "book",
        "book:", "depth:QUILO", "market:other", "trades:QUILO:5", "candles:QUILO:60"}) {
    desk.api.message(
        kOne, std::string{R"({"type":"subscribe","v":1,"id":"s1","channels":["trades:QUILO",")"} +
                  channel + "\"]}");
    EXPECT_THAT(
        desk.wire.take(),
        ElementsAre(
            std::string{R"(send 11 {"type":"error","v":1,"id":"s1","code":"unknown_channel",)"} +
            R"("text":"there is no channel )" + channel + "\"}"))
        << channel;
  }
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s2","channels":["account"]})");
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(
          R"(send 11 {"type":"error","v":1,"id":"s2","code":"not_signed_in","text":"not signed in"})"));
  // And an order is an account's.
  desk.api.message(kOne, R"({"type":"order.mass_cancel","v":1,"id":"m1"})");
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(
          R"(send 11 {"type":"error","v":1,"id":"m1","code":"not_signed_in","text":"not signed in"})"));
}

TEST(ApiStream, AConnectionMayHaveSixtyFourSubscriptionsAndUnsubscribes) {
  Desk desk;
  desk.connect(kOne);
  desk.api.message(
      kOne,
      R"({"type":"subscribe","v":1,"id":"s1","channels":["trades:QUILO","stats:ZEPHA","market:main"]})");
  EXPECT_EQ(desk.wire.take().size(), 4U);
  // The same again is no more.
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s2","channels":["trades:QUILO"]})");
  EXPECT_EQ(desk.wire.take().front(), R"(send 11 {"type":"ack","v":1,"id":"s2"})");
  // Fifty depths of one book are one subscription, not fifty.
  std::string depths = R"({"type":"subscribe","v":1,"id":"s3","channels":[)";
  for (int depth = 1; depth <= 50; ++depth) {
    depths += "\"book:QUILO:" + std::to_string(depth) + "\"" + (depth < 50 ? "," : "]}");
  }
  desk.api.message(kOne, depths);
  EXPECT_EQ(desk.wire.take().front(), R"(send 11 {"type":"ack","v":1,"id":"s3"})");
  // That is four. Sixty more are sixty-four, and taken; one more is refused, whole.
  const auto many = [](int from, int to, const char* id) {
    std::string request =
        std::string{R"({"type":"subscribe","v":1,"id":")"} + id + R"(","channels":[)";
    for (int n = from; n < to; ++n) {
      request += std::string{n == from ? "" : ","} + "\"trades:S" + (n < 10 ? "0" : "") +
                 std::to_string(n) + "\"";
    }
    return request + "]}";
  };
  desk.api.message(kOne, many(0, 60, "s4"));
  EXPECT_EQ(desk.wire.take().size(), 61U) << "an ack and sixty subscriptions";
  desk.api.message(kOne, many(60, 62, "s5"));
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(send 11 {"type":"error","v":1,"id":"s5","code":"too_many_subscriptions",)"
                  R"("text":"a connection may have 64 subscriptions"})"));
  // One it already has is no more, at the limit as before it.
  desk.api.message(kOne, many(59, 60, "s6"));
  EXPECT_EQ(desk.wire.take().front(), R"(send 11 {"type":"ack","v":1,"id":"s6"})");

  desk.api.message(
      kOne, R"({"type":"unsubscribe","v":1,"id":"u1","channels":["trades:QUILO","trades:NEVER"]})");
  EXPECT_THAT(desk.wire.take(), ElementsAre("unsubscribe 11 trades:QUILO",
                                            R"(send 11 {"type":"ack","v":1,"id":"u1"})"));
}

TEST(ApiStream, AClientThatFellBehindIsSentWhereItsBooksStandNow) {
  Desk desk;
  desk.snapshot({{.price = 482'000, .quantity = 300, .orders = 2}}, {});
  desk.connect(kOne);
  desk.api.message(
      kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["book:QUILO","trades:QUILO"]})");
  desk.level(wire::Side::BUY, 482'000, 200, 1);
  desk.level(wire::Side::BUY, 482'000, 100, 1);
  desk.wire.take();
  desk.api.caught_up(kOne);
  // The book at the number of the last update: the next update the client gets follows it,
  // and whatever it missed in between it need not know.
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(send 11 {"type":"book.snapshot","v":1,"symbol":"QUILO","seq":3,)"
                          R"("bids":[{"price":"48.20","quantity":100,"orders":1}],"asks":[]})"));
}

// Spec 13: 20 WebSocket connections an address.
TEST(ApiStream, AnAddressMayHaveTwentyConnections) {
  Desk desk;
  for (WsId id = 1; id <= 20; ++id) {
    desk.connect(id);
  }
  EXPECT_THAT(desk.wire.take(), IsEmpty());
  desk.connect(21);
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(close 21 {"type":"error","v":1,"code":"too_many_connections",)"
                          R"("text":"an address may have 20 connections"})"));
  EXPECT_EQ(desk.api.connections(), 20U);
  // Another address is not held to it; and when one goes, another may come.
  desk.connect(22, "203.0.113.9");
  desk.api.closed(7);
  desk.api.closed(21);  // the one that was turned away: nothing to forget
  desk.connect(23);
  EXPECT_THAT(desk.wire.take(), IsEmpty());
  EXPECT_EQ(desk.api.connections(), 21U);
}

}  // namespace
}  // namespace dse::gateway::api
