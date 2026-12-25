#include "dse/gateway/sessions.hpp"

#include <algorithm>
#include <deque>
#include <unordered_map>
#include <utility>

namespace dse::gateway {

namespace {

/// A session's own order numbers are below this, so that a session and a
/// number make one key.
constexpr std::uint64_t kSessionOrderIds = std::uint64_t{1} << 40U;
constexpr std::int64_t kAcquireAgain = 500'000'000;
/// The longest between two looks at whether the data service has caught up.
constexpr std::int64_t kBehindAtMost = 500'000'000;

std::uint64_t key_of(SessionId session, std::uint64_t session_order_id) noexcept {
  return (session << 40U) | session_order_id;
}

/// An order the gateway knows of, by its own id for it (the engine's `client_order_id`).
struct Order {
  std::uint64_t account_id = 0;
  /// Who placed it and under which of their numbers; 0 for an order that
  /// was open when the account was taken.
  SessionId session = 0;
  std::uint64_t session_order_id = 0;
  SymbolKey symbol = 0;
  std::uint16_t market_id = 0;
  bool has_limit = true;
  /// The engine has not said anything of it yet.
  bool awaiting = true;
  /// The replacement on its way, by the gateway's id, and who asked for it under which of
  /// their numbers: the order is theirs once it is made.
  std::uint64_t replacement = 0;
  SessionId replacement_session = 0;
  std::uint64_t replacement_session_order_id = 0;
  /// The exchange's id of it, once a report has said it.
  std::uint64_t exchange_id = 0;
  /// Of an order that was loaded with the account: the number (`report_seq`) of the last report
  /// about it that is in what was loaded.
  std::uint64_t as_of = 0;
};

/// A cancel, replace or mass cancel on its way, by the gateway's id for the request.
struct Request {
  enum class Kind : std::uint8_t { cancel, replace, mass_cancel, take };
  Kind kind = Kind::cancel;
  std::uint64_t account_id = 0;
  SessionId session = 0;
  std::uint64_t session_request_id = 0;
  /// The order it is about, by the gateway's id and the session's number.
  std::uint64_t order = 0;
  std::uint64_t session_order_id = 0;
  SymbolKey symbol = 0;
  /// Of a mass cancel that went to several markets: the first of its requests, which they share.
  std::uint64_t group = 0;
};

/// A mass cancel on its way: it is answered once, when every market it went to has answered.
struct MassCancel {
  std::uint32_t outstanding = 0;
  std::uint32_t affected = 0;
  /// A market did not take it, or did not answer in time.
  bool failed = false;
};

struct Waiting {
  std::int64_t deadline = 0;
  std::uint64_t id = 0;
};

enum class Step : std::uint8_t { acquiring, taking, account, orders, active, reloading };

/// What is known of one market's reports about an account, by their numbers (`report_seq`, which
/// runs over all of a market's reports).
struct Mark {
  std::uint16_t market_id = 0;
  /// The engine has said that the account's orders are this gateway's: every report about the
  /// account after that one, `taken`, comes here.
  bool answered = false;
  std::uint64_t taken = 0;
  /// The last report that the account's cash and shares, and its open orders, count since they
  /// were loaded.
  std::uint64_t counted = 0;
  std::uint64_t orders_as_of = 0;
  /// The last fill that was applied here.
  std::uint64_t last_fill = 0;
  /// What the data service must count before its word on the account is taken.
  std::uint64_t at_least = 0;
};

/// A fill that was applied here while the account's cash and shares were asked for again.
struct Fill {
  std::uint16_t market_id = 0;
  std::uint64_t report_seq = 0;
  SymbolKey symbol = 0;
  std::int64_t shares = 0;
  std::int64_t price = 0;
};

struct Account {
  std::uint64_t account_id = 0;
  Step step = Step::acquiring;
  std::vector<SessionId> sessions;
  std::unique_ptr<AccountRisk> risk;
  /// The request to the data service that is out, and when it was last sent.
  wire::ServiceRequest asked;
  bool asking = false;
  std::int64_t asked_at = 0;
  std::int64_t give_up_at = 0;
  std::int64_t lease_expires = 0;
  std::int64_t renew_at = 0;
  std::uint64_t renewal = 0;
  /// What the data service has said of it so far.
  Money cash = 0;
  std::vector<Holding> holdings;
  /// What an order of it that names no self-trade prevention has (spec 05).
  wire::SelfTradePrevention self_trade = wire::SelfTradePrevention::ACCOUNT_DEFAULT;
  std::vector<wire::ExecutionReport> open_orders;
  /// The markets it has had orders in: where a mass cancel of everything goes.
  std::vector<std::uint16_t> markets;
  std::vector<Mark> marks;
  /// Until when the engines may say that they have taken its orders over.
  std::int64_t taking_until = 0;
  /// When the data service is asked for it again from the start, because it was behind; 0 when
  /// not.
  std::int64_t load_at = 0;
  std::int64_t behind_for = 0;
  /// What the first page of the answer counts: every page must count the same.
  std::vector<wire::Counted> page_counts;
  /// The reports about it that came while it was being loaded.
  std::vector<wire::ExecutionReport> early;
  std::vector<Fill> meanwhile;
  /// It was changed again from outside while it was being loaded again.
  bool changed_again = false;

  Mark& mark(std::uint16_t market_id) {
    const auto found = std::ranges::find(marks, market_id, &Mark::market_id);
    return found != marks.end() ? *found : marks.emplace_back(Mark{.market_id = market_id});
  }
};

std::uint64_t counted_of(const std::vector<wire::Counted>& counted, std::uint16_t market_id) {
  for (const wire::Counted& market : counted) {
    if (market.market_id() == market_id) {
      return market.report_seq();
    }
  }
  return 0;
}

struct Session {
  SessionOptions options;
  SessionSink* sink = nullptr;
  RateLimiter limiter;
  bool ready = false;
};

RateLimit rate_of(const SessionsOptions& options, SessionKind kind) noexcept {
  switch (kind) {
    case SessionKind::fix:
      return options.fix_rate;
    case SessionKind::web:
      return options.web_rate;
    case SessionKind::bot:
      return options.bot_rate;
    case SessionKind::guest:
      break;
  }
  return options.guest_rate;
}

}  // namespace

struct Sessions::State {
  State(const SessionsOptions& given, Ports& world)
      : options(given),
        ports(&world),
        orders(given.max_orders),
        requests(given.max_orders),
        by_session(given.max_orders * 2),
        by_exchange(given.max_orders * 2) {}

  SessionsOptions options;
  Ports* ports;
  IdTable<Order> orders;
  IdTable<Request> requests;
  /// The mass cancels that markets have yet to answer, by the first of their requests.
  std::unordered_map<std::uint64_t, MassCancel> masses;
  /// A session's number for an order or a replacement, to the gateway's id.
  IdTable<std::uint64_t> by_session;
  /// The orders by the exchange's id of them: how an order that no session of
  /// now placed is named by one that wants it cancelled.
  IdTable<std::uint64_t> by_exchange;
  std::deque<Waiting> waiting;
  std::unordered_map<std::uint64_t, Account> accounts;
  std::unordered_map<SessionId, Session> sessions;
  std::unordered_map<std::uint16_t, std::uint64_t> gateway_seq;
  std::uint64_t last_id = 0;
  std::uint64_t last_correlation = 0;
  /// The time as last told: a report comes without one.
  std::int64_t clock = 0;
  SessionId last_session = 0;

