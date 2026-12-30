#include "dse/gateway/fix_messages.hpp"

#include <quickfix/FieldNumbers.h>
#include <quickfix/Message.h>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "dse/gateway/reasons.hpp"

namespace dse::gateway::fix {
namespace {

namespace tag = FIX::FIELD;

constexpr std::int64_t kTicksPerDollar = 10'000;
constexpr int kPriceDecimals = 4;

[[nodiscard]] const std::string* field(const FIX::Message& message, int number) {
  return message.isSetField(number) ? &message.getField(number) : nullptr;
}

[[nodiscard]] std::string_view text_of(const FIX::Message& message, int number) {
  const std::string* value = field(message, number);
  return value == nullptr ? std::string_view{} : std::string_view{*value};
}

void fail(Fault& fault, Fault::Kind kind, wire::RejectReason reason, int number) {
  if (!fault) {
    fault = {.kind = kind, .reason = reason, .tag = number};
  }
}
void refuse(Fault& fault, wire::RejectReason reason) {
  fail(fault, Fault::Kind::refused, reason, 0);
}
void missing(Fault& fault, int number) {
  fail(fault, Fault::Kind::missing_field, wire::RejectReason::NONE, number);
}
void unreadable(Fault& fault, int number) {
  fail(fault, Fault::Kind::bad_field, wire::RejectReason::NONE, number);
}

enum class Number : std::uint8_t { ok, malformed, too_precise, too_large };

/// A FIX decimal as a whole number of 10^-`decimals`: digits with at most
/// one point and at most a sign before them, nothing else. Digits beyond
/// `decimals` may only be zeros.
[[nodiscard]] Number parse_decimal(std::string_view text, int decimals, std::int64_t& out) {
  bool negative = false;
  if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
    negative = text.front() == '-';
    text.remove_prefix(1);
  }
  constexpr std::int64_t kMost = std::numeric_limits<std::int64_t>::max();
  std::int64_t value = 0;
  int digits = 0;
  int after_point = -1;
  Number result = Number::ok;
  for (const char c : text) {
    if (c == '.') {
      if (after_point >= 0) {
        return Number::malformed;
      }
      after_point = 0;
      continue;
    }
    if (c < '0' || c > '9') {
      return Number::malformed;
    }
    ++digits;
    const int digit = c - '0';
    if (after_point >= 0) {
      ++after_point;
    }
    if (after_point > decimals) {
      if (digit != 0 && result == Number::ok) {
        result = Number::too_precise;
      }
      continue;
    }
    if (value > (kMost - digit) / 10) {
      result = Number::too_large;
      continue;
    }
    value = (value * 10) + digit;
  }
  if (digits == 0) {
    return Number::malformed;
  }
  for (int i = after_point < 0 ? 0 : after_point; i < decimals && result != Number::too_large;
       ++i) {
    if (value > kMost / 10) {
      result = Number::too_large;
    } else {
      value *= 10;
    }
  }
  out = negative ? -value : value;
  return result;
}

[[nodiscard]] bool digits(std::string_view text, std::size_t from, std::size_t count, int& out) {
  out = 0;
  for (std::size_t i = from; i < from + count; ++i) {
    if (i >= text.size() || text[i] < '0' || text[i] > '9') {
      return false;
    }
    out = (out * 10) + (text[i] - '0');
  }
  return true;
}

/// A `UTCTimestamp` (`YYYYMMDD-HH:MM:SS`, with or without a fraction of a
/// second) as Unix nanoseconds.
[[nodiscard]] bool parse_time(std::string_view text, std::int64_t& out) {
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (text.size() < 17 || !digits(text, 0, 4, year) || !digits(text, 4, 2, month) ||
      !digits(text, 6, 2, day) || text[8] != '-' || !digits(text, 9, 2, hour) || text[11] != ':' ||
      !digits(text, 12, 2, minute) || text[14] != ':' || !digits(text, 15, 2, second)) {
    return false;
  }
  std::int64_t fraction = 0;
  if (text.size() > 17) {
    const std::string_view rest = text.substr(18);
    if (text[17] != '.' || rest.empty() || rest.size() > 9) {
      return false;
    }
    for (std::size_t i = 0; i < 9; ++i) {
      const char c = i < rest.size() ? rest[i] : '0';
      if (c < '0' || c > '9') {
        return false;
      }
      fraction = (fraction * 10) + (c - '0');
    }
  }
  const std::chrono::year_month_day date{std::chrono::year{year},
                                         std::chrono::month{static_cast<unsigned>(month)},
                                         std::chrono::day{static_cast<unsigned>(day)}};
  // A leap second is taken as the second before it, as QuickFIX does.
  if (!date.ok() || year < 1970 || year > 2200 || hour > 23 || minute > 59 || second > 60) {
    return false;
  }
  const std::int64_t days = std::chrono::sys_days{date}.time_since_epoch().count();
  const std::int64_t seconds = (days * 86'400) + (std::int64_t{hour} * 3'600) +
                               (std::int64_t{minute} * 60) + (second == 60 ? 59 : second);
  out = (seconds * 1'000'000'000) + fraction;
  return true;
}

/// `ClOrdID` and `OrigClOrdID`: text of a length the gateway keeps.
[[nodiscard]] std::string client_id(const FIX::Message& message, int number, Fault& fault) {
  const std::string_view text = text_of(message, number);
  if (text.empty()) {
    missing(fault, number);
  } else if (text.size() > kMaxClientIdLength) {
    unreadable(fault, number);
    return {};
  }
  return std::string{text};
}

/// `Symbol`: at most eight characters; a longer one is no symbol of ours.
template <class Request>
void read_symbol(const FIX::Message& message, Request& request, Fault& fault) {
  const std::string* text = field(message, tag::Symbol);
  if (text == nullptr) {
    missing(fault, tag::Symbol);
  } else if (text->size() > 8) {
    refuse(fault, wire::RejectReason::UNKNOWN_SYMBOL);
  } else {
    request.symbol(text->c_str());
  }
}

/// `OrderQty`: whole shares, more than none.
[[nodiscard]] std::int64_t read_quantity(const FIX::Message& message, Fault& fault) {
  const std::string* text = field(message, tag::OrderQty);
  if (text == nullptr) {
    missing(fault, tag::OrderQty);
    return 0;
  }
  std::int64_t quantity = 0;
  switch (parse_decimal(*text, 0, quantity)) {
    case Number::malformed:
      unreadable(fault, tag::OrderQty);
      return 0;
    case Number::too_precise:
      refuse(fault, wire::RejectReason::INVALID_QUANTITY);
      return 0;
    case Number::too_large:
      refuse(fault, wire::RejectReason::ORDER_TOO_LARGE);
      return 0;
    case Number::ok:
      break;
  }
  if (quantity <= 0) {
    refuse(fault, wire::RejectReason::INVALID_QUANTITY);
    return 0;
  }
  return quantity;
}

/// `Price` or `StopPx`, which the order's type calls for: ten-thousandths of
/// a dollar, more than nothing.
[[nodiscard]] std::int64_t read_price(const FIX::Message& message, int number, Fault& fault) {
  const std::string* text = field(message, number);
  if (text == nullptr) {
    missing(fault, number);
    return 0;
  }
  std::int64_t price = 0;
  switch (parse_decimal(*text, kPriceDecimals, price)) {
    case Number::malformed:
      unreadable(fault, number);
      return 0;
    case Number::too_precise:
    case Number::too_large:
      refuse(fault, wire::RejectReason::INVALID_PRICE_INCREMENT);
      return 0;
    case Number::ok:
      break;
  }
  if (price <= 0) {
    refuse(fault, wire::RejectReason::INVALID_PRICE_INCREMENT);
    return 0;
  }
  return price;
}

struct Prices {
  std::int64_t price = 0;
  std::int64_t stop_price = 0;
};

/// The prices an order of type `OrdType` has; one it has no use for is not read.
[[nodiscard]] Prices read_prices(const FIX::Message& message, wire::OrderType type, Fault& fault) {
  Prices prices;
  if (type == wire::OrderType::LIMIT || type == wire::OrderType::STOP_LIMIT) {
    prices.price = read_price(message, tag::Price, fault);
  }
  if (type == wire::OrderType::STOP || type == wire::OrderType::STOP_LIMIT) {
    prices.stop_price = read_price(message, tag::StopPx, fault);
  }
  return prices;
}

[[nodiscard]] wire::OrderType read_type(const FIX::Message& message, Fault& fault) {
  const std::string_view text = text_of(message, tag::OrdType);
  if (text == "1") {
    return wire::OrderType::MARKET;
  }
  if (text == "2") {
    return wire::OrderType::LIMIT;
  }
  if (text == "3") {
    return wire::OrderType::STOP;
  }
  if (text == "4") {
    return wire::OrderType::STOP_LIMIT;
  }
  if (text.empty()) {
    missing(fault, tag::OrdType);
  } else {
    unreadable(fault, tag::OrdType);
  }
  return wire::OrderType::LIMIT;
}

[[nodiscard]] wire::Side read_side(const FIX::Message& message, Fault& fault) {
  const std::string_view text = text_of(message, tag::Side);
  if (text == "1") {
    return wire::Side::BUY;
  }
  if (text == "2" || text == "5") {
    return wire::Side::SELL;
  }
  if (text.empty()) {
    missing(fault, tag::Side);
  } else {
    unreadable(fault, tag::Side);
  }
  return wire::Side::BUY;
}

/// Whether an order may borrow: `Side` 5 is a short sale, and `CashMargin` says cash (1) or margin
/// (2).
[[nodiscard]] bool read_borrow(const FIX::Message& message, Fault& fault) {
  const std::string_view margin = text_of(message, tag::CashMargin);
  if (!margin.empty() && margin != "1" && margin != "2") {
    unreadable(fault, tag::CashMargin);
  }
  return margin == "2" || text_of(message, tag::Side) == "5";
}

[[nodiscard]] wire::TimeInForce read_time_in_force(const FIX::Message& message, Fault& fault) {
  const std::string_view text = text_of(message, tag::TimeInForce);
  if (text.empty() || text == "0") {
    return wire::TimeInForce::DAY;
  }
  if (text == "1") {
    return wire::TimeInForce::GOOD_TILL_CANCEL;
  }
  if (text == "2") {
    return wire::TimeInForce::AT_THE_OPEN;
  }
  if (text == "3") {
    return wire::TimeInForce::IMMEDIATE_OR_CANCEL;
  }
  if (text == "4") {
    return wire::TimeInForce::FILL_OR_KILL;
  }
  if (text == "6") {
    return wire::TimeInForce::GOOD_TILL_DATE;
  }
  if (text == "7") {
    return wire::TimeInForce::AT_THE_CLOSE;
  }
  unreadable(fault, tag::TimeInForce);
  return wire::TimeInForce::DAY;
}

[[nodiscard]] wire::SelfTradePrevention read_self_trade(const FIX::Message& message, Fault& fault) {
  const std::string_view text = text_of(message, kSelfTradePreventionTag);
  if (text.empty()) {
    return wire::SelfTradePrevention::ACCOUNT_DEFAULT;
  }
  if (text == "N") {
    return wire::SelfTradePrevention::CANCEL_NEWEST;
  }
  if (text == "O") {
    return wire::SelfTradePrevention::CANCEL_OLDEST;
  }
  if (text == "B") {
    return wire::SelfTradePrevention::CANCEL_BOTH;
  }
  if (text == "D") {
    return wire::SelfTradePrevention::DECREMENT_AND_CANCEL;
  }
  unreadable(fault, kSelfTradePreventionTag);
  return wire::SelfTradePrevention::ACCOUNT_DEFAULT;
}

/// `ExecInst` is a list of letters with spaces between; `G` is all-or-none, `M` in the middle
/// between the best bid and the best offer.
[[nodiscard]] bool instructed(const FIX::Message& message, std::string_view letter) {
  std::string_view text = text_of(message, tag::ExecInst);
  while (!text.empty()) {
    const std::size_t space = text.find(' ');
    if (text.substr(0, space) == letter) {
      return true;
    }
    text = space == std::string_view::npos ? std::string_view{} : text.substr(space + 1);
  }
  return false;
}

/// How much of the order others see (§ Market rules): `MaxFloor` is the shares that are shown at a
/// time, and none for a hidden order.
void read_display(const FIX::Message& message, wire::OrderNew& order, Fault& fault) {
  if (instructed(message, "M")) {
    order.display(wire::OrderDisplay::MIDPOINT);
  } else if (const std::string* text = field(message, tag::MaxFloor); text != nullptr) {
    std::int64_t shown = 0;
    if (parse_decimal(*text, 0, shown) != Number::ok || shown < 0) {
      unreadable(fault, tag::MaxFloor);
      return;
    }
    order.display(shown == 0 ? wire::OrderDisplay::HIDDEN : wire::OrderDisplay::ICEBERG);
    order.display_quantity(shown);
  }
}

// ---- out ------------------------------------------------------------------

void put(FIX::Message& out, int number, std::string_view value) {
  if (!value.empty()) {
    out.setField(number, std::string{value});
  }
}

template <class Integer>
void put_number(FIX::Message& out, int number, Integer value) {
  std::array<char, 24> buffer{};
  const auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value).ptr;
  out.setField(number, std::string{buffer.data(), end});
}

void put_char(FIX::Message& out, int number, char value) {
  out.setField(number, std::string(1, value));
}

void start(FIX::Message& out, const char* type) {
  out.clear();
  out.getHeader().setField(tag::MsgType, type);
}

[[nodiscard]] char side_char(wire::Side side) noexcept {
  return side == wire::Side::SELL ? '2' : '1';
}

[[nodiscard]] char type_char(wire::OrderType type) noexcept {
  switch (type) {
    case wire::OrderType::MARKET:
      return '1';
    case wire::OrderType::LIMIT:
      return '2';
    case wire::OrderType::STOP:
      return '3';
    case wire::OrderType::STOP_LIMIT:
      return '4';
  }
  return 0;
}

[[nodiscard]] char time_in_force_char(wire::TimeInForce time_in_force) noexcept {
  switch (time_in_force) {
    case wire::TimeInForce::DAY:
      return '0';
    case wire::TimeInForce::GOOD_TILL_CANCEL:
      return '1';
    case wire::TimeInForce::AT_THE_OPEN:
      return '2';
    case wire::TimeInForce::IMMEDIATE_OR_CANCEL:
      return '3';
    case wire::TimeInForce::FILL_OR_KILL:
      return '4';
    case wire::TimeInForce::GOOD_TILL_DATE:
      return '6';
    case wire::TimeInForce::AT_THE_CLOSE:
      return '7';
  }
  return 0;
}

[[nodiscard]] char status_char(wire::OrderStatus status) noexcept {
  switch (status) {
    case wire::OrderStatus::OPEN:
      return '0';
    case wire::OrderStatus::PARTIALLY_FILLED:
      return '1';
    case wire::OrderStatus::FILLED:
      return '2';
    case wire::OrderStatus::CLOSED_CANCELED:
      return '4';
    case wire::OrderStatus::CLOSED_REJECTED:
      return '8';
    case wire::OrderStatus::CLOSED_EXPIRED:
      return 'C';
  }
  return 0;
}

/// `ExecType` of the reports that are execution reports; 0 for the others.
[[nodiscard]] char exec_char(wire::ExecType type) noexcept {
  switch (type) {
    case wire::ExecType::ORDER_ACCEPTED:
      return '0';
    case wire::ExecType::TRADE:
      return 'F';
    case wire::ExecType::CANCELED:
      return '4';
    case wire::ExecType::REPLACED:
      return '5';
    case wire::ExecType::REJECTED:
      return '8';
    case wire::ExecType::EXPIRED:
      return 'C';
    case wire::ExecType::RESTATED:
      return 'D';
    case wire::ExecType::TRADE_BREAK:
      return 'H';
    case wire::ExecType::CANCEL_REJECTED:
    case wire::ExecType::MASS_CANCEL_DONE:
    case wire::ExecType::ORDERS_TAKEN:
      break;
  }
  return 0;
}

/// `OrdRejReason`: FIX 4.4 has a number for few of our reasons; the words
/// (`Text`) say which it is.
[[nodiscard]] int order_reject_code(wire::RejectReason reason) noexcept {
  switch (reason) {
    case wire::RejectReason::UNKNOWN_SYMBOL:
      return 1;
    case wire::RejectReason::MARKET_CLOSED:
      return 2;
    case wire::RejectReason::ORDER_TOO_LARGE:
    case wire::RejectReason::INSUFFICIENT_BUYING_POWER:
    case wire::RejectReason::INSUFFICIENT_SHARES:
    case wire::RejectReason::TOO_MANY_OPEN_ORDERS:
      return 3;
    case wire::RejectReason::UNKNOWN_ORDER:
      return 5;
    case wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID:
      return 6;
    case wire::RejectReason::TIF_NOT_VALID_IN_PHASE:
      return 11;
    case wire::RejectReason::INVALID_QUANTITY:
      return 13;
    case wire::RejectReason::SYMBOL_HALTED:
    case wire::RejectReason::PRICE_OUTSIDE_BANDS:
      return 0;
    default:
      return 99;
  }
}

/// `CxlRejReason`.
[[nodiscard]] int cancel_reject_code(wire::RejectReason reason) noexcept {
  switch (reason) {
    case wire::RejectReason::TOO_LATE_TO_CANCEL:
      return 0;
    case wire::RejectReason::UNKNOWN_ORDER:
      return 1;
    case wire::RejectReason::REQUEST_PENDING:
      return 3;
    case wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID:
      return 6;
    case wire::RejectReason::MARKET_CLOSED:
    case wire::RejectReason::SYMBOL_HALTED:
    case wire::RejectReason::PRICE_OUTSIDE_BANDS:
    case wire::RejectReason::TIF_NOT_VALID_IN_PHASE:
      return 2;
    default:
      return 99;
  }
}

void put_order_id(FIX::Message& out, std::uint64_t order_id) {
  if (order_id == 0) {
    out.setField(tag::OrderID, "NONE");
  } else {
    put_number(out, tag::OrderID, order_id);
  }
}

void put_reason(FIX::Message& out, wire::RejectReason reason) {
  if (reason != wire::RejectReason::NONE) {
    put(out, tag::Text, reason_text(reason));
  }
}

void put_time(FIX::Message& out, const wire::ExecutionReport& report, const ReportText& text) {
  out.setField(tag::TransactTime,
               time_text(report.timestamp() != 0 ? report.timestamp() : text.now));
}

void put_symbol(FIX::Message& out, const wire::ExecutionReport& report, const ReportText& text) {
  const std::string_view symbol = report.symbol().c_str();
  put(out, tag::Symbol, symbol.empty() ? text.symbol : symbol);
}

/// `ExecID`: the engine's number within its market, or the gateway's own.
[[nodiscard]] std::string execution_id(const wire::ExecutionReport& report,
                                       const ReportText& text) {
  std::array<char, 48> buffer{};
  char* at = buffer.data();
  char* const end = buffer.data() + buffer.size();
  if (report.exec_id() == 0) {
    *at++ = 'G';
    at = std::to_chars(at, end, text.local_id).ptr;
  } else {
    *at++ = 'E';
    at = std::to_chars(at, end, report.market_id()).ptr;
    *at++ = '-';
    at = std::to_chars(at, end, report.exec_id()).ptr;
  }
  return {buffer.data(), at};
}

Encoded cancel_reject(const wire::ExecutionReport& report, const ReportText& text,
                      FIX::Message& out) {
  const bool unknown = report.reject_reason() == wire::RejectReason::UNKNOWN_ORDER;
  const char status = unknown ? '8' : status_char(report.order_status());
  if (status == 0) {
    return Encoded::nothing;
  }
  start(out, "9");
  put_order_id(out, unknown ? 0 : report.order_id());
  put(out, tag::ClOrdID, text.client_id);
  put(out, tag::OrigClOrdID, text.original_client_id);
  put_char(out, tag::OrdStatus, status);
  put_char(out, tag::CxlRejResponseTo, text.replacement ? '2' : '1');
  put_number(out, tag::CxlRejReason, cancel_reject_code(report.reject_reason()));
  put_time(out, report, text);
  put_reason(out, report.reject_reason());
  return Encoded::cancel_reject;
}

Encoded mass_cancel_report(const wire::ExecutionReport& report, const ReportText& text,
                           FIX::Message& out) {
  start(out, "r");
  const std::string_view symbol = report.symbol().c_str();
  const char request = symbol.empty() && text.symbol.empty() ? '7' : '1';
  put(out, tag::ClOrdID, text.client_id);
  out.setField(tag::OrderID, execution_id(report, text));
  put_char(out, tag::MassCancelRequestType, request);
  if (report.reject_reason() == wire::RejectReason::NONE) {
    put_char(out, tag::MassCancelResponse, request);
    put_number(out, tag::TotalAffectedOrders, report.affected_orders());
  } else {
    put_char(out, tag::MassCancelResponse, '0');
    put_number(out, tag::MassCancelRejectReason,
               report.reject_reason() == wire::RejectReason::UNKNOWN_SYMBOL ? 1 : 99);
  }
  put_symbol(out, report, text);
  put_time(out, report, text);
  put_reason(out, report.reject_reason());
  return Encoded::mass_cancel_report;
}

}  // namespace

