#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/web.hpp"

// The HTTP API's reading of a request (§ Web API): the path, the query, the cookies, the
// `Authorization` header and the body are whatever a client sends. Every request is answered
// once at most, with a status and a JSON body, and nothing is asked of the data service on
// behalf of a credential that was made up.

namespace {

using dse::gateway::ApiRequest;
using dse::gateway::ApiResponse;

/// The data service, which says nothing: what is asked of it is counted.
struct Silent : dse::gateway::fix::Asker {
  std::uint64_t ask(dse::wire::ServiceRequest /*request*/) override { return ++asked; }
  std::uint64_t asked = 0;
};

/// The next line of `text`, which it is taken from.
std::string line(std::string_view& text) {
  const auto end = text.find('\n');
  const std::string taken{text.substr(0, end)};
  text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
  return taken;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  std::string_view text(reinterpret_cast<const char*>(data), size);
  Silent desk;
  dse::gateway::api::WebApi api({.session_secret = "FAKE-session-secret-of-the-fuzzer-0123456789",
                                 .allowed_origins = {"https://exchange.example.com"},
                                 .trusted_proxies = {"10.0.0.2"}},
                                desk);
  // A request a line a member, and the body what is left.
  ApiRequest request;
  request.method = line(text);
  request.path = line(text);
  request.query = line(text);
  request.cookie = line(text);
  request.authorization = line(text);
  request.origin = line(text);
  request.content_type = line(text);
  request.forwarded_for = line(text);
  request.address = line(text);
  // A name to look for in the query and the cookies, and then the body.
  const std::string member = line(text);
  request.body = text;

  int answers = 0;
  api.handle(
      request,
      [&](const ApiResponse& response) {
        ++answers;
        if (response.status.size() < 3 || response.body.empty() || response.body.front() != '{') {
          std::abort();
        }
      },
      1'800'000'000'000'000'000);
  if (answers > 1) {
    std::abort();
  }
  // The data service is silent: whatever waits is answered `busy`, once.
  api.tick(1'800'000'010'000'000'000);
  if (answers > 1 || api.waiting() != 0) {
    std::abort();
  }
  // And the pieces by themselves.
  (void)dse::gateway::api::query_value(request.query, member);
  (void)dse::gateway::api::cookie(request.cookie, member);
  (void)dse::gateway::api::verify_session(request.cookie, request.origin);
  (void)dse::gateway::api::read_time(request.query);
  return 0;
}
