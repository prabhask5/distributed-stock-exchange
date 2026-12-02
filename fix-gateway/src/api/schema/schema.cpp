#include <glaze/json/schema.hpp>

#include <string>

#include "dse/gateway/api/messages.hpp"

// By itself, in a directory of its own, because of what clang's analyzer says of glaze's
// schema.hpp when it is instantiated for a tagged variant (see the .clang-tidy beside this).

namespace dse::gateway::api {

std::string schema() {
  std::string document = R"({"client":)";
  document += glz::write_json_schema<ClientMessage>().value_or("{}");
  document += R"(,"server":)";
  document += glz::write_json_schema<ServerMessage>().value_or("{}");
  document += "}";
  return document;
}

}  // namespace dse::gateway::api
