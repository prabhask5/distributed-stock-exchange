#include "dse/gateway/fix_server.hpp"
#include "dse/dds/report_rows.hpp"

#include <quickfix/Application.h>
#include <quickfix/DataDictionary.h>
#include <quickfix/DataDictionaryProvider.h>
#include <quickfix/Exceptions.h>
#include <quickfix/FieldNumbers.h>
#include <quickfix/Message.h>
#include <quickfix/MessageStore.h>
#include <quickfix/Parser.h>
#include <quickfix/Responder.h>
#include <quickfix/Session.h>
#include <quickfix/SessionID.h>
#include <quickfix/TimeRange.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dse/gateway/fix_messages.hpp"

namespace dse::gateway::fix {
namespace {

namespace tag = FIX::FIELD;

constexpr const char* kBeginString = "FIX.4.4";

[[nodiscard]] FIX::UtcTimeStamp stamp(std::int64_t now) {
  constexpr std::int64_t kSecond = 1'000'000'000;
  return FIX::UtcTimeStamp{FIX::DateTime::fromUtcTimeT(static_cast<time_t>(now / kSecond),
                                                       static_cast<int>(now % kSecond), 9)};
}

/// What a FIX session knows one of its `ClOrdID`s by: an order of its own
/// that is open, or a request about one that has no answer yet.
struct Known {
  enum class Kind : std::uint8_t { order, cancel, replacement, mass_cancel };
  std::string text;
  Kind kind = Kind::order;
  /// `Symbol` as the client wrote it.
  std::string symbol;
  /// Of an order: as the exchange last reported it. Of a replacement: as the order will be.
  std::uint64_t order_id = 0;
  wire::OrderStatus status = wire::OrderStatus::OPEN;
  wire::Side side = wire::Side::BUY;
  wire::OrderType type = wire::OrderType::LIMIT;
  wire::TimeInForce time_in_force = wire::TimeInForce::DAY;
  std::int64_t quantity = 0;
  std::int64_t price = 0;
  std::int64_t stop_price = 0;
};

/// One book that a subscription is shown.
struct Watch {
  SymbolKey key = 0;
  std::string symbol;
  /// What the client has of it.
  Sent sent;
  /// Trades since it was last told, when it wants them one by one.
  std::vector<wire::TradePrint> trades;
  /// It has been sent the book once: from then on, what changed.
  bool begun = false;
  /// The book is not what the client has.
  bool dirty = true;
  /// A snapshot was all that was asked, and it has been sent.
  bool over = false;
};

/// A market data request that is open.
struct Subscription {
  std::string id;
  int depth = kMaxDepth;
  std::uint16_t entries = 0;
  bool incremental = true;
  /// A snapshot only.
  bool once = false;
  std::vector<Watch> watches;
};

/// Securities in one fragment of a list.
constexpr std::size_t kSecuritiesPerMessage = 50;

[[nodiscard]] bool closed(wire::OrderStatus status) noexcept {
  return status == wire::OrderStatus::FILLED || status == wire::OrderStatus::CLOSED_CANCELED ||
         status == wire::OrderStatus::CLOSED_REJECTED ||
         status == wire::OrderStatus::CLOSED_EXPIRED;
}

[[nodiscard]] std::string_view words(EndReason reason) noexcept {
  switch (reason) {
    case EndReason::kicked:
      return kElsewhere;
    case EndReason::lease_lost:
      return kBusy;
    case EndReason::no_account:
      return kAccountClosed;
    case EndReason::rate_limit:
      return kRateLimit;
    case EndReason::already_there:
      return kAlreadyLoggedOn;
  }
  return kBusy;
}

}  // namespace

struct Server::State : FIX::Application, BookEvents {
  enum class Step : std::uint8_t {
    /// Connected; its logon has not come.
    waiting,
    /// The data service is asked about its credentials.
    checking,
    /// The account's session is being opened.
    opening,
    /// A FIX session.
    running,
  };

  struct Link : SessionSink, FIX::Responder {
    Link(State& owner, ConnectionId connection) : state(&owner), id(connection) {}

    // SessionSink
    void ready() override { state->ready(*this); }
    void report(const wire::ExecutionReport& report) override { state->report(*this, report); }
    void ended(EndReason reason) override { state->ended(*this, reason); }

    // FIX::Responder
    bool send(const std::string& bytes) override {
      if (!gone) {
        state->transport->send(id, bytes);
      }
      return !gone;
    }
    void disconnect() override { state->finish(*this); }

    State* state;
    ConnectionId id;
    std::string address;
    Step step = Step::waiting;
    FIX::Parser parser;
    /// Bytes taken that have not come out as messages.
    std::size_t pending = 0;
    std::int64_t deadline = 0;
    std::string logon;
    std::string sender;
    std::uint64_t asked = 0;
    SessionId session = 0;
    /// The account's session is open at `Sessions` and has not been ended by it.
    bool session_open = false;
    std::unique_ptr<FIX::Session> fix;
    std::unordered_map<std::uint64_t, Known> known;
    std::unordered_map<std::string, std::uint64_t> by_text;
    std::vector<std::unique_ptr<Subscription>> subscriptions;
    std::uint64_t account = 0;
    /// A mass status request that the data service is answering: its id,
    /// the symbol it is for (empty for all), and the orders so far.
    bool status_asked = false;
    std::string status_id;
    std::string status_symbol;
    std::vector<wire::ExecutionReport> status_orders;
    std::uint64_t last_number = 0;
    std::uint64_t last_local = 0;
    /// The client has gone: nothing more is sent.
    bool gone = false;
    /// It is to be closed and forgotten when the call in hand is over.
    bool finished = false;
  };

