#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/books.hpp"
#include "dse/gateway/http.hpp"

/// The WebSocket of the public API in the gateway's core (spec 08): who is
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
  [[nodiscard]] virtual bool has_market(std::string_view name) const = 0;
};

/// Subscriptions a connection may have at a time (spec 08).
inline constexpr std::size_t kMaxSubscriptions = 64;
/// Connections one address may have (spec 13).
inline constexpr std::size_t kMaxConnectionsPerAddress = 20;
/// The levels of each side of a book a snapshot has unless asked otherwise, and at most.
inline constexpr std::size_t kDefaultDepth = 10;
inline constexpr std::size_t kMaxDepth = 50;

/// Single-threaded, like the rest of the core. It is the books' listener:
/// what happens to a book is written once and broadcast to whoever
/// subscribed (spec 11).
///
/// A subscription to `book:SYM` starts with a `book.snapshot` to the depth
/// asked for and goes on with `book.update`s, numbered one after another
/// for the symbol; an update has every level that changed, at any depth.
/// When the gateway's own book is made anew (it had lost updates), or a
/// client had fallen behind, a snapshot is sent again: its `seq` is then
/// not the next one, which is how a client knows to start from it.
class WebSocketApi final : public BookEvents {
 public:
  WebSocketApi(WsSender& sender, const WsMarket& market);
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

  // BookEvents
  void updated(const Book& book, const wire::MarketDataUpdate& update) override;
  void replaced(const Book& book) override;

  [[nodiscard]] std::size_t connections() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

/// A time as the API writes it: RFC 3339 in UTC with microseconds.
[[nodiscard]] std::string time_text(std::int64_t unix_nanoseconds);

}  // namespace dse::gateway::api
