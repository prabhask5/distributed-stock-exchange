#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>

#include "dse/engine/view.hpp"
#include "dse/engine/wire.hpp"

namespace dse::engine {
namespace {

using ::testing::ElementsAre;

constexpr std::array<Symbol, 2> kSymbols{Symbol("ACME"), Symbol("PENNY")};

OutputRecord level(Symbol symbol, Side side, Price price, Quantity quantity,
                   std::uint32_t order_count) {
  return {.timestamp = 77,
          .market_id = 3,
          .body = LevelUpdate{.symbol = symbol,
                              .price = price,
                              .quantity = quantity,
                              .order_count = order_count,
                              .side = side}};
}

TEST(View, LevelsAreKeptFromTheBestPriceOfEachSide) {
  MarketView view(3, kSymbols);
  const Symbol acme("ACME");
  for (const OutputRecord& update :
       {level(acme, Side::buy, 99'900, 10, 1), level(acme, Side::buy, 100'000, 20, 2),
        level(acme, Side::buy, 99'800, 30, 1), level(acme, Side::sell, 100'300, 5, 1),
        level(acme, Side::sell, 100'100, 15, 3), level(acme, Side::sell, 100'200, 25, 1)}) {
    view.apply(update);
  }
  const BookView& book = view.books()[0];
  EXPECT_THAT(book.bids, ElementsAre(ViewLevel{100'000, 20, 2}, ViewLevel{99'900, 10, 1},
                                     ViewLevel{99'800, 30, 1}));
  EXPECT_THAT(book.asks, ElementsAre(ViewLevel{100'100, 15, 3}, ViewLevel{100'200, 25, 1},
                                     ViewLevel{100'300, 5, 1}));
  EXPECT_TRUE(view.books()[1].bids.empty()) << "the other symbol's book is its own";
  EXPECT_EQ(view.timestamp(), 77);
}

TEST(View, AnUpdateReplacesItsLevelAndQuantityZeroRemovesIt) {
  MarketView view(3, kSymbols);
  const Symbol acme("ACME");
  view.apply(level(acme, Side::buy, 100'000, 20, 2));
  view.apply(level(acme, Side::buy, 99'900, 10, 1));
  view.apply(level(acme, Side::buy, 100'000, 5, 1));
  EXPECT_THAT(view.books()[0].bids,
              ElementsAre(ViewLevel{100'000, 5, 1}, ViewLevel{99'900, 10, 1}));
  view.apply(level(acme, Side::buy, 100'000, 0, 0));
  view.apply(level(acme, Side::buy, 98'000, 0, 0));  // a level it never had
  EXPECT_THAT(view.books()[0].bids, ElementsAre(ViewLevel{99'900, 10, 1}));
}

TEST(View, StatisticsHaltsAndThePhaseAreTheLastOnesPublished) {
  MarketView view(3, kSymbols);
  Statistics statistics;
  statistics.symbol = Symbol("PENNY");
  statistics.last = 5'100;
  statistics.limit_state = 1;
  view.apply({.timestamp = 5, .market_id = 3, .body = statistics});
  view.apply({.timestamp = 6,
              .market_id = 3,
              .body = HaltUpdate{.symbol = Symbol("PENNY"),
                                 .scheduled_reopen = 900,
                                 .reason = HaltReason::limit_state_pause}});
  view.apply({.timestamp = 7,
              .market_id = 3,
              .body = PhaseUpdate{.scheduled_end = 5'000, .phase = Phase::continuous}});
  EXPECT_EQ(view.books()[1].statistics, statistics);
  EXPECT_EQ(view.books()[1].halt, HaltReason::limit_state_pause);
  EXPECT_EQ(view.books()[1].reopen, 900);
  EXPECT_EQ(view.books()[0].halt, HaltReason::not_halted);
  EXPECT_EQ(view.phase(), Phase::continuous);
  EXPECT_EQ(view.phase_end(), 5'000);
}

TEST(View, WhatIsNotAboutABookItHasChangesNoBook) {
  MarketView view(3, kSymbols);
  view.apply(level(Symbol("OTHER"), Side::buy, 100'000, 20, 2));
  view.apply({.timestamp = 1, .market_id = 3, .body = Trade{.symbol = Symbol("ACME")}});
  view.apply({.timestamp = 2, .market_id = 3, .body = Indicative{.symbol = Symbol("ACME")}});
  view.apply({.timestamp = 3, .market_id = 3, .body = Report{}});
  for (const BookView& book : view.books()) {
    EXPECT_TRUE(book.bids.empty());
    EXPECT_TRUE(book.asks.empty());
  }
}

TEST(SnapshotChunks, ABookWithNoLevelsIsOneChunkThatStillSaysWhatTheMarketIsDoing) {
  MarketView view(3, kSymbols);
  Statistics statistics;
  statistics.symbol = Symbol("ACME");
  statistics.previous_close = 100'000;
  statistics.reference_price = 100'400;
  statistics.lower_band = 95'400;
  statistics.upper_band = 105'400;
  statistics.limit_state = 1;
  statistics.volume = 12;
  statistics.notional = 1'204'800;
  view.apply({.timestamp = 41, .market_id = 3, .body = statistics});
  view.apply({.timestamp = 42,
              .market_id = 3,
              .body = HaltUpdate{.symbol = Symbol("ACME"), .reason = HaltReason::administrative}});
  view.apply({.timestamp = 43,
              .market_id = 3,
              .body = PhaseUpdate{.scheduled_end = 9, .phase = Phase::closing_call}});
  const BookView& book = view.books()[0];
  ASSERT_EQ(snapshot_chunks(book), 1U);

  wire::BookSnapshot snapshot;
  to_wire(view, book, {.market_seq = 90, .md_stream_seq = 60, .snapshot_id = 5, .request_id = 17},
          0, snapshot);
  EXPECT_EQ(snapshot.market_id(), 3);
  EXPECT_STREQ(snapshot.symbol().c_str(), "ACME");
  EXPECT_EQ(snapshot.market_seq(), 90U);
  EXPECT_EQ(snapshot.md_stream_seq(), 60U);
  EXPECT_EQ(snapshot.timestamp(), 43);
  EXPECT_EQ(snapshot.snapshot_id(), 5U);
  EXPECT_EQ(snapshot.chunk(), 0U);
  EXPECT_EQ(snapshot.chunk_count(), 1U);
  EXPECT_EQ(snapshot.request_id(), 17U);
  EXPECT_EQ(snapshot.phase(), wire::Phase::CLOSING_CALL);
  EXPECT_EQ(snapshot.halt_reason(), wire::HaltReason::ADMINISTRATIVE);
  EXPECT_EQ(snapshot.statistics().previous_close(), 100'000);
  EXPECT_EQ(snapshot.statistics().reference_price(), 100'400);
  EXPECT_EQ(snapshot.statistics().lower_band(), 95'400);
  EXPECT_EQ(snapshot.statistics().upper_band(), 105'400);
  EXPECT_TRUE(snapshot.statistics().limit_state());
  EXPECT_EQ(snapshot.statistics().volume(), 12);
  EXPECT_EQ(snapshot.statistics().notional(), 1'204'800);
  EXPECT_TRUE(snapshot.levels().empty());
}

TEST(SnapshotChunks, ADeepBookIsCutIntoChunksBidsFirstEachSideFromItsBest) {
  MarketView view(3, kSymbols);
  const Symbol acme("ACME");
  // 200 bids below $10 and 100 offers from $10: 300 levels, 128 to a chunk.
  for (Price i = 0; i < 200; ++i) {
    view.apply(level(acme, Side::buy, 99'900 - (i * 100), 10 + i, 1));
  }
  for (Price i = 0; i < 100; ++i) {
    view.apply(level(acme, Side::sell, 100'000 + (i * 100), 20 + i, 2));
  }
  const BookView& book = view.books()[0];
  ASSERT_EQ(snapshot_chunks(book), 3U);

  std::vector<wire::LevelChange> all;
  wire::BookSnapshot snapshot;
  for (std::uint32_t chunk = 0; chunk < 3; ++chunk) {
    to_wire(view, book, {.market_seq = 300, .md_stream_seq = 300, .snapshot_id = 1}, chunk,
            snapshot);
    EXPECT_EQ(snapshot.chunk(), chunk);
    EXPECT_EQ(snapshot.chunk_count(), 3U);
    EXPECT_EQ(snapshot.snapshot_id(), 1U);
    EXPECT_EQ(snapshot.levels().size(), chunk < 2 ? 128U : 44U);
    all.insert(all.end(), snapshot.levels().begin(), snapshot.levels().end());
  }
  ASSERT_EQ(all.size(), 300U);
  for (std::size_t i = 0; i < 300; ++i) {
    const bool bid = i < 200;
    const auto n = static_cast<Price>(bid ? i : i - 200);
    EXPECT_EQ(all[i].side(), bid ? wire::Side::BUY : wire::Side::SELL) << i;
    EXPECT_EQ(all[i].price(), bid ? 99'900 - (n * 100) : 100'000 + (n * 100)) << i;
    EXPECT_EQ(all[i].quantity(), bid ? 10 + n : 20 + n) << i;
    EXPECT_EQ(all[i].order_count(), bid ? 1U : 2U) << i;
  }

  // A book of exactly one chunk's worth is one chunk.
  MarketView full(3, kSymbols);
  for (Price i = 0; i < 128; ++i) {
    full.apply(level(acme, Side::sell, 100'000 + (i * 100), 1, 1));
  }
  EXPECT_EQ(snapshot_chunks(full.books()[0]), 1U);
}

}  // namespace
}  // namespace dse::engine
