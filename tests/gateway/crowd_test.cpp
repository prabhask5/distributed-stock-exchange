// § News and § Simulator, "The crowd": the stories by themselves, and who answers a headline when.
// The market the traders see here is a stand-in that a test sets.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/gateway/sim/minds.hpp"
#include "dse/gateway/sim/stories.hpp"

namespace dse::gateway::sim {
namespace {

using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::int64_t kSecond = 1'000'000'000;

std::vector<Subject> subjects() {
  std::vector<Subject> all;
  for (const auto& [symbol, name, sector] :
       std::initializer_list<std::tuple<const char*, const char*, const char*>>{
           {"DRAXL", "Draxel Semiconductors", "Technology"},
           {"HOLME", "Holmefield Foods", "Consumer Staples"},
           {"ILEXA", "Ilexa Homes", "Consumer Discretionary"},
           {"KORVI", "Korvina Pharma", "Health Care"},
           {"MIRRW", "Mirrowfield Bank", "Financials"},
           {"OLVAN", "Olvana Energy", "Energy"},
           {"QUILO", "Quillon Logistics", "Industrials"},
           {"WEFTA", "Weftar Materials", "Materials"},
           {"YARRO", "Yarrowgate Games", "Communication Services"},
       }) {
    all.push_back({.symbol = symbol, .name = name, .sector = sector, .price = 500'000});
  }
  all.push_back({.symbol = "WHOLE", .name = "The Whole Market", .sector = "Fund", .fund = true});
  return all;
}

TEST(Stories, EachCanBeToldWithNothingLeftOutOfIt) {
  Random random(1);
  const std::vector<Subject> companies = subjects();
  std::set<std::string_view> ids;
  for (const Story& one : stories()) {
    SCOPED_TRACE(one.id);
    EXPECT_TRUE(ids.insert(one.id).second);
    EXPECT_EQ(story(one.id), &one);
    const wire::Headline headline = tell(one, companies, random).value_or(wire::Headline{});
    EXPECT_NE(headline.id(), 0U);
    EXPECT_FALSE(std::string{headline.title().c_str()}.empty());
    EXPECT_THAT(std::string{headline.title().c_str()} + headline.detail().c_str(),
                Not(HasSubstr("{")));
    EXPECT_THAT(headline.effects(), Not(IsEmpty()));
    for (const wire::HeadlineEffect& effect : headline.effects()) {
      EXPECT_STRNE(effect.symbol().c_str(), "WHOLE");
      EXPECT_LE(std::abs(effect.shift_bp()), 5'000);
    }
    EXPECT_LE(std::abs(headline.mood_bp()), 10'000);
  }
  EXPECT_GE(ids.size(), 40U);
}

TEST(Stories, AStoryOfACompanyIsOfTheOneThatIsNamedAndOfNoneThatIsNot) {
  Random random(1);
  const std::vector<Subject> companies = subjects();
  const auto of_one = std::ranges::find_if(
      stories(), [](const Story& one) { return one.title.contains("{company}"); });
  ASSERT_NE(of_one, stories().end());
  const wire::Headline headline =
      tell(*of_one, companies, random, "KORVI").value_or(wire::Headline{});
  ASSERT_THAT(headline.effects(), Not(IsEmpty()));
  EXPECT_THAT(headline.title().c_str(), HasSubstr("Korvina Pharma"));
  EXPECT_STREQ(headline.effects().front().symbol().c_str(), "KORVI");
  EXPECT_FALSE(tell(*of_one, companies, random, "NOBODY").has_value());
  EXPECT_FALSE(tell(*of_one, companies, random, "WHOLE").has_value());
  EXPECT_FALSE(tell(*of_one, {}, random).has_value());
  EXPECT_EQ(story("no-such-story"), nullptr);
}

TEST(Stories, EachCompanySaysWhatItEarnedOnEveryFourthDayTheSameWhereverItIsWorkedOut) {
  const std::vector<Subject> companies = subjects();
  std::map<std::string, int> days;
  for (std::int64_t day = 100; day < 108; ++day) {
    const std::vector<Results> found = results_of(day, companies);
    const std::vector<Results> again = results_of(day, companies);
    ASSERT_EQ(found.size(), again.size());
    EXPECT_TRUE(std::ranges::is_sorted(found, {}, &Results::at));
    for (std::size_t i = 0; i < found.size(); ++i) {
      EXPECT_EQ(found[i].symbol, again[i].symbol);
      EXPECT_EQ(found[i].earned, again[i].earned);
      EXPECT_GT(found[i].at, 0);
      EXPECT_LT(found[i].at, 1);
      EXPECT_GT(found[i].expected, 0);
      ++days[found[i].symbol];
    }
  }
  EXPECT_EQ(days.size(), companies.size() - 1);
  for (const auto& [symbol, times] : days) {
    EXPECT_EQ(times, 2) << symbol;
  }
}

TEST(Stories, ADayHasAFewBigOnesAndNoTwoOnTopOfEachOther) {
  NewsDesk desk(7);
  const std::vector<Subject> companies = subjects();
  constexpr int kDays = 20;
  constexpr int kDay = 22'740;
  int told = 0;
  int shocks = 0;
  for (std::int64_t day = 0; day < kDays; ++day) {
    int last_drawn = -1'000;
    for (int at = 0; at < kDay; ++at) {
      const double gone = static_cast<double>(at) / kDay;
      for (const wire::Headline& headline : desk.turn(day, gone, 1, kDay, companies)) {
        ++told;
        if (headline.kind() != wire::HeadlineKind::COMPANY_RESULTS) {
          EXPECT_GE(at - last_drawn, 89);
          shocks += std::abs(headline.mood_bp()) >= 2'500 ? 1 : 0;
        }
        last_drawn = at;
      }
    }
  }
  EXPECT_GT(told, kDays * 35);
  EXPECT_LT(told, kDays * 80);
  EXPECT_GE(shocks, kDays / 4);
  EXPECT_LE(shocks, kDays * 3);
}

TEST(Stories, ADeskThatStartsInTheMiddleOfADayDoesNotSayAgainWhatWasDue) {
  const std::vector<Subject> companies = subjects();
  const std::vector<Results> due = results_of(3, companies);
  ASSERT_FALSE(due.empty());
  NewsDesk desk(1);
  EXPECT_THAT(desk.turn(3, due.back().at + 0.001, 0.1, 22'740, companies), IsEmpty());
}

/// An open market of three companies, of which the first has news: how far its price has to go.
struct Market {
  explicit Market(double shift) : gap(shift) {
    for (std::size_t bot = 0; bot < kBots; ++bot) {
      const std::vector<std::int64_t> shares(3, is_small(static_cast<Bot>(bot)) ? 50 : 1'000'000);
      minds.has(static_cast<Bot>(bot), is_small(static_cast<Bot>(bot)) ? 5'000 : 1e9, shares);
    }
    const News news{.effects = {{.symbol = 0, .shift = shift}}, .mood = shift};
    minds.news(news, now);
  }
  /// Everything that is wished for over `seconds` more; the price has followed the news by then
  /// when `followed`.
  std::vector<Wish> run(double seconds, bool followed = false) {
    std::vector<Wish> wishes;
    const double left = followed ? 0 : gap;
    std::vector<Seen> seen(3);
    for (Seen& one : seen) {
      one.shown = {
          .phase = Phase::continuous, .best_bid = 499'900, .best_ask = 500'100, .last = 500'000};
    }
    seen[0].gap = left;
    seen[0].busy = 6;
    for (int turn = 0; turn < static_cast<int>(seconds * 10); ++turn) {
      now += kSecond / 10;
      minds.act(now, 0.1, seen, [&](const Wish& wish) { wishes.push_back(wish); });
    }
    return wishes;
  }
  Minds minds{3, 11, 100};
  double gap;
  std::int64_t now = 1'000 * kSecond;
};

std::set<Bot> who(const std::vector<Wish>& wishes, Why why, Side side) {
  std::set<Bot> found;
  for (const Wish& wish : wishes) {
    if (wish.symbol == 0 && wish.why == why && wish.side == side) {
      found.insert(wish.bot);
    }
  }
  return found;
}

TEST(Minds, TheQuickAnswerAHeadlineFirstTheSmallLaterAndTheValueFirmLast) {
  Market market(-0.08);
  const std::set<Bot> first = who(market.run(3), Why::news, Side::sell);
  EXPECT_THAT(first, Contains(Bot::high_speed));
  EXPECT_THAT(first, Contains(Bot::news));
  EXPECT_THAT(first, Not(Contains(Bot::short_seller)));
  EXPECT_TRUE(std::ranges::none_of(first, is_small));

  const std::set<Bot> then = who(market.run(30), Why::news, Side::sell);
  EXPECT_THAT(then, Contains(Bot::short_seller));
  EXPECT_THAT(then, Contains(Bot::cautious));
  EXPECT_THAT(then, Not(Contains(Bot::growth))) << "it answers good news alone";
  EXPECT_THAT(then, Not(Contains(Bot::world_events))) << "nor is this about the world";
  EXPECT_TRUE(std::ranges::any_of(then, is_small));

  // The price has gone all the way: nobody sells after it, and one buys what is cheap now.
  const std::vector<Wish> late = market.run(80, true);
  EXPECT_THAT(who(late, Why::news, Side::sell), Not(Contains(Bot::news)));
  EXPECT_THAT(who(late, Why::cheap, Side::buy), Contains(Bot::value));
}

TEST(Minds, HowEverybodyFeelsGoesBackToCalm) {
  Market market(-0.4);
  EXPECT_LT(market.minds.mood(), -0.39);
  market.run(240);
  EXPECT_NEAR(market.minds.mood(), -0.2, 0.01);
}

TEST(Minds, ASmallTraderSpendsNoMoreThanItHasAndSellsNoMoreThanItHolds) {
  Minds minds(3, 5, 400);
  std::vector<Seen> seen(3);
  for (Seen& one : seen) {
    one.shown = {.phase = Phase::continuous, .last = 500'000};
  }
  std::map<Bot, double> cash;
  std::map<std::pair<Bot, std::size_t>, std::int64_t> shares;
  for (std::size_t index = 0; index < kCrowd; ++index) {
    const std::vector<std::int64_t> none(3, 0);
    minds.has(small_trader(index), 1'000, none);
    cash[small_trader(index)] = 1'000;
  }
  std::int64_t now = kSecond;
  int trades = 0;
  for (int turn = 0; turn < 6'000; ++turn) {
    now += kSecond / 10;
    std::vector<Wish> wishes;
    minds.act(now, 0.1, seen, [&](const Wish& wish) { wishes.push_back(wish); });
    for (const Wish& wish : wishes) {
      if (!is_small(wish.bot)) {
        continue;
      }
      ++trades;
      ASSERT_GT(wish.quantity, 0);
      const std::int64_t way = wish.side == Side::buy ? wish.quantity : -wish.quantity;
      cash[wish.bot] -= static_cast<double>(way) * 50;
      shares[{wish.bot, wish.symbol}] += way;
      ASSERT_GE(cash[wish.bot], 0) << bot_name(wish.bot);
      ASSERT_GE((shares[{wish.bot, wish.symbol}]), 0) << bot_name(wish.bot);
      minds.filled(wish.bot, wish.symbol, wish.side, wish.quantity, 500'000);
    }
  }
  EXPECT_GT(trades, 1'000);
}

TEST(Minds, AFirmThatHasToSellDoesWhateverThePriceIs) {
  Market market(0);
  market.minds.news({.effects = {{.symbol = 1, .shift = -0.06}, {.symbol = 2, .shift = -0.03}},
                     .mood = -0.3,
                     .forced = true},
                    market.now);
  int sold = 0;
  for (const Wish& wish : market.run(30)) {
    if (wish.bot == Bot::leveraged && wish.why == Why::forced) {
      ++sold;
      EXPECT_EQ(wish.symbol, 1U) << "what is hit hardest goes first";
      EXPECT_EQ(wish.side, Side::sell);
    }
  }
  EXPECT_GT(sold, 10);
}

TEST(Minds, TheIndexFundTradesOnceInEachCompanyAndAtTheClose) {
  Minds minds(3, 5, 100);
  std::vector<Seen> seen(3);
  for (Seen& one : seen) {
    one.shown = {.phase = Phase::closing_call, .last = 500'000};
  }
  std::multiset<std::size_t> traded;
  for (int turn = 1; turn < 100; ++turn) {
    minds.act(turn * kSecond, 0.1, seen, [&](const Wish& wish) {
      if (wish.bot == Bot::index_fund) {
        EXPECT_EQ(wish.stands, Stands::at_the_close);
        traded.insert(wish.symbol);
      }
    });
  }
  EXPECT_EQ(traded, (std::multiset<std::size_t>{0, 1, 2}));
}

}  // namespace
}  // namespace dse::gateway::sim
