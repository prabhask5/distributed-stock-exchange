#include <array>
#include <string>

#include "dse/common/service.hpp"
#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/process.hpp"

namespace {

/// `dse-fix-gateway api-schema`: the JSON Schema of the public API's messages, which
/// `scripts/gen.sh` makes the TypeScript types and `docs/websocket-api.md` from.
int api_schema(const dse::Config& /*config*/, std::string& output, std::string& /*error*/) {
  output = dse::gateway::api::schema() + "\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  static constexpr std::array<dse::ServiceCommand, 1> commands{
      dse::ServiceCommand{.name = "api-schema", .run = api_schema}};
  return dse::run_service(dse::Component::fix_gateway, argc, argv, dse::gateway::start_gateway,
                          commands);
}