  /// Ids rise with the clock, so that a gateway started again never gives
  /// one that an order of its predecessor still has.
  std::uint64_t next_id(std::int64_t now) noexcept {
    last_id = std::max(last_id + 1, static_cast<std::uint64_t>(now / 1000));
    return last_id;
  }

  // --- the data service ---------------------------------------------------------

  void ask(Account& account, wire::ServiceRequest request, std::int64_t now) {
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(options.gateway_id);
    request.correlation_id(++last_correlation);
    account.asked = request;
    account.asking = true;
    account.asked_at = now;
    ports->to_data_service(request);
  }

  void ask_lease(Account& account, wire::LeaseAction action, std::int64_t now) {
    wire::LeaseRequest body;
    body.action(action);
    body.account_id(account.account_id);
    body.gateway_id(options.gateway_id);
    wire::ServiceRequest request;
    request.body().lease(body);
    if (action == wire::LeaseAction::ACQUIRE) {
      ask(account, request, now);
      return;
    }
    // A renewal or a release goes beside whatever else is asked.
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(options.gateway_id);
    request.correlation_id(++last_correlation);
    if (action == wire::LeaseAction::RENEW) {
      account.renewal = request.correlation_id();
    }
    ports->to_data_service(request);
  }

  void ask_account(Account& account, const std::string& after, std::int64_t now) {
    wire::AccountLoadRequest body;
    body.account_id(account.account_id);
    body.after_symbol(after);
    wire::ServiceRequest request;
    request.body().account_load(body);
    ask(account, request, now);
  }

  void ask_orders(Account& account, std::uint64_t cursor, std::int64_t now) {
    wire::OrderStatusRequest body;
    body.account_id(account.account_id);
    body.open_only(true);
    body.cursor(cursor);
    wire::ServiceRequest request;
    request.body().order_status(body);
    ask(account, request, now);
  }

  // --- accounts -------------------------------------------------------------------

  /// The lease is this gateway's: the engines are told, so that what happens to the account's
  /// orders from here on is told to it.
  void take_over(Account& account, std::int64_t now) {
    account.step = Step::taking;
    account.asking = false;
    account.taking_until = now + options.taken_within;
    for (const std::uint16_t market_id : ports->markets(now)) {
      account.mark(market_id);
      take(account.account_id, market_id, now);
    }
    load_when_taken(account, now);
  }

  /// Loads the account once every engine has answered, or has had its time to.
  void load_when_taken(Account& account, std::int64_t now) {
    if (now < account.taking_until && !std::ranges::all_of(account.marks, &Mark::answered)) {
      return;
    }
    load(account, Step::account, now);
  }

  /// Asks the data service for the account from the start: `Step::account` with its open orders
  /// after, `Step::reloading` for its cash and shares alone.
  void load(Account& account, Step step, std::int64_t now) {
    account.step = step;
    account.load_at = 0;
    account.holdings.clear();
    ask_account(account, "", now);
  }

  /// The account's cash and shares may be other than what is kept here. What the data service
  /// says must count every fill applied so far; those applied until it answers are kept beside.
  void load_again(Account& account, std::int64_t now) {
    if (account.step == Step::reloading) {
      account.changed_again = true;
      return;
    }
    if (account.step == Step::account || account.step == Step::orders) {
      load(account, Step::account, now);  // what was answered may be from before the change
      return;
    }
    if (account.step != Step::active) {
      return;  // not asked for yet
    }
    account.meanwhile.clear();
    for (Mark& mark : account.marks) {
      mark.at_least = std::max(mark.taken, mark.last_fill);
    }
    load(account, Step::reloading, now);
  }

  /// Whether an answer is of use: it counts what it must, and the same as the page before it.
  static bool is_whole(const Account& account, const std::vector<wire::Counted>& counted,
                       bool first) {
    return (first || counted == account.page_counts) &&
           std::ranges::all_of(account.marks, [&](const Mark& mark) {
             return counted_of(counted, mark.market_id) >= mark.at_least;
           });
  }

  /// An engine has said that the account's orders are this gateway's from here on. False when
  /// the account cannot be kept: it was loaded before that, and what happened to its orders in
  /// between was told to nobody.
  bool taken(Account& account, const wire::ExecutionReport& report, std::int64_t now) {
    Mark& mark = account.mark(report.market_id());
    if (mark.answered && report.affected_orders() == 0) {
      return true;  // asked twice
    }
    mark.answered = true;
    mark.taken = report.report_seq();
    mark.at_least = std::max(mark.at_least, mark.taken);
    switch (account.step) {
      case Step::acquiring:
        return true;
      case Step::taking:
        load_when_taken(account, now);
        return true;
      case Step::account:
      case Step::orders:
        load(account, Step::account, now);
        return true;
      case Step::active:
      case Step::reloading:
        break;
    }
    bool loaded_there = report.affected_orders() > 0;
    orders.for_each([&](std::uint64_t, const Order& order) {
      loaded_there = loaded_there || (order.account_id == account.account_id &&
                                      order.market_id == mark.market_id && order.as_of != 0);
    });
    if (loaded_there) {
      return false;
    }
    load_again(account, now);
    return true;
  }

  /// Ends every session of the account and forgets it; its orders stay at the engine.
  void drop(std::uint64_t account_id, EndReason reason, bool release, std::int64_t now) {
    const auto found = accounts.find(account_id);
    if (found == accounts.end()) {
      return;
    }
    Account& account = found->second;
    if (release) {
      ask_lease(account, wire::LeaseAction::RELEASE, now);
    }
    const std::vector<SessionId> ending = std::move(account.sessions);
    forget_orders(account_id);
    accounts.erase(found);
    for (const SessionId id : ending) {
      if (const auto session = sessions.find(id); session != sessions.end()) {
        SessionSink* const sink = session->second.sink;
        sessions.erase(session);
        sink->ended(reason);
      }
    }
  }

  void forget_orders(std::uint64_t account_id) {
    std::vector<std::uint64_t> gone;
    orders.for_each([&](std::uint64_t id, const Order& order) {
      if (order.account_id == account_id) {
        gone.push_back(id);
      }
    });
    for (const std::uint64_t id : gone) {
      forget(id);
    }
    gone.clear();
    requests.for_each([&](std::uint64_t id, const Request& request) {
      if (request.account_id == account_id) {
        gone.push_back(id);
      }
    });
    for (const std::uint64_t id : gone) {
      requests.erase(id);
    }
  }

