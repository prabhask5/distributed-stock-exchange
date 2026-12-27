#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dds_loopback.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/recorder.hpp"
#include "dse/engine/publisher.hpp"
#include "support.hpp"

// § Messaging and § Data service with the engine's real publisher on real Fast DDS: the data
// service keeps every execution report exactly once, whatever it misses on
// the way: what was published before it listened, while it was down, in a
// gap, or more than one answer holds.

namespace dse::data {
namespace {

using dse::test::DdsLoopback;
using dse::test::eventually;
using test::Scratch;

constexpr std::uint16_t kMarket = 3;
constexpr std::int64_t kPrice = 480'000;

/// An engine's publisher, fed by the test, and the data service's database.
struct Exchange {
  explicit Exchange(std::size_t window = 100'000)
      : engine(loopback.join("engine")), store(std::move(*Store::open(scratch.file()))) {
    const std::array<engine::Publisher::Market, 1> markets{engine::Publisher::Market{
        .market_id = kMarket, .retransmit_window = window, .snapshot_interval = 0}};
    publisher = engine::Publisher::create(*engine, markets, {&outputs}).value();
  }

  /// A recorder on the database, as the data service has one; polled by `settle`.
  void start_recorder(std::chrono::milliseconds sweep = std::chrono::milliseconds(200)) {
    service = loopback.join("data-service");
    recorder = Recorder::create(*service, *store,
                                {.markets = {kMarket},
                                 .requester_id = 900,
                                 .retry = std::chrono::milliseconds(300),
                                 .sweep = sweep})
                   .value();
    ASSERT_TRUE(eventually([&] {
      const engine::Publisher::Readers readers = publisher->readers(kMarket);
      return recorder->connected() && readers.reports == 1 && readers.market_data == 1 &&
             readers.replies == 1;
    }));
  }

  void stop_recorder() {
    recorder.reset();
    service.reset();
    store->flush();
  }

  /// The outputs of one trade between accounts 1 (buys) and 2: two reports, a print, statistics.
  [[nodiscard]] std::array<engine::OutputRecord, 4> a_trade() {
    ++trades;
    engine::Report buy;
    buy.gateway_id = 7;
    buy.account_id = 1;
    buy.order_id = 1'000 + trades;
    buy.client_order_id = trades;
    buy.exec_type = engine::ExecType::trade;
    buy.order_status = engine::OrderStatus::filled;
    buy.symbol = engine::Symbol("QUILO");
    buy.side = engine::Side::buy;
    buy.quantity = 10;
    buy.last_quantity = 10;
    buy.last_price = kPrice;
    buy.cumulative_quantity = 10;
    buy.trade_id = trades;
    engine::Report sell = buy;
    sell.gateway_id = 8;
    sell.account_id = 2;
    sell.order_id = 2'000 + trades;
    sell.side = engine::Side::sell;
    engine::Statistics statistics;
    statistics.symbol = engine::Symbol("QUILO");
    statistics.last = kPrice;
    statistics.previous_close = 470'000;
    const std::int64_t time = 1'000 + static_cast<std::int64_t>(trades);
    return {{{.timestamp = time, .market_id = kMarket, .body = buy},
             {.timestamp = time, .market_id = kMarket, .body = sell},
             {.timestamp = time,
              .market_id = kMarket,
              .body = engine::Trade{.symbol = engine::Symbol("QUILO"),
                                    .trade_id = trades,
                                    .price = kPrice,
                                    .quantity = 10,
                                    .aggressor = engine::Side::buy}},
             {.timestamp = time, .market_id = kMarket, .body = statistics}}};
  }

  /// Publishes `count` trades.
  void trade(std::uint64_t count) {
    for (std::uint64_t i = 0; i < count; ++i) {
      for (const engine::OutputRecord& output : a_trade()) {
        ASSERT_TRUE(outputs.try_push(output));
      }
      publisher->poll();
    }
  }

  /// `count` trades that the engine numbers and keeps but that reach no
  /// reader: what a consumer misses in the middle of a stream.
  void trade_unseen(std::uint64_t count) {
    for (std::uint64_t i = 0; i < count; ++i) {
      for (const engine::OutputRecord& output : a_trade()) {
        publisher->replayed(output);
      }
    }
  }

  /// Runs the engine's publisher and the recorder until the database holds
  /// `reports` execution reports and, of the market data, the print of every trade.
  [[nodiscard]] bool settle(std::int64_t reports) {
    return eventually([&] {
      // As the engine's publisher thread does: until there is nothing to do.
      // An answer goes out a slice to a turn.
      while (publisher->poll() != 0) {
      }
      now += 20'000'000;
      recorder->poll(now);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      if (recorder->next_report(kMarket) != static_cast<std::uint64_t>(reports) + 1) {
        return false;
      }
      store->flush();
      return count("executions") == reports && count("trades") == static_cast<std::int64_t>(trades);
    });
  }

  [[nodiscard]] std::int64_t count(const std::string& table) const {
    return store->read([&](Database& database) {
      auto rows = database.prepare("SELECT COUNT(*) FROM " + table);
      EXPECT_EQ(rows->step(), true);
      return rows->integer(0);
    });
  }

  /// Every report once, in order, the ledger consistent, and the two accounts where `n` trades put
  /// them.
  void expect_exactly(std::uint64_t n) const {
    const auto trades_done = static_cast<std::int64_t>(n);
    EXPECT_EQ(count("executions"), 2 * trades_done);
    store->read([&](Database& database) {
      auto seqs = database.prepare(
          "SELECT COUNT(*), MIN(report_seq), MAX(report_seq), COUNT(DISTINCT trade_id)"
          " FROM executions");
      EXPECT_EQ(seqs->step(), true);
      EXPECT_EQ(seqs->integer(1), trades_done == 0 ? 0 : 1);
      EXPECT_EQ(seqs->integer(2), 2 * trades_done);
      EXPECT_EQ(seqs->integer(3), trades_done);
      EXPECT_EQ(cash_of(database, 1), -trades_done * 10 * kPrice);
      EXPECT_EQ(cash_of(database, 2), trades_done * 10 * kPrice);
      if (trades_done != 0) {
        EXPECT_EQ(*positions_of(database, 1),
                  (std::vector<Position>{{"QUILO", 10 * trades_done, 10 * trades_done * kPrice}}));
      }
      EXPECT_EQ(ledger_is_consistent(database), true);
      EXPECT_EQ(applied_to(database, kMarket)->report_seq, 2 * trades_done);
      return 0;
    });
  }

  Scratch scratch;
  DdsLoopback loopback;
  std::unique_ptr<dds::Participant> engine;
  engine::SpscRing<engine::OutputRecord> outputs{1 << 16};
  std::unique_ptr<engine::Publisher> publisher;
  std::unique_ptr<Store> store;
  std::unique_ptr<dds::Participant> service;
  std::unique_ptr<Recorder> recorder;
  std::uint64_t trades = 0;
  std::int64_t now = 0;
};

TEST(Recorder, KeepsEveryReportPrintAndLastPriceAsTheyArePublished) {
  Exchange exchange;
  exchange.start_recorder();
  exchange.trade(50);
  ASSERT_TRUE(exchange.settle(100));
  exchange.expect_exactly(50);
  EXPECT_EQ(exchange.count("trades"), 50);
  EXPECT_EQ(exchange.count("orders"), 100);
  exchange.store->read([](Database& database) {
    auto prices = database.prepare("SELECT last, previous_close FROM last_prices");
    EXPECT_EQ(prices->step(), true);
    EXPECT_EQ(prices->integer(0), kPrice);
    EXPECT_EQ(prices->integer(1), 470'000);
    auto report = database.prepare(
        "SELECT gateway_id, account_id, symbol, side, last_price, last_quantity, time, market_seq,"
        " stream_seq FROM executions WHERE report_seq = 4");
    EXPECT_EQ(report->step(), true);
    EXPECT_EQ(report->integer(0), 8) << "the second trade's sale, through gateway 8";
    EXPECT_EQ(report->integer(1), 2);
    EXPECT_EQ(report->text(2), "QUILO");
    EXPECT_EQ(report->integer(3), 1);
    EXPECT_EQ(report->integer(4), kPrice);
    EXPECT_EQ(report->integer(5), 10);
    EXPECT_EQ(report->integer(6), 1'002);
    EXPECT_EQ(report->integer(7), 6) << "the market's sixth output";
    EXPECT_EQ(report->integer(8), 2) << "gateway 8's second report";
    return 0;
  });
  EXPECT_EQ(exchange.recorder->counters().lost_reports, 0U);
}

TEST(Recorder, AsksForWhatWasPublishedBeforeItListened) {
  Exchange exchange;
  exchange.trade(30);  // nobody reads: gone from the wire, kept by the engine
  exchange.start_recorder();
  exchange.trade(5);
  ASSERT_TRUE(exchange.settle(70));
  exchange.expect_exactly(35);
  EXPECT_EQ(exchange.count("trades"), 35);
  EXPECT_GE(exchange.recorder->counters().requests, 2U);
}

TEST(Recorder, GoesOnAfterARestartFromWhereTheDatabaseIsWithoutCountingTwice) {
  Exchange exchange;
  exchange.start_recorder();
  exchange.trade(20);
  ASSERT_TRUE(exchange.settle(40));
  exchange.stop_recorder();

  exchange.trade(15);  // published while the data service is down
  exchange.start_recorder();
  ASSERT_TRUE(exchange.settle(70));
  exchange.expect_exactly(35);
  // And a second restart with nothing missed changes nothing.
  exchange.stop_recorder();
  exchange.start_recorder();
  exchange.trade(1);
  ASSERT_TRUE(exchange.settle(72));
  exchange.expect_exactly(36);
  EXPECT_EQ(exchange.count("trades"), 36);
}

TEST(Recorder, AGapInTheMiddleIsFilledBeforeWhatCameAfterItIsApplied) {
  Exchange exchange;
  exchange.start_recorder(std::chrono::hours(1));  // no sweep: the gap itself must be noticed
  exchange.trade(10);
  ASSERT_TRUE(exchange.settle(20));
  exchange.trade_unseen(7);
  exchange.trade(3);
  ASSERT_TRUE(exchange.settle(40));
  exchange.expect_exactly(20);
  // In order in the database too: the order of the row ids of a table without one is its key,
  // so check the times instead, which the test made rise with the trades.
  exchange.store->read([](Database& database) {
    auto unordered = database.prepare(
        "SELECT COUNT(*) FROM executions a JOIN executions b ON b.report_seq = a.report_seq + 1"
        " WHERE b.time < a.time");
    EXPECT_EQ(unordered->step(), true);
    EXPECT_EQ(unordered->integer(0), 0);
    return 0;
  });
  EXPECT_EQ(exchange.count("trades"), 20);
}

TEST(Recorder, TheEndOfAStreamThatNothingFollowedIsFoundByAskingNowAndThen) {
  Exchange exchange;
  exchange.start_recorder(std::chrono::milliseconds(100));
  exchange.trade(4);
  ASSERT_TRUE(exchange.settle(8));
  // The last trades reach no reader and nothing comes after them to show it.
  exchange.trade_unseen(6);
  ASSERT_TRUE(exchange.settle(20));
  exchange.expect_exactly(10);
}

// An engine that is there and answers nothing for a while is one that does not know this reader.
TEST(Recorder, KnowsThatAnEngineItIsMatchedWithHasNotAnsweredForAWhile) {
  Exchange exchange;
  exchange.start_recorder();
  exchange.trade(4);
  ASSERT_TRUE(exchange.settle(8));
  constexpr std::chrono::seconds kAWhile{15};
  EXPECT_FALSE(exchange.recorder->unheard(exchange.now, kAWhile));
  // The recorder goes on asking now and then; the engine's publisher does not get a turn.
  const std::int64_t began = exchange.now;
  while (exchange.now - began < std::chrono::nanoseconds(kAWhile).count()) {
    EXPECT_FALSE(exchange.recorder->unheard(exchange.now, kAWhile));
    exchange.now += 1'000'000'000;
    exchange.recorder->poll(exchange.now);
  }
  exchange.now += 6'000'000'000;
  exchange.recorder->poll(exchange.now);
  EXPECT_TRUE(exchange.recorder->unheard(exchange.now, kAWhile));
  // One answer, and all is well.
  exchange.trade(1);
  ASSERT_TRUE(exchange.settle(10));
  EXPECT_TRUE(eventually([&] {
    exchange.publisher->poll();
    exchange.recorder->poll(exchange.now);
    return !exchange.recorder->unheard(exchange.now, kAWhile);
  }));
}

TEST(Recorder, MoreThanOneAnswerHoldsIsFetchedAnswerByAnswer) {
  Exchange exchange;
  exchange.trade_unseen(5'000);  // 10,000 reports; an answer is at most 4,096
  exchange.start_recorder(std::chrono::hours(1));
  ASSERT_TRUE(exchange.settle(10'000));
  exchange.expect_exactly(5'000);
  EXPECT_EQ(exchange.count("trades"), 5'000);
  EXPECT_GE(exchange.recorder->counters().requests, 3U);
}

TEST(Recorder, WhatTheEngineNoLongerKeepsIsCountedAsLostAndTheRestIsKept) {
  Exchange exchange(40);  // the engine keeps 40 outputs of each stream
  exchange.trade_unseen(100);
  exchange.start_recorder();
  ASSERT_TRUE(eventually([&] {
    exchange.publisher->poll();
    exchange.now += 20'000'000;
    exchange.recorder->poll(exchange.now);
    return exchange.recorder->next_report(kMarket) == 201 &&
           exchange.recorder->next_market_data(kMarket) == 201;
  }));
  exchange.store->flush();
  EXPECT_EQ(exchange.count("executions"), 40) << "reports 161 to 200";
  EXPECT_EQ(exchange.recorder->counters().lost_reports, 160U);
  EXPECT_GT(exchange.recorder->counters().lost_market_data, 0U);
  exchange.store->read([](Database& database) {
    EXPECT_EQ(applied_to(database, kMarket)->report_seq, 200);
    EXPECT_EQ(ledger_is_consistent(database), true);
    return 0;
  });
}

}  // namespace
}  // namespace dse::data