  struct Attempts {
    int count = 0;
    std::int64_t since = 0;
    std::int64_t blocked_until = 0;
  };

  State(ServerOptions server_options, Sessions& the_sessions, Asker& the_asker,
        Transport& the_transport, const MarketView* the_market)
      : options(std::move(server_options)),
        sessions(&the_sessions),
        asker(&the_asker),
        transport(&the_transport),
        market(the_market) {
    std::istringstream text{std::string{dictionary_xml()}};
    dictionary = std::make_shared<FIX::DataDictionary>(text);
    provider.addTransportDataDictionary(FIX::BeginString{kBeginString}, dictionary);
  }

  // --- connections ------------------------------------------------------------------

  [[nodiscard]] Link* find(ConnectionId connection) {
    const auto found = links.find(connection);
    return found == links.end() || found->second->finished ? nullptr : found->second.get();
  }

  /// The link is over: it is closed and forgotten when the call in hand is done.
  void finish(Link& link) {
    if (!link.finished) {
      link.finished = true;
      finishing.push_back(link.id);
    }
  }

  /// Closes and forgets what `finish` marked. Never from within a call of a link.
  void sweep() {
    while (!finishing.empty()) {
      const ConnectionId id = finishing.back();
      finishing.pop_back();
      const auto found = links.find(id);
      if (found == links.end()) {
        continue;
      }
      Link& link = *found->second;
      if (link.session_open) {
        link.session_open = false;
        sessions->close(link.session, now);
      }
      if (link.asked != 0) {
        by_question.erase(link.asked);
      }
      unwatch(link);
      if (const auto mine = by_sender.find(link.sender);
          mine != by_sender.end() && mine->second == &link) {
        by_sender.erase(mine);
      }
      link.fix.reset();
      if (!link.gone) {
        transport->close(id);
      }
      links.erase(found);
    }
  }

  /// A logout to a client that has no session: the first and last message it gets.
  void turn_away(Link& link, std::string_view text) {
    if (!link.sender.empty()) {
      FIX::Message logout;
      FIX::Header& header = logout.getHeader();
      header.setField(tag::BeginString, kBeginString);
      header.setField(tag::MsgType, "5");
      header.setField(tag::SenderCompID, options.comp_id);
      header.setField(tag::TargetCompID, link.sender);
      header.setField(tag::MsgSeqNum, "1");
      // To the millisecond, as a session writes it.
      header.setField(tag::SendingTime, time_text(now).substr(0, 21));
      logout.setField(tag::Text, std::string{text});
      (void)link.send(logout.toString());
    }
    finish(link);
  }

  /// Whether `address` may try a logon now; the try is counted.
  [[nodiscard]] bool may_try(const std::string& address) {
    Attempts& tries = attempts[address];
    if (now < tries.blocked_until) {
      return false;
    }
    if (now - tries.since >= options.attempt_window) {
      tries = {.count = 0, .since = now};
    }
    if (++tries.count > options.max_attempts) {
      tries.blocked_until = now + options.attempt_block;
      return false;
    }
    return true;
  }

  // --- logon ------------------------------------------------------------------------

  /// The first message of a connection.
  void logon(Link& link, const std::string& raw) {
    std::string username;
    std::string password;
    std::string target;
    int heartbeat = 0;
    try {
      const FIX::Message message{raw, *dictionary, true};
      dictionary->validate(message);
      const FIX::Header& header = message.getHeader();
      if (header.getField(tag::MsgType) != "A") {
        finish(link);
        return;
      }
      link.sender = header.getField(tag::SenderCompID);
      target = header.getField(tag::TargetCompID);
      const std::string& interval = message.getField(tag::HeartBtInt);
      // What is no number stays 0, which no client may ask for.
      (void)std::from_chars(interval.data(), interval.data() + interval.size(), heartbeat);
      if (message.isSetField(tag::Username)) {
        username = message.getField(tag::Username);
      }
      if (message.isSetField(tag::Password)) {
        password = message.getField(tag::Password);
      }
    } catch (const FIX::Exception&) {
      // Not a logon of FIX 4.4 that can be read: there is no one to answer.
      finish(link);
      return;
    }
    if (!may_try(link.address)) {
      finish(link);
      return;
    }
    if (target != options.comp_id) {
      turn_away(link, kUnknownTarget);
      return;
    }
    wire::CredentialCheckRequest check;
    if (username.empty() || password.empty() || username != link.sender ||
        username.size() > std::remove_cvref_t<decltype(check.identity())>::max_size ||
        password.size() > std::remove_cvref_t<decltype(check.secret())>::max_size) {
      turn_away(link, kInvalidCredentials);
      return;
    }
    if (heartbeat < options.min_heartbeat || heartbeat > options.max_heartbeat) {
      turn_away(link, kBadHeartbeat);
      return;
    }
    if (by_sender.contains(link.sender)) {
      turn_away(link, kAlreadyLoggedOn);
      return;
    }
    by_sender.emplace(link.sender, &link);
    link.logon = raw;
    check.kind(wire::CredentialKind::FIX_LOGON);
    check.identity(username.c_str());
    check.secret(password.c_str());
    wire::ServiceRequest request;
    request.body().credential_check(check);
    link.asked = asker->ask(std::move(request));
    by_question.emplace(link.asked, &link);
    link.step = Step::checking;
    link.deadline = now + options.check_timeout;
  }

  /// The account's session is open: the client gets its FIX session, which answers the logon.
  void ready(Link& link) {
    if (link.step != Step::opening || link.finished) {
      return;
    }
    link.step = Step::running;
    link.fix = std::make_unique<FIX::Session>(
        [this] { return stamp(now); }, *this, stores,
        FIX::SessionID{kBeginString, options.comp_id, link.sender}, provider,
        FIX::TimeRange{FIX::UtcTimeOnly{0, 0, 0}, FIX::UtcTimeOnly{0, 0, 0}}, 0, nullptr);
    link.fix->setResetOnLogon(true);
    link.fix->setResponder(&link);
    feed(link, std::exchange(link.logon, {}));
    drain(link);
  }

  // --- messages in ------------------------------------------------------------------

  void feed(Link& link, const std::string& raw) const {
    try {
      link.fix->next(raw, stamp(now));
    } catch (const FIX::Exception&) {  // NOLINT(bugprone-empty-catch)
      // QuickFIX answers what it can; what it cannot leaves the session as it was.
    }
  }

  /// Takes the whole messages out of what the link has received.
  void drain(Link& link) {
    std::string raw;
    while (!link.finished && (link.step == Step::waiting || link.step == Step::running)) {
      try {
        if (!link.parser.readFixMessage(raw)) {
          break;
        }
      } catch (const FIX::MessageParseError&) {
        // Bytes that are no message are passed over, as FIX has it; they count against the link.
        continue;
      }
      link.pending -= std::min(link.pending, raw.size());
      if (raw.size() > options.max_message) {
        finish(link);
        break;
      }
      if (link.step == Step::waiting) {
        logon(link, raw);
      } else {
        feed(link, raw);
      }
    }
    if (link.pending > 2 * options.max_message) {
      finish(link);
    }
  }

  // --- FIX::Application -------------------------------------------------------------

  void onCreate(const FIX::SessionID& /*session*/) override {}
  void onLogon(const FIX::SessionID& /*session*/) override {}
  void onLogout(const FIX::SessionID& /*session*/) override {}
  void toAdmin(FIX::Message& /*message*/, const FIX::SessionID& /*session*/) override {}
  void toApp(FIX::Message& /*message*/, const FIX::SessionID& /*session*/) override {}
  void fromAdmin(const FIX::Message& /*message*/, const FIX::SessionID& /*session*/) override {}

  void fromApp(const FIX::Message& message, const FIX::SessionID& session) override {
    const auto found = by_sender.find(session.getTargetCompID().getValue());
    if (found == by_sender.end() || found->second->finished || !found->second->session_open) {
      return;
    }
    Link& link = *found->second;
    const std::string& type = message.getHeader().getField(tag::MsgType);
    if (type == "D") {
      order(link, message);
    } else if (type == "F") {
      cancel_order(link, message);
    } else if (type == "G") {
      replace_order(link, message);
    } else if (type == "q") {
      cancel_all(link, message);
    } else if (type == "AF") {
      status(link, message);
    } else if (type == "V" && market != nullptr) {
      market_data(link, message);
    } else if (type == "x" && market != nullptr) {
      securities(link, message);
    } else {
      throw FIX::UnsupportedMessageType{};
    }
  }

  /// Sends `message` on the link's session; QuickFIX numbers and keeps it.
  static void send(Link& link, FIX::Message& message) {
    if (link.fix) {
      link.fix->send(message);
    }
  }

  /// The answer to a request with a fault. False when it has none.
  /// `refused` is the request as an execution report would describe it.
  bool faulty(Link& link, const FIX::Message& message, const Fault& fault,
              std::string_view client_id, wire::ExecutionReport refused, ReportText text) const {
    switch (fault.kind) {
      case Fault::Kind::none:
        return false;
      case Fault::Kind::bad_field:
        throw FIX::IncorrectTagValue{fault.tag};
      case Fault::Kind::missing_field: {
        FIX::Message reject;
        business_reject(message, 5, client_id,
                        "conditionally required field missing (" + std::to_string(fault.tag) + ")",
                        reject);
        send(link, reject);
        return true;
      }
      case Fault::Kind::refused:
        break;
    }
    refused.reject_reason(fault.reason);
    refuse(link, message, std::move(refused), text);
    return true;
  }

  /// The gateway's own refusal of a request, before the session API has it.
  void refuse(Link& link, const FIX::Message& message, wire::ExecutionReport refused,
              ReportText text) const {
    refused.order_status(wire::OrderStatus::CLOSED_REJECTED);
    const std::string symbol =
        message.isSetField(tag::Symbol) ? message.getField(tag::Symbol) : std::string{};
    text.symbol = symbol;
    text.local_id = ++link.last_local;
    text.now = now;
    FIX::Message out;
    if (encode(refused, text, out) != Encoded::nothing) {
      send(link, out);
    }
  }

  /// Whether `client_id` may be used: no order of the session that is open
  /// and no request that waits has it.
  [[nodiscard]] static bool fresh(const Link& link, const std::string& client_id) {
    return !link.by_text.contains(client_id);
  }

  static std::uint64_t remember(Link& link, Known known) {
    const std::uint64_t number = ++link.last_number;
    link.by_text.emplace(known.text, number);
    link.known.emplace(number, std::move(known));
    return number;
  }

  static void forget(Link& link, std::uint64_t number) {
    const auto found = link.known.find(number);
    if (found != link.known.end()) {
      link.by_text.erase(found->second.text);
      link.known.erase(found);
    }
  }

