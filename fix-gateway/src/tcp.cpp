#include "dse/gateway/tcp.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dse::gateway {
namespace {

constexpr int kBacklog = 512;
constexpr std::size_t kReadSize = 16'384;
/// The listener's own name among the connections, and that of what wakes a wait.
constexpr TcpConnectionId kListener = 0;
constexpr TcpConnectionId kWake = ~TcpConnectionId{0};

using Clock = std::chrono::steady_clock;

struct FreeContext {
  void operator()(SSL_CTX* context) const noexcept { SSL_CTX_free(context); }
};
struct FreeSsl {
  void operator()(SSL* ssl) const noexcept { SSL_free(ssl); }
};

/// What OpenSSL says went wrong last, in a line.
[[nodiscard]] std::string tls_error() {
  std::array<char, 256> text{};
  const unsigned long code = ERR_get_error();
  ERR_clear_error();
  if (code == 0) {
    return "unknown error";
  }
  ERR_error_string_n(code, text.data(), text.size());
  return text.data();
}

struct Link {
  int fd = -1;
  /// What waits for the socket: with TLS, encrypted already.
  std::string pending;
  /// TLS: the connection's state. It reads from and writes to memory, never
  /// the socket, so the socket is this file's alone and its bytes go the same
  /// way with TLS and without.
  std::unique_ptr<SSL, FreeSsl> ssl;
  /// TLS: what was sent before the handshake was over, not encrypted yet.
  std::string plain;
  /// TLS: the client has been told that no more comes.
  bool notified = false;
  /// `close` was called for it: it is flushed, then closed, and no more is told of it.
  bool closing = false;
  /// Our side is shut; we wait for the client's.
  bool shut = false;
  /// It is to be dropped and its owner told.
  bool lost = false;
  Clock::time_point close_by;
};

[[nodiscard]] std::string address_of(const sockaddr_storage& peer) {
  std::array<char, INET6_ADDRSTRLEN> text{};
  if (peer.ss_family == AF_INET) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
    const auto* v4 = reinterpret_cast<const sockaddr_in*>(&peer);
    ::inet_ntop(AF_INET, &v4->sin_addr, text.data(), text.size());
  } else if (peer.ss_family == AF_INET6) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
    const auto* v6 = reinterpret_cast<const sockaddr_in6*>(&peer);
    ::inet_ntop(AF_INET6, &v6->sin6_addr, text.data(), text.size());
  }
  return text.data();
}

}  // namespace

struct TcpServer::State {
  State() = default;
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;
  ~State() {
    for (auto& [id, link] : links) {
      ::close(link.fd);
    }
    if (listen_fd >= 0) {
      ::close(listen_fd);
    }
    if (epoll_fd >= 0) {
      ::close(epoll_fd);
    }
    if (wake_fd >= 0) {
      ::close(wake_fd);
    }
  }

  void watch(int fd, TcpConnectionId id, bool writable, bool add) const {
    epoll_event event{};
    event.events = EPOLLIN | (writable ? EPOLLOUT : 0U);
    event.data.u64 = id;
    ::epoll_ctl(epoll_fd, add ? EPOLL_CTL_ADD : EPOLL_CTL_MOD, fd, &event);
  }

  /// TLS: encrypts what waits for the handshake's end, if that has come, and
  /// moves what OpenSSL has for the client (the handshake's messages too) to
  /// where the socket takes it from.
  static void encrypt(Link& link) {
    if (!link.plain.empty() && SSL_is_init_finished(link.ssl.get()) == 1) {
      // To memory, which takes all of it or, having failed, none.
      if (SSL_write(link.ssl.get(), link.plain.data(), static_cast<int>(link.plain.size())) > 0) {
        link.plain.clear();
      } else {
        ERR_clear_error();
      }
    }
    BIO* const out = SSL_get_wbio(link.ssl.get());
    std::array<char, kReadSize> buffer{};
    for (;;) {
      const int got = BIO_read(out, buffer.data(), static_cast<int>(buffer.size()));
      if (got <= 0) {
        break;
      }
      link.pending.append(buffer.data(), static_cast<std::size_t>(got));
    }
  }

  void drop(TcpConnectionId id) {
    const auto found = links.find(id);
    if (found != links.end()) {
      ::close(found->second.fd);
      links.erase(found);
    }
  }

