#include "dse/gateway/api/stream.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "dse/gateway/api/web.hpp"
#include "stand_ins.hpp"

// The WebSocket in the gateway's core (§ Web API): what a connection is told, and what is
// broadcast to whoever subscribed, written out as the JSON a client gets.

namespace dse::gateway::api {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::StartsWith;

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
  [[nodiscard]] bool behind() const override { return late; }
  /// What was done since the last look.
  std::vector<std::string> take() { return std::exchange(did, {}); }

  std::vector<std::string> did;
  bool late = false;
};

struct Desk : WsMarket {
  Desk() : api(wire, *this) { all.listen(&api); }

  [[nodiscard]] bool listed(std::string_view symbol) const override {
    // And a thousand more, S000 to S999, for the test that needs many.
    return symbol == "QUILO" || symbol == "ZEPHA" || (symbol.size() == 4 && symbol[0] == 'S');
  }
  [[nodiscard]] const Book* book(std::string_view symbol) const override {
    return all.find(symbol_key(symbol));
  }
  [[nodiscard]] const Books& books() const override { return all; }
  [[nodiscard]] std::string market_name(std::uint16_t market_id) const override {
    return market_id == kMain ? "main" : "";
  }
  [[nodiscard]] bool has_market(std::string_view name) const override { return name == "main"; }
  /// The schedule is in continuous trading, until 2026-12-02T20:50:00Z.
  [[nodiscard]] std::int64_t ends(std::uint16_t /*market_id*/, wire::Phase phase) const override {
    return phase == wire::Phase::CONTINUOUS ? 1'796'244'600'000'000'000 : 0;
  }

  void connect(WsId id, std::string address = "198.51.100.7") {
    WsOpened opened;
    opened.id = id;
    opened.address = std::move(address);
    api.opened(opened);
  }

  /// The engine's snapshot of QUILO: the gateway's book is whole from here.
  void snapshot(const std::vector<BookLevel>& bids, const std::vector<BookLevel>& asks,
                wire::Phase phase = wire::Phase::CONTINUOUS) {
    all.resume(kMain, 1);
    wire::BookSnapshot chunk;
    chunk.market_id(kMain);
    chunk.symbol("QUILO");
    chunk.md_stream_seq(next_ - 1);
    chunk.snapshot_id(++snapshots_);
    chunk.chunk(0);
    chunk.chunk_count(1);
    chunk.phase(phase);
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
    all.snapshot(chunk);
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
    update.timestamp(stamp);
    fill(update.body());
    all.update(update);
    if (!held) {
      // A turn of the gateway's thread ends: what the books did in it goes out.
      api.flush();
    }
  }
  /// Several updates in one turn: `flush` when it is over.
  bool held = false;
  /// When the next update happened: 2026-12-02T14:30:00.123456Z until a test says otherwise.
  std::int64_t stamp = 1'796'221'800'123'456'000;
  void trade(std::uint64_t id, std::int64_t price, std::int64_t quantity) {
    update([&](wire::MarketDataBody& body) {
      wire::TradePrint print;
      print.trade_id(id);
      print.price(price);
      print.quantity(quantity);
      body.trade(print);
    });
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
  Books all;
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
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(broadcast market:main {"type":"phase","v":1,"market":"main",)"
                          R"("phase":"closing_call","until":"2026-12-02T21:00:00.000000Z"})"));
}

TEST(ApiStream, APhaseIsToldAtOnceForItsMarketAndForASymbolThatIsHeldBackByItself) {
  Desk desk;
  desk.connect(kOne);
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["market:main"]})");
  // Nothing is known yet; then the first book says the phase, and the schedule how long it lasts.
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"s1"})", "subscribe 11 market:main"));
  desk.snapshot({}, {});
  constexpr const char* kOpen = R"({"type":"phase","v":1,"market":"main","phase":"continuous",)"
                                R"("until":"2026-12-02T20:50:00.000000Z"})";
  EXPECT_THAT(desk.wire.take(), ::testing::Contains(std::string{"broadcast market:main "} + kOpen));
  // A price at its band: the symbol is paused, and nothing is said of the rest.
  const auto halt = [&](wire::HaltReason reason, std::int64_t reopens) {
    desk.update([&](wire::MarketDataBody& body) {
      wire::HaltChange change;
      change.reason(reason);
      change.scheduled_reopen(reopens);
      body.halt(change);
    });
  };
  halt(wire::HaltReason::LIMIT_STATE_PAUSE, 1'796'222'100'000'000'000);
  constexpr const char* kPaused = R"({"type":"phase","v":1,"market":"main","symbol":"QUILO",)"
                                  R"("phase":"paused","until":"2026-12-02T14:35:00.000000Z"})";
  EXPECT_THAT(desk.wire.take(), ElementsAre(std::string{"broadcast market:main "} + kPaused));
  // Whoever comes now is told both.
  desk.connect(kTwo);
  desk.api.message(kTwo, R"({"type":"subscribe","v":1,"id":"s2","channels":["market:main"]})");
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(send 12 {"type":"ack","v":1,"id":"s2"})", std::string{"send 12 "} + kOpen,
                  std::string{"send 12 "} + kPaused, "subscribe 12 market:main"));
  // It trades again, with the rest.
  halt(wire::HaltReason::NOT_HALTED, 0);
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(broadcast market:main {"type":"phase","v":1,"market":"main",)"
                          R"("symbol":"QUILO","phase":"continuous",)"
                          R"("until":"2026-12-02T20:50:00.000000Z"})"));
  halt(wire::HaltReason::ADMINISTRATIVE, 0);
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(broadcast market:main {"type":"phase","v":1,"market":"main",)"
                          R"("symbol":"QUILO","phase":"halted"})"));
  // The books are made anew, by an engine that was away while its market closed and the symbol was
  // let go: both are told, and only once.
  desk.snapshot({}, {}, wire::Phase::CLOSED);
  std::vector<std::string> told = desk.wire.take();
  std::erase_if(
      told, [](const std::string& each) { return !each.starts_with("broadcast market:main "); });
  EXPECT_THAT(told, ElementsAre(::testing::HasSubstr(R"("market":"main","phase":"closed")"),
                                ::testing::HasSubstr(R"("symbol":"QUILO","phase":"closed")")));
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
          R"("previous_close":"48.20","volume":0,"lower_band":"43.38","upper_band":"53.02"})",
          R"(broadcast market:main {"type":"phase","v":1,"market":"main","phase":"continuous",)"
          R"("until":"2026-12-02T20:50:00.000000Z"})"));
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
        "book:", "depth:QUILO", "market:other", "trades:QUILO:5", "candles:QUILO",
        "candles:QUILO:7", "candles:QUILO:sixty", "candles:NOSUCH:60", "candles:QUILO:60:1"}) {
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

TEST(ApiStream, AConnectionMayHaveSoManySubscriptionsAndUnsubscribes) {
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
  // That is four. So many more are 256, and taken; one more is refused, whole.
  const auto many = [](int from, int to, const char* id) {
    std::string request =
        std::string{R"({"type":"subscribe","v":1,"id":")"} + id + R"(","channels":[)";
    for (int n = from; n < to; ++n) {
      request += std::string{n == from ? "" : ","} + "\"trades:S" +
                 (n < 10    ? "00"
                  : n < 100 ? "0"
                            : "") +
                 std::to_string(n) + "\"";
    }
    return request + "]}";
  };
  desk.api.message(kOne, many(0, 252, "s4"));
  EXPECT_EQ(desk.wire.take().size(), 253U) << "an ack and the subscriptions";
  desk.api.message(kOne, many(252, 254, "s5"));
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(send 11 {"type":"error","v":1,"id":"s5","code":"too_many_subscriptions",)"
                  R"("text":"a connection may have 256 subscriptions"})"));
  // One it already has is no more, at the limit as before it.
  desk.api.message(kOne, many(251, 252, "s6"));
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

// § Security: 20 WebSocket connections an address.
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

TEST(ApiStream, APongSaysWhichGatewayTheConnectionIsTo) {
  Desk desk;
  WebSocketApi named(desk.wire, desk, {.gateway = "gateway-2"});
  WsOpened opened;
  opened.id = 1;
  named.opened(opened);
  named.message(1, R"({"type":"ping","v":1,"id":"p1"})");
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(send 1 {"type":"pong","v":1,"id":"p1","gateway":"gateway-2"})"));
}

// § Security: many addresses with a connection each are held to what the gateway has room for.
TEST(ApiStream, TheGatewayTakesSoManyConnectionsInAll) {
  Desk desk;
  WebSocketApi three(desk.wire, desk, {.connections_in_all = 3});
  const auto connect = [&three](WsId id) {
    WsOpened opened;
    opened.id = id;
    opened.address = "198.51.100." + std::to_string(id);
    three.opened(opened);
  };
  for (WsId id = 1; id <= 3; ++id) {
    connect(id);
  }
  EXPECT_THAT(desk.wire.take(), IsEmpty());
  connect(4);
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(close 4 {"type":"error","v":1,"code":"too_many_connections",)"
                          R"("text":"the exchange has all the connections it takes"})"));
  three.closed(4);
  three.closed(2);
  connect(5);
  EXPECT_THAT(desk.wire.take(), IsEmpty());
  EXPECT_EQ(three.connections(), 3U);
}

TEST(ApiStream, TheLimitOfAnAddressIsWhatTheGatewayIsToldItIs) {
  Desk desk;
  WebSocketApi two(desk.wire, desk, {.connections_per_address = 2});
  for (WsId id = 1; id <= 3; ++id) {
    WsOpened opened;
    opened.id = id;
    opened.address = "198.51.100.7";
    two.opened(opened);
  }
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(close 3 {"type":"error","v":1,"code":"too_many_connections",)"
                          R"("text":"an address may have 2 connections"})"));
  EXPECT_EQ(two.connections(), 2U);
}

