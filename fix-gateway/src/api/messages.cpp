#include "dse/gateway/api/messages.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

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

/// Unknown members are passed over; a member that is not optional must be there.
constexpr glz::opts kRead{.error_on_unknown_keys = false, .error_on_missing_keys = true};

constexpr glz::opts kHead{.error_on_unknown_keys = false};

[[nodiscard]] Error error_of(std::string_view code, std::string text) {
  return Error{
      .v = kVersion, .id = std::nullopt, .code = std::string{code}, .text = std::move(text)};
}

}  // namespace

std::expected<ClientMessage, Error> read(std::string_view json) {
  if (json.size() > kMaxMessageBytes) {
    return std::unexpected(error_of(code::kTooLarge, "a message may be 16384 bytes"));
  }
  // The type first, by itself: glaze would otherwise guess a message without one from the
  // members it has, and call what is not JSON at all a type it does not know.
  Head head;
  if (const glz::error_ctx failed = glz::read<kHead>(head, json); failed) {
    return std::unexpected(error_of(code::kBadMessage, glz::format_error(failed, json)));
  }
  if (!head.type || std::ranges::find(glz::meta<ClientMessage>::ids, *head.type) ==
                        glz::meta<ClientMessage>::ids.end()) {
    Error refused = error_of(code::kUnknownType, "there is no such type of message");
    refused.id = std::move(head.id);
    return std::unexpected(std::move(refused));
  }
  ClientMessage message;
  if (const glz::error_ctx failed = glz::read<kRead>(message, json); failed) {
    Error refused = error_of(code::kBadMessage, glz::format_error(failed, json));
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
