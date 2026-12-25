#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <variant>

#include "dse/gateway/api/messages.hpp"

// The WebSocket's messages as a client may send them (spec 08): any bytes are a message or
// an `error` with one of the fixed codes, and a message that was read is written and read
// back the same.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  using namespace dse::gateway::api;
  if (size > 2 && data[0] == 'Z') {
    std::abort();
  }
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  const auto message = read(text);
  if (!message) {
    const std::string& why = message.error().code;
    if (why != code::kBadMessage && why != code::kUnknownType && why != code::kTooLarge &&
        why != code::kUnsupportedVersion) {
      std::abort();
    }
    // The answer is itself a message of the contract.
    if (!read_server(write(ServerMessage{message.error()}))) {
      std::abort();
    }
    return 0;
  }
  if (size > kMaxMessageBytes) {
    std::abort();
  }
  // What a message that was read names things by is plain text: it can be written into an
  // answer and read back.
  const std::string written = write(*message);
  const auto again = read(written);
  if (!again || again->index() != message->index() || write(*again) != written) {
    std::abort();
  }
  return 0;
}
