// § Simulator: the simulator's model and bots, by themselves. The desk here is a stand-in that
// takes every order at once and remembers what was sent; the simulated week with the real
// matching engine is tests/integration/sim_week_test.cpp.

#include <cmath>
#include <cstdint>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/gateway/sim/firms.hpp"
#include "dse/gateway/sim/simulator.hpp"

namespace dse::gateway::sim {
namespace {

constexpr std::int64_t kSecond = kNanosecondsPerSecond;
constexpr std::int64_t kStart = 1'800'000'000 * kSecond;
constexpr Price kDollar = 10'000;

std::vector<Listing> listings() {
  const std::vector<std::pair<Price, Price>> ticks{{0, 1}, {kDollar, 100}};
  return {
      {.symbol = "QUILO",
       .sector = "Industrials",
       .start = 4'820'000,
       .volatility = 3000,
       .ticks = ticks,
       .day_seconds = 600},
      {.symbol = "ZEPHA",
       .sector = "Industrials",
       .start = 8'725'000,
       .volatility = 2500,
       .ticks = ticks,
       .day_seconds = 600},
      {.symbol = "NIMBQ",
       .sector = "Technology",
       .start = 231'800,
       .volatility = 5000,
       .ticks = ticks,
       .day_seconds = 600},
  };
}

/// Takes every order at once: a limit order that stands is open at its price, any other is
/// over. Replaces and cancels are taken too. Remembers everything it was asked.
struct Desk final : sim::Desk {
  struct Resting {
    Price price = 0;
    std::int64_t quantity = 0;
  };
  void place(const Order& order) override {
    sent.push_back(order);
    log.push_back(
        "place " + std::string(bot_name(order.bot)) + " " + std::to_string(order.tag) + " " +
        std::to_string(order.symbol) + (order.side == Side::buy ? " buy " : " sell ") +
        std::to_string(static_cast<int>(order.kind)) + " " +
        std::to_string(static_cast<int>(order.stands)) + " " + std::to_string(order.price) + " " +
        std::to_string(order.stop) + " " + std::to_string(order.quantity));
    queued.push_back(order);
  }
  void replace(Bot bot, std::uint64_t tag, Price price, std::int64_t quantity) override {
    ++replaces;
    log.push_back("replace " + std::string(bot_name(bot)) + " " + std::to_string(tag) + " " +
                  std::to_string(price) + " " + std::to_string(quantity));
    changed.push_back({bot, tag, price, quantity});
  }
  void cancel(Bot bot, std::uint64_t tag) override {
    ++cancels;
    log.push_back("cancel " + std::string(bot_name(bot)) + " " + std::to_string(tag));
    cancelled.emplace_back(bot, tag);
  }

  /// Answers what was sent since the last call, as an exchange that takes everything would.
  void answer(Simulator& simulator) {
    for (const Order& order : std::exchange(queued, {})) {
      const bool rests = order.stands == Stands::day && order.kind == Kind::limit;
      if (rests) {
        resting[{order.bot, order.tag}] = {order.price, order.quantity};
      }
      simulator.event({.what = rests ? Event::What::open : Event::What::done,
                       .bot = order.bot,
                       .tag = order.tag,
                       .quantity = order.quantity,
                       .price = order.price});
    }
    for (const Change& change : std::exchange(changed, {})) {
      resting[{change.bot, change.tag}] = {change.price, change.quantity};
      simulator.event({.what = Event::What::open,
                       .bot = change.bot,
                       .tag = change.tag,
                       .quantity = change.quantity,
                       .price = change.price});
    }
    for (const auto& [bot, tag] : std::exchange(cancelled, {})) {
      resting.erase({bot, tag});
      simulator.event({.what = Event::What::done, .bot = bot, .tag = tag});
    }
  }

