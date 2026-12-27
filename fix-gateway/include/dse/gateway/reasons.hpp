#pragma once

#include <string_view>

#include "dse/wire/common.hpp"

/// Why an order or a request was refused, in the words a client is given
/// (§ Market rules): the same in FIX tag 58 and in the web API, and never changed,
/// since clients match on them.
namespace dse::gateway {

/// The fixed text of a reason; `unknown reason` for a number this build has no name for.
[[nodiscard]] std::string_view reason_text(wire::RejectReason reason) noexcept;
/// The reason as a code for programs (`insufficient_buying_power`): what the
/// web API's `exec` and `error` carry beside the text. As fixed as the text.
[[nodiscard]] std::string_view reason_code(wire::RejectReason reason) noexcept;

}  // namespace dse::gateway
