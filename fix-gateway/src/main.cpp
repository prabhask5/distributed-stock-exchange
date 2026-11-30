#include "dse/common/service.hpp"

int main(int argc, char** argv) {
  return dse::run_service(dse::Component::fix_gateway, argc, argv);
}
