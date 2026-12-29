#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <map>
#include <random>

#include "dse/gateway/risk.hpp"

// § Gateway, pre-trade risk: an account's open orders never set aside more
// than the account has, and nothing set aside is forgotten or kept too long.

namespace dse::gateway {
namespace {

using wire::RejectReason;

constexpr Money kDollar = 10'000;
constexpr SymbolKey kQuilo = symbol_key("QUILO");
constexpr SymbolKey kMirrw = symbol_key("MIRRW");

OrderTerms buy(std::uint64_t id, std::int64_t quantity, std::int64_t dollars,
               SymbolKey symbol = kQuilo) {
  return {.client_order_id = id,
          .symbol = symbol,
          .buy = true,
          .quantity = quantity,
          .reserve_price = dollars * kDollar};
}

OrderTerms sell(std::uint64_t id, std::int64_t quantity, std::int64_t dollars,
                SymbolKey symbol = kQuilo) {
  OrderTerms terms = buy(id, quantity, dollars, symbol);
  terms.buy = false;
  return terms;
}

/// $100,000 and 500 QUILO.
AccountRisk account(const RiskLimits& limits = {}) {
  const std::array<Holding, 1> holdings{Holding{.symbol = kQuilo, .quantity = 500}};
  return {100'000 * kDollar, holdings, limits};
}

TEST(Risk, ABuySetsItsPriceAsideForEveryShareAndASellItsShares) {
  AccountRisk risk = account();
  EXPECT_EQ(risk.place(buy(1, 100, 50)), RejectReason::NONE);
  EXPECT_EQ(risk.reserved_cash(), 5'000 * kDollar);
  EXPECT_EQ(risk.buying_power(), 95'000 * kDollar);
  EXPECT_EQ(risk.place(sell(2, 200, 60)), RejectReason::NONE);
  EXPECT_EQ(risk.reserved_shares(kQuilo), 200);
  EXPECT_EQ(risk.reserved_cash(), 5'000 * kDollar) << "a sell sets no cash aside";
  EXPECT_EQ(risk.open_orders(), 2U);
  EXPECT_TRUE(risk.is_open(1));
  EXPECT_TRUE(risk.consistent());
}

TEST(Risk, AnOrderThereIsNoRoomForIsRefusedWithWhy) {
  AccountRisk risk = account();
  ASSERT_EQ(risk.place(buy(1, 1000, 60)), RejectReason::NONE);  // $60,000 of $100,000
  EXPECT_EQ(risk.place(buy(2, 1000, 41)), RejectReason::INSUFFICIENT_BUYING_POWER);
  EXPECT_EQ(risk.place(buy(2, 1000, 40)), RejectReason::NONE) << "to the cent";
  ASSERT_EQ(risk.place(sell(3, 300, 50)), RejectReason::NONE);
  EXPECT_EQ(risk.place(sell(4, 201, 50)), RejectReason::INSUFFICIENT_SHARES);
  EXPECT_EQ(risk.place(sell(4, 200, 50)), RejectReason::NONE);
  // No selling of what it does not have.
  EXPECT_EQ(risk.place(sell(5, 1, 20, kMirrw)), RejectReason::INSUFFICIENT_SHARES);
  // An id that is open is not another order's; one that is done with may come again.
  EXPECT_EQ(risk.place(sell(4, 1, 50)), RejectReason::DUPLICATE_CLIENT_ORDER_ID);
  EXPECT_EQ(risk.place(buy(0, 1, 1)), RejectReason::DUPLICATE_CLIENT_ORDER_ID);
  EXPECT_EQ(risk.place(buy(6, 0, 50)), RejectReason::INVALID_QUANTITY);
  EXPECT_EQ(risk.place(buy(6, 10, 0)), RejectReason::INVALID_QUANTITY);
  EXPECT_EQ(risk.open_orders(), 4U);
  EXPECT_TRUE(risk.consistent());
}

TEST(Risk, AnOrderBeyondTheLimitsOfOneOrderIsTooLarge) {
  const std::array<Holding, 1> holdings{Holding{.symbol = kQuilo, .quantity = 5'000'000}};
  AccountRisk risk(1'000'000'000 * kDollar, holdings, {});
  EXPECT_EQ(risk.place(sell(1, 1'000'000, 5)), RejectReason::NONE);
  EXPECT_EQ(risk.place(sell(2, 1'000'001, 5)), RejectReason::ORDER_TOO_LARGE);
  // $10,000,000 of notional, and a cent more.
  EXPECT_EQ(risk.place(buy(3, 100'000, 100)), RejectReason::NONE);
  EXPECT_EQ(risk.place({.client_order_id = 4,
                        .symbol = kQuilo,
                        .buy = true,
                        .quantity = 100'000,
                        .reserve_price = (100 * kDollar) + 1}),
            RejectReason::ORDER_TOO_LARGE);
  // A price at the top of what a price can be does not overflow the sum.
  EXPECT_EQ(risk.place({.client_order_id = 5,
                        .symbol = kQuilo,
                        .buy = true,
                        .quantity = 1'000'000,
                        .reserve_price = 1'000'000'000'000}),
            RejectReason::ORDER_TOO_LARGE);
}

// § Security: 500 open orders an account, unless the gateway is told otherwise.
TEST(Risk, TheFiveHundredAndFirstOpenOrderIsRefused) {
  AccountRisk risk = account({});
  for (std::uint64_t id = 1; id <= 500; ++id) {
    ASSERT_EQ(risk.place(buy(id, 1, 10)), RejectReason::NONE) << id;
  }
  EXPECT_EQ(risk.place(buy(501, 1, 10)), RejectReason::TOO_MANY_OPEN_ORDERS);
  risk.closed(77);
  EXPECT_EQ(risk.place(buy(501, 1, 10)), RejectReason::NONE);
}

TEST(Risk, AnAccountHasAtMostSoManyOpenOrders) {
  AccountRisk risk = account({.max_open_orders = 3});
  for (std::uint64_t id = 1; id <= 3; ++id) {
    ASSERT_EQ(risk.place(buy(id, 1, 10)), RejectReason::NONE);
  }
  EXPECT_EQ(risk.place(buy(4, 1, 10)), RejectReason::TOO_MANY_OPEN_ORDERS);
  risk.closed(2);
  EXPECT_EQ(risk.place(buy(4, 1, 10)), RejectReason::NONE);
  // Orders come and go for a long time in the same small table.
  for (std::uint64_t id = 5; id < 5000; ++id) {
    risk.closed(id - 1);
    ASSERT_EQ(risk.place(buy(id, 1, 10)), RejectReason::NONE) << id;
    ASSERT_FALSE(risk.is_open(id - 1));
  }
  EXPECT_EQ(risk.open_orders(), 3U);
  EXPECT_EQ(risk.reserved_cash(), 30 * kDollar);
  EXPECT_TRUE(risk.consistent());
}

TEST(Risk, AFillMovesCashAndSharesAndFreesWhatWasSetAsideForIt) {
  AccountRisk risk = account();
  ASSERT_EQ(risk.place(buy(1, 100, 50)), RejectReason::NONE);
  // 40 at $48: below the limit, and the difference is free again.
  risk.filled(1, 40, 48 * kDollar);
  EXPECT_EQ(risk.cash(), (100'000 - 1'920) * kDollar);
  EXPECT_EQ(risk.position(kQuilo), 540);
  EXPECT_EQ(risk.reserved_cash(), 3'000 * kDollar) << "60 shares still to fill at $50";
  // What was bought can be sold at once.
  EXPECT_EQ(risk.place(sell(2, 540, 55)), RejectReason::NONE);
  risk.filled(2, 540, 55 * kDollar);
  EXPECT_EQ(risk.position(kQuilo), 0);
  EXPECT_EQ(risk.cash(), (100'000 - 1'920 + 29'700) * kDollar);
  EXPECT_FALSE(risk.is_open(2)) << "filled, it is no longer open";
  // The rest of the buy fills; nothing is set aside any more.
  risk.filled(1, 60, 50 * kDollar);
  EXPECT_EQ(risk.reserved_cash(), 0);
  EXPECT_EQ(risk.open_orders(), 0U);
  EXPECT_EQ(risk.position(kQuilo), 60);
  EXPECT_TRUE(risk.consistent());
  // A fill of an order that is not open changes nothing.
  risk.filled(9, 10, 50 * kDollar);
  EXPECT_EQ(risk.position(kQuilo), 60);
}

TEST(Risk, AnOrderThatIsNoLongerOpenSetsNothingAside) {
  AccountRisk risk = account();
  ASSERT_EQ(risk.place(buy(1, 100, 50)), RejectReason::NONE);
  ASSERT_EQ(risk.place(sell(2, 100, 60)), RejectReason::NONE);
  risk.filled(1, 30, 50 * kDollar);
  risk.closed(1);  // cancelled with 70 to fill
  risk.closed(2);  // rejected by the engine
  risk.closed(2);
  EXPECT_EQ(risk.reserved_cash(), 0);
  EXPECT_EQ(risk.reserved_shares(kQuilo), 0);
  EXPECT_EQ(risk.cash(), 98'500 * kDollar);
  EXPECT_EQ(risk.open_orders(), 0U);
  EXPECT_TRUE(risk.consistent());
}

TEST(Risk, AReplacementSetsTheMoreOfTheTwoAsideUntilTheEngineAnswers) {
  AccountRisk risk = account();
  ASSERT_EQ(risk.place(buy(1, 100, 50)), RejectReason::NONE);
  // To 200 shares at $60: $12,000, of which $5,000 is set aside already.
  EXPECT_EQ(risk.replace(1, buy(2, 200, 60)), RejectReason::NONE);
  EXPECT_EQ(risk.reserved_cash(), 12'000 * kDollar);
  EXPECT_EQ(risk.replace(1, buy(3, 100, 50)), RejectReason::REQUEST_PENDING);
  risk.replaced(1);
  EXPECT_FALSE(risk.is_open(1));
  EXPECT_TRUE(risk.is_open(2));
  EXPECT_EQ(risk.reserved_cash(), 12'000 * kDollar);

  // Down to 50 shares at $40: the old terms hold until it is made, since it may be refused.
  EXPECT_EQ(risk.replace(2, buy(3, 50, 40)), RejectReason::NONE);
  EXPECT_EQ(risk.reserved_cash(), 12'000 * kDollar);
  risk.replace_refused(2);
  EXPECT_TRUE(risk.is_open(2));
  EXPECT_EQ(risk.reserved_cash(), 12'000 * kDollar);
  EXPECT_EQ(risk.replace(2, buy(3, 50, 40)), RejectReason::NONE);
  risk.replaced(2);
  EXPECT_EQ(risk.reserved_cash(), 2'000 * kDollar);
  EXPECT_EQ(risk.open_orders(), 1U);
  EXPECT_TRUE(risk.consistent());

  // One there is no room for; one of an order that is not open; one under an id that is taken.
  EXPECT_EQ(risk.replace(3, buy(4, 1000, 101)), RejectReason::INSUFFICIENT_BUYING_POWER);
  EXPECT_EQ(risk.replace(9, buy(4, 10, 10)), RejectReason::UNKNOWN_ORDER);
  ASSERT_EQ(risk.place(buy(5, 1, 1)), RejectReason::NONE);
  EXPECT_EQ(risk.replace(3, buy(5, 10, 10)), RejectReason::DUPLICATE_CLIENT_ORDER_ID);
  EXPECT_EQ(risk.replace(3, buy(4, 2'000'000, 1)), RejectReason::ORDER_TOO_LARGE);
  EXPECT_TRUE(risk.consistent());
}

// One share at $100 with $100: replaced by ten at $10, which costs no more.
// But the one share can fill at $100 before the engine has the replacement,
// and then nine at $10 would be open with nothing to pay for them.
TEST(Risk, AReplacementIsSetAsideForAsIfTheOrderFilledFirst) {
  AccountRisk risk(100 * kDollar, {}, {});
  ASSERT_EQ(risk.place(buy(1, 1, 100)), RejectReason::NONE);
  EXPECT_EQ(risk.replace(1, buy(2, 10, 10)), RejectReason::INSUFFICIENT_BUYING_POWER)
      << "$100 for the share and $90 for the nine more";
  // With room for both it is taken, and both are set aside.
  AccountRisk richer(190 * kDollar, {}, {});
  ASSERT_EQ(richer.place(buy(1, 1, 100)), RejectReason::NONE);
  ASSERT_EQ(richer.replace(1, buy(2, 10, 10)), RejectReason::NONE);
  EXPECT_EQ(richer.reserved_cash(), 190 * kDollar);
  richer.filled(1, 1, 100 * kDollar);
  EXPECT_EQ(richer.cash(), 90 * kDollar);
  EXPECT_EQ(richer.reserved_cash(), 90 * kDollar);
  richer.replaced(1);
  EXPECT_EQ(richer.reserved_cash(), 90 * kDollar);
  EXPECT_TRUE(richer.consistent());
}

TEST(Risk, AFillWhileAReplacementIsOnItsWayCountsForTheOrderItBecomes) {
  AccountRisk risk = account();
  ASSERT_EQ(risk.place(sell(1, 300, 50)), RejectReason::NONE);
  ASSERT_EQ(risk.replace(1, sell(2, 400, 55)), RejectReason::NONE);
  EXPECT_EQ(risk.reserved_shares(kQuilo), 400);
  risk.filled(1, 250, 50 * kDollar);
  EXPECT_EQ(risk.position(kQuilo), 250);
  EXPECT_EQ(risk.reserved_shares(kQuilo), 150) << "400 less the 250 that filled";
  risk.replaced(1);
  EXPECT_TRUE(risk.is_open(2));
  EXPECT_EQ(risk.reserved_shares(kQuilo), 150);
  risk.filled(2, 150, 55 * kDollar);
  EXPECT_EQ(risk.open_orders(), 0U);
  EXPECT_EQ(risk.position(kQuilo), 100);
  EXPECT_TRUE(risk.consistent());

  // Replaced down to what had already filled: nothing of it is left open.
  ASSERT_EQ(risk.place(sell(3, 100, 50)), RejectReason::NONE);
  risk.filled(3, 60, 50 * kDollar);
  ASSERT_EQ(risk.replace(3, sell(4, 60, 50)), RejectReason::NONE);
  risk.replaced(3);
  EXPECT_EQ(risk.open_orders(), 0U);
  EXPECT_EQ(risk.reserved_shares(kQuilo), 0);
  EXPECT_TRUE(risk.consistent());
}

TEST(Risk, AnOrderTheExchangeChangedSetsAsideWhatItIsNow) {
  AccountRisk risk = account();
  // A buy at $60 brought down to the band at $55.
  ASSERT_EQ(risk.place(buy(1, 100, 60)), RejectReason::NONE);
  risk.restated(1, 55 * kDollar, 100);
  EXPECT_EQ(risk.reserved_cash(), 5'500 * kDollar);
  // Self-trade prevention took 40 shares off it.
  risk.restated(1, 55 * kDollar, 60);
  EXPECT_EQ(risk.reserved_cash(), 3'300 * kDollar);
  risk.filled(1, 60, 55 * kDollar);
  EXPECT_EQ(risk.open_orders(), 0U);
  // And one cut to nothing is closed.
  ASSERT_EQ(risk.place(sell(2, 100, 60)), RejectReason::NONE);
  risk.restated(2, 60 * kDollar, 0);
  EXPECT_EQ(risk.open_orders(), 0U);
  EXPECT_EQ(risk.reserved_shares(kQuilo), 0);
  EXPECT_TRUE(risk.consistent());
}

// The criterion: random sequences of orders, fills, replacements and cancels
// never let what is set aside go negative or beyond what the account has,
// and cash and shares are at every moment what the fills make them.
TEST(Risk, RandomOrdersFillsAndCancelsNeverSetAsideMoreThanTheAccountHas) {
  struct Open {
    OrderTerms terms;
    std::int64_t filled = 0;
    bool replacing = false;
    OrderTerms replacement;
  };
  const std::array<SymbolKey, 3> symbols{kQuilo, kMirrw, symbol_key("ZEPHA")};
  for (const std::uint64_t seed : {1U, 2U, 3U, 4U}) {
    std::mt19937_64 random(seed);
    const std::array<Holding, 2> holdings{Holding{.symbol = kQuilo, .quantity = 2'000},
                                          Holding{.symbol = kMirrw, .quantity = 500}};
    AccountRisk risk(200'000 * kDollar, holdings, {.max_open_orders = 40});
    Money cash = 200'000 * kDollar;
    std::map<SymbolKey, std::int64_t> shares{{kQuilo, 2'000}, {kMirrw, 500}};
    std::map<std::uint64_t, Open> open;
    std::uint64_t next_id = 0;
    std::map<RejectReason, int> refusals;
    const auto pick = [&]() -> Open* {
      if (open.empty()) {
        return nullptr;
      }
      auto it = open.begin();
      std::advance(it, static_cast<std::ptrdiff_t>(random() % open.size()));
      return &it->second;
    };
    const auto terms = [&](bool is_buy, SymbolKey symbol) {
      return OrderTerms{.client_order_id = ++next_id,
                        .symbol = symbol,
                        .buy = is_buy,
                        .quantity = static_cast<std::int64_t>(1 + (random() % 800)),
                        .reserve_price = static_cast<std::int64_t>(10 + (random() % 90)) * kDollar};
    };
    for (int step = 0; step < 60'000; ++step) {
      switch (random() % 8) {
        case 0:
        case 1:
        case 2: {
          const OrderTerms order = terms(random() % 2 == 0, symbols.at(random() % symbols.size()));
          const RejectReason verdict = risk.place(order);
          ++refusals[verdict];
          if (verdict == RejectReason::NONE) {
            open[order.client_order_id] = {.terms = order};
          }
          break;
        }
        case 3:
        case 4: {
          // A fill of part of an order, at its price or better.
          // (One that has filled and waits for the answer to its replacement has nothing left.)
          if (Open* const order = pick();
              order != nullptr && order->filled < order->terms.quantity) {
            const std::int64_t left = order->terms.quantity - order->filled;
            const auto quantity =
                1 + static_cast<std::int64_t>(random() % static_cast<std::uint64_t>(left));
            const std::int64_t better = static_cast<std::int64_t>(random() % 5) * kDollar / 10;
            const std::int64_t price =
                order->terms.buy ? std::max<std::int64_t>(order->terms.reserve_price - better, 1)
                                 : order->terms.reserve_price + better;
            risk.filled(order->terms.client_order_id, quantity, price);
            order->filled += quantity;
            cash += (order->terms.buy ? -1 : 1) * price * quantity;
            shares[order->terms.symbol] += (order->terms.buy ? 1 : -1) * quantity;
            if (order->filled == order->terms.quantity && !order->replacing) {
              open.erase(order->terms.client_order_id);
            }
          }
          break;
        }
        case 5:
          if (const Open* const order = pick()) {
            risk.closed(order->terms.client_order_id);
            open.erase(order->terms.client_order_id);
          }
          break;
        case 6:
          // A replacement asked for.
          if (Open* const order = pick(); order != nullptr && !order->replacing) {
            OrderTerms replacement = terms(order->terms.buy, order->terms.symbol);
            const RejectReason verdict = risk.replace(order->terms.client_order_id, replacement);
            ++refusals[verdict];
            if (verdict == RejectReason::NONE) {
              order->replacing = true;
              order->replacement = replacement;
            }
          }
          break;
        default:
          // The engine's answer to one: made, or refused.
          if (Open* const order = pick(); order != nullptr && order->replacing) {
            const std::uint64_t id = order->terms.client_order_id;
            if (random() % 3 == 0) {
              risk.replace_refused(id);
              order->replacing = false;
              if (order->filled == order->terms.quantity) {
                // It had filled meanwhile: the engine closes it with its refusal.
                risk.closed(id);
                open.erase(id);
              }
            } else {
              risk.replaced(id);
              Open next{.terms = order->replacement, .filled = order->filled};
              open.erase(id);
              if (next.filled < next.terms.quantity) {
                open[next.terms.client_order_id] = next;
              }
            }
          }
          break;
      }
      ASSERT_TRUE(risk.consistent()) << "seed " << seed << " step " << step;
      ASSERT_EQ(risk.cash(), cash) << "seed " << seed << " step " << step;
      ASSERT_GE(risk.cash(), 0);
      ASSERT_EQ(risk.open_orders(), open.size()) << "seed " << seed << " step " << step;
      if (step % 500 == 0) {
        for (const auto& [symbol, held] : shares) {
          ASSERT_EQ(risk.position(symbol), held);
          ASSERT_GE(held, 0) << "nothing was sold that the account did not have";
        }
      }
    }
    // Every way of refusing came up, and plenty was taken.
    EXPECT_GT(refusals[RejectReason::NONE], 5'000);
    EXPECT_GT(refusals[RejectReason::INSUFFICIENT_BUYING_POWER], 10);
    EXPECT_GT(refusals[RejectReason::INSUFFICIENT_SHARES], 10);
    EXPECT_GT(refusals[RejectReason::TOO_MANY_OPEN_ORDERS], 10);
    // With everything closed nothing is set aside.
    for (const auto& [id, order] : open) {
      risk.closed(id);
    }
    EXPECT_EQ(risk.reserved_cash(), 0);
    for (const SymbolKey symbol : symbols) {
      EXPECT_EQ(risk.reserved_shares(symbol), 0);
    }
    EXPECT_EQ(risk.open_orders(), 0U);
  }
}

// § Gateway: the gateway says what a position cost, and says what the data service will say.
TEST(Risk, WhatAPositionCostFollowsItsFillsAsTheDataServiceKeepsIt) {
  const Holding held{.symbol = kQuilo, .quantity = 100, .cost = 4'800 * kDollar};
  AccountRisk risk(100'000 * kDollar, std::span{&held, 1}, {});
  const auto cost_of = [&](SymbolKey symbol) {
    for (const AccountRisk::Position& position : risk.positions()) {
      if (position.symbol == symbol) {
        return position.cost;
      }
    }
    return Money{-1};
  };
  EXPECT_EQ(cost_of(kQuilo), 4'800 * kDollar);
  // 50 more at $51, in two fills.
  ASSERT_EQ(risk.place(buy(1, 50, 52)), RejectReason::NONE);
  risk.filled(1, 20, 51 * kDollar);
  risk.filled(1, 30, 51 * kDollar);
  EXPECT_EQ(cost_of(kQuilo), 7'350 * kDollar);
  // 30 sold: a fifth of the shares and of the cost.
  ASSERT_EQ(risk.place(sell(2, 30, 60)), RejectReason::NONE);
  risk.filled(2, 30, 60 * kDollar);
  EXPECT_EQ(cost_of(kQuilo), 5'880 * kDollar);
  EXPECT_EQ(risk.position(kQuilo), 120);
  // A symbol it had none of.
  ASSERT_EQ(risk.place(buy(3, 10, 35, kMirrw)), RejectReason::NONE);
  risk.filled(3, 10, 35 * kDollar);
  EXPECT_EQ(cost_of(kMirrw), 350 * kDollar);
  // Changed from outside: what the data service says it has, and what that cost.
  const Holding after{.symbol = kQuilo, .quantity = 10, .cost = 100 * kDollar};
  risk.reset_to(100'000 * kDollar, std::span{&after, 1});
  EXPECT_EQ(cost_of(kQuilo), 100 * kDollar);
  EXPECT_EQ(cost_of(kMirrw), 0);
  EXPECT_TRUE(risk.consistent());
}

// § Gateway, "Borrowing".

struct Prices final : Marks {
  std::map<SymbolKey, std::int64_t> dollars{{kQuilo, 50}, {kMirrw, 20}};
  [[nodiscard]] std::int64_t mark(SymbolKey symbol) const override {
    const auto known = dollars.find(symbol);
    return known == dollars.end() ? 0 : known->second * kDollar;
  }
};

OrderTerms on_margin(OrderTerms terms) {
  terms.borrow = true;
  return terms;
}

TEST(Risk, AnOrderThatSaysSoMayBuyForTwiceWhatTheAccountIsWorth) {
  const Prices prices;
  AccountRisk risk(10'000 * kDollar, {}, {});
  EXPECT_EQ(risk.place(buy(1, 201, 50), &prices), RejectReason::INSUFFICIENT_BUYING_POWER)
      << "it does not say so";
  EXPECT_EQ(risk.place(on_margin(buy(1, 401, 50)), &prices),
            RejectReason::INSUFFICIENT_BUYING_POWER);
  ASSERT_EQ(risk.place(on_margin(buy(1, 400, 50)), &prices), RejectReason::NONE);
  EXPECT_TRUE(risk.consistent());
  EXPECT_EQ(risk.borrowing_power(prices), 0);
  risk.filled(1, 400, 50 * kDollar);
  EXPECT_EQ(risk.cash(), -10'000 * kDollar);
  const Standing stands = risk.standing(prices);
  EXPECT_EQ(stands.equity, 10'000 * kDollar);
  EXPECT_EQ(stands.borrowed, 10'000 * kDollar);
  EXPECT_EQ(stands.needed(), 5'000 * kDollar);
  EXPECT_FALSE(stands.too_low());
  // The shares are its own to sell, and nothing more may be bought.
  EXPECT_EQ(risk.place(on_margin(buy(2, 1, 50)), &prices),
            RejectReason::INSUFFICIENT_BUYING_POWER);
  EXPECT_EQ(risk.place(sell(2, 400, 50), &prices), RejectReason::NONE);
}

TEST(Risk, WhoBorrowsAndLosesMoreThanMostOfItsOwnStandsTooLow) {
  Prices prices;
  AccountRisk risk(10'000 * kDollar, {}, {});
  ASSERT_EQ(risk.place(on_margin(buy(1, 400, 50)), &prices), RejectReason::NONE);
  risk.filled(1, 400, 50 * kDollar);
  // At $34 it has $3,600 of its own and must have $3,400; at $33 $3,200 of $3,300.
  prices.dollars[kQuilo] = 34;
  EXPECT_FALSE(risk.standing(prices).too_low());
  prices.dollars[kQuilo] = 33;
  EXPECT_TRUE(risk.standing(prices).too_low());
}

TEST(Risk, SharesThatTheAccountDoesNotHaveAreSoldShortOnlyByAnOrderThatSaysSo) {
  Prices prices;
  AccountRisk risk(10'000 * kDollar, {}, {});
  EXPECT_EQ(risk.place(sell(1, 100, 50), &prices), RejectReason::INSUFFICIENT_SHARES);
  EXPECT_EQ(risk.place(on_margin(sell(1, 100, 50))), RejectReason::INSUFFICIENT_SHARES)
      << "without prices nobody borrows";
  EXPECT_EQ(risk.place(on_margin(sell(1, 401, 50)), &prices),
            RejectReason::INSUFFICIENT_BUYING_POWER);
  ASSERT_EQ(risk.place(on_margin(sell(1, 200, 50)), &prices), RejectReason::NONE);
  risk.filled(1, 200, 50 * kDollar);
  EXPECT_EQ(risk.position(kQuilo), -200);
  EXPECT_EQ(risk.positions().front().cost, -10'000 * kDollar);
  EXPECT_EQ(risk.cash(), 20'000 * kDollar);
  EXPECT_TRUE(risk.owes());
  // What the shares brought is not its own to spend: $10,000 is.
  EXPECT_EQ(risk.place(buy(2, 501, 20, kMirrw), &prices), RejectReason::INSUFFICIENT_BUYING_POWER);
  EXPECT_EQ(risk.place(buy(2, 500, 20, kMirrw), &prices), RejectReason::NONE);
  risk.closed(2);
  // They rise to $81: it owes $16,200, is worth $3,800 and must be worth $4,860.
  prices.dollars[kQuilo] = 81;
  EXPECT_TRUE(risk.standing(prices).too_low());
  // Buying them back is always allowed, and no more than that.
  EXPECT_EQ(risk.place(buy(3, 201, 100), &prices), RejectReason::INSUFFICIENT_BUYING_POWER);
  ASSERT_EQ(risk.place(buy(3, 200, 100), &prices), RejectReason::NONE);
  risk.filled(3, 200, 81 * kDollar);
  EXPECT_EQ(risk.position(kQuilo), 0);
  EXPECT_EQ(risk.cash(), 3'800 * kDollar);
  EXPECT_FALSE(risk.owes());
  EXPECT_TRUE(risk.consistent());
}

TEST(Risk, SellingThroughNothingBorrowsOnlyWhatIsMissing) {
  const Prices prices;
  AccountRisk risk = account();  // $100,000 and 500 QUILO, worth $125,000
  // $250,000 may be at stake, $25,000 is: 4,500 more at $50.
  EXPECT_EQ(risk.place(on_margin(sell(1, 5'001, 50)), &prices),
            RejectReason::INSUFFICIENT_BUYING_POWER);
  EXPECT_EQ(risk.place(on_margin(sell(1, 5'000, 50)), &prices), RejectReason::NONE);
}

}  // namespace
}  // namespace dse::gateway
