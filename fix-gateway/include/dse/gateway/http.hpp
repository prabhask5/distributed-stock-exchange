#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "dse/common/health.hpp"
#include "dse/common/net.hpp"

/// The gateway's public HTTP listener (spec 08): the web terminal's files
/// and the API, on uWebSockets event loops of their own threads. Nothing of
/// uWebSockets leaves `fix-gateway/src/`.
namespace dse::gateway {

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
};

/// The headers every response has (spec 13), and what else the terminal's pages have.
inline constexpr std::string_view kContentSecurityPolicy =
    "default-src 'self'; script-src 'self'; style-src 'self'; "
    "img-src 'self' data: https://avatars.githubusercontent.com; connect-src 'self'; "
    "base-uri 'none'; form-action 'self'; frame-ancestors 'none'";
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

  [[nodiscard]] std::uint16_t port() const noexcept;
  /// How many files of the terminal are served.
  [[nodiscard]] std::size_t files() const noexcept;

 private:
  struct State;
  explicit HttpServer(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway
