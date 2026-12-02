#include "dse/gateway/tcp.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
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

struct Link {
  int fd = -1;
  std::string pending;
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
  static void finish(Link& link) {
    if (link.closing && !link.shut && link.pending.empty()) {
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
      links.emplace(id, Link{.fd = fd});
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
    if (!found->second.closing) {
      events.received(id, std::string_view{buffer.data(), static_cast<std::size_t>(got)});
    }
  }

  TcpOptions options;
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
        State::finish(found->second);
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
  link.pending.append(bytes);
  if (!state.flush(connection, link) || link.pending.size() > state.options.max_pending) {
    // Its owner is told at the next turn, not from within its own call.
    link.lost = true;
    state.marked.push_back(connection);
  }
}

std::size_t TcpServer::pending(TcpConnectionId connection) const noexcept {
  const auto found = state_->links.find(connection);
  return found == state_->links.end() ? 0 : found->second.pending.size();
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
  State::finish(link);
  state.marked.push_back(connection);
}

}  // namespace dse::gateway
