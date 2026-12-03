#include "dse/gateway/api/messages.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dse::gateway::api {
namespace detail {

/// What is read of any message before it is known which it is. Not in the unnamed
/// namespace: glaze reflects on types that have linkage.
struct Head {
  std::optional<std::string> type;
  std::optional<std::string> id;
};

}  // namespace detail
namespace {

using detail::Head;

/// Unknown members are passed over; a member that is not optional must be there. The text
/// is not said to end with a NUL: glaze 9 otherwise reads on past the end of a buffer that
/// does not (found by the `api_message` and `api_stream` fuzz targets).
constexpr glz::opts kRead{
    .null_terminated = false, .error_on_unknown_keys = false, .error_on_missing_keys = true};

constexpr glz::opts kHead{.null_terminated = false, .error_on_unknown_keys = false};

[[nodiscard]] Error error_of(std::string_view code, std::string text) {
  return Error{
      .v = kVersion, .id = std::nullopt, .code = std::string{code}, .text = std::move(text)};
}

/// Whether the bytes are UTF-8 (RFC 3629): no overlong forms, no surrogates, nothing
/// beyond U+10FFFF, nothing cut short.
[[nodiscard]] bool is_utf8(std::string_view text) {
  std::size_t i = 0;
  const auto continuation = [&](std::size_t at) {
    return at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0U) == 0x80U;
  };
  while (i < text.size()) {
    const auto lead = static_cast<unsigned char>(text[i]);
    if (lead < 0x80U) {
      ++i;
    } else if (lead >= 0xC2U && lead <= 0xDFU) {
      if (!continuation(i + 1)) {
        return false;
      }
      i += 2;
    } else if (lead >= 0xE0U && lead <= 0xEFU) {
      const auto second = i + 1 < text.size() ? static_cast<unsigned char>(text[i + 1]) : 0U;
      if (!continuation(i + 1) || !continuation(i + 2) || (lead == 0xE0U && second < 0xA0U) ||
          (lead == 0xEDU && second > 0x9FU)) {
        return false;
      }
      i += 3;
    } else if (lead >= 0xF0U && lead <= 0xF4U) {
      const auto second = i + 1 < text.size() ? static_cast<unsigned char>(text[i + 1]) : 0U;
      if (!continuation(i + 1) || !continuation(i + 2) || !continuation(i + 3) ||
          (lead == 0xF0U && second < 0x90U) || (lead == 0xF4U && second > 0x8FU)) {
        return false;
      }
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

/// Whether a text a client named something by has no control character in it. Such texts
/// come back in answers, and glaze 9 writes a NUL in a string as `\0`, which is not JSON.
[[nodiscard]] bool is_plain(std::string_view text) {
  return std::ranges::none_of(text, [](char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte < 0x20U || byte == 0x7FU;
  });
}
[[nodiscard]] bool is_plain(const std::optional<std::string>& text) {
  return !text || is_plain(std::string_view{*text});
}
[[nodiscard]] bool is_plain(const std::vector<std::string>& texts) {
  return std::ranges::all_of(
      texts, [](const std::string& text) { return is_plain(std::string_view{text}); });
}

/// Whether every text of the message is plain.
[[nodiscard]] bool is_plain(const Subscribe& body) { return is_plain(body.channels); }
[[nodiscard]] bool is_plain(const Unsubscribe& body) { return is_plain(body.channels); }
[[nodiscard]] bool is_plain(const OrderNew& body) {
  return is_plain(body.client_id) && is_plain(std::string_view{body.symbol}) &&
         is_plain(body.price) && is_plain(body.stop_price) && is_plain(body.expire_time);
}
[[nodiscard]] bool is_plain(const OrderCancel& body) {
  return is_plain(body.order_id) && is_plain(body.client_id);
}
[[nodiscard]] bool is_plain(const OrderReplace& body) {
  return is_plain(body.order_id) && is_plain(body.client_id) && is_plain(body.new_client_id) &&
         is_plain(body.price) && is_plain(body.stop_price);
}
[[nodiscard]] bool is_plain(const OrderMassCancel& body) { return is_plain(body.symbol); }
[[nodiscard]] bool is_plain(const Ping& /*body*/) { return true; }

}  // namespace

std::expected<ClientMessage, Error> read(std::string_view json) {
  if (json.size() > kMaxMessageBytes) {
    return std::unexpected(error_of(code::kTooLarge, "a message may be 16384 bytes"));
  }
  // What a client wrote comes back to it in answers (a request's id, a channel's name, an
  // order's): none of it is taken unless it is text. And no answer quotes what could not be
  // read, which may be anything.
  if (!is_utf8(json)) {
    return std::unexpected(error_of(code::kBadMessage, "the message is not UTF-8"));
  }
  // The type first, by itself: glaze would otherwise guess a message without one from the
  // members it has, and call what is not JSON at all a type it does not know.
  Head head;
  if (const glz::error_ctx failed = glz::read<kHead>(head, json); failed) {
    return std::unexpected(error_of(code::kBadMessage, "the message is not a JSON object"));
  }
  // An id with a control character in it is not said back.
  if (!is_plain(head.id)) {
    return std::unexpected(
        error_of(code::kBadMessage, "an id, a name or a channel has a control character in it"));
  }
  if (!head.type || std::ranges::find(glz::meta<ClientMessage>::ids, *head.type) ==
                        glz::meta<ClientMessage>::ids.end()) {
    Error refused = error_of(code::kUnknownType, "there is no such type of message");
    refused.id = std::move(head.id);
    return std::unexpected(std::move(refused));
  }
  ClientMessage message;
  if (const glz::error_ctx failed = glz::read<kRead>(message, json); failed) {
    Error refused =
        error_of(code::kBadMessage, "a member of the message is missing or is not what it must be");
    refused.id = std::move(head.id);
    return std::unexpected(std::move(refused));
  }
  if (!std::visit([](const auto& body) { return is_plain(body); }, message)) {
    Error refused =
        error_of(code::kBadMessage, "an id, a name or a channel has a control character in it");
    refused.id = std::move(head.id);
    return std::unexpected(std::move(refused));
  }
  const int version = std::visit([](const auto& body) { return body.v; }, message);
  if (version != kVersion) {
    Error refused = error_of(code::kUnsupportedVersion, "this is version 1 of the API");
    refused.id = std::visit([](const auto& body) { return body.id; }, message);
    return std::unexpected(std::move(refused));
  }
  return message;
}

std::string write(const ServerMessage& message) {
  return glz::write_json(message).value_or(std::string{});
}

std::string write(const ClientMessage& message) {
  return glz::write_json(message).value_or(std::string{});
}

std::expected<ServerMessage, std::string> read_server(std::string_view json) {
  ServerMessage message;
  if (const glz::error_ctx failed = glz::read<kRead>(message, json); failed) {
    return std::unexpected(glz::format_error(failed, json));
  }
  return message;
}

}  // namespace dse::gateway::api
