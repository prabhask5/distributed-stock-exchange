#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>

#include "dse/engine/book.hpp"

namespace dse::engine {
namespace {

TEST(Symbol, IsItsCharactersAndComparesAsOne) {
  EXPECT_EQ(Symbol("ACME"), Symbol("ACME"));
  EXPECT_NE(Symbol("ACME"), Symbol("ACMF"));
  EXPECT_STREQ(Symbol("ACME").text().data(), "ACME");
  EXPECT_STREQ(Symbol("EIGHTCHR").text().data(), "EIGHTCHR");
  EXPECT_EQ(Symbol("EIGHTCHRS"), Symbol("EIGHTCHR"));
  EXPECT_EQ(Symbol().key, 0U);
}

TEST(TickGrid, TheDefaultTableStepsAHundredthOfACentBelowADollarAndACentFromThere) {
  const TickGrid grid(make_instrument("ACME", 100'000));
  EXPECT_EQ(grid.index(1), 1);
  EXPECT_EQ(grid.index(9'999), 9'999);
  EXPECT_EQ(grid.index(10'000), 10'000);
  // Every valid price is one step from the next, across the change of tick too.
  EXPECT_EQ(grid.index(10'100), 10'001);
  EXPECT_EQ(grid.index(100'000), 10'000 + 900);
}

TEST(TickGrid, APriceOffTheTickOrOutOfRangeHasNoPosition) {
  const TickGrid grid(make_instrument("ACME", 100'000));
  EXPECT_FALSE(grid.index(0).has_value());
  EXPECT_FALSE(grid.index(-100).has_value());
  EXPECT_FALSE(grid.index(10'050).has_value());
  EXPECT_FALSE(grid.index(100'001).has_value());
  EXPECT_TRUE(grid.index(kMaxPrice).has_value());
  EXPECT_FALSE(grid.index(kMaxPrice + 100).has_value());
}

TEST(TickGrid, AnInstrumentMayHaveItsOwnTable) {
  Instrument instrument = make_instrument("NICKEL", 100'000);
  instrument.tick_table.at(0) = {.from_price = 0, .tick = 500};
  instrument.tick_rules = 1;
  const TickGrid grid(instrument);
  EXPECT_EQ(grid.index(500), 1);
  EXPECT_EQ(grid.index(100'000), 200);
  EXPECT_FALSE(grid.index(100'100).has_value());
  EXPECT_EQ(grid.index_at_or_below(100'499), 200);
}

TEST(OrderPool, HandsOutEveryOrderOnceAndReusesWhatIsReleased) {
  OrderPool pool(3);
  EXPECT_EQ(pool.capacity(), 3U);
  const Handle a = pool.allocate();
  const Handle b = pool.allocate();
  const Handle c = pool.allocate();
  EXPECT_THAT((std::vector{a, b, c}), ::testing::UnorderedElementsAre(1, 2, 3));
  EXPECT_EQ(pool.allocate(), kNone);
  EXPECT_EQ(pool.live(), 3U);

  pool[b].leaves = 7;
  pool.release(b);
  EXPECT_EQ(pool.live(), 2U);
  const Handle again = pool.allocate();
  EXPECT_EQ(again, b);
  EXPECT_EQ(pool[again].leaves, 0) << "a reused order starts empty";
}

// Against std::unordered_map, in a table small enough that probe sequences
// collide, wrap around the end, and are shifted back by every erase.
TEST(HandleTable, FindsWhatAMapFindsThroughInsertsAndErases) {
  constexpr std::uint32_t kOrders = 64;
  OrderPool pool(kOrders);
  HandleTable<ByOrderId> table(pool, kOrders);
  std::unordered_map<std::uint64_t, Handle> reference;
  std::mt19937_64 random(3);
  for (int step = 0; step < 20'000; ++step) {
    // Few distinct ids, so that most lookups are of ids that are or were there.
    const std::uint64_t id = 1 + (random() % 150);
    const auto found = reference.find(id);
    ASSERT_EQ(table.find(id), found == reference.end() ? kNone : found->second);
    if (found != reference.end() && random() % 2 == 0) {
      table.erase(found->second);
      pool.release(found->second);
      reference.erase(found);
    } else if (found == reference.end() && reference.size() < kOrders) {
      const Handle handle = pool.allocate();
      ASSERT_NE(handle, kNone);
      pool[handle].order_id = id;
      table.insert(handle);
      reference.emplace(id, handle);
    }
  }
  for (const auto& [id, handle] : reference) {
    EXPECT_EQ(table.find(id), handle);
  }
}

TEST(HandleTable, TheGatewaysIdIsOnlyUniqueWithItsGateway) {
  OrderPool pool(4);
  HandleTable<ByClientOrderId> table(pool, 4);
  const Handle first = pool.allocate();
  pool[first].gateway_id = 1;
  pool[first].client_order_id = 9;
  table.insert(first);
  const Handle second = pool.allocate();
  pool[second].gateway_id = 2;
  pool[second].client_order_id = 9;
  table.insert(second);
  EXPECT_EQ(table.find({1, 9}), first);
  EXPECT_EQ(table.find({2, 9}), second);
  EXPECT_EQ(table.find({3, 9}), kNone);
  table.erase(first);
  EXPECT_EQ(table.find({1, 9}), kNone);
  EXPECT_EQ(table.find({2, 9}), second);
}

/// The orders of a ladder in priority order, by walking it.
std::vector<Handle> walk(const Ladder& ladder, const OrderPool& pool) {
  std::vector<Handle> order;
  for (Handle handle = ladder.best(pool); handle != kNone; handle = ladder.after(pool, handle)) {
    order.push_back(handle);
  }
  return order;
}

// Random pushes and removals at positions inside the window, below it and
// above it, for both directions; after each, the walk must be the orders
// sorted by price (best first) then arrival, and every level must add up.
TEST(Ladder, WalksBestPriceFirstThenFirstComeAcrossTheWindowAndBothLists) {
  // One step per position: a price is its own position.
  Instrument instrument = make_instrument("UNIT", 5'000);
  instrument.tick_table.at(0) = {.from_price = 0, .tick = 1};
  instrument.tick_rules = 1;
  const TickGrid grid(instrument);
  constexpr std::int64_t kBase = 10'000;
  constexpr std::size_t kLevels = 4096;

  for (const bool best_is_lowest : {true, false}) {
    SCOPED_TRACE(best_is_lowest ? "offers" : "bids");
    OrderPool pool(600);
    Ladder ladder(best_is_lowest, kLevels, kBase);
    std::mt19937_64 random(best_is_lowest ? 4 : 5);
    // What should be there: arrival stamp by handle.
    std::map<Handle, std::uint64_t> arrived;
    std::uint64_t stamp = 0;

    for (int step = 0; step < 6000; ++step) {
      if (arrived.size() < 500 && (arrived.empty() || random() % 5 < 3)) {
        const Handle handle = pool.allocate();
        ASSERT_NE(handle, kNone);
        Order& order = pool[handle];
        // A third below the window, a third inside, a third above; few distinct prices.
        const std::uint64_t zone = random() % 3;
        const Price offset = static_cast<Price>(random() % 12) * (random() % 4 == 0 ? 300 : 1);
        order.price = zone == 0   ? kBase - 3000 + offset
                      : zone == 1 ? kBase + 1 + offset
                                  : kBase + static_cast<Price>(kLevels) + 1 + offset;
        order.leaves = static_cast<Quantity>(1 + (random() % 9));
        const Aggregate level = ladder.push(pool, handle, *grid.index(order.price));
        arrived.emplace(handle, ++stamp);
        Aggregate expected;
        for (const auto& [other, when] : arrived) {
          if (pool[other].price == order.price) {
            expected.quantity += pool[other].leaves;
            ++expected.count;
          }
        }
        ASSERT_EQ(level.quantity, expected.quantity);
        ASSERT_EQ(level.count, expected.count);
      } else {
        auto victim = arrived.begin();
        std::advance(victim, static_cast<std::ptrdiff_t>(random() % arrived.size()));
        const Handle handle = victim->first;
        const Price price = pool[handle].price;
        if (pool[handle].leaves > 1 && random() % 2 == 0) {
          // A partial fill: the order stays where it is.
          --pool[handle].leaves;
          const Aggregate level = ladder.reduced(pool, handle, 1);
          Aggregate expected;
          for (const auto& [other, when] : arrived) {
            if (pool[other].price == price) {
              expected.quantity += pool[other].leaves;
              ++expected.count;
            }
          }
          ASSERT_EQ(level.quantity, expected.quantity);
          ASSERT_EQ(level.count, expected.count);
        } else {
          const Aggregate level = ladder.remove(pool, handle);
          arrived.erase(victim);
          pool.release(handle);
          Aggregate expected;
          for (const auto& [other, when] : arrived) {
            if (pool[other].price == price) {
              expected.quantity += pool[other].leaves;
              ++expected.count;
            }
          }
          ASSERT_EQ(level.quantity, expected.quantity);
          ASSERT_EQ(level.count, expected.count);
        }
      }

      if (step % 16 == 0) {
        std::vector<Handle> expected;
        expected.reserve(arrived.size());
        for (const auto& [handle, when] : arrived) {
          expected.push_back(handle);
        }
        std::ranges::sort(expected, [&](Handle a, Handle b) {
          const Price price_a = best_is_lowest ? pool[a].price : -pool[a].price;
          const Price price_b = best_is_lowest ? pool[b].price : -pool[b].price;
          return std::pair(price_a, arrived.at(a)) < std::pair(price_b, arrived.at(b));
        });
        ASSERT_EQ(walk(ladder, pool), expected) << "after step " << step;
        ASSERT_TRUE(ladder.consistent(pool));
        ASSERT_EQ(ladder.empty(), arrived.empty());
      }
    }
  }
}

TEST(Ladder, AnEmptyLadderHasNoBestOrder) {
  const OrderPool pool(1);
  EXPECT_EQ(Ladder(true, 4096, 0).best(pool), kNone);
  EXPECT_EQ(Ladder(false, 4096, 0).best(pool), kNone);
  EXPECT_TRUE(Ladder(true, 4096, 0).empty());
}

}  // namespace
}  // namespace dse::engine
