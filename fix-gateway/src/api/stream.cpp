#include "dse/gateway/api/stream.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/api/web.hpp"
#include "dse/gateway/rate_limit.hpp"
#include "dse/gateway/reasons.hpp"
#include "dse/gateway/risk.hpp"
#include "dse/gateway/source_address.hpp"

namespace dse::gateway::api {
namespace {

/// The candles there are, in seconds: the data service's (§ Data service).
constexpr std::array<std::uint32_t, 4> kCandleIntervals{1, 60, 300, 3600};

/// A channel a client names, taken apart.
struct Channel {
  enum class Kind : std::uint8_t {
    book,
    trades,
    stats,
    market,
    account,
    candles,
    news,
    floor,
    world,
    world_trades
  };
  Kind kind = Kind::book;
  /// The symbol, or the market's name.
  std::string name;
  std::size_t depth = kDefaultDepth;
  /// Of a candles channel: seconds.
  std::uint32_t interval = 0;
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
  if (kind == "floor" && colon == std::string_view::npos) {
    channel.kind = Channel::Kind::news;
    channel.topic = "floor";
    return channel;
  }
  if (text == "world" || text == "world:trades") {
    channel.kind = text == "world" ? Channel::Kind::world : Channel::Kind::world_trades;
    channel.topic = text;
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
  } else if (kind == "floor") {
    channel.kind = Channel::Kind::floor;
  } else {
    return std::nullopt;
  }
  if (channel.kind == Channel::Kind::candles) {
    // `SYM:INTERVAL`, the interval one of those there are candles of.
    const auto second = rest.find(':');
    if (second == std::string_view::npos) {
      return std::nullopt;
    }
    const std::string_view interval = rest.substr(second + 1);
    const auto parsed =
        std::from_chars(interval.data(), interval.data() + interval.size(), channel.interval);
    if (parsed.ec != std::errc{} || parsed.ptr != interval.data() + interval.size() ||
        std::ranges::find(kCandleIntervals, channel.interval) == kCandleIntervals.end()) {
      return std::nullopt;
    }
    channel.name = rest.substr(0, second);
    channel.topic = "candles:" + channel.name + ":" + std::to_string(channel.interval);
    return channel;
  }
  if (rest.find(':') != std::string_view::npos) {
    return std::nullopt;
  }
  channel.name = rest;
  channel.topic = std::string{kind} + ":" + channel.name;
  return channel;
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

/// A price as a client writes it: digits, with at most four decimals.
[[nodiscard]] std::optional<std::int64_t> read_price(std::string_view text) {
  const auto dot = text.find('.');
  const std::string_view whole = text.substr(0, dot);
  const std::string_view decimals =
      dot == std::string_view::npos ? std::string_view{} : text.substr(dot + 1);
  if (whole.empty() || whole.size() > 12 || decimals.size() > 4 ||
      (dot != std::string_view::npos && decimals.empty())) {
    return std::nullopt;
  }
  std::int64_t value = 0;
  const auto digit = [&value](char c) {
    if (c < '0' || c > '9') {
      return false;
    }
    value = (value * 10) + (c - '0');
    return true;
  };
  for (const char c : whole) {
    if (!digit(c)) {
      return std::nullopt;
    }
  }
  for (std::size_t i = 0; i < 4; ++i) {
    if (!digit(i < decimals.size() ? decimals[i] : '0')) {
      return std::nullopt;
    }
  }
  return value;
}

[[nodiscard]] wire::OrderType to_wire(OrderType type) {
  switch (type) {
    case OrderType::limit:
      return wire::OrderType::LIMIT;
    case OrderType::market:
      return wire::OrderType::MARKET;
    case OrderType::stop:
      return wire::OrderType::STOP;
    case OrderType::stop_limit:
      return wire::OrderType::STOP_LIMIT;
  }
  return wire::OrderType::LIMIT;
}

[[nodiscard]] wire::TimeInForce to_wire(TimeInForce time_in_force) {
  switch (time_in_force) {
    case TimeInForce::day:
      return wire::TimeInForce::DAY;
    case TimeInForce::gtc:
      return wire::TimeInForce::GOOD_TILL_CANCEL;
    case TimeInForce::at_the_open:
      return wire::TimeInForce::AT_THE_OPEN;
    case TimeInForce::ioc:
      return wire::TimeInForce::IMMEDIATE_OR_CANCEL;
    case TimeInForce::fok:
      return wire::TimeInForce::FILL_OR_KILL;
    case TimeInForce::gtd:
      return wire::TimeInForce::GOOD_TILL_DATE;
    case TimeInForce::at_the_close:
      return wire::TimeInForce::AT_THE_CLOSE;
  }
  return wire::TimeInForce::DAY;
}

[[nodiscard]] wire::SelfTradePrevention to_wire(SelfTrade self_trade) {
  switch (self_trade) {
    case SelfTrade::account:
      return wire::SelfTradePrevention::ACCOUNT_DEFAULT;
    case SelfTrade::cancel_newest:
      return wire::SelfTradePrevention::CANCEL_NEWEST;
    case SelfTrade::cancel_oldest:
      return wire::SelfTradePrevention::CANCEL_OLDEST;
    case SelfTrade::cancel_both:
      return wire::SelfTradePrevention::CANCEL_BOTH;
    case SelfTrade::decrement_and_cancel:
      return wire::SelfTradePrevention::DECREMENT_AND_CANCEL;
  }
  return wire::SelfTradePrevention::ACCOUNT_DEFAULT;
}

[[nodiscard]] bool over(wire::OrderStatus status) {
  return status != wire::OrderStatus::OPEN && status != wire::OrderStatus::PARTIALLY_FILLED;
}

[[nodiscard]] KickReason kick_of(EndReason reason) {
  switch (reason) {
    case EndReason::kicked:
      return KickReason::signed_in_elsewhere;
    case EndReason::no_account:
      return KickReason::account_closed;
    case EndReason::rate_limit:
      return KickReason::rate_limit;
    case EndReason::lease_lost:
    case EndReason::already_there:  // a FIX session's alone
      break;
  }
  return KickReason::reconnect;
}

/// A request's `id`, whichever request it is.
[[nodiscard]] const std::string& id_of(const ClientMessage& message) {
  return std::visit([](const auto& body) -> const std::string& { return body.id; }, message);
}

[[nodiscard]] bool an_order(const ClientMessage& message) {
  return !std::holds_alternative<Subscribe>(message) &&
         !std::holds_alternative<Unsubscribe>(message) && !std::holds_alternative<Ping>(message);
}

/// What is written only while somebody follows it.
[[nodiscard]] bool counts_followers(Channel::Kind kind) {
  return kind != Channel::Kind::account && kind != Channel::Kind::market;
}

/// Whether the message can only be answered once it is known whose the connection is.
[[nodiscard]] bool about_an_account(const ClientMessage& message) {
  if (const auto* const subscribe = std::get_if<Subscribe>(&message)) {
    return std::ranges::find(subscribe->channels, "account") != subscribe->channels.end();
  }
  return an_order(message);
}

}  // namespace

struct WebSocketApi::State {
  struct Subscription {
    Channel channel;
  };
  /// What a connection knows one of its numbers by: an order it placed, or a
  /// request about one that has no answer yet.
  struct Named {
    enum class Kind : std::uint8_t { order, cancel, replacement, mass_cancel };
    /// The client's name: of the order, or of the order a cancel is about.
    std::string text;
    Kind kind = Kind::order;
    /// Of an order, as it was asked for: what the gateway's own refusal of it says.
    wire::Side side = wire::Side::BUY;
    wire::OrderType type = wire::OrderType::LIMIT;
    wire::TimeInForce time_in_force = wire::TimeInForce::DAY;
    std::int64_t quantity = 0;
    std::int64_t price = 0;
    std::int64_t stop_price = 0;
  };
  /// What `Sessions` tells a connection's session.
  struct Link final : SessionSink {
    Link(State& owner, WsId connection) : state(&owner), id(connection) {}
    void ready() override { state->session_ready(id); }
    void report(const wire::ExecutionReport& report) override { state->session_report(id, report); }
    void ended(EndReason reason) override { state->session_ended(id, reason); }
    void changed() override { state->session_changed(id); }

