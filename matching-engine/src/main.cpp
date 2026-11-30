#include "dse/common/service.hpp"

int main(int argc, char** argv) {
  return dse::run_service(dse::Component::matching_engine, argc, argv);
}
