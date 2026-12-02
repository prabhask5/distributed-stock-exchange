#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/fix_server.hpp"
#include "dse/gateway/http.hpp"
#include "dse/wire/rpc.hpp"

/// The accounts of the web API (spec 08, "Accounts and authentication"):
/// who a request is from, and the endpoints that make and end that.
namespace dse::gateway::api {

/// The session cookie's name.
inline constexpr std::string_view kSessionCookie = "dse_session";
/// How long a session cookie is kept by a browser that is not seen again.
inline constexpr std::int64_t kSessionSeconds = 90LL * 24 * 60 * 60;

/// A new secret for a session: `dse_` and 43 characters from 32 random bytes.
/// It is what the data service keeps the hash of (an API token, spec 06).
[[nodiscard]] std::string new_session_token();
/// The cookie's value: the token, a dot, and its HMAC-SHA256 under the
/// gateways' secret, so that a made-up cookie is turned away without the
/// data service being asked.
[[nodiscard]] std::string sign_session(std::string_view token, std::string_view secret);
/// The token of a cookie value that this secret signed.
[[nodiscard]] std::optional<std::string> verify_session(std::string_view cookie_value,
                                                        std::string_view secret);
/// The value of the cookie `name` in a `Cookie` header.
[[nodiscard]] std::optional<std::string_view> cookie(std::string_view header,
                                                     std::string_view name);

/// Who a request is from, as the data service knows the account.
struct Identity {
  std::string id;
  std::string name;
  /// `guest`, `github` or `bot`.
  std::string kind;
};

/// The body of `POST /api/v1/auth/guest` and `GET /api/v1/account`.
struct AccountView {
  int v = kVersion;
  Identity account;
  std::string cash;
  std::vector<Position> positions;
};

struct WebOptions {
  /// What session cookies are signed with: the same on every gateway of an
  /// exchange, or a session made on one is not known to the next.
  std::string session_secret;
  /// The origins a browser's state-changing request may come from
  /// (`https://exchange.example.com`).
  std::vector<std::string> allowed_origins;
  /// Proxies whose `X-Forwarded-For` is believed, as addresses.
  std::vector<std::string> trusted_proxies;
  /// Guests one address, and one /24, may make in an hour (spec 13).
  std::uint32_t guests_per_address = 5;
  std::uint32_t guests_per_network = 50;
  /// A question to the data service that has no answer after this long is
  /// answered `503`.
  std::int64_t patience = 5'000'000'000;
};

/// Single-threaded, like `Sessions`: driven by its calls on the gateway's
/// one thread, with `now` in Unix nanoseconds.
class WebApi {
 public:
  WebApi(WebOptions options, fix::Asker& asker);
  WebApi(const WebApi&) = delete;
  WebApi& operator=(const WebApi&) = delete;
  WebApi(WebApi&&) = delete;
  WebApi& operator=(WebApi&&) = delete;
  ~WebApi();

  /// A request to the API. It is answered through `respond`, now or when the
  /// data service has answered.
  void handle(const ApiRequest& request, const ApiRespond& respond, std::int64_t now);
  /// An answer of the data service. False when it is to no question of this.
  bool on_reply(const wire::ServiceReply& reply, std::int64_t now);
  /// Time has passed: questions without an answer are given up.
  void tick(std::int64_t now);

  /// Requests waiting for the data service.
  [[nodiscard]] std::size_t waiting() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

[[nodiscard]] std::string write(const AccountView& body);

}  // namespace dse::gateway::api