NewOrder new_order(const FIX::Message& message) {
  NewOrder result;
  wire::OrderNew& order = result.order;
  result.borrow = read_borrow(message, result.fault);
  result.client_id = client_id(message, tag::ClOrdID, result.fault);
  read_symbol(message, order, result.fault);
  order.side(read_side(message, result.fault));
  order.type(read_type(message, result.fault));
  order.quantity(read_quantity(message, result.fault));
  const Prices prices = read_prices(message, order.type(), result.fault);
  order.price(prices.price);
  order.stop_price(prices.stop_price);
  order.time_in_force(read_time_in_force(message, result.fault));
  order.all_or_none(instructed(message, "G"));
  read_display(message, order, result.fault);
  order.self_trade_prevention(read_self_trade(message, result.fault));
  if (order.time_in_force() == wire::TimeInForce::GOOD_TILL_DATE) {
    const std::string* expires = field(message, tag::ExpireTime);
    std::int64_t expire_time = 0;
    if (expires == nullptr) {
      missing(result.fault, tag::ExpireTime);
    } else if (!parse_time(*expires, expire_time)) {
      unreadable(result.fault, tag::ExpireTime);
    }
    order.expire_time(expire_time);
  }
  return result;
}

Cancel cancel(const FIX::Message& message) {
  Cancel result;
  result.client_id = client_id(message, tag::ClOrdID, result.fault);
  result.original_client_id = client_id(message, tag::OrigClOrdID, result.fault);
  read_symbol(message, result.cancel, result.fault);
  // The exchange's own number of the order, if that is what `37` is.
  const std::string_view order_id = text_of(message, tag::OrderID);
  std::uint64_t number = 0;
  const auto [end, error] =
      std::from_chars(order_id.data(), order_id.data() + order_id.size(), number);
  if (!order_id.empty() && error == std::errc{} && end == order_id.data() + order_id.size()) {
    result.cancel.order_id(number);
  }
  return result;
}