// § Security: behind the reverse proxy every connection comes from the proxy. The address that
// counts is the one the proxy says, and only a trusted proxy is believed.
TEST(ApiStream, BehindATrustedProxyTheAddressThatCountsIsTheOneItSays) {
  Desk desk;
  WebSocketApi behind(desk.wire, desk,
                      {.connections_per_address = 2, .trusted_proxies = {"10.0.0.2"}});
  WsId next = 0;
  const auto connect = [&](const char* from, const char* forwarded) {
    WsOpened opened;
    opened.id = ++next;
    opened.address = from;
    opened.forwarded_for = forwarded;
    behind.opened(opened);
    return desk.wire.take().empty();
  };
  // Five people through the proxy, two of them from one address: each is their own.
  EXPECT_TRUE(connect("10.0.0.2", "198.51.100.1"));
  EXPECT_TRUE(connect("10.0.0.2", "198.51.100.2"));
  EXPECT_TRUE(connect("10.0.0.2", "198.51.100.3"));
  EXPECT_TRUE(connect("10.0.0.2", "203.0.113.50, 198.51.100.1"));
  EXPECT_FALSE(connect("10.0.0.2", "198.51.100.1")) << "the third from 198.51.100.1";
  // What a client writes into the header itself is not what the proxy saw.
  EXPECT_TRUE(connect("10.0.0.2", "198.51.100.1, 198.51.100.9"));
  // Someone who is not the proxy is not believed: they are their connection's address.
  EXPECT_TRUE(connect("203.0.113.7", "198.51.100.1"));
  EXPECT_TRUE(connect("203.0.113.7", "198.51.100.2"));
  EXPECT_FALSE(connect("203.0.113.7", "192.0.2.1"));
  // And when one goes, its address has room again.
  behind.closed(1);
  EXPECT_TRUE(connect("10.0.0.2", "198.51.100.1"));
}

