#include "dse/gateway/api/stream.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dse/gateway/api/reference.hpp"

namespace dse::gateway::api {
namespace {

/// A channel a client names, taken apart.
struct Channel {
  enum class Kind : std::uint8_t { book, trades, stats, market, account, candles };
  Kind kind = Kind::book;
  /// The symbol, or the market's name.
  std::string name;
  std::size_t depth = kDefaultDepth;
  /// What it is to the sender: without the depth, which is the subscriber's own.
  std::string topic;
};

[[nodiscard]] std::optional<Channel> parse(std::string_view text) {
  const auto colon = text.find(':');
  const std::string_view kind = text.substr(0, colon);
  std::string_view rest =
      colon == std::string_view::npos ? std::string_view{} : text.substr(colon + 1);
  Channel channel;
  if (kind == "account" && colon == std::string_view::npos) {
    channel.kind = Channel::Kind::account;
    channel.topic = "account";
    return channel;
  }
  if (rest.empty()) {
    return std::nullopt;
  }
  if (kind == "book") {
    channel.kind = Channel::Kind::book;
    if (const auto second = rest.find(':'); second != std::string_view::npos) {
      const std::string_view depth = rest.substr(second + 1);
      const auto parsed = std::from_chars(depth.data(), depth.data() + depth.size(), channel.depth);
      if (parsed.ec != std::errc{} || parsed.ptr != depth.data() + depth.size() ||
          channel.depth == 0 || channel.depth > kMaxDepth) {
        return std::nullopt;
      }
      rest = rest.substr(0, second);
    }
  } else if (kind == "trades") {
    channel.kind = Channel::Kind::trades;
  } else if (kind == "stats") {
    channel.kind = Channel::Kind::stats;
  } else if (kind == "market") {
    channel.kind = Channel::Kind::market;
  } else if (kind == "candles") {
    channel.kind = Channel::Kind::candles;
  } else {
    return std::nullopt;
  }
  if (rest.find(':') != std::string_view::npos && channel.kind != Channel::Kind::candles) {
    return std::nullopt;
  }
  channel.name = rest;
  channel.topic = std::string{kind} + ":" + channel.name;
  return channel;
}

[[nodiscard]] Side side_of(wire::Side side) {
  return side == wire::Side::BUY ? Side::buy : Side::sell;
}

[[nodiscard]] TradeCondition condition_of(wire::TradeCondition condition) {
  switch (condition) {
    case wire::TradeCondition::REGULAR:
      return TradeCondition::regular;
    case wire::TradeCondition::OPENING_CROSS:
      return TradeCondition::opening_cross;
    case wire::TradeCondition::CLOSING_CROSS:
      return TradeCondition::closing_cross;
    case wire::TradeCondition::REOPENING_CROSS:
      return TradeCondition::reopening_cross;
  }
  return TradeCondition::regular;
}

[[nodiscard]] Level level_of(const BookLevel& level) {
  return {.price = price_text(level.price), .quantity = level.quantity, .orders = level.orders};
}

[[nodiscard]] Stats stats_of(const Book& book) {
  const wire::Statistics& said = book.statistics;
  const auto when_traded = [&](std::int64_t price) -> std::optional<std::string> {
    return said.last() > 0 ? std::optional{price_text(price)} : std::nullopt;
  };
  return {.v = kVersion,
          .symbol = book.symbol.c_str(),
          .last = when_traded(said.last()),
          .open = when_traded(said.open()),
          .high = when_traded(said.high()),
          .low = when_traded(said.low()),
          .previous_close = price_text(said.previous_close()),
          .volume = said.volume(),
          .lower_band = price_text(said.lower_band()),
          .upper_band = price_text(said.upper_band())};
}

[[nodiscard]] std::string error(std::optional<std::string> id, std::string_view code,
                                std::string text) {
  return write(ServerMessage{Error{
      .v = kVersion, .id = std::move(id), .code = std::string{code}, .text = std::move(text)}});
}

}  // namespace

std::string time_text(std::int64_t unix_nanoseconds) {
  using std::chrono::duration_cast;
  const std::chrono::sys_time<std::chrono::microseconds> time{
      duration_cast<std::chrono::microseconds>(std::chrono::nanoseconds{unix_nanoseconds})};
  const auto day = std::chrono::floor<std::chrono::days>(time);
  const std::chrono::year_month_day date{day};
  const std::chrono::hh_mm_ss clock{time - day};
  std::string text = "0000-00-00T00:00:00.000000Z";
  const auto put = [&text](std::size_t at, std::size_t width, std::int64_t value) {
    for (std::size_t i = width; i-- > 0;) {
      text[at + i] = static_cast<char>('0' + (value % 10));
      value /= 10;
    }
  };
  put(0, 4, static_cast<int>(date.year()));
  put(5, 2, static_cast<unsigned>(date.month()));
  put(8, 2, static_cast<unsigned>(date.day()));
  put(11, 2, clock.hours().count());
  put(14, 2, clock.minutes().count());
  put(17, 2, clock.seconds().count());
  put(20, 6, clock.subseconds().count());
  return text;
}

struct WebSocketApi::State {
  struct Subscription {
    Channel channel;
  };
  struct Connection {
    std::string address;
    /// By topic.
    std::map<std::string, Subscription, std::less<>> subscriptions;
  };