  struct Change {
    Bot bot;
    std::uint64_t tag;
    Price price;
    std::int64_t quantity;
  };
  std::vector<Order> sent;
  std::vector<Order> queued;
  std::vector<Change> changed;
  std::vector<std::pair<Bot, std::uint64_t>> cancelled;
  std::map<std::pair<Bot, std::uint64_t>, Resting> resting;
  std::vector<std::string> log;
  int replaces = 0;
  int cancels = 0;
};

/// What the market shows of a symbol whose book is only the bots' resting orders.
Shown shown_by(const Desk& desk, std::size_t symbol, const std::vector<Order>& sent, Phase phase,
               Price last) {
  Shown shown{.phase = phase, .last = last};
  for (const auto& [key, resting] : desk.resting) {
    for (const Order& order : sent) {
      if (order.bot == key.first && order.tag == key.second && order.symbol == symbol) {
        if (order.side == Side::buy) {
          shown.best_bid = std::max(shown.best_bid, resting.price);
        } else if (shown.best_ask == 0 || resting.price < shown.best_ask) {
          shown.best_ask = resting.price;
        }
      }
    }
  }
  return shown;
}

/// Runs a simulator for `seconds` of a phase, ten ticks a second, telling it the phase and
/// a book made of its own resting orders.
void run(Simulator& simulator, Desk& desk, std::int64_t& now, std::int64_t seconds, Phase phase,
         bool limit_state = false) {
  for (std::int64_t step = 0; step < seconds * 10; ++step) {
    for (std::size_t symbol = 0; symbol < simulator.symbols(); ++symbol) {
      Shown shown = shown_by(desk, symbol, desk.sent, phase, simulator.listing(symbol).start);
      shown.limit_state = limit_state;
      simulator.state(symbol, shown);
    }
    now += kSecond / 10;
    simulator.tick(now);
    desk.answer(simulator);
  }
}

TEST(Simulator, TheSameSeedAndTheSameCallsGiveTheSameOrders) {
  const auto orders_of = [](std::uint64_t seed) {
    Desk desk;
    Simulator simulator(listings(), {.seed = seed, .rate = 20}, desk);
    std::int64_t now = kStart;
    run(simulator, desk, now, 60, Phase::pre_open);
    run(simulator, desk, now, 300, Phase::continuous);
    run(simulator, desk, now, 30, Phase::closing_call);
    return desk.log;
  };
  const auto first = orders_of(7);
  EXPECT_GT(first.size(), 1000U);
  EXPECT_EQ(orders_of(7), first);
  EXPECT_NE(orders_of(8), first);
}

TEST(Simulator, MakersQuoteLaddersAroundTheValueOnBothSidesOnTheGrid) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 3, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 20, Phase::continuous);
  for (std::size_t symbol = 0; symbol < simulator.symbols(); ++symbol) {
    const Price fair = simulator.fair(symbol);
    std::map<std::pair<Bot, Side>, int> levels;
    for (const auto& [key, resting] : desk.resting) {
      for (const Order& order : desk.sent) {
        if (order.bot != key.first || order.tag != key.second || order.symbol != symbol ||
            order.bot > Bot::maker_3) {
          continue;
        }
        ++levels[{order.bot, order.side}];
        // A bid below the value, an offer above, on a cent.
        EXPECT_EQ(resting.price % 100, 0) << resting.price;
        if (order.side == Side::buy) {
          EXPECT_LT(resting.price, fair * 101 / 100);
        } else {
          EXPECT_GT(resting.price, fair * 99 / 100);
        }
      }
    }
    // Three, four and five levels a side.
    EXPECT_EQ((levels[{Bot::maker_1, Side::buy}]), 3) << symbol;
    EXPECT_EQ((levels[{Bot::maker_1, Side::sell}]), 3) << symbol;
    EXPECT_EQ((levels[{Bot::maker_2, Side::buy}]), 4) << symbol;
    EXPECT_EQ((levels[{Bot::maker_3, Side::sell}]), 5) << symbol;
  }
  // And they follow the value with replaces, not with new orders.
  const int replaces = desk.replaces;
  run(simulator, desk, now, 120, Phase::continuous);
  EXPECT_GT(desk.replaces, replaces);
}

TEST(Simulator, QuotesArePulledInALimitStateAndWhileClosedAndComeBack) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 4, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 20, Phase::continuous);
  const auto makers_resting = [&] {
    int count = 0;
    for (const auto& [key, resting] : desk.resting) {
      count += key.first <= Bot::maker_3 ? 1 : 0;
    }
    return count;
  };
  EXPECT_EQ(makers_resting(), 3 * (3 + 4 + 5) * 2);
  run(simulator, desk, now, 2, Phase::continuous, true);
  EXPECT_EQ(makers_resting(), 0) << "a limit state takes every quote away";
  run(simulator, desk, now, 20, Phase::continuous);
  EXPECT_EQ(makers_resting(), 3 * (3 + 4 + 5) * 2);
  for (const Phase phase : {Phase::paused, Phase::halted, Phase::closed}) {
    run(simulator, desk, now, 2, phase);
    EXPECT_EQ(makers_resting(), 0) << static_cast<int>(phase);
    run(simulator, desk, now, 20, Phase::continuous);
  }
}

