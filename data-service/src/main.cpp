#include "dse/common/service.hpp"
#include "dse/data/service.hpp"

int main(int argc, char** argv) {
  return dse::run_service(dse::Component::data_service, argc, argv, dse::data::start_data_service);
}