MassStatus mass_status(const FIX::Message& message) {
  MassStatus result;
  result.request_id = text_of(message, tag::MassStatusReqID).substr(0, kMaxClientIdLength);
  if (text_of(message, tag::MassStatusReqType) == "1") {
    result.symbol = text_of(message, tag::Symbol);
  }
  return result;
}

Replace replace(const FIX::Message& message) {
  Replace result;
  result.client_id = client_id(message, tag::ClOrdID, result.fault);
  result.original_client_id = client_id(message, tag::OrigClOrdID, result.fault);
  read_symbol(message, result.replace, result.fault);
  const wire::OrderType type = read_type(message, result.fault);
  result.replace.quantity(read_quantity(message, result.fault));
  const Prices prices = read_prices(message, type, result.fault);
  result.replace.price(prices.price);
  result.replace.stop_price(prices.stop_price);
  return result;
}

MassCancel mass_cancel(const FIX::Message& message) {
  MassCancel result;
  result.client_id = client_id(message, tag::ClOrdID, result.fault);
  const std::string_view scope = text_of(message, tag::MassCancelRequestType);
  if (scope == "7") {
    result.cancel.scope(wire::MassCancelScope::ALL_ORDERS);
  } else if (scope == "1") {
    result.cancel.scope(wire::MassCancelScope::SYMBOL_ORDERS);
    read_symbol(message, result.cancel, result.fault);
  } else if (scope.empty()) {
    missing(result.fault, tag::MassCancelRequestType);
  } else {
    unreadable(result.fault, tag::MassCancelRequestType);
  }
  return result;
}