  /// Takes an order out of the tables, with the numbers its session knew it by.
  void forget(std::uint64_t id) {
    if (const Order* const order = orders.find(id)) {
      if (order->session != 0) {
        by_session.erase(key_of(order->session, order->session_order_id));
      }
      if (order->replacement != 0 && order->replacement_session != 0) {
        by_session.erase(key_of(order->replacement_session, order->replacement_session_order_id));
      }
      if (order->exchange_id != 0) {
        by_exchange.erase(order->exchange_id);
      }
      orders.erase(id);
    }
  }

  /// The exchange's id of an order, as a report has just said it.
  void known_as(std::uint64_t id, Order& order, std::uint64_t exchange_id) {
    if (exchange_id != 0 && order.exchange_id != exchange_id) {
      if (order.exchange_id != 0) {
        by_exchange.erase(order.exchange_id);
      }
      order.exchange_id = exchange_id;
      by_exchange.erase(exchange_id);
      by_exchange.insert(exchange_id, id);
    }
  }

  /// Whether a report about an order of the account is in what was loaded of its orders.
  static bool is_known(const Mark& mark, const Order* order, std::uint64_t report_seq) {
    return report_seq != 0 && report_seq <= (order != nullptr ? order->as_of : mark.orders_as_of);
  }

  /// A fill has been applied, or is counted already: what is asked for again must count it too.
  static void note_fill(Account& account, const wire::ExecutionReport& report) {
    Mark& mark = account.mark(report.market_id());
    mark.last_fill = std::max(mark.last_fill, report.report_seq());
    if (account.step == Step::reloading) {
      account.meanwhile.push_back({.market_id = report.market_id(),
                                   .report_seq = report.report_seq(),
                                   .symbol = symbol_key(report.symbol().c_str()),
                                   .shares = shares_of(report),
                                   .price = report.last_price()});
    }
  }

  /// A report that is in what was loaded of its order: its fill may yet be missing in the cash and
  /// the shares, which were loaded before the orders. True when it was.
  static bool count_known(Account& account, const wire::ExecutionReport& report) {
    if (report.exec_type() != wire::ExecType::TRADE ||
        report.report_seq() <= account.mark(report.market_id()).counted) {
      return false;
    }
    account.risk->moved(symbol_key(report.symbol().c_str()), shares_of(report),
                        report.last_price());
    note_fill(account, report);
    return true;
  }

  /// Every session of the account that is ready is told that its cash or shares are others.
  void tell_changed(const Account& account) {
    for (const SessionId told : account.sessions) {
      if (const auto session = sessions.find(told);
          session != sessions.end() && session->second.ready) {
        session->second.sink->changed();
      }
    }
  }

  /// The account's cash, shares and open orders are known: it trades from here. Gives back the
  /// reports that came meanwhile and are not in what was loaded.
  std::vector<wire::ExecutionReport> activate(Account& account, std::int64_t now) {
    account.risk = std::make_unique<AccountRisk>(account.cash, account.holdings, options.limits);
    for (const wire::ExecutionReport& open : account.open_orders) {
      adopt(account, open);
      if (Order* const order = orders.find(open.client_order_id())) {
        order->as_of = open.report_seq();
      }
    }
    account.open_orders.clear();
    std::vector<wire::ExecutionReport> after;
    for (const wire::ExecutionReport& report : std::exchange(account.early, {})) {
      if (is_known(account.mark(report.market_id()), orders.find(report.client_order_id()),
                   report.report_seq())) {
        count_known(account, report);
      } else {
        after.push_back(report);
      }
    }
    // An engine that has not answered yet is told again until it does.
    for (const std::uint16_t market_id : account.markets) {
      if (!account.mark(market_id).answered) {
        take(account.account_id, market_id, now);
      }
    }
    account.step = Step::active;
    account.asking = false;
    account.renew_at = now + options.lease_renewal;
    for (const SessionId id : account.sessions) {
      if (const auto session = sessions.find(id);
          session != sessions.end() && !session->second.ready) {
        session->second.ready = true;
        session->second.sink->ready();
      }
    }
    return after;
  }

  /// How many shares a fill gave its account: fewer than none when it sold.
  static std::int64_t shares_of(const wire::ExecutionReport& report) {
    return report.side() == wire::Side::BUY ? report.last_quantity() : -report.last_quantity();
  }

  /// An order that is open at the engine and was not placed through this account's sessions.
  void adopt(Account& account, const wire::ExecutionReport& report) {
    const std::uint64_t id = report.client_order_id();
    const SymbolKey symbol = symbol_key(report.symbol().c_str());
    const std::optional<SymbolInfo> info = ports->symbol(symbol);
    if (id == 0 || orders.find(id) != nullptr || !account.risk || report.leaves_quantity() <= 0) {
      return;
    }
    const bool has_limit = report.price() > 0;
    const std::int64_t band = info.value_or(SymbolInfo{}).far_band;
    const std::int64_t reserve = has_limit ? report.price() : band > 0 ? band : report.stop_price();
    Order* const adopted = orders.insert(id, Order{.account_id = account.account_id,
                                                   .symbol = symbol,
                                                   .market_id = report.market_id(),
                                                   .has_limit = has_limit,
                                                   .awaiting = false});
    if (adopted == nullptr) {
      return;
    }
    known_as(id, *adopted, report.order_id());
    account.risk->adopt({.client_order_id = id,
                         .symbol = symbol,
                         .buy = report.side() == wire::Side::BUY,
                         .quantity = report.quantity(),
                         .reserve_price = std::max<std::int64_t>(reserve, 1)},
                        report.quantity() - report.leaves_quantity());
    note_market(account, report.market_id());
  }

  /// Tells a market's engine that the account's orders there are this gateway's. Asked again
  /// until the engine has answered.
  void take(std::uint64_t account_id, std::uint16_t market_id, std::int64_t now) {
    const std::uint64_t request_id = next_id(now);
    wire::OrderTake body;
    body.account_id(account_id);
    body.client_order_id(request_id);
    wire::OrderRequest request;
    request.body().take(body);
    // The market is kept where a symbol would be: a request that gets no answer is made again.
    if (requests.insert(request_id, Request{.kind = Request::Kind::take,
                                            .account_id = account_id,
                                            .symbol = market_id}) != nullptr) {
      send(market_id, request);
      waiting.push_back({.deadline = now + options.report_timeout, .id = request_id});
    }
  }

  static void note_market(Account& account, std::uint16_t market_id) {
    if (std::ranges::find(account.markets, market_id) == account.markets.end()) {
      account.markets.push_back(market_id);
    }
  }

  // --- to the engine ----------------------------------------------------------------

  bool send(std::uint16_t market_id, wire::OrderRequest& request) {
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.market_id(market_id);
    request.gateway_id(options.gateway_id);
    // The number is taken only when the request has gone: the engine sees no gap for one that did
    // not.
    request.gateway_seq(gateway_seq[market_id] + 1);
    if (!ports->to_engine(request)) {
      return false;
    }
    ++gateway_seq[market_id];
    return true;
  }

  // --- to the sessions ----------------------------------------------------------------