// § Web API: updates are batched per turn of the gateway's thread.
TEST(ApiStream, WhatABookDidInOneTurnIsOneUpdateWithEachPriceAsItIsAtTheEnd) {
  Desk desk;
  desk.snapshot({{.price = 482'000, .quantity = 300, .orders = 2}}, {});
  desk.connect(kOne);
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["book:QUILO"]})");
  desk.wire.take();
  // A burst: the bid changes three times, an ask comes and another comes and goes.
  desk.held = true;
  desk.level(wire::Side::BUY, 482'000, 200, 2);
  desk.level(wire::Side::SELL, 482'500, 100, 1);
  desk.level(wire::Side::BUY, 482'000, 150, 1);
  desk.level(wire::Side::SELL, 482'600, 50, 1);
  desk.level(wire::Side::BUY, 481'900, 40, 1);
  desk.level(wire::Side::SELL, 482'600, 0, 0);
  desk.level(wire::Side::BUY, 482'000, 100, 1);
  EXPECT_THAT(desk.wire.take(), IsEmpty()) << "nothing before the turn is over";
  desk.api.flush();
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(broadcast book:QUILO {"type":"book.update","v":1,"symbol":"QUILO","seq":2,)"
                  R"("bids":[{"price":"48.20","quantity":100,"orders":1},)"
                  R"({"price":"48.19","quantity":40,"orders":1}],)"
                  R"("asks":[{"price":"48.25","quantity":100,"orders":1},)"
                  R"({"price":"48.26","quantity":0,"orders":0}]})"));
  // A turn in which nothing happened sends nothing, and the next update is the next number.
  desk.api.flush();
  EXPECT_THAT(desk.wire.take(), IsEmpty());
  desk.held = false;
  desk.level(wire::Side::BUY, 482'000, 90, 1);
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(::testing::HasSubstr(R"("seq":3,"bids":[{"price":"48.20","quantity":90,)")));
  // A book made anew in a turn is sent whole, and what changed before it in that turn is
  // not sent after it.
  desk.held = true;
  desk.level(wire::Side::BUY, 482'000, 80, 1);
  desk.api.replaced(*desk.all.find(symbol_key("QUILO")));
  desk.api.flush();
  const auto sent = desk.wire.take();
  ASSERT_EQ(sent.size(), 2U);
  EXPECT_THAT(sent[0],
              ::testing::HasSubstr(R"("type":"book.snapshot","v":1,"symbol":"QUILO","seq":4,)"));
  EXPECT_THAT(sent[1], ::testing::StartsWith("broadcast stats:QUILO "));
}

// § Web API: while the listener has yet to send what it was given, a book's changes wait and
// become one update; nobody is told of a number that never comes.
TEST(ApiStream, WhileTheListenerIsBehindABooksChangesWaitAndAreOneUpdate) {
  Desk desk;
  desk.snapshot({{.price = 482'000, .quantity = 300, .orders = 2}}, {});
  desk.connect(kOne);
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["book:QUILO"]})");
  desk.wire.take();
  desk.wire.late = true;
  desk.level(wire::Side::BUY, 482'000, 200, 2);
  desk.api.flush();
  desk.level(wire::Side::BUY, 482'000, 150, 1);
  desk.api.flush();
  desk.level(wire::Side::SELL, 482'500, 100, 1);
  desk.api.flush();
  EXPECT_THAT(desk.wire.take(), IsEmpty());
  desk.wire.late = false;
  desk.api.flush();
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(broadcast book:QUILO {"type":"book.update","v":1,"symbol":"QUILO","seq":2,)"
                  R"("bids":[{"price":"48.20","quantity":150,"orders":1}],)"
                  R"("asks":[{"price":"48.25","quantity":100,"orders":1}]})"));
}

TEST(ApiStream, ACandlesChannelIsTheCandleBeingMadeSentWhenAPrintChangesIt) {
  Desk desk;
  desk.snapshot({}, {});
  desk.wire.take();
  // Nobody follows: prints are told on `trades`, and no candle is written.
  desk.trade(1, 482'000, 10);
  EXPECT_THAT(desk.wire.take(), ElementsAre(::testing::StartsWith("broadcast trades:QUILO ")));

  // A subscriber is told the candle as it stands, then subscribed.
  desk.connect(kOne);
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["candles:QUILO:60"]})");
  const std::string first =
      R"({"type":"candle","v":1,"symbol":"QUILO","interval":60,)"
      R"("time":"2026-12-02T14:30:00.000000Z","open":"48.20","high":"48.20","low":"48.20",)"
      R"("close":"48.20","volume":10})";
  EXPECT_THAT(desk.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"s1"})",
                                            "send 11 " + first, "subscribe 11 candles:QUILO:60"));

  // Two prints in one turn: the candle once, as it is after both.
  desk.held = true;
  desk.trade(2, 483'100, 5);
  desk.trade(3, 481'800, 20);
  desk.wire.take();
  desk.api.flush();
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(broadcast candles:QUILO:60 {"type":"candle","v":1,"symbol":"QUILO",)"
                          R"("interval":60,"time":"2026-12-02T14:30:00.000000Z","open":"48.20",)"
                          R"("high":"48.31","low":"48.18","close":"48.18","volume":35})"));
  desk.held = false;

  // The next minute begins with its first print; the hour's candle, which another
  // connection follows, goes on.
  desk.connect(kTwo);
  desk.api.message(kTwo,
                   R"({"type":"subscribe","v":1,"id":"s2","channels":["candles:QUILO:3600"]})");
  EXPECT_THAT(
      desk.wire.take(),
      ElementsAre(R"(send 12 {"type":"ack","v":1,"id":"s2"})",
                  ::testing::HasSubstr(R"("interval":3600,"time":"2026-12-02T14:00:00.000000Z",)"
                                       R"("open":"48.20","high":"48.31","low":"48.18",)"
                                       R"("close":"48.18","volume":35})"),
                  "subscribe 12 candles:QUILO:3600"));
  desk.stamp += 60'000'000'000;
  desk.trade(4, 482'500, 7);
  const auto sent = desk.wire.take();
  ASSERT_EQ(sent.size(), 3U);
  EXPECT_EQ(sent[1],
            R"(broadcast candles:QUILO:60 {"type":"candle","v":1,"symbol":"QUILO","interval":60,)"
            R"("time":"2026-12-02T14:31:00.000000Z","open":"48.25","high":"48.25","low":"48.25",)"
            R"("close":"48.25","volume":7})");
  EXPECT_THAT(sent[2],
              ::testing::HasSubstr(R"("interval":3600,"time":"2026-12-02T14:00:00.000000Z",)"));
  EXPECT_THAT(sent[2], ::testing::HasSubstr(R"("close":"48.25","volume":42})"));

  // When its followers have gone, a candle is not written any more.
  desk.api.message(kOne,
                   R"({"type":"unsubscribe","v":1,"id":"u1","channels":["candles:QUILO:60"]})");
  desk.api.closed(kTwo);
  desk.wire.take();
  desk.trade(5, 482'500, 1);
  EXPECT_THAT(desk.wire.take(), ElementsAre(::testing::StartsWith("broadcast trades:QUILO ")));
}

// --- a connection that is a session of an account -----------------------------------------

constexpr std::string_view kSecret = "FAKE-session-secret-of-these-tests";
constexpr const char* kOrigin = "https://exchange.example.com";
constexpr const char* kToken = "Bearer dse_FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAK";

/// The data service, for the questions that are the WebSocket's own.
struct Asked : fix::Asker {
  std::uint64_t ask(wire::ServiceRequest request) override {
    request.requester_id(kGateway);
    request.correlation_id((std::uint64_t{1} << 63) | ++last);
    asked.push_back(request);
    return request.correlation_id();
  }
  std::vector<wire::ServiceRequest> take() { return std::exchange(asked, {}); }

  std::uint64_t last = 0;
  std::vector<wire::ServiceRequest> asked;
};

/// The WebSocket's core with the sessions of a gateway behind it, and
/// stand-ins for the engines and the data service behind those.
struct House : WsMarket {
  House()
      : api(wire, *this,
            {.sessions = &gateway.sessions,
             .asker = &desk,
             .session_secret = std::string{kSecret},
             .allowed_origins = {kOrigin}}) {
    api.tick(gateway.now);
  }

  [[nodiscard]] bool listed(std::string_view symbol) const override {
    return symbol == "QUILO" || symbol == "NIGHT";
  }
  [[nodiscard]] const Book* book(std::string_view /*symbol*/) const override { return nullptr; }
  [[nodiscard]] const Books& books() const override { return none; }
  Books none;
  [[nodiscard]] std::string market_name(std::uint16_t /*market_id*/) const override { return {}; }
  [[nodiscard]] bool has_market(std::string_view /*name*/) const override { return false; }
  [[nodiscard]] std::int64_t ends(std::uint16_t /*market_id*/,
                                  wire::Phase /*phase*/) const override {
    return 0;
  }

  void connect(WsId id, std::string authorization = kToken, std::string cookie = {},
               std::string origin = {}) {
    WsOpened opened;
    opened.id = id;
    opened.address = "198.51.100." + std::to_string(id);
    opened.authorization = std::move(authorization);
    opened.cookie = std::move(cookie);
    opened.origin = std::move(origin);
    api.opened(opened);
  }

  /// The data service's answer to whose the credential is.
  void whose(bool valid, wire::TokenScope scope = wire::TokenScope::SCOPE_TRADE,
             std::uint64_t account = kAccount) {
    const auto asked = desk.take();
    ASSERT_EQ(asked.size(), 1U);
    ASSERT_EQ(asked[0].body()._d(), wire::RpcKind::CREDENTIAL_CHECK);
    wire::CredentialCheckReply check;
    check.valid(valid);
    check.account_id(valid ? account : 0);
    check.scope(scope);
    wire::ServiceReply reply = Gateway::reply_to(asked[0]);
    reply.body().credential_check(check);
    EXPECT_TRUE(api.on_reply(reply));
  }

  /// And to what kind of account it is.
  void of_kind(wire::AccountKind kind) {
    const auto asked = desk.take();
    ASSERT_EQ(asked.size(), 1U);
    ASSERT_EQ(asked[0].body()._d(), wire::RpcKind::ACCOUNT_LOAD);
    wire::AccountPage page;
    page.account_id(asked[0].body().account_load().account_id());
    page.kind(kind);
    page.last_page(true);
    wire::ServiceReply reply = Gateway::reply_to(asked[0]);
    reply.body().account(page);
    EXPECT_TRUE(api.on_reply(reply));
  }

  /// A client connects with a token that is the account's, and its session
  /// is ready: the account has $100,000 and 500 QUILO.
  void sign_in(WsId id, wire::TokenScope scope = wire::TokenScope::SCOPE_TRADE,
               wire::AccountKind kind = wire::AccountKind::GITHUB) {
    connect(id);
    whose(true, scope);
    of_kind(kind);
    gateway.load();
    ASSERT_THAT(wire.take(), IsEmpty());
  }

  /// The one request the engine was sent since the last look.
  wire::OrderRequest to_engine() {
    const auto orders = gateway.world.take_orders();
    EXPECT_EQ(orders.size(), 1U);
    return orders.empty() ? wire::OrderRequest{} : orders.front();
  }

  /// The engine's report about `request`: execution `execution` of order 77.
  [[nodiscard]] wire::ExecutionReport report(const wire::OrderRequest& request, ExecType type,
                                             std::uint64_t execution) const {
    wire::ExecutionReport report = Gateway::from_engine(request, type);
    report.exec_id(execution);
    report.order_id(77);
    report.timestamp(gateway.now);
    return report;
  }
  void from_engine(const wire::OrderRequest& request, ExecType type, std::uint64_t execution) {
    gateway.sessions.on_report(report(request, type, execution));
  }

  /// A buy of 100 QUILO at $50 named `o1` on connection `id`, taken by the engine.
  wire::OrderRequest buy(WsId id) {
    api.message(id, R"({"type":"order.new","v":1,"id":"o1","symbol":"QUILO","side":"buy",)"
                    R"("order_type":"limit","time_in_force":"day","quantity":100,"price":"50"})");
    const wire::OrderRequest order = to_engine();
    from_engine(order, ExecType::ORDER_ACCEPTED, 1);
    wire.take();
    return order;
  }

  Wire wire;
  Asked desk;
  Gateway gateway;
  WebSocketApi api;
};

constexpr const char* kNotSignedIn = R"("code":"not_signed_in","text":"not signed in"})";
constexpr const char* kAccountAtStart =
    R"({"type":"account","v":1,"cash":"100000.00","buying_power":"100000.00",)"
    R"("positions":[{"symbol":"QUILO","quantity":500,"reserved":0,"average_cost":"40.00"}],)"
    R"("borrowing_power":"225000.00"})";

TEST(ApiStream, AConnectionThatShowsATokenIsASessionOfItsAccountAndWhatItAskedMeanwhileWaits) {
  House house;
  house.connect(kOne);
  // Before the data service has said whose it is: the public channels are served, and what
  // is about the account waits.
  house.api.message(kOne, R"({"type":"ping","v":1,"id":"p1"})");
  house.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["account"]})");
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"pong","v":1,"id":"p1"})"));
  house.whose(true);
  house.of_kind(wire::AccountKind::GUEST);
  EXPECT_THAT(house.wire.take(), IsEmpty());
  EXPECT_EQ(house.api.signed_in(), 0U);
  // The lease, the account and its orders, as for a FIX session; then it is one.
  house.gateway.load();
  EXPECT_EQ(house.api.signed_in(), 1U);
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"s1"})",
                                             std::string{"send 11 "} + kAccountAtStart));
}

TEST(ApiStream, ACookieIsBelievedFromAnAllowedOriginOnlyAndAForgedOneNotAtAll) {
  House house;
  const std::string cookie =
      "theme=dark; dse_session=" + sign_session("dse_FAKEFAKEFAKEFAKEFAKE", kSecret);
  // Another site's page: the browser sends the cookie, and it is not believed.
  house.connect(kOne, "", cookie, "https://evil.example.com");
  // A cookie this exchange did not sign: the data service is not asked.
  house.connect(kTwo, "", "dse_session=dse_FAKEFAKEFAKEFAKEFAKE.AAAA", kOrigin);
  // And no credential at all.
  house.connect(13, "");
  EXPECT_THAT(house.desk.take(), IsEmpty());
  for (const WsId id : {kOne, kTwo, WsId{13}}) {
    house.api.message(id, R"({"type":"subscribe","v":1,"id":"s1","channels":["account"]})");
    EXPECT_THAT(house.wire.take(),
                ElementsAre("send " + std::to_string(id) + R"( {"type":"error","v":1,"id":"s1",)" +
                            kNotSignedIn));
  }
  // The site's own page: asked about, with the token the cookie carries.
  house.connect(14, "", cookie, kOrigin);
  const auto asked = house.desk.take();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().credential_check().kind(), wire::CredentialKind::API_TOKEN);
  EXPECT_STREQ(asked[0].body().credential_check().secret().c_str(), "dse_FAKEFAKEFAKEFAKEFAKE");
}

TEST(ApiStream, ATokenThatIsNobodysLeavesTheConnectionWithoutAnAccount) {
  House house;
  house.connect(kOne);
  house.api.message(kOne, R"({"type":"order.mass_cancel","v":1,"id":"m1"})");
  house.whose(false);
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(std::string{R"(send 11 {"type":"error","v":1,"id":"m1",)"} + kNotSignedIn));
  EXPECT_THAT(house.gateway.world.take_asked(), IsEmpty()) << "no account was asked for";
}

