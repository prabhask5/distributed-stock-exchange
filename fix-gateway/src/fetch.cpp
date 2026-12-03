#include "dse/gateway/fetch.hpp"

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "dse/common/net.hpp"

namespace dse::gateway {
namespace {

using Clock = std::chrono::steady_clock;
using Outcome = std::expected<FetchResult, std::string>;

/// The headers of an answer may be this long.
constexpr std::size_t kMaxHead = 16'384;

struct Url {
  bool tls = false;
  std::string host;
  std::string port;
  std::string path;
};

[[nodiscard]] std::optional<Url> parse_url(std::string_view text) {
  Url url;
  constexpr std::string_view kHttp = "http://";
  constexpr std::string_view kHttps = "https://";
  if (text.starts_with(kHttps)) {
    url.tls = true;
    text.remove_prefix(kHttps.size());
  } else if (text.starts_with(kHttp)) {
    text.remove_prefix(kHttp.size());
  } else {
    return std::nullopt;
  }
  const auto slash = text.find('/');
  std::string_view authority = text.substr(0, slash);
  url.path = slash == std::string_view::npos ? "/" : std::string{text.substr(slash)};
  url.port = url.tls ? "443" : "80";
  if (const auto colon = authority.rfind(':');
      colon != std::string_view::npos && authority.find(']', colon) == std::string_view::npos) {
    url.port = authority.substr(colon + 1);
    authority = authority.substr(0, colon);
  }
  if (authority.starts_with('[') && authority.ends_with(']')) {
    authority = authority.substr(1, authority.size() - 2);
  }
  url.host = authority;
  const bool numbers = !url.port.empty() &&
                       std::ranges::all_of(url.port, [](char c) { return c >= '0' && c <= '9'; });
  if (url.host.empty() || !numbers) {
    return std::nullopt;
  }
  return url;
}

/// A socket that is closed when it goes.
struct Socket {
  Socket() = default;
  explicit Socket(int descriptor) : fd(descriptor) {}
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  Socket(Socket&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
  Socket& operator=(Socket&& other) noexcept {
    std::swap(fd, other.fd);
    return *this;
  }
  ~Socket() {
    if (fd >= 0) {
      ::close(fd);
    }
  }
  int fd = -1;
};

/// Milliseconds until `deadline`, at least 0.
[[nodiscard]] int left(Clock::time_point deadline) {
  const auto remaining =
      std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
  return static_cast<int>(std::clamp<std::int64_t>(remaining, 0, 3'600'000));
}

/// Waits until the socket can be read from or written to. False when the time is up.
[[nodiscard]] bool wait(int fd, short events, Clock::time_point deadline) {
  pollfd watched{.fd = fd, .events = events, .revents = 0};
  for (;;) {
    const int remaining = left(deadline);
    if (remaining == 0) {
      return false;
    }
    const int ready = ::poll(&watched, 1, remaining);
    if (ready > 0) {
      return true;
    }
    if (ready < 0 && errno != EINTR) {
      return false;
    }
  }
}

[[nodiscard]] std::expected<Socket, std::string> connect_to(const Url& url,
                                                            Clock::time_point deadline) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  if (const int failed = ::getaddrinfo(url.host.c_str(), url.port.c_str(), &hints, &found);
      failed != 0) {
    return std::unexpected(url.host + ": " + ::gai_strerror(failed));
  }
  const std::unique_ptr<addrinfo, void (*)(addrinfo*)> addresses(found, ::freeaddrinfo);
  std::string why = url.host + ": no address";
  for (const addrinfo* address = found; address != nullptr; address = address->ai_next) {
    Socket socket(::socket(address->ai_family, address->ai_socktype | SOCK_CLOEXEC, 0));
    if (socket.fd < 0) {
      why = error_text(errno);
      continue;
    }
    // Not blocking, so that connecting, like everything after it, is held to the deadline.
    if (::fcntl(socket.fd, F_SETFL, ::fcntl(socket.fd, F_GETFL, 0) | O_NONBLOCK) != 0) {
      why = error_text(errno);
      continue;
    }
    if (::connect(socket.fd, address->ai_addr, address->ai_addrlen) != 0) {
      if (errno != EINPROGRESS) {
        why = url.host + ": " + error_text(errno);
        continue;
      }
      if (!wait(socket.fd, POLLOUT, deadline)) {
        why = url.host + ": timed out connecting";
        continue;
      }
      int failed = 0;
      socklen_t size = sizeof failed;
      if (::getsockopt(socket.fd, SOL_SOCKET, SO_ERROR, &failed, &size) != 0 || failed != 0) {
        why = url.host + ": " + error_text(failed != 0 ? failed : errno);
        continue;
      }
    }
    return socket;
  }
  return std::unexpected(why);
}

[[nodiscard]] std::string tls_error(std::string_view what) {
  std::array<char, 256> text{};
  const unsigned long code = ERR_get_error();  // NOLINT(google-runtime-int): OpenSSL's type
  ERR_error_string_n(code, text.data(), text.size());
  ERR_clear_error();
  return std::string{what} + (code != 0 ? std::string{": "} + text.data() : std::string{});
}

/// The bytes of a connection, plain or through TLS, each call held to the deadline.
class Stream {
 public:
  Stream(Socket socket, Clock::time_point deadline)
      : socket_(std::move(socket)), deadline_(deadline) {}
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  Stream(Stream&&) = delete;
  Stream& operator=(Stream&&) = delete;
  ~Stream() {
    if (ssl_ != nullptr) {
      SSL_free(ssl_);
    }
    if (context_ != nullptr) {
      SSL_CTX_free(context_);
    }
  }

