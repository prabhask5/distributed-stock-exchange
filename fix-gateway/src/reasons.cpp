#include "dse/gateway/reasons.hpp"

namespace dse::gateway {

std::string_view reason_text(wire::RejectReason reason) noexcept {
  switch (reason) {
    case wire::RejectReason::NONE:
      return "";
    case wire::RejectReason::UNKNOWN_SYMBOL:
      return "unknown symbol";
    case wire::RejectReason::MARKET_CLOSED:
      return "market closed";
    case wire::RejectReason::SYMBOL_HALTED:
      return "symbol halted";
    case wire::RejectReason::INVALID_PRICE_INCREMENT:
      return "invalid price increment";
    case wire::RejectReason::INVALID_QUANTITY:
      return "invalid quantity";
    case wire::RejectReason::PRICE_OUTSIDE_BANDS:
      return "price outside bands";
    case wire::RejectReason::TIF_NOT_VALID_IN_PHASE:
      return "TIF not valid in this phase";
    case wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID:
      return "duplicate client order id";
    case wire::RejectReason::UNKNOWN_ORDER:
      return "unknown order";
    case wire::RejectReason::TOO_LATE_TO_CANCEL:
      return "too late to cancel";
    case wire::RejectReason::EXCHANGE_BUSY:
      return "exchange busy";
    case wire::RejectReason::INSUFFICIENT_BUYING_POWER:
      return "insufficient buying power";
    case wire::RejectReason::INSUFFICIENT_SHARES:
      return "insufficient shares";
    case wire::RejectReason::ORDER_TOO_LARGE:
      return "order too large";
    case wire::RejectReason::RATE_LIMIT_EXCEEDED:
      return "rate limit exceeded";
    case wire::RejectReason::PROTOCOL_VERSION_MISMATCH:
      return "protocol version mismatch";
    case wire::RejectReason::TOO_MANY_OPEN_ORDERS:
      return "too many open orders";
    case wire::RejectReason::REQUEST_PENDING:
      return "request pending";
  }
  return "unknown reason";
}

std::string_view reason_code(wire::RejectReason reason) noexcept {
  switch (reason) {
    case wire::RejectReason::NONE:
      return "";
    case wire::RejectReason::UNKNOWN_SYMBOL:
      return "unknown_symbol";
    case wire::RejectReason::MARKET_CLOSED:
      return "market_closed";
    case wire::RejectReason::SYMBOL_HALTED:
      return "symbol_halted";
    case wire::RejectReason::INVALID_PRICE_INCREMENT:
      return "invalid_price_increment";
    case wire::RejectReason::INVALID_QUANTITY:
      return "invalid_quantity";
    case wire::RejectReason::PRICE_OUTSIDE_BANDS:
      return "price_outside_bands";
    case wire::RejectReason::TIF_NOT_VALID_IN_PHASE:
      return "tif_not_valid_in_phase";
    case wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID:
      return "duplicate_client_order_id";
    case wire::RejectReason::UNKNOWN_ORDER:
      return "unknown_order";
    case wire::RejectReason::TOO_LATE_TO_CANCEL:
      return "too_late_to_cancel";
    case wire::RejectReason::EXCHANGE_BUSY:
      return "exchange_busy";
    case wire::RejectReason::INSUFFICIENT_BUYING_POWER:
      return "insufficient_buying_power";
    case wire::RejectReason::INSUFFICIENT_SHARES:
      return "insufficient_shares";
    case wire::RejectReason::ORDER_TOO_LARGE:
      return "order_too_large";
    case wire::RejectReason::RATE_LIMIT_EXCEEDED:
      return "rate_limit_exceeded";
    case wire::RejectReason::PROTOCOL_VERSION_MISMATCH:
      return "protocol_version_mismatch";
    case wire::RejectReason::TOO_MANY_OPEN_ORDERS:
      return "too_many_open_orders";
    case wire::RejectReason::REQUEST_PENDING:
      return "request_pending";
  }
  return "unknown_reason";
}

}  // namespace dse::gateway
