#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "dds_loopback.hpp"
#include "dse/dds/topics.hpp"
#include "dse/engine/publisher.hpp"
#include "dse/gateway/connection.hpp"

// § Messaging and § Gateway: the gateway following an engine's streams through what
// it misses, against the engine's own publisher on real Fast DDS. The
// publisher is given a market's outputs by the test; everything from there
// to the gateway's books is the real thing.

namespace dse::gateway {
namespace {

using test::DdsLoopback;
using test::eventually;

constexpr std::uint16_t kMarket = 3;
constexpr std::uint64_t kGateway = 7;

std::int64_t wall_clock() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// An engine's publisher, a gateway's connection, and a data service that
/// tells of the market when the test says.
struct Exchange {
  explicit Exchange(std::size_t window = 1'000'000)
      : engine(loopback.join("engine")),
        data_service(loopback.join("data-service")),
        joined(loopback.join("gateway")),
        connection(
            std::move(Connection::create(*joined, {.sessions = {.gateway_id = kGateway}}).value())),
        reference(data_service->writer(dds::kReference).value()) {
    const std::array<engine::Publisher::Market, 1> markets{
        engine::Publisher::Market{.market_id = kMarket,
                                  .retransmit_window = window,
                                  .symbols = {engine::Symbol("QUILO")},
                                  .snapshot_interval = 100'000'000}};
    publisher = engine::Publisher::create(*engine, markets, {&outputs}).value();
  }

  /// The reference data names the market and its one symbol: the gateway begins to read it.
  void announce() {
    wire::Market market;
    market.market_id(kMarket);
    market.name("main");
    market.instruments(1);
    wire::ReferenceRecord record;
    record.kind(wire::ReferenceKind::MARKET_RECORD);
    record.id("3");
    record.body().market(market);
    ASSERT_TRUE(reference.write(record));
    wire::Instrument instrument;
    instrument.symbol("QUILO");
    instrument.market_id(kMarket);
    record.kind(wire::ReferenceKind::INSTRUMENT_RECORD);
    record.id("QUILO");
    record.body().instrument(instrument);
    ASSERT_TRUE(reference.write(record));
    ASSERT_TRUE(eventually([&] {
      turn();
      const engine::Publisher::Readers readers = publisher->readers(kMarket);
      return connection->markets() == 1 && readers.reports >= 1 && readers.market_data >= 1 &&
             readers.replies >= 1 && readers.snapshots >= 1;
    }));
  }

  /// One turn of the engine's publisher and of the gateway.
  void turn() const {
    publisher->poll();
    publisher->snapshots(wall_clock());
    connection->poll(wall_clock());
  }

  /// Many turns: the publisher answers a request a slice at a time, a slice a turn.
  void turns() const {
    for (int i = 0; i < 100; ++i) {
      turn();
    }
  }

  /// A report to the gateway, as a market would put one out.
  void report() {
    engine::Report told;
    told.gateway_id = kGateway;
    ASSERT_TRUE(outputs.try_push({.timestamp = 50, .market_id = kMarket, .body = told}));
  }

  /// One level of the book set, as a market would put it out; the test keeps the book it makes.
  void level(bool bid, std::int64_t price, std::int64_t quantity) {
    ASSERT_TRUE(outputs.try_push(
        {.timestamp = 60,
         .market_id = kMarket,
         .body = engine::LevelUpdate{.symbol = engine::Symbol("QUILO"),
                                     .price = price,
                                     .quantity = quantity,
                                     .order_count = 1,
                                     .side = bid ? engine::Side::buy : engine::Side::sell}}));
    ++put_out;
    std::map<std::int64_t, std::int64_t>& side = bid ? bids : asks;
    if (quantity == 0) {
      side.erase(price);
    } else {
      side[price] = quantity;
    }
  }