    State* state;
    WsId id;
  };
  enum class Who : std::uint8_t {
    /// No account: the public channels only.
    nobody,
    /// The data service is asked whose its cookie or token is.
    asking,
    /// The account's session is being opened.
    opening,
    /// A session of its account.
    ready,
    /// Told `kick` and being closed: nothing more is taken from it.
    ended,
  };
  struct Connection {
    Connection(std::string from, std::int64_t now)
        : address(std::move(from)), limiter(kGuestRate, now) {}

    std::string address;
    /// By topic.
    std::map<std::string, Subscription, std::less<>> subscriptions;
    /// How fast it may send while it is not a session, whose rate is `Sessions`' to keep.
    RateLimiter limiter;
    Who who = Who::nobody;
    bool read_only = false;
    /// The session is open at `Sessions` and has not been ended by it.
    bool session_open = false;
    std::uint64_t account = 0;
    SessionId session = 0;
    std::unique_ptr<Link> link;
    /// Messages about the account that came before it was known whose the connection is.
    std::vector<std::string> held;
    std::unordered_map<std::uint64_t, Named> known;
    /// The orders by the client's names for them.
    std::unordered_map<std::string, std::uint64_t> by_name;
    std::uint64_t last_number = 0;
    std::uint64_t last_local = 0;
    /// The `account` message it was last sent.
    std::string account_sent;
  };
  /// What is done with the data service's answer to a question, or with its absence.
  using Then = std::function<void(const wire::ServiceReply*)>;
  struct Question {
    Then then;
    std::int64_t deadline = 0;
  };

  State(WsSender& to, const WsMarket& of, WsAccounts with)
      : sender(&to), market(&of), accounts(std::move(with)) {}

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

  [[nodiscard]] Connection* find(WsId id) {
    const auto found = connections.find(id);
    return found == connections.end() ? nullptr : &found->second;
  }

  void refuse(WsId id, std::optional<std::string> request, std::string_view code,
              std::string text) const {
    sender->send(id, error(std::move(request), code, std::move(text)));
  }
  void refuse(WsId id, const std::string& request, wire::RejectReason reason) const {
    refuse(id, request, reason_code(reason), std::string{reason_text(reason)});
  }

  // --- whose a connection is ---------------------------------------------------------

  void ask(wire::ServiceRequest request, Then then) {
    const std::uint64_t id = accounts.asker->ask(std::move(request));
    questions.emplace(id, Question{.then = std::move(then), .deadline = now + accounts.patience});
  }

  /// What the upgrade request showed of who it is: an API token, or a
  /// session cookie that this exchange signed, from an origin a browser's
  /// cookie is believed from (§ Web API: another site's page cannot use it).
  [[nodiscard]] std::optional<std::string> credential(const WsOpened& opened) const {
    constexpr std::string_view kBearer = "Bearer ";
    if (opened.authorization.starts_with(kBearer)) {
      return opened.authorization.substr(kBearer.size());
    }
    const auto value = cookie(opened.cookie, kSessionCookie);
    if (!value || !origin_allowed(accounts.allowed_origins, opened.origin, opened.host)) {
      return std::nullopt;
    }
    return verify_session(*value, accounts.session_secret);
  }

  void identify(WsId id, Connection& connection, const WsOpened& opened) {
    if (accounts.sessions == nullptr || accounts.asker == nullptr) {
      return;
    }
    const std::optional<std::string> secret = credential(opened);
    if (!secret || secret->empty() ||
        secret->size() >
            std::remove_cvref_t<decltype(wire::CredentialCheckRequest{}.secret())>::max_size) {
      return;
    }
    wire::CredentialCheckRequest check;
    check.kind(wire::CredentialKind::API_TOKEN);
    check.secret(secret->c_str());
    wire::ServiceRequest request;
    request.body().credential_check(check);
    connection.who = Who::asking;
    ask_for(id, request, &State::checked);
  }

  /// A question on the way to a connection's account. Without an answer the connection goes on
  /// as one that nobody can say of yet: what waits is not kept waiting, except to follow the
  /// account, and the question is asked again until there is an answer (the data service may be
  /// starting, and a connection that has nothing else to do would never be asked for again).
  void ask_for(WsId id, const wire::ServiceRequest& request,
               void (State::*then)(WsId, const wire::ServiceReply*)) {
    ask(request, [this, id, request, then](const wire::ServiceReply* reply) {
      if (reply != nullptr && reply->status() != wire::RpcStatus::RPC_BUSY) {
        (this->*then)(id, reply);
        return;
      }
      Connection* const connection = find(id);
      if (connection == nullptr || connection->who != Who::asking) {
        return;
      }
      std::erase_if(connection->held, [&](const std::string& text) {
        const auto message = read(text);
        if (message && std::holds_alternative<Subscribe>(*message)) {
          return false;
        }
        if (message) {
          refuse(id, id_of(*message), wire::RejectReason::EXCHANGE_BUSY);
        }
        return true;
      });
      ask_for(id, request, then);
    });
  }

