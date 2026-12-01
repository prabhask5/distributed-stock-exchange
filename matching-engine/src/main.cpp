#include "dse/common/service.hpp"
#include "dse/engine/process.hpp"

int main(int argc, char** argv) {
  return dse::run_service(dse::Component::matching_engine, argc, argv, dse::engine::start_engine);
}
