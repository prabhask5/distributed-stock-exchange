#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dse/common/health.hpp"
#include "dse/common/net.hpp"

/// The gateway's public HTTP listener (§ Web API): the web terminal's files
/// and the API, on uWebSockets event loops of their own threads. Nothing of
/// uWebSockets leaves `fix-gateway/src/`.
namespace dse::gateway {

/// A request to the API that the listener does not answer by itself.
struct ApiRequest {
  /// Upper case: `GET`, `POST`, …
  std::string method;
  /// Without the query.
  std::string path;
  std::string query;
  /// At most `kMaxBodyBytes`; a longer one never gets here.
  std::string body;
  /// The headers the API reads, each empty when the request has none.
  std::string content_type;
  std::string origin;
  /// The `Host` the request was sent to (`exchange.example.com`, `localhost:8080`).
  std::string host;
  std::string cookie;
  std::string authorization;
  /// `HttpOptions::address_header`, as it was sent.
  std::string forwarded_for;
  /// Where the connection comes from, as text (`203.0.113.7`, `2001:db8::1`).
  std::string address;
};

/// § Web API: whether a browser's request from `origin` is one of the exchange's own pages.
/// With origins named (`DSE_ALLOWED_ORIGINS`), one of them. With none named, the origin of
/// the very address the request was sent to: a page served from `host` itself, whatever
/// the scheme (a proxy that ends TLS passes the `Host` on). Another site's page has another
/// origin, and a request without an `Origin` is no page's.
[[nodiscard]] inline bool origin_allowed(const std::vector<std::string>& allowed,
                                         std::string_view origin, std::string_view host) {
  if (!allowed.empty()) {
    return std::ranges::find(allowed, origin) != allowed.end();
  }
  for (const std::string_view scheme : {"https://", "http://"}) {
    if (origin.starts_with(scheme)) {
      origin.remove_prefix(scheme.size());
      return !host.empty() && std::ranges::equal(origin, host, [](char a, char b) {
        const auto lower = [](char c) {
          return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        };
        return lower(a) == lower(b);
      });
    }
  }
  return false;
}

struct ApiResponse {
  /// `200 OK`, `404 Not Found`, …
  std::string status = "200 OK";
  /// JSON.
  std::string body;
  /// More headers than every answer has: `Set-Cookie`, `Location`, `Retry-After`.
  std::vector<std::pair<std::string, std::string>> headers;
};

/// Answers a request, now or later, from any thread, once. An answer to a
/// client that has gone meanwhile goes nowhere.
using ApiRespond = std::function<void(ApiResponse)>;
/// Called on a thread of the listener for each request to `/api/…` that is
/// not a published document. It must not wait: what takes time is handed
/// on, with `respond`.
using ApiHandler = std::function<void(ApiRequest, ApiRespond)>;

/// A WebSocket connection, for as long as it is open.
using WsId = std::uint64_t;

/// A client has connected to `/api/v1/ws`: what its upgrade request said of who it is.
struct WsOpened {
  WsId id = 0;
  std::string origin;
  std::string host;
  std::string cookie;
  std::string authorization;
  /// `HttpOptions::address_header`, as it was sent.
  std::string forwarded_for;
  std::string address;
};

/// What happens on the WebSocket. Each is called on a thread of the
/// listener and must not wait: what takes time is handed on.
struct WsHandlers {
  std::function<void(WsOpened)> opened;
  /// A text message, whole, of at most `kMaxWsMessageBytes`.
  std::function<void(WsId, std::string)> message;
  /// The connection is gone, by the client's doing or by `close`.
  std::function<void(WsId)> closed;
  /// A client that was sent more than it took, and so was not sent some
  /// messages, has taken what was waiting: it can be told where things are.
  std::function<void(WsId)> caught_up;
};

/// The largest message a WebSocket client may send (§ Security); a larger one closes the
/// connection.
inline constexpr std::size_t kMaxWsMessageBytes = 16'384;
/// What may wait for a WebSocket client that does not read; more is not sent to it.
inline constexpr std::size_t kMaxWsBacklogBytes = 262'144;
/// A WebSocket client that sends nothing for this long is closed (§ Security).
inline constexpr int kWsIdleSeconds = 120;

/// The largest body a request may have (§ Security).
inline constexpr std::size_t kMaxBodyBytes = 65'536;

struct HttpOptions {
  /// Port 0 is any free port (`port()` says which).
  SocketAddress address;
  /// Event loops, each on a thread of its own, all listening on the address.
  unsigned threads = 2;
  /// The built web terminal. Read once, at start, with its precompressed
  /// variants (`<file>.br`, `<file>.gz`); a directory that is not there
  /// means no terminal is served, only the API.
  std::filesystem::path web_dir;
  /// The API's paths that are answered with a document the gateway
  /// publishes (`publish`): what everyone is told the same, such as the
  /// markets and the instruments.
  std::vector<std::string> documents;
  /// The terminal's pages may show Turnstile's widget.
  bool turnstile = false;
  /// The header in which a reverse proxy says who the visitor is, in lower case.
  std::string address_header = "x-forwarded-for";
  /// Who answers the rest of the API; without one it is `404`.
  ApiHandler api;
  /// Who is told of the WebSocket; without `opened` there is none.
  WsHandlers ws;
  /// A WebSocket that says nothing for so long is closed (§ Security: two minutes). uWebSockets
  /// takes 8 s at the least, in steps of 4 s.
  int ws_idle_seconds = kWsIdleSeconds;
};

/// The headers every response has (§ Security), and what else the terminal's pages have.
inline constexpr std::string_view kContentSecurityPolicy =
    "default-src 'self'; script-src 'self'; style-src 'self'; "
    "img-src 'self' data: https://avatars.githubusercontent.com; connect-src 'self'; "
    "base-uri 'none'; form-action 'self'; frame-ancestors 'none'";
/// Cloudflare Turnstile's widget (§ Security) is a script and a frame of Cloudflare's.
inline constexpr std::string_view kTurnstileOrigin = "https://challenges.cloudflare.com";
/// The policy of the terminal's pages: `kContentSecurityPolicy`, or with
/// Turnstile the same with its script and its frame let in.
[[nodiscard]] std::string content_security_policy(bool turnstile);
inline constexpr std::string_view kStrictTransportSecurity = "max-age=31536000; includeSubDomains";

class HttpServer {
 public:
  /// Starts listening. `health` is what `GET /api/v1/status` answers from; it
  /// must outlive the server.
  [[nodiscard]] static std::expected<std::unique_ptr<HttpServer>, std::string> start(
      const HttpOptions& options, const HealthState& health);

