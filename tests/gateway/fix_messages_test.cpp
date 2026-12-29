#include "dse/gateway/fix_messages.hpp"

#include <gtest/gtest.h>
#include <quickfix/DataDictionary.h>
#include <quickfix/Exceptions.h>
#include <quickfix/Message.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <sstream>
#include <string>
#include <string_view>

namespace dse::gateway::fix {
namespace {

constexpr char kSoh = '\x01';

const FIX::DataDictionary& dictionary() {
  static const FIX::DataDictionary made = [] {
    std::istringstream text{std::string{dictionary_xml()}};
    return FIX::DataDictionary{text};
  }();
  return made;
}

/// A whole FIX message of `type` from CLIENT, with `body` written with bars for the separators.
std::string from_client(std::string_view type, std::string_view body) {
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
  return text + "10=" + check + std::string{kSoh};
}

/// The message as the gateway takes one: parsed and checked against the dictionary.
FIX::Message taken(std::string_view type, std::string_view body) {
  FIX::Message message{from_client(type, body), dictionary(), true};
  dictionary().validate(message);
  return message;
}

/// What the gateway sends, with the session's part of the header as a session would set it and
/// bars for the separators: everything between the length and the checksum.
std::string sent(FIX::Message& message) {
  message.getHeader().setField(FIX::FIELD::BeginString, "FIX.4.4");
  message.getHeader().setField(FIX::FIELD::SenderCompID, "DSE");
  message.getHeader().setField(FIX::FIELD::TargetCompID, "CLIENT");
  message.getHeader().setField(FIX::FIELD::MsgSeqNum, "7");
  message.getHeader().setField(FIX::FIELD::SendingTime, "20261201-14:30:00.000");
  std::string text = message.toString();
  // What the gateway sends is a message of its own dictionary.
  const FIX::Message again{text, dictionary(), true};
  dictionary().validate(again);
  std::ranges::replace(text, kSoh, '|');
  const std::size_t from = text.find("|35=") + 1;
  const std::size_t to = text.rfind("10=");
  return text.substr(from, to - from);
}

constexpr std::string_view kHeader = "34=7|49=DSE|52=20261201-14:30:00.000|56=CLIENT|";

// 14:30:00.123456 UTC on 1 December 2026.
constexpr std::int64_t kTime = 1'796'135'400'123'456'000;

wire::ExecutionReport report_of(wire::ExecType type, wire::OrderStatus status) {
  wire::ExecutionReport report;
  report.market_id(3);
  report.timestamp(kTime);
  report.order_id(9001);
  report.exec_id(77);
  report.exec_type(type);
  report.order_status(status);
  report.symbol("QUILO");
  report.side(wire::Side::BUY);
  report.type(wire::OrderType::LIMIT);
  report.time_in_force(wire::TimeInForce::DAY);
  report.price(995'000);
  report.quantity(100);
  report.leaves_quantity(100);
  return report;
}

TEST(FixMessages, ALimitOrderIsReadWithItsPriceInTenThousandthsOfADollar) {
  const NewOrder read = new_order(
      taken("D", "11=A1|1=ignored|21=1|55=QUILO|54=1|60=20261201-14:30:00|38=100|40=2|44=99.5"));
  ASSERT_FALSE(read.fault);
  EXPECT_EQ(read.client_id, "A1");
  EXPECT_STREQ(read.order.symbol().c_str(), "QUILO");
  EXPECT_EQ(read.order.side(), wire::Side::BUY);
  EXPECT_EQ(read.order.type(), wire::OrderType::LIMIT);
  EXPECT_EQ(read.order.time_in_force(), wire::TimeInForce::DAY);
  EXPECT_EQ(read.order.quantity(), 100);
  EXPECT_EQ(read.order.price(), 995'000);
  EXPECT_EQ(read.order.stop_price(), 0);
  EXPECT_FALSE(read.order.all_or_none());
  EXPECT_EQ(read.order.self_trade_prevention(), wire::SelfTradePrevention::ACCOUNT_DEFAULT);
  EXPECT_EQ(read.order.expire_time(), 0);
}

TEST(FixMessages, EveryOrderTypeTimeInForceAndInstructionIsRead) {
  const NewOrder market = new_order(taken("D", "11=A|55=QUILO|54=2|38=5|40=1|44=12.00|59=3"));
  ASSERT_FALSE(market.fault);
  EXPECT_EQ(market.order.side(), wire::Side::SELL);
  EXPECT_EQ(market.order.type(), wire::OrderType::MARKET);
  EXPECT_EQ(market.order.time_in_force(), wire::TimeInForce::IMMEDIATE_OR_CANCEL);
  EXPECT_EQ(market.order.price(), 0) << "a market order has no price, whatever it says";

  const NewOrder stop = new_order(taken("D", "11=A|55=QUILO|54=2|38=5|40=3|99=98.25|59=1"));
  ASSERT_FALSE(stop.fault);
  EXPECT_EQ(stop.order.type(), wire::OrderType::STOP);
  EXPECT_EQ(stop.order.stop_price(), 982'500);
  EXPECT_EQ(stop.order.price(), 0);
  EXPECT_EQ(stop.order.time_in_force(), wire::TimeInForce::GOOD_TILL_CANCEL);

  const NewOrder stop_limit = new_order(
      taken("D", "11=A|55=QUILO|54=1|38=5|40=4|44=101|99=100.0001|59=6|126=20261231-21:00:00.250"));
  ASSERT_FALSE(stop_limit.fault);
  EXPECT_EQ(stop_limit.order.type(), wire::OrderType::STOP_LIMIT);
  EXPECT_EQ(stop_limit.order.price(), 1'010'000);
  EXPECT_EQ(stop_limit.order.stop_price(), 1'000'001);
  EXPECT_EQ(stop_limit.order.time_in_force(), wire::TimeInForce::GOOD_TILL_DATE);
  // 21:00:00.25 UTC on 31 December 2026.
  EXPECT_EQ(stop_limit.order.expire_time(), 1'798'750'800'250'000'000);

  struct Row {
    std::string_view fields;
    wire::TimeInForce time_in_force;
    wire::SelfTradePrevention self_trade;
    bool all_or_none;
  };
  for (const Row& row : {
           Row{"59=2|7928=N", wire::TimeInForce::AT_THE_OPEN,
               wire::SelfTradePrevention::CANCEL_NEWEST, false},
           Row{"59=4|7928=O|18=G", wire::TimeInForce::FILL_OR_KILL,
               wire::SelfTradePrevention::CANCEL_OLDEST, true},
           Row{"59=7|7928=B", wire::TimeInForce::AT_THE_CLOSE,
               wire::SelfTradePrevention::CANCEL_BOTH, false},
           Row{"59=0|7928=D", wire::TimeInForce::DAY,
               wire::SelfTradePrevention::DECREMENT_AND_CANCEL, false},
       }) {
    const NewOrder read =
        new_order(taken("D", "11=A|55=QUILO|54=1|38=5|40=2|44=10|" + std::string{row.fields}));
    ASSERT_FALSE(read.fault) << row.fields;
    EXPECT_EQ(read.order.time_in_force(), row.time_in_force) << row.fields;
    EXPECT_EQ(read.order.self_trade_prevention(), row.self_trade) << row.fields;
    EXPECT_EQ(read.order.all_or_none(), row.all_or_none) << row.fields;
  }
}

TEST(FixMessages, AShortSaleAndAnOrderOnMarginSayThatTheyBorrow) {
  const NewOrder cash = new_order(taken("D", "11=A|55=QUILO|54=2|38=5|40=1|544=1"));
  EXPECT_FALSE(cash.borrow);
  const NewOrder sold = new_order(taken("D", "11=A|55=QUILO|54=5|38=5|40=1"));
  ASSERT_FALSE(sold.fault);
  EXPECT_TRUE(sold.borrow);
  EXPECT_EQ(sold.order.side(), wire::Side::SELL);
  EXPECT_TRUE(new_order(taken("D", "11=A|55=QUILO|54=1|38=5|40=1|544=2")).borrow);
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=5|40=1|544=3"), FIX::IncorrectTagValue);
}

TEST(FixMessages, AnOrderThatLacksWhatItsTypeCallsForIsMissingAField) {
  struct Row {
    std::string_view fields;
    int tag;
  };
  for (const Row& row : {
           Row{"40=2", FIX::FIELD::Price},
           Row{"40=3", FIX::FIELD::StopPx},
           Row{"40=4|99=10", FIX::FIELD::Price},
           Row{"40=4|44=10", FIX::FIELD::StopPx},
           Row{"40=2|44=10|59=6", FIX::FIELD::ExpireTime},
       }) {
    const NewOrder read =
        new_order(taken("D", "11=A1|55=QUILO|54=1|38=100|" + std::string{row.fields}));
    EXPECT_EQ(read.fault.kind, Fault::Kind::missing_field) << row.fields;
    EXPECT_EQ(read.fault.tag, row.tag) << row.fields;
    EXPECT_EQ(read.client_id, "A1") << "what was read is there to answer with";
    EXPECT_STREQ(read.order.symbol().c_str(), "QUILO");
  }
}

TEST(FixMessages, AnOrderThatCannotBeIsRefusedWithTheExchangesReason) {
  struct Row {
    std::string_view fields;
    wire::RejectReason reason;
  };
  for (const Row& row : {
           Row{"55=QUILO|38=0|44=10", wire::RejectReason::INVALID_QUANTITY},
           Row{"55=QUILO|38=-5|44=10", wire::RejectReason::INVALID_QUANTITY},
           Row{"55=QUILO|38=10.5|44=10", wire::RejectReason::INVALID_QUANTITY},
           Row{"55=QUILO|38=99999999999999999999|44=10", wire::RejectReason::ORDER_TOO_LARGE},
           Row{"55=QUILO|38=10|44=10.00001", wire::RejectReason::INVALID_PRICE_INCREMENT},
           Row{"55=QUILO|38=10|44=0", wire::RejectReason::INVALID_PRICE_INCREMENT},
           Row{"55=QUILO|38=10|44=-1", wire::RejectReason::INVALID_PRICE_INCREMENT},
           Row{"55=QUILO|38=10|44=99999999999999999", wire::RejectReason::INVALID_PRICE_INCREMENT},
           Row{"55=NINECHARS|38=10|44=10", wire::RejectReason::UNKNOWN_SYMBOL},
       }) {
    const NewOrder read = new_order(taken("D", "11=A1|54=1|40=2|" + std::string{row.fields}));
    EXPECT_EQ(read.fault.kind, Fault::Kind::refused) << row.fields;
    EXPECT_EQ(read.fault.reason, row.reason) << row.fields;
  }
  // Whole shares and whole ten-thousandths, however many zeros follow.
  const NewOrder zeros = new_order(taken("D", "11=A1|54=1|40=2|55=QUILO|38=10.00|44=10.500000"));
  ASSERT_FALSE(zeros.fault);
  EXPECT_EQ(zeros.order.quantity(), 10);
  EXPECT_EQ(zeros.order.price(), 105'000);
}

TEST(FixMessages, AClientOrderIdLongerThanThirtyTwoCharactersCannotBeRead) {
  const std::string longest(kMaxClientIdLength, 'x');
  EXPECT_FALSE(new_order(taken("D", "11=" + longest + "|55=QUILO|54=1|38=1|40=1")).fault);
  const NewOrder read = new_order(taken("D", "11=" + longest + "y|55=QUILO|54=1|38=1|40=1"));
  EXPECT_EQ(read.fault.kind, Fault::Kind::bad_field);
  EXPECT_EQ(read.fault.tag, FIX::FIELD::ClOrdID);
  const Cancel original = cancel(taken("F", "11=C1|41=" + longest + "y|55=QUILO|54=1"));
  EXPECT_EQ(original.fault.kind, Fault::Kind::bad_field);
  EXPECT_EQ(original.fault.tag, FIX::FIELD::OrigClOrdID);
}

TEST(FixMessages, TheDictionaryRefusesWhatTheExchangeDoesNotHave) {
  // Selling short exempt, a pegged order, a time in force of FIX 4.4 that is not ours.
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=6|38=1|40=1"), FIX::IncorrectTagValue);
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=1|40=P"), FIX::IncorrectTagValue);
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=1|40=1|59=5"), FIX::IncorrectTagValue);
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=1|40=1|7928=X"), FIX::IncorrectTagValue);
  // A field of FIX 4.4 that an order here does not have, and one of no dictionary.
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=1|40=1|110=5"), FIX::InvalidTagNumber);
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=1|40=1|9999=5"), FIX::InvalidTagNumber);
  // A field of ours in a message that does not have it.
  EXPECT_THROW(taken("F", "11=A|41=B|55=QUILO|54=1|44=10"), FIX::TagNotDefinedForMessage);
  // What is required, and what is a number.
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|40=1"), FIX::RequiredTagMissing);
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=many|40=1"), FIX::IncorrectDataFormat);
  // A message of FIX 4.4 that the exchange does not take.
  EXPECT_THROW(taken("E", "66=L1|394=1|68=1"), FIX::InvalidMessageType);
}

TEST(FixMessages, ACancelAReplacementAndAMassCancelAreRead) {
  const Cancel one = cancel(taken("F", "11=C1|41=A1|37=9001|55=QUILO|54=1|38=100"));
  ASSERT_FALSE(one.fault);
  EXPECT_EQ(one.client_id, "C1");
  EXPECT_EQ(one.original_client_id, "A1");
  EXPECT_STREQ(one.cancel.symbol().c_str(), "QUILO");

  const Replace other = replace(taken("G", "11=R1|41=A1|55=QUILO|54=1|38=250|40=2|44=98.75|59=0"));
  ASSERT_FALSE(other.fault);
  EXPECT_EQ(other.client_id, "R1");
  EXPECT_EQ(other.original_client_id, "A1");
  EXPECT_EQ(other.replace.quantity(), 250);
  EXPECT_EQ(other.replace.price(), 987'500);
  EXPECT_EQ(other.replace.stop_price(), 0);

  const Replace no_price = replace(taken("G", "11=R1|41=A1|55=QUILO|54=1|38=250|40=2"));
  EXPECT_EQ(no_price.fault.kind, Fault::Kind::missing_field);
  EXPECT_EQ(no_price.fault.tag, FIX::FIELD::Price);
  const Replace no_shares = replace(taken("G", "11=R1|41=A1|55=QUILO|54=1|38=0|40=2|44=1"));
  EXPECT_EQ(no_shares.fault.reason, wire::RejectReason::INVALID_QUANTITY);

  const MassCancel all = mass_cancel(taken("q", "11=M1|530=7"));
  ASSERT_FALSE(all.fault);
  EXPECT_EQ(all.client_id, "M1");
  EXPECT_EQ(all.cancel.scope(), wire::MassCancelScope::ALL_ORDERS);
  const MassCancel symbol = mass_cancel(taken("q", "11=M2|530=1|55=QUILO"));
  ASSERT_FALSE(symbol.fault);
  EXPECT_EQ(symbol.cancel.scope(), wire::MassCancelScope::SYMBOL_ORDERS);
  EXPECT_STREQ(symbol.cancel.symbol().c_str(), "QUILO");
  const MassCancel which = mass_cancel(taken("q", "11=M3|530=1"));
  EXPECT_EQ(which.fault.kind, Fault::Kind::missing_field);
  EXPECT_EQ(which.fault.tag, FIX::FIELD::Symbol);
}

TEST(FixMessages, AnAcceptedOrderAndItsFillsAreExecutionReports) {
  FIX::Message out;
  const ReportText text{.client_id = "A1"};
  ASSERT_EQ(encode(report_of(wire::ExecType::ORDER_ACCEPTED, wire::OrderStatus::OPEN), text, out),
            Encoded::execution_report);
  EXPECT_EQ(sent(out), "35=8|" + std::string{kHeader} +
                           "6=0.00|11=A1|14=0|17=E3-77|37=9001|38=100|39=0|40=2|44=99.50|54=1|"
                           "55=QUILO|59=0|60=20261201-14:30:00.123456|150=0|151=100|");

  // 40 of the 100 at $99.40, the order resting: it added liquidity.
  wire::ExecutionReport fill =
      report_of(wire::ExecType::TRADE, wire::OrderStatus::PARTIALLY_FILLED);
  fill.last_quantity(40);
  fill.last_price(994'000);
  fill.cumulative_quantity(40);
  fill.leaves_quantity(60);
  fill.cumulative_notional(39'760'000);
  fill.trade_id(5150);
  ASSERT_EQ(encode(fill, text, out), Encoded::execution_report);
  EXPECT_EQ(sent(out),
            "35=8|" + std::string{kHeader} +
                "6=99.40|11=A1|14=40|17=E3-77|31=99.40|32=40|37=9001|38=100|39=1|40=2|44=99.50|"
                "54=1|55=QUILO|59=0|60=20261201-14:30:00.123456|150=F|151=60|851=1|880=5150|");

  // The other 60 at $99.4125 as the aggressor: the average is to the nearest ten-thousandth.
  fill.order_status(wire::OrderStatus::FILLED);
  fill.last_quantity(60);
  fill.last_price(994'125);
  fill.cumulative_quantity(100);
  fill.leaves_quantity(0);
  fill.cumulative_notional(39'760'000 + 59'647'500);
  fill.aggressor(true);
  ASSERT_EQ(encode(fill, text, out), Encoded::execution_report);
  EXPECT_EQ(sent(out),
            "35=8|" + std::string{kHeader} +
                "6=99.4075|11=A1|14=100|17=E3-77|31=99.4125|32=60|37=9001|38=100|39=2|40=2|"
                "44=99.50|54=1|55=QUILO|59=0|60=20261201-14:30:00.123456|150=F|151=0|851=2|"
                "880=5150|");

  // A fill in a cross neither added nor removed.
  fill.trade_condition(wire::TradeCondition::OPENING_CROSS);
  ASSERT_EQ(encode(fill, text, out), Encoded::execution_report);
  EXPECT_EQ(sent(out).find("|851="), std::string::npos);
}

TEST(FixMessages, EveryWayAnOrderEndsOrChangesIsAnExecutionReport) {
  FIX::Message out;
  wire::ExecutionReport canceled =
      report_of(wire::ExecType::CANCELED, wire::OrderStatus::CLOSED_CANCELED);
  canceled.leaves_quantity(0);
  ASSERT_EQ(encode(canceled, {.client_id = "C1", .original_client_id = "A1"}, out),
            Encoded::execution_report);
  EXPECT_EQ(sent(out), "35=8|" + std::string{kHeader} +
                           "6=0.00|11=C1|14=0|17=E3-77|37=9001|38=100|39=4|40=2|41=A1|44=99.50|"
                           "54=1|55=QUILO|59=0|60=20261201-14:30:00.123456|150=4|151=0|");

  wire::ExecutionReport replaced = report_of(wire::ExecType::REPLACED, wire::OrderStatus::OPEN);
  replaced.type(wire::OrderType::STOP_LIMIT);
  replaced.stop_price(990'000);
  replaced.time_in_force(wire::TimeInForce::GOOD_TILL_CANCEL);
  replaced.side(wire::Side::SELL);
  ASSERT_EQ(encode(replaced, {.client_id = "R1", .original_client_id = "A1"}, out),
            Encoded::execution_report);
  EXPECT_EQ(sent(out), "35=8|" + std::string{kHeader} +
                           "6=0.00|11=R1|14=0|17=E3-77|37=9001|38=100|39=0|40=4|41=A1|44=99.50|"
                           "54=2|55=QUILO|59=1|60=20261201-14:30:00.123456|99=99.00|150=5|"
                           "151=100|");

  wire::ExecutionReport expired =
      report_of(wire::ExecType::EXPIRED, wire::OrderStatus::CLOSED_EXPIRED);
  expired.leaves_quantity(0);
  ASSERT_EQ(encode(expired, {.client_id = "A1"}, out), Encoded::execution_report);
  EXPECT_NE(sent(out).find("|39=C|"), std::string::npos);
  EXPECT_NE(sent(out).find("|150=C|"), std::string::npos);

  // The exchange brought the order's price to the band.
  wire::ExecutionReport restated = report_of(wire::ExecType::RESTATED, wire::OrderStatus::OPEN);
  restated.price(990'000);
  ASSERT_EQ(encode(restated, {.client_id = "A1"}, out), Encoded::execution_report);
  EXPECT_EQ(sent(out), "35=8|" + std::string{kHeader} +
                           "6=0.00|11=A1|14=0|17=E3-77|37=9001|38=100|39=0|40=2|44=99.00|54=1|"
                           "55=QUILO|59=0|60=20261201-14:30:00.123456|150=D|151=100|378=8|");

  wire::ExecutionReport broken =
      report_of(wire::ExecType::TRADE_BREAK, wire::OrderStatus::PARTIALLY_FILLED);
  broken.last_quantity(40);
  broken.last_price(994'000);
  broken.trade_id(5150);
  ASSERT_EQ(encode(broken, {.client_id = "A1"}, out), Encoded::execution_report);
  EXPECT_NE(sent(out).find("|150=H|"), std::string::npos);
  EXPECT_NE(sent(out).find("|880=5150|"), std::string::npos);
}

TEST(FixMessages, ARefusedOrderSaysWhyInTheExchangesWords) {
  FIX::Message out;
  // The gateway's own refusal: no order id, no time, no execution number of an engine.
  wire::ExecutionReport refused;
  refused.exec_type(wire::ExecType::REJECTED);
  refused.order_status(wire::OrderStatus::CLOSED_REJECTED);
  refused.reject_reason(wire::RejectReason::INSUFFICIENT_BUYING_POWER);
  refused.symbol("QUILO");
  refused.side(wire::Side::BUY);
  refused.type(wire::OrderType::LIMIT);
  refused.price(995'000);
  refused.quantity(100);
  ASSERT_EQ(encode(refused, {.client_id = "A1", .local_id = 12, .now = kTime}, out),
            Encoded::execution_report);
  EXPECT_EQ(sent(out), "35=8|" + std::string{kHeader} +
                           "6=0.00|11=A1|14=0|17=G12|37=NONE|38=100|39=8|40=2|44=99.50|54=1|"
                           "55=QUILO|58=insufficient buying power|59=0|"
                           "60=20261201-14:30:00.123456|103=3|150=8|151=0|");

  // A symbol too long to be one of ours is given back as the client wrote it.
  refused.symbol("");
  refused.reject_reason(wire::RejectReason::UNKNOWN_SYMBOL);
  ASSERT_EQ(encode(refused,
                   {.client_id = "A1", .symbol = "NINECHARS", .local_id = 13, .now = kTime}, out),
            Encoded::execution_report);
  const std::string unknown = sent(out);
  EXPECT_NE(unknown.find("|55=NINECHARS|58=unknown symbol|"), std::string::npos) << unknown;
  EXPECT_NE(unknown.find("|103=1|"), std::string::npos) << unknown;

  struct Row {
    wire::RejectReason reason;
    std::string_view code;
  };
  for (const Row& row : {
           Row{wire::RejectReason::MARKET_CLOSED, "|103=2|"},
           Row{wire::RejectReason::SYMBOL_HALTED, "|103=0|"},
           Row{wire::RejectReason::PRICE_OUTSIDE_BANDS, "|103=0|"},
           Row{wire::RejectReason::ORDER_TOO_LARGE, "|103=3|"},
           Row{wire::RejectReason::INSUFFICIENT_SHARES, "|103=3|"},
           Row{wire::RejectReason::TOO_MANY_OPEN_ORDERS, "|103=3|"},
           Row{wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID, "|103=6|"},
           Row{wire::RejectReason::TIF_NOT_VALID_IN_PHASE, "|103=11|"},
           Row{wire::RejectReason::INVALID_QUANTITY, "|103=13|"},
           Row{wire::RejectReason::INVALID_PRICE_INCREMENT, "|103=99|"},
           Row{wire::RejectReason::EXCHANGE_BUSY, "|103=99|"},
           Row{wire::RejectReason::RATE_LIMIT_EXCEEDED, "|103=99|"},
       }) {
    refused.reject_reason(row.reason);
    ASSERT_EQ(encode(refused, {.client_id = "A1", .symbol = "QUILO", .now = kTime}, out),
              Encoded::execution_report);
    EXPECT_NE(sent(out).find(row.code), std::string::npos) << row.code;
  }
}

TEST(FixMessages, ARefusedCancelOrReplacementIsACancelReject) {
  FIX::Message out;
  wire::ExecutionReport late =
      report_of(wire::ExecType::CANCEL_REJECTED, wire::OrderStatus::FILLED);
  late.reject_reason(wire::RejectReason::TOO_LATE_TO_CANCEL);
  ASSERT_EQ(encode(late, {.client_id = "C1", .original_client_id = "A1"}, out),
            Encoded::cancel_reject);
  EXPECT_EQ(sent(out), "35=9|" + std::string{kHeader} +
                           "11=C1|37=9001|39=2|41=A1|58=too late to cancel|"
                           "60=20261201-14:30:00.123456|102=0|434=1|");

  // An order the gateway does not know: no order id, and its state is "rejected", as FIX has it.
  wire::ExecutionReport unknown;
  unknown.exec_type(wire::ExecType::CANCEL_REJECTED);
  unknown.reject_reason(wire::RejectReason::UNKNOWN_ORDER);
  ASSERT_EQ(
      encode(unknown,
             {.client_id = "R1", .original_client_id = "A9", .now = kTime, .replacement = true},
             out),
      Encoded::cancel_reject);
  EXPECT_EQ(sent(out), "35=9|" + std::string{kHeader} +
                           "11=R1|37=NONE|39=8|41=A9|58=unknown order|"
                           "60=20261201-14:30:00.123456|102=1|434=2|");

  struct Row {
    wire::RejectReason reason;
    std::string_view code;
  };
  for (const Row& row : {
           Row{wire::RejectReason::REQUEST_PENDING, "|102=3|"},
           Row{wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID, "|102=6|"},
           Row{wire::RejectReason::MARKET_CLOSED, "|102=2|"},
           Row{wire::RejectReason::INSUFFICIENT_BUYING_POWER, "|102=99|"},
           Row{wire::RejectReason::RATE_LIMIT_EXCEEDED, "|102=99|"},
       }) {
    late.reject_reason(row.reason);
    ASSERT_EQ(encode(late, {.client_id = "C1", .original_client_id = "A1"}, out),
              Encoded::cancel_reject);
    EXPECT_NE(sent(out).find(row.code), std::string::npos) << row.code;
  }
}

TEST(FixMessages, AMassCancelIsAnsweredWithHowManyOrdersItCancelled) {
  FIX::Message out;
  wire::ExecutionReport done;
  done.market_id(3);
  done.exec_id(81);
  done.timestamp(kTime);
  done.exec_type(wire::ExecType::MASS_CANCEL_DONE);
  done.affected_orders(4);
  ASSERT_EQ(encode(done, {.client_id = "M1"}, out), Encoded::mass_cancel_report);
  EXPECT_EQ(sent(out), "35=r|" + std::string{kHeader} +
                           "11=M1|37=E3-81|60=20261201-14:30:00.123456|530=7|531=7|533=4|");

  done.symbol("QUILO");
  ASSERT_EQ(encode(done, {.client_id = "M2"}, out), Encoded::mass_cancel_report);
  EXPECT_EQ(sent(out),
            "35=r|" + std::string{kHeader} +
                "11=M2|37=E3-81|55=QUILO|60=20261201-14:30:00.123456|530=1|531=1|533=4|");

  wire::ExecutionReport refused;
  refused.exec_type(wire::ExecType::MASS_CANCEL_DONE);
  refused.reject_reason(wire::RejectReason::UNKNOWN_SYMBOL);
  ASSERT_EQ(
      encode(refused, {.client_id = "M3", .symbol = "NOPE", .local_id = 5, .now = kTime}, out),
      Encoded::mass_cancel_report);
  EXPECT_EQ(sent(out), "35=r|" + std::string{kHeader} +
                           "11=M3|37=G5|55=NOPE|58=unknown symbol|60=20261201-14:30:00.123456|"
                           "530=1|531=0|532=1|");
}

TEST(FixMessages, ABusinessRejectNamesTheMessageItRefuses) {
  const FIX::Message refused = taken("D", "11=A1|55=QUILO|54=1|38=100|40=2");
  FIX::Message out;
  business_reject(refused, 5, "A1", "Price (44) is required for this order type", out);
  EXPECT_EQ(sent(out),
            "35=j|" + std::string{kHeader} +
                "45=2|58=Price (44) is required for this order type|372=D|379=A1|380=5|");
}

TEST(FixMessages, AMassStatusRequestIsReadAndAnOrdersStandingWrittenAsItsAnswer) {
  EXPECT_EQ(mass_status(taken("AF", "584=st-1|585=7")).request_id, "st-1");
  EXPECT_EQ(mass_status(taken("AF", "584=st-1|585=7|55=QUILO")).symbol, "") << "all of them";
  EXPECT_EQ(mass_status(taken("AF", "584=st-2|585=1|55=QUILO")).symbol, "QUILO");

  // How the order stands, whatever last happened to it (here a fill): no trade is told again.
  wire::ExecutionReport order =
      report_of(wire::ExecType::TRADE, wire::OrderStatus::PARTIALLY_FILLED);
  order.last_quantity(40);
  order.last_price(994'000);
  order.cumulative_quantity(40);
  order.cumulative_notional(39'760'000);
  order.leaves_quantity(60);
  FIX::Message out;
  ASSERT_EQ(
      encode(
          order,
          {.client_id = "A1", .status_request = "st-1", .status_reports = 3, .last_status = true},
          out),
      Encoded::execution_report);
  EXPECT_EQ(sent(out), "35=8|" + std::string{kHeader} +
                           "6=99.40|11=A1|14=40|17=E3-77|37=9001|38=100|39=1|40=2|44=99.50|54=1|"
                           "55=QUILO|59=0|60=20261201-14:30:00.123456|150=I|151=60|584=st-1|"
                           "911=3|912=Y|");
}

TEST(FixMessages, ACancelMayNameTheExchangesOwnIdOfTheOrder) {
  EXPECT_EQ(cancel(taken("F", "11=C1|41=NONE|37=9001|55=QUILO|54=1")).cancel.order_id(), 9001U);
  EXPECT_EQ(cancel(taken("F", "11=C1|41=A1|55=QUILO|54=1")).cancel.order_id(), 0U);
  // What is no number of the exchange's is not one.
  EXPECT_EQ(cancel(taken("F", "11=C1|41=A1|37=NONE|55=QUILO|54=1")).cancel.order_id(), 0U);
  EXPECT_EQ(cancel(taken("F", "11=C1|41=A1|37=12x|55=QUILO|54=1")).cancel.order_id(), 0U);
}

TEST(FixMessages, AReportOfAKindThisBuildDoesNotKnowIsNoMessage) {
  FIX::Message out;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): a newer engine's enumerator
  const auto type = static_cast<wire::ExecType>(250);
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): likewise
  const auto status = static_cast<wire::OrderStatus>(250);
  wire::ExecutionReport later = report_of(type, wire::OrderStatus::OPEN);
  EXPECT_EQ(encode(later, {.client_id = "A1"}, out), Encoded::nothing);
  later = report_of(wire::ExecType::TRADE, status);
  EXPECT_EQ(encode(later, {.client_id = "A1"}, out), Encoded::nothing);
}

TEST(FixMessages, PricesAndTimesAreWrittenAsFixHasThem) {
  EXPECT_EQ(price_text(0), "0.00");
  EXPECT_EQ(price_text(1), "0.0001");
  EXPECT_EQ(price_text(100), "0.01");
  EXPECT_EQ(price_text(995'000), "99.50");
  EXPECT_EQ(price_text(991'250), "99.125");
  EXPECT_EQ(price_text(10'000'000'000), "1000000.00");
  EXPECT_EQ(price_text(-12'345), "-1.2345");
  EXPECT_EQ(time_text(0), "19700101-00:00:00.000000");
  EXPECT_EQ(time_text(kTime), "20261201-14:30:00.123456");
  // The last day of February in a leap year.
  EXPECT_EQ(time_text(1'835'481'599'999'999'000), "20280229-23:59:59.999999");

  // Every price the gateway writes it reads back the same.
  std::mt19937_64 random{
      20261201};  // NOLINT(cert-msc32-c,cert-msc51-cpp): the same prices every run
  std::uniform_int_distribution<std::int64_t> any{1, 50'000'000'000};
  for (int i = 0; i < 20'000; ++i) {
    const std::int64_t price = any(random);
    const NewOrder read =
        new_order(taken("D", "11=A|55=QUILO|54=1|38=1|40=2|44=" + price_text(price)));
    ASSERT_FALSE(read.fault) << price;
    ASSERT_EQ(read.order.price(), price);
  }
}

TEST(FixMessages, AnExpiryOnADayThatIsNotInTheCalendarCannotBeRead) {
  // QuickFIX 1.16.0 checks a timestamp's month and hour but lets the thirtieth of February by.
  for (const std::string_view when : {"20270230-10:00:00", "20260431-10:00:00"}) {
    const NewOrder read =
        new_order(taken("D", "11=A|55=QUILO|54=1|38=1|40=2|44=1|59=6|126=" + std::string{when}));
    EXPECT_EQ(read.fault.kind, Fault::Kind::bad_field) << when;
    EXPECT_EQ(read.fault.tag, FIX::FIELD::ExpireTime) << when;
  }
  EXPECT_THROW(taken("D", "11=A|55=QUILO|54=1|38=1|40=2|44=1|59=6|126=20261301-10:00:00"),
               FIX::IncorrectDataFormat);
}

}  // namespace
}  // namespace dse::gateway::fix