TEST(Simulator, AMakerSendsOneOrderEachWayForTheOpeningAndTheClosingCross) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 5, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 30, Phase::pre_open);
  run(simulator, desk, now, 30, Phase::continuous);
  run(simulator, desk, now, 30, Phase::closing_call);
  for (const Stands stands : {Stands::at_the_open, Stands::at_the_close}) {
    for (std::size_t symbol = 0; symbol < 3; ++symbol) {
      int buys = 0;
      int sells = 0;
      for (const Order& order : desk.sent) {
        if (order.stands == stands && order.symbol == symbol && order.bot <= Bot::maker_3) {
          EXPECT_EQ(order.bot, Bot::maker_1);
          (order.side == Side::buy ? buys : sells) += 1;
        }
      }
      EXPECT_EQ(buys, 1);
      EXPECT_EQ(sells, 1);
    }
  }
}

/// Tells the simulator of a book around `price` of each symbol, a second at a time.
void show(Simulator& simulator, Desk& desk, std::int64_t& now, const std::vector<Price>& prices,
          Phase phase = Phase::continuous) {
  for (std::size_t symbol = 0; symbol < prices.size(); ++symbol) {
    simulator.state(symbol, {.phase = phase,
                             .best_bid = prices[symbol] - 100,
                             .best_ask = prices[symbol] + 100,
                             .last = prices[symbol]});
  }
  now += kSecond;
  simulator.tick(now);
  desk.answer(simulator);
}

std::vector<Order> sent_by(const Desk& desk, Bot bot) {
  std::vector<Order> orders;
  for (const Order& order : desk.sent) {
    if (order.bot == bot) {
      orders.push_back(order);
    }
  }
  return orders;
}

TEST(Simulator, EveryBotIsAFirmWithANameOfItsOwn) {
  std::set<std::string> names;
  ASSERT_EQ(kFirms.size() + kCrowd, kBots);
  for (std::size_t bot = 0; bot < kFirms.size(); ++bot) {
    EXPECT_EQ(kFirms.at(bot).bot, bot_name(static_cast<Bot>(bot)));
    EXPECT_FALSE(is_small(static_cast<Bot>(bot)));
    names.insert(std::string{kFirms.at(bot).name});
  }
  // And the small traders have theirs, ten of each kind.
  std::map<SmallKind, int> kinds;
  for (std::size_t i = 0; i < kCrowd; ++i) {
    EXPECT_TRUE(is_small(small_trader(i)));
    EXPECT_EQ(bot_name(small_trader(i)), small_bot(i));
    names.insert(small_name(i));
    ++kinds[small_kind(i)];
  }
  EXPECT_EQ(names.size(), kBots);
  EXPECT_EQ(kinds.size(), 12U);
  EXPECT_THAT(kinds, ::testing::Each(::testing::Pair(::testing::_, 10)));
}

TEST(Simulator, TheContrarianSellsWhatRoseAndThenLeavesItAloneForAWhile) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 21, .rate = 20}, desk);
  std::int64_t now = kStart;
  std::vector<Price> prices{4'820'000, 8'725'000, 231'800};
  for (int second = 0; second < 130; ++second) {
    show(simulator, desk, now, prices);
  }
  EXPECT_THAT(sent_by(desk, Bot::contrarian), ::testing::IsEmpty()) << "nothing has moved";
  prices[0] += prices[0] / 50;  // 2 % up
  prices[2] -= prices[2] / 50;
  for (int second = 0; second < 45; ++second) {
    show(simulator, desk, now, prices);
  }
  const std::vector<Order> orders = sent_by(desk, Bot::contrarian);
  // At once, after 21 seconds and after 42, in each of the two.
  ASSERT_EQ(orders.size(), 6U);
  for (const Order& order : orders) {
    EXPECT_EQ(order.stands, Stands::ioc);
    EXPECT_NE(order.symbol, 1U);
    EXPECT_EQ(order.side, order.symbol == 0 ? Side::sell : Side::buy);
  }
}

TEST(Simulator, TheAuctionTraderSendsOneOrderForEachCrossAndNothingBetweenThem) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 22, .rate = 20}, desk);
  std::int64_t now = kStart;
  const std::vector<Price> prices{4'820'000, 8'725'000, 231'800};
  for (int second = 0; second < 20; ++second) {
    show(simulator, desk, now, prices, Phase::pre_open);
  }
  std::vector<Order> orders = sent_by(desk, Bot::auctions);
  ASSERT_EQ(orders.size(), 3U);
  for (const Order& order : orders) {
    EXPECT_EQ(order.stands, Stands::at_the_open);
    // Far enough through the last price to trade at whatever the cross comes to.
    EXPECT_EQ(order.side == Side::buy, order.price > prices[order.symbol]);
  }
  for (int second = 0; second < 60; ++second) {
    show(simulator, desk, now, prices);
  }
  EXPECT_EQ(sent_by(desk, Bot::auctions).size(), 3U);
  for (int second = 0; second < 20; ++second) {
    show(simulator, desk, now, prices, Phase::closing_call);
  }
  orders = sent_by(desk, Bot::auctions);
  ASSERT_EQ(orders.size(), 6U);
  EXPECT_EQ(orders.back().stands, Stands::at_the_close);
}

TEST(Simulator, TheSteadyTraderSendsTheSamePieceTheSameWayEveryHalfMinuteOfADay) {
  Desk desk;
  // Many symbols, of which it takes about one in eight.
  const std::vector<Listing> many(80, listings()[2]);
  Simulator simulator(many, {.seed = 23, .rate = 0.0001}, desk);
  std::int64_t now = kStart;
  const std::vector<Price> prices(80, 231'800);
  const auto a_day = [&] {
    const std::size_t before = sent_by(desk, Bot::steady).size();
    for (int second = 0; second < 301; ++second) {
      show(simulator, desk, now, prices);
    }
    std::map<std::size_t, std::vector<Order>> by_symbol;
    const std::vector<Order> orders = sent_by(desk, Bot::steady);
    for (std::size_t i = before; i < orders.size(); ++i) {
      by_symbol[orders[i].symbol].push_back(orders[i]);
    }
    for (int second = 0; second < 3; ++second) {
      show(simulator, desk, now, prices, Phase::closed);
    }
    return by_symbol;
  };
  const auto first = a_day();
  EXPECT_GE(first.size(), 3U);
  EXPECT_LE(first.size(), 20U);
  for (const auto& [symbol, orders] : first) {
    EXPECT_EQ(orders.size(), 10U);
    for (const Order& order : orders) {
      EXPECT_EQ(order.quantity, 300);
      EXPECT_EQ(order.side, orders.front().side);
    }
  }
  const auto second = a_day();
  std::set<std::size_t> one;
  std::set<std::size_t> other;
  for (const auto& [symbol, orders] : first) {
    one.insert(symbol);
  }
  for (const auto& [symbol, orders] : second) {
    other.insert(symbol);
  }
  EXPECT_NE(one, other) << "another day, other symbols";
}

TEST(Simulator, ThePairsTraderBuysTheLaggardOfASectorAndSellsItsLeader) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 24, .rate = 20}, desk);
  std::int64_t now = kStart;
  std::vector<Price> prices{480'000, 400'000, 231'800};
  for (int second = 0; second < 305; ++second) {
    show(simulator, desk, now, prices);
  }
  EXPECT_THAT(sent_by(desk, Bot::pairs), ::testing::IsEmpty());
  prices[0] += prices[0] / 50;  // QUILO, of ZEPHA's sector; NIMBQ is alone in its own
  prices[2] += prices[2] / 10;
  for (int second = 0; second < 40; ++second) {
    show(simulator, desk, now, prices);
  }
  const std::vector<Order> orders = sent_by(desk, Bot::pairs);
  ASSERT_EQ(orders.size(), 2U);
  EXPECT_EQ(orders[0].symbol, 0U);
  EXPECT_EQ(orders[0].side, Side::sell);
  EXPECT_EQ(orders[1].symbol, 1U);
  EXPECT_EQ(orders[1].side, Side::buy);
  // About $20,000 of each: 4 lots at $49, 5 at $40.
  EXPECT_EQ(orders[0].quantity, 400);
  EXPECT_EQ(orders[1].quantity, 500);
}

