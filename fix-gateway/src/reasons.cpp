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

}  // namespace dse::gateway
