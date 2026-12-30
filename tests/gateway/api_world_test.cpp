#include "dse/gateway/api/world.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <tuple>

// § News and § Web API: the world around the companies, from what the data service pushes.

namespace dse::gateway::api {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kDay = 86'400 * kSecond;
constexpr std::int64_t kNow = 1'796'221'800;

wire::Statistics statistics(std::int64_t last, std::int64_t close) {
  wire::Statistics said;
  said.last(last * kDollar);
  said.previous_close(close * kDollar);
  return said;
}

/// Two companies and the fund, a firm, a maker and a small trader.
struct Room {
  Room() {
    for (const auto& [symbol, shares, base, fund] :
         {std::tuple{"QUILO", 1'000, 50, false}, std::tuple{"MIRRW", 2'500, 20, false},
          std::tuple{"WHOLE", 10, 100, true}}) {
      wire::Company company;
      company.symbol(symbol);
      company.shares(shares);
      company.base(base * kDollar);
      company.fund(fund);
      world.told(company);
      wire::Instrument instrument;
      instrument.symbol(symbol);
      instrument.display_name(std::string{"Example "} + symbol);
      instrument.sector("Energy");
      instrument.reference_price(base * kDollar);
      instruments.push_back(instrument);
      price(symbol, base, base);
    }
    world.listed(instruments, trading::Schedule{});
    meet(11, "fund-news");
    meet(12, "maker-1");
    meet(13, "small-001");
  }
  void meet(std::uint64_t account_id, const char* bot) {
    wire::FirmFigures figures;
    figures.account_id(account_id);
    figures.name(bot);
    figures.trades(5);
    figures.made(7 * kDollar);
    world.told(figures);
  }
  void price(const char* symbol, std::int64_t last, std::int64_t close) {
    wire::BookSnapshot chunk;
    chunk.market_id(1);
    chunk.symbol(symbol);
    chunk.md_stream_seq(1);
    chunk.chunk_count(1);
    chunk.snapshot_id(++snapshots);
    chunk.statistics(statistics(last, close));
    books.resume(1, 2);
    books.snapshot(chunk);
  }
  void trade(std::int64_t second, std::uint64_t account_id, const char* symbol, std::int64_t bought,
             std::int64_t sold) {
    wire::FloorSecond said;
    said.second(second);
    wire::FloorCell cell;
    cell.account_id(account_id);
    cell.symbol(symbol);
    cell.bought(bought * kDollar);
    cell.sold(sold * kDollar);
    cell.trades(1);
    said.cells().push_back(cell);
    world.traded(said);
  }
  static wire::Headline headline(std::uint64_t id, std::int64_t at) {
    wire::Headline made;
    made.id(id);
    made.at(at * kSecond);
    made.kind(wire::HeadlineKind::COMPANY_NEWS);
    made.title("Example QUILO finds something");
    wire::HeadlineEffect effect;
    effect.symbol("QUILO");
    effect.shift_bp(400);
    made.effects().push_back(effect);
    return made;
  }
  Books books;
  World world;
  std::uint64_t snapshots = 0;
  std::vector<wire::Instrument> instruments;
};

TEST(World, TheIndexCountsEveryCompanyByItsSharesAndNotTheFund) {
  Room room;
  EXPECT_EQ(room.world.update(kNow, room.books).index.value, "1000.00");
  room.price("QUILO", 55, 50);
  room.price("WHOLE", 900, 100);
  const IndexInfo index = room.world.update(kNow + 1, room.books).index;
  EXPECT_EQ(index.value, "1050.00");
  EXPECT_EQ(index.change_percent, "5.00");
}

TEST(World, ASecondSaysHowManyTradesThereWereAndWhoMadeThem) {
  Room room;
  room.trade(kNow, 12, "QUILO", 0, 900);
  room.trade(kNow, 13, "QUILO", 100, 0);
  room.trade(kNow, 0, "QUILO", 800, 0);
  room.trade(kNow, 99, "QUILO", 0, 0);  // nobody this version knows
  const WorldUpdate update = room.world.update(kNow, room.books);
  EXPECT_EQ(update.trades, 2U);
  EXPECT_EQ(update.dollars, 900);
  const WorldTrades trades = room.world.trades(kNow);
  ASSERT_THAT(trades.moves, SizeIs(3));
  EXPECT_EQ(trades.moves[0].trader, "halden-pryce");
  EXPECT_EQ(trades.moves[0].net, -900);
  EXPECT_EQ(trades.moves[1].trader, "people");
  EXPECT_EQ(trades.moves[2].trader, "small-001");
  EXPECT_THAT(room.world.trades(kNow + 1).moves, IsEmpty());
}

TEST(World, TheMoodIsWhatFirmsAndSmallTradersDoAndNotTheMarketMakers) {
  Room room;
  for (std::int64_t second = kNow; second < kNow + 120; ++second) {
    room.trade(second, 11, "QUILO", 0, 500);
    room.trade(second, 13, "QUILO", 500, 0);
    room.trade(second, 12, "QUILO", 90'000, 0);
    std::ignore = room.world.update(second, room.books);
  }
  const MoodInfo mood = room.world.update(kNow + 120, room.books).mood;
  EXPECT_LT(mood.firms, -60);
  EXPECT_GT(mood.small, 60);
}

TEST(World, WhoMovedASymbolIsNamedWithTheHeadlineBehindIt) {
  Room room;
  EXPECT_TRUE(room.world.told(room.headline(7, kNow), room.books));
  EXPECT_FALSE(room.world.told(room.headline(7, kNow), room.books)) << "told again";
  std::ignore = room.world.update(kNow, room.books);
  room.trade(kNow + 1, 11, "QUILO", 700, 100);
  room.trade(kNow + 2, 11, "QUILO", 100, 0);
  room.trade(kNow + 2, 12, "QUILO", 0, 700);
  room.trade(kNow + 2, 13, "MIRRW", 5, 0);
  room.price("QUILO", 51, 50);
  std::ignore = room.world.update(kNow + 2, room.books);
  const Movers movers = room.world.movers("QUILO", 60, (kNow + 3) * kSecond);
  EXPECT_EQ(movers.change_percent, "2.00");
  ASSERT_THAT(movers.buyers, SizeIs(1));
  EXPECT_EQ(movers.buyers[0].trader, "farrow-gale");
  EXPECT_EQ(movers.buyers[0].bought, 800);
  EXPECT_EQ(movers.buyers[0].trades, 2U);
  ASSERT_THAT(movers.sellers, SizeIs(1));
  EXPECT_EQ(movers.sellers[0].name, "Halden Pryce");
  ASSERT_TRUE(movers.headline.has_value());
  const api::Headline behind = movers.headline.value_or(api::Headline{});
  EXPECT_EQ(behind.id, "7");
  ASSERT_THAT(behind.about, SizeIs(1));
  EXPECT_TRUE(behind.about[0].good);
  EXPECT_EQ(behind.about[0].moved_percent, "2.00");
  EXPECT_THAT(room.world.movers("MIRRW", 60, (kNow + 3) * kSecond).buyers, SizeIs(1));
}

TEST(World, WhatATraderHasMadeIsSaidOverADayAWeekAMonthAndAll) {
  Room room;
  wire::Fortune fortune;
  fortune.account_id(13);
  fortune.trader("small-001");
  fortune.at(100 * kDay);
  fortune.equity(5'100 * kDollar);
  fortune.made(100 * kDollar);
  fortune.times_broke(2);
  for (const auto& [day, made] :
       {std::pair{60, 10}, std::pair{69, 20}, std::pair{92, 130}, std::pair{99, 95}}) {
    wire::FortunePoint point;
    point.at(day * kDay);
    point.made(made * kDollar);
    fortune.days().push_back(point);
  }
  room.world.told(fortune);
  const TraderPage page = room.world.trader("small-001").value_or(TraderPage{});
  EXPECT_TRUE(page.trader.small);
  EXPECT_EQ(page.trader.kind, TraderKind::dip_buyer);
  EXPECT_EQ(page.trader.worth, "5100.00");
  EXPECT_EQ(page.trader.made.day, "7.00");
  EXPECT_EQ(page.trader.made.week, "-30.00");
  EXPECT_EQ(page.trader.made.month, "80.00");
  EXPECT_EQ(page.trader.made.all, "100.00");
  EXPECT_EQ(page.trader.times_broke, 2U);
  ASSERT_THAT(page.history, SizeIs(5)) << "each day, and now";
  EXPECT_EQ(page.history.back().made, "100.00");
  EXPECT_FALSE(room.world.trader("nobody"));
  EXPECT_THAT(room.world.traders().traders, SizeIs(3));
  const TraderPage firm = room.world.trader("halden-pryce").value_or(TraderPage{});
  EXPECT_EQ(firm.trader.id, "halden-pryce");
  EXPECT_FALSE(firm.trader.worth.has_value());

  // A person's own, by the account, and those of a kind added up.
  const AccountHistory own = room.world.account(13).value_or(AccountHistory{});
  EXPECT_EQ(own.made.day, "5.00");
  EXPECT_FALSE(room.world.account(12));
  wire::ExchangeDays days;
  days.at(100 * kDay);
  wire::ExchangeDay day;
  day.at(99 * kDay);
  day.trades(4);
  day.index_value(101'250);
  days.days().push_back(day);
  room.world.told(days);
  const ExchangeHistory history = room.world.history();
  ASSERT_THAT(history.days, SizeIs(1));
  EXPECT_EQ(history.days[0].index, "1012.50");
  ASSERT_THAT(history.kinds, SizeIs(1));
  EXPECT_EQ(history.kinds[0].history.back().made, "100.00");
}

TEST(World, ARemarkIsInTheDiaryOfItsTraderAndOnTheWireOnce) {
  Room room;
  wire::Said said;
  said.account_id(13);
  said.name("small-001");
  said.symbol("QUILO");
  said.quantity(12);
  said.price(50 * kDollar);
  said.at(kNow * kSecond);
  said.why(static_cast<std::uint8_t>(Why::fall));
  room.world.told(said);
  const WorldUpdate update = room.world.update(kNow, room.books);
  ASSERT_THAT(update.remarks, SizeIs(1));
  EXPECT_EQ(update.remarks[0].why, Why::fall);
  EXPECT_EQ(update.remarks[0].symbol, "QUILO");
  EXPECT_THAT(room.world.update(kNow + 1, room.books).remarks, IsEmpty());
  const TraderPage page = room.world.trader("small-001").value_or(TraderPage{});
  EXPECT_THAT(page.diary, SizeIs(1));
  EXPECT_THAT(room.world.snapshot(room.books).remarks, SizeIs(1));
}

TEST(World, TheCalendarSaysWhatIsExpectedAndOnlyThenWhatWasEarned) {
  Room room;
  // In the middle of a session of the eight-hour day.
  const std::int64_t now = ((1'800'000'000 / 28'800) * 28'800 + 16'000) * kSecond;
  const std::int64_t today = 1'800'000'000 / 28'800;
  for (const auto& [symbol, day, at] : std::initializer_list<std::tuple<const char*, int, int>>{
           {"QUILO", 0, 500}, {"MIRRW", 1, 5'000}}) {
    wire::Company company;
    company.symbol(symbol);
    company.shares(1'000'000);
    company.sales(40'000'000);
    company.earned(7'000);
    company.expected(8'000);
    company.will_say(9'000);
    company.results_day(today + day);
    company.results_at_bp(static_cast<std::uint32_t>(at));
    room.world.told(company);
  }
  const News news = room.world.news(now, room.books);
  ASSERT_THAT(news.calendar, SizeIs(2));
  ASSERT_TRUE(news.bank.has_value());
  EXPECT_TRUE(news.bank->next_time.has_value());
  // What a company will say is nowhere before it says so.
  const Companies companies = room.world.companies(now);
  EXPECT_THAT(write(companies), ::testing::HasSubstr("\"earned\":\"0.90\""));
  EXPECT_THAT(write(companies), ::testing::HasSubstr("\"earned\":\"0.70\""));
  EXPECT_TRUE(std::ranges::is_sorted(news.calendar, {}, &ResultsDate::time));
  for (const ResultsDate& date : news.calendar) {
    EXPECT_NE(date.symbol, "WHOLE");
    EXPECT_EQ(date.earned.has_value(), date.time <= "2027-01-15T12:26:40Z") << date.time;
  }
}

TEST(World, ARaceIsTheNewestFirstOfItsCompanyAndOfAll) {
  Room room;
  for (int number = 1; number <= 40; ++number) {
    wire::RaceRun race;
    race.symbol(number % 2 == 0 ? "QUILO" : "MIRRW");
    race.at((kNow + number) * kSecond);
    race.price(number * kDollar);
    wire::RaceRunner runner;
    runner.trader("fund-speed");
    runner.nanoseconds(7'400);
    runner.won(true);
    race.runners().push_back(runner);
    runner.trader("of-a-later-version");
    race.runners().push_back(runner);
    room.world.told(race);
  }
  const Races own = room.world.races("QUILO");
  ASSERT_THAT(own.races, SizeIs(8));
  EXPECT_EQ(own.races.front().price, "40.00");
  ASSERT_THAT(own.races.front().runners, SizeIs(1));
  EXPECT_EQ(own.races.front().runners.front().name, "Nanowick");
  EXPECT_EQ(own.races.front().runners.front().microseconds, 7.4);
  EXPECT_THAT(room.world.races("").races, SizeIs(30));
  EXPECT_THAT(room.world.races("NOBODY").races, IsEmpty());
}

TEST(World, AFirmThatFollowedAnotherHasItsNameAndItsPage) {
  Room room;
  wire::FirmFigures figures;
  figures.account_id(11);
  figures.name("fund-news");
  figures.firm_name("Ashlock Partners");
  figures.firm_id("ashlock-partners");
  figures.since(kNow * kSecond);
  room.world.told(figures);
  const TraderPage page = room.world.trader("ashlock-partners").value_or(TraderPage{});
  EXPECT_EQ(page.trader.name, "Ashlock Partners");
  EXPECT_TRUE(page.trader.since.has_value());
  EXPECT_LT(page.trader.distance_us, 1'000);
  EXPECT_FALSE(room.world.trader("farrow-gale").has_value());
}

TEST(World, TheOwnerLetsAStoryOutOfACompanyOfChoice) {
  Room room;
  EXPECT_FALSE(World::stories().stories.empty());
  const wire::Headline headline =
      room.world.let_out({.story = "big-order", .symbol = "MIRRW"}, 5).value_or(wire::Headline{});
  EXPECT_TRUE(headline.by_owner());
  ASSERT_EQ(headline.effects().size(), 1U);
  EXPECT_STREQ(headline.effects()[0].symbol().c_str(), "MIRRW");
  EXPECT_FALSE(room.world.let_out({.story = "nothing", .symbol = std::nullopt}, 5));
}

}  // namespace
}  // namespace dse::gateway::api
