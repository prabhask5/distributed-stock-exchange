#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/books.hpp"
#include "dse/gateway/fix_market_data.hpp"
#include "dse/gateway/sessions.hpp"
#include "dse/wire/rpc.hpp"

/// The FIX 4.4 sessions of a gateway (§ Gateway).
///
/// QuickFIX keeps each session (logon, heartbeats, sequence numbers,
/// resending, logout); what is here is around it. QuickFIX's own acceptors
/// serve only sessions that their settings list, so the connections are
/// ours: a connection's first message must be a logon, its credentials are
/// checked with the data service, the account's session is opened
/// (`Sessions`), and only then is a QuickFIX session made for it and given
/// the logon. From there every message goes through that session, orders
/// become requests of the session API, and its execution reports go back
/// as FIX.
namespace dse::gateway::fix {

using ConnectionId = std::uint64_t;

/// The connections' bytes out. Called from within the calls of `Server`.
class Transport {
 public:
  Transport() = default;
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;
  Transport(Transport&&) = delete;
  Transport& operator=(Transport&&) = delete;
  virtual ~Transport() = default;

  virtual void send(ConnectionId connection, std::string_view bytes) = 0;
  /// Bytes sent to the connection that its client has not taken yet: market
  /// data waits while there are many (§ Gateway, conflation).
  [[nodiscard]] virtual std::size_t backlog(ConnectionId connection) const = 0;
  /// The server is done with the connection: what was sent goes out and it
  /// is closed. `Server::disconnected` need not be called for it.
  virtual void close(ConnectionId connection) = 0;
};

/// Questions to the data service whose answers come to `Server::on_reply`.
class Asker {
 public:
  Asker() = default;
  Asker(const Asker&) = delete;
  Asker& operator=(const Asker&) = delete;
  Asker(Asker&&) = delete;
  Asker& operator=(Asker&&) = delete;
  virtual ~Asker() = default;

  /// Sends `request` (its body is set) and returns the correlation id its answer will carry.
  virtual std::uint64_t ask(wire::ServiceRequest request) = 0;
};

/// The books and the instruments, for market data and the security list.
class MarketView {
 public:
  MarketView() = default;
  MarketView(const MarketView&) = delete;
  MarketView& operator=(const MarketView&) = delete;
  MarketView(MarketView&&) = delete;
  MarketView& operator=(MarketView&&) = delete;
  virtual ~MarketView() = default;

  /// Whether the exchange has the symbol.
  [[nodiscard]] virtual bool listed(std::string_view symbol) const = 0;
  /// Its book; null or not whole while there is none to show.
  [[nodiscard]] virtual const Book* book(std::string_view symbol) const = 0;
  /// Every security, in any order.
  virtual void securities(std::vector<Security>& out) const = 0;
};

struct ServerOptions {
  /// The gateway's CompID: what a client's `TargetCompID` must be.
  std::string comp_id = "DSE";
  /// A connection that has not sent its logon after this long is closed.
  std::int64_t logon_timeout = 10'000'000'000;
  /// A logon whose credentials the data service has not answered for after this long is refused.
  std::int64_t check_timeout = 5'000'000'000;
  /// The heartbeat intervals a client may ask for, in seconds.
  int min_heartbeat = 5;
  int max_heartbeat = 300;
  /// The largest message taken (§ Security). A connection that sends a larger
  /// one, or twice as much that is no message at all, is closed.
  std::size_t max_message = 4096;
  /// Logons taken from one address in `attempt_window`; one more blocks the
  /// address for `attempt_block` (§ Security).
  int max_attempts = 10;
  std::int64_t attempt_window = 60'000'000'000;
  std::int64_t attempt_block = 900'000'000'000;
  /// Connections at a time; one more is closed at once.
  std::size_t max_connections = 4096;
  /// Market data requests a session may have open, and symbols over all of them.
  std::size_t max_subscriptions = 64;
  std::size_t max_watched = 256;
  /// A client with more than this many bytes it has not taken gets no
  /// market data until it has: the books go on, and it is then told once
  /// how to get to where they are.
  std::size_t backlog_limit = 65'536;
  /// Trades kept for a client that is behind. One more and it is logged
  /// out: trades are not merged.
  std::size_t max_trades_behind = 10'000;
};

/// Single-threaded, like `Sessions`: driven by its calls, with `now` in Unix nanoseconds.
class Server {
 public:
  /// Without a `market` there is no market data and no security list: such
  /// requests are answered as unsupported.
  Server(const ServerOptions& options, Sessions& sessions, Asker& asker, Transport& transport,
         const MarketView* market = nullptr);
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  Server(Server&&) = delete;
  Server& operator=(Server&&) = delete;
  ~Server();

  /// A client has connected from `address` (without its port).
  void connected(ConnectionId connection, std::string_view address, std::int64_t now);
  void received(ConnectionId connection, std::string_view bytes, std::int64_t now);
  /// The client has gone.
  void disconnected(ConnectionId connection, std::int64_t now);
  /// An answer of the data service. False when it is to no question of this server's.
  bool on_reply(const wire::ServiceReply& reply, std::int64_t now);
  /// Time has passed: heartbeats, and what has waited too long. Called every
  /// turn before what has arrived is given to `Sessions`: what the sessions
  /// tell a client in that turn is stamped with this `now`.
  void tick(std::int64_t now);

  /// The gateway is stopping (§ Deployment): every client that has logged on is
  /// logged out with `gateway restarting`, one that has not is closed, and
  /// whoever connects from now on is closed without a word. A session ends
  /// as it does at any logout the gateway begins, when its client has
  /// answered or has had its time to.
  void drain(std::int64_t now);
  /// After `drain`: no client is left.
  [[nodiscard]] bool drained() const noexcept;

  /// What the books tell the server, for its subscribers: give it to `Books::listen`.
  [[nodiscard]] BookEvents& book_events() noexcept;

  /// For tests and metrics.
  [[nodiscard]] std::size_t connections() const noexcept;
  [[nodiscard]] std::size_t logged_on() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

/// The words of a logout that the gateway begins.
inline constexpr std::string_view kInvalidCredentials = "invalid credentials";
inline constexpr std::string_view kUnknownTarget = "unknown TargetCompID";
inline constexpr std::string_view kAlreadyLoggedOn = "already logged on";
inline constexpr std::string_view kBadHeartbeat = "HeartBtInt not accepted";
inline constexpr std::string_view kBusy = "exchange busy";
inline constexpr std::string_view kElsewhere = "account in use elsewhere";
inline constexpr std::string_view kAccountClosed = "account closed";
inline constexpr std::string_view kRateLimit = "rate limit exceeded";
inline constexpr std::string_view kTooFarBehind = "market data too far behind";
inline constexpr std::string_view kRestarting = "gateway restarting";

}  // namespace dse::gateway::fix
