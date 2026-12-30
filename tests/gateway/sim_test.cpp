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
    const Price fair = simulator.believed(symbol);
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
    // Four, five and six levels a side.
    EXPECT_EQ((levels[{Bot::maker_1, Side::buy}]), 4) << symbol;
    EXPECT_EQ((levels[{Bot::maker_1, Side::sell}]), 4) << symbol;
    EXPECT_EQ((levels[{Bot::maker_2, Side::buy}]), 5) << symbol;
    EXPECT_EQ((levels[{Bot::maker_3, Side::sell}]), 6) << symbol;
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
  EXPECT_EQ(makers_resting(), 3 * (4 + 5 + 6) * 2);
  run(simulator, desk, now, 2, Phase::continuous, true);
  EXPECT_EQ(makers_resting(), 0) << "a limit state takes every quote away";
  run(simulator, desk, now, 20, Phase::continuous);
  EXPECT_EQ(makers_resting(), 3 * (4 + 5 + 6) * 2);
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
  // The two do not arrive at the same moment, and either may be first.
  const Order& leader = orders[0].symbol == 0 ? orders[0] : orders[1];
  const Order& laggard = orders[0].symbol == 0 ? orders[1] : orders[0];
  EXPECT_EQ(leader.symbol, 0U);
  EXPECT_EQ(leader.side, Side::sell);
  EXPECT_EQ(laggard.symbol, 1U);
  EXPECT_EQ(laggard.side, Side::buy);
  // About $20,000 of each: 4 lots at $49, 5 at $40.
  EXPECT_EQ(leader.quantity, 400);
  EXPECT_EQ(laggard.quantity, 500);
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

// Nobody sets the price: whoever takes the makers' offers moves what they believe.
TEST(Simulator, MakersWhoseOffersAreTakenBelieveMoreAndTheirNeighboursALittle) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 9, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 20, Phase::continuous);
  const std::vector<Price> before{simulator.believed(0), simulator.believed(1),
                                  simulator.believed(2)};
  for (int times = 0; times < 40; ++times) {
    for (const Order& order : std::vector<Order>(desk.sent)) {
      const auto resting = desk.resting.find({order.bot, order.tag});
      if (order.bot <= Bot::maker_3 && order.symbol == 0 && order.side == Side::sell &&
          resting != desk.resting.end()) {
        simulator.event({.what = Event::What::fill,
                         .bot = order.bot,
                         .tag = order.tag,
                         .quantity = resting->second.quantity,
                         .price = resting->second.price});
        simulator.event({.what = Event::What::done, .bot = order.bot, .tag = order.tag});
        desk.resting.erase(resting);
        break;
      }
    }
    run(simulator, desk, now, 1, Phase::continuous);
  }
  const auto rose = [&](std::size_t symbol) {
    return (static_cast<double>(simulator.believed(symbol)) / static_cast<double>(before[symbol])) -
           1;
  };
  EXPECT_GT(rose(0), 0.0005);
  EXPECT_GT(rose(0), 2 * std::abs(rose(1))) << "its neighbour learns a part of it";
}

TEST(Simulator, WhatIsSaidOfTheFundMovesEveryCompany) {
  Desk desk;
  std::vector<Listing> all = listings();
  all.push_back(all.back());
  all.back().symbol = "WHOLE";
  all.back().fund = true;
  Simulator simulator(all, {.seed = 9, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 20, Phase::continuous);
  for (std::size_t fund = 0; fund < kFirms.size(); ++fund) {
    simulator.has(static_cast<Bot>(fund), 1e9, std::vector<std::int64_t>(4, 100'000));
  }
  desk.sent.clear();
  simulator.news({.effects = {{.symbol = 3, .shift = -0.04}}, .mood = -0.3});
  run(simulator, desk, now, 40, Phase::continuous);
  // Nobody moves the price for them: those who read it sell, in all of them.
  std::array<int, 4> sold{};
  for (const Order& order : desk.sent) {
    if (order.why == Why::news) {
      sold.at(order.symbol) += order.side == Side::sell ? 1 : -1;
    }
  }
  for (std::size_t symbol = 0; symbol < 3; ++symbol) {
    EXPECT_GT(sold.at(symbol), 2) << symbol;
  }
}

TEST(Simulator, ALeadMakerIsThereAlmostAlwaysAndItsRecordSaysSo) {
  Desk desk;
  Simulator simulator(listings(), {.seed = 9, .rate = 20}, desk);
  std::int64_t now = kStart;
  run(simulator, desk, now, 120, Phase::continuous);
  std::set<Bot> leads;
  for (std::size_t symbol = 0; symbol < 3; ++symbol) {
    const Duty duty = simulator.duty(symbol);
    leads.insert(duty.lead);
    EXPECT_GT(duty.present, 0.95) << symbol;
    EXPECT_LE(duty.present, 1.0) << symbol;
    EXPECT_LE(duty.at_best, 1.0) << symbol;
    EXPECT_GT(duty.apart, 0) << symbol;
    EXPECT_LT(duty.apart, 0.04) << symbol;
  }
  EXPECT_EQ(leads.size(), 3U) << "each of the three makers has one";
  // It is counted by the day.
  run(simulator, desk, now, 3, Phase::closed);
  EXPECT_EQ(simulator.duty(0).present, 0);
}

TEST(Simulator, EverybodyIsAtADistanceOfItsOwnAndNoSmallTraderIsNear) {
  std::set<std::int64_t> distances;
  for (std::size_t bot = 0; bot < kFirms.size(); ++bot) {
    distances.insert(Simulator::distance(static_cast<Bot>(bot)));
  }
  EXPECT_GE(distances.size(), 12U);
  constexpr std::int64_t kMillisecond = 1'000'000;
  EXPECT_LT(Simulator::distance(Bot::high_speed), kMillisecond / 50);
  for (std::size_t i = 0; i < kCrowd; ++i) {
    EXPECT_GT(Simulator::distance(small_trader(i)), 20 * kMillisecond);
    EXPECT_LT(Simulator::distance(small_trader(i)), 1'000 * kMillisecond);
  }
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