TEST(ApiStream, WhoseAConnectionIsIsAskedUntilTheDataServiceAnswers) {
  House house;
  house.connect(kOne);
  house.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["account"]})");
  house.api.message(kOne, R"({"type":"order.mass_cancel","v":1,"id":"m1"})");
  EXPECT_EQ(house.desk.take().size(), 1U);
  // The data service says nothing for five seconds: an order is not kept waiting for longer.
  house.api.tick(house.gateway.now + (4 * kSecond));
  EXPECT_THAT(house.wire.take(), IsEmpty());
  house.gateway.now += 5 * kSecond;
  house.api.tick(house.gateway.now);
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(StartsWith(R"(send 11 {"type":"error","v":1,"id":"m1","code":"exchange_busy")")));
  // It is asked again, and what follows the account waits for as long as it takes.
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(house.desk.take().size(), 1U);
    house.gateway.now += 5 * kSecond;
    house.api.tick(house.gateway.now);
    EXPECT_THAT(house.wire.take(), IsEmpty());
  }
  house.whose(true);
  house.of_kind(wire::AccountKind::GUEST);
  house.gateway.load();
  EXPECT_EQ(house.api.signed_in(), 1U);
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"s1"})",
                                             std::string{"send 11 "} + kAccountAtStart));
}