  State(WsSender& to, const WsMarket& of) : sender(&to), market(&of) {}

  /// The number the next message about the symbol's book has.
  [[nodiscard]] std::uint64_t next_seq(const std::string& symbol) { return ++seqs[symbol]; }
  [[nodiscard]] std::uint64_t last_seq(const std::string& symbol) { return seqs[symbol]; }

  [[nodiscard]] static BookSnapshot snapshot_of(const Book& book, std::size_t depth,
                                                std::uint64_t seq) {
    BookSnapshot snapshot{
        .v = kVersion, .symbol = book.symbol.c_str(), .seq = seq, .bids = {}, .asks = {}};
    for (std::size_t i = 0; i < std::min(depth, book.bids.size()); ++i) {
      snapshot.bids.push_back(level_of(book.bids[i]));
    }
    for (std::size_t i = 0; i < std::min(depth, book.asks.size()); ++i) {
      snapshot.asks.push_back(level_of(book.asks[i]));
    }
    return snapshot;
  }

  /// What a subscriber is told at once: where the thing stands now.
  void tell_now(WsId id, const Channel& channel) {
    if (channel.kind != Channel::Kind::book && channel.kind != Channel::Kind::stats) {
      return;
    }
    const Book* const book = market->book(channel.name);
    if (book == nullptr || !book->whole) {
      return;  // it is told when the book is there (`replaced`)
    }
    if (channel.kind == Channel::Kind::book) {
      sender->send(id,
                   write(ServerMessage{snapshot_of(*book, channel.depth, last_seq(channel.name))}));
    } else {
      sender->send(id, write(ServerMessage{stats_of(*book)}));
    }
  }

  void subscribe(WsId id, Connection& connection, const Subscribe& request) {
    // All of them or none: a request is one thing.
    std::vector<Channel> channels;
    for (const std::string& text : request.channels) {
      auto channel = parse(text);
      const bool known =
          channel &&
          (channel->kind == Channel::Kind::market ? market->has_market(channel->name)
           : channel->kind == Channel::Kind::account || channel->kind == Channel::Kind::candles
               ? false
               : market->listed(channel->name));
      if (!known) {
        if (channel && channel->kind == Channel::Kind::account) {
          sender->send(id, error(request.id, code::kNotSignedIn, "not signed in"));
        } else {
          sender->send(id, error(request.id, code::kUnknownChannel, "there is no channel " + text));
        }
        return;
      }
      channels.push_back(std::move(*channel));
    }
    std::size_t more = 0;
    for (const Channel& channel : channels) {
      more += connection.subscriptions.contains(channel.topic) ? 0 : 1;
    }
    if (connection.subscriptions.size() + more > kMaxSubscriptions) {
      sender->send(id, error(request.id, code::kTooManySubscriptions,
                             "a connection may have 64 subscriptions"));
      return;
    }
    sender->send(id, write(ServerMessage{Ack{.v = kVersion, .id = request.id}}));
    for (Channel& channel : channels) {
      // The snapshot first and then the subscription, in the sender's own order: every
      // update after the snapshot reaches the connection, and none from before it.
      tell_now(id, channel);
      sender->subscribe(id, channel.topic);
      const std::string topic = channel.topic;
      connection.subscriptions.insert_or_assign(topic, Subscription{.channel = std::move(channel)});
    }
  }

  void unsubscribe(WsId id, Connection& connection, const Unsubscribe& request) const {
    for (const std::string& text : request.channels) {
      const auto channel = parse(text);
      if (channel && connection.subscriptions.erase(channel->topic) != 0) {
        sender->unsubscribe(id, channel->topic);
      }
    }
    sender->send(id, write(ServerMessage{Ack{.v = kVersion, .id = request.id}}));
  }

