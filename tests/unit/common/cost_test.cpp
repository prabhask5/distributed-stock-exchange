#include "dse/common/cost.hpp"

#include <gtest/gtest.h>

// What a position's shares cost (§ Data service and § Gateway): one rule, used by the data service
// and by the gateway, so that the two say the same of the same trades.

namespace dse {
namespace {

constexpr std::int64_t kDollar = 10'000;

TEST(Cost, SharesThatComeCostTheirPriceAndThoseThatGoTakeTheirPartOfTheCostWithThem) {
  // 100 at $48, then 50 more at $51: $7,350 for 150, $49 a share.
  std::int64_t cost = cost_after(0, 0, 100, 48 * kDollar);
  EXPECT_EQ(cost, 4'800 * kDollar);
  cost = cost_after(100, cost, 50, 51 * kDollar);
  EXPECT_EQ(cost, 7'350 * kDollar);
  // 30 are sold, at whatever price: a fifth of the shares, a fifth of the cost. The average
  // of what is left is what it was.
  cost = cost_after(150, cost, -30, 60 * kDollar);
  EXPECT_EQ(cost, 5'880 * kDollar);
  EXPECT_EQ(cost / 120, 49 * kDollar);
  // All of them: nothing is left, and it costs nothing.
  EXPECT_EQ(cost_after(120, cost, -120, 10 * kDollar), 0);
}

TEST(Cost, WhatDoesNotDivideIsRoundedTowardNothingAndNeverBelowIt) {
  // Three shares for $1.00 in all; one goes: a third of 10,000 is 3,333 and a bit.
  EXPECT_EQ(cost_after(3, 10'000, -1, 0), 6'667);
  EXPECT_EQ(cost_after(2, 6'667, -1, 0), 3'334);
  EXPECT_EQ(cost_after(1, 3'334, -1, 0), 0);
  // Shares given for nothing cost nothing, and thin out what the others cost.
  EXPECT_EQ(cost_after(10, 500 * kDollar, 10, 0), 500 * kDollar);
}

// A simulated trader holds a hundred million shares of every company.
TEST(Cost, HoldingsWhoseCostTimesSharesIsBeyondAnIntegerAreWorkedOutToTheLastUnit) {
  constexpr std::int64_t kShares = 100'000'000;
  constexpr std::int64_t kPrice = 100'000 * kDollar;
  EXPECT_EQ(cost_after(kShares, kShares * kPrice, -1'000'000, 0), (kShares - 1'000'000) * kPrice);
  // With a remainder: 7 units more than the shares divide.
  EXPECT_EQ(cost_after(kShares, (kShares * kPrice) + 7, -(kShares / 2), 0),
            (kShares / 2 * kPrice) + 4);
}

TEST(Cost, SharesThatWereBorrowedAndSoldCostLessThanNothing) {
  // 5 sold at $49 and 5 more at $51: $500 for 10, and buying 4 back leaves six tenths of it.
  EXPECT_EQ(cost_after(0, 0, -5, 49 * kDollar), -245 * kDollar);
  EXPECT_EQ(cost_after(-5, -245 * kDollar, -5, 51 * kDollar), -500 * kDollar);
  EXPECT_EQ(cost_after(-10, -500 * kDollar, 4, 70 * kDollar), -300 * kDollar);
  EXPECT_EQ(cost_after(-6, -300 * kDollar, 6, 70 * kDollar), 0);
  // Bought back and beyond, and sold through nothing from above: what is then on the other side.
  EXPECT_EQ(cost_after(-5, -245 * kDollar, 8, 50 * kDollar), 150 * kDollar);
  EXPECT_EQ(cost_after(3, 150 * kDollar, -8, 50 * kDollar), -250 * kDollar);
}

}  // namespace
}  // namespace dse
