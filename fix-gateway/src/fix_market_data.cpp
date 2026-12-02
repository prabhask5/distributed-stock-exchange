#include "dse/gateway/fix_market_data.hpp"

#include <quickfix/FieldNumbers.h>
#include <quickfix/Group.h>
#include <quickfix/Message.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "dse/gateway/fix_messages.hpp"

namespace dse::gateway::fix {
namespace {

namespace tag = FIX::FIELD;

// The fields of each repeating group in the dictionary's order, which is the
// order they are written in.
constexpr std::array<int, 6> kFullEntry{tag::MDEntryType, tag::MDEntryPx,      tag::MDEntrySize,
                                        tag::MDEntryID,   tag::NumberOfOrders, 0};
constexpr std::array<int, 8> kChangeEntry{
    tag::MDUpdateAction, tag::MDEntryType, tag::MDEntryID,      tag::Symbol,
    tag::MDEntryPx,      tag::MDEntrySize, tag::NumberOfOrders, 0};
constexpr std::array<int, 5> kSecurityEntry{tag::Symbol, tag::SecurityDesc, tag::Currency,
                                            tag::RoundLot, 0};

template <class Integer>
[[nodiscard]] std::string number(Integer value) {
  std::array<char, 24> buffer{};
  return {buffer.data(), std::to_chars(buffer.data(), buffer.data() + buffer.size(), value).ptr};
}

[[nodiscard]] std::uint16_t entry_bit(char type) noexcept {
  switch (type) {
    case '0':
      return Entry::bid;
    case '1':
      return Entry::offer;
    case '2':
      return Entry::trade;
    case '4':
      return Entry::opening;
    case '5':
      return Entry::closing;
    case '7':
      return Entry::high;
    case '8':
      return Entry::low;
    case '9':
      return Entry::vwap;
    case 'A':
      return Entry::imbalance;
    case 'B':
      return Entry::volume;
    default:
      return 0;
  }
}

/// The statistics a subscription can have, in the order of `Sent::figures`.
struct Statistic {
  std::uint16_t bit;
  char type;
};
constexpr std::array<Statistic, 8> kStatistics{{{Entry::trade, '2'},
                                                {Entry::opening, '4'},
                                                {Entry::closing, '5'},
                                                {Entry::high, '7'},
                                                {Entry::low, '8'},
                                                {Entry::vwap, '9'},
                                                {Entry::volume, 'B'},
                                                {Entry::imbalance, 'A'}}};

/// What the book says of a statistic now; 0 and 0 when it says nothing yet.
[[nodiscard]] Sent::Figure figure(const Book& book, std::uint16_t bit) noexcept {
  const wire::Statistics& said = book.statistics;
  switch (bit) {
    case Entry::trade:
      return {.price = said.last()};
    case Entry::opening:
      return {.price = said.open()};
    case Entry::closing:
      return {.price = said.previous_close()};
    case Entry::high:
      return {.price = said.high()};
    case Entry::low:
      return {.price = said.low()};
    case Entry::vwap:
      // To the nearest ten-thousandth of a dollar.
      return {.price =
                  said.volume() > 0 ? (said.notional() + (said.volume() / 2)) / said.volume() : 0};
    case Entry::volume:
      return {.size = said.volume()};
    case Entry::imbalance:
      // Of the cross the symbol is in a call for: its price, and the shares left over.
      return {.price = book.indicative.has_price() ? book.indicative.price() : 0,
              .size = book.indicative.imbalance_quantity()};
    default:
      return {};
  }
}

void put_figure(FIX::Group& entry, const Sent::Figure& value) {
  if (value.price != 0) {
    entry.setField(tag::MDEntryPx, price_text(value.price));
  }
  if (value.size != 0) {
    entry.setField(tag::MDEntrySize, number(value.size));
  }
}

void put_level(FIX::Group& entry, char type, const BookLevel& level) {
  entry.setField(tag::MDEntryType, std::string(1, type));
  entry.setField(tag::MDEntryPx, price_text(level.price));
  entry.setField(tag::MDEntrySize, number(level.quantity));
  entry.setField(tag::NumberOfOrders, number(level.orders));
}

/// The top of a side as a subscription sees it.
[[nodiscard]] std::span<const BookLevel> top(const std::vector<BookLevel>& side, int depth) {
  return std::span<const BookLevel>{side}.first(
      std::min(side.size(), static_cast<std::size_t>(depth)));
}

/// What has to be said to turn `sent` into `now`, a side of a book: the
/// levels that are gone, those that are new, and those that changed. Both
/// are in the side's order, best price first.
void changes(FIX::Message& out, std::string_view symbol, char type, bool bids,
             std::span<const BookLevel> sent, std::span<const BookLevel> now, int& count) {
  const auto before = [bids](std::int64_t one, std::int64_t other) {
    return bids ? one > other : one < other;
  };
  const auto say = [&](char action, const BookLevel& level) {
    FIX::Group entry{tag::NoMDEntries, tag::MDUpdateAction, kChangeEntry.data()};
    entry.setField(tag::MDUpdateAction, std::string(1, action));
    entry.setField(tag::Symbol, std::string{symbol});
    if (action == '2') {
      entry.setField(tag::MDEntryType, std::string(1, type));
      entry.setField(tag::MDEntryPx, price_text(level.price));
    } else {
      put_level(entry, type, level);
    }
    out.addGroup(entry);
    ++count;
  };
  std::size_t old = 0;
  std::size_t current = 0;
  while (old < sent.size() || current < now.size()) {
    if (current == now.size() ||
        (old < sent.size() && before(sent[old].price, now[current].price))) {
      say('2', sent[old++]);
    } else if (old == sent.size() || before(now[current].price, sent[old].price)) {
      say('0', now[current++]);
    } else {
      if (sent[old] != now[current]) {
        say('1', now[current]);
      }
      ++old;
      ++current;
    }
  }
}

void start(FIX::Message& out, const char* type) {
  out.clear();
  out.getHeader().setField(tag::MsgType, type);
}

}  // namespace

MarketDataRequest market_data_request(const FIX::Message& message) {
  MarketDataRequest request;
  request.request_id = message.getField(tag::MDReqID);
  request.kind = message.getField(tag::SubscriptionRequestType).front();
  const auto refuse = [&request](char reason, std::string_view text) {
    if (request.reject == 0) {
      request.reject = reason;
      request.reject_text = text;
    }
  };
  if (request.request_id.size() > kMaxClientIdLength) {
    request.request_id.resize(kMaxClientIdLength);
    refuse('1', "MDReqID too long");
  }
  if (request.kind == '2') {
    return request;  // nothing else matters to an end
  }
  const std::string& depth = message.getField(tag::MarketDepth);
  int levels = -1;
  (void)std::from_chars(depth.data(), depth.data() + depth.size(), levels);
  if (levels < 0 || levels > kMaxDepth) {
    refuse('5', "MarketDepth is 0 (the whole book shown) or 1 to 50");
  }
  request.depth = levels <= 0 ? kMaxDepth : std::min(levels, kMaxDepth);
  if (message.isSetField(tag::MDUpdateType)) {
    request.incremental = message.getField(tag::MDUpdateType) == "1";
  }
  if (message.isSetField(tag::AggregatedBook) && message.getField(tag::AggregatedBook) != "Y") {
    refuse('7', "the book is by price, not by order");
  }
  FIX::Group type{tag::NoMDEntryTypes, tag::MDEntryType};
  const auto types = static_cast<unsigned>(message.groupCount(tag::NoMDEntryTypes));
  for (unsigned i = 1; i <= types; ++i) {
    message.getGroup(i, type);
    // QuickFIX does not hold the values inside a repeating group to the dictionary.
    const std::uint16_t bit = entry_bit(type.getField(tag::MDEntryType).front());
    if (bit == 0) {
      refuse('8', "MDEntryType not offered");
    }
    request.entries |= bit;
  }
  if (request.entries == 0) {
    refuse('8', "no MDEntryType");
  }
  FIX::Group symbol{tag::NoRelatedSym, tag::Symbol};
  const auto symbols = static_cast<unsigned>(message.groupCount(tag::NoRelatedSym));
  if (symbols == 0 || symbols > kMaxSymbols) {
    refuse('0', "1 to 64 symbols a request");
  }
  for (unsigned i = 1; i <= symbols && i <= kMaxSymbols; ++i) {
    message.getGroup(i, symbol);
    request.symbols.push_back(symbol.getField(tag::Symbol));
  }
  return request;
}

void full_refresh(const Book& book, const View& view, Sent& sent, FIX::Message& out) {
  start(out, "W");
  out.setField(tag::MDReqID, std::string{view.request_id});
  out.setField(tag::Symbol, std::string{book.symbol.c_str()});
  int count = 0;
  const auto side = [&](std::uint16_t bit, char type, const std::vector<BookLevel>& levels,
                        std::vector<BookLevel>& kept) {
    kept.clear();
    if ((view.entries & bit) == 0) {
      return;
    }
    for (const BookLevel& level : top(levels, view.depth)) {
      FIX::Group entry{tag::NoMDEntries, tag::MDEntryType, kFullEntry.data()};
      put_level(entry, type, level);
      out.addGroup(entry);
      kept.push_back(level);
      ++count;
    }
  };
  side(Entry::bid, '0', book.bids, sent.bids);
  side(Entry::offer, '1', book.asks, sent.asks);
  for (std::size_t i = 0; i < kStatistics.size(); ++i) {
    sent.figures.at(i) = {};
    if ((view.entries & kStatistics.at(i).bit) == 0) {
      continue;
    }
    const Sent::Figure value = figure(book, kStatistics.at(i).bit);
    if (value == Sent::Figure{}) {
      continue;
    }
    FIX::Group entry{tag::NoMDEntries, tag::MDEntryType, kFullEntry.data()};
    entry.setField(tag::MDEntryType, std::string(1, kStatistics.at(i).type));
    put_figure(entry, value);
    out.addGroup(entry);
    sent.figures.at(i) = value;
    ++count;
  }
  if (count == 0) {
    // A book with nothing in it that was asked for: the group is required, and says so.
    out.setField(tag::NoMDEntries, "0");
  }
}

bool incremental_refresh(const Book& book, const View& view,
                         std::span<const wire::TradePrint> trades, Sent& sent, FIX::Message& out) {
  start(out, "X");
  out.setField(tag::MDReqID, std::string{view.request_id});
  const std::string_view symbol = book.symbol.c_str();
  int count = 0;
  if ((view.entries & Entry::bid) != 0) {
    const std::span<const BookLevel> now = top(book.bids, view.depth);
    changes(out, symbol, '0', true, sent.bids, now, count);
    sent.bids.assign(now.begin(), now.end());
  }
  if ((view.entries & Entry::offer) != 0) {
    const std::span<const BookLevel> now = top(book.asks, view.depth);
    changes(out, symbol, '1', false, sent.asks, now, count);
    sent.asks.assign(now.begin(), now.end());
  }
  for (const wire::TradePrint& trade : trades) {
    // Every trade, one by one: none is merged with another.
    FIX::Group entry{tag::NoMDEntries, tag::MDUpdateAction, kChangeEntry.data()};
    entry.setField(tag::MDUpdateAction, "0");
    entry.setField(tag::MDEntryType, "2");
    entry.setField(tag::MDEntryID, number(trade.trade_id()));
    entry.setField(tag::Symbol, std::string{symbol});
    entry.setField(tag::MDEntryPx, price_text(trade.price()));
    entry.setField(tag::MDEntrySize, number(trade.quantity()));
    out.addGroup(entry);
    ++count;
  }
  for (std::size_t i = 0; i < kStatistics.size(); ++i) {
    // The last trade's price is told by the trades themselves.
    if (kStatistics.at(i).bit == Entry::trade || (view.entries & kStatistics.at(i).bit) == 0) {
      continue;
    }
    const Sent::Figure value = figure(book, kStatistics.at(i).bit);
    if (value == sent.figures.at(i)) {
      continue;
    }
    FIX::Group entry{tag::NoMDEntries, tag::MDUpdateAction, kChangeEntry.data()};
    // New, changed, or no longer there (a new day's statistics, a cross that is over).
    entry.setField(tag::MDUpdateAction, value == Sent::Figure{}                ? "2"
                                        : sent.figures.at(i) == Sent::Figure{} ? "0"
                                                                               : "1");
    entry.setField(tag::MDEntryType, std::string(1, kStatistics.at(i).type));
    entry.setField(tag::Symbol, std::string{symbol});
    put_figure(entry, value);
    out.addGroup(entry);
    sent.figures.at(i) = value;
    ++count;
  }
  return count > 0;
}

void market_data_reject(std::string_view request_id, char reason, std::string_view text,
                        FIX::Message& out) {
  start(out, "Y");
  out.setField(tag::MDReqID, std::string{request_id});
  if (reason != 0) {
    out.setField(tag::MDReqRejReason, std::string(1, reason));
  }
  if (!text.empty()) {
    out.setField(tag::Text, std::string{text});
  }
}

SecurityListRequest security_list_request(const FIX::Message& message) {
  SecurityListRequest request;
  request.request_id = message.getField(tag::SecurityReqID);
  if (message.getField(tag::SecurityListRequestType) == "0" && message.isSetField(tag::Symbol)) {
    request.symbol = message.getField(tag::Symbol);
  }
  return request;
}

void security_list(std::string_view request_id, std::uint64_t response_id,
                   std::span<const Security> securities, std::size_t total, bool last,
                   FIX::Message& out) {
  start(out, "y");
  out.setField(tag::SecurityReqID, std::string{request_id});
  out.setField(tag::SecurityResponseID, number(response_id));
  // 0: a valid request; 2: no instruments found.
  out.setField(tag::SecurityRequestResult, total == 0 ? "2" : "0");
  out.setField(tag::TotNoRelatedSym, number(total));
  out.setField(tag::LastFragment, last ? "Y" : "N");
  for (const Security& security : securities) {
    FIX::Group entry{tag::NoRelatedSym, tag::Symbol, kSecurityEntry.data()};
    entry.setField(tag::Symbol, security.symbol);
    if (!security.name.empty()) {
      entry.setField(tag::SecurityDesc, security.name);
    }
    entry.setField(tag::Currency, "USD");
    entry.setField(tag::RoundLot, number(security.round_lot));
    out.addGroup(entry);
  }
}

}  // namespace dse::gateway::fix
