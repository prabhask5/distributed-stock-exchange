#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "dse/gateway/api/firms.hpp"
#include "dse/gateway/api/floor.hpp"

// § Web API: the simulated firms' pages, from what the data service pushes to the gateway.

namespace dse::gateway::api {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kThen = 1'796'221'800;

wire::FirmFigures figures(std::uint64_t account_id, const char* bot) {
  wire::FirmFigures said;
  said.account_id(account_id);
  said.name(bot);
  said.all_trades(100);
  said.with_people(7);
  return said;
}

wire::ResultRow person(std::uint64_t account_id, const std::string& name,
                       const std::vector<std::pair<std::uint64_t, std::int64_t>>& firms) {
  wire::ResultRow row;
  row.account_id(account_id);
  row.display_name(name.c_str());
  for (const auto& [firm, dollars] : firms) {
    wire::AgainstFirm against;
    against.firm_account_id(firm);
    against.trades(1);
    against.made(dollars * kDollar);
    row.firms().push_back(against);
  }
  return row;
}

wire::ResultChunk chunk(std::uint32_t number, std::uint32_t of, std::int64_t at,
                        const std::vector<wire::ResultRow>& rows) {
  wire::ResultChunk said;
  said.chunk(number);
  said.chunks(of);
  said.computed_at(at);
  for (const wire::ResultRow& row : rows) {
    said.rows().push_back(row);
  }
  return said;
}

TEST(FirmBook, AFirmHasItsNameAndOneThisVersionDoesNotKnowIsLeftOut) {
  FirmBook book;
  wire::FirmFigures maker = figures(11, "maker-1");
  maker.trades(40);
  maker.made(-12 * kDollar);
  wire::FirmTrade trade;
  trade.symbol("QUILO");
  trade.side(wire::Side::SELL);
  trade.quantity(300);
  trade.notional(14'600 * kDollar);
  maker.last_day_largest().push_back(trade);
  book.told(figures(12, "pairs"));
  book.told(maker);
  book.told(figures(13, "a-later-one"));
  const Firms body = book.firms({}, Books{});
  ASSERT_EQ(body.firms.size(), 2U);
  EXPECT_EQ(body.trades, 100U);
  EXPECT_EQ(body.with_people, 7U);
  EXPECT_EQ(body.firms[0].id, "halden-pryce");
  EXPECT_EQ(body.firms[0].kind, FirmKind::market_maker);
  EXPECT_EQ(body.firms[0].made, "-12.00");
  EXPECT_EQ(body.firms[0].last_day_largest.at(0).price, "48.66") << "in whole cents";
  EXPECT_EQ(body.firms[1].name, "Twinmarsh Research");
}

TEST(FirmBook, AFirmThatWentUnderSaysWhoCameAfterIt) {
  FirmBook book;
  wire::FirmFigures figures;
  figures.account_id(7);
  figures.name("fund-leveraged");
  figures.firm_name("Coldmere Capital");
  figures.firm_id("coldmere-capital");
  figures.since(3'000'000'000);
  book.told(figures);
  wire::ClosedFirms closed;
  // The newest first.
  for (const auto& [name, id] : {std::pair{"Ashlock Capital", "ashlock-capital"},
                                 std::pair{"Cindervane Capital", "cindervane-capital"}}) {
    wire::ClosedFirm one;
    one.name("fund-leveraged");
    one.firm_name(name);
    one.firm_id(id);
    one.made(-59 * 10'000);
    one.capital(60 * 10'000);
    closed.firms().push_back(one);
  }
  book.told(closed);
  const Firms shown = book.firms({}, Books{});
  ASSERT_EQ(shown.firms.size(), 1U);
  EXPECT_EQ(shown.firms[0].id, "coldmere-capital");
  EXPECT_EQ(shown.firms[0].name, "Coldmere Capital");
  EXPECT_TRUE(shown.firms[0].since.has_value());
  ASSERT_EQ(shown.closed.size(), 2U);
  EXPECT_EQ(shown.closed[0].followed_by, "coldmere-capital");
  EXPECT_EQ(shown.closed[1].name, "Cindervane Capital");
  EXPECT_EQ(shown.closed[1].followed_by, "ashlock-capital");
  EXPECT_EQ(shown.closed[1].made, "-59.00");
}

TEST(FirmBook, ThatThereAreNoFirmsIsNotSaidBeforeTheyCouldHaveBeenTold) {
  constexpr std::int64_t kNow = kThen * 1'000'000'000;
  FirmBook book;
  EXPECT_FALSE(book.settled(kNow));
  EXPECT_FALSE(book.settled(kNow + 14'000'000'000));
  EXPECT_TRUE(book.settled(kNow + 15'000'000'000)) << "nobody is simulated";
  FirmBook other;
  EXPECT_FALSE(other.settled(kNow));
  other.told(figures(11, "maker-1"));
  EXPECT_TRUE(other.settled(kNow));
}

TEST(FirmBook, PeopleAreRankedByTheFirmsTheyAreAheadOfAndThenByWhatTheyMade) {
  FirmBook book;
  book.told(figures(11, "maker-1"));
  book.told(figures(12, "taker"));
  book.told(
      chunk(0, 2, 5,
            {person(1, "one-big", {{11, 900}, {12, -5}}), person(2, "both", {{11, 1}, {12, 1}})}));
  EXPECT_EQ(book.results(0).people, 0U) << "half of them have come";
  book.told(chunk(1, 2, 5, {person(3, "none", {{11, -4}})}));
  const FirmResults body = book.results(3);
  std::vector<std::string> names;
  names.reserve(body.best.size());
  for (const RankedPerson& each : body.best) {
    names.push_back(each.name);
  }
  EXPECT_THAT(names, ElementsAre("both", "one-big"))
      << "who is ahead of nobody is not among the best";
  EXPECT_EQ(body.ahead_of_all, 1U);
  EXPECT_EQ(body.people, 3U);
  EXPECT_EQ(body.firms.at(0).people_ahead_percent, 66U);
  EXPECT_EQ(body.firms.at(1).people_ahead_percent, 50U);
  const OwnResults own = body.own.value_or(OwnResults{});
  EXPECT_EQ(own.standing.value_or(RankedPerson{}).rank, 3U);
  EXPECT_EQ(own.firms.size(), 1U);
  const std::optional<OwnResults> stranger = book.results(9).own;
  EXPECT_TRUE(stranger && !stranger->standing) << "signed in, and has not traded with a firm";
  EXPECT_FALSE(book.results(0).own);

  // The next working-out has fewer of them; what is left of the one before does not mix with it.
  book.told(chunk(0, 1, 6, {person(2, "both", {{11, 1}})}));
  book.told(chunk(1, 2, 5, {person(3, "none", {{11, -4}})}));
  EXPECT_EQ(book.results(0).people, 1U);
}

struct Room {
  Room() {
    floor.meet(11, "momentum");
    floor.meet(12, "contrarian");
    floor.meet(13, "pairs");
    floor.meet(14, "auctions");
    floor.meet(15, "maker-1");
    floor.meet(16, "taker");
    price("QUILO", 100);
    price("ZEPHA", 50);
  }
  void trade(std::uint64_t account, const char* symbol, std::int64_t bought, std::int64_t sold) {
    wire::FloorCell cell;
    cell.symbol(symbol);
    cell.account_id(account);
    cell.bought(bought * kDollar);
    cell.sold(sold * kDollar);
    cell.trades(1);
    wire::FloorSecond second;
    second.second(now - kFloorLag + 1);
    second.cells().push_back(cell);
    floor.traded(second);
  }
  [[nodiscard]] FloorMoving moving() const { return floor.news().moving.value_or(FloorMoving{}); }
  void price(const char* symbol, std::int64_t dollars) { floor.price(symbol, dollars * kDollar); }
  void pass(int seconds) {
    for (int i = 0; i < seconds; ++i) {
      ++now;
      while (floor.turn(now)) {
      }
    }
  }

  Floor floor;
  std::int64_t now = kThen;
};

TEST(Floor, ASecondIsTheSumOfWhatIsToldOfItAndLeavesAfterFiveMinutes) {
  Room room;
  room.pass(1);
  room.trade(11, "QUILO", 100, 0);
  room.trade(11, "QUILO", 50, 20);
  room.trade(0, "ZEPHA", 0, 70);
  room.trade(99, "ZEPHA", 5, 0);  // nobody this version knows
  room.pass(1);
  const FloorUpdate all = room.floor.update(kEverySymbol);
  EXPECT_FALSE(all.symbol);
  ASSERT_EQ(all.sides.size(), 2U);
  EXPECT_EQ(all.sides[0].firm, "trendrow-partners");
  EXPECT_EQ(all.sides[0].bought, 150);
  EXPECT_EQ(all.sides[0].sold, 20);
  EXPECT_EQ(all.sides[0].trades, 2U);
  EXPECT_FALSE(all.sides[1].firm) << "people";
  EXPECT_EQ(room.floor.update("ZEPHA").sides.size(), 1U);

  FloorSnapshot shown = room.floor.snapshot("QUILO");
  ASSERT_EQ(shown.sides.size(), sim::kFirms.size() + 2)
      << "the firms, the small traders and people";
  EXPECT_EQ(shown.sides[5].bought.size(), kFloorSeconds);
  EXPECT_EQ(shown.sides[5].bought.back(), 150);
  EXPECT_THAT(shown.prices.value_or(std::vector<std::string>{}), ElementsAre("100.00", "100.00"));
  EXPECT_FALSE(room.floor.snapshot(kEverySymbol).prices);
  EXPECT_EQ(room.floor.update("ZEPHA").price, "50.00");
  room.pass(299);
  EXPECT_EQ(room.floor.snapshot("QUILO").sides[5].bought.front(), 150);
  EXPECT_EQ(room.floor.snapshot("QUILO").prices.value_or(std::vector<std::string>{}).size(),
            kFloorSeconds);
  room.pass(1);
  EXPECT_EQ(room.floor.snapshot("QUILO").sides[5].bought.front(), 0);
}

TEST(Floor, TheSymbolThatMovedTheMostIsNamedAndNotAnotherForAFewSecondsOnly) {
  Room room;
  room.pass(60);
  EXPECT_FALSE(room.floor.news().moving) << "nothing has moved";
  room.price("QUILO", 97);
  room.pass(40);
  EXPECT_EQ(room.moving().symbol, "QUILO");
  EXPECT_EQ(room.moving().change_percent, "-3.00");
  EXPECT_EQ(room.moving().moved_percent, "-3.00");
  // 61 seconds in, less the three it is told after.
  EXPECT_EQ(room.moving().moved_at, "2026-12-02T14:30:58.000000Z");
  room.price("ZEPHA", 52);
  room.pass(10);
  EXPECT_EQ(room.moving().symbol, "QUILO") << "it has been the one for ten seconds";
  room.pass(30);
  EXPECT_EQ(room.moving().symbol, "ZEPHA");
}

TEST(Floor, AFirmThatBeginsWithASymbolIsALineAndWhatItGoesOnDoingIsNot) {
  Room room;
  room.pass(1);
  room.trade(12, "QUILO", 10, 0);
  room.pass(1);
  EXPECT_THAT(room.floor.news().events, IsEmpty()) << "what it did before is not known yet";
  room.pass(130);
  room.trade(12, "QUILO", 10, 0);
  room.trade(15, "QUILO", 0, 10);
  room.pass(20);
  room.trade(12, "QUILO", 10, 0);
  room.trade(12, "ZEPHA", 10, 0);
  room.pass(1);
  ASSERT_EQ(room.floor.news().events.size(), 1U) << "nor is another symbol within the minute";
  const FloorEvent& event = room.floor.news().events[0];
  EXPECT_EQ(event.kind, FloorEventKind::began);
  EXPECT_EQ(event.firm, "counterwick-capital");
  EXPECT_EQ(event.symbol, "QUILO");
  EXPECT_EQ(event.side, Side::buy);
}

TEST(Floor, APairAndACrossAreOneLineEach) {
  Room room;
  room.pass(130);
  room.trade(13, "QUILO", 0, 40'000);
  room.trade(13, "ZEPHA", 40'000, 0);
  room.pass(1);
  room.trade(14, "QUILO", 100, 0);
  room.trade(14, "ZEPHA", 0, 100);
  room.pass(1);
  ASSERT_EQ(room.floor.news().events.size(), 2U);
  const FloorEvent& cross = room.floor.news().events[0];
  EXPECT_EQ(cross.kind, FloorEventKind::crossed);
  EXPECT_EQ(cross.symbols, 2U);
  const FloorEvent& pair = room.floor.news().events[1];
  EXPECT_EQ(pair.kind, FloorEventKind::paired);
  EXPECT_EQ(pair.symbol, "ZEPHA");
  EXPECT_EQ(pair.sold, "QUILO");
}

TEST(Floor, TheLargestTradeOfFiveMinutesIsALine) {
  Room room;
  room.pass(10);
  room.trade(16, "QUILO", 5'000, 0);
  room.pass(300);
  room.trade(16, "QUILO", 4'000, 0);
  room.pass(1);
  ASSERT_EQ(room.floor.news().events.size(), 1U) << "the larger one is more than five minutes old";
  EXPECT_EQ(room.floor.news().events[0].kind, FloorEventKind::large);
  EXPECT_EQ(room.floor.news().events[0].dollars, 4'000);
  room.trade(16, "ZEPHA", 0, 3'900);
  room.trade(15, "ZEPHA", 90'000, 0);  // a market maker's is what others took
  room.pass(1);
  EXPECT_EQ(room.floor.news().events.size(), 1U);
}

}  // namespace
}  // namespace dse::gateway::api
