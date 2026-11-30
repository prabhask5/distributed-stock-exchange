#include "dse/common/service.hpp"

int main(int argc, char** argv) {
  return dse::run_service(dse::Component::data_service, argc, argv);
}