  void order(Link& link, const FIX::Message& message) const {
    NewOrder read = new_order(message);
    wire::ExecutionReport refused;
    refused.exec_type(wire::ExecType::REJECTED);
    refused.symbol(read.order.symbol());
    refused.side(read.order.side());
    refused.type(read.order.type());
    refused.time_in_force(read.order.time_in_force());
    refused.quantity(read.order.quantity());
    refused.price(read.order.price());
    refused.stop_price(read.order.stop_price());
    const ReportText text{.client_id = read.client_id};
    if (faulty(link, message, read.fault, read.client_id, refused, text)) {
      return;
    }
    if (!fresh(link, read.client_id)) {
      refused.reject_reason(wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID);
      refuse(link, message, std::move(refused), text);
      return;
    }
    const std::uint64_t number = remember(link, {.text = read.client_id,
                                                 .kind = Known::Kind::order,
                                                 .symbol = read.order.symbol().c_str(),
                                                 .side = read.order.side(),
                                                 .type = read.order.type(),
                                                 .time_in_force = read.order.time_in_force(),
                                                 .quantity = read.order.quantity(),
                                                 .price = read.order.price(),
                                                 .stop_price = read.order.stop_price()});
    read.order.client_order_id(number);
    sessions->submit(link.session, read.order, now, read.borrow);
  }

  /// The order a cancel or a replacement is about, by the `ClOrdID` it has now.
  [[nodiscard]] static std::uint64_t order_of(const Link& link, const std::string& client_id) {
    const auto found = link.by_text.find(client_id);
    if (found == link.by_text.end()) {
      return 0;
    }
    const auto known = link.known.find(found->second);
    return known != link.known.end() && known->second.kind == Known::Kind::order ? found->second
                                                                                 : 0;
  }

  /// What a cancel reject says of the order: its id and state as last reported.
  static void describe(const Link& link, std::uint64_t order, wire::ExecutionReport& refused) {
    const auto known = link.known.find(order);
    if (known != link.known.end()) {
      refused.order_id(known->second.order_id);
      refused.order_status(known->second.status);
    }
  }

  /// A cancel or a replacement that the session API is not given. False when it may go on.
  bool turned_down(Link& link, const FIX::Message& message, const Fault& fault,
                   const std::string& client_id, const std::string& original, bool replacement,
                   std::uint64_t& order, std::uint64_t exchange_id = 0) const {
    wire::ExecutionReport refused;
    refused.exec_type(wire::ExecType::CANCEL_REJECTED);
    const ReportText text{
        .client_id = client_id, .original_client_id = original, .replacement = replacement};
    order = order_of(link, original);
    if (fault.kind == Fault::Kind::refused || fault.kind == Fault::Kind::none) {
      wire::RejectReason reason = fault.reason;
      // An order the session did not place is named by the exchange's id of it (`37`).
      if (order == 0 && exchange_id == 0) {
        reason = wire::RejectReason::UNKNOWN_ORDER;
      } else if (reason == wire::RejectReason::NONE && !fresh(link, client_id)) {
        reason = wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID;
      }
      if (reason == wire::RejectReason::NONE) {
        return false;
      }
      refused.reject_reason(reason);
      // A cancel reject tells the order's state, which a refusal does not change.
      FIX::Message out;
      ReportText said = text;
      said.local_id = ++link.last_local;
      said.now = now;
      refused.order_status(wire::OrderStatus::OPEN);
      describe(link, order, refused);
      if (encode(refused, said, out) != Encoded::nothing) {
        send(link, out);
      }
      return true;
    }
    return faulty(link, message, fault, client_id, refused, text);
  }

  void cancel_order(Link& link, const FIX::Message& message) const {
    Cancel read = cancel(message);
    std::uint64_t order = 0;
    if (turned_down(link, message, read.fault, read.client_id, read.original_client_id, false,
                    order, read.cancel.order_id())) {
      return;
    }
    if (order != 0) {
      // The session's own order: its `ClOrdID` says which, whatever `37` says.
      read.cancel.order_id(0);
    }
    const std::uint64_t number = remember(link, {.text = read.client_id,
                                                 .kind = Known::Kind::cancel,
                                                 .symbol = read.cancel.symbol().c_str()});
    read.cancel.client_order_id(number);
    read.cancel.original_client_order_id(order);
    sessions->cancel(link.session, read.cancel, now);
  }

  void replace_order(Link& link, const FIX::Message& message) const {
    Replace read = replace(message);
    std::uint64_t order = 0;
    if (turned_down(link, message, read.fault, read.client_id, read.original_client_id, true,
                    order)) {
      return;
    }
    // What the order will be if the replacement is made: the old one's side
    // and kind, the new quantity and prices.
    Known becomes = link.known.at(order);
    becomes.text = read.client_id;
    becomes.kind = Known::Kind::replacement;
    becomes.quantity = read.replace.quantity();
    becomes.price = read.replace.price();
    becomes.stop_price = read.replace.stop_price();
    const std::uint64_t number = remember(link, std::move(becomes));
    read.replace.client_order_id(number);
    read.replace.original_client_order_id(order);
    sessions->replace(link.session, read.replace, now);
  }

  void cancel_all(Link& link, const FIX::Message& message) const {
    MassCancel read = mass_cancel(message);
    wire::ExecutionReport refused;
    refused.exec_type(wire::ExecType::MASS_CANCEL_DONE);
    refused.symbol(read.cancel.symbol());
    const ReportText text{.client_id = read.client_id};
    if (faulty(link, message, read.fault, read.client_id, refused, text)) {
      return;
    }
    if (!fresh(link, read.client_id)) {
      refused.reject_reason(wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID);
      refuse(link, message, std::move(refused), text);
      return;
    }
    const std::uint64_t number = remember(link, {.text = read.client_id,
                                                 .kind = Known::Kind::mass_cancel,
                                                 .symbol = read.cancel.symbol().c_str()});
    read.cancel.client_order_id(number);
    sessions->mass_cancel(link.session, read.cancel, now);
  }

