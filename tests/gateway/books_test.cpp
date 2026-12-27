#include "dse/gateway/books.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <random>
#include <ranges>
#include <string>
#include <vector>

#include "dse/dds/follower.hpp"

// § Gateway, market-data fan-out: the gateway's book of each symbol, from an
// engine's snapshots and its market-data stream (§ Messaging).

namespace dse::gateway {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::uint16_t kMarket = 1;

wire::MarketDataUpdate update_of(std::uint64_t seq, const char* symbol) {
  wire::MarketDataUpdate update;
  update.market_id(kMarket);
  update.stream_seq(seq);
  update.market_seq(seq);
  update.symbol(symbol);
  return update;
}

wire::MarketDataUpdate level(std::uint64_t seq, const char* symbol, wire::Side side,
                             std::int64_t price, std::int64_t quantity, std::uint32_t orders = 1) {
  wire::LevelChange change;
  change.side(side);
  change.price(price);
  change.quantity(quantity);
  change.order_count(orders);
  wire::MarketDataUpdate update = update_of(seq, symbol);
  update.body().level(change);
  return update;
}

wire::MarketDataUpdate statistics(std::uint64_t seq, const char* symbol, std::int64_t upper_band) {
  wire::Statistics said;
  said.upper_band(upper_band);
  wire::MarketDataUpdate update = update_of(seq, symbol);
  update.body().statistics(said);
  return update;
}

/// A book as an engine would send it: one chunk for every 128 levels.
std::vector<wire::BookSnapshot> snapshot_of(const char* symbol, std::uint64_t seq,
                                            const std::vector<BookLevel>& bids,
                                            const std::vector<BookLevel>& asks,
                                            std::uint64_t id = 1,
                                            const wire::Statistics& said = {}) {
  std::vector<wire::LevelChange> levels;
  const auto add = [&](const std::vector<BookLevel>& side, wire::Side which) {
    for (const BookLevel& from : side) {
      wire::LevelChange change;
      change.side(which);
      change.price(from.price);
      change.quantity(from.quantity);
      change.order_count(from.orders);
      levels.push_back(change);
    }
  };
  add(bids, wire::Side::BUY);
  add(asks, wire::Side::SELL);
  const std::size_t per_chunk = wire::SNAPSHOT_LEVELS_PER_CHUNK;
  const std::size_t count = levels.empty() ? 1 : (levels.size() + per_chunk - 1) / per_chunk;
  std::vector<wire::BookSnapshot> chunks;
  for (std::size_t i = 0; i < count; ++i) {
    wire::BookSnapshot chunk;
    chunk.market_id(kMarket);
    chunk.symbol(symbol);
    chunk.md_stream_seq(seq);
    chunk.snapshot_id(id);
    chunk.chunk(static_cast<std::uint32_t>(i));
    chunk.chunk_count(static_cast<std::uint32_t>(count));
    chunk.phase(wire::Phase::CONTINUOUS);
    chunk.statistics(said);
    const std::size_t from = i * per_chunk;
    const std::size_t to = std::min(levels.size(), from + per_chunk);
    for (std::size_t at = from; at < to; ++at) {
      chunk.levels().push_back(levels[at]);
    }
    chunks.push_back(chunk);
  }
  return chunks;
}

void give(Books& books, const std::vector<wire::BookSnapshot>& chunks) {
  for (const wire::BookSnapshot& chunk : chunks) {
    books.snapshot(chunk);
  }
}

/// What a subscriber was told.
struct Told : BookEvents {
  void updated(const Book& book, const wire::MarketDataUpdate& update) override {
    updates.emplace_back(std::string{book.symbol.c_str()}, update.stream_seq());
  }
  void replaced(const Book& book) override { replacements.emplace_back(book.symbol.c_str()); }