  WsSender* sender;
  const WsMarket* market;
  std::unordered_map<WsId, Connection> connections;
  std::unordered_map<std::string, std::size_t> by_address;
  /// The number of the last message about each symbol's book.
  std::unordered_map<std::string, std::uint64_t> seqs;
};

WebSocketApi::WebSocketApi(WsSender& sender, const WsMarket& market)
    : state_(std::make_unique<State>(sender, market)) {}

WebSocketApi::~WebSocketApi() = default;

void WebSocketApi::opened(const WsOpened& connection) {
  State& state = *state_;
  std::size_t& from_address = state.by_address[connection.address];
  if (from_address >= kMaxConnectionsPerAddress) {
    state.sender->close(connection.id, error(std::nullopt, code::kTooManyConnections,
                                             "an address may have 20 connections"));
    return;
  }
  ++from_address;
  state.connections.emplace(connection.id,
                            State::Connection{.address = connection.address, .subscriptions = {}});
}

void WebSocketApi::message(WsId connection, std::string_view text) {
  State& state = *state_;
  const auto found = state.connections.find(connection);
  if (found == state.connections.end()) {
    return;
  }
  auto read_message = read(text);
  if (!read_message) {
    state.sender->send(connection, write(ServerMessage{std::move(read_message.error())}));
    return;
  }
  std::visit(
      [&](const auto& body) {
        using Body = std::remove_cvref_t<decltype(body)>;
        if constexpr (std::is_same_v<Body, Ping>) {
          state.sender->send(connection, write(ServerMessage{Pong{.v = kVersion, .id = body.id}}));
        } else if constexpr (std::is_same_v<Body, Subscribe>) {
          state.subscribe(connection, found->second, body);
        } else if constexpr (std::is_same_v<Body, Unsubscribe>) {
          state.unsubscribe(connection, found->second, body);
        } else {
          // An order: of an account, and this connection has none.
          state.sender->send(connection, error(body.id, code::kNotSignedIn, "not signed in"));
        }
      },
      *read_message);
}

void WebSocketApi::closed(WsId connection) {
  State& state = *state_;
  const auto found = state.connections.find(connection);
  if (found == state.connections.end()) {
    return;
  }
  if (const auto from = state.by_address.find(found->second.address);
      from != state.by_address.end()) {
    if (--from->second == 0) {
      state.by_address.erase(from);
    }
  }
  state.connections.erase(found);
}

void WebSocketApi::caught_up(WsId connection) {
  State& state = *state_;
  const auto found = state.connections.find(connection);
  if (found == state.connections.end()) {
    return;
  }
  // Where everything it follows stands now: what it missed is not sent after.
  for (const auto& [topic, subscription] : found->second.subscriptions) {
    state.tell_now(connection, subscription.channel);
  }
}

void WebSocketApi::updated(const Book& book, const wire::MarketDataUpdate& update) {
  State& state = *state_;
  const std::string symbol = book.symbol.c_str();
  switch (update.body()._d()) {
    case wire::MarketDataKind::LEVEL: {
      const wire::LevelChange& change = update.body().level();
      BookUpdate message{
          .v = kVersion, .symbol = symbol, .seq = state.next_seq(symbol), .bids = {}, .asks = {}};
      (change.side() == wire::Side::BUY ? message.bids : message.asks)
          .push_back({.price = price_text(change.price()),
                      .quantity = change.quantity(),
                      .orders = change.order_count()});
      state.sender->broadcast("book:" + symbol, write(ServerMessage{std::move(message)}));
      break;
    }
    case wire::MarketDataKind::TRADE_PRINT: {
      const wire::TradePrint& print = update.body().trade();
      state.sender->broadcast(
          "trades:" + symbol,
          write(ServerMessage{Trade{.v = kVersion,
                                    .symbol = symbol,
                                    .trade_id = std::to_string(print.trade_id()),
                                    .price = price_text(print.price()),
                                    .quantity = print.quantity(),
                                    .time = time_text(update.timestamp()),
                                    .aggressor = side_of(print.aggressor()),
                                    .condition = condition_of(print.condition())}}));
      break;
    }
    case wire::MarketDataKind::STATISTICS:
      state.sender->broadcast("stats:" + symbol, write(ServerMessage{stats_of(book)}));
      break;
    case wire::MarketDataKind::INDICATIVE: {
      const wire::AuctionIndicative& said = update.body().indicative();
      state.sender->broadcast(
          "stats:" + symbol,
          write(ServerMessage{Imbalance{
              .v = kVersion,
              .symbol = symbol,
              .price = said.has_price() ? std::optional{price_text(said.price())} : std::nullopt,
              .matched = said.matched_quantity(),
              .imbalance = said.imbalance_quantity(),
              .side = said.imbalance_quantity() != 0 ? std::optional{side_of(said.imbalance_side())}
                                                     : std::nullopt}}));
      break;
    }
    case wire::MarketDataKind::PHASE:
    case wire::MarketDataKind::HALT: {
      const std::string name = state.market->market_name(book.market_id);
      if (name.empty()) {
        break;
      }
      const std::int64_t until = update.body()._d() == wire::MarketDataKind::PHASE
                                     ? update.body().phase().scheduled_end()
                                     : update.body().halt().scheduled_reopen();
      state.sender->broadcast(
          "market:" + name,
          write(ServerMessage{
              PhaseChange{.v = kVersion,
                          .market = name,
                          .symbol = symbol,
                          .phase = phase_of(book.phase),
                          .until = until > 0 ? std::optional{time_text(until)} : std::nullopt}}));
      break;
    }
  }
}

void WebSocketApi::replaced(const Book& book) {
  State& state = *state_;
  const std::string symbol = book.symbol.c_str();
  // To everyone, as deep as anyone may have asked: each keeps the levels it wants.
  state.sender->broadcast(
      "book:" + symbol,
      write(ServerMessage{State::snapshot_of(book, kMaxDepth, state.next_seq(symbol))}));
  state.sender->broadcast("stats:" + symbol, write(ServerMessage{stats_of(book)}));
}

std::size_t WebSocketApi::connections() const noexcept { return state_->connections.size(); }

}  // namespace dse::gateway::api