  /// The data service has said whose the credential is.
  void checked(WsId id, const wire::ServiceReply* reply) {
    Connection* const connection = find(id);
    if (connection == nullptr || connection->who != Who::asking) {
      return;
    }
    if (reply->status() != wire::RpcStatus::RPC_OK ||
        reply->body()._d() != wire::RpcKind::CREDENTIAL_CHECK ||
        !reply->body().credential_check().valid()) {
      nobody(id, *connection);
      return;
    }
    const wire::CredentialCheckReply& said = reply->body().credential_check();
    std::size_t& of_account = by_account[said.account_id()];
    if (of_account >= kMaxConnectionsPerAccount) {
      connection->who = Who::ended;
      connection->held.clear();
      sender->close(
          id, error(std::nullopt, code::kTooManyConnections, "an account may have 5 connections"));
      return;
    }
    ++of_account;
    connection->account = said.account_id();
    connection->read_only = said.scope() == wire::TokenScope::SCOPE_READ;
    // What kind of account it is says how fast it may send (§ Security).
    wire::AccountLoadRequest load;
    load.account_id(said.account_id());
    wire::ServiceRequest request;
    request.body().account_load(load);
    ask_for(id, request, &State::open);
  }

  void open(WsId id, const wire::ServiceReply* reply) {
    Connection* const connection = find(id);
    if (connection == nullptr || connection->who != Who::asking) {
      return;
    }
    if (reply->status() != wire::RpcStatus::RPC_OK ||
        reply->body()._d() != wire::RpcKind::ACCOUNT_LOAD) {
      nobody(id, *connection);
      return;
    }
    const SessionKind kind = reply->body().account().kind() == wire::AccountKind::GUEST
                                 ? SessionKind::guest
                                 : SessionKind::web;
    connection->link = std::make_unique<Link>(*this, id);
    connection->who = Who::opening;
    connection->session_open = true;
    // `Sessions` may say `ready` or `ended` from within the call, before the session has its
    // number here: what waits is taken up after it.
    const SessionId session = accounts.sessions->open(
        {.account_id = connection->account, .kind = kind, .cancel_on_disconnect = false},
        *connection->link, now);
    connection->session = session;
    if (connection->who == Who::ready) {
      take_up(id, *connection);
    }
  }

  /// The connection has no account after all: what waited is answered so.
  void nobody(WsId id, Connection& connection) {
    forget_account(connection);
    connection.who = Who::nobody;
    take_up(id, connection);
  }

  void forget_account(Connection& connection) {
    if (connection.account == 0) {
      return;
    }
    if (const auto found = by_account.find(connection.account); found != by_account.end()) {
      if (found->second <= 1) {
        by_account.erase(found);
      } else {
        --found->second;
      }
    }
    connection.account = 0;
  }

  /// What waited until it was known whose the connection is.
  void take_up(WsId id, Connection& connection) {
    const std::vector<std::string> held = std::exchange(connection.held, {});
    for (const std::string& text : held) {
      if (connection.who == Who::ended) {
        return;
      }
      if (const auto message = read(text)) {
        handle(id, connection, *message);
      }
    }
  }

  /// The session's end at `Sessions`, when the connection is what ends it.
  void let_go(Connection& connection) const {
    if (connection.session_open) {
      connection.session_open = false;
      accounts.sessions->close(connection.session, now);
    }
  }

  void kick(WsId id, Connection& connection, KickReason reason) const {
    connection.who = Who::ended;
    connection.held.clear();
    sender->close(id, write(ServerMessage{Kick{.v = kVersion, .reason = reason}}));
  }

  // --- what `Sessions` tells ---------------------------------------------------------

  void session_ready(WsId id) {
    Connection* const connection = find(id);
    if (connection == nullptr || connection->who != Who::opening) {
      return;
    }
    connection->who = Who::ready;
    if (connection->session != 0) {
      take_up(id, *connection);
    }
  }

  void session_ended(WsId id, EndReason reason) {
    Connection* const connection = find(id);
    if (connection == nullptr) {
      return;
    }
    connection->session_open = false;
    if (connection->who != Who::ended) {
      kick(id, *connection, kick_of(reason));
    }
  }

  void session_changed(WsId id) {
    if (Connection* const connection = find(id);
        connection != nullptr && connection->who == Who::ready) {
      tell_account(id, *connection, false);
    }
  }

  static void forget(Connection& connection, std::uint64_t number) {
    const auto known = connection.known.find(number);
    if (known == connection.known.end()) {
      return;
    }
    if (const auto named = connection.by_name.find(known->second.text);
        named != connection.by_name.end() && named->second == number) {
      connection.by_name.erase(named);
    }
    connection.known.erase(known);
  }

  /// What the connection knows its numbers by, after `report`.
  static void keep_up(Connection& connection, const wire::ExecutionReport& report,
                      std::uint64_t number, std::uint64_t original) {
    switch (report.exec_type()) {
      case wire::ExecType::REPLACED:
        // The order goes on under the replacement's name.
        if (const auto known = connection.known.find(number); known != connection.known.end()) {
          known->second.kind = Named::Kind::order;
        }
        forget(connection, original);
        return;
      case wire::ExecType::CANCEL_REJECTED:
      case wire::ExecType::MASS_CANCEL_DONE:
      case wire::ExecType::REJECTED:
        forget(connection, number);
        return;
      default:
        break;
    }
    if (over(report.order_status())) {
      forget(connection, number);
      forget(connection, original);
    }
  }

  /// An execution report of the account, with the connection's own numbers
  /// where the order or the request is its own.
  void session_report(WsId id, wire::ExecutionReport report) {
    Connection* const found = find(id);
    if (found == nullptr || found->who == Who::ended ||
        report.exec_type() == wire::ExecType::ORDERS_TAKEN) {
      return;
    }
    Connection& connection = *found;
    const std::uint64_t number = report.client_order_id();
    const std::uint64_t original = report.original_client_order_id();
    const auto subject = connection.known.find(number);
    const auto before = connection.known.find(original);
    std::optional<std::string> client_id;
    std::optional<std::string> original_client_id;
    if (subject != connection.known.end()) {
      const Named& named = subject->second;
      if (!named.text.empty()) {
        client_id = named.text;
      }
      if (named.kind == Named::Kind::mass_cancel &&
          report.exec_type() == wire::ExecType::CANCEL_REJECTED) {
        // The session API refuses every request about orders alike; a mass cancel is
        // answered as one.
        report.exec_type(wire::ExecType::MASS_CANCEL_DONE);
      }
      if (report.exec_id() == 0 && report.exec_type() == wire::ExecType::REJECTED) {
        // The gateway's own refusal says what was refused, as the engine's would.
        report.side(named.side);
        report.type(named.type);
        report.time_in_force(named.time_in_force);
        report.quantity(named.quantity);
        report.price(named.price);
        report.stop_price(named.stop_price);
      }
    }
    if (before != connection.known.end() && !before->second.text.empty() &&
        client_id != before->second.text) {
      original_client_id = before->second.text;
    }
    Exec exec = exec_of(report, report.exec_id() == 0 ? ++connection.last_local : 0, now);
    exec.client_id = std::move(client_id);
    exec.original_client_id = std::move(original_client_id);
    sender->send(id, write(ServerMessage{std::move(exec)}));
    keep_up(connection, report, number, original);
    tell_account(id, connection, false);
  }