Encoded encode(const wire::ExecutionReport& report, const ReportText& text, FIX::Message& out) {
  const bool standing = !text.status_request.empty();
  if (!standing && report.exec_type() == wire::ExecType::CANCEL_REJECTED) {
    return cancel_reject(report, text, out);
  }
  if (!standing && report.exec_type() == wire::ExecType::MASS_CANCEL_DONE) {
    return mass_cancel_report(report, text, out);
  }
  const char exec = standing ? 'I' : exec_char(report.exec_type());
  const char status = status_char(report.order_status());
  if (exec == 0 || status == 0) {
    return Encoded::nothing;
  }
  start(out, "8");
  put_order_id(out, report.order_id());
  put(out, tag::ClOrdID, text.client_id);
  put(out, tag::OrigClOrdID, text.original_client_id);
  out.setField(tag::ExecID, execution_id(report, text));
  put_char(out, tag::ExecType, exec);
  put_char(out, tag::OrdStatus, status);
  if (standing) {
    put(out, tag::MassStatusReqID, text.status_request);
    put_number(out, tag::TotNumReports, text.status_reports);
    if (text.last_status) {
      put_char(out, tag::LastRptRequested, 'Y');
    }
  }
  if (report.exec_type() == wire::ExecType::REJECTED) {
    put_number(out, tag::OrdRejReason, order_reject_code(report.reject_reason()));
  }
  if (!standing && report.exec_type() == wire::ExecType::RESTATED) {
    // "Market (exchange) option": the exchange changed the order (§ Market rules).
    put_number(out, tag::ExecRestatementReason, 8);
  }
  put_symbol(out, report, text);
  put_char(out, tag::Side, side_char(report.side()));
  put_number(out, tag::OrderQty, report.quantity());
  if (const char type = type_char(report.type()); type != 0) {
    put_char(out, tag::OrdType, type);
  }
  if (report.price() != 0) {
    out.setField(tag::Price, price_text(report.price()));
  }
  if (report.stop_price() != 0) {
    out.setField(tag::StopPx, price_text(report.stop_price()));
  }
  if (const char time_in_force = time_in_force_char(report.time_in_force()); time_in_force != 0) {
    put_char(out, tag::TimeInForce, time_in_force);
  }
  if (report.display() == wire::OrderDisplay::MIDPOINT) {
    put_char(out, tag::ExecInst, 'M');
  } else if (report.display() != wire::OrderDisplay::SHOWN) {
    put_number(out, tag::MaxFloor, report.display_quantity());
  }
  if (!standing && (report.exec_type() == wire::ExecType::TRADE ||
                    report.exec_type() == wire::ExecType::TRADE_BREAK)) {
    put_number(out, tag::LastQty, report.last_quantity());
    out.setField(tag::LastPx, price_text(report.last_price()));
    put_number(out, tag::TrdMatchID, report.trade_id());
    if (report.trade_condition() == wire::TradeCondition::REGULAR) {
      put_number(out, tag::LastLiquidityInd, report.aggressor() ? 2 : 1);
    }
    if (report.fee() != 0) {
      // Dollars in all, less than nothing for what the exchange pays.
      out.setField(tag::Commission, price_text(report.fee()));
      put_char(out, tag::CommType, '3');
    }
  }
  put_number(out, tag::LeavesQty, report.leaves_quantity());
  put_number(out, tag::CumQty, report.cumulative_quantity());
  const std::int64_t filled = report.cumulative_quantity();
  out.setField(tag::AvgPx,
               price_text(filled > 0 ? (report.cumulative_notional() + (filled / 2)) / filled : 0));
  put_time(out, report, text);
  put_reason(out, report.reject_reason());
  return Encoded::execution_report;
}

