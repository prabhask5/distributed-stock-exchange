#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/api/firms.hpp"
#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/api/world.hpp"
#include "dse/gateway/fetch.hpp"
#include "dse/gateway/fix_server.hpp"
#include "dse/gateway/http.hpp"
#include "dse/wire/rpc.hpp"

/// The accounts of the web API (§ Web API, "Accounts and authentication"):
/// who a request is from, and the endpoints that make and end that.
namespace dse::gateway::api {

/// What a sign-in with GitHub keeps in the browser between the redirect to
/// GitHub and the callback: the `state` and the PKCE verifier, signed.
inline constexpr std::string_view kOauthCookie = "dse_oauth";
/// The guest session a browser had when it signed in to a GitHub account
/// that existed already, until it is said what becomes of the guest
/// (`POST /api/v1/auth/merge`).
inline constexpr std::string_view kGuestCookie = "dse_guest";
/// The body of `POST /api/v1/auth/guest`, which may be empty.
struct GuestRequest {
  /// The token Turnstile's widget gave the page, where the exchange asks for one.
  std::optional<std::string> turnstile;
};

/// The body of `POST /api/v1/auth/merge`.
struct MergeRequest {
  /// `guest`: the GitHub account takes over what the guest has, in place of
  /// its own. `github`: the guest is closed and nothing of it kept. `both`:
  /// the GitHub account has what both had.
  std::string keep;
};

/// The session cookie's name.
inline constexpr std::string_view kSessionCookie = "dse_session";
/// How long a session cookie is kept by a browser that is not seen again.
inline constexpr std::int64_t kSessionSeconds = 90LL * 24 * 60 * 60;

/// A new secret for a session: `dse_` and 43 characters from 32 random bytes.
/// It is what the data service keeps the hash of (an API token, § Data service).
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
  /// Of a GitHub account: the user's picture at GitHub.
  std::optional<std::string> avatar;
};

/// The body of `POST /api/v1/auth/guest` and `GET /api/v1/account`.
struct AccountView {
  int v = kVersion;
  Identity account;
  std::string cash;
  std::vector<Position> positions;
  /// What an order of the account does about meeting the account's own
  /// when it does not say (§ Market rules): never `account`.
  SelfTrade self_trade = SelfTrade::cancel_newest;
  /// The exchange is this account's: it may let a headline out (§ News).
  std::optional<bool> owner;
};

/// The body of `PATCH /api/v1/account/settings`.
struct AccountSettings {
  /// One of the four modes; `account` is not a setting.
  SelfTrade self_trade = SelfTrade::cancel_newest;
};

/// Cancels every open order of an account, wherever it is held, before
/// something is done to the account that its orders must not outlive (a
/// reset, § Data service). The gateway's `Sessions` does it; a test stands in.
class OrderSweep {
 public:
  OrderSweep() = default;
  OrderSweep(const OrderSweep&) = delete;
  OrderSweep& operator=(const OrderSweep&) = delete;
  OrderSweep(OrderSweep&&) = delete;
  OrderSweep& operator=(OrderSweep&&) = delete;
  virtual ~OrderSweep() = default;

  /// `done` is called once, later or from within: true when the engines
  /// said the orders are cancelled, false when they could not be asked.
  virtual void cancel_all(std::uint64_t account_id, std::function<void(bool)> done) = 0;
};

/// A FIX credential or an API token of the account, without its secret.
struct CredentialRow {
  /// What it is revoked by.
  std::string id;
  /// A FIX credential's SenderCompID; of a token, its first characters.
  std::string name;
  /// What its owner called it.
  std::string label;
  /// Of a token: `read` or `trade`.
  std::optional<std::string> scope;
  /// Of a FIX credential: whether its orders are cancelled when its session ends.
  std::optional<bool> cancel_on_disconnect;
  std::string created;
  /// Left out for one that was never used.
  std::optional<std::string> last_used;
};

/// The body of `GET /api/v1/credentials/fix` and `GET /api/v1/credentials/tokens`:
/// those of the account that are not revoked, oldest first.
struct Credentials {
  int v = kVersion;
  std::vector<CredentialRow> credentials;
};

/// The body a `POST` to either answers with: the credential and its secret
/// (a FIX password, or the token itself), which is shown this once and kept
/// nowhere.
struct NewCredential {
  int v = kVersion;
  CredentialRow credential;
  std::string secret;
};

/// What a `POST` to either may say of the credential to make.
struct CredentialRequest {
  /// At most 64 printable characters.
  std::optional<std::string> label;
  /// For a token: `read` or `trade` (`trade` when left out).
  std::optional<std::string> scope;
  /// For a FIX credential (true when left out).
  std::optional<bool> cancel_on_disconnect;
};

struct WebOptions {
  /// What session cookies are signed with: the same on every gateway of an
  /// exchange, or a session made on one is not known to the next.
  std::string session_secret;
  /// The origins a browser's state-changing request may come from
  /// (`https://exchange.example.com`).
  std::vector<std::string> allowed_origins;
  /// The GitHub OAuth app people sign in with; no sign-in without a client id.
  std::string github_client_id;
  std::string github_client_secret;
  /// Where GitHub's sign-in pages and its API are.
  std::string github_url = "https://github.com";
  std::string github_api_url = "https://api.github.com";
  /// Cloudflare Turnstile's secret key: with one, a guest is made only for
  /// a visitor whose token Turnstile says is good. Needs a `Fetch`.
  std::string turnstile_secret;
  std::string turnstile_url = "https://challenges.cloudflare.com";
  /// The GitHub login of whose exchange it is; empty for nobody's.
  std::string owner;
  /// Proxies that are believed about where a request comes from (`SourceAddress`).
  std::vector<std::string> trusted_proxies;
  /// Guests one address, and its network, may make in an hour (`limit_key`, `network_key`).
  std::uint32_t guests_per_address = 5;
  std::uint32_t guests_per_network = 50;
  /// Everybody together.
  std::uint32_t guests_in_all = 1000;
  /// Requests one address may send in a second, and twice as many at once (§ Security).
  std::uint32_t requests_per_second = 20;
  /// A question to the data service that has no answer after this long is
  /// answered `503`.
  std::int64_t patience = 5'000'000'000;
};

/// Single-threaded, like `Sessions`: driven by its calls on the gateway's
/// one thread, with `now` in Unix nanoseconds.
class WebApi {
 public:
  /// `fetch` is how GitHub is asked (§ Web API); its answers must come on the
  /// thread of the other calls. Without one there is no GitHub sign-in.
  /// `sweep` cancels an account's orders before a reset; without one a reset
  /// leaves them (a test of something else).
  WebApi(WebOptions options, fix::Asker& asker, Fetch* fetch = nullptr,
         OrderSweep* sweep = nullptr);
  WebApi(const WebApi&) = delete;
  WebApi& operator=(const WebApi&) = delete;
  WebApi(WebApi&&) = delete;
  WebApi& operator=(WebApi&&) = delete;
  ~WebApi();

  /// Where `/firms/results` is answered from; it must outlive this. Without one nobody has traded
  /// with a firm.
  void shows(const FirmBook& firms) noexcept;
  /// And of the world; `tell` lets a headline of the owner's out.
  void shows(const World& world, std::function<void(const wire::Headline&)> tell);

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
[[nodiscard]] std::string write(const Credentials& body);
[[nodiscard]] std::string write(const NewCredential& body);

}  // namespace dse::gateway::api