  // --- market data --------------------------------------------------------------------

  /// The link watches no book any more.
  void unwatch(Link& link) {
    for (const auto& subscription : link.subscriptions) {
      for (const Watch& watch : subscription->watches) {
        const auto found = watchers.find(watch.key);
        if (found != watchers.end()) {
          std::erase(found->second, &link);
        }
      }
    }
    link.subscriptions.clear();
  }

  /// The link watches the book of `key` if any of its subscriptions does.
  void rewatch(Link& link, SymbolKey key) {
    const bool wanted = std::ranges::any_of(link.subscriptions, [key](const auto& subscription) {
      return std::ranges::any_of(subscription->watches,
                                 [key](const Watch& watch) { return watch.key == key; });
    });
    std::vector<Link*>& watching = watchers[key];
    const bool listed = std::ranges::find(watching, &link) != watching.end();
    if (wanted && !listed) {
      watching.push_back(&link);
    } else if (!wanted && listed) {
      std::erase(watching, &link);
    }
  }

  void market_data(Link& link, const FIX::Message& message) {
    const MarketDataRequest request = market_data_request(message);
    FIX::Message out;
    const auto reject = [&](char reason, std::string_view text) {
      market_data_reject(request.request_id, reason, text, out);
      send(link, out);
    };
    if (!sessions->counted(link.session, now)) {
      if (link.session_open) {
        reject(0, kRateLimit);
      }
      return;
    }
    if (request.reject != 0) {
      reject(request.reject, request.reject_text);
      return;
    }
    const auto existing =
        std::ranges::find(link.subscriptions, request.request_id, &Subscription::id);
    if (request.kind == '2') {
      if (existing == link.subscriptions.end()) {
        reject(0, "unknown MDReqID");
        return;
      }
      const std::unique_ptr<Subscription> ended = std::move(*existing);
      link.subscriptions.erase(existing);
      for (const Watch& watch : ended->watches) {
        rewatch(link, watch.key);
      }
      return;
    }
    if (existing != link.subscriptions.end()) {
      reject('1', "MDReqID in use");
      return;
    }
    for (const std::string& symbol : request.symbols) {
      if (!market->listed(symbol)) {
        reject('0', "unknown symbol");
        return;
      }
    }
    std::size_t watched = request.symbols.size();
    for (const auto& subscription : link.subscriptions) {
      watched += subscription->watches.size();
    }
    if (link.subscriptions.size() >= options.max_subscriptions || watched > options.max_watched) {
      reject(0, "too many subscriptions");
      return;
    }
    auto subscription = std::make_unique<Subscription>();
    subscription->id = request.request_id;
    subscription->depth = request.depth;
    subscription->entries = request.entries;
    subscription->incremental = request.incremental;
    subscription->once = request.kind == '0';
    subscription->watches.reserve(request.symbols.size());
    for (const std::string& symbol : request.symbols) {
      subscription->watches.push_back({.key = symbol_key(symbol), .symbol = symbol});
    }
    link.subscriptions.push_back(std::move(subscription));
    for (const std::string& symbol : request.symbols) {
      rewatch(link, symbol_key(symbol));
    }
    flush(link);
  }

  /// Tells the link's client what it has not been told of the books it
  /// watches, unless it is behind with what it was sent already.
  void flush(Link& link) {
    if (link.finished || !link.session_open || !link.fix) {
      return;
    }
    bool ended = false;
    FIX::Message out;
    for (const auto& subscription : link.subscriptions) {
      const View view{.request_id = subscription->id,
                      .depth = subscription->depth,
                      .entries = subscription->entries};
      for (Watch& watch : subscription->watches) {
        if (!watch.dirty || watch.over) {
          continue;
        }
        const Book* const book = market->book(watch.symbol);
        if (book == nullptr || !book->whole) {
          continue;  // told when there is a book to show
        }
        if (transport->backlog(link.id) > options.backlog_limit) {
          return;  // it has enough to read: the rest when it has caught up
        }
        if (!watch.begun || !subscription->incremental) {
          full_refresh(*book, view, watch.sent, out);
          send(link, out);
        } else if (incremental_refresh(*book, view, watch.trades, watch.sent, out)) {
          send(link, out);
        }
        watch.trades.clear();
        watch.begun = true;
        watch.dirty = false;
        watch.over = subscription->once;
        ended = ended || watch.over;
      }
    }
    if (!ended) {
      return;
    }
    // Requests for a snapshot that have had it are over.
    std::vector<SymbolKey> gone;
    std::erase_if(link.subscriptions, [&gone](const auto& subscription) {
      const bool over =
          subscription->once && std::ranges::all_of(subscription->watches, &Watch::over);
      if (over) {
        for (const Watch& watch : subscription->watches) {
          gone.push_back(watch.key);
        }
      }
      return over;
    });
    for (const SymbolKey key : gone) {
      rewatch(link, key);
    }
  }