  HttpServer(const HttpServer&) = delete;
  HttpServer& operator=(const HttpServer&) = delete;
  HttpServer(HttpServer&&) = delete;
  HttpServer& operator=(HttpServer&&) = delete;
  /// Stops listening, closes every connection, and ends the threads.
  ~HttpServer();

  /// What `GET path` is answered with from now on, as JSON; `path` is one of
  /// the options' `documents`. From any thread. Until the first, the path
  /// is answered `503`.
  void publish(std::string_view path, std::string body);

  /// The WebSocket, from any thread. Each does nothing for a connection that is gone.
  /// Messages to one connection arrive in the order of the calls, and so do
  /// `subscribe`, `send` and `broadcast` as far as that connection sees them.
  void send(WsId connection, std::string text);
  /// Closes the connection, after `text` if there is one.
  void close(WsId connection, std::string text = {});
  void subscribe(WsId connection, std::string topic);
  void unsubscribe(WsId connection, std::string topic);
  /// Sends `text` to every connection subscribed to `topic`. It is written
  /// once and shared by them all (§ Performance).
  void broadcast(std::string topic, std::string text);
  /// Whether an event loop has two broadcasts or more that it has not finished. With
  /// thousands of connections one takes a loop milliseconds; whoever broadcasts faster than
  /// that without looking here fills the loop's queue for good.
  [[nodiscard]] bool behind() const;

  [[nodiscard]] std::uint16_t port() const noexcept;
  /// How many files of the terminal are served.
  [[nodiscard]] std::size_t files() const noexcept;

 private:
  struct State;
  explicit HttpServer(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway
