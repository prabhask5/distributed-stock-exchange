#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/api/floor.hpp"
#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/api/world.hpp"
#include "dse/gateway/books.hpp"
#include "dse/gateway/fix_server.hpp"
#include "dse/gateway/http.hpp"
#include "dse/gateway/sessions.hpp"
#include "dse/wire/rpc.hpp"

/// The WebSocket of the public API in the gateway's core (§ Web API): who is
/// connected, what each is subscribed to, and what the books tell them.
namespace dse::gateway::api {

/// How the core reaches the connections: `HttpServer`, or a test.
class WsSender {
 public:
  WsSender() = default;
  WsSender(const WsSender&) = delete;
  WsSender& operator=(const WsSender&) = delete;
  WsSender(WsSender&&) = delete;
  WsSender& operator=(WsSender&&) = delete;
  virtual ~WsSender() = default;

  virtual void send(WsId connection, std::string text) = 0;
  virtual void close(WsId connection, std::string text) = 0;
  virtual void subscribe(WsId connection, std::string topic) = 0;
  virtual void unsubscribe(WsId connection, std::string topic) = 0;
  virtual void broadcast(std::string topic, std::string text) = 0;
  /// Whether what was broadcast before has yet to go out: what can wait, should.
  [[nodiscard]] virtual bool behind() const = 0;
};

/// What the core knows of the markets, for the subscriptions.
class WsMarket {
 public:
  WsMarket() = default;
  WsMarket(const WsMarket&) = delete;
  WsMarket& operator=(const WsMarket&) = delete;
  WsMarket(WsMarket&&) = delete;
  WsMarket& operator=(WsMarket&&) = delete;
  virtual ~WsMarket() = default;

  /// Whether the exchange lists the symbol.
  [[nodiscard]] virtual bool listed(std::string_view symbol) const = 0;
  /// Its book; null or not whole while there is none to show.
  [[nodiscard]] virtual const Book* book(std::string_view symbol) const = 0;
  /// The name of a market; empty for one the gateway does not know.
  [[nodiscard]] virtual std::string market_name(std::uint16_t market_id) const = 0;
  [[nodiscard]] virtual const Books& books() const = 0;
  [[nodiscard]] virtual bool has_market(std::string_view name) const = 0;
  /// When the market's schedule ends `phase`, which it is in now, in Unix nanoseconds; 0 when the
  /// schedule has it in another.
  [[nodiscard]] virtual std::int64_t ends(std::uint16_t market_id, wire::Phase phase) const = 0;
};

/// What the WebSocket needs to know whose a connection is and to trade for
/// it. Without `sessions` no connection has an account: the public
/// channels are all there is.
struct WsAccounts {
  /// The same session API as a FIX session's (§ Gateway).
  Sessions* sessions = nullptr;
  /// The data service, for whose a cookie or a token is.
  fix::Asker* asker = nullptr;
  /// What session cookies are signed with (`WebOptions::session_secret`).
  std::string session_secret;
  /// The origins a browser's cookie is believed from.
  std::vector<std::string> allowed_origins;
  /// A question to the data service that has no answer after this long has none.
  std::int64_t patience = 5'000'000'000;
  /// Connections one address may have (§ Security).
  std::size_t connections_per_address = 20;
  /// Connections in all.
  std::size_t connections_in_all = 10'000;
  /// This gateway's name, which a `pong` says.
  std::string gateway;
  /// Proxies that are believed about where a connection comes from
  /// (`WebOptions::trusted_proxies`): behind one, every client has the
  /// proxy's address, and an address's limit would be everyone's.
  std::vector<std::string> trusted_proxies;
};

/// Subscriptions a connection may have at a time (§ Web API): the website follows the price of
/// every company there can be, and what is on the screen.
inline constexpr std::size_t kMaxSubscriptions = 256;
/// Connections one account may have (§ Security).
inline constexpr std::size_t kMaxConnectionsPerAccount = 5;
/// Messages about the account that wait while the connection's account is
/// being found; one more is refused.
inline constexpr std::size_t kMaxHeldMessages = 16;
/// The levels of each side of a book a snapshot has unless asked otherwise, and at most.
inline constexpr std::size_t kDefaultDepth = 10;
inline constexpr std::size_t kMaxDepth = 50;

/// Single-threaded, like the rest of the core. It is the books' listener:
/// what happens to a book is written once and broadcast to whoever
/// subscribed (§ Performance).
///
/// A subscription to `book:SYM` starts with a `book.snapshot` to the depth
/// asked for and goes on with `book.update`s, numbered one after another
/// for the symbol; an update has every level that changed, at any depth.
/// When the gateway's own book is made anew (it had lost updates), or a
/// client had fallen behind, a snapshot is sent again: its `seq` is then
/// not the next one, which is how a client knows to start from it.
///
/// `candles:SYM:INTERVAL` is the candle of the interval that is being made
/// (1, 60, 300 or 3600 seconds, counted from the Unix epoch as the data
/// service counts them), from the prints this gateway has seen since it
/// started: sent when a subscription starts, if there is one, and whenever a
/// print changes it. Candles that are over are the data service's
/// (`GET /api/v1/candles`).
///
/// `floor:SYM` and `floor:*` are what each simulated firm, and people together, traded in each
/// second (`Floor`): the last five minutes at once, then a second at a time. `floor` is what goes
/// on there in words. All of it is what the data service pushed to this gateway.
///
/// `market:NAME` is the market's phase, at once and whenever it changes, and that of each symbol
/// that is held back by itself: a pause or a halt, and again when it trades with the rest.
///
/// A connection whose upgrade request showed a session cookie (from an
/// allowed origin) or an API token is a session of that account, like a
/// FIX session (`Sessions`): its order messages go through the same checks,
/// every execution report of the account comes to it as `exec`, and a
/// subscription to `account` is told the account's cash, buying power and
/// positions whenever they change. Until the data service has said whose
/// the connection is, what it sends about the account waits. When the
/// session ends other than by the client's doing, the connection is told
/// `kick` and closed.
class WebSocketApi final : public BookEvents {
 public:
  WebSocketApi(WsSender& sender, const WsMarket& market, WsAccounts accounts = {});
  WebSocketApi(const WebSocketApi&) = delete;
  WebSocketApi& operator=(const WebSocketApi&) = delete;
  WebSocketApi(WebSocketApi&&) = delete;
  WebSocketApi& operator=(WebSocketApi&&) = delete;
  ~WebSocketApi() override;

  void opened(const WsOpened& connection);
  void message(WsId connection, std::string_view text);
  void closed(WsId connection);
  /// The connection had not been sent everything and has room again.
  void caught_up(WsId connection);
  /// An answer of the data service. False when it is to no question of this.
  bool on_reply(const wire::ServiceReply& reply);
  /// The time, in Unix nanoseconds: told every turn, before anything else
  /// of that turn. Questions without an answer are given up.
  void tick(std::int64_t now);
  /// The end of a turn of the gateway's thread: what the books did in it
  /// goes out now. A book's changes are one `book.update` for the turn, each
  /// price as it stood at the end of it, and a candle that prints changed is
  /// sent once, as it is now. While the sender is behind they wait, and what
  /// changes meanwhile joins them.
  void flush();
  /// The gateway is stopping (§ Deployment): every connection is told `kick`
  /// with `reconnect` and closed, as is whoever connects from now on, and
  /// the accounts are let go.
  void drain();

  // BookEvents
  void updated(const Book& book, const wire::MarketDataUpdate& update) override;
  void replaced(const Book& book) override;

  /// What is known of the world, which the gateway tells it; and a headline, which those who
  /// follow the world are told of.
  [[nodiscard]] World& world() noexcept;
  void headline(const wire::Headline& headline);
  /// What the simulated traders do, for the gateway to keep up.
  [[nodiscard]] Floor& floor() noexcept;

  [[nodiscard]] std::size_t connections() const noexcept;
  /// Connections that are a session of an account.
  [[nodiscard]] std::size_t signed_in() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway::api