  /// Writes what waits, as far as the client takes it. False when the connection is broken.
  [[nodiscard]] bool flush(TcpConnectionId id, Link& link) const {
    std::size_t written = 0;
    while (written < link.pending.size()) {
      const ssize_t sent = ::send(link.fd, link.pending.data() + written,
                                  link.pending.size() - written, MSG_NOSIGNAL);
      if (sent < 0) {
        if (errno == EINTR) {
          continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          break;
        }
        return false;
      }
      written += static_cast<std::size_t>(sent);
    }
    link.pending.erase(0, written);
    watch(link.fd, id, !link.pending.empty(), false);
    return true;
  }

  /// A closing connection with nothing left to send: our side is shut, and
  /// the client's end of it is waited for so that what was sent is not lost
  /// to a reset.
  void finish(TcpConnectionId id, Link& link) const {
    if (!link.closing || link.shut) {
      return;
    }
    if (link.ssl && !link.notified) {
      // TLS says that it ends before TCP does: a client can tell an end from a cut.
      link.notified = true;
      link.plain.clear();
      SSL_shutdown(link.ssl.get());
      ERR_clear_error();
      encrypt(link);
      if (!flush(id, link)) {
        link.pending.clear();
      }
    }
    if (link.pending.empty()) {
      link.shut = true;
      ::shutdown(link.fd, SHUT_WR);
    }
  }

  void accept_all(TcpEvents& events, std::size_t& happened) {
    for (;;) {
      sockaddr_storage peer{};
      socklen_t length = sizeof peer;
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
      const int fd = ::accept4(listen_fd, reinterpret_cast<sockaddr*>(&peer), &length,
                               SOCK_CLOEXEC | SOCK_NONBLOCK);
      if (fd < 0) {
        return;
      }
      const int enable = 1;
      ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enable, sizeof enable);
      const TcpConnectionId id = ++last_id;
      Link& link = links.emplace(id, Link{.fd = fd}).first->second;
      if (context) {
        link.ssl.reset(SSL_new(context.get()));
        BIO* const in = BIO_new(BIO_s_mem());
        BIO* const out = BIO_new(BIO_s_mem());
        if (!link.ssl || in == nullptr || out == nullptr) {
          BIO_free(in);
          BIO_free(out);
          drop(id);
          continue;
        }
        SSL_set_bio(link.ssl.get(), in, out);
        SSL_set_accept_state(link.ssl.get());
      }
      watch(fd, id, false, true);
      ++happened;
      events.connected(id, address_of(peer));
    }
  }

  void read(TcpConnectionId id, TcpEvents& events) {
    const auto found = links.find(id);
    if (found == links.end()) {
      return;
    }
    std::array<char, kReadSize> buffer{};
    const ssize_t got = ::recv(found->second.fd, buffer.data(), buffer.size(), 0);
    if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
      return;
    }
    if (got <= 0) {
      const bool told = !found->second.closing;
      drop(id);
      if (told) {
        events.disconnected(id);
      }
      return;
    }
    Link& link = found->second;
    if (!link.ssl) {
      if (!link.closing) {
        events.received(id, std::string_view{buffer.data(), static_cast<std::size_t>(got)});
      }
      return;
    }
    BIO_write(SSL_get_rbio(link.ssl.get()), buffer.data(), static_cast<int>(got));
    // The handshake goes on within the reads. A turn's bytes can be several records.
    bool broken = false;
    for (;;) {
      std::array<char, kReadSize> clear{};
      const int read = SSL_read(link.ssl.get(), clear.data(), static_cast<int>(clear.size()));
      if (read > 0) {
        if (!link.closing) {
          // The owner may send to the connection or close it from within this; it stays.
          events.received(id, std::string_view{clear.data(), static_cast<std::size_t>(read)});
        }
        continue;
      }
      // Anything but "more bytes are needed" is the end: the client's own word that it is
      // done, or bytes that are not TLS.
      broken = SSL_get_error(link.ssl.get(), read) != SSL_ERROR_WANT_READ;
      ERR_clear_error();
      break;
    }
    encrypt(link);
    if (!flush(id, link) || broken) {
      const bool told = !link.closing;
      drop(id);
      if (told) {
        events.disconnected(id);
      }
      return;
    }
    finish(id, link);
  }

  TcpOptions options;
  /// With TLS: the certificate and key, and what versions are spoken.
  std::unique_ptr<SSL_CTX, FreeContext> context;
  int epoll_fd = -1;
  int listen_fd = -1;
  int wake_fd = -1;
  /// A wake is on its way: another need not be sent.
  std::atomic<bool> woken{false};
  std::uint16_t port = 0;
  TcpConnectionId last_id = kListener;
  std::unordered_map<TcpConnectionId, Link> links;
  /// Connections to look at when the turn in hand is over: lost, or closing.
  std::vector<TcpConnectionId> marked;
};

TcpServer::TcpServer(std::unique_ptr<State> state) : state_(std::move(state)) {}
TcpServer::~TcpServer() = default;

std::expected<std::unique_ptr<TcpServer>, std::string> TcpServer::listen(
    const SocketAddress& address, const TcpOptions& options) {
  auto state = std::make_unique<State>();
  state->options = options;
  if (options.tls_certificate.empty() != options.tls_key.empty()) {
    return std::unexpected(std::string{"TLS needs a certificate and its key, and has only one"});
  }
  if (!options.tls_certificate.empty()) {
    ERR_clear_error();
    state->context.reset(SSL_CTX_new(TLS_server_method()));
    SSL_CTX* const context = state->context.get();
    if (context == nullptr) {
      return std::unexpected("cannot set TLS up: " + tls_error());
    }
    SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
    // Nothing is resumed or negotiated again: a session is one handshake.
    SSL_CTX_set_options(context,
                        SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_COMPRESSION);
    SSL_CTX_set_session_cache_mode(context, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_num_tickets(context, 0);
    if (SSL_CTX_use_certificate_chain_file(context, options.tls_certificate.c_str()) != 1) {
      return std::unexpected("cannot read the certificate " + options.tls_certificate + ": " +
                             tls_error());
    }
    if (SSL_CTX_use_PrivateKey_file(context, options.tls_key.c_str(), SSL_FILETYPE_PEM) != 1) {
      // A key that is another certificate's is refused here too ("key values mismatch").
      return std::unexpected("cannot use the private key " + options.tls_key + ": " + tls_error());
    }
  }
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;
  addrinfo* resolved = nullptr;
  const std::string port = std::to_string(address.port);
  if (const int code = ::getaddrinfo(address.host.c_str(), port.c_str(), &hints, &resolved);
      code != 0) {
    return std::unexpected("cannot resolve " + to_string(address) + ": " + ::gai_strerror(code));
  }
  const std::unique_ptr<addrinfo, void (*)(addrinfo*)> owned{resolved, ::freeaddrinfo};
  state->listen_fd =
      ::socket(resolved->ai_family, resolved->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK,
               resolved->ai_protocol);
  if (state->listen_fd < 0) {
    return std::unexpected("cannot open a socket: " + error_text(errno));
  }
  const int enable = 1;
  ::setsockopt(state->listen_fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof enable);
  if (::bind(state->listen_fd, resolved->ai_addr, resolved->ai_addrlen) != 0 ||
      ::listen(state->listen_fd, kBacklog) != 0) {
    return std::unexpected("cannot listen on " + to_string(address) + ": " + error_text(errno));
  }
  sockaddr_storage bound{};
  socklen_t length = sizeof bound;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
  ::getsockname(state->listen_fd, reinterpret_cast<sockaddr*>(&bound), &length);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own casts
  state->port =
      ntohs(bound.ss_family == AF_INET6 ? reinterpret_cast<const sockaddr_in6*>(&bound)->sin6_port
                                        : reinterpret_cast<const sockaddr_in*>(&bound)->sin_port);
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  state->epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);
  if (state->epoll_fd < 0) {
    return std::unexpected("cannot watch sockets: " + error_text(errno));
  }
  state->wake_fd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (state->wake_fd < 0) {
    return std::unexpected("cannot watch sockets: " + error_text(errno));
  }
  state->watch(state->listen_fd, kListener, false, true);
  state->watch(state->wake_fd, kWake, false, true);
  return std::unique_ptr<TcpServer>(new TcpServer(std::move(state)));
}

std::uint16_t TcpServer::port() const noexcept { return state_->port; }
std::size_t TcpServer::connections() const noexcept { return state_->links.size(); }
bool TcpServer::tls() const noexcept { return state_->context != nullptr; }

std::size_t TcpServer::poll(TcpEvents& events, int timeout_ms) {
  State& state = *state_;
  std::size_t happened = 0;
  // What the last turn left: clients let go for not reading, and connections being closed.
  std::vector<TcpConnectionId> marked = std::exchange(state.marked, {});
  const Clock::time_point now = Clock::now();
  for (const TcpConnectionId id : marked) {
    const auto found = state.links.find(id);
    if (found == state.links.end()) {
      continue;
    }
    Link& link = found->second;
    if (link.lost && !link.closing) {
      state.drop(id);
      ++happened;
      events.disconnected(id);
    } else if (link.lost || now >= link.close_by) {
      state.drop(id);
    } else {
      state.marked.push_back(id);
    }
  }
  std::array<epoll_event, 256> ready{};
  const int count = ::epoll_wait(state.epoll_fd, ready.data(), static_cast<int>(ready.size()),
                                 state.marked.empty() ? timeout_ms : std::min(timeout_ms, 50));
  for (int i = 0; i < count; ++i) {
    const epoll_event& event = ready.at(static_cast<std::size_t>(i));
    const TcpConnectionId id = event.data.u64;
    if (id == kListener) {
      state.accept_all(events, happened);
      continue;
    }
    if (id == kWake) {
      // Whoever woke the wait has something for the caller to look at, not for this server.
      // Emptied first and only then open to the next wake: the other way round, a wake
      // between the two would be emptied with the rest and every later one held back for
      // nothing. One that comes between them now is not sent, and need not be: the caller
      // looks when this returns.
      std::uint64_t wakes = 0;
      [[maybe_unused]] const ssize_t got = ::read(state.wake_fd, &wakes, sizeof wakes);
      state.woken.store(false, std::memory_order_release);
      continue;
    }
    ++happened;
    if ((event.events & EPOLLOUT) != 0U) {
      const auto found = state.links.find(id);
      if (found != state.links.end()) {
        if (!state.flush(id, found->second)) {
          const bool told = !found->second.closing;
          state.drop(id);
          if (told) {
            events.disconnected(id);
          }
          continue;
        }
        state.finish(id, found->second);
      }
    }
    if ((event.events & (EPOLLIN | EPOLLHUP | EPOLLERR)) != 0U) {
      state.read(id, events);
    }
  }
  return happened;
}

void TcpServer::stop_listening() {
  if (state_->listen_fd >= 0) {
    // Closing it takes it out of the watched set as well.
    ::close(state_->listen_fd);
    state_->listen_fd = -1;
  }
}

void TcpServer::wake() noexcept {
  if (!state_->woken.exchange(true, std::memory_order_acq_rel)) {
    const std::uint64_t one = 1;
    [[maybe_unused]] const ssize_t written = ::write(state_->wake_fd, &one, sizeof one);
  }
}

void TcpServer::send(TcpConnectionId connection, std::string_view bytes) {
  State& state = *state_;
  const auto found = state.links.find(connection);
  if (found == state.links.end() || found->second.lost || found->second.closing) {
    return;
  }
  Link& link = found->second;
  if (link.ssl) {
    link.plain.append(bytes);
    State::encrypt(link);
  } else {
    link.pending.append(bytes);
  }
  if (!state.flush(connection, link) ||
      link.pending.size() + link.plain.size() > state.options.max_pending) {
    // Its owner is told at the next turn, not from within its own call.
    link.lost = true;
    state.marked.push_back(connection);
  }
}

std::size_t TcpServer::pending(TcpConnectionId connection) const noexcept {
  const auto found = state_->links.find(connection);
  return found == state_->links.end() ? 0
                                      : found->second.pending.size() + found->second.plain.size();
}

void TcpServer::close(TcpConnectionId connection) {
  State& state = *state_;
  const auto found = state.links.find(connection);
  if (found == state.links.end() || found->second.closing) {
    return;
  }
  Link& link = found->second;
  link.closing = true;
  link.close_by = Clock::now() + std::chrono::milliseconds(state.options.linger_ms);
  state.finish(connection, link);
  state.marked.push_back(connection);
}

}  // namespace dse::gateway