  /// Marks what every watcher of `book` has yet to be told, and tells those that keep up.
  template <class Mark>
  void tell(const Book& book, const Mark& mark) {
    const auto found = watchers.find(symbol_key(book.symbol.c_str()));
    if (found == watchers.end()) {
      return;
    }
    const SymbolKey key = found->first;
    // A copy: telling a client may end a snapshot request, which changes who watches.
    const std::vector<Link*> watching = found->second;
    for (Link* const link : watching) {
      if (link->finished || !link->session_open) {
        continue;
      }
      bool lost = false;
      for (const auto& subscription : link->subscriptions) {
        for (Watch& watch : subscription->watches) {
          if (watch.key == key && !watch.over) {
            watch.dirty = true;
            lost = mark(*subscription, watch) || lost;
          }
        }
      }
      if (lost) {
        // Trades are not merged: a client this far behind is let go, and told why.
        link->session_open = false;
        sessions->close(link->session, now);
        link->fix->logout(std::string{kTooFarBehind});
        try {
          link->fix->next(stamp(now));
        } catch (const FIX::Exception&) {
          finish(*link);
        }
        continue;
      }
      flush(*link);
    }
  }

  // BookEvents
  void updated(const Book& book, const wire::MarketDataUpdate& update) override {
    if (update.body()._d() == wire::MarketDataKind::PHASE) {
      return;  // nothing of a book that FIX shows
    }
    const bool trade = update.body()._d() == wire::MarketDataKind::TRADE_PRINT;
    tell(book, [&](const Subscription& subscription, Watch& watch) {
      if (trade && watch.begun && subscription.incremental &&
          (subscription.entries & Entry::trade) != 0) {
        watch.trades.push_back(update.body().trade());
        return watch.trades.size() > options.max_trades_behind;
      }
      return false;
    });
  }

  void replaced(const Book& book) override {
    tell(book, [](const Subscription& /*subscription*/, Watch& watch) {
      // What the client has no longer leads to the book: it is given all of it again.
      watch.begun = false;
      watch.trades.clear();
      return false;
    });
  }

  void securities(Link& link, const FIX::Message& message) const {
    FIX::Message out;
    if (!sessions->counted(link.session, now)) {
      if (link.session_open) {
        business_reject(message, 0, {}, kRateLimit, out);
        send(link, out);
      }
      return;
    }
    const SecurityListRequest request = security_list_request(message);
    std::vector<Security> listed;
    market->securities(listed);
    // By symbol: the reference data comes in no order worth showing.
    std::ranges::sort(listed, {}, &Security::symbol);
    if (!request.symbol.empty()) {
      std::erase_if(listed, [&](const Security& one) { return one.symbol != request.symbol; });
    }
    const std::span<const Security> all{listed};
    std::size_t from = 0;
    do {
      const std::size_t count = std::min(kSecuritiesPerMessage, all.size() - from);
      security_list(request.request_id, ++link.last_local, all.subspan(from, count), all.size(),
                    from + count == all.size(), out);
      send(link, out);
      from += count;
    } while (from < all.size());
  }

  // --- mass status --------------------------------------------------------------------

  /// How the account's open orders stand, as the data service has them.
  void status(Link& link, const FIX::Message& message) {
    FIX::Message out;
    const MassStatus request = mass_status(message);
    const auto refuse = [&](std::string_view text) {
      business_reject(message, 0, request.request_id, text, out);
      send(link, out);
    };
    if (!sessions->counted(link.session, now)) {
      if (link.session_open) {
        refuse(kRateLimit);
      }
      return;
    }
    if (link.status_asked) {
      refuse("a mass status request is being answered");
      return;
    }
    link.status_asked = true;
    link.status_id = request.request_id;
    link.status_symbol = request.symbol;
    link.status_orders.clear();
    link.deadline = now + options.check_timeout;
    ask_status(link, 0);
  }

  void ask_status(Link& link, std::uint64_t cursor) {
    wire::OrderStatusRequest body;
    body.account_id(link.account);
    body.open_only(true);
    body.cursor(cursor);
    wire::ServiceRequest request;
    request.body().order_status(body);
    link.asked = asker->ask(std::move(request));
    by_question.emplace(link.asked, &link);
  }

  /// A page of the answer; the client is told when the last has come.
  void status_page(Link& link, const wire::ServiceReply& reply) {
    if (reply.status() != wire::RpcStatus::RPC_OK ||
        reply.body()._d() != wire::RpcKind::ORDER_STATUS) {
      status_failed(link);
      return;
    }
    const wire::OrderStatusPage& page = reply.body().order_status();
    for (const wire::ExecutionReport& order : dds::reports_of(page)) {
      if (link.status_symbol.empty() || link.status_symbol == order.symbol().c_str()) {
        link.status_orders.push_back(order);
      }
    }
    if (page.next_cursor() != 0) {
      ask_status(link, page.next_cursor());
      return;
    }
    link.status_asked = false;
    FIX::Message out;
    ReportText text;
    text.status_request = link.status_id;
    text.now = now;
    if (link.status_orders.empty()) {
      // FIX has no other way to say that there are none: one report of no order.
      wire::ExecutionReport none;
      none.exec_type(wire::ExecType::REJECTED);
      none.order_status(wire::OrderStatus::CLOSED_REJECTED);
      none.reject_reason(wire::RejectReason::UNKNOWN_ORDER);
      none.symbol(link.status_symbol.size() <= 8 ? link.status_symbol.c_str() : "");
      text.symbol = link.status_symbol.empty() ? std::string_view{"NONE"} : link.status_symbol;
      text.local_id = ++link.last_local;
      text.last_status = true;
      if (encode(none, text, out) != Encoded::nothing) {
        send(link, out);
      }
      return;
    }
    text.status_reports = static_cast<std::uint32_t>(link.status_orders.size());
    for (std::size_t i = 0; i < link.status_orders.size(); ++i) {
      const wire::ExecutionReport& order = link.status_orders[i];
      // Under the session's own id if it placed the order; otherwise by the exchange's alone.
      text.client_id = {};
      for (const auto& [number, known] : link.known) {
        if (known.kind == Known::Kind::order && known.order_id == order.order_id()) {
          text.client_id = known.text;
        }
      }
      text.local_id = ++link.last_local;
      text.last_status = i + 1 == link.status_orders.size();
      if (encode(order, text, out) != Encoded::nothing) {
        send(link, out);
      }
    }
    link.status_orders.clear();
  }

