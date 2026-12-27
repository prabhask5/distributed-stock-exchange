#include <quickfix/DataDictionary.h>
#include <quickfix/Exceptions.h>
#include <quickfix/Message.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <string>

#include "dse/gateway/fix_market_data.hpp"
#include "dse/gateway/fix_messages.hpp"

// What a FIX client sends, as the gateway takes it (§ Gateway): QuickFIX's
// parser with our dictionary, and then our reading of the requests. Any
// bytes are either refused by QuickFIX with one of its exceptions or read
// into a request that is whole or has a fault; a request without a fault
// is one the exchange can be given.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

namespace fix = dse::gateway::fix;

void require(bool holds) {
  if (!holds) {
    std::abort();
  }
}

void read(const FIX::Message& message) {
  const std::string& type = message.getHeader().getField(FIX::FIELD::MsgType);
  if (type == "D") {
    const fix::NewOrder order = fix::new_order(message);
    if (!order.fault) {
      require(!order.client_id.empty() && order.client_id.size() <= fix::kMaxClientIdLength);
      require(order.order.quantity() > 0 && order.order.price() >= 0 &&
              order.order.stop_price() >= 0);
    }
  } else if (type == "F") {
    const fix::Cancel cancel = fix::cancel(message);
    require(cancel.fault || (!cancel.client_id.empty() && !cancel.original_client_id.empty()));
  } else if (type == "G") {
    const fix::Replace replace = fix::replace(message);
    require(replace.fault || replace.replace.quantity() > 0);
  } else if (type == "q") {
    const fix::MassCancel cancel = fix::mass_cancel(message);
    require(cancel.fault || !cancel.client_id.empty());
  } else if (type == "V") {
    const fix::MarketDataRequest request = fix::market_data_request(message);
    require(request.request_id.size() <= fix::kMaxClientIdLength);
    require(request.depth >= 1 && request.depth <= fix::kMaxDepth);
    require(request.symbols.size() <= fix::kMaxSymbols);
    require(request.reject != 0 || request.kind == '2' ||
            (request.entries != 0 && !request.symbols.empty()));
  } else if (type == "AF") {
    const fix::MassStatus request = fix::mass_status(message);
    require(request.request_id.size() <= fix::kMaxClientIdLength);
  } else if (type == "x") {
    const fix::SecurityListRequest request = fix::security_list_request(message);
    require(!request.request_id.empty());
  }
  // The answer to a message that could not be acted on names it.
  FIX::Message reject;
  fix::business_reject(message, 0, "id", "text", reject);
  require(!reject.toString().empty());
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  static const FIX::DataDictionary dictionary = [] {
    std::istringstream text{std::string{fix::dictionary_xml()}};
    return FIX::DataDictionary{text};
  }();
  const std::string received(reinterpret_cast<const char*>(data), size);
  try {
    const FIX::Message message{received, dictionary, true};
    dictionary.validate(message);
    read(message);
  } catch (const FIX::Exception&) {  // NOLINT(bugprone-empty-catch): a refusal is an answer
  }
  return 0;
}
