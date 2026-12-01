#include <array>

#include "dse/common/service.hpp"
#include "dse/data/service.hpp"

int main(int argc, char** argv) {
  static constexpr std::array<dse::ServiceCommand, 1> commands{
      dse::ServiceCommand{.name = "rebuild", .run = dse::data::rebuild_command}};
  return dse::run_service(dse::Component::data_service, argc, argv, dse::data::start_data_service,
                          commands);
}
