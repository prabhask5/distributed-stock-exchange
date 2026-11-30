#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "dse/common/health.hpp"
#include "dse/common/http.hpp"

// The health listener's request parser and routing: any bytes must produce a
// well-formed response and a parsed request must satisfy its invariants.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string_view received(reinterpret_cast<const char*>(data), size);
  const dse::HttpRequest request = dse::parse_http_request(received);
  if (request.status == dse::HttpParseStatus::complete &&
      (request.method.empty() || !request.path.starts_with('/'))) {
    std::abort();
  }

  static const dse::HealthState health;
  static const dse::MetricsRegistry metrics;
  const auto response = dse::parse_http_response(health_http_response(request, health, metrics));
  if (!response || response->status < 200 || response->status > 599) {
    std::abort();
  }
  return 0;
}