  /// The gateway's own answer to a request it does not pass on.
  void refuse(const Session& session, wire::ExecType type, wire::RejectReason reason,
              std::uint64_t session_request_id, std::uint64_t session_order_id,
              const std::string& symbol, std::int64_t now) const {
    wire::ExecutionReport report;
    report.timestamp(now);
    report.gateway_id(options.gateway_id);
    report.account_id(session.options.account_id);
    report.client_order_id(session_request_id);
    report.original_client_order_id(session_order_id);
    report.exec_type(type);
    report.order_status(wire::OrderStatus::CLOSED_REJECTED);
    report.reject_reason(reason);
    report.symbol(symbol);
    session.sink->report(report);
  }

  /// Gives a report to the session it is for, and to the account's web
  /// sessions, each with the numbers that session knows.
  void deliver(const Account& account, wire::ExecutionReport report, SessionId owner,
               std::uint64_t session_request_id, std::uint64_t session_order_id) {
    for (const SessionId id : account.sessions) {
      const auto session = sessions.find(id);
      if (session == sessions.end() || !session->second.ready) {
        continue;
      }
      const bool own = id == owner;
      // A FIX session is told of its own orders, and of those that no session of now placed
      // (an earlier one's, or another gateway's before this one took the account).
      if (!own && owner != 0 && session->second.options.kind == SessionKind::fix) {
        continue;
      }
      report.client_order_id(own ? session_request_id : 0);
      report.original_client_order_id(own ? session_order_id : 0);
      session->second.sink->report(report);
    }
  }

  /// A session, if it is there and may trade now; a request of one that may
  /// not is answered here.
  Session* trading(SessionId id, wire::ExecType type, std::uint64_t session_request_id,
                   std::uint64_t session_order_id, const std::string& symbol, std::int64_t now) {
    const auto found = sessions.find(id);
    if (found == sessions.end()) {
      return nullptr;
    }
    Session& session = found->second;
    switch (session.limiter.message(now)) {
      case RateLimiter::Verdict::allowed:
        break;
      case RateLimiter::Verdict::refused:
        refuse(session, type, wire::RejectReason::RATE_LIMIT_EXCEEDED, session_request_id,
               session_order_id, symbol, now);
        return nullptr;
      case RateLimiter::Verdict::log_out: {
        SessionSink* const sink = session.sink;
        end_session(id, now);
        sink->ended(EndReason::rate_limit);
        return nullptr;
      }
    }
    if (!session.ready) {
      refuse(session, type, wire::RejectReason::EXCHANGE_BUSY, session_request_id, session_order_id,
             symbol, now);
      return nullptr;
    }
    return &session;
  }