TEST(ApiStream, AnOrderGoesToTheEngineAndWhatBecomesOfItIsToldAsExec) {
  House house;
  house.sign_in(kOne);
  house.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["account"]})");
  house.wire.take();
  house.api.message(
      kOne, R"({"type":"order.new","v":1,"id":"r1","client_id":"o1","symbol":"QUILO",)"
            R"("side":"buy","order_type":"limit","time_in_force":"gtd","quantity":100,)"
            R"("price":"50.25","expire_time":"2027-01-15T21:00:00Z","self_trade":"cancel_oldest",)"
            R"("all_or_none":true})");
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"r1"})"));
  const wire::OrderRequest sent = house.to_engine();
  const wire::OrderNew& order = sent.body().new_order();
  EXPECT_TRUE(order.all_or_none());
  EXPECT_EQ(order.account_id(), kAccount);
  EXPECT_STREQ(order.symbol().c_str(), "QUILO");
  EXPECT_EQ(order.side(), wire::Side::BUY);
  EXPECT_EQ(order.type(), wire::OrderType::LIMIT);
  EXPECT_EQ(order.time_in_force(), wire::TimeInForce::GOOD_TILL_DATE);
  EXPECT_EQ(order.price(), 502'500);
  EXPECT_EQ(order.quantity(), 100);
  EXPECT_EQ(order.expire_time(), kStart + (46'800 * kSecond));
  EXPECT_EQ(order.self_trade_prevention(), wire::SelfTradePrevention::CANCEL_OLDEST);

  wire::ExecutionReport accepted = house.report(sent, ExecType::ORDER_ACCEPTED, 5);
  accepted.time_in_force(wire::TimeInForce::GOOD_TILL_DATE);
  house.gateway.sessions.on_report(accepted);
  // The report, and the account: the order has set $5,025 aside.
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 11 {"type":"exec","v":1,"exec_type":"accepted","exec_id":"E1-5",)"
                  R"("order_id":"77","client_id":"o1","symbol":"QUILO","side":"buy",)"
                  R"("order_type":"limit","time_in_force":"gtd","status":"open","quantity":100,)"
                  R"("price":"50.25","leaves":100,"filled":0,)"
                  R"("time":"2027-01-15T08:00:00.000000Z"})",
                  R"(send 11 {"type":"account","v":1,"cash":"100000.00",)"
                  R"("buying_power":"94975.00",)"
                  R"("positions":[{"symbol":"QUILO","quantity":500,"reserved":0,)"
                  R"("average_cost":"40.00"}],"borrowing_power":"219975.00"})"));

  // 40 of them at $50.
  wire::ExecutionReport fill = house.report(sent, ExecType::TRADE, 6);
  fill.order_status(wire::OrderStatus::PARTIALLY_FILLED);
  fill.last_quantity(40);
  fill.last_price(50 * kDollar);
  fill.leaves_quantity(60);
  fill.cumulative_quantity(40);
  fill.cumulative_notional(2'000 * kDollar);
  fill.trade_id(9001);
  house.gateway.sessions.on_report(fill);
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 11 {"type":"exec","v":1,"exec_type":"trade","exec_id":"E1-6",)"
                  R"("order_id":"77","client_id":"o1","symbol":"QUILO","side":"buy",)"
                  R"("order_type":"limit","time_in_force":"day","status":"partially_filled",)"
                  R"("quantity":100,"price":"50.25","leaves":60,"filled":40,)"
                  R"("average_price":"50.00","last_price":"50.00","last_quantity":40,)"
                  R"("trade_id":"9001","time":"2027-01-15T08:00:00.000000Z"})",
                  R"(send 11 {"type":"account","v":1,"cash":"98000.00",)"
                  R"("buying_power":"94985.00",)"
                  R"("positions":[{"symbol":"QUILO","quantity":540,"reserved":0,)"
                  R"("average_cost":"40.7407"}],"borrowing_power":"219985.00"})"));
}

TEST(ApiStream, WhatIsWrongWithAnOrderIsAnsweredWithItsReasonAndNothingGoesToTheEngine) {
  House house;
  house.sign_in(kOne);
  house.buy(kOne);
  const auto refused = [&](const std::string& body, const std::string& code,
                           const std::string& text) {
    house.api.message(kOne, R"({"v":1,"id":"x1",)" + body + "}");
    EXPECT_THAT(house.wire.take(),
                ElementsAre(R"(send 11 {"type":"error","v":1,"id":"x1","code":")" + code +
                            R"(","text":")" + text + "\"}"))
        << body;
  };
  const std::string limit =
      R"("type":"order.new","symbol":"QUILO","side":"buy","order_type":"limit",)"
      R"("time_in_force":"day","quantity":10,)";
  refused(limit + R"("client_id":"o2")", "bad_message", "the order needs a price");
  for (const char* price : {"", "abc", "-5", "0", "1.23456", "1.", ".5", "1e3", "+1"}) {
    refused(limit + R"("client_id":"o2","price":")" + price + "\"", "bad_message",
            "price is a positive number with at most four decimals");
  }
  refused(limit + R"("client_id":"o1","price":"50")", "duplicate_client_order_id",
          "duplicate client order id");
  refused(limit + R"("client_id":"","price":"50")", "bad_message",
          "client_id has 1 to 32 characters");
  refused(limit + R"("client_id":")" + std::string(33, 'n') + R"(","price":"50")", "bad_message",
          "client_id has 1 to 32 characters");
  const char* const stray =
      "price is of a limit order, stop_price of a stop order, expire_time of gtd";
  refused(limit + R"("price":"50","stop_price":"49")", "bad_message", stray);
  refused(limit + R"("price":"50","expire_time":"2027-01-15T21:00:00Z")", "bad_message", stray);
  refused(R"("type":"order.new","symbol":"QUILO","side":"buy","order_type":"market",)"
          R"("time_in_force":"day","quantity":10,"price":"50")",
          "bad_message", stray);
  refused(R"("type":"order.new","symbol":"QUILO","side":"buy","order_type":"stop",)"
          R"("time_in_force":"day","quantity":10)",
          "bad_message", "the order needs a stop_price");
  for (const char* time : {"tomorrow", "2027-02-30T21:00:00Z", "2027-01-15T25:00:00Z",
                           "2027-01-15T21:00:00", "2027-01-15T21:00:00.Z"}) {
    refused(R"("type":"order.new","symbol":"QUILO","side":"buy","order_type":"limit",)"
            R"("time_in_force":"gtd","quantity":10,"price":"50","expire_time":")" +
                std::string{time} + "\"",
            "bad_message", "a gtd order needs expire_time, as 2026-12-02T21:00:00Z");
  }
  refused(R"("type":"order.new","symbol":"TOOLONGSYM","side":"buy","order_type":"limit",)"
          R"("time_in_force":"day","quantity":10,"price":"50")",
          "unknown_symbol", "unknown symbol");
  // A cancel and a replacement say which order, one way.
  const char* const which = "one of order_id and client_id says which order";
  refused(R"("type":"order.cancel")", "bad_message", which);
  refused(R"("type":"order.cancel","order_id":"77","client_id":"o1")", "bad_message", which);
  refused(R"("type":"order.cancel","client_id":"never")", "unknown_order", "unknown order");
  refused(R"("type":"order.cancel","order_id":"seventy")", "bad_message",
          "order_id is the exchange's number of the order");
  refused(R"("type":"order.replace","quantity":5,"client_id":"never")", "unknown_order",
          "unknown order");
  refused(R"("type":"order.replace","quantity":5,"client_id":"o1","new_client_id":"o1")",
          "duplicate_client_order_id", "duplicate client order id");
  refused(R"("type":"order.replace","quantity":5,"client_id":"o1","price":"x")", "bad_message",
          "price is a positive number with at most four decimals");
  refused(R"("type":"order.mass_cancel","symbol":"TOOLONGSYM")", "unknown_symbol",
          "unknown symbol");
  EXPECT_THAT(house.gateway.world.take_orders(), IsEmpty());
  // An id of more than 64 characters is not said back.
  house.api.message(kOne, R"({"type":"ping","v":1,"id":")" + std::string(65, 'i') + "\"}");
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 11 {"type":"error","v":1,"code":"bad_message",)"
                          R"("text":"an id has at most 64 characters"})"));
}