  static void status_failed(Link& link) {
    link.status_asked = false;
    link.status_orders.clear();
    FIX::Message out;
    out.getHeader().setField(tag::MsgType, "j");
    out.setField(tag::RefMsgType, "AF");
    out.setField(tag::BusinessRejectRefID, link.status_id);
    // 4: the application is not available.
    out.setField(tag::BusinessRejectReason, "4");
    out.setField(tag::Text, std::string{kBusy});
    send(link, out);
  }

  // --- reports out ------------------------------------------------------------------

  void report(Link& link, wire::ExecutionReport report) const {
    if (link.finished || !link.fix) {
      return;
    }
    const std::uint64_t number = report.client_order_id();
    const std::uint64_t original = report.original_client_order_id();
    const auto subject = link.known.find(number);
    const auto before = link.known.find(original);
    ReportText text;
    text.now = now;
    if (subject != link.known.end()) {
      const Known& known = subject->second;
      text.client_id = known.text;
      text.symbol = known.symbol;
      text.replacement = known.kind == Known::Kind::replacement;
      if (known.kind == Known::Kind::mass_cancel &&
          report.exec_type() == wire::ExecType::CANCEL_REJECTED) {
        // The session API refuses every request about orders alike; FIX answers a mass cancel
        // with its own report.
        report.exec_type(wire::ExecType::MASS_CANCEL_DONE);
      }
      if (report.exec_id() == 0 && report.exec_type() == wire::ExecType::REJECTED) {
        // The gateway's own refusal says what was refused, as the engine's would.
        report.side(known.side);
        report.type(known.type);
        report.time_in_force(known.time_in_force);
        report.quantity(known.quantity);
        report.price(known.price);
        report.stop_price(known.stop_price);
      }
    }
    if (before != link.known.end()) {
      text.original_client_id = before->second.text;
      if (report.exec_id() == 0 && report.exec_type() == wire::ExecType::CANCEL_REJECTED) {
        report.order_id(before->second.order_id);
        report.order_status(before->second.status);
      }
    }
    if (report.exec_id() == 0) {
      text.local_id = ++link.last_local;
    }
    FIX::Message out;
    if (encode(report, text, out) != Encoded::nothing) {
      send(link, out);
    }
    keep_up(link, report, number, original);
  }

  /// What the session knows its `ClOrdID`s by, after `report`.
  static void keep_up(Link& link, const wire::ExecutionReport& report, std::uint64_t number,
                      std::uint64_t original) {
    switch (report.exec_type()) {
      case wire::ExecType::REPLACED: {
        // The order goes on under the replacement's id.
        const auto known = link.known.find(number);
        if (known != link.known.end()) {
          known->second.kind = Known::Kind::order;
          known->second.order_id = report.order_id();
          known->second.status = report.order_status();
        }
        forget(link, original);
        return;
      }
      case wire::ExecType::CANCEL_REJECTED:
      case wire::ExecType::MASS_CANCEL_DONE:
      case wire::ExecType::REJECTED:
        forget(link, number);
        return;
      default:
        break;
    }
    if (closed(report.order_status())) {
      forget(link, number);
      forget(link, original);
      return;
    }
    const auto known = link.known.find(number);
    if (known != link.known.end() && known->second.kind == Known::Kind::order) {
      known->second.order_id = report.order_id();
      known->second.status = report.order_status();
    }
  }

  /// `Sessions` has ended the account's session: the client is logged out and told why.
  void ended(Link& link, EndReason reason) {
    link.session_open = false;
    if (link.finished) {
      return;
    }
    if (!link.fix) {
      turn_away(link, words(reason));
      return;
    }
    link.fix->logout(std::string{words(reason)});
    try {
      link.fix->next(stamp(now));
    } catch (const FIX::Exception&) {
      finish(link);
    }
  }