  /// The handshake, with the server's certificate checked to be `host`'s.
  [[nodiscard]] std::expected<void, std::string> secure(const std::string& host,
                                                        const std::string& ca_file) {
    context_ = SSL_CTX_new(TLS_client_method());
    if (context_ == nullptr) {
      return std::unexpected(tls_error("TLS"));
    }
    SSL_CTX_set_min_proto_version(context_, TLS1_2_VERSION);
    SSL_CTX_set_verify(context_, SSL_VERIFY_PEER, nullptr);
    const int roots = ca_file.empty()
                          ? SSL_CTX_set_default_verify_paths(context_)
                          : SSL_CTX_load_verify_locations(context_, ca_file.c_str(), nullptr);
    if (roots != 1) {
      return std::unexpected(tls_error("TLS: no certificate authorities"));
    }
    ssl_ = SSL_new(context_);
    if (ssl_ == nullptr || SSL_set_fd(ssl_, socket_.fd) != 1 ||
        SSL_set_tlsext_host_name(ssl_, host.c_str()) != 1 ||
        SSL_set1_host(ssl_, host.c_str()) != 1) {
      return std::unexpected(tls_error("TLS"));
    }
    for (;;) {
      ERR_clear_error();  // `SSL_get_error` reads the thread's queue of errors
      const int done = SSL_connect(ssl_);
      if (done == 1) {
        return {};
      }
      if (!again(done)) {
        const long verified = SSL_get_verify_result(ssl_);  // NOLINT(google-runtime-int)
        if (verified != X509_V_OK) {
          ERR_clear_error();
          return std::unexpected(
              host + ": certificate not accepted: " + X509_verify_cert_error_string(verified));
        }
        return std::unexpected(tls_error(host + ": TLS handshake"));
      }
    }
  }