TEST(ApiStream, TheGatewaysOwnRefusalIsAnExecThatSaysWhatWasRefusedAndWhy) {
  House house;
  house.sign_in(kOne);
  // $100,000 does not buy 5,000 at $50.
  house.api.message(kOne, R"({"type":"order.new","v":1,"id":"o9","symbol":"QUILO","side":"buy",)"
                          R"("order_type":"limit","time_in_force":"ioc","quantity":5000,)"
                          R"("price":"50"})");
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"o9"})",
                  R"(send 11 {"type":"exec","v":1,"exec_type":"rejected","exec_id":"G1",)"
                  R"("client_id":"o9","symbol":"QUILO","side":"buy","order_type":"limit",)"
                  R"("time_in_force":"ioc","status":"rejected","quantity":5000,)"
                  R"("price":"50.00","leaves":0,"filled":0,)"
                  R"("reason":"insufficient_buying_power","text":"insufficient buying power",)"
                  R"("time":"2027-01-15T08:00:00.000000Z"})"));
  EXPECT_THAT(house.gateway.world.take_orders(), IsEmpty());
  // The name is free again.
  house.buy(kOne);
}

TEST(ApiStream, AnOrderIsCancelledAndReplacedByItsNameOrTheExchangesId) {
  House house;
  house.sign_in(kOne);
  const wire::OrderRequest order = house.buy(kOne);
  const std::uint64_t ours = order.body().new_order().client_order_id();

  // Replaced by its name: 60 at $49, as `o2` from now on.
  house.api.message(kOne, R"({"type":"order.replace","v":1,"id":"r1","client_id":"o1",)"
                          R"("new_client_id":"o2","quantity":60,"price":"49"})");
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"r1"})"));
  const wire::OrderRequest replace = house.to_engine();
  EXPECT_EQ(replace.body().replace().original_client_order_id(), ours);
  EXPECT_EQ(replace.body().replace().price(), 49 * kDollar);
  EXPECT_EQ(replace.body().replace().quantity(), 60);
  wire::ExecutionReport replaced = house.report(replace, ExecType::REPLACED, 2);
  replaced.symbol("QUILO");
  house.gateway.sessions.on_report(replaced);
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 11 {"type":"exec","v":1,"exec_type":"replaced","exec_id":"E1-2",)"
                  R"("order_id":"77","client_id":"o2","original_client_id":"o1",)"
                  R"("symbol":"QUILO","side":"buy","order_type":"limit","time_in_force":"day",)"
                  R"("status":"open","quantity":60,"price":"49.00","leaves":60,"filled":0,)"
                  R"("time":"2027-01-15T08:00:00.000000Z"})"));
  // `o1` names nothing now.
  house.api.message(kOne, R"({"type":"order.cancel","v":1,"id":"c1","client_id":"o1"})");
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 11 {"type":"error","v":1,"id":"c1","code":"unknown_order",)"
                          R"("text":"unknown order"})"));

  // Cancelled by the exchange's id, which says nothing of whose name it has; the engine's
  // refusal comes back as one.
  house.api.message(kOne, R"({"type":"order.cancel","v":1,"id":"c2","order_id":"77"})");
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"c2"})"));
  wire::OrderRequest cancel = house.to_engine();
  EXPECT_EQ(cancel.body().cancel().original_client_order_id(),
            replace.body().replace().client_order_id());
  EXPECT_STREQ(cancel.body().cancel().symbol().c_str(), "QUILO");
  wire::ExecutionReport late = house.report(cancel, ExecType::CANCEL_REJECTED, 3);
  late.symbol("QUILO");
  late.reject_reason(RejectReason::TOO_LATE_TO_CANCEL);
  house.gateway.sessions.on_report(late);
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 11 {"type":"exec","v":1,"exec_type":"cancel_rejected",)"
                  R"("exec_id":"E1-3","order_id":"77","symbol":"QUILO","side":"buy",)"
                  R"("order_type":"limit","time_in_force":"day","status":"open","quantity":0,)"
                  R"("leaves":0,"filled":0,"reason":"too_late_to_cancel",)"
                  R"("text":"too late to cancel","time":"2027-01-15T08:00:00.000000Z"})"));

  // Cancelled by its name.
  house.api.message(kOne, R"({"type":"order.cancel","v":1,"id":"c3","client_id":"o2"})");
  house.wire.take();
  cancel = house.to_engine();
  wire::ExecutionReport canceled = house.report(cancel, ExecType::CANCELED, 4);
  canceled.symbol("QUILO");
  canceled.order_status(wire::OrderStatus::CLOSED_CANCELED);
  canceled.quantity(60);
  house.gateway.sessions.on_report(canceled);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 11 {"type":"exec","v":1,"exec_type":"canceled","exec_id":"E1-4",)"
                          R"("order_id":"77","client_id":"o2","symbol":"QUILO","side":"buy",)"
                          R"("order_type":"limit","time_in_force":"day","status":"canceled",)"
                          R"("quantity":60,"leaves":0,"filled":0,)"
                          R"("time":"2027-01-15T08:00:00.000000Z"})"));
  EXPECT_EQ(house.gateway.sessions.open_orders(), 0U);
  // Both names are free.
  house.buy(kOne);
}

TEST(ApiStream, AMassCancelIsAnsweredWhenItIsDone) {
  House house;
  house.sign_in(kOne);
  house.buy(kOne);
  house.api.message(kOne, R"({"type":"order.mass_cancel","v":1,"id":"m1","symbol":"QUILO"})");
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"m1"})"));
  const wire::OrderRequest mass = house.to_engine();
  EXPECT_EQ(mass.body().mass_cancel().scope(), wire::MassCancelScope::SYMBOL_ORDERS);
  EXPECT_STREQ(mass.body().mass_cancel().symbol().c_str(), "QUILO");
  wire::ExecutionReport done = house.report(mass, ExecType::MASS_CANCEL_DONE, 8);
  done.order_id(0);
  done.symbol("QUILO");
  done.affected_orders(1);
  house.gateway.sessions.on_report(done);
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 11 {"type":"exec","v":1,"exec_type":"mass_cancel_done",)"
                  R"("exec_id":"E1-8","symbol":"QUILO","side":"buy","order_type":"limit",)"
                  R"("time_in_force":"day","status":"open","quantity":0,"leaves":0,"filled":0,)"
                  R"("affected":1,"time":"2027-01-15T08:00:00.000000Z"})"));
}

TEST(ApiStream, EveryConnectionOfTheAccountIsToldOfItsOrdersAndATokenThatOnlyReadsMayNotTrade) {
  House house;
  house.sign_in(kOne);
  // A second connection of the account, with a token that reads.
  house.connect(kTwo);
  house.whose(true, wire::TokenScope::SCOPE_READ);
  house.of_kind(wire::AccountKind::GITHUB);
  EXPECT_EQ(house.api.signed_in(), 2U);
  house.api.message(kTwo, R"({"type":"order.mass_cancel","v":1,"id":"m1"})");
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 12 {"type":"error","v":1,"id":"m1","code":"read_only",)"
                          R"("text":"the token may read, not trade"})"));
  house.api.message(kTwo, R"({"type":"subscribe","v":1,"id":"s1","channels":["account"]})");
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 12 {"type":"ack","v":1,"id":"s1"})",
                                             std::string{"send 12 "} + kAccountAtStart));
  // The first one's order: told to both, by its name to the one that named it.
  house.api.message(kOne, R"({"type":"order.new","v":1,"id":"o1","symbol":"QUILO","side":"sell",)"
                          R"("order_type":"limit","time_in_force":"day","quantity":100,)"
                          R"("price":"50"})");
  house.wire.take();
  wire::ExecutionReport accepted = house.report(house.to_engine(), ExecType::ORDER_ACCEPTED, 1);
  house.gateway.sessions.on_report(accepted);
  const std::string rest =
      R"("symbol":"QUILO","side":"sell","order_type":"limit","time_in_force":"day",)"
      R"("status":"open","quantity":100,"price":"50.00","leaves":100,"filled":0,)"
      R"("time":"2027-01-15T08:00:00.000000Z"})";
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 11 {"type":"exec","v":1,"exec_type":"accepted","exec_id":"E1-1",)"
                          R"("order_id":"77","client_id":"o1",)" +
                              rest,
                          R"(send 12 {"type":"exec","v":1,"exec_type":"accepted","exec_id":"E1-1",)"
                          R"("order_id":"77",)" +
                              rest,
                          R"(send 12 {"type":"account","v":1,"cash":"100000.00",)"
                          R"("buying_power":"100000.00",)"
                          R"("positions":[{"symbol":"QUILO","quantity":500,"reserved":100,)"
                          R"("average_cost":"40.00"}],"borrowing_power":"225000.00"})"));
}