  /// `count` more updates put out by the engine while the gateway does not look.
  void updates_unseen(int count) {
    for (int i = 0; i < count; ++i) {
      const std::int64_t step = sent++;
      // Fifty prices a side, each set again and again and now and then taken away.
      level(step % 2 == 0, 1'000'000 + ((step % 2 == 0 ? -1 : 1) * (100 + ((step / 2) % 50) * 100)),
            step % 7 == 0 ? 0 : 1 + (step % 900));
      if (outputs.size() > 2000) {
        publisher->poll();
      }
    }
    publisher->poll();
  }

  /// Whether the gateway's book is the one the updates made.
  [[nodiscard]] bool book_is_right() const {
    const Book* const book = connection->books().find(symbol_key("QUILO"));
    if (book == nullptr || !book->whole || book->bids.size() != bids.size() ||
        book->asks.size() != asks.size()) {
      return false;
    }
    std::size_t at = bids.size();
    for (const auto& [price, quantity] : bids) {
      const BookLevel& level = book->bids[--at];
      if (level.price != price || level.quantity != quantity) {
        return false;
      }
    }
    at = 0;
    for (const auto& [price, quantity] : asks) {
      const BookLevel& level = book->asks[at++];
      if (level.price != price || level.quantity != quantity) {
        return false;
      }
    }
    return true;
  }

