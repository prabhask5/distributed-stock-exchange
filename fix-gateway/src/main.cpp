#include "dse/common/service.hpp"
#include "dse/gateway/process.hpp"

int main(int argc, char** argv) {
  return dse::run_service(dse::Component::fix_gateway, argc, argv, dse::gateway::start_gateway);
}