// § Gateway, "Borrowing".
TEST(ApiStream, AnOrderThatMayBorrowSellsWhatIsNotThereAndTheAccountSaysWhatItOwes) {
  House house;
  house.sign_in(kOne);
  house.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["account"]})");
  house.wire.take();
  const std::string sell =
      R"("symbol":"QUILO","side":"sell","order_type":"market","time_in_force":"ioc",)";
  house.api.message(kOne, R"({"type":"order.new","v":1,"id":"o1",)" + sell + R"("quantity":600})");
  EXPECT_THAT(house.wire.take(),
              Contains(::testing::HasSubstr(R"("reason":"insufficient_shares")")));
  house.api.message(
      kOne, R"({"type":"order.new","v":1,"id":"o2",)" + sell + R"("quantity":600,"borrow":true})");
  const auto sent = house.gateway.world.take_orders();
  ASSERT_EQ(sent.size(), 1U);
  wire::ExecutionReport fill = house.report(sent[0], ExecType::TRADE, 6);
  fill.last_quantity(600);
  fill.last_price(50 * kDollar);
  fill.cumulative_quantity(600);
  fill.leaves_quantity(0);
  fill.order_status(wire::OrderStatus::FILLED);
  house.gateway.sessions.on_report(fill);
  EXPECT_THAT(house.wire.take(),
              Contains(::testing::HasSubstr(
                  R"("quantity":-100,"reserved":0,"average_cost":"50.00"}],)"
                  R"("borrowing_power":"245000.00","margin":{"borrowed":"0.00",)"
                  R"("owed":"5000.00","worth":"125000.00","needed":"1500.00"})")));
}

// § Security: 5 WebSocket connections an account.
TEST(ApiStream, AnAccountMayHaveFiveConnections) {
  House house;
  for (WsId id = 1; id <= 5; ++id) {
    house.connect(id);
    house.whose(true);
    house.of_kind(wire::AccountKind::GUEST);
    house.gateway.load();
  }
  EXPECT_THAT(house.wire.take(), IsEmpty());
  house.connect(6);
  house.whose(true);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(close 6 {"type":"error","v":1,"code":"too_many_connections",)"
                          R"("text":"an account may have 5 connections"})"));
  EXPECT_THAT(house.desk.take(), IsEmpty());
  // When one goes, another may come.
  house.api.closed(6);
  house.api.closed(3);
  house.connect(7);
  house.whose(true);
  house.of_kind(wire::AccountKind::GUEST);
  EXPECT_THAT(house.wire.take(), IsEmpty());
  EXPECT_EQ(house.api.signed_in(), 5U);
}

TEST(ApiStream, AnAccountTakenElsewhereOrGoneKicksItsConnections) {
  House house;
  house.sign_in(kOne);
  wire::AccountEvent kick;
  kick.kind(wire::AccountEventKind::LEASE_KICK);
  kick.account_id(kAccount);
  kick.gateway_id(kGateway);
  house.gateway.sessions.on_event(kick, house.gateway.now);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(close 11 {"type":"kick","v":1,"reason":"signed_in_elsewhere"})"));
  // Nothing more is taken from it.
  house.api.message(kOne, R"({"type":"ping","v":1,"id":"p1"})");
  EXPECT_THAT(house.wire.take(), IsEmpty());
  house.api.closed(kOne);
  EXPECT_EQ(house.api.connections(), 0U);
  house.gateway.world.take_asked();

  house.sign_in(kTwo);
  wire::AccountEvent merged;
  merged.kind(wire::AccountEventKind::ACCOUNT_MERGED);
  merged.account_id(kAccount);
  house.gateway.sessions.on_event(merged, house.gateway.now);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(close 12 {"type":"kick","v":1,"reason":"account_closed"})"));
}

// § Web API: a gateway that cannot keep an account's lease (the data service does not
// answer) lets the account go, and its connections are told to come back: `reconnect`,
// which another gateway or this one answers once the lease can be had.
TEST(ApiStream, AnAccountWhoseLeaseIsLostKicksItsConnectionsToReconnect) {
  House house;
  house.sign_in(kOne);
  house.gateway.world.take_asked();
  house.gateway.sessions.tick(house.gateway.now + (12 * kSecond));
  EXPECT_THAT(house.wire.take(), IsEmpty());
  house.gateway.sessions.tick(house.gateway.now + (13 * kSecond));
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(close 11 {"type":"kick","v":1,"reason":"reconnect"})"));
  house.api.message(kOne, R"({"type":"ping","v":1,"id":"p1"})");
  EXPECT_THAT(house.wire.take(), IsEmpty());
  EXPECT_EQ(house.gateway.sessions.accounts(), 0U);
}

TEST(ApiStream, AnAccountChangedFromOutsideIsToldToWhoeverFollowsIt) {
  House house;
  house.sign_in(kOne);
  house.api.message(kOne, R"({"type":"subscribe","v":1,"id":"s1","channels":["account"]})");
  house.wire.take();
  wire::AccountEvent reset;
  reset.kind(wire::AccountEventKind::ACCOUNT_RESET);
  reset.account_id(kAccount);
  house.gateway.sessions.on_event(reset, house.gateway.now);
  const auto asked = house.gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  wire::AccountPage page;
  page.cash(250'000 * kDollar);
  page.last_page(true);
  wire::ServiceReply reply = Gateway::reply_to(asked[0]);
  reply.body().account(page);
  house.gateway.sessions.on_reply(reply, house.gateway.now);
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 11 {"type":"account","v":1,"cash":"250000.00",)"
                  R"("buying_power":"250000.00","positions":[],"borrowing_power":"500000.00"})"));
  // Unsubscribed, it is not told.
  house.api.message(kOne, R"({"type":"unsubscribe","v":1,"id":"u1","channels":["account"]})");
  EXPECT_THAT(house.wire.take(), ElementsAre(R"(send 11 {"type":"ack","v":1,"id":"u1"})"));
  house.buy(kOne);
  EXPECT_THAT(house.wire.take(), IsEmpty());
}