TEST(Simulator, AMakerThatHoldsTooMuchLeansItsQuotesAway) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 6, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 20, Phase::continuous);
  const auto best_bid_of = [&](Bot bot) {
    Price best = 0;
    for (const auto& [key, resting] : desk.resting) {
      for (const Order& order : desk.sent) {
        if (key.first == bot && order.bot == bot && order.tag == key.second && order.symbol == 0 &&
            order.side == Side::buy) {
          best = std::max(best, resting.price);
        }
      }
    }
    return best;
  };
  const Price before = best_bid_of(Bot::maker_1);
  // Maker 1 has bought 60 round lots of QUILO: it bids lower to buy no more.
  for (const Order& order : desk.sent) {
    if (order.bot == Bot::maker_1 && order.symbol == 0 && order.side == Side::buy &&
        desk.resting.contains({order.bot, order.tag})) {
      simulator.event({.what = Event::What::fill,
                       .bot = order.bot,
                       .tag = order.tag,
                       .quantity = 6000,
                       .price = order.price});
      break;
    }
  }
  run(simulator, desk, now, 5, Phase::continuous);
  EXPECT_LT(best_bid_of(Bot::maker_1), before);
}

TEST(Simulator, AYearOfDaysMovesAsMuchAsTheVolatilitySays) {
  Desk desk;
  // No bots trade (the rate is nothing), so the fair value is all there is.
  Simulator simulator(listings(), {.seed = 9, .rate = 0.0001}, desk);
  std::int64_t now = kStart;
  std::vector<std::vector<double>> returns(3);
  std::vector<double> before(3);
  for (std::size_t symbol = 0; symbol < 3; ++symbol) {
    before[symbol] = static_cast<double>(simulator.fair(symbol));
  }
  constexpr int kDays = 252;
  for (int day = 0; day < kDays; ++day) {
    for (std::int64_t step = 0; step < 600; ++step) {
      for (std::size_t symbol = 0; symbol < 3; ++symbol) {
        simulator.state(symbol, {.phase = Phase::continuous});
      }
      now += kSecond;
      simulator.tick(now);
    }
    for (std::size_t symbol = 0; symbol < 3; ++symbol) {
      const auto after = static_cast<double>(simulator.fair(symbol));
      returns[symbol].push_back(std::log(after / before[symbol]));
      before[symbol] = after;
    }
  }
  for (std::size_t symbol = 0; symbol < 3; ++symbol) {
    const std::vector<double>& r = returns[symbol];
    const double mean = std::accumulate(r.begin(), r.end(), 0.0) / kDays;
    double square = 0;
    for (const double x : r) {
      square += (x - mean) * (x - mean);
    }
    const double daily = std::sqrt(square / (kDays - 1));
    const double expected = (listings()[symbol].volatility / 10'000.0) / std::sqrt(252.0);
    // By itself it has no jumps: those are news (stories.hpp).
    EXPECT_NEAR(daily / expected, 1.0, 0.15) << listings()[symbol].symbol;
  }
}

// A sector moves together: measured on ten-second returns, where the news of one symbol
// (rare in ten seconds, and left out) does not hide what the diffusion shares.
TEST(Simulator, SymbolsOfOneSectorMoveTogether) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 12, .rate = 0.0001}, desk);
  std::int64_t now = kStart;
  std::vector<std::vector<double>> returns(3);
  std::vector<double> before(3);
  for (std::size_t symbol = 0; symbol < 3; ++symbol) {
    before[symbol] = static_cast<double>(simulator.fair(symbol));
  }
  for (int sample = 0; sample < 20'000; ++sample) {
    for (int step = 0; step < 10; ++step) {
      for (std::size_t symbol = 0; symbol < 3; ++symbol) {
        simulator.state(symbol, {.phase = Phase::continuous});
      }
      now += kSecond;
      simulator.tick(now);
    }
    std::vector<double> r(3);
    bool news = false;
    for (std::size_t symbol = 0; symbol < 3; ++symbol) {
      const auto after = static_cast<double>(simulator.fair(symbol));
      r[symbol] = std::log(after / before[symbol]);
      news = news || std::abs(r[symbol]) > 0.015;
      before[symbol] = after;
    }
    if (!news) {
      for (std::size_t symbol = 0; symbol < 3; ++symbol) {
        returns[symbol].push_back(r[symbol]);
      }
    }
  }
  const auto correlation = [&](std::size_t a, std::size_t b) {
    double ab = 0;
    double aa = 0;
    double bb = 0;
    for (std::size_t i = 0; i < returns[a].size(); ++i) {
      ab += returns[a][i] * returns[b][i];
      aa += returns[a][i] * returns[a][i];
      bb += returns[b][i] * returns[b][i];
    }
    return ab / std::sqrt(aa * bb);
  };
  // 0.4 by construction (`kSectorShare`), less what the price's step adds.
  EXPECT_NEAR(correlation(0, 1), 0.4, 0.06);
  EXPECT_NEAR(correlation(0, 2), 0.0, 0.06);
}