  /// The account as `Sessions` has it now, to a connection that subscribed to
  /// it: `always`, or only when it is not what the connection was last sent.
  void tell_account(WsId id, Connection& connection, bool always) const {
    if (!connection.subscriptions.contains("account")) {
      return;
    }
    const std::optional<AccountStanding> has = accounts.sessions->standing_of(connection.account);
    if (!has) {
      return;
    }
    Account account{.v = kVersion,
                    .cash = price_text(has->cash),
                    .buying_power = price_text(has->buying_power()),
                    .positions = {},
                    .borrowing_power = price_text(has->borrowing_power),
                    .margin = std::nullopt};
    if (const gateway::Standing& stands = has->standing; stands.borrowed > 0 || stands.owed > 0) {
      account.margin = Margin{.borrowed = price_text(stands.borrowed),
                              .owed = price_text(stands.owed),
                              .worth = price_text(stands.equity),
                              .needed = price_text(stands.needed())};
    }
    for (const AccountRisk::Position& position : has->positions) {
      if (position.quantity != 0 || position.reserved != 0) {
        account.positions.push_back(
            {.symbol = symbol_text(position.symbol),
             .quantity = position.quantity,
             .reserved = position.reserved,
             .average_cost = average_cost(position.quantity, position.cost)});
      }
    }
    std::ranges::sort(account.positions, {}, &Position::symbol);
    std::string text = write(ServerMessage{std::move(account)});
    if (!always && text == connection.account_sent) {
      return;
    }
    connection.account_sent = text;
    sender->send(id, std::move(text));
  }

  // --- what a client asks ------------------------------------------------------------

