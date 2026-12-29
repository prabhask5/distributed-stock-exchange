#include "dse/gateway/margin_desk.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <vector>

#include "stand_ins.hpp"

// § Gateway, "Borrowing": positions are closed for an account that owes too much, by orders like
// anybody's.

namespace dse::gateway {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

struct PortPrices final : Marks {
  explicit PortPrices(const World& of) : world(&of) {}
  [[nodiscard]] std::int64_t mark(SymbolKey symbol) const override {
    return world->symbol(symbol).value_or(SymbolInfo{}).last;
  }
  const World* world;
};

struct Lender {
  /// The account has 500 QUILO and a debt.
  explicit Lender(std::int64_t dollars) {
    desk.call(kAccount, gateway.now);
    desk.call(kAccount, gateway.now);  // said again: it is seen to already
    gateway.load(kAccount, {}, dollars);
  }
  /// The orders of the next second, the cancelling of others left out.
  std::vector<wire::OrderNew> next() {
    gateway.now += kSecond;
    desk.tick(gateway.now);
    std::vector<wire::OrderNew> orders;
    for (const wire::OrderRequest& request : gateway.world.take_orders()) {
      if (request.body()._d() == wire::OrderRequestKind::NEW_ORDER) {
        orders.push_back(request.body().new_order());
        last = request;
      }
    }
    return orders;
  }
  Gateway gateway;
  PortPrices prices{gateway.world};
  std::vector<std::pair<SymbolKey, bool>> told;
  MarginDesk desk{gateway.sessions, prices,
                  [this](std::uint64_t account_id, SymbolKey symbol, bool sold) {
                    EXPECT_EQ(account_id, kAccount);
                    told.emplace_back(symbol, sold);
                  }};
  std::optional<wire::OrderRequest> last;
};

TEST(MarginDesk, NoMoreIsSoldThanItTakesAndThenTheSessionEnds) {
  // 500 at $50 and $20,000 owed: worth $5,000, and $6,250 is needed.
  Lender lender(-20'000);
  EXPECT_THAT(lender.next(), IsEmpty()) << "its open orders are cancelled first";
  const auto orders = lender.next();
  ASSERT_THAT(orders, SizeIs(1));
  EXPECT_EQ(orders[0].side(), wire::Side::SELL);
  EXPECT_EQ(orders[0].type(), wire::OrderType::MARKET);
  EXPECT_EQ(orders[0].time_in_force(), wire::TimeInForce::IMMEDIATE_OR_CANCEL);
  // $7,500 with the fifth on top, less $5,000: $2,500 missing, at 30 cents a dollar sold.
  EXPECT_EQ(orders[0].quantity(), 167);
  EXPECT_THAT(lender.told, ::testing::ElementsAre(std::pair{symbol_key("QUILO"), true}));

  ASSERT_TRUE(lender.last.has_value());
  wire::ExecutionReport filled = Gateway::from_engine(*lender.last, ExecType::TRADE);
  filled.last_quantity(167);
  filled.last_price(50 * kDollar);
  filled.cumulative_quantity(167);
  filled.leaves_quantity(0);
  filled.order_status(wire::OrderStatus::FILLED);
  filled.report_seq(1);
  lender.gateway.sessions.on_report(filled);
  EXPECT_THAT(lender.next(), IsEmpty());
  EXPECT_EQ(lender.desk.open(), 0U);
}

TEST(MarginDesk, AnAccountThatStandsWellEnoughIsLeftAlone) {
  Lender lender(-5'000);
  EXPECT_THAT(lender.next(), IsEmpty());
  EXPECT_EQ(lender.desk.open(), 0U);
  EXPECT_THAT(lender.told, IsEmpty());
}

TEST(MarginDesk, WhatCannotBeSoldNowIsLetGoOfAfterAWhile) {
  Lender lender(-20'000);
  for (int second = 0; second < 59; ++second) {
    lender.next();
  }
  EXPECT_EQ(lender.desk.open(), 1U);
  lender.next();
  EXPECT_EQ(lender.desk.open(), 0U);
}

}  // namespace
}  // namespace dse::gateway