TEST(Simulator, OvernightTheValueGoesBackToTheClose) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 10, .rate = 0.0001}, desk);
  std::int64_t now = kStart;
  for (std::int64_t step = 0; step < 6000; ++step) {
    simulator.state(0, {.phase = Phase::continuous, .last = 4'820'000});
    now += kSecond / 10;
    simulator.tick(now);
  }
  simulator.state(0, {.phase = Phase::closed, .last = 5'000'000});
  for (std::int64_t step = 0; step < 2400; ++step) {
    simulator.state(0, {.phase = Phase::closed, .last = 5'000'000});
    now += kSecond;
    simulator.tick(now);
  }
  EXPECT_NEAR(static_cast<double>(simulator.fair(0)), 5'000'000.0, 5'000.0);
}

TEST(Simulator, TheBotsSendAboutTheRateAndNoMore) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 11, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 30, Phase::continuous);
  const std::size_t settled = desk.log.size();
  run(simulator, desk, now, 300, Phase::continuous);
  const double per_second = static_cast<double>(desk.log.size() - settled) / 300 / 3;
  EXPECT_GT(per_second, 1.0);
  EXPECT_LT(per_second, 2 * 20.0);
}

// A machine that is too small for the usual pace, or an engine that is coming back.
TEST(Simulator, TheTradersSlowDownWhileTheExchangeTakesLongToAnswerAndComeBackAfter) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 11, .rate = 100}, desk);
  std::int64_t now = kStart;
  const auto messages = [&](std::int64_t seconds, std::int64_t answered_every) {
    const std::size_t before = desk.log.size();
    for (std::int64_t step = 0; step < seconds * 10; ++step) {
      for (std::size_t symbol = 0; symbol < simulator.symbols(); ++symbol) {
        simulator.state(symbol, shown_by(desk, symbol, desk.sent, Phase::continuous,
                                         simulator.listing(symbol).start));
      }
      now += kSecond / 10;
      simulator.tick(now);
      if (step % answered_every == answered_every - 1) {
        desk.answer(simulator);
      }
    }
    return static_cast<double>(desk.log.size() - before) / static_cast<double>(seconds);
  };
  messages(60, 1);
  const double usual = messages(30, 1);
  messages(10, 40);
  const double behind = messages(30, 40);
  EXPECT_LT(behind, usual / 4) << "an answer takes up to four seconds";
  EXPECT_GT(behind, 0);
  messages(40, 1);
  EXPECT_GT(messages(30, 1), usual / 2);
}

TEST(Simulator, AGridIsATicksAndAPriceIsPutOnItTowardCaution) {
  const Listing listing = listings()[0];
  EXPECT_EQ(tick_at(listing, 5'000), 1);
  EXPECT_EQ(tick_at(listing, kDollar), 100);
  EXPECT_EQ(on_grid(listing, 482'050, Side::buy), 482'000);
  EXPECT_EQ(on_grid(listing, 482'050, Side::sell), 482'100);
  EXPECT_EQ(on_grid(listing, 482'000, Side::sell), 482'000);
  EXPECT_EQ(on_grid(listing, 0, Side::buy), 1);
}

}  // namespace
}  // namespace dse::gateway::sim
