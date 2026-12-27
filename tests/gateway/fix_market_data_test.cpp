#include "dse/gateway/fix_market_data.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <quickfix/DataDictionary.h>
#include <quickfix/Group.h>
#include <quickfix/Message.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/fix_messages.hpp"

// § Gateway: market data and the security list as FIX shows them.

namespace dse::gateway::fix {
namespace {

using ::testing::ElementsAre;

constexpr char kSoh = '\x01';
constexpr std::uint16_t kEverything = 0x3FF;

const FIX::DataDictionary& dictionary() {
  static const FIX::DataDictionary made = [] {
    std::istringstream text{std::string{dictionary_xml()}};
    return FIX::DataDictionary{text};
  }();
  return made;
}

/// A message from a client, parsed and checked against the dictionary.
FIX::Message taken(std::string_view type, std::string_view body) {
  std::string inner = "35=" + std::string{type} +
                      "|49=CLIENT|56=DSE|34=2|52=20261201-14:30:00.000|" + std::string{body} + "|";
  std::ranges::replace(inner, '|', kSoh);
  std::string text = "8=FIX.4.4" + std::string{kSoh} + "9=" + std::to_string(inner.size()) +
                     std::string{kSoh} + inner;
  unsigned sum = 0;
  for (const char c : text) {
    sum += static_cast<unsigned char>(c);
  }
  std::string check = std::to_string(sum % 256);
  check.insert(0, 3 - check.size(), '0');
  FIX::Message message{text + "10=" + check + std::string{kSoh}, dictionary(), true};
  dictionary().validate(message);
  return message;
}

/// What the gateway sends, as a session would complete it: checked against
/// the dictionary, and given as its body with bars for the separators.
std::string sent(FIX::Message& message) {
  message.getHeader().setField(FIX::FIELD::BeginString, "FIX.4.4");
  message.getHeader().setField(FIX::FIELD::SenderCompID, "DSE");
  message.getHeader().setField(FIX::FIELD::TargetCompID, "CLIENT");
  message.getHeader().setField(FIX::FIELD::MsgSeqNum, "7");
  message.getHeader().setField(FIX::FIELD::SendingTime, "20261201-14:30:00.000");
  std::string text = message.toString();
  const FIX::Message again{text, dictionary(), true};
  dictionary().validate(again);
  std::ranges::replace(text, kSoh, '|');
  const std::size_t from = text.find("|56=CLIENT|") + 11;
  return text.substr(from, text.rfind("10=") - from);
}

Book quilo() {
  Book book;
  book.symbol = "QUILO";
  book.whole = true;
  book.bids = {{.price = 995'000, .quantity = 100, .orders = 2},
               {.price = 990'000, .quantity = 50, .orders = 1},
               {.price = 985'000, .quantity = 10, .orders = 1}};
  book.asks = {{.price = 1'005'000, .quantity = 70, .orders = 1},
               {.price = 1'010'000, .quantity = 30, .orders = 3}};
  return book;
}

TEST(FixMarketData, ARequestIsReadWithItsSymbolsAndWhatItWantsOfThem) {
  const MarketDataRequest request = market_data_request(
      taken("V",
            "262=md-1|263=1|264=5|265=1|266=Y|267=3|269=0|269=1|269=2|146=2|55=QUILO|"
            "55=NIGHT"));
  EXPECT_EQ(request.reject, 0);
  EXPECT_EQ(request.request_id, "md-1");
  EXPECT_EQ(request.kind, '1');
  EXPECT_EQ(request.depth, 5);
  EXPECT_TRUE(request.incremental);
  EXPECT_EQ(request.entries, Entry::bid | Entry::offer | Entry::trade);
  EXPECT_THAT(request.symbols, ElementsAre("QUILO", "NIGHT"));

  // The whole book is as deep as books are shown; without 265 an update is incremental.
  const MarketDataRequest whole =
      market_data_request(taken("V", "262=md-2|263=0|264=0|267=1|269=B|146=1|55=QUILO"));
  EXPECT_EQ(whole.reject, 0);
  EXPECT_EQ(whole.depth, kMaxDepth);
  EXPECT_TRUE(whole.incremental);
  EXPECT_EQ(whole.entries, Entry::volume);
  const MarketDataRequest full =
      market_data_request(taken("V", "262=md-3|263=1|264=1|265=0|267=1|269=0|146=1|55=QUILO"));
  EXPECT_FALSE(full.incremental);
  // An end needs nothing but its id.
  const MarketDataRequest end =
      market_data_request(taken("V", "262=md-1|263=2|264=0|267=1|269=0|146=1|55=QUILO"));
  EXPECT_EQ(end.kind, '2');
  EXPECT_EQ(end.reject, 0);
}

TEST(FixMarketData, ARequestForWhatIsNotOfferedSaysWhichWith281) {
  EXPECT_EQ(market_data_request(taken("V", "262=a|263=1|264=51|267=1|269=0|146=1|55=QUILO")).reject,
            '5');
  EXPECT_EQ(
      market_data_request(taken("V", "262=a|263=1|264=1|266=N|267=1|269=0|146=1|55=QUILO")).reject,
      '7');
  EXPECT_EQ(market_data_request(taken("V", "262=" + std::string(33, 'x') +
                                               "|263=1|264=1|267=1|269=0|146=1|55=QUILO"))
                .reject,
            '1');
  // An entry type of FIX that the exchange has none of (a settlement price). QuickFIX 1.16.0
  // does not hold the values inside a repeating group to the dictionary, so it comes this far.
  EXPECT_EQ(
      market_data_request(taken("V", "262=a|263=1|264=1|267=2|269=0|269=6|146=1|55=QUILO")).reject,
      '8');
}

TEST(FixMarketData, AFullRefreshIsTheBookDownToItsDepthAndTheStatisticsAskedFor) {
  Book book = quilo();
  book.statistics.last(1'000'000);
  book.statistics.open(990'000);
  book.statistics.previous_close(980'000);
  book.statistics.high(1'010'000);
  book.statistics.low(985'000);
  book.statistics.volume(400);
  book.statistics.notional(400 * std::int64_t{998'750});
  Sent kept;
  FIX::Message out;
  full_refresh(book, {.request_id = "md-1", .depth = 2, .entries = kEverything}, kept, out);
  EXPECT_EQ(sent(out),
            "55=QUILO|262=md-1|268=11|"
            "269=0|270=99.50|271=100|346=2|269=0|270=99.00|271=50|346=1|"
            "269=1|270=100.50|271=70|346=1|269=1|270=101.00|271=30|346=3|"
            "269=2|270=100.00|269=4|270=99.00|269=5|270=98.00|269=7|270=101.00|269=8|270=98.50|"
            "269=9|270=99.875|269=B|271=400|");
  EXPECT_EQ(kept.bids.size(), 2U);
  EXPECT_EQ(kept.asks.size(), 2U);

  // Only what was asked for; and a book with nothing of it still answers.
  full_refresh(book, {.request_id = "md-2", .depth = 1, .entries = Entry::offer}, kept, out);
  EXPECT_EQ(sent(out), "55=QUILO|262=md-2|268=1|269=1|270=100.50|271=70|346=1|");
  Book empty;
  empty.symbol = "NIGHT";
  full_refresh(empty, {.request_id = "md-3", .depth = 5, .entries = kEverything}, kept, out);
  EXPECT_EQ(sent(out), "55=NIGHT|262=md-3|268=0|");
}

TEST(FixMarketData, AnIncrementalRefreshSaysHowToGetFromWhatWasSentToWhatIs) {
  Book book = quilo();
  const View view{.request_id = "md-1", .depth = 2, .entries = Entry::bid | Entry::offer};
  Sent kept;
  FIX::Message out;
  full_refresh(book, view, kept, out);
  // Nothing happened: nothing to say.
  EXPECT_FALSE(incremental_refresh(book, view, {}, kept, out));

  // The best bid is gone, so the third level comes into view. The best offer shrank, and
  // a new offer below the second pushes that one out of view.
  book.bids.erase(book.bids.begin());
  book.asks[0].quantity = 20;
  book.asks.insert(book.asks.begin() + 1, {.price = 1'007'500, .quantity = 5, .orders = 1});
  ASSERT_TRUE(incremental_refresh(book, view, {}, kept, out));
  EXPECT_EQ(sent(out),
            "262=md-1|268=5|"
            "279=2|269=0|55=QUILO|270=99.50|"
            "279=0|269=0|55=QUILO|270=98.50|271=10|346=1|"
            "279=1|269=1|55=QUILO|270=100.50|271=20|346=1|"
            "279=0|269=1|55=QUILO|270=100.75|271=5|346=1|"
            "279=2|269=1|55=QUILO|270=101.00|");
  // And now the client has it.
  EXPECT_FALSE(incremental_refresh(book, view, {}, kept, out));
  // A change below what the subscription sees is nothing to it.
  book.asks[2].quantity = 999;
  EXPECT_FALSE(incremental_refresh(book, view, {}, kept, out));
}

TEST(FixMarketData, TradesAreToldOneByOneAndStatisticsWhenTheyChange) {
  Book book = quilo();
  const View view{.request_id = "md-1",
                  .depth = 1,
                  .entries = Entry::trade | Entry::volume | Entry::high | Entry::imbalance};
  Sent kept;
  FIX::Message out;
  full_refresh(book, view, kept, out);
  EXPECT_EQ(sent(out), "55=QUILO|262=md-1|268=0|");

  wire::TradePrint first;
  first.trade_id(41);
  first.price(1'005'000);
  first.quantity(30);
  wire::TradePrint second = first;
  second.trade_id(42);
  second.quantity(5);
  book.statistics.volume(35);
  book.statistics.high(1'005'000);
  book.statistics.last(1'005'000);
  const std::vector<wire::TradePrint> trades{first, second};
  ASSERT_TRUE(incremental_refresh(book, view, trades, kept, out));
  EXPECT_EQ(sent(out),
            "262=md-1|268=4|"
            "279=0|269=2|278=41|55=QUILO|270=100.50|271=30|"
            "279=0|269=2|278=42|55=QUILO|270=100.50|271=5|"
            "279=0|269=7|55=QUILO|270=100.50|"
            "279=0|269=B|55=QUILO|271=35|");
  // More volume at the same high: the volume changed, the high did not.
  book.statistics.volume(60);
  ASSERT_TRUE(incremental_refresh(book, view, {}, kept, out));
  EXPECT_EQ(sent(out), "262=md-1|268=1|279=1|269=B|55=QUILO|271=60|");

  // A closing call: what the cross would leave over, and then no more of it.
  book.indicative.has_price(true);
  book.indicative.price(1'004'000);
  book.indicative.imbalance_quantity(250);
  ASSERT_TRUE(incremental_refresh(book, view, {}, kept, out));
  EXPECT_EQ(sent(out), "262=md-1|268=1|279=0|269=A|55=QUILO|270=100.40|271=250|");
  book.indicative = {};
  ASSERT_TRUE(incremental_refresh(book, view, {}, kept, out));
  EXPECT_EQ(sent(out), "262=md-1|268=1|279=2|269=A|55=QUILO|");
}

/// A client's book of one subscription, kept the way FIX says: a new entry
/// for a price it does not have, a change or a delete for one it has.
struct ClientBook {
  void apply(const FIX::Message& message, bool full) {
    if (full) {
      sides = {};
    }
    FIX::Group entry{FIX::FIELD::NoMDEntries,
                     full ? FIX::FIELD::MDEntryType : FIX::FIELD::MDUpdateAction};
    const auto count = static_cast<unsigned>(message.groupCount(FIX::FIELD::NoMDEntries));
    for (unsigned i = 1; i <= count; ++i) {
      message.getGroup(i, entry);
      const char type = entry.getField(FIX::FIELD::MDEntryType).front();
      if (type != '0' && type != '1') {
        continue;
      }
      std::map<std::string, std::string>& side = sides.at(type == '0' ? 0 : 1);
      const std::string price = entry.getField(FIX::FIELD::MDEntryPx);
      const char action = full ? '0' : entry.getField(FIX::FIELD::MDUpdateAction).front();
      if (action == '2') {
        ASSERT_EQ(side.erase(price), 1U) << "a delete of a price the client does not have";
        continue;
      }
      ASSERT_EQ(side.contains(price), action == '1') << "new and change mixed up at " << price;
      side[price] = entry.getField(FIX::FIELD::MDEntrySize) + "x" +
                    entry.getField(FIX::FIELD::NumberOfOrders);
    }
  }

  std::array<std::map<std::string, std::string>, 2> sides;
};

TEST(FixMarketData, AClientThatAppliesEveryRefreshHasTheBookDownToItsDepth) {
  std::mt19937 random{20261202};  // NOLINT(cert-msc32-c,cert-msc51-cpp): the same books every run
  for (const int depth : {1, 3, 10, 50}) {
    Book book;
    book.symbol = "QUILO";
    const View view{.request_id = "md", .depth = depth, .entries = Entry::bid | Entry::offer};
    Sent kept;
    ClientBook client;
    FIX::Message out;
    full_refresh(book, view, kept, out);
    client.apply(out, true);
    for (int step = 0; step < 3000; ++step) {
      // Some changes to the book, as many as come between two looks at it.
      for (unsigned change = random() % 4; change > 0; --change) {
        const bool bids = random() % 2 == 0;
        std::vector<BookLevel>& side = bids ? book.bids : book.asks;
        const std::int64_t price =
            (bids ? 1'000'000 : 1'010'000) + (static_cast<std::int64_t>(random() % 80) * 100);
        const auto at = std::ranges::find(side, price, &BookLevel::price);
        if (at != side.end() && random() % 2 == 0) {
          side.erase(at);
        } else if (at != side.end()) {
          at->quantity = 1 + static_cast<std::int64_t>(random() % 900);
        } else {
          side.push_back({.price = price,
                          .quantity = 1 + static_cast<std::int64_t>(random() % 900),
                          .orders = 1});
          std::ranges::sort(side, [bids](const BookLevel& one, const BookLevel& other) {
            return bids ? one.price > other.price : one.price < other.price;
          });
        }
      }
      // Now and then the book is made anew and the client is given all of it.
      if (random() % 500 == 0) {
        full_refresh(book, view, kept, out);
        client.apply(out, true);
      } else if (incremental_refresh(book, view, {}, kept, out)) {
        client.apply(out, false);
      }
      if (::testing::Test::HasFatalFailure()) {
        return;
      }
      for (const bool bids : {true, false}) {
        const std::vector<BookLevel>& side = bids ? book.bids : book.asks;
        const std::size_t shown = std::min(side.size(), static_cast<std::size_t>(depth));
        std::map<std::string, std::string> expected;
        for (std::size_t i = 0; i < shown; ++i) {
          expected[price_text(side[i].price)] =
              std::to_string(side[i].quantity) + "x" + std::to_string(side[i].orders);
        }
        ASSERT_EQ(client.sides.at(bids ? 0 : 1), expected) << "depth " << depth << " step " << step;
      }
    }
  }
}

TEST(FixMarketData, ARejectSaysWhyAndASecurityListComesInFragments) {
  FIX::Message out;
  market_data_reject("md-1", '0', "unknown symbol", out);
  EXPECT_EQ(sent(out), "58=unknown symbol|262=md-1|281=0|");
  market_data_reject("md-9", 0, "no such MDReqID", out);
  EXPECT_EQ(sent(out), "58=no such MDReqID|262=md-9|");

  EXPECT_EQ(security_list_request(taken("x", "320=sl-1|559=4")).symbol, "");
  const SecurityListRequest one = security_list_request(taken("x", "320=sl-2|559=0|55=QUILO"));
  EXPECT_EQ(one.request_id, "sl-2");
  EXPECT_EQ(one.symbol, "QUILO");

  const std::vector<Security> securities{
      {.symbol = "QUILO", .name = "Quilo Industries", .round_lot = 100},
      {.symbol = "NIGHT", .name = "", .round_lot = 1}};
  security_list("sl-1", 4, securities, 7, false, out);
  EXPECT_EQ(sent(out),
            "146=2|55=QUILO|107=Quilo Industries|15=USD|561=100|55=NIGHT|15=USD|561=1|"
            "320=sl-1|322=4|393=7|560=0|893=N|");
  security_list("sl-2", 5, {}, 0, true, out);
  EXPECT_EQ(sent(out), "320=sl-2|322=5|393=0|560=2|893=Y|");
}

}  // namespace
}  // namespace dse::gateway::fix
