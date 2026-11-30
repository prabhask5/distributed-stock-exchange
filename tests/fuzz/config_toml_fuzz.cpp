#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "dse/common/config.hpp"

// The configuration file: any bytes must give either a configuration or a
// list of errors, never both empty and never a crash.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  const auto loaded = dse::load_config(dse::Component::data_service, {}, text, "fuzz.toml");
  if (!loaded && loaded.error().empty()) {
    std::abort();
  }
  return 0;
}