  DdsLoopback loopback;
  std::unique_ptr<dds::Participant> engine;
  std::unique_ptr<dds::Participant> data_service;
  std::unique_ptr<dds::Participant> joined;
  std::unique_ptr<Connection> connection;
  dds::Writer<wire::ReferenceRecord> reference;
  engine::SpscRing<engine::OutputRecord> outputs{4096};
  std::unique_ptr<engine::Publisher> publisher;
  std::map<std::int64_t, std::int64_t> bids;
  std::map<std::int64_t, std::int64_t> asks;
  std::int64_t sent = 0;
  /// Every update the market has put out: the stream's last number.
  std::uint64_t put_out = 0;
};

TEST(GatewayStreams, ReportsPutOutBeforeTheGatewayReadTheMarketAreAskedForAndHad) {
  Exchange exchange;
  // Five reports to the gateway before it has heard of the market: no one reads them.
  for (int i = 0; i < 5; ++i) {
    exchange.report();
  }
  exchange.publisher->poll();
  exchange.announce();
  EXPECT_EQ(exchange.connection->report_stream(kMarket).next, 1U);
  // The sixth arrives: the gateway sees that five are missing, asks, and is sent them.
  exchange.report();
  ASSERT_TRUE(eventually([&] {
    exchange.turn();
    return exchange.connection->report_stream(kMarket).next == 7;
  }));
  const Connection::Stream reports = exchange.connection->report_stream(kMarket);
  EXPECT_EQ(reports.held, 0U);
  EXPECT_GE(exchange.connection->asked_again(), 1U);
  EXPECT_EQ(exchange.connection->report_resyncs(), 0U);
}

// The last reports of a burst: nothing comes after them that would show that they are missing, and
// an order whose answer was one of them waited five seconds to be told `exchange busy`.
TEST(GatewayStreams, TheLastReportsAreAskedForWhenAnOrderHasNoAnswer) {
  struct Client final : SessionSink {
    void ready() override { is_ready = true; }
    void report(const wire::ExecutionReport& /*report*/) override {}
    void ended(EndReason /*reason*/) override {}
    bool is_ready = false;
  };
  Exchange exchange;
  // Three reports that the gateway never gets: no one reads them yet.
  for (int i = 0; i < 3; ++i) {
    exchange.report();
  }
  exchange.publisher->poll();
  exchange.announce();

  // A data service that gives every account to whoever asks, with money and no open orders.
  const std::vector<std::string> shard{dds::shard_partition(0)};
  auto asked = exchange.data_service->reader(dds::kRpcRequests, shard).value();
  auto answers = exchange.data_service->writer(dds::kRpcReplies, shard.front()).value();
  const auto turn = [&] {
    exchange.turn();
    asked.take([&](const wire::ServiceRequest& request) {
      wire::ServiceReply reply;
      reply.protocol_version(wire::PROTOCOL_VERSION);
      reply.requester_id(request.requester_id());
      reply.correlation_id(request.correlation_id());
      reply.status(wire::RpcStatus::RPC_OK);
      switch (request.body()._d()) {
        case wire::RpcKind::LEASE: {
          wire::LeaseReply lease;
          lease.granted(true);
          lease.holder_gateway_id(kGateway);
          lease.expires_at(wall_clock() + 15'000'000'000);
          reply.body().lease(lease);
          break;
        }
        case wire::RpcKind::ACCOUNT_LOAD: {
          wire::AccountPage page;
          page.account_id(1'000'042);
          page.cash(1'000'000'000);
          page.last_page(true);
          reply.body().account(page);
          break;
        }
        default:
          reply.body().order_status(wire::OrderStatusPage{});
          break;
      }
      EXPECT_TRUE(answers.write(reply));
    });
  };
  Client client;
  const SessionId session =
      exchange.connection->sessions().open({.account_id = 1'000'042}, client, wall_clock());
  ASSERT_TRUE(eventually([&] {
    turn();
    return client.is_ready;
  }));
  // While nobody waits for an answer, nothing is asked: there is nothing to say one is missing.
  const auto quiet_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
  while (std::chrono::steady_clock::now() < quiet_until) {
    turn();
  }
  EXPECT_EQ(exchange.connection->report_stream(kMarket).next, 1U);

  wire::OrderNew order;
  order.client_order_id(1);
  order.symbol("QUILO");
  order.side(wire::Side::BUY);
  order.type(wire::OrderType::LIMIT);
  order.price(10'000);
  order.quantity(100);
  const auto sent = std::chrono::steady_clock::now();
  exchange.connection->sessions().submit(session, order, wall_clock());
  ASSERT_TRUE(eventually([&] {
    turn();
    return exchange.connection->report_stream(kMarket).next == 4;
  }));
  EXPECT_LT(std::chrono::steady_clock::now() - sent, std::chrono::seconds(4))
      << "before the order is given up";
}

// What a web client of a quiet book is told by: an update for an update, not the book anew.
TEST(GatewayStreams, AfterAStreamThatWasQuietSinceBeforeTheGatewayReadItAnUpdateIsAnUpdate) {
  struct Told final : BookEvents {
    void updated(const Book& /*book*/, const wire::MarketDataUpdate& /*update*/) override {
      ++updates;
    }
    void replaced(const Book& /*book*/) override { ++anew; }
    int updates = 0;
    int anew = 0;
  };
  Told told;
  Exchange exchange;
  exchange.connection->book_events(&told);
  // The engine has put out three updates before the gateway hears of the market.
  exchange.updates_unseen(3);
  exchange.announce();
  ASSERT_TRUE(eventually([&] {
    exchange.turn();
    return exchange.book_is_right();
  }));
  EXPECT_EQ(told.anew, 1);
  EXPECT_EQ(told.updates, 0);
  EXPECT_EQ(exchange.connection->market_data_stream(kMarket).next, 4U);
  exchange.level(true, 980'000, 10);
  ASSERT_TRUE(eventually([&] {
    exchange.turn();
    return exchange.connection->market_data_stream(kMarket).next == 5;
  }));
  EXPECT_TRUE(exchange.book_is_right());
  EXPECT_EQ(told.updates, 1);
  EXPECT_EQ(told.anew, 1);
  EXPECT_EQ(exchange.connection->asked_again(), 0U);
  exchange.connection->book_events(nullptr);
}

constexpr int kFarBehind = 200 * dds::kOutputBundleDepth;

TEST(GatewayStreams, MarketDataTheGatewayFellBehindOnIsAskedForAndTheBookIsTheEngines) {
  Exchange exchange;
  exchange.announce();
  exchange.level(true, 990'000, 10);
  // The gateway has the update itself, not only a snapshot that includes it: it follows the
  // stream from its first update.
  ASSERT_TRUE(eventually([&] {
    exchange.turn();
    return exchange.book_is_right() && exchange.connection->market_data_stream(kMarket).next == 2;
  }));
  // The gateway does not look while the engine puts out more than twice what a reader keeps (some
  // eighty updates to a bundle): the oldest are gone from its reader when it looks again.
  exchange.updates_unseen(kFarBehind);
  // The market goes on while the gateway catches up, an update to a look.
  ASSERT_TRUE(eventually(
      [&] {
        exchange.updates_unseen(1);
        exchange.turns();
        return exchange.connection->market_data_stream(kMarket).next == exchange.put_out + 1;
      },
      std::chrono::seconds(240)))
      << "next " << exchange.connection->market_data_stream(kMarket).next << " of "
      << exchange.put_out + 1 << ", held " << exchange.connection->market_data_stream(kMarket).held
      << ", asked " << exchange.connection->asked_again() << " times, resyncs "
      << exchange.connection->book_resyncs();
  // It asked the engine for them and applied every one in order: the book is the engine's,
  // nothing was made anew, and no snapshot since has said otherwise.
  EXPECT_TRUE(exchange.book_is_right());
  EXPECT_EQ(exchange.connection->book_resyncs(), 0U);
  // More than sixteen thousand updates at most 4,096 to an answer: it had to ask several times.
  EXPECT_GE(exchange.connection->asked_again(), 4U);
  for (int i = 0; i < 50; ++i) {
    exchange.turn();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(exchange.connection->books().disagreements(), 0U);
  EXPECT_EQ(exchange.connection->market_data_stream(kMarket).held, 0U);
}

TEST(GatewayStreams, WhenTheEngineNoLongerHasWhatWasMissedTheBookIsMadeAnewFromASnapshot) {
  // The engine keeps the last thousand updates for those who ask again.
  Exchange exchange(1000);
  exchange.announce();
  exchange.level(true, 990'000, 10);
  ASSERT_TRUE(eventually([&] {
    exchange.turn();
    return exchange.book_is_right();
  }));
  exchange.updates_unseen(kFarBehind);
  ASSERT_TRUE(eventually(
      [&] {
        exchange.updates_unseen(1);
        exchange.turns();
        return exchange.connection->book_resyncs() >= 1 && exchange.book_is_right();
      },
      std::chrono::seconds(240)));
  EXPECT_EQ(exchange.connection->books().disagreements(), 0U);
}

TEST(GatewayStreams, AnEndOfTheStreamThatTheEnginesStatusTellsOfIsAskedFor) {
  Exchange exchange;
  exchange.announce();
  exchange.level(true, 990'000, 10);
  ASSERT_TRUE(eventually([&] {
    exchange.turn();
    return exchange.book_is_right() && exchange.connection->market_data_stream(kMarket).next == 2;
  }));
  const std::uint64_t next = exchange.connection->market_data_stream(kMarket).next;
  auto status_writer = exchange.engine->writer(dds::kEngineStatus).value();
  const auto say = [&](std::uint64_t last) {
    wire::MarketStatus market;
    market.market_id(kMarket);
    market.md_stream_seq(last);
    wire::EngineStatus status;
    status.engine_id(1);
    status.protocol_version(wire::PROTOCOL_VERSION);
    status.markets({market});
    ASSERT_TRUE(status_writer.write(status));
  };
  // The engine says it has put out what the gateway has: nothing to ask for.
  say(next - 1);
  for (int i = 0; i < 80; ++i) {
    exchange.turn();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(exchange.connection->asked_again(), 0U);
  // It says it has put out three more, and they do not come: the gateway asks for them.
  say(next + 2);
  ASSERT_TRUE(eventually([&] {
    exchange.turn();
    return exchange.connection->asked_again() >= 1;
  }));
  // The publisher in this test put out no such updates; when an engine has, the answer brings
  // them (the test above).
  EXPECT_EQ(exchange.connection->market_data_stream(kMarket).next, next);
}

}  // namespace
}  // namespace dse::gateway