  /// What a subscriber is told at once: where the thing stands now.
  void tell_now(WsId id, Connection& connection, const Channel& channel) {
    if (channel.kind == Channel::Kind::account) {
      tell_account(id, connection, true);
      return;
    }
    if (channel.kind == Channel::Kind::candles) {
      // The candle that is being made, if a print has begun one.
      const auto making = candles.find(channel.name);
      if (making == candles.end()) {
        return;
      }
      for (std::size_t i = 0; i < kCandleIntervals.size(); ++i) {
        if (kCandleIntervals.at(i) == channel.interval && making->second.at(i).any) {
          sender->send(id, candle_text(channel.name, channel.interval, making->second.at(i)));
        }
      }
      return;
    }
    if (channel.kind == Channel::Kind::market) {
      if (const auto known = phases.find(channel.name); known != phases.end()) {
        sender->send(id, phase_text(channel.name, std::nullopt, known->second));
        for (const auto& [symbol, its] : held_back) {
          if (its.market_id == known->second.market_id) {
            sender->send(id, phase_text(channel.name, symbol, its));
          }
        }
      }
      return;
    }
    if (channel.kind == Channel::Kind::news) {
      sender->send(id, write(ServerMessage{floor.news()}));
      return;
    }
    if (channel.kind == Channel::Kind::world) {
      sender->send(id, write(ServerMessage{world.snapshot(market->books())}));
      return;
    }
    if (channel.kind == Channel::Kind::world_trades) {
      return;  // from the next second on
    }
    if (channel.kind == Channel::Kind::floor) {
      if (floor.last() != 0) {
        sender->send(id, write(ServerMessage{floor.snapshot(channel.name)}));
      }
      return;
    }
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

  /// A phase and when it is to end, 0 when nothing says.
  struct Standing {
    std::uint16_t market_id = 0;
    Phase phase = Phase::closed;
    std::int64_t until = 0;
    friend bool operator==(const Standing&, const Standing&) = default;
  };

  static std::string phase_text(std::string market_name, std::optional<std::string> symbol,
                                const Standing& standing) {
    return write(ServerMessage{PhaseChange{
        .v = kVersion,
        .market = std::move(market_name),
        .symbol = std::move(symbol),
        .phase = standing.phase,
        .until = standing.until > 0 ? std::optional{time_text(standing.until)} : std::nullopt}});
  }

  /// What the book says of its market's phase and of its symbol's own, to those who follow the
  /// market, if it is news. `ends` is when the market's phase does, 0 when the book was not told.
  void tell_phase(const Book& book, std::int64_t ends) {
    const std::string name = market->market_name(book.market_id);
    if (name.empty()) {
      return;
    }
    const std::string topic = "market:" + name;
    const auto [known, is_new] = phases.try_emplace(name);
    Standing said{.market_id = book.market_id, .phase = phase_of(book.phase), .until = ends};
    if (ends == 0) {
      said.until = !is_new && known->second.phase == said.phase
                       ? known->second.until
                       : market->ends(book.market_id, book.phase);
    }
    if (is_new || known->second != said) {
      known->second = said;
      sender->broadcast(topic, phase_text(name, std::nullopt, said));
    }
    const std::string symbol = book.symbol.c_str();
    const auto own = held_back.find(symbol);
    if (book.halt == wire::HaltReason::NOT_HALTED) {
      if (own != held_back.end()) {
        held_back.erase(own);
        sender->broadcast(topic, phase_text(name, symbol, said));
      }
      return;
    }
    const Standing its{
        .market_id = book.market_id, .phase = phase_of(book), .until = book.reopens_at};
    if (own == held_back.end() || own->second != its) {
      held_back.insert_or_assign(symbol, its);
      sender->broadcast(topic, phase_text(name, symbol, its));
    }
  }

  void subscribe(WsId id, Connection& connection, const Subscribe& request) {
    // All of them or none: a request is one thing.
    std::vector<Channel> channels;
    for (const std::string& text : request.channels) {
      auto channel = parse(text);
      bool known = false;
      if (channel) {
        switch (channel->kind) {
          case Channel::Kind::market:
            known = market->has_market(channel->name);
            break;
          case Channel::Kind::account:
            known = connection.who == Who::ready;
            break;
          case Channel::Kind::news:
          case Channel::Kind::world:
          case Channel::Kind::world_trades:
            known = true;
            break;
          case Channel::Kind::floor:
            known = channel->name == kEverySymbol || market->listed(channel->name);
            break;
          case Channel::Kind::candles:
          case Channel::Kind::book:
          case Channel::Kind::trades:
          case Channel::Kind::stats:
            known = market->listed(channel->name);
            break;
        }
      }
      if (!known) {
        if (channel && channel->kind == Channel::Kind::account) {
          refuse(id, request.id, code::kNotSignedIn, "not signed in");
        } else {
          refuse(id, request.id, code::kUnknownChannel, "there is no channel " + text);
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
      refuse(id, request.id, code::kTooManySubscriptions,
             "a connection may have 256 subscriptions");
      return;
    }
    sender->send(id, write(ServerMessage{Ack{.v = kVersion, .id = request.id}}));
    for (Channel& channel : channels) {
      const std::string topic = channel.topic;
      const bool broadcast = channel.kind != Channel::Kind::account;
      if (counts_followers(channel.kind) && !connection.subscriptions.contains(topic)) {
        ++followers[topic];
      }
      const Channel& kept =
          connection.subscriptions
              .insert_or_assign(topic, Subscription{.channel = std::move(channel)})
              .first->second.channel;
      // The snapshot first and then the subscription, in the sender's own order: every
      // update after the snapshot reaches the connection, and none from before it.
      tell_now(id, connection, kept);
      if (broadcast) {
        // The account is the connection's own: it is sent to it, not broadcast.
        sender->subscribe(id, topic);
      }
    }
  }

  void unsubscribe(WsId id, Connection& connection, const Unsubscribe& request) {
    for (const std::string& text : request.channels) {
      const auto channel = parse(text);
      if (channel && connection.subscriptions.erase(channel->topic) != 0 &&
          channel->kind != Channel::Kind::account) {
        sender->unsubscribe(id, channel->topic);
        if (counts_followers(channel->kind)) {
          unfollow(channel->topic);
        }
      }
    }
    sender->send(id, write(ServerMessage{Ack{.v = kVersion, .id = request.id}}));
  }

  /// A price a request may or must have. False when it was answered as unreadable.
  [[nodiscard]] bool price_of(WsId id, const std::string& request,
                              const std::optional<std::string>& text, bool needed,
                              std::string_view what, std::int64_t& price) const {
    if (!text) {
      if (needed) {
        refuse(id, request, code::kBadMessage, "the order needs a " + std::string{what});
      }
      return !needed;
    }
    const auto read_value = read_price(*text);
    if (!read_value || *read_value <= 0) {
      refuse(id, request, code::kBadMessage,
             std::string{what} + " is a positive number with at most four decimals");
      return false;
    }
    price = *read_value;
    return true;
  }

  /// The number of the next order or request of the connection, known by `named`.
  static std::uint64_t remember(Connection& connection, Named named) {
    const std::uint64_t number = ++connection.last_number;
    if (named.kind == Named::Kind::order || named.kind == Named::Kind::replacement) {
      connection.by_name.insert_or_assign(named.text, number);
    }
    connection.known.insert_or_assign(number, std::move(named));
    return number;
  }

  /// The order a cancel or a replacement names. False when it was answered:
  /// both ways of naming it or neither, an exchange's id that is no number,
  /// a name the connection has no open order by.
  [[nodiscard]] bool target(WsId id, const Connection& connection, const std::string& request,
                            const std::optional<std::string>& order_id,
                            const std::optional<std::string>& client_id, std::uint64_t& number,
                            std::uint64_t& exchange_id) const {
    if (order_id.has_value() == client_id.has_value()) {
      refuse(id, request, code::kBadMessage, "one of order_id and client_id says which order");
      return false;
    }
    if (client_id) {
      const auto named = connection.by_name.find(*client_id);
      const auto known = named == connection.by_name.end() ? connection.known.end()
                                                           : connection.known.find(named->second);
      if (known == connection.known.end() || known->second.kind != Named::Kind::order) {
        refuse(id, request, wire::RejectReason::UNKNOWN_ORDER);
        return false;
      }
      number = named->second;
      return true;
    }
    const char* const end = order_id->data() + order_id->size();
    const auto parsed = std::from_chars(order_id->data(), end, exchange_id);
    if (parsed.ec != std::errc{} || parsed.ptr != end || exchange_id == 0) {
      refuse(id, request, code::kBadMessage, "order_id is the exchange's number of the order");
      return false;
    }
    return true;
  }

  /// A name for an order: 1 to 32 characters, and of no order the connection has open.
  [[nodiscard]] bool fresh(WsId id, const Connection& connection, const std::string& request,
                           const std::string& name) const {
    if (name.empty() || name.size() > kMaxNameBytes) {
      refuse(id, request, code::kBadMessage, "client_id has 1 to 32 characters");
      return false;
    }
    if (connection.by_name.contains(name)) {
      refuse(id, request, wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID);
      return false;
    }
    return true;
  }

  void ack(WsId id, const std::string& request) const {
    sender->send(id, write(ServerMessage{Ack{.v = kVersion, .id = request}}));
  }

  void order(WsId id, Connection& connection, const OrderNew& asked) const {
    const std::string& name = asked.client_id ? *asked.client_id : asked.id;
    if (!fresh(id, connection, asked.id, name)) {
      return;
    }
    if (asked.symbol.empty() || asked.symbol.size() > kMaxSymbolBytes) {
      refuse(id, asked.id, wire::RejectReason::UNKNOWN_SYMBOL);
      return;
    }
    const bool limit =
        asked.order_type == OrderType::limit || asked.order_type == OrderType::stop_limit;
    const bool stop =
        asked.order_type == OrderType::stop || asked.order_type == OrderType::stop_limit;
    const bool dated = asked.time_in_force == TimeInForce::gtd;
    std::int64_t price = 0;
    std::int64_t stop_price = 0;
    if ((asked.price && !limit) || (asked.stop_price && !stop) || (asked.expire_time && !dated)) {
      refuse(id, asked.id, code::kBadMessage,
             "price is of a limit order, stop_price of a stop order, expire_time of gtd");
      return;
    }
    if (!price_of(id, asked.id, asked.price, limit, "price", price) ||
        !price_of(id, asked.id, asked.stop_price, stop, "stop_price", stop_price)) {
      return;
    }
    const std::optional<std::int64_t> expires =
        asked.expire_time ? read_time(*asked.expire_time) : std::nullopt;
    if (dated && !expires) {
      refuse(id, asked.id, code::kBadMessage,
             "a gtd order needs expire_time, as 2026-12-02T21:00:00Z");
      return;
    }
    if (asked.display &&
        (asked.order_type != OrderType::limit || asked.all_or_none.value_or(false))) {
      refuse(id, asked.id, code::kBadMessage,
             "display is of a limit order that is not all or none");
      return;
    }
    if (asked.display_quantity.has_value() != (asked.display == Display::iceberg)) {
      refuse(id, asked.id, code::kBadMessage,
             "an iceberg needs display_quantity, and no other order");
      return;
    }
    wire::OrderNew body;
    body.symbol(asked.symbol.c_str());
    body.side(asked.side == Side::buy ? wire::Side::BUY : wire::Side::SELL);
    body.type(to_wire(asked.order_type));
    body.time_in_force(to_wire(asked.time_in_force));
    body.price(price);
    body.stop_price(stop_price);
    body.quantity(asked.quantity);
    body.self_trade_prevention(to_wire(asked.self_trade.value_or(SelfTrade::account)));
    body.expire_time(expires.value_or(0));
    body.all_or_none(asked.all_or_none.value_or(false));
    if (asked.display) {
      body.display(static_cast<wire::OrderDisplay>(static_cast<std::uint32_t>(*asked.display) + 1));
      body.display_quantity(asked.display_quantity.value_or(0));
    }
    body.client_order_id(remember(connection, {.text = name,
                                               .kind = Named::Kind::order,
                                               .side = body.side(),
                                               .type = body.type(),
                                               .time_in_force = body.time_in_force(),
                                               .quantity = body.quantity(),
                                               .price = price,
                                               .stop_price = stop_price}));
    // Taken: what becomes of it, the gateway's own refusal too, is told as `exec`.
    ack(id, asked.id);
    accounts.sessions->submit(connection.session, body, now, asked.borrow.value_or(false));
  }

  void order(WsId id, Connection& connection, const OrderCancel& asked) const {
    std::uint64_t number = 0;
    std::uint64_t exchange_id = 0;
    if (!target(id, connection, asked.id, asked.order_id, asked.client_id, number, exchange_id)) {
      return;
    }
    wire::OrderCancel body;
    body.original_client_order_id(number);
    body.order_id(exchange_id);
    body.client_order_id(remember(connection, {.text = asked.client_id.value_or(std::string{}),
                                               .kind = Named::Kind::cancel}));
    ack(id, asked.id);
    accounts.sessions->cancel(connection.session, body, now);
  }

  void order(WsId id, Connection& connection, const OrderReplace& asked) const {
    std::uint64_t number = 0;
    std::uint64_t exchange_id = 0;
    if (!target(id, connection, asked.id, asked.order_id, asked.client_id, number, exchange_id)) {
      return;
    }
    const std::string& name = asked.new_client_id ? *asked.new_client_id : asked.id;
    if (!fresh(id, connection, asked.id, name)) {
      return;
    }
    std::int64_t price = 0;
    std::int64_t stop_price = 0;
    if (!price_of(id, asked.id, asked.price, false, "price", price) ||
        !price_of(id, asked.id, asked.stop_price, false, "stop_price", stop_price)) {
      return;
    }
    // What the order will be if the replacement is made: its own side and kind when the
    // connection knows them, the new quantity and prices.
    Named becomes;
    if (const auto known = connection.known.find(number); known != connection.known.end()) {
      becomes = known->second;
    }
    becomes.text = name;
    becomes.kind = Named::Kind::replacement;
    becomes.quantity = asked.quantity;
    becomes.price = price;
    becomes.stop_price = stop_price;
    wire::OrderReplace body;
    body.original_client_order_id(number);
    body.order_id(exchange_id);
    body.price(price);
    body.stop_price(stop_price);
    body.quantity(asked.quantity);
    body.client_order_id(remember(connection, std::move(becomes)));
    ack(id, asked.id);
    accounts.sessions->replace(connection.session, body, now);
  }

  void order(WsId id, Connection& connection, const OrderMassCancel& asked) const {
    if (asked.symbol && (asked.symbol->empty() || asked.symbol->size() > kMaxSymbolBytes)) {
      refuse(id, asked.id, wire::RejectReason::UNKNOWN_SYMBOL);
      return;
    }
    wire::OrderMassCancel body;
    body.scope(asked.symbol ? wire::MassCancelScope::SYMBOL_ORDERS
                            : wire::MassCancelScope::ALL_ORDERS);
    body.symbol(asked.symbol.value_or(std::string{}).c_str());
    body.client_order_id(remember(connection, {.text = {}, .kind = Named::Kind::mass_cancel}));
    ack(id, asked.id);
    accounts.sessions->mass_cancel(connection.session, body, now);
  }

  void handle(WsId id, Connection& connection, const ClientMessage& message) {
    if (id_of(message).size() > kMaxIdBytes) {
      refuse(id, std::nullopt, code::kBadMessage, "an id has at most 64 characters");
      return;
    }
    std::visit(
        [&](const auto& body) {
          using Body = std::remove_cvref_t<decltype(body)>;
          if constexpr (std::is_same_v<Body, Ping>) {
            sender->send(
                id, write(ServerMessage{Pong{.v = kVersion,
                                             .id = body.id,
                                             .gateway = accounts.gateway.empty()
                                                            ? std::nullopt
                                                            : std::optional{accounts.gateway}}}));
          } else if constexpr (std::is_same_v<Body, Subscribe>) {
            subscribe(id, connection, body);
          } else if constexpr (std::is_same_v<Body, Unsubscribe>) {
            unsubscribe(id, connection, body);
          } else if (connection.who != Who::ready) {
            // An order: of an account, and this connection has none.
            refuse(id, body.id, code::kNotSignedIn, "not signed in");
          } else if (connection.read_only) {
            refuse(id, body.id, code::kReadOnly, "the token may read, not trade");
          } else {
            order(id, connection, body);
          }
        },
        message);
  }

  static constexpr std::size_t kMaxIdBytes = 64;
  static constexpr std::size_t kMaxNameBytes = 32;
  static constexpr std::size_t kMaxSymbolBytes = 8;

  WsSender* sender;
  const WsMarket* market;
  WsAccounts accounts;
  SourceAddress proxies{accounts.trusted_proxies};
  std::int64_t now = 0;
  bool draining = false;
  std::unordered_map<WsId, Connection> connections;
  std::unordered_map<std::string, std::size_t> by_address;
  std::unordered_map<std::uint64_t, std::size_t> by_account;
  std::unordered_map<std::uint64_t, Question> questions;
  /// The number of the last message about each symbol's book.
  std::unordered_map<std::string, std::uint64_t> seqs;
  /// The markets' phases as last told, by name, and the symbols that are paused or halted.
  std::map<std::string, Standing> phases;
  std::map<std::string, Standing> held_back;
  /// What each book did in this turn, not sent yet: the prices that changed, each as it is
  /// now, in the order they first changed.
  struct Changes {
    std::vector<Level> bids;
    std::vector<Level> asks;
  };
  std::map<std::string, Changes, std::less<>> pending;
  /// The candle of each interval that a symbol's prints are making.
  struct Making {
    std::int64_t start = 0;
    std::int64_t open = 0;
    std::int64_t high = 0;
    std::int64_t low = 0;
    std::int64_t close = 0;
    std::int64_t volume = 0;
    bool any = false;
    /// A print changed it in this turn.
    bool changed = false;
  };
  std::map<std::string, std::array<Making, kCandleIntervals.size()>, std::less<>> candles;
  Floor floor;
  World world;
  /// The news of the floor as last sent.
  std::string news_sent;
  /// How many connections follow each channel (`counts_followers`): one nobody follows is not
  /// written, and with nobody there most of what the exchange does is none of a gateway's work.
  std::unordered_map<std::string, std::size_t> followers;

  [[nodiscard]] static std::string candle_text(const std::string& symbol, std::uint32_t interval,
                                               const Making& candle) {
    return write(ServerMessage{Candle{.v = kVersion,
                                      .symbol = symbol,
                                      .interval = interval,
                                      .time = time_text(candle.start),
                                      .open = price_text(candle.open),
                                      .high = price_text(candle.high),
                                      .low = price_text(candle.low),
                                      .close = price_text(candle.close),
                                      .volume = candle.volume}});
  }

  /// A print of `quantity` at `price` and `time`: into the candle of every interval.
  void print(const std::string& symbol, std::int64_t time, std::int64_t price,
             std::int64_t quantity) {
    auto& making = candles[symbol];
    for (std::size_t i = 0; i < kCandleIntervals.size(); ++i) {
      constexpr std::int64_t kSecond = 1'000'000'000;
      const std::int64_t length = kCandleIntervals.at(i) * kSecond;
      const std::int64_t start = time - (time % length);
      Making& candle = making.at(i);
      if (!candle.any || candle.start != start) {
        candle = {.start = start, .open = price, .high = price, .low = price};
      }
      candle.any = true;
      candle.changed = true;
      candle.high = std::max(candle.high, price);
      candle.low = std::min(candle.low, price);
      candle.close = price;
      candle.volume += quantity;
    }
  }

  /// The seconds of the floor that are due, to those who look at it.
  void tell_floor() {
    constexpr std::int64_t kSecond = 1'000'000'000;
    while (floor.turn(now / kSecond)) {
      for (const auto& [topic, count] : followers) {
        constexpr std::string_view kFloorTopic = "floor:";
        if (topic.starts_with(kFloorTopic)) {
          sender->broadcast(topic, write(ServerMessage{floor.update(
                                       std::string_view{topic}.substr(kFloorTopic.size()))}));
        }
      }
      if (followers.contains("floor")) {
        if (std::string text = write(ServerMessage{floor.news()}); text != news_sent) {
          news_sent = text;
          sender->broadcast("floor", std::move(text));
        }
      }
      // It is worked out every second all the same: the mood and the prices go on.
      const WorldUpdate update = world.update(floor.last(), market->books());
      if (followers.contains("world")) {
        sender->broadcast("world", write(ServerMessage{update}));
      }
      if (followers.contains("world:trades")) {
        sender->broadcast("world:trades", write(ServerMessage{world.trades(floor.last())}));
      }
    }
  }

  void tell_stats(const std::string& symbol, const Book& book) const {
    if (std::string topic = "stats:" + symbol; followers.contains(topic)) {
      sender->broadcast(std::move(topic), write(ServerMessage{stats_of(book)}));
    }
  }

  void unfollow(const std::string& topic) {
    if (const auto found = followers.find(topic); found != followers.end()) {
      if (found->second <= 1) {
        followers.erase(found);
      } else {
        --found->second;
      }
    }
  }
};

WebSocketApi::WebSocketApi(WsSender& sender, const WsMarket& market, WsAccounts accounts)
    : state_(std::make_unique<State>(sender, market, std::move(accounts))) {}

WebSocketApi::~WebSocketApi() {
  // The sessions end as if their clients had gone.
  for (auto& [id, connection] : state_->connections) {
    state_->let_go(connection);
  }
}

void WebSocketApi::opened(const WsOpened& connection) {
  State& state = *state_;
  if (state.draining) {
    state.sender->close(connection.id,
                        write(ServerMessage{Kick{.v = kVersion, .reason = KickReason::reconnect}}));
    return;
  }
  const std::string address =
      limit_key(state.proxies.visitor(connection.address, connection.forwarded_for));
  if (state.connections.size() >= state.accounts.connections_in_all) {
    state.sender->close(connection.id, error(std::nullopt, code::kTooManyConnections,
                                             "the exchange has all the connections it takes"));
    return;
  }
  std::size_t& from_address = state.by_address[address];
  if (from_address >= state.accounts.connections_per_address) {
    state.sender->close(
        connection.id,
        error(std::nullopt, code::kTooManyConnections,
              "an address may have " + std::to_string(state.accounts.connections_per_address) +
                  " connections"));
    return;
  }
  ++from_address;
  const auto made = state.connections.try_emplace(connection.id, address, state.now).first;
  state.identify(connection.id, made->second, connection);
}

void WebSocketApi::message(WsId connection, std::string_view text) {
  State& state = *state_;
  State::Connection* const found = state.find(connection);
  if (found == nullptr || found->who == State::Who::ended) {
    return;
  }
  auto read_message = read(text);
  // Every message counts against the rate of whoever sends it (§ Security). A session's orders
  // are counted by `Sessions`, which refuses them itself; everything else is counted here.
  const bool session = found->who == State::Who::ready;
  if (!session || !read_message || !an_order(*read_message)) {
    bool allowed = false;
    if (session) {
      allowed = state.accounts.sessions->counted(found->session, state.now);
    } else {
      const RateLimiter::Verdict verdict = found->limiter.message(state.now);
      if (verdict == RateLimiter::Verdict::log_out) {
        state.kick(connection, *found, KickReason::rate_limit);
        return;
      }
      allowed = verdict == RateLimiter::Verdict::allowed;
    }
    if (found->who == State::Who::ended) {
      return;  // it kept at it, and was told so
    }
    if (!allowed) {
      state.refuse(connection, read_message ? std::optional{id_of(*read_message)} : std::nullopt,
                   code::kRateLimit, "rate limit exceeded");
      return;
    }
  }
  if (!read_message) {
    state.sender->send(connection, write(ServerMessage{std::move(read_message.error())}));
    return;
  }
  const bool waiting = found->who == State::Who::asking || found->who == State::Who::opening;
  if (waiting && about_an_account(*read_message)) {
    if (found->held.size() >= kMaxHeldMessages) {
      state.refuse(connection, id_of(*read_message), code::kRateLimit, "rate limit exceeded");
    } else {
      found->held.emplace_back(text);
    }
    return;
  }
  state.handle(connection, *found, *read_message);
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
  for (const auto& [topic, subscription] : found->second.subscriptions) {
    if (counts_followers(subscription.channel.kind)) {
      state.unfollow(topic);
    }
  }
  state.let_go(found->second);
  state.forget_account(found->second);
  state.connections.erase(found);
}

void WebSocketApi::caught_up(WsId connection) {
  State& state = *state_;
  State::Connection* const found = state.find(connection);
  if (found == nullptr || found->who == State::Who::ended) {
    return;
  }
  // Where everything it follows stands now: what it missed is not sent after.
  for (const auto& [topic, subscription] : found->subscriptions) {
    state.tell_now(connection, *found, subscription.channel);
  }
}

bool WebSocketApi::on_reply(const wire::ServiceReply& reply) {
  State& state = *state_;
  const auto found = state.questions.find(reply.correlation_id());
  if (found == state.questions.end()) {
    return false;
  }
  const State::Then then = std::move(found->second.then);
  state.questions.erase(found);
  then(&reply);
  return true;
}

void WebSocketApi::tick(std::int64_t now) {
  State& state = *state_;
  state.now = now;
  std::vector<State::Then> given_up;
  for (auto question = state.questions.begin(); question != state.questions.end();) {
    if (now >= question->second.deadline) {
      given_up.push_back(std::move(question->second.then));
      question = state.questions.erase(question);
    } else {
      ++question;
    }
  }
  for (const State::Then& then : given_up) {
    then(nullptr);
  }
  state.tell_floor();
}

Floor& WebSocketApi::floor() noexcept { return state_->floor; }

World& WebSocketApi::world() noexcept { return state_->world; }

void WebSocketApi::headline(const wire::Headline& headline) {
  State& state = *state_;
  if (state.world.told(headline, state.market->books()) && state.followers.contains("world")) {
    state.sender->broadcast(
        "world", write(ServerMessage{WorldHeadline{.headline = state.world.shown(headline)}}));
  }
}

void WebSocketApi::drain() {
  State& state = *state_;
  state.draining = true;
  for (auto& [id, connection] : state.connections) {
    if (connection.who != State::Who::ended) {
      state.kick(id, connection, KickReason::reconnect);
    }
    state.let_go(connection);
  }
}

void WebSocketApi::updated(const Book& book, const wire::MarketDataUpdate& update) {
  State& state = *state_;
  const std::string symbol = book.symbol.c_str();
  switch (update.body()._d()) {
    case wire::MarketDataKind::LEVEL: {
      // Kept until the end of the turn: a price that changes again before then is sent as
      // it is at the end, once.
      if (!state.followers.contains("book:" + symbol)) {
        break;  // whoever comes gets the book as it is then
      }
      const wire::LevelChange& change = update.body().level();
      State::Changes& changes = state.pending[symbol];
      std::vector<Level>& side = change.side() == wire::Side::BUY ? changes.bids : changes.asks;
      Level level{.price = price_text(change.price()),
                  .quantity = change.quantity(),
                  .orders = change.order_count()};
      const auto same = std::ranges::find(side, level.price, &Level::price);
      if (same == side.end()) {
        side.push_back(std::move(level));
      } else {
        *same = std::move(level);
      }
      break;
    }
    case wire::MarketDataKind::TRADE_PRINT: {
      const wire::TradePrint& print = update.body().trade();
      state.print(symbol, update.timestamp(), print.price(), print.quantity());
      state.floor.price(symbol, print.price());
      if (!state.followers.contains("trades:" + symbol)) {
        break;
      }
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
      state.tell_stats(symbol, book);
      break;
    case wire::MarketDataKind::INDICATIVE: {
      if (!state.followers.contains("stats:" + symbol)) {
        break;
      }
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
      state.tell_phase(book, update.body().phase().scheduled_end());
      break;
    case wire::MarketDataKind::HALT:
      state.tell_phase(book, 0);
      break;
  }
}

void WebSocketApi::flush() {
  State& state = *state_;
  if (state.sender->behind()) {
    return;
  }
  for (auto& [symbol, changes] : state.pending) {
    if (!state.followers.contains("book:" + symbol)) {
      continue;  // they left meanwhile
    }
    state.sender->broadcast("book:" + symbol,
                            write(ServerMessage{BookUpdate{.v = kVersion,
                                                           .symbol = symbol,
                                                           .seq = state.next_seq(symbol),
                                                           .bids = std::move(changes.bids),
                                                           .asks = std::move(changes.asks)}}));
  }
  state.pending.clear();
  for (auto& [symbol, making] : state.candles) {
    for (std::size_t i = 0; i < kCandleIntervals.size(); ++i) {
      State::Making& candle = making.at(i);
      if (!std::exchange(candle.changed, false)) {
        continue;
      }
      std::string topic = "candles:" + symbol + ":" + std::to_string(kCandleIntervals.at(i));
      if (state.followers.contains(topic)) {
        std::string text = State::candle_text(symbol, kCandleIntervals.at(i), candle);
        state.sender->broadcast(std::move(topic), std::move(text));
      }
    }
  }
}

void WebSocketApi::replaced(const Book& book) {
  State& state = *state_;
  const std::string symbol = book.symbol.c_str();
  // The snapshot has what the turn's changes came to: they are not sent after it.
  state.pending.erase(symbol);
  const std::uint64_t seq = state.next_seq(symbol);
  if (state.followers.contains("book:" + symbol)) {
    // To everyone, as deep as anyone may have asked: each keeps the levels it wants.
    state.sender->broadcast("book:" + symbol,
                            write(ServerMessage{State::snapshot_of(book, kMaxDepth, seq)}));
  }
  state.tell_stats(symbol, book);
  state.floor.price(symbol, book.statistics.last());
  // The engine may have gone from one phase to another, or paused the symbol, meanwhile.
  state.tell_phase(book, 0);
}

std::size_t WebSocketApi::connections() const noexcept { return state_->connections.size(); }

std::size_t WebSocketApi::signed_in() const noexcept {
  return static_cast<std::size_t>(std::ranges::count_if(state_->connections, [](const auto& entry) {
    return entry.second.who == State::Who::ready;
  }));
}

}  // namespace dse::gateway::api