  /// Takes a session away, cancelling its account's orders if it asked for
  /// that, and lets the account go when it was the last.
  void end_session(SessionId id, std::int64_t now) {
    const auto found = sessions.find(id);
    if (found == sessions.end()) {
      return;
    }
    const SessionOptions gone = found->second.options;
    sessions.erase(found);
    const auto held = accounts.find(gone.account_id);
    if (held == accounts.end()) {
      return;
    }
    Account& account = held->second;
    std::erase(account.sessions, id);
    if (gone.cancel_on_disconnect && account.risk) {
      for (const std::uint16_t market_id : account.markets) {
        wire::OrderMassCancel body;
        body.account_id(account.account_id);
        body.client_order_id(next_id(now));
        body.scope(wire::MassCancelScope::ALL_ORDERS);
        wire::OrderRequest request;
        request.body().mass_cancel(body);
        send(market_id, request);
      }
    }
    // Orders of the session that is gone are nobody's in particular now.
    orders.for_each([&](std::uint64_t, const Order& order) {
      if (order.session == id) {
        by_session.erase(key_of(id, order.session_order_id));
      }
      if (order.replacement != 0 && order.replacement_session == id) {
        by_session.erase(key_of(id, order.replacement_session_order_id));
      }
    });
    if (account.sessions.empty()) {
      drop(gone.account_id, EndReason::lease_lost, true, now);
    }
  }
};

Sessions::Sessions(const SessionsOptions& options, Ports& ports)
    : state_(std::make_unique<State>(options, ports)) {}
Sessions::~Sessions() = default;

SessionId Sessions::open(const SessionOptions& options, SessionSink& sink, std::int64_t now) {
  State& state = *state_;
  state.clock = now;
  const SessionId id = ++state.last_session;
  state.sessions.emplace(
      id, Session{.options = options,
                  .sink = &sink,
                  .limiter = RateLimiter(rate_of(state.options, options.kind), now)});
  const auto [found, is_new] = state.accounts.try_emplace(options.account_id);
  Account& account = found->second;
  account.sessions.push_back(id);
  if (is_new) {
    account.account_id = options.account_id;
    account.give_up_at = now + state.options.start_timeout;
    state.ask_lease(account, wire::LeaseAction::ACQUIRE, now);
  } else if (account.step == Step::active || account.step == Step::reloading) {
    state.sessions.at(id).ready = true;
    sink.ready();
  }
  return id;
}

void Sessions::close(SessionId session, std::int64_t now) { state_->end_session(session, now); }

void Sessions::submit(SessionId id, wire::OrderNew order, std::int64_t now) {
  State& state = *state_;
  const std::uint64_t theirs = order.client_order_id();
  const std::string symbol = order.symbol().c_str();
  Session* const session = state.trading(id, wire::ExecType::REJECTED, theirs, 0, symbol, now);
  if (session == nullptr) {
    return;
  }
  const auto refuse = [&](wire::RejectReason reason) {
    state.refuse(*session, wire::ExecType::REJECTED, reason, theirs, 0, symbol, now);
  };
  Account& account = state.accounts.at(session->options.account_id);
  const SymbolKey key = symbol_key(symbol);
  const std::optional<SymbolInfo> info = state.ports->symbol(key);
  if (!info) {
    refuse(wire::RejectReason::UNKNOWN_SYMBOL);
    return;
  }
  if (theirs == 0 || theirs >= kSessionOrderIds ||
      state.by_session.find(key_of(id, theirs)) != nullptr) {
    refuse(wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID);
    return;
  }
  const bool has_limit =
      order.type() == wire::OrderType::LIMIT || order.type() == wire::OrderType::STOP_LIMIT;
  const std::int64_t reserve = has_limit ? order.price() : info->far_band;
  if (!has_limit && reserve <= 0) {
    // Nothing is known of what it could trade at: it cannot be set aside for.
    refuse(wire::RejectReason::EXCHANGE_BUSY);
    return;
  }
  const std::uint64_t ours = state.next_id(now);
  const wire::RejectReason verdict = account.risk->place({.client_order_id = ours,
                                                          .symbol = key,
                                                          .buy = order.side() == wire::Side::BUY,
                                                          .quantity = order.quantity(),
                                                          .reserve_price = reserve});
  if (verdict != wire::RejectReason::NONE) {
    refuse(verdict);
    return;
  }
  const bool kept = state.orders.insert(ours, Order{.account_id = account.account_id,
                                                    .session = id,
                                                    .session_order_id = theirs,
                                                    .symbol = key,
                                                    .market_id = info->market_id,
                                                    .has_limit = has_limit}) != nullptr &&
                    state.by_session.insert(key_of(id, theirs), ours) != nullptr;
  // The account is the session's, whatever the client wrote.
  order.account_id(account.account_id);
  order.client_order_id(ours);
  if (order.self_trade_prevention() == wire::SelfTradePrevention::ACCOUNT_DEFAULT) {
    // What the account's owner chose for orders that do not say. An account that has
    // chosen nothing leaves it to the engine, which cancels the newer order.
    order.self_trade_prevention(account.self_trade);
  }
  wire::OrderRequest request;
  request.body().new_order(order);
  if (!kept || !state.send(info->market_id, request)) {
    account.risk->closed(ours);
    state.forget(ours);
    refuse(wire::RejectReason::EXCHANGE_BUSY);
    return;
  }
  State::note_market(account, info->market_id);
  state.waiting.push_back({.deadline = now + state.options.report_timeout, .id = ours});
}

void Sessions::cancel(SessionId id, const wire::OrderCancel& cancel, std::int64_t now) {
  State& state = *state_;
  const std::uint64_t theirs = cancel.client_order_id();
  const std::uint64_t their_order = cancel.original_client_order_id();
  const std::string symbol = cancel.symbol().c_str();
  Session* const session =
      state.trading(id, wire::ExecType::CANCEL_REJECTED, theirs, their_order, symbol, now);
  if (session == nullptr) {
    return;
  }
  const auto refuse = [&](wire::RejectReason reason) {
    state.refuse(*session, wire::ExecType::CANCEL_REJECTED, reason, theirs, their_order, symbol,
                 now);
  };
  // By the session's own number for it, or by the exchange's id for an order of the account
  // that the session did not place.
  const std::uint64_t* const ours = their_order != 0
                                        ? state.by_session.find(key_of(id, their_order))
                                        : state.by_exchange.find(cancel.order_id());
  const Order* const order = ours != nullptr ? state.orders.find(*ours) : nullptr;
  if (order == nullptr || order->account_id != session->options.account_id) {
    refuse(wire::RejectReason::UNKNOWN_ORDER);
    return;
  }
  const std::uint64_t request_id = state.next_id(now);
  wire::OrderCancel body;
  body.account_id(order->account_id);
  body.client_order_id(request_id);
  body.original_client_order_id(*ours);
  // A session that names the order by the exchange's id need not say what it is of.
  body.symbol(symbol.empty() ? symbol_text(order->symbol) : symbol);
  wire::OrderRequest request;
  request.body().cancel(body);
  if (state.requests.insert(request_id, Request{.kind = Request::Kind::cancel,
                                                .account_id = order->account_id,
                                                .session = id,
                                                .session_request_id = theirs,
                                                .order = *ours,
                                                .session_order_id = their_order,
                                                .symbol = order->symbol}) == nullptr ||
      !state.send(order->market_id, request)) {
    state.requests.erase(request_id);
    refuse(wire::RejectReason::EXCHANGE_BUSY);
    return;
  }
  state.waiting.push_back({.deadline = now + state.options.report_timeout, .id = request_id});
}

void Sessions::replace(SessionId id, const wire::OrderReplace& replace, std::int64_t now) {
  State& state = *state_;
  const std::uint64_t theirs = replace.client_order_id();
  const std::uint64_t their_order = replace.original_client_order_id();
  const std::string symbol = replace.symbol().c_str();
  Session* const session =
      state.trading(id, wire::ExecType::CANCEL_REJECTED, theirs, their_order, symbol, now);
  if (session == nullptr) {
    return;
  }
  const auto refuse = [&](wire::RejectReason reason) {
    state.refuse(*session, wire::ExecType::CANCEL_REJECTED, reason, theirs, their_order, symbol,
                 now);
  };
  // As a cancel names it: by the session's own number, or by the exchange's id for an order of
  // the account that the session did not place, which is the session's once it is replaced.
  const std::uint64_t* const found = their_order != 0
                                         ? state.by_session.find(key_of(id, their_order))
                                         : state.by_exchange.find(replace.order_id());
  Order* const order = found != nullptr ? state.orders.find(*found) : nullptr;
  if (order == nullptr || order->account_id != session->options.account_id) {
    refuse(wire::RejectReason::UNKNOWN_ORDER);
    return;
  }
  const std::uint64_t ours = *found;
  if (theirs == 0 || theirs >= kSessionOrderIds ||
      state.by_session.find(key_of(id, theirs)) != nullptr) {
    refuse(wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID);
    return;
  }
  Account& account = state.accounts.at(order->account_id);
  const std::optional<SymbolInfo> info = state.ports->symbol(order->symbol);
  const std::int64_t reserve =
      order->has_limit ? replace.price() : info.value_or(SymbolInfo{}).far_band;
  const std::uint64_t replacement = state.next_id(now);
  const wire::RejectReason verdict = account.risk->replace(
      ours,
      {.client_order_id = replacement, .quantity = replace.quantity(), .reserve_price = reserve});
  if (verdict != wire::RejectReason::NONE) {
    refuse(verdict);
    return;
  }
  wire::OrderReplace body = replace;
  body.account_id(order->account_id);
  body.client_order_id(replacement);
  body.original_client_order_id(ours);
  body.order_id(0);
  if (symbol.empty()) {
    body.symbol(symbol_text(order->symbol));
  }
  wire::OrderRequest request;
  request.body().replace(body);
  if (state.requests.insert(replacement, Request{.kind = Request::Kind::replace,
                                                 .account_id = order->account_id,
                                                 .session = id,
                                                 .session_request_id = theirs,
                                                 .order = ours,
                                                 .session_order_id = their_order,
                                                 .symbol = order->symbol}) == nullptr ||
      state.by_session.insert(key_of(id, theirs), ours) == nullptr ||
      !state.send(order->market_id, request)) {
    state.requests.erase(replacement);
    state.by_session.erase(key_of(id, theirs));
    account.risk->replace_refused(ours);
    refuse(wire::RejectReason::EXCHANGE_BUSY);
    return;
  }
  order->replacement = replacement;
  order->replacement_session = id;
  order->replacement_session_order_id = theirs;
  state.waiting.push_back({.deadline = now + state.options.report_timeout, .id = replacement});
}

bool Sessions::counted(SessionId id, std::int64_t now) {
  State& state = *state_;
  const auto found = state.sessions.find(id);
  if (found == state.sessions.end()) {
    return false;
  }
  switch (found->second.limiter.message(now)) {
    case RateLimiter::Verdict::allowed:
      return true;
    case RateLimiter::Verdict::refused:
      return false;
    case RateLimiter::Verdict::log_out: {
      SessionSink* const sink = found->second.sink;
      state.end_session(id, now);
      sink->ended(EndReason::rate_limit);
      return false;
    }
  }
  return false;
}

void Sessions::mass_cancel(SessionId id, const wire::OrderMassCancel& cancel, std::int64_t now) {
  State& state = *state_;
  const std::uint64_t theirs = cancel.client_order_id();
  const std::string symbol = cancel.symbol().c_str();
  Session* const session =
      state.trading(id, wire::ExecType::CANCEL_REJECTED, theirs, 0, symbol, now);
  if (session == nullptr) {
    return;
  }
  Account& account = state.accounts.at(session->options.account_id);
  // The symbol's market, or every market the account has had orders in.
  std::vector<std::uint16_t> markets;
  if (cancel.scope() == wire::MassCancelScope::SYMBOL_ORDERS) {
    const std::optional<SymbolInfo> info = state.ports->symbol(symbol_key(symbol));
    if (!info) {
      state.refuse(*session, wire::ExecType::CANCEL_REJECTED, wire::RejectReason::UNKNOWN_SYMBOL,
                   theirs, 0, symbol, now);
      return;
    }
    markets.push_back(info->market_id);
  } else {
    markets = account.markets;
    if (markets.empty()) {
      // It has no orders anywhere: done, with nothing cancelled.
      wire::ExecutionReport done;
      done.timestamp(now);
      done.gateway_id(state.options.gateway_id);
      done.account_id(account.account_id);
      done.client_order_id(theirs);
      done.exec_type(wire::ExecType::MASS_CANCEL_DONE);
      session->sink->report(done);
      return;
    }
  }
  // One request to each market, and one answer to the session when all have answered.
  std::uint64_t group = 0;
  bool failed = false;
  for (const std::uint16_t market_id : markets) {
    const std::uint64_t request_id = state.next_id(now);
    group = group == 0 ? request_id : group;
    wire::OrderMassCancel body = cancel;
    body.account_id(account.account_id);
    body.client_order_id(request_id);
    wire::OrderRequest request;
    request.body().mass_cancel(body);
    if (state.requests.insert(request_id, Request{.kind = Request::Kind::mass_cancel,
                                                  .account_id = account.account_id,
                                                  .session = id,
                                                  .session_request_id = theirs,
                                                  .group = group}) == nullptr ||
        !state.send(market_id, request)) {
      state.requests.erase(request_id);
      failed = true;
      continue;
    }
    ++state.masses[group].outstanding;
    state.waiting.push_back({.deadline = now + state.options.report_timeout, .id = request_id});
  }
  const auto mass = state.masses.find(group);
  if (mass == state.masses.end()) {
    // No market took it.
    state.refuse(*session, wire::ExecType::CANCEL_REJECTED, wire::RejectReason::EXCHANGE_BUSY,
                 theirs, 0, symbol, now);
  } else {
    mass->second.failed = failed;
  }
}

void Sessions::on_reply(const wire::ServiceReply& reply, std::int64_t now) {
  State& state = *state_;
  state.clock = now;
  if (reply.requester_id() != state.options.gateway_id) {
    return;
  }
  // A renewal's answer, whichever account it is of.
  if (reply.body()._d() == wire::RpcKind::LEASE) {
    for (auto& [id, account] : state.accounts) {
      if (account.renewal != reply.correlation_id()) {
        continue;
      }
      account.renewal = 0;
      if (reply.status() == wire::RpcStatus::RPC_OK && reply.body().lease().granted()) {
        account.lease_expires = reply.body().lease().expires_at();
      } else if (reply.status() == wire::RpcStatus::RPC_OK ||
                 reply.status() == wire::RpcStatus::RPC_NOT_FOUND) {
        // A renewal is refused when another gateway has asked for the account
        // (the same as being told to let go, which may be a moment behind):
        // it is released at once, so that the other need not wait for it to
        // run out. Or the account is gone.
        const bool wanted = reply.status() == wire::RpcStatus::RPC_OK;
        state.drop(id, wanted ? EndReason::kicked : EndReason::no_account, wanted, now);
      }
      return;
    }
  }
  for (auto& [id, account] : state.accounts) {
    if (!account.asking || account.asked.correlation_id() != reply.correlation_id()) {
      continue;
    }
    if (reply.status() == wire::RpcStatus::RPC_NOT_FOUND) {
      state.drop(id, EndReason::no_account, account.step != Step::acquiring, now);
      return;
    }
    if (reply.status() != wire::RpcStatus::RPC_OK) {
      return;  // asked again when its time is up
    }
    switch (account.step) {
      case Step::acquiring:
        if (reply.body()._d() != wire::RpcKind::LEASE) {
          return;
        }
        if (!reply.body().lease().granted()) {
          // Held by another gateway, which has now been told: asked again shortly.
          account.asked_at = now - state.options.ask_again + kAcquireAgain;
          return;
        }
        account.lease_expires = reply.body().lease().expires_at();
        state.take_over(account, now);
        return;
      case Step::taking:
        return;
      case Step::account:
      case Step::reloading: {
        if (reply.body()._d() != wire::RpcKind::ACCOUNT_LOAD) {
          return;
        }
        const wire::AccountPage& page = reply.body().account();
        const bool first = account.asked.body().account_load().after_symbol().size() == 0;
        if (!State::is_whole(account, page.counted(), first)) {
          // Soon the first time, when a commit is all that is missing; then ever later, for as
          // long as the data service has much to catch up with.
          account.asking = false;
          account.behind_for =
              std::clamp(account.behind_for * 2, state.options.ask_when_behind, kBehindAtMost);
          account.load_at = now + account.behind_for;
          return;
        }
        account.page_counts = page.counted();
        account.behind_for = 0;
        account.cash = page.cash();
        account.self_trade = page.self_trade_prevention();
        for (const wire::Position& position : page.positions()) {
          account.holdings.push_back({.symbol = symbol_key(position.symbol().c_str()),
                                      .quantity = position.quantity(),
                                      .cost = position.cost()});
        }
        if (!page.last_page() && !page.positions().empty()) {
          state.ask_account(account, page.positions().back().symbol().c_str(), now);
          return;
        }
        for (const wire::Counted& market : page.counted()) {
          account.mark(market.market_id()).counted = market.report_seq();
        }
        if (account.step == Step::reloading) {
          // Its cash and shares were changed from outside: what it has now, with its orders as they
          // are, and with the fills that the data service had not counted yet.
          account.risk->reset_to(account.cash, account.holdings);
          for (const Fill& fill : std::exchange(account.meanwhile, {})) {
            if (fill.report_seq > account.mark(fill.market_id).counted) {
              account.risk->moved(fill.symbol, fill.shares, fill.price);
            }
          }
          account.step = Step::active;
          account.asking = false;
          if (std::exchange(account.changed_again, false)) {
            state.load_again(account, now);
          }
          state.tell_changed(account);
          return;
        }
        account.step = Step::orders;
        account.open_orders.clear();
        state.ask_orders(account, 0, now);
        return;
      }
      case Step::orders: {
        if (reply.body()._d() != wire::RpcKind::ORDER_STATUS) {
          return;
        }
        const wire::OrderStatusPage& page = reply.body().order_status();
        if (account.asked.body().order_status().cursor() == 0) {
          for (const wire::Counted& market : page.counted()) {
            account.mark(market.market_id()).orders_as_of = market.report_seq();
          }
        }
        account.open_orders.insert(account.open_orders.end(), page.orders().begin(),
                                   page.orders().end());
        if (page.next_cursor() != 0) {
          state.ask_orders(account, page.next_cursor(), now);
          return;
        }
        for (const wire::ExecutionReport& report : state.activate(account, now)) {
          on_report(report);
        }
        return;
      }
      case Step::active:
        return;
    }
  }
}

void Sessions::on_event(const wire::AccountEvent& event, std::int64_t now) {
  State& state = *state_;
  state.clock = now;
  const auto found = state.accounts.find(event.account_id());
  if (found == state.accounts.end()) {
    return;
  }
  Account& account = found->second;
  switch (event.kind()) {
    case wire::AccountEventKind::LEASE_KICK:
      if (event.gateway_id() == state.options.gateway_id) {
        state.drop(event.account_id(), EndReason::kicked, true, now);
      }
      return;
    case wire::AccountEventKind::ACCOUNT_MERGED:
      state.drop(event.account_id(), EndReason::no_account, true, now);
      return;
    case wire::AccountEventKind::ACCOUNT_RESET:
    case wire::AccountEventKind::ACCOUNT_CREDITED:
    case wire::AccountEventKind::ACCOUNT_CHANGED:
      state.load_again(account, now);
      return;
  }
}

void Sessions::on_report(const wire::ExecutionReport& report) {
  State& state = *state_;
  if (report.gateway_id() != state.options.gateway_id) {
    return;
  }
  const auto held = state.accounts.find(report.account_id());
  if (held == state.accounts.end()) {
    return;  // an account this gateway no longer holds: its next gateway loads it
  }
  Account& account = held->second;
  const wire::ExecType type = report.exec_type();
  if (type == wire::ExecType::ORDERS_TAKEN) {
    // The engine's answer to this gateway taking the account's orders: no session's affair.
    state.requests.erase(report.client_order_id());
    if (!state.taken(account, report, state.clock)) {
      state.drop(report.account_id(), EndReason::lease_lost, true, state.clock);
    }
    return;
  }
  if (!account.risk) {
    if (account.step != Step::acquiring) {
      account.early.push_back(report);
    }
    return;
  }
  AccountRisk& risk = *account.risk;
  // A cancel, a replace and their refusals name the request first and the order second.
  const bool by_request = report.original_client_order_id() != 0 &&
                          (type == wire::ExecType::CANCELED || type == wire::ExecType::REPLACED ||
                           type == wire::ExecType::CANCEL_REJECTED);
  const std::uint64_t order_id =
      by_request ? report.original_client_order_id() : report.client_order_id();
  const Request* const request = by_request || type == wire::ExecType::MASS_CANCEL_DONE
                                     ? state.requests.find(report.client_order_id())
                                     : nullptr;
  Order* order = state.orders.find(order_id);
  Mark& mark = account.mark(report.market_id());
  if (State::is_known(mark, order, report.report_seq())) {
    if (State::count_known(account, report)) {
      state.tell_changed(account);
    }
    return;
  }
  if (order == nullptr &&
      (type == wire::ExecType::ORDER_ACCEPTED || type == wire::ExecType::TRADE)) {
    // One the gateway had given up waiting for, or never knew: it is open all the same.
    wire::ExecutionReport before = report;
    before.leaves_quantity(report.leaves_quantity() + report.last_quantity());
    state.adopt(account, before);
    order = state.orders.find(order_id);
  }
  SessionId owner = order != nullptr ? order->session : 0;
  if (owner != 0 && !state.sessions.contains(owner)) {
    owner = 0;  // the session that placed it is gone: it is nobody's in particular
  }
  std::uint64_t their_request = order != nullptr ? order->session_order_id : 0;
  std::uint64_t their_order = 0;
  // The engine names a mass cancel in the report of every order it cancels,
  // and then says it is done. Until then the request stands, and each order's
  // session is told of its order as of any cancel it did not ask for.
  const bool swept = request != nullptr && request->kind == Request::Kind::mass_cancel &&
                     type != wire::ExecType::MASS_CANCEL_DONE;
  if (request != nullptr && !swept) {
    owner = request->session;
    their_request = request->session_request_id;
    their_order = request->session_order_id;
  }

  switch (type) {
    case wire::ExecType::ORDER_ACCEPTED:
      if (order != nullptr) {
        order->awaiting = false;
        state.known_as(order_id, *order, report.order_id());
      }
      break;
    case wire::ExecType::TRADE: {
      const bool counted = report.report_seq() != 0 && report.report_seq() <= mark.counted;
      if (order != nullptr) {
        order->awaiting = false;
        state.known_as(order_id, *order, report.order_id());
        risk.filled(order_id, report.last_quantity(), report.last_price(), counted);
        if (!risk.is_open(order_id)) {
          state.forget(order_id);
        }
      } else if (!counted) {
        risk.moved(symbol_key(report.symbol().c_str()), State::shares_of(report),
                   report.last_price());
      }
      State::note_fill(account, report);
      break;
    }
    case wire::ExecType::CANCELED:
    case wire::ExecType::EXPIRED:
    case wire::ExecType::REJECTED:
      risk.closed(order_id);
      state.forget(order_id);
      break;
    case wire::ExecType::REPLACED:
      if (order != nullptr && order->replacement == report.client_order_id()) {
        risk.replaced(order_id);
        Order next = *order;
        // It is whose asked for the replacement, under the number they gave it; nobody's in
        // particular when they have gone.
        const bool asker_here = state.sessions.contains(order->replacement_session);
        next.session = asker_here ? order->replacement_session : 0;
        next.session_order_id = asker_here ? order->replacement_session_order_id : 0;
        next.replacement = 0;
        next.replacement_session = 0;
        next.replacement_session_order_id = 0;
        if (order->session != 0) {
          state.by_session.erase(key_of(order->session, order->session_order_id));
        }
        if (order->replacement_session != 0) {
          state.by_session.erase(
              key_of(order->replacement_session, order->replacement_session_order_id));
        }
        if (next.exchange_id != 0) {
          state.by_exchange.erase(next.exchange_id);
        }
        state.orders.erase(order_id);
        if (risk.is_open(report.client_order_id())) {
          state.orders.insert(report.client_order_id(), next);
          if (next.exchange_id != 0) {
            // The exchange's id stays the order's under its new one.
            state.by_exchange.insert(next.exchange_id, report.client_order_id());
          }
          if (next.session != 0) {
            // The session's new number now names the order under its new id.
            state.by_session.erase(key_of(next.session, next.session_order_id));
            state.by_session.insert(key_of(next.session, next.session_order_id),
                                    report.client_order_id());
          }
        } else if (next.session != 0) {
          state.by_session.erase(key_of(next.session, next.session_order_id));
        }
      }
      break;
    case wire::ExecType::CANCEL_REJECTED:
      if (request != nullptr && request->kind == Request::Kind::replace && order != nullptr) {
        risk.replace_refused(order_id);
        if (order->replacement_session != 0) {
          state.by_session.erase(
              key_of(order->replacement_session, order->replacement_session_order_id));
        }
        order->replacement = 0;
        order->replacement_session = 0;
        order->replacement_session_order_id = 0;
      }
      break;
    case wire::ExecType::RESTATED:
      if (order != nullptr) {
        const std::optional<SymbolInfo> info = state.ports->symbol(order->symbol);
        risk.restated(order_id,
                      order->has_limit ? report.price() : info.value_or(SymbolInfo{}).far_band,
                      report.leaves_quantity());
        if (!risk.is_open(order_id)) {
          state.forget(order_id);
        }
      }
      break;
    case wire::ExecType::MASS_CANCEL_DONE:
    case wire::ExecType::TRADE_BREAK:
    case wire::ExecType::ORDERS_TAKEN:
      break;
  }
  const std::uint64_t group = request != nullptr ? request->group : 0;
  if (request != nullptr && !swept) {
    state.requests.erase(report.client_order_id());
  }
  if (type == wire::ExecType::MASS_CANCEL_DONE && group != 0) {
    // One market of a mass cancel has answered: the session is told when all have.
    const auto mass = state.masses.find(group);
    if (mass == state.masses.end()) {
      return;
    }
    mass->second.affected += report.affected_orders();
    if (--mass->second.outstanding > 0) {
      return;
    }
    const MassCancel all = mass->second;
    state.masses.erase(mass);
    if (all.failed) {
      if (const auto session = state.sessions.find(owner); session != state.sessions.end()) {
        state.refuse(session->second, wire::ExecType::CANCEL_REJECTED,
                     wire::RejectReason::EXCHANGE_BUSY, their_request, 0, "", report.timestamp());
      }
      return;
    }
    wire::ExecutionReport done = report;
    done.affected_orders(all.affected);
    state.deliver(account, done, owner, their_request, their_order);
    return;
  }
  state.deliver(account, report, owner, their_request, their_order);
}

void Sessions::reports_lost(std::int64_t now) {
  State& state = *state_;
  std::vector<std::uint64_t> held;
  held.reserve(state.accounts.size());
  for (const auto& [id, account] : state.accounts) {
    held.push_back(id);
  }
  for (const std::uint64_t id : held) {
    state.drop(id, EndReason::lease_lost, true, now);
  }
}

std::int64_t Sessions::unanswered_since() {
  State& state = *state_;
  // They are in the order they were sent; those that were answered are taken away here.
  while (!state.waiting.empty()) {
    const Waiting& oldest = state.waiting.front();
    const Order* const order = state.orders.find(oldest.id);
    if ((order != nullptr && order->awaiting) || state.requests.find(oldest.id) != nullptr) {
      return oldest.deadline - state.options.report_timeout;
    }
    state.waiting.pop_front();
  }
  return 0;
}

void Sessions::tick(std::int64_t now) {
  State& state = *state_;
  state.clock = now;
  // What has waited too long for the engine is answered here.
  while (!state.waiting.empty() && state.waiting.front().deadline <= now) {
    const std::uint64_t id = state.waiting.front().id;
    state.waiting.pop_front();
    if (const Order* const order = state.orders.find(id); order != nullptr && order->awaiting) {
      const auto session = state.sessions.find(order->session);
      const auto account = state.accounts.find(order->account_id);
      const std::uint64_t theirs = order->session_order_id;
      if (account != state.accounts.end() && account->second.risk) {
        account->second.risk->closed(id);
      }
      state.forget(id);
      if (session != state.sessions.end()) {
        state.refuse(session->second, wire::ExecType::REJECTED, wire::RejectReason::EXCHANGE_BUSY,
                     theirs, 0, "", now);
      }
      continue;
    }
    if (const Request* const request = state.requests.find(id)) {
      const Request gone = *request;
      state.requests.erase(id);
      if (gone.kind == Request::Kind::take) {
        // The engine did not answer: asked again, for as long as the account is held.
        if (const auto account = state.accounts.find(gone.account_id);
            account != state.accounts.end() && account->second.step != Step::acquiring) {
          state.take(gone.account_id, static_cast<std::uint16_t>(gone.symbol), now);
        }
        continue;
      }
      if (gone.kind == Request::Kind::mass_cancel) {
        // A market did not answer the mass cancel: it is refused once, when the others have
        // answered or given up too.
        const auto mass = state.masses.find(gone.group);
        if (mass == state.masses.end()) {
          continue;
        }
        mass->second.failed = true;
        if (--mass->second.outstanding > 0) {
          continue;
        }
        state.masses.erase(mass);
      }
      if (gone.kind == Request::Kind::replace) {
        if (Order* const order = state.orders.find(gone.order)) {
          if (const auto account = state.accounts.find(gone.account_id);
              account != state.accounts.end() && account->second.risk) {
            account->second.risk->replace_refused(gone.order);
          }
          state.by_session.erase(key_of(gone.session, gone.session_request_id));
          order->replacement = 0;
          order->replacement_session = 0;
          order->replacement_session_order_id = 0;
        }
      }
      if (const auto session = state.sessions.find(gone.session); session != state.sessions.end()) {
        state.refuse(session->second, wire::ExecType::CANCEL_REJECTED,
                     wire::RejectReason::EXCHANGE_BUSY, gone.session_request_id,
                     gone.session_order_id, "", now);
      }
    }
  }

  std::vector<std::pair<std::uint64_t, EndReason>> lost;
  for (auto& [id, account] : state.accounts) {
    const bool has_lease = account.step != Step::acquiring;
    if (has_lease && now >= account.lease_expires - state.options.lease_margin) {
      lost.emplace_back(id, EndReason::lease_lost);
      continue;
    }
    if (account.step != Step::active && account.step != Step::reloading &&
        now >= account.give_up_at) {
      lost.emplace_back(id, EndReason::lease_lost);
      continue;
    }
    if (account.step == Step::taking) {
      state.load_when_taken(account, now);
    }
    if (account.load_at != 0 && now >= account.load_at) {
      state.load(account, account.step, now);
    }
    if (account.asking && now - account.asked_at >= state.options.ask_again) {
      // No answer: the same request again, which the data service answers the same.
      account.asked_at = now;
      state.ports->to_data_service(account.asked);
    }
    if ((account.step == Step::active || account.step == Step::reloading) &&
        now >= account.renew_at) {
      account.renew_at = now + state.options.lease_renewal;
      state.ask_lease(account, wire::LeaseAction::RENEW, now);
    }
  }
  for (const auto& [id, reason] : lost) {
    state.drop(id, reason, false, now);
  }
}

std::size_t Sessions::open_orders() const noexcept { return state_->orders.size(); }
std::size_t Sessions::accounts() const noexcept { return state_->accounts.size(); }

const AccountRisk* Sessions::risk_of(std::uint64_t account_id) const noexcept {
  const auto found = state_->accounts.find(account_id);
  return found != state_->accounts.end() ? found->second.risk.get() : nullptr;
}

}  // namespace dse::gateway
