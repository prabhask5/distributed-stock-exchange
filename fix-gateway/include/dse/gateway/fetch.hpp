#pragma once

#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// The gateway's requests to other servers (§ Web API: GitHub's, for sign-in):
/// HTTP/1.1 over TCP, with TLS by OpenSSL for `https`. Small on purpose: one
/// request a connection, a few a minute, answers of a few kilobytes.
namespace dse::gateway {

struct FetchRequest {
  std::string method = "GET";
  /// `http://host[:port]/path` or `https://host[:port]/path`.
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

struct FetchResult {
  /// The status the server answered with (200, 404, …).
  int status = 0;
  std::string body;
};

/// The answer, or why there is none (the name was not found, the
/// certificate is not the host's, it took too long, the answer is too large).
using FetchDone = std::function<void(std::expected<FetchResult, std::string>)>;

/// What asks: `Fetcher`, or a test.
class Fetch {
 public:
  Fetch() = default;
  Fetch(const Fetch&) = delete;
  Fetch& operator=(const Fetch&) = delete;
  Fetch(Fetch&&) = delete;
  Fetch& operator=(Fetch&&) = delete;
  virtual ~Fetch() = default;

  /// Sends `request`; `done` is called once, later, with the answer.
  virtual void fetch(FetchRequest request, FetchDone done) = 0;
};

struct FetcherOptions {
  /// The certificate authorities a server's certificate is checked
  /// against: a PEM file, or the system's when empty.
  std::string ca_file;
  /// For the whole of a request, connecting and all.
  int timeout_ms = 5000;
  /// A longer answer is an error.
  std::size_t max_body = 65'536;
  /// Requests that may wait; one more is answered at once as an error.
  std::size_t max_waiting = 64;
};

/// One thread that sends the requests one after another. `done` is called on
/// that thread: who needs the answer elsewhere hands it over.
class Fetcher final : public Fetch {
 public:
  explicit Fetcher(FetcherOptions options);
  Fetcher(const Fetcher&) = delete;
  Fetcher& operator=(const Fetcher&) = delete;
  Fetcher(Fetcher&&) = delete;
  Fetcher& operator=(Fetcher&&) = delete;
  /// Requests that wait are dropped without an answer; the one in hand is finished.
  ~Fetcher() override;

  void fetch(FetchRequest request, FetchDone done) override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

/// The characters of `text` that a URL's query or a form body does not take as they are, encoded.
[[nodiscard]] std::string url_encoded(std::string_view text);

}  // namespace dse::gateway
