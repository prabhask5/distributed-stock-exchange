#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include "dse/common/net.hpp"

/// The gateway's TCP connections (§ Gateway): a listener and its clients on
/// one thread, without a thread or a blocking call for any of them. With a
/// certificate the connections are TLS, and nothing else about them differs.
namespace dse::gateway {

using TcpConnectionId = std::uint64_t;

/// What happens on the connections. Called from within `TcpServer::poll`.
class TcpEvents {
 public:
  TcpEvents() = default;
  TcpEvents(const TcpEvents&) = delete;
  TcpEvents& operator=(const TcpEvents&) = delete;
  TcpEvents(TcpEvents&&) = delete;
  TcpEvents& operator=(TcpEvents&&) = delete;
  virtual ~TcpEvents() = default;

  /// A client has connected from `address` (without its port).
  virtual void connected(TcpConnectionId connection, std::string_view address) = 0;
  virtual void received(TcpConnectionId connection, std::string_view bytes) = 0;
  /// The client has gone, or was let go because it does not read what it is
  /// sent. Not called for a connection that `close` was called for.
  virtual void disconnected(TcpConnectionId connection) = 0;
};

struct TcpOptions {
  /// What may wait to be sent to one client. A client that lets more than
  /// this pile up is let go.
  std::size_t max_pending = 1 << 20;
  /// How long a connection that is being closed is given to take what was
  /// sent to it, in milliseconds.
  int linger_ms = 1000;
  /// With both, every connection is TLS (1.2 or later) with this certificate
  /// (a PEM file, the certificate first and then its chain) and private key
  /// (PEM). They are read once, at `listen`.
  std::string tls_certificate;
  std::string tls_key;
};

class TcpServer {
 public:
  /// Listens on `address`; port 0 is any free port (`port()` says which).
  [[nodiscard]] static std::expected<std::unique_ptr<TcpServer>, std::string> listen(
      const SocketAddress& address, const TcpOptions& options = {});

  TcpServer(const TcpServer&) = delete;
  TcpServer& operator=(const TcpServer&) = delete;
  TcpServer(TcpServer&&) = delete;
  TcpServer& operator=(TcpServer&&) = delete;
  ~TcpServer();

  [[nodiscard]] std::uint16_t port() const noexcept;
  [[nodiscard]] std::size_t connections() const noexcept;
  [[nodiscard]] bool tls() const noexcept;

  /// Takes no more connections: the address is free for another to listen
  /// on, and a client that connects is refused by the system. Those there are stay.
  void stop_listening();

  /// Waits up to `timeout_ms` for something to happen and tells `events` of
  /// it. Returns how many things happened.
  std::size_t poll(TcpEvents& events, int timeout_ms);

  /// Ends the wait of a `poll` that is waiting, or of the next one. From any thread.
  void wake() noexcept;

  /// Sends `bytes`, now or when the client takes them. Nothing happens for
  /// a connection that is gone.
  void send(TcpConnectionId connection, std::string_view bytes);
  /// Bytes sent to the connection that it has not taken yet.
  [[nodiscard]] std::size_t pending(TcpConnectionId connection) const noexcept;
  /// What was sent goes out, and the connection is closed; nothing more is
  /// told of it.
  void close(TcpConnectionId connection);

 private:
  struct State;
  explicit TcpServer(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway
