#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "dse/wire/common.hpp"
#include "dse/wire/exec.hpp"
#include "dse/wire/orders.hpp"

namespace FIX {
class Message;
}  // namespace FIX

/// FIX 4.4 application messages to and from the exchange's own (§ Gateway).
/// FIX exists only here, at the gateway's edge: what a session asks becomes
/// the same requests a web connection makes, and what it is told is made
/// from the same execution reports.
///
/// The messages are QuickFIX's, checked against the dictionary
/// (`dictionary_xml`) before they come here; QuickFIX's exceptions do not
/// leave these functions.
namespace dse::gateway::fix {

/// The dictionary the gateway speaks: `fix-gateway/spec/FIX44.xml`, as text.
[[nodiscard]] std::string_view dictionary_xml() noexcept;

/// Self-trade prevention of one order: `N` cancel newest, `O` cancel oldest,
/// `B` cancel both, `D` decrement and cancel.
inline constexpr int kSelfTradePreventionTag = 7928;
/// The longest `ClOrdID` taken.
inline constexpr std::size_t kMaxClientIdLength = 32;

/// What is wrong with a request that the dictionary let through.
struct Fault {
  enum class Kind : std::uint8_t {
    none,
    /// Refused with `reason`: a rejected execution report, a cancel reject or
    /// a rejected mass cancel, as the request calls for.
    refused,
    /// A field that the request needs, given what else it says, is not
    /// there (`tag`): a business reject.
    missing_field,
    /// The value of `tag` cannot be read: a session-level reject.
    bad_field,
  };
  Kind kind = Kind::none;
  wire::RejectReason reason = wire::RejectReason::NONE;
  int tag = 0;

  [[nodiscard]] explicit operator bool() const noexcept { return kind != Kind::none; }
};

/// The requests, as far as they could be read: with a fault, what was read
/// before it is there to answer with. The numbers a session gives its orders
/// (`client_order_id`) are not set: the FIX session numbers its `ClOrdID`s.
struct NewOrder {
  std::string client_id;
  wire::OrderNew order;
  /// `Side` is 5 (sell short) or `CashMargin` 2 (margin): it may borrow (§ Gateway, "Borrowing").
  bool borrow = false;
  Fault fault;
};
struct Cancel {
  std::string client_id;
  std::string original_client_id;
  /// `cancel.order_id` is `37` when it is the exchange's number of an order; 0 otherwise.
  wire::OrderCancel cancel;
  Fault fault;
};
struct Replace {
  std::string client_id;
  std::string original_client_id;
  wire::OrderReplace replace;
  Fault fault;
};
struct MassCancel {
  std::string client_id;
  wire::OrderMassCancel cancel;
  Fault fault;
};

[[nodiscard]] NewOrder new_order(const FIX::Message& message);
[[nodiscard]] Cancel cancel(const FIX::Message& message);
[[nodiscard]] Replace replace(const FIX::Message& message);
[[nodiscard]] MassCancel mass_cancel(const FIX::Message& message);

/// A mass status request (`AF`): every open order of the account, or those of one symbol.
struct MassStatus {
  std::string request_id;
  /// Empty for every symbol.
  std::string symbol;
};
[[nodiscard]] MassStatus mass_status(const FIX::Message& message);

/// What an execution report does not say and the FIX session knows.
struct ReportText {
  /// `ClOrdID`: of the order, or of the request the report answers.
  std::string_view client_id;
  /// `OrigClOrdID`; none when empty.
  std::string_view original_client_id;
  /// `Symbol` as the client wrote it, for a report that has none.
  std::string_view symbol;
  /// Numbers the reports the gateway makes itself, for their `ExecID`.
  std::uint64_t local_id = 0;
  /// `TransactTime` of a report that has none: Unix nanoseconds.
  std::int64_t now = 0;
  /// The request refused was a replacement (`CxlRejResponseTo`).
  bool replacement = false;
  /// The report answers a mass status request of this id: it says how the
  /// order stands (`150=I`), whatever last happened to it.
  std::string_view status_request;
  /// How many reports answer the request, and whether this is the last.
  std::uint32_t status_reports = 0;
  bool last_status = false;
};

enum class Encoded : std::uint8_t {
  execution_report,
  cancel_reject,
  mass_cancel_report,
  /// The report is of a kind this build has no message for.
  nothing,
};

/// Makes `out` the FIX message of `report`; the session header is not set.
Encoded encode(const wire::ExecutionReport& report, const ReportText& text, FIX::Message& out);

/// A business reject (`j`) of `refused`. `reason` is `BusinessRejectReason`.
void business_reject(const FIX::Message& refused, int reason, std::string_view reference_id,
                     std::string_view text, FIX::Message& out);

/// A price in ten-thousandths of a dollar as FIX gives it: at least two
/// decimals, at most four (`99.00`, `99.125`).
[[nodiscard]] std::string price_text(std::int64_t price);
/// Unix nanoseconds as a FIX `UTCTimestamp` with microseconds.
[[nodiscard]] std::string time_text(std::int64_t unix_nanoseconds);

}  // namespace dse::gateway::fix