void business_reject(const FIX::Message& refused, int reason, std::string_view reference_id,
                     std::string_view text, FIX::Message& out) {
  const FIX::Header& header = refused.getHeader();
  const std::string sequence =
      header.isSetField(tag::MsgSeqNum) ? header.getField(tag::MsgSeqNum) : std::string{};
  const std::string type =
      header.isSetField(tag::MsgType) ? header.getField(tag::MsgType) : std::string{};
  start(out, "j");
  put(out, tag::RefSeqNum, sequence);
  put(out, tag::RefMsgType, type);
  put(out, tag::BusinessRejectRefID, reference_id);
  put_number(out, tag::BusinessRejectReason, reason);
  put(out, tag::Text, text);
}

std::string price_text(std::int64_t price) {
  std::array<char, 32> buffer{};
  char* at = buffer.data();
  char* const end = buffer.data() + buffer.size();
  // The magnitude as unsigned, so that the smallest number has one too.
  const std::uint64_t magnitude = price < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(price)
                                            : static_cast<std::uint64_t>(price);
  if (price < 0) {
    *at++ = '-';
  }
  at = std::to_chars(at, end, magnitude / kTicksPerDollar).ptr;
  *at++ = '.';
  std::uint64_t fraction = magnitude % kTicksPerDollar;
  std::array<char, kPriceDecimals> decimals{};
  for (int i = kPriceDecimals - 1; i >= 0; --i) {
    decimals.at(static_cast<std::size_t>(i)) = static_cast<char>('0' + (fraction % 10));
    fraction /= 10;
  }
  std::size_t count = kPriceDecimals;
  while (count > 2 && decimals.at(count - 1) == '0') {
    --count;
  }
  for (std::size_t i = 0; i < count; ++i) {
    *at++ = decimals.at(i);
  }
  return {buffer.data(), at};
}

std::string time_text(std::int64_t unix_nanoseconds) {
  using std::chrono::duration_cast;
  const std::chrono::sys_time<std::chrono::microseconds> time{
      duration_cast<std::chrono::microseconds>(std::chrono::nanoseconds{unix_nanoseconds})};
  const auto day = std::chrono::floor<std::chrono::days>(time);
  const std::chrono::year_month_day date{day};
  const std::chrono::hh_mm_ss clock{time - day};
  std::string text(24, '0');
  const auto write = [&text](std::size_t at, std::size_t width, std::int64_t value) {
    for (std::size_t i = width; i-- > 0;) {
      text.at(at + i) = static_cast<char>('0' + (value % 10));
      value /= 10;
    }
  };
  write(0, 4, static_cast<int>(date.year()));
  write(4, 2, static_cast<unsigned>(date.month()));
  write(6, 2, static_cast<unsigned>(date.day()));
  text[8] = '-';
  write(9, 2, clock.hours().count());
  text[11] = ':';
  write(12, 2, clock.minutes().count());
  text[14] = ':';
  write(15, 2, clock.seconds().count());
  text[17] = '.';
  write(18, 6, clock.subseconds().count());
  return text;
}

}  // namespace dse::gateway::fix