// § Security: guests 10 messages a second (burst 20), and so a connection that is nobody's,
// and web sessions 20 (burst 40). Beyond it a message is refused; who keeps at it is kicked.
TEST(ApiStream, AConnectionThatSendsBeyondItsRateIsRefusedAndThenKicked) {
  House house;
  house.connect(kOne, "");
  const char* const ping = R"({"type":"ping","v":1,"id":"p"})";
  for (int i = 0; i < 20; ++i) {
    house.api.message(kOne, ping);
  }
  EXPECT_EQ(house.wire.take().size(), 20U);
  house.api.message(kOne, ping);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 11 {"type":"error","v":1,"id":"p","code":"rate_limit",)"
                          R"("text":"rate limit exceeded"})"));
  // A second later ten more are taken.
  house.api.tick(house.gateway.now + kSecond);
  for (int i = 0; i < 11; ++i) {
    house.api.message(kOne, ping);
  }
  const auto answers = house.wire.take();
  ASSERT_EQ(answers.size(), 11U);
  EXPECT_EQ(answers[9], R"(send 11 {"type":"pong","v":1,"id":"p"})");
  EXPECT_NE(answers[10].find("rate_limit"), std::string::npos);
  // That was the second refusal since it last had its whole burst. Forty are borne (twice the
  // burst), whatever is sent; the next one ends it.
  for (int i = 0; i < 38; ++i) {
    house.api.message(kOne, "not even JSON");
  }
  EXPECT_EQ(house.wire.take().size(), 38U);
  house.api.message(kOne, ping);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(close 11 {"type":"kick","v":1,"reason":"rate_limit"})"));

  // A session's rate is the sessions': a web account's burst is 40, orders and all.
  house.api.tick(house.gateway.now);
  house.sign_in(kTwo);
  for (int i = 0; i < 40; ++i) {
    house.api.message(kTwo, ping);
  }
  EXPECT_EQ(house.wire.take().size(), 40U);
  house.api.message(kTwo, ping);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 12 {"type":"error","v":1,"id":"p","code":"rate_limit",)"
                          R"("text":"rate limit exceeded"})"));
  house.api.message(kTwo, R"({"type":"order.mass_cancel","v":1,"id":"m1"})");
  EXPECT_THAT(
      house.wire.take(),
      ElementsAre(R"(send 12 {"type":"ack","v":1,"id":"m1"})",
                  R"(send 12 {"type":"exec","v":1,"exec_type":"mass_cancel_done","exec_id":"G1",)"
                  R"("symbol":"","side":"buy","order_type":"limit","time_in_force":"day",)"
                  R"("status":"rejected","quantity":0,"leaves":0,"filled":0,)"
                  R"("reason":"rate_limit_exceeded","text":"rate limit exceeded","affected":0,)"
                  R"("time":"2027-01-15T08:00:00.000000Z"})"));
  for (int i = 0; i < 79; ++i) {
    house.api.message(kTwo, ping);
  }
  const auto last = house.wire.take();
  ASSERT_FALSE(last.empty());
  EXPECT_EQ(last.back(), R"(close 12 {"type":"kick","v":1,"reason":"rate_limit"})");
}

TEST(ApiStream, MoreThanSixteenMessagesThatWaitForTheAccountAreRefused) {
  House house;
  house.connect(kOne);
  for (int i = 0; i < 17; ++i) {
    house.api.message(kOne,
                      R"({"type":"order.mass_cancel","v":1,"id":"m)" + std::to_string(i) + "\"}");
  }
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(send 11 {"type":"error","v":1,"id":"m16","code":"rate_limit",)"
                          R"("text":"rate limit exceeded"})"));
}

// § Deployment: a gateway that is stopping tells its web clients to connect again, to another.
TEST(ApiStream, ADrainKicksEveryConnectionAndLetsTheAccountsGo) {
  House house;
  house.sign_in(kOne);
  house.connect(kTwo, "");
  house.gateway.world.take_asked();
  house.api.drain();
  EXPECT_THAT(house.wire.take(), ::testing::UnorderedElementsAre(
                                     R"(close 11 {"type":"kick","v":1,"reason":"reconnect"})",
                                     R"(close 12 {"type":"kick","v":1,"reason":"reconnect"})"));
  // The lease is given back at once, not when the client has gone.
  const auto asked = house.gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
  EXPECT_EQ(house.gateway.sessions.accounts(), 0U);
  house.connect(13);
  EXPECT_THAT(house.wire.take(),
              ElementsAre(R"(close 13 {"type":"kick","v":1,"reason":"reconnect"})"));
  EXPECT_THAT(house.desk.take(), IsEmpty());
}

TEST(ApiStream, AClientThatGoesEndsItsSessionAndLeavesItsOrders) {
  House house;
  house.sign_in(kOne);
  house.buy(kOne);
  house.gateway.world.take_asked();
  house.api.closed(kOne);
  EXPECT_EQ(house.api.connections(), 0U);
  EXPECT_THAT(house.gateway.world.take_orders(), IsEmpty()) << "nothing is cancelled";
  const auto asked = house.gateway.world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
}

TEST(ApiStream, TheFloorIsToldToWhoFollowsItASecondAtATime) {
  Desk desk;
  constexpr std::int64_t kSecond = 1'000'000'000;
  constexpr std::int64_t kThen = 1'796'221'800;
  desk.api.floor().meet(1'000'001, "contrarian");
  const auto trade = [&](std::int64_t second, std::uint64_t account, const char* symbol) {
    wire::FloorCell cell;
    cell.symbol(symbol);
    cell.account_id(account);
    cell.bought(4820LL * 10'000);
    cell.trades(1);
    wire::FloorSecond said;
    said.second(second);
    said.cells().push_back(cell);
    desk.api.floor().traded(said);
  };
  desk.api.tick(kThen * kSecond);
  desk.connect(kOne);
  EXPECT_THAT(desk.wire.take(), IsEmpty()) << "nobody follows it";
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"a","channels":["floor:QUILO"]})");
  const auto began = desk.wire.take();
  ASSERT_EQ(began.size(), 3U);
  EXPECT_THAT(began[1], StartsWith(R"(send 11 {"type":"floor.snapshot","v":1,"symbol":"QUILO",)"
                                   R"("time":"2026-12-02T14:29:57.000000Z","sides":[{"firm":)"));
  EXPECT_EQ(began[2], "subscribe 11 floor:QUILO");

  trade(kThen - 2, 1'000'001, "QUILO");
  trade(kThen - 2, 0, "ZEPHA");
  desk.api.tick((kThen + 1) * kSecond);
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(broadcast floor:QUILO {"type":"floor.update","v":1,"symbol":"QUILO",)"
                          R"("time":"2026-12-02T14:29:58.000000Z","sides":[{"firm":)"
                          R"("counterwick-capital","bought":4820,"sold":0,"trades":1}]})"));
  // A second without a trade is told too.
  desk.api.tick((kThen + 2) * kSecond);
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(R"(broadcast floor:QUILO {"type":"floor.update","v":1,"symbol":"QUILO",)"
                          R"("time":"2026-12-02T14:29:59.000000Z","sides":[]})"));

  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"b","channels":["floor","floor:*"]})");
  const auto all = desk.wire.take();
  ASSERT_EQ(all.size(), 5U);
  EXPECT_EQ(all[1], R"(send 11 {"type":"floor.news","v":1,"events":[]})");
  EXPECT_THAT(all[3], StartsWith(R"(send 11 {"type":"floor.snapshot","v":1,"time":)"));
  desk.api.message(kOne, R"({"type":"subscribe","v":1,"id":"c","channels":["floor:NOPE"]})");
  EXPECT_THAT(desk.wire.take(),
              ElementsAre(StartsWith(R"(send 11 {"type":"error","v":1,"id":"c")")));
  desk.api.closed(kOne);
  desk.api.tick((kThen + 3) * kSecond);
  EXPECT_THAT(desk.wire.take(), IsEmpty()) << "nobody follows it any more";
}

}  // namespace
}  // namespace dse::gateway::api