  std::vector<std::pair<std::string, std::uint64_t>> updates;
  std::vector<std::string> replacements;
};

TEST(Books, ABookIsWholeFromASnapshotThatHasEverythingBeforeTheStreamWasJoined) {
  Told told;
  Books books(&told);
  // The stream is joined at update 10. What comes before a snapshot is kept.
  books.resume(kMarket, 10);
  books.update(level(10, "QUILO", wire::Side::BUY, 990'000, 100));
  books.update(level(11, "QUILO", wire::Side::SELL, 1'010'000, 70));
  const Book* book = books.find(symbol_key("QUILO"));
  ASSERT_NE(book, nullptr);
  EXPECT_FALSE(book->whole);
  EXPECT_THAT(told.updates, IsEmpty());

  // A snapshot of update 8 does not have update 9, which was never seen: it is of no use.
  give(books, snapshot_of("QUILO", 8, {{.price = 980'000, .quantity = 5, .orders = 1}}, {}));
  EXPECT_FALSE(book->whole);
  // One of update 10 has it and update 10; update 11 is applied on top.
  give(books, snapshot_of("QUILO", 10,
                          {{.price = 990'000, .quantity = 100, .orders = 1},
                           {.price = 980'000, .quantity = 5, .orders = 1}},
                          {{.price = 1'020'000, .quantity = 30, .orders = 2}}));
  EXPECT_TRUE(book->whole);
  EXPECT_THAT(book->bids, ElementsAre(BookLevel{990'000, 100, 1}, BookLevel{980'000, 5, 1}));
  EXPECT_THAT(book->asks, ElementsAre(BookLevel{1'010'000, 70, 1}, BookLevel{1'020'000, 30, 2}));
  EXPECT_EQ(book->phase, wire::Phase::CONTINUOUS);
  EXPECT_THAT(told.replacements, ElementsAre("QUILO"));
  EXPECT_EQ(books.whole(), 1U);

  // From here every update is applied and told.
  books.update(level(12, "QUILO", wire::Side::BUY, 990'000, 0, 0));
  books.update(level(13, "QUILO", wire::Side::BUY, 985'000, 40, 3));
  EXPECT_THAT(book->bids, ElementsAre(BookLevel{985'000, 40, 3}, BookLevel{980'000, 5, 1}));
  EXPECT_THAT(told.updates, ElementsAre(std::pair{std::string{"QUILO"}, std::uint64_t{12}},
                                        std::pair{std::string{"QUILO"}, std::uint64_t{13}}));
  EXPECT_EQ(books.disagreements(), 0U);
}

TEST(Books, EachSideIsKeptFromItsBestPrice) {
  Books books;
  books.resume(kMarket, 1);
  give(books, snapshot_of("QUILO", 0, {}, {}));
  std::uint64_t seq = 0;
  for (const std::int64_t price : {100, 300, 200, 250, 50}) {
    books.update(level(++seq, "QUILO", wire::Side::BUY, price, price));
    books.update(level(++seq, "QUILO", wire::Side::SELL, 1000 + price, price));
  }
  const Book& book = *books.find(symbol_key("QUILO"));
  EXPECT_THAT(book.bids,
              ElementsAre(BookLevel{300, 300, 1}, BookLevel{250, 250, 1}, BookLevel{200, 200, 1},
                          BookLevel{100, 100, 1}, BookLevel{50, 50, 1}));
  EXPECT_THAT(book.asks,
              ElementsAre(BookLevel{1050, 50, 1}, BookLevel{1100, 100, 1}, BookLevel{1200, 200, 1},
                          BookLevel{1250, 250, 1}, BookLevel{1300, 300, 1}));
  // A price that is there is changed where it is; one that is not there cannot be taken away.
  books.update(level(++seq, "QUILO", wire::Side::BUY, 250, 7, 2));
  books.update(level(++seq, "QUILO", wire::Side::BUY, 260, 0, 0));
  books.update(level(++seq, "QUILO", wire::Side::SELL, 1050, 0, 0));
  EXPECT_EQ(book.bids[1], (BookLevel{250, 7, 2}));
  EXPECT_EQ(book.bids.size(), 5U);
  EXPECT_EQ(book.asks.front(), (BookLevel{1100, 100, 1}));
}

TEST(Books, ASnapshotOfManyLevelsComesInChunksAndOneWithAChunkMissingIsNotUsed) {
  Books books;
  books.resume(kMarket, 1);
  std::vector<BookLevel> bids;
  std::vector<BookLevel> asks;
  for (std::int64_t i = 0; i < 200; ++i) {
    bids.push_back({.price = 10'000 - i, .quantity = 10 + i, .orders = 1});
    asks.push_back({.price = 10'001 + i, .quantity = 20 + i, .orders = 2});
  }
  std::vector<wire::BookSnapshot> chunks = snapshot_of("QUILO", 0, bids, asks, 5);
  ASSERT_EQ(chunks.size(), 4U);
  // The second chunk is lost.
  books.snapshot(chunks[0]);
  books.snapshot(chunks[2]);
  books.snapshot(chunks[3]);
  EXPECT_EQ(books.whole(), 0U);
  // The next snapshot arrives whole.
  chunks = snapshot_of("QUILO", 0, bids, asks, 6);
  give(books, chunks);
  const Book& book = *books.find(symbol_key("QUILO"));
  ASSERT_TRUE(book.whole);
  EXPECT_EQ(book.bids, bids);
  EXPECT_EQ(book.asks, asks);
}

TEST(Books, WhenTheStreamLosesUpdatesTheBooksWaitForANewSnapshot) {
  Told told;
  Books books(&told);
  books.resume(kMarket, 1);
  give(books, snapshot_of("QUILO", 0, {}, {}));
  give(books, snapshot_of("NIGHT", 0, {}, {}));
  books.update(level(1, "QUILO", wire::Side::BUY, 500, 10));
  EXPECT_EQ(books.whole(), 2U);
  // Updates 2 to 40 are gone for good: the stream goes on at 41.
  books.resume(kMarket, 41);
  EXPECT_EQ(books.whole(), 0U);
  books.update(level(41, "QUILO", wire::Side::BUY, 510, 4));
  give(books, snapshot_of("QUILO", 39, {{.price = 500, .quantity = 10, .orders = 1}}, {}, 2));
  EXPECT_EQ(books.whole(), 0U) << "it does not have update 40";
  give(books, snapshot_of("QUILO", 40, {{.price = 505, .quantity = 9, .orders = 1}}, {}, 3));
  const Book& book = *books.find(symbol_key("QUILO"));
  EXPECT_TRUE(book.whole);
  EXPECT_THAT(book.bids, ElementsAre(BookLevel{510, 4, 1}, BookLevel{505, 9, 1}));
  EXPECT_FALSE(books.find(symbol_key("NIGHT"))->whole);
  EXPECT_THAT(told.replacements, ElementsAre("QUILO", "NIGHT", "QUILO"));
}

TEST(Books, ASnapshotOfTheUpdateTheStreamIsAtMustBeTheBook) {
  Told told;
  Books books(&told);
  books.resume(kMarket, 1);
  give(books, snapshot_of("QUILO", 0, {}, {}));
  books.update(level(1, "QUILO", wire::Side::BUY, 500, 10));
  books.update(level(2, "NIGHT", wire::Side::BUY, 70, 1));
  // As it is: nothing happens. Snapshots of other updates say nothing about it.
  give(books, snapshot_of("QUILO", 2, {{.price = 500, .quantity = 10, .orders = 1}}, {}, 2));
  give(books, snapshot_of("QUILO", 1, {}, {}, 3));
  give(books, snapshot_of("QUILO", 9, {}, {}, 4));
  EXPECT_EQ(books.disagreements(), 0U);
  // Otherwise: it is counted, and the engine's word is taken.
  give(books, snapshot_of("QUILO", 2, {{.price = 500, .quantity = 11, .orders = 1}}, {}, 5));
  EXPECT_EQ(books.disagreements(), 1U);
  EXPECT_THAT(books.find(symbol_key("QUILO"))->bids, ElementsAre(BookLevel{500, 11, 1}));
  EXPECT_THAT(told.replacements, ElementsAre("QUILO", "QUILO"));
}

TEST(Books, ThePhaseIsEveryBooksOfTheMarketAndTheBandIsKnownBeforeTheBookIsWhole) {
  Told told;
  Books books(&told);
  books.resume(kMarket, 1);
  books.update(statistics(1, "QUILO", 1'100'000));
  const Book& quilo = *books.find(symbol_key("QUILO"));
  EXPECT_FALSE(quilo.whole);
  EXPECT_EQ(quilo.upper_band, 1'100'000);

  give(books, snapshot_of("NIGHT", 1, {}, {}));
  wire::PhaseChange change;
  change.phase(wire::Phase::CLOSING_CALL);
  wire::MarketDataUpdate phase = update_of(2, "");
  phase.body().phase(change);
  books.update(phase);
  EXPECT_EQ(quilo.phase, wire::Phase::CLOSING_CALL);
  EXPECT_EQ(books.find(symbol_key("NIGHT"))->phase, wire::Phase::CLOSING_CALL);
  // Only a book that is whole is told of.
  EXPECT_THAT(told.updates, ElementsAre(std::pair{std::string{"NIGHT"}, std::uint64_t{2}}));
  EXPECT_EQ(books.find(symbol_key("NOSUCH")), nullptr);
}

TEST(Books, OfASnapshotsPhaseAndTheStreamsTheNewerHolds) {
  Told told;
  Books books(&told);
  const auto phase_is = [&](std::uint64_t seq, wire::Phase phase) {
    wire::PhaseChange change;
    change.phase(phase);
    wire::MarketDataUpdate update = update_of(seq, "");
    update.body().phase(change);
    books.update(update);
  };
  const auto snapshot = [&](const char* symbol, std::uint64_t seq, wire::Phase phase) {
    std::vector<wire::BookSnapshot> chunks = snapshot_of(symbol, seq, {}, {});
    for (wire::BookSnapshot& chunk : chunks) {
      chunk.phase(phase);
      books.snapshot(chunk);
    }
  };
  snapshot("QUILO", 1, wire::Phase::PRE_OPEN);
  books.resume(kMarket, 5);
  phase_is(5, wire::Phase::CONTINUOUS);
  // Made before the market opened, and here after it: the market is open.
  snapshot("QUILO", 4, wire::Phase::PRE_OPEN);
  const Book& quilo = *books.find(symbol_key("QUILO"));
  EXPECT_TRUE(quilo.whole);
  EXPECT_EQ(quilo.phase, wire::Phase::CONTINUOUS);
  // Its engine was away and has begun its stream anew: what it says now holds, and not what was
  // said under a higher number before.
  books.resume(kMarket, 1);
  snapshot("QUILO", 2, wire::Phase::CLOSING_CALL);
  EXPECT_TRUE(quilo.whole);
  EXPECT_EQ(quilo.phase, wire::Phase::CLOSING_CALL);
}

/// A market as its engine has it, for the test below: the truth, the stream
/// that led to it, and snapshots of it.
struct Engine {
  static constexpr std::array<const char*, 3> kSymbols{"QUILO", "NIGHT", "TESTA"};

  explicit Engine(std::uint32_t seed) : random(seed) {}

  using Side = std::map<std::int64_t, BookLevel>;
  struct Truth {
    Side bids;
    Side asks;
  };

  /// The next update: a level of some book set to something, often nothing.
  wire::MarketDataUpdate next() {
    const std::size_t which = random() % kSymbols.size();
    const bool bid = random() % 2 == 0;
    // The first symbol's book is deep enough for a snapshot of several chunks.
    const std::int64_t price = 1000 + static_cast<std::int64_t>(random() % (which == 0 ? 400 : 12));
    const std::int64_t quantity =
        random() % 4 == 0 ? 0 : 1 + static_cast<std::int64_t>(random() % 500);
    Side& side = bid ? truth.at(which).bids : truth.at(which).asks;
    if (quantity == 0) {
      side.erase(price);
    } else {
      side[price] = {.price = price, .quantity = quantity, .orders = 1};
    }
    sent.push_back(level(sent.size() + 1, kSymbols.at(which),
                         bid ? wire::Side::BUY : wire::Side::SELL, price, quantity));
    return sent.back();
  }

  [[nodiscard]] std::vector<wire::BookSnapshot> snapshot(std::size_t which) {
    std::vector<BookLevel> bids;
    std::vector<BookLevel> asks;
    for (const auto& [price, level] : std::views::reverse(truth.at(which).bids)) {
      bids.push_back(level);
    }
    for (const auto& [price, level] : truth.at(which).asks) {
      asks.push_back(level);
    }
    return snapshot_of(kSymbols.at(which), sent.size(), bids, asks, ++snapshots);
  }

  std::mt19937 random;
  std::array<Truth, 3> truth;
  std::vector<wire::MarketDataUpdate> sent;
  std::uint64_t snapshots = 0;
};

TEST(Books, WhatAnEngineThatBeganAnewSaysIsNotPutIntoTheBooksOfBefore) {
  Told told;
  Books books(&told);
  dds::Follower<wire::MarketDataUpdate> stream{{.held_limit = 64}};
  const auto apply = [&](const wire::MarketDataUpdate& update) { books.update(update); };
  const auto say = [&](std::uint64_t seq, wire::Side side, std::int64_t price) {
    stream.arrive(seq, level(seq, "QUILO", side, price, 100), apply);
  };
  stream.join_at(1);
  books.resume(kMarket, 1);
  give(books, snapshot_of("QUILO", 0, {}, {}));
  say(1, wire::Side::BUY, 274'000);
  told.updates.clear();
  told.replacements.clear();
  // Its journal was lost with every order, and its numbers go on far above the old ones. The first
  // offer is below what was bid before.
  constexpr std::uint64_t kAnew = 5'000;
  say(kAnew, wire::Side::SELL, 270'700);
  ASSERT_TRUE(stream.ask(1, 0).has_value());
  stream.out_of_window(1, kAnew, [&] { books.resume(kMarket, kAnew); }, apply);
  // Nobody is told of a book with both in it, and the next snapshot is the book.
  EXPECT_THAT(told.updates, IsEmpty());
  give(books, snapshot_of("QUILO", kAnew, {}, {{.price = 270'700, .quantity = 100, .orders = 1}}));
  EXPECT_THAT(told.updates, IsEmpty());
  EXPECT_THAT(told.replacements, ElementsAre("QUILO"));
  const Book& book = *books.find(symbol_key("QUILO"));
  EXPECT_TRUE(book.whole);
  EXPECT_THAT(book.bids, IsEmpty());
  ASSERT_EQ(book.asks.size(), 1U);
  EXPECT_EQ(book.asks.front().price, 270'700);
}

TEST(Books, WhateverIsLostOnTheWayTheBooksEndAsTheEnginesAre) {
  // What the runs went through, so that the test is known to have tried what it says.
  std::uint64_t beyond_the_window = 0;
  std::uint64_t asked_again = 0;
  std::uint64_t books_lost = 0;
  for (std::uint32_t run = 0; run < 40; ++run) {
    Engine engine(20261202 + run);
    dds::Follower<wire::MarketDataUpdate> stream{{.held_limit = 64}};
    Books books;
    // The engine keeps the last 300 updates for those who ask again.
    constexpr std::uint64_t kWindow = 300;
    std::uint64_t request = 0;
    std::int64_t now = 0;
    const auto apply = [&](const wire::MarketDataUpdate& update) { books.update(update); };
    const auto follow_up = [&](unsigned loss, std::uint64_t known_last) {
      const auto range = stream.ask(request + 1, now, known_last);
      if (!range) {
        return;
      }
      ++request;
      ++asked_again;
      const std::uint64_t oldest =
          engine.sent.size() > kWindow ? engine.sent.size() - kWindow + 1 : 1;
      if (range->first < oldest) {
        const auto lost = [&] {
          ++beyond_the_window;
          books_lost += books.whole();
          books.resume(kMarket, oldest);
        };
        stream.out_of_window(request, oldest, lost, apply);
        return;
      }
      for (std::uint64_t seq = range->first; seq <= range->last && seq <= engine.sent.size();
           ++seq) {
        if (engine.random() % 100 >= loss) {
          stream.arrive(seq, engine.sent[seq - 1], apply);
        }
      }
      stream.done(request);
    };
    const std::uint32_t steps = 3000;
    for (std::uint32_t step = 0; step < steps; ++step) {
      const wire::MarketDataUpdate update = engine.next();
      // Now and then the network loses a stretch of several hundred updates.
      const bool outage = (step / 500) % 2 == 1 && step % 500 < 350;
      if (!outage && engine.random() % 100 >= 10) {
        if (!stream.joined()) {
          stream.join_at(update.stream_seq());
          books.resume(kMarket, update.stream_seq());
        }
        stream.arrive(update.stream_seq(), update, apply);
      }
      now += 300'000'000;
      follow_up(10, 0);
      // A snapshot of one book, some of whose chunks are lost.
      if (step % 7 == 0) {
        for (const wire::BookSnapshot& chunk : engine.snapshot(step / 7 % 3)) {
          if (engine.random() % 100 >= 15) {
            books.snapshot(chunk);
          }
        }
      }
    }
    // The engine goes quiet; what it last sent is known, and its snapshots go on.
    for (int turn = 0; turn < 200; ++turn) {
      now += 1'000'000'000;
      follow_up(0, engine.sent.size());
      give(books, engine.snapshot(static_cast<std::size_t>(turn) % 3));
    }
    ASSERT_EQ(stream.next(), engine.sent.size() + 1) << "run " << run;
    ASSERT_EQ(books.whole(), 3U) << "run " << run;
    EXPECT_EQ(books.disagreements(), 0U) << "run " << run;
    for (std::size_t which = 0; which < 3; ++which) {
      const Book& book = *books.find(symbol_key(Engine::kSymbols.at(which)));
      std::vector<BookLevel> bids;
      std::vector<BookLevel> asks;
      for (const auto& [price, level] : std::views::reverse(engine.truth.at(which).bids)) {
        bids.push_back(level);
      }
      for (const auto& [price, level] : engine.truth.at(which).asks) {
        asks.push_back(level);
      }
      ASSERT_EQ(book.bids, bids) << "run " << run << " symbol " << which;
      ASSERT_EQ(book.asks, asks) << "run " << run << " symbol " << which;
    }
  }
  EXPECT_GT(beyond_the_window, 40U);
  EXPECT_GT(books_lost, 40U) << "books that were whole had to be made anew";
  EXPECT_GT(asked_again, 4000U);
}

}  // namespace
}  // namespace dse::gateway