  [[nodiscard]] bool write(std::string_view bytes) {
    while (!bytes.empty()) {
      std::int64_t sent = 0;
      if (ssl_ != nullptr) {
        ERR_clear_error();  // `SSL_get_error` reads the thread's queue of errors
        const int written = SSL_write(ssl_, bytes.data(), static_cast<int>(bytes.size()));
        if (written <= 0) {
          if (!again(written)) {
            return false;
          }
          continue;
        }
        sent = written;
      } else {
        sent = ::send(socket_.fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (sent < 0) {
          if ((errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
              !wait(socket_.fd, POLLOUT, deadline_)) {
            return false;
          }
          continue;
        }
      }
      bytes.remove_prefix(static_cast<std::size_t>(sent));
    }
    return true;
  }

  /// Appends what has come to `into`. 1 for some bytes, 0 at the end, -1 for an error or too late.
  [[nodiscard]] int read(std::string& into) {
    std::array<char, 4096> buffer{};
    for (;;) {
      if (ssl_ != nullptr) {
        ERR_clear_error();  // `SSL_get_error` reads the thread's queue of errors
        const int got = SSL_read(ssl_, buffer.data(), static_cast<int>(buffer.size()));
        if (got > 0) {
          into.append(buffer.data(), static_cast<std::size_t>(got));
          return 1;
        }
        const int why = SSL_get_error(ssl_, got);
        if (why == SSL_ERROR_ZERO_RETURN) {
          return 0;
        }
        if (!again(got, why)) {
          return -1;
        }
        continue;
      }
      const auto got = ::recv(socket_.fd, buffer.data(), buffer.size(), 0);
      if (got > 0) {
        into.append(buffer.data(), static_cast<std::size_t>(got));
        return 1;
      }
      if (got == 0) {
        return 0;
      }
      if ((errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
          !wait(socket_.fd, POLLIN, deadline_)) {
        return -1;
      }
    }
  }

 private:
  /// After an OpenSSL call that did not finish: waits for the socket as it asks. False when
  /// it failed for good, or the time is up.
  [[nodiscard]] bool again(int result) { return again(result, SSL_get_error(ssl_, result)); }
  [[nodiscard]] bool again(int /*result*/, int why) {
    if (why == SSL_ERROR_WANT_READ) {
      return wait(socket_.fd, POLLIN, deadline_);
    }
    if (why == SSL_ERROR_WANT_WRITE) {
      return wait(socket_.fd, POLLOUT, deadline_);
    }
    return false;
  }

  Socket socket_;
  Clock::time_point deadline_;
  SSL_CTX* context_ = nullptr;
  SSL* ssl_ = nullptr;
};

/// The value of header `name` (lower case) in the head of an answer.
[[nodiscard]] std::optional<std::string_view> header(std::string_view head, std::string_view name) {
  while (!head.empty()) {
    const auto end = head.find("\r\n");
    const std::string_view line = head.substr(0, end);
    head = end == std::string_view::npos ? std::string_view{} : head.substr(end + 2);
    const auto colon = line.find(':');
    if (colon != name.size()) {
      continue;
    }
    const bool same = std::ranges::equal(line.substr(0, colon), name, [](char a, char b) {
      return (a >= 'A' && a <= 'Z' ? static_cast<char>(a - 'A' + 'a') : a) == b;
    });
    if (same) {
      std::string_view value = line.substr(colon + 1);
      while (value.starts_with(' ')) {
        value.remove_prefix(1);
      }
      return value;
    }
  }
  return std::nullopt;
}

/// A chunked body (RFC 9112) as the bytes it carries; none while it is not all there.
[[nodiscard]] std::optional<std::string> unchunked(std::string_view body) {
  std::string whole;
  for (;;) {
    const auto end = body.find("\r\n");
    if (end == std::string_view::npos) {
      return std::nullopt;
    }
    std::size_t size = 0;
    const std::string_view digits = body.substr(0, std::min(end, body.find(';')));
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), size, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) {
      return std::nullopt;
    }
    body.remove_prefix(end + 2);
    if (size == 0) {
      return whole;
    }
    if (body.size() < size + 2) {
      return std::nullopt;
    }
    whole.append(body.substr(0, size));
    body.remove_prefix(size + 2);
  }
}

[[nodiscard]] Outcome fetch_now(const FetchRequest& request, const FetcherOptions& options) {
  const auto url = parse_url(request.url);
  if (!url) {
    return std::unexpected("not a URL: " + request.url);
  }
  const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(options.timeout_ms);
  auto socket = connect_to(*url, deadline);
  if (!socket) {
    return std::unexpected(std::move(socket.error()));
  }
  Stream stream(std::move(*socket), deadline);
  if (url->tls) {
    if (auto secured = stream.secure(url->host, options.ca_file); !secured) {
      return std::unexpected(std::move(secured.error()));
    }
  }
  std::string text = request.method + " " + url->path + " HTTP/1.1\r\nHost: " + url->host;
  if (url->port != (url->tls ? "443" : "80")) {
    text += ":" + url->port;
  }
  text += "\r\nConnection: close\r\nUser-Agent: dse-fix-gateway\r\n";
  for (const auto& [name, value] : request.headers) {
    text.append(name).append(": ").append(value).append("\r\n");
  }
  if (!request.body.empty() || request.method == "POST") {
    text += "Content-Length: " + std::to_string(request.body.size()) + "\r\n";
  }
  text += "\r\n" + request.body;
  if (!stream.write(text)) {
    return std::unexpected(url->host + ": the request could not be sent");
  }

  std::string answer;
  std::size_t head_end = std::string::npos;
  bool chunked = false;
  std::optional<std::size_t> length;
  for (;;) {
    if (head_end == std::string::npos) {
      head_end = answer.find("\r\n\r\n");
      if (head_end != std::string::npos) {
        const std::string_view head = std::string_view{answer}.substr(0, head_end);
        chunked = header(head, "transfer-encoding").value_or("").find("chunked") !=
                  std::string_view::npos;
        if (const auto said = header(head, "content-length")) {
          std::size_t value = 0;
          if (std::from_chars(said->data(), said->data() + said->size(), value).ec == std::errc{}) {
            length = value;
          }
        }
      } else if (answer.size() > kMaxHead) {
        return std::unexpected(url->host + ": the answer's headers are too long");
      }
    }
    if (head_end != std::string::npos) {
      const std::string_view body = std::string_view{answer}.substr(head_end + 4);
      if (body.size() > options.max_body + (chunked ? (options.max_body / 8) + 64 : 0) ||
          length.value_or(0) > options.max_body) {
        return std::unexpected(url->host + ": the answer is too large");
      }
      if ((chunked && unchunked(body)) || (!chunked && length && body.size() >= *length)) {
        break;
      }
    }
    const int more = stream.read(answer);
    if (more < 0) {
      return std::unexpected(
          url->host + (left(deadline) == 0 ? ": no answer in time" : ": the connection broke"));
    }
    if (more == 0) {
      break;
    }
  }
  if (head_end == std::string::npos || !answer.starts_with("HTTP/1.") || answer.size() < 12) {
    return std::unexpected(url->host + ": not an HTTP answer");
  }
  FetchResult result;
  const std::string_view code = std::string_view{answer}.substr(9, 3);
  if (std::from_chars(code.data(), code.data() + code.size(), result.status).ec != std::errc{}) {
    return std::unexpected(url->host + ": not an HTTP answer");
  }
  const std::string_view body = std::string_view{answer}.substr(head_end + 4);
  if (chunked) {
    auto whole = unchunked(body);
    if (!whole) {
      return std::unexpected(url->host + ": the answer broke off");
    }
    result.body = std::move(*whole);
  } else if (length) {
    if (body.size() < *length) {
      return std::unexpected(url->host + ": the answer broke off");
    }
    result.body = body.substr(0, *length);
  } else {
    result.body = body;
  }
  if (result.body.size() > options.max_body) {
    return std::unexpected(url->host + ": the answer is too large");
  }
  return result;
}

}  // namespace

struct Fetcher::State {
  struct Job {
    FetchRequest request;
    FetchDone done;
  };