  ServerOptions options;
  /// `drain` was called: nobody new is taken.
  bool draining = false;
  Sessions* sessions;
  Asker* asker;
  Transport* transport;
  const MarketView* market;
  /// The links that watch each book.
  std::unordered_map<SymbolKey, std::vector<Link*>> watchers;
  std::shared_ptr<FIX::DataDictionary> dictionary;
  FIX::DataDictionaryProvider provider;
  FIX::MemoryStoreFactory stores;
  std::unordered_map<ConnectionId, std::unique_ptr<Link>> links;
  std::unordered_map<std::string, Link*> by_sender;
  std::unordered_map<std::uint64_t, Link*> by_question;
  std::unordered_map<std::string, Attempts> attempts;
  std::vector<ConnectionId> finishing;
  std::int64_t now = 0;
  std::int64_t swept_attempts = 0;
  std::int64_t ticked = 0;
};

Server::Server(const ServerOptions& options, Sessions& sessions, Asker& asker, Transport& transport,
               const MarketView* market)
    : state_(std::make_unique<State>(options, sessions, asker, transport, market)) {}

BookEvents& Server::book_events() noexcept { return *state_; }

Server::~Server() {
  // The sessions that are open are closed as if their clients had gone.
  for (auto& [id, link] : state_->links) {
    link->gone = true;
    state_->finish(*link);
  }
  state_->sweep();
}

void Server::drain(std::int64_t now) {
  State& state = *state_;
  state.now = now;
  state.draining = true;
  for (auto& [id, link] : state.links) {
    if (link->finished) {
      continue;
    }
    if (link->step != State::Step::running) {
      // It has not logged on: there is no session to end, and none is begun now.
      state.turn_away(*link, kRestarting);
      continue;
    }
    link->fix->logout(std::string{kRestarting});
    try {
      link->fix->next(stamp(now));
    } catch (const FIX::Exception&) {
      state.finish(*link);
    }
  }
  state.sweep();
}

bool Server::drained() const noexcept { return state_->draining && state_->links.empty(); }

void Server::connected(ConnectionId connection, std::string_view address, std::int64_t now) {
  State& state = *state_;
  state.now = now;
  const auto blocked = state.attempts.find(std::string{address});
  if (state.draining || state.links.size() >= state.options.max_connections ||
      state.links.contains(connection) ||
      (blocked != state.attempts.end() && now < blocked->second.blocked_until)) {
    state.transport->close(connection);
    return;
  }
  auto link = std::make_unique<State::Link>(state, connection);
  link->address = address;
  link->deadline = now + state.options.logon_timeout;
  state.links.emplace(connection, std::move(link));
}

void Server::received(ConnectionId connection, std::string_view bytes, std::int64_t now) {
  State& state = *state_;
  state.now = now;
  if (State::Link* const link = state.find(connection)) {
    link->parser.addToStream(bytes.data(), bytes.size());
    link->pending += bytes.size();
    state.drain(*link);
  }
  state.sweep();
}

void Server::disconnected(ConnectionId connection, std::int64_t now) {
  State& state = *state_;
  state.now = now;
  const auto found = state.links.find(connection);
  if (found != state.links.end()) {
    found->second->gone = true;
    state.finish(*found->second);
  }
  state.sweep();
}

bool Server::on_reply(const wire::ServiceReply& reply, std::int64_t now) {
  State& state = *state_;
  state.now = now;
  const auto found = state.by_question.find(reply.correlation_id());
  if (found == state.by_question.end()) {
    return false;
  }
  State::Link& link = *found->second;
  state.by_question.erase(found);
  link.asked = 0;
  if (!link.finished && link.step == State::Step::running && link.status_asked) {
    state.status_page(link, reply);
    state.sweep();
    return true;
  }
  if (link.finished || link.step != State::Step::checking) {
    return true;
  }
  if (reply.status() != wire::RpcStatus::RPC_OK ||
      reply.body()._d() != wire::RpcKind::CREDENTIAL_CHECK) {
    state.turn_away(link, reply.status() == wire::RpcStatus::RPC_OK ||
                                  reply.status() == wire::RpcStatus::RPC_NOT_FOUND ||
                                  reply.status() == wire::RpcStatus::RPC_INVALID
                              ? kInvalidCredentials
                              : kBusy);
  } else if (const wire::CredentialCheckReply& check = reply.body().credential_check();
             !check.valid()) {
    state.turn_away(link, kInvalidCredentials);
  } else {
    link.step = State::Step::opening;
    link.session_open = true;
    link.account = check.account_id();
    link.session = state.sessions->open({.account_id = check.account_id(),
                                         .kind = SessionKind::fix,
                                         .cancel_on_disconnect = check.cancel_on_disconnect(),
                                         .credential_id = check.credential_id()},
                                        link, now);
  }
  state.sweep();
  return true;
}

void Server::tick(std::int64_t now) {
  State& state = *state_;
  state.now = now;
  // The sessions' timers are in seconds: looking ten times a second is enough.
  constexpr std::int64_t kEvery = 100'000'000;
  if (now - state.ticked < kEvery) {
    state.sweep();
    return;
  }
  state.ticked = now;
  for (auto& [id, link] : state.links) {
    if (link->finished) {
      continue;
    }
    switch (link->step) {
      case State::Step::waiting:
        if (now >= link->deadline) {
          state.finish(*link);
        }
        break;
      case State::Step::checking:
        if (now >= link->deadline) {
          state.turn_away(*link, kBusy);
        }
        break;
      case State::Step::opening:
        break;  // `Sessions` gives up on an account that does not come, and says so.
      case State::Step::running:
        try {
          link->fix->next(stamp(now));
        } catch (const FIX::Exception&) {
          state.finish(*link);
        }
        if (link->status_asked && now >= link->deadline) {
          // The data service did not answer about the account's orders.
          if (link->asked != 0) {
            state.by_question.erase(link->asked);
            link->asked = 0;
          }
          State::status_failed(*link);
        }
        // Market data that waited for the client to catch up, or for a book.
        if (state.market != nullptr) {
          state.flush(*link);
        }
        break;
    }
  }
  state.sweep();
  // What is remembered of an address is dropped when it no longer matters.
  if (now - state.swept_attempts >= state.options.attempt_window) {
    state.swept_attempts = now;
    std::erase_if(state.attempts, [&](const auto& entry) {
      return now >= entry.second.blocked_until &&
             now - entry.second.since >= state.options.attempt_window;
    });
  }
}

std::size_t Server::connections() const noexcept { return state_->links.size(); }

std::size_t Server::logged_on() const noexcept {
  return static_cast<std::size_t>(std::ranges::count_if(
      state_->links, [](const auto& entry) { return entry.second->step == State::Step::running; }));
}

}  // namespace dse::gateway::fix