  explicit State(FetcherOptions given) : options(std::move(given)) {}

  void run() {
    // A server that closes while it is written to must not end the process: OpenSSL writes
    // to the socket with `write`, which raises SIGPIPE; in this thread it stays pending.
    sigset_t pipe;
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe, nullptr);
    for (;;) {
      Job job;
      {
        std::unique_lock lock(mutex);
        wake.wait(lock, [this] { return stopping || !jobs.empty(); });
        if (stopping) {
          return;
        }
        job = std::move(jobs.front());
        jobs.pop_front();
      }
      job.done(fetch_now(job.request, options));
    }
  }

  FetcherOptions options;
  std::mutex mutex;
  std::condition_variable wake;
  std::deque<Job> jobs;
  bool stopping = false;
  std::thread thread;
};

Fetcher::Fetcher(FetcherOptions options) : state_(std::make_unique<State>(std::move(options))) {
  state_->thread = std::thread([state = state_.get()] { state->run(); });
}

Fetcher::~Fetcher() {
  {
    const std::scoped_lock lock(state_->mutex);
    state_->stopping = true;
  }
  state_->wake.notify_all();
  state_->thread.join();
}

void Fetcher::fetch(FetchRequest request, FetchDone done) {
  {
    const std::scoped_lock lock(state_->mutex);
    if (state_->jobs.size() < state_->options.max_waiting) {
      state_->jobs.push_back({.request = std::move(request), .done = std::move(done)});
      done = nullptr;
    }
  }
  if (done) {
    done(std::unexpected(std::string{"too many requests are waiting"}));
    return;
  }
  state_->wake.notify_one();
}

std::string url_encoded(std::string_view text) {
  constexpr std::string_view kHex = "0123456789ABCDEF";
  std::string encoded;
  for (const char c : text) {
    const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                       c == '-' || c == '_' || c == '.' || c == '~';
    if (plain) {
      encoded += c;
    } else {
      const auto byte = static_cast<unsigned char>(c);
      encoded += '%';
      encoded += kHex[byte >> 4U];
      encoded += kHex[byte & 0xFU];
    }
  }
  return encoded;
}

}  // namespace dse::gateway
