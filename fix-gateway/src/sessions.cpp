#include "dse/gateway/sessions.hpp"
#include "dse/dds/report_rows.hpp"

#include <algorithm>
#include <deque>
#include <iterator>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>

#include "dse/gateway/relay.hpp"

namespace dse::gateway {

namespace {

/// A session's own order numbers are below this, so that a session and a
/// number make one key.
constexpr std::uint64_t kSessionOrderIds = std::uint64_t{1} << 40U;
/// How long a lease lasts (§ Data service).
constexpr std::int64_t kLongestLease = 15'000'000'000;
constexpr std::int64_t kAcquireAgain = 500'000'000;
/// The longest between two looks at whether the data service has caught up.
constexpr std::int64_t kBehindAtMost = 500'000'000;
/// How often the engines are told again whose the orders of an account are.
constexpr std::int64_t kTakenAgainAfter = 30'000'000'000;
/// Positions in one message to another gateway.
constexpr std::size_t kRelayPage = 64;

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
  /// Of an order that was not placed here with this lease: the number (`report_seq`) of the last
  /// report about it that is in what was loaded, or that came before the one that told of it.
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

enum class Step : std::uint8_t {
  acquiring,
  taking,
  account,
  orders,
  active,
  reloading,
  /// Another gateway has the account: its sessions are passed on to that one.
  passed_on,
};

/// What a share is worth now, by what the gateway knows of its symbol.
class PortMarks final : public Marks {
 public:
  explicit PortMarks(const Ports& ports) : ports_(&ports) {}
  [[nodiscard]] std::int64_t mark(SymbolKey symbol) const override {
    return ports_->symbol(symbol).value_or(SymbolInfo{}).last;
  }
  [[nodiscard]] std::int64_t borrowable(SymbolKey symbol) const override {
    return ports_->symbol(symbol).value_or(SymbolInfo{.borrowable = 0}).borrowable;
  }

 private:
  const Ports* ports_;
};

/// What is known of one market's reports about an account, by their numbers (`report_seq`, which
/// runs over all of a market's reports).
struct Mark {
  std::uint16_t market_id = 0;
  /// The first request with this lease that says so to the engine.
  std::uint64_t asked_from = 0;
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
  /// What an order of it that names no self-trade prevention has (§ Market rules).
  wire::SelfTradePrevention self_trade = wire::SelfTradePrevention::ACCOUNT_DEFAULT;
  /// A request to the data service is out.
  bool asking = false;
  /// It was changed again from outside while it was being loaded again.
  bool changed_again = false;
  /// The other gateway that has it is told to let go of it, because it could not be passed on.
  bool insisting = false;
  bool host_told = false;
  std::vector<SessionId> sessions;
  std::unique_ptr<AccountRisk> risk;
  /// The request to the data service that is out, and when it was last sent.
  wire::ServiceRequest asked;
  std::int64_t asked_at = 0;
  std::int64_t give_up_at = 0;
  std::int64_t lease_expires = 0;
  std::int64_t renew_at = 0;
  /// When the engines were last told that its orders are this gateway's.
  std::int64_t taken_at = 0;
  std::uint64_t renewal = 0;
  /// What the data service has said of it so far.
  Money cash = 0;
  std::vector<Holding> holdings;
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
  /// The other gateway that was last found to have it, and since when.
  std::uint64_t held_by = 0;
  std::int64_t held_since = 0;
  /// While it is passed on: the gateway that has it, when it was last asked, and what the account
  /// has as it last said (if `host_told`).
  std::uint64_t host = 0;
  std::int64_t host_asked_at = 0;
  Money host_cash = 0;
  Money host_reserved_cash = 0;
  std::vector<AccountRisk::Position> host_positions;
  std::vector<AccountRisk::Position> host_page;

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

/// Spreads what tells two gateways' ids apart over all of the bits.
constexpr std::uint64_t mixed(std::uint64_t id) noexcept {
  id = (id ^ (id >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  id = (id ^ (id >> 27U)) * 0x94D049BB133111EBULL;
  return id ^ (id >> 31U);
}

/// Of an id, those that are the gateway's own. The clock fits above them until 2112.
constexpr unsigned kOwnBits = 11;

struct Session {
  SessionOptions options;
  SessionSink* sink = nullptr;
  RateLimiter limiter;
  bool ready = false;
  /// Of an account that is passed on: the gateway that has it has said that it opens it there.
  bool opened_there = false;
  /// Of another gateway, which has held its client to the rate.
  bool counted_there = false;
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
  /// A session of another gateway that is served here: what it is told goes there.
  struct Served final : SessionSink {
    Served(State& owner, std::uint64_t gateway, std::uint64_t number, std::uint64_t account)
        : state(&owner), peer(gateway), theirs(number), account_id(account) {}
    void ready() override {
      is_ready = true;
      state->served_account(*this);
      state->tell(peer, theirs, wire::RelayKind::SESSION_READY);
    }
    void report(const wire::ExecutionReport& report) override {
      wire::RelayBody body;
      body.report(dds::row_of(report));
      if (!state->links.send(peer, theirs, body, state->clock, false, dds::more_of(report))) {
        lost = true;  // it is ended with the next `tick`: not from within a report
      }
      told = false;
    }
    void ended(EndReason reason) override {
      wire::RelayBody body;
      body.ended(reason == EndReason::no_account ? wire::RelayEnd::RELAY_NO_ACCOUNT
                                                 : wire::RelayEnd::RELAY_LEASE_LOST);
      [[maybe_unused]] const bool sent = state->links.send(peer, theirs, body, state->clock);
      over = true;
    }
    void changed() override { told = false; }

    State* state;
    std::uint64_t peer;
    std::uint64_t theirs;
    std::uint64_t account_id;
    SessionId ours = 0;
    bool is_ready = false;
    /// The other gateway knows what the account has.
    bool told = true;
    bool lost = false;
    bool over = false;
  };

  State(const SessionsOptions& given, Ports& world)
      : options(given),
        ports(&world),
        orders(given.max_orders),
        requests(given.max_orders),
        by_session(given.max_orders * 2),
        by_exchange(given.max_orders * 2),
        links(given.gateway_id,
              [this](const wire::RelayMessage& message) { return ports->to_gateway(message); }) {}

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
  /// New orders without an answer, of which their session was told that they are refused: the
  /// newest of them.
  std::deque<std::uint64_t> given_up;
  std::unordered_map<std::uint64_t, Account> accounts;
  std::unordered_map<SessionId, Session> sessions;
  /// Of all guests together, from the first message of one.
  std::optional<RateLimiter> all_guests;
  /// Accounts let go of that the data service has not said it knows of.
  struct Release {
    wire::ServiceRequest request;
    std::int64_t since = 0;
    std::int64_t asked_at = 0;
  };
  std::vector<Release> releases;
  std::unordered_map<std::uint16_t, std::uint64_t> gateway_seq;
  std::uint64_t last_moment = 0;
  std::uint64_t last_correlation = 0;
  /// The time as last told: a report comes without one.
  std::int64_t clock = 0;
  SessionId last_session = 0;
  /// Sessions whose credential has one already: they are told with the next `tick`, not from
  /// within `open`.
  std::vector<SessionId> turned_away;
  /// The gateway is stopping: it serves no other gateway's sessions any more.
  bool leaving = false;
  RelayLinks links;
  /// By the gateway and its number for the session.
  std::map<std::pair<std::uint64_t, std::uint64_t>, std::unique_ptr<Served>> served;

  /// Ids rise with the clock, so that a gateway started again never gives
  /// one that an order of its predecessor still has. Their last bits are the
  /// gateway's own: two that are asked in the same microsecond give different
  /// ones, and an account can take its open orders from one to the other.
  std::uint64_t next_id(std::int64_t now) noexcept {
    last_moment = std::max(last_moment + 1, static_cast<std::uint64_t>(now / 1000));
    return (last_moment << kOwnBits) | (mixed(options.gateway_id) >> (64U - kOwnBits));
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

  /// Leases are renewed at full seconds, so that all that are due in one go to the data service
  /// together, which makes one commit of them.
  [[nodiscard]] std::int64_t next_renewal(std::int64_t now) const {
    constexpr std::int64_t kSecond = 1'000'000'000;
    const std::int64_t due = now + options.lease_renewal;
    return options.lease_renewal > kSecond ? due - (due % kSecond) : due;
  }

  void ask_lease(Account& account, wire::LeaseAction action, std::int64_t now) {
    wire::LeaseRequest body;
    body.action(action);
    body.account_id(account.account_id);
    body.gateway_id(options.gateway_id);
    body.instead_of_gateway_id(
        action == wire::LeaseAction::ACQUIRE && account.insisting ? account.held_by : 0);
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
    } else {
      releases.push_back({.request = request, .since = now, .asked_at = now});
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

  /// The data service is behind: it is asked from the start again, soon the first time, when a
  /// commit is all that is missing; then ever later, for as long as it has much to catch up with.
  void ask_when_further(Account& account, std::int64_t now) const {
    account.asking = false;
    account.behind_for = std::clamp(account.behind_for * 2, options.ask_when_behind, kBehindAtMost);
    account.load_at = now + account.behind_for;
  }

  /// Whether the open orders in an answer are of use. The cash before them may have come from a
  /// data service that is gone since, and these from a copy of it that is a little behind: what
  /// happened to the orders before the engines heard of this gateway must be in them all the same,
  /// and a later page must have what the first one has.
  static bool has_what_was_told_elsewhere(const Account& account,
                                          const std::vector<wire::Counted>& counted, bool first) {
    return std::ranges::all_of(account.marks, [&](const Mark& mark) {
      return counted_of(counted, mark.market_id) >=
             std::max(mark.at_least, first ? 0 : mark.orders_as_of);
    });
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
    if (const Mark& asked = account.mark(report.market_id());
        asked.asked_from == 0 || report.client_order_id() < asked.asked_from) {
      // The answer to when the account was here before: what was reported since may not have been
      // kept, or not have come here at all. The engine is asked with every lease, and answers.
      return true;
    }
    Mark& mark = account.mark(report.market_id());
    if (mark.answered && report.affected_orders() == 0) {
      return true;  // asked twice
    }
    mark.answered = true;
    mark.taken = report.report_seq();
    mark.at_least = std::max(mark.at_least, mark.taken);
    switch (account.step) {
      case Step::taking:
        load_when_taken(account, now);
        return true;
      case Step::account:
      case Step::orders:
        load(account, Step::account, now);
        return true;
      case Step::active:
      case Step::reloading:
      case Step::acquiring:
      case Step::passed_on:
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

  // --- between gateways ------------------------------------------------------------

  bool tell(std::uint64_t peer, std::uint64_t session, wire::RelayKind kind) {
    wire::RelayBody body;
    body.nothing(true);
    body._d(kind);
    return links.send(peer, session, body, clock);
  }

  /// Whether every session of the account is one that waits for it to be free.
  bool waits(const Account& account) const {
    return std::ranges::all_of(account.sessions, [&](SessionId id) {
      const auto session = sessions.find(id);
      return session == sessions.end() || session->second.options.only_here;
    });
  }

  /// Whether a session of the account logged on with this credential.
  bool has_credential(const Account& account, std::uint64_t credential_id) const {
    return credential_id != 0 && std::ranges::any_of(account.sessions, [&](SessionId id) {
             const auto session = sessions.find(id);
             return session != sessions.end() &&
                    session->second.options.credential_id == credential_id;
           });
  }

  /// Whether a session of the account trades: then it is not asked for anew under it.
  bool trades(const Account& account) const {
    return std::ranges::any_of(account.sessions, [&](SessionId id) {
      const auto session = sessions.find(id);
      return session != sessions.end() && session->second.ready;
    });
  }

  /// Another gateway has the account.
  void held_elsewhere(Account& account, std::uint64_t holder, std::int64_t now) {
    if (holder != account.held_by) {
      account.held_by = holder;
      account.held_since = now;
      account.insisting = false;
    }
    if (waits(account)) {
      account.give_up_at = now + options.start_timeout;
    } else if (holder != 0 && !account.insisting) {
      if (now - account.held_since < options.relay_patience) {
        if (pass_on(account, holder, now)) {
          return;
        }
      } else {
        // It is there for the data service and not for this gateway: it has to let go.
        account.insisting = true;
        ask_lease(account, wire::LeaseAction::ACQUIRE, now);
        return;
      }
    }
    // Asked again shortly.
    account.asked_at = now - options.ask_again + kAcquireAgain;
  }

  /// Asks the gateway that has the account to open its sessions. False when it is not reached.
  bool pass_on(Account& account, std::uint64_t holder, std::int64_t now) {
    bool reached = false;
    for (const SessionId id : account.sessions) {
      const auto session = sessions.find(id);
      if (session == sessions.end() || session->second.options.only_here) {
        continue;
      }
      session->second.opened_there = false;
      reached = ask_to_open(holder, id, session->second.options, now) || reached;
    }
    if (!reached) {
      return false;
    }
    account.step = Step::passed_on;
    account.asking = false;
    account.host = holder;
    account.host_asked_at = now;
    account.host_told = false;
    return true;
  }

  /// Whether the gateway that has the account has yet to answer for one of its sessions: that or
  /// the answer may be lost.
  bool unanswered(const Account& account) const {
    return std::ranges::any_of(account.sessions, [&](SessionId id) {
      const auto session = sessions.find(id);
      return session != sessions.end() && !session->second.opened_there &&
             !session->second.options.only_here;
    });
  }

  /// Asks again for those sessions of an account that has others that trade.
  void ask_the_rest(Account& account, std::int64_t now) {
    account.host_asked_at = now;
    for (const SessionId id : account.sessions) {
      if (const auto session = sessions.find(id); session != sessions.end() &&
                                                  !session->second.opened_there &&
                                                  !session->second.options.only_here) {
        ask_to_open(account.host, id, session->second.options, now);
      }
    }
  }

  bool ask_to_open(std::uint64_t holder, SessionId id, const SessionOptions& session,
                   std::int64_t now) {
    wire::RelayOpen open;
    open.account_id(session.account_id);
    open.kind(session.kind == SessionKind::fix     ? wire::RelaySessionKind::RELAY_FIX
              : session.kind == SessionKind::guest ? wire::RelaySessionKind::RELAY_GUEST
                                                   : wire::RelaySessionKind::RELAY_WEB);
    open.cancel_on_disconnect(session.cancel_on_disconnect);
    open.credential_id(session.credential_id);
    wire::RelayBody body;
    body.open(open);
    return links.send(holder, id, body, now);
  }

  /// The account is not where it was passed on to, and none of its sessions has traded there:
  /// the data service is asked who has it now.
  void ask_anew(Account& account, std::int64_t now) {
    account.step = Step::acquiring;
    account.host = 0;
    account.host_told = false;
    ask_lease(account, wire::LeaseAction::ACQUIRE, now);
  }

  /// A client's request to the gateway that has its account. `refuse` is called when it does not
  /// get there.
  template <class Refuse>
  void pass_request(const Account& account, SessionId id, const wire::OrderRequestBody& order,
                    std::int64_t now, const Refuse& refuse, bool borrow = false) {
    const PassedOn on = relayed(order);
    wire::RelayBody body;
    body.order(on.order);
    if (!links.send(account.host, id, body, now, borrow, on.more)) {
      refuse(wire::RejectReason::EXCHANGE_BUSY);
    }
  }

  /// What the account has now, to the gateway of a session that is served here.
  void served_account(Served& session) {
    const auto account = accounts.find(session.account_id);
    if (account == accounts.end() || !account->second.risk) {
      return;
    }
    const AccountRisk& risk = *account->second.risk;
    const std::span<const AccountRisk::Position> all = risk.positions();
    std::size_t next = 0;
    do {
      wire::RelayAccount page;
      page.cash(risk.cash());
      page.reserved_cash(risk.reserved_cash());
      page.first_page(next == 0);
      for (; next < all.size() && page.positions().size() < kRelayPage; ++next) {
        wire::RelayPosition position;
        position.symbol(symbol_text(all[next].symbol));
        position.quantity(all[next].quantity);
        position.reserved(all[next].reserved);
        position.cost(all[next].cost);
        page.positions().push_back(position);
      }
      page.last_page(next == all.size());
      wire::RelayBody body;
      body.account(page);
      if (!links.send(session.peer, session.theirs, body, clock)) {
        session.lost = true;
        return;
      }
    } while (next < all.size());
    session.told = true;
  }

  /// A session of gateway `peer` that is to be opened here, or is open here and asked for again.
  void serve(std::uint64_t peer, std::uint64_t theirs, const wire::RelayOpen& open,
             Sessions& self) {
    const auto account = accounts.find(open.account_id());
    if (leaving || account == accounts.end() || account->second.step == Step::acquiring ||
        account->second.step == Step::passed_on) {
      wire::RelayBody body;
      body.ended(wire::RelayEnd::RELAY_NOT_HERE);
      [[maybe_unused]] const bool sent = links.send(peer, theirs, body, clock);
      return;
    }
    const auto known = served.find({peer, theirs});
    if (known != served.end() && known->second->over) {
      served.erase(known);  // it ended here and is opened anew
    } else if (known != served.end()) {
      tell(peer, theirs, wire::RelayKind::SESSION_OPENED);
      if (known->second->is_ready) {
        known->second->ready();  // the first word of it did not get there
      }
      return;
    }
    if (has_credential(account->second, open.credential_id())) {
      wire::RelayBody body;
      body.ended(wire::RelayEnd::RELAY_ALREADY_THERE);
      [[maybe_unused]] const bool sent = links.send(peer, theirs, body, clock);
      return;
    }
    tell(peer, theirs, wire::RelayKind::SESSION_OPENED);
    const auto made = served
                          .emplace(std::pair{peer, theirs},
                                   std::make_unique<Served>(*this, peer, theirs, open.account_id()))
                          .first;
    Served& session = *made->second;
    session.ours =
        self.open({.account_id = open.account_id(),
                   .kind = open.kind() == wire::RelaySessionKind::RELAY_FIX     ? SessionKind::fix
                           : open.kind() == wire::RelaySessionKind::RELAY_GUEST ? SessionKind::guest
                                                                                : SessionKind::web,
                   .cancel_on_disconnect = open.cancel_on_disconnect(),
                   .credential_id = open.credential_id()},
                  session, clock);
    if (const auto opened = sessions.find(session.ours); opened != sessions.end()) {
      opened->second.counted_there = true;
    }
  }

  /// A request of a client of another gateway, to a session that is served here.
  static void ask_for(Sessions& self, SessionId ours, const wire::OrderRequestBody& body,
                      std::int64_t now, bool borrow) {
    switch (body._d()) {
      case wire::OrderRequestKind::NEW_ORDER:
        self.submit(ours, body.new_order(), now, borrow);
        return;
      case wire::OrderRequestKind::CANCEL_ORDER:
        self.cancel(ours, body.cancel(), now);
        return;
      case wire::OrderRequestKind::REPLACE_ORDER:
        self.replace(ours, body.replace(), now);
        return;
      case wire::OrderRequestKind::MASS_CANCEL:
        self.mass_cancel(ours, body.mass_cancel(), now);
        return;
      case wire::OrderRequestKind::ADMIN:
      case wire::OrderRequestKind::TAKE_ORDERS:
        return;  // no client's
    }
  }

  /// Ends the sessions that are served here for another gateway, or for any with 0.
  void end_served(std::uint64_t peer, std::int64_t now) {
    std::vector<SessionId> ending;
    for (auto& [key, session] : served) {
      if ((peer == 0 || key.first == peer) && !session->over) {
        session->ended(EndReason::lease_lost);
        ending.push_back(session->ours);
      }
    }
    for (const SessionId id : ending) {
      end_session(id, now);
    }
  }

  /// Ends what there is between this gateway and another: that one is gone, or something it said
  /// is lost and no session between the two is what either takes it to be.
  void cut_off(std::uint64_t peer, std::int64_t now) {
    end_served(peer, now);
    std::vector<std::uint64_t> there;
    std::vector<std::uint64_t> asked;
    for (const auto& [id, account] : accounts) {
      if (account.step == Step::passed_on && account.host == peer) {
        (trades(account) ? there : asked).push_back(id);
      }
    }
    for (const std::uint64_t id : there) {
      drop(id, EndReason::lease_lost, false, now);
    }
    for (const std::uint64_t id : asked) {
      ask_anew(accounts.at(id), now);
    }
  }

  /// What comes back of a session that was passed on.
  void told_by_host(std::uint64_t peer, const wire::RelayMessage& message, std::int64_t now) {
    const auto session = sessions.find(message.session());
    if (session == sessions.end()) {
      return;  // its client has gone
    }
    const auto held = accounts.find(session->second.options.account_id);
    if (held == accounts.end() || held->second.step != Step::passed_on ||
        held->second.host != peer) {
      return;
    }
    Account& account = held->second;
    SessionSink* const sink = session->second.sink;
    switch (message.body()._d()) {
      case wire::RelayKind::SESSION_OPENED:
        session->second.opened_there = true;
        return;
      case wire::RelayKind::SESSION_READY:
        account.give_up_at = std::numeric_limits<std::int64_t>::max();
        session->second.opened_there = true;
        if (!std::exchange(session->second.ready, true)) {
          sink->ready();
        }
        return;
      case wire::RelayKind::SESSION_REPORT:
        if (session->second.ready) {
          sink->report(dds::report_of(message.body().report(), message.more()));
        }
        return;
      case wire::RelayKind::SESSION_ACCOUNT: {
        const wire::RelayAccount& page = message.body().account();
        if (page.first_page()) {
          account.host_page.clear();
        }
        for (const wire::RelayPosition& position : page.positions()) {
          account.host_page.push_back({.symbol = symbol_key(position.symbol().c_str()),
                                       .quantity = position.quantity(),
                                       .reserved = position.reserved(),
                                       .cost = position.cost()});
        }
        if (page.last_page()) {
          account.host_cash = page.cash();
          account.host_reserved_cash = page.reserved_cash();
          account.host_positions = std::exchange(account.host_page, {});
          account.host_told = true;
          if (session->second.ready) {
            sink->changed();
          }
        }
        return;
      }
      case wire::RelayKind::SESSION_ENDED: {
        const wire::RelayEnd why = message.body().ended();
        if (why != wire::RelayEnd::RELAY_NO_ACCOUNT && why != wire::RelayEnd::RELAY_ALREADY_THERE &&
            !trades(account)) {
          ask_anew(account, now);
          return;
        }
        const std::uint64_t account_id = account.account_id;
        std::erase(account.sessions, session->first);
        const bool last = account.sessions.empty();
        sessions.erase(session);
        if (last) {
          accounts.erase(account_id);
        }
        sink->ended(why == wire::RelayEnd::RELAY_NO_ACCOUNT      ? EndReason::no_account
                    : why == wire::RelayEnd::RELAY_ALREADY_THERE ? EndReason::already_there
                                                                 : EndReason::lease_lost);
        return;
      }
      default:
        return;
    }
  }

  /// Time has passed between this gateway and the others.
  void tick_relay(std::int64_t now) {
    std::vector<std::uint64_t> peers;
    std::vector<SessionId> ending;
    for (auto at = served.begin(); at != served.end();) {
      Served& session = *at->second;
      if (session.lost && !session.over) {
        session.ended(EndReason::lease_lost);
        ending.push_back(session.ours);
      }
      if (session.over) {
        at = served.erase(at);
        continue;
      }
      if (session.is_ready && !session.told) {
        served_account(session);
      }
      peers.push_back(at->first.first);
      ++at;
    }
    for (const SessionId id : ending) {
      end_session(id, now);
    }
    std::vector<std::uint64_t> silent;
    for (auto& [id, account] : accounts) {
      if (account.step != Step::passed_on) {
        continue;
      }
      peers.push_back(account.host);
      if (now - account.host_asked_at >= kAcquireAgain && unanswered(account)) {
        silent.push_back(id);
      }
    }
    for (const std::uint64_t id : silent) {
      Account& account = accounts.at(id);
      if (trades(account)) {
        // Only a session that came later waits: for as long as the other gateway is there.
        ask_the_rest(account, now);
      } else if (now - account.held_since >= options.relay_patience ||
                 !pass_on(account, account.host, now)) {
        ask_anew(account, now);
      }
    }
    std::ranges::sort(peers);
    const auto repeated = std::ranges::unique(peers);
    peers.erase(repeated.begin(), repeated.end());
    for (const std::uint64_t peer : links.tick(peers, now)) {
      cut_off(peer, now);
    }
  }

  /// Ends every session of the account and forgets it; its orders stay at the engine.
  void drop(std::uint64_t account_id, EndReason reason, bool release, std::int64_t now) {
    const auto found = accounts.find(account_id);
    if (found == accounts.end()) {
      return;
    }
    Account& account = found->second;
    if (account.step == Step::passed_on) {
      for (const SessionId id : account.sessions) {
        tell(account.host, id, wire::RelayKind::CLOSE_SESSION);
      }
    } else if (release) {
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

  /// The replacement of an order that was on its way is not made: the order is as it was, or
  /// gone if it filled meanwhile.
  void replacement_refused(AccountRisk& risk, std::uint64_t id, Order& order) {
    risk.replace_refused(id);
    if (!risk.is_open(id)) {
      forget(id);
      return;
    }
    if (order.replacement_session != 0) {
      by_session.erase(key_of(order.replacement_session, order.replacement_session_order_id));
    }
    order.replacement = 0;
    order.replacement_session = 0;
    order.replacement_session_order_id = 0;
  }

  /// The engine made a replacement that this gateway had given up on, and told its session so:
  /// the order goes on under the replacement's id and terms, and under the number that its
  /// session has for it. One that was asked for since is still on its way.
  void replaced_late(AccountRisk& risk, std::uint64_t id, const wire::ExecutionReport& report) {
    const Order next = *orders.find(id);
    const std::uint64_t now_is = report.client_order_id();
    const std::optional<SymbolInfo> info = ports->symbol(next.symbol);
    const std::int64_t reserve =
        next.has_limit ? report.price() : info.value_or(SymbolInfo{}).far_band;
    risk.became(id, {.client_order_id = now_is,
                     .quantity = report.quantity(),
                     .reserve_price = std::max<std::int64_t>(reserve, 1)});
    forget(id);
    if (!risk.is_open(now_is) || orders.insert(now_is, next) == nullptr) {
      return;
    }
    if (next.exchange_id != 0) {
      by_exchange.insert(next.exchange_id, now_is);
    }
    if (next.session != 0) {
      by_session.insert(key_of(next.session, next.session_order_id), now_is);
    }
    if (Request* const later = requests.find(next.replacement)) {
      later->order = now_is;
      by_session.insert(key_of(next.replacement_session, next.replacement_session_order_id),
                        now_is);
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
    account.renew_at = next_renewal(now);
    account.taken_at = now;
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
    Order* const adopted =
        orders.insert(id, Order{.account_id = account.account_id,
                                .symbol = symbol,
                                .market_id = report.market_id(),
                                .has_limit = has_limit,
                                .awaiting = false,
                                .as_of = std::max<std::uint64_t>(report.report_seq(), 1) - 1});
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

  /// An order that was given up is the engine's after all. Whoever placed it was told that it is
  /// refused, has perhaps placed another and spent the money on it: it is cancelled, as far as it
  /// has not been filled.
  void withdraw(std::uint64_t id, std::int64_t now) {
    const auto told = std::ranges::find(given_up, id);
    const Order* const order = orders.find(id);
    if (told == given_up.end() || order == nullptr) {
      return;
    }
    given_up.erase(told);
    const std::uint64_t request_id = next_id(now);
    wire::OrderCancel body;
    body.account_id(order->account_id);
    body.client_order_id(request_id);
    body.original_client_order_id(id);
    body.symbol(symbol_text(order->symbol));
    wire::OrderRequest request;
    request.body().cancel(body);
    if (requests.insert(request_id, Request{.kind = Request::Kind::cancel,
                                            .account_id = order->account_id,
                                            .order = id,
                                            .symbol = order->symbol}) == nullptr ||
        !send(order->market_id, request)) {
      requests.erase(request_id);  // it stays open, and its account is told so
      return;
    }
    waiting.push_back({.deadline = now + options.report_timeout, .id = request_id});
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
      if (const auto account = accounts.find(account_id); account != accounts.end()) {
        Mark& mark = account->second.mark(market_id);
        mark.asked_from = mark.asked_from == 0 ? request_id : mark.asked_from;
      }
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

  /// Counts a message of a guest's against what all of them may send together (§ Security).
  bool guests_have_room(std::int64_t now) {
    if (!all_guests) {
      all_guests.emplace(options.all_guests_rate, now);
    }
    return all_guests->message(now) == RateLimiter::Verdict::allowed;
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
    RateLimiter::Verdict verdict = RateLimiter::Verdict::allowed;
    if (!session.counted_there) {
      verdict = session.limiter.message(now);
      // One of a crowd is refused, never logged out for what the others do.
      if (verdict == RateLimiter::Verdict::allowed && session.options.kind == SessionKind::guest &&
          !guests_have_room(now)) {
        verdict = RateLimiter::Verdict::refused;
      }
    }
    switch (verdict) {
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
    if (std::erase(turned_away, id) != 0) {
      return;  // it never was one of its account
    }
    const auto held = accounts.find(gone.account_id);
    if (held == accounts.end()) {
      return;
    }
    Account& account = held->second;
    std::erase(account.sessions, id);
    if (account.step == Step::passed_on) {
      tell(account.host, id, wire::RelayKind::CLOSE_SESSION);
      if (account.sessions.empty()) {
        accounts.erase(held);
      }
      return;
    }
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
  if (state.has_credential(account, options.credential_id)) {
    state.turned_away.push_back(id);
    return id;
  }
  account.sessions.push_back(id);
  if (is_new) {
    account.account_id = options.account_id;
    // It wants the account again: what let go of it before is not said once more.
    std::erase_if(state.releases, [&](const State::Release& release) {
      return release.request.body().lease().account_id() == options.account_id;
    });
    account.give_up_at = now + state.options.start_timeout;
    state.ask_lease(account, wire::LeaseAction::ACQUIRE, now);
  } else if (account.step == Step::active || account.step == Step::reloading) {
    state.sessions.at(id).ready = true;
    sink.ready();
  } else if (account.step == Step::passed_on && !options.only_here) {
    // One that does not get there is asked for again.
    state.ask_to_open(account.host, id, options, now);
  }
  return id;
}

void Sessions::close(SessionId session, std::int64_t now) { state_->end_session(session, now); }

void Sessions::submit(SessionId id, wire::OrderNew order, std::int64_t now, bool borrow) {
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
  if (account.step == Step::passed_on) {
    wire::OrderRequestBody body;
    body.new_order(order);
    state.pass_request(account, id, body, now, refuse, borrow);
    return;
  }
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
  const PortMarks marks(*state.ports);
  const wire::RejectReason verdict =
      account.risk->place({.client_order_id = ours,
                           .symbol = key,
                           .buy = order.side() == wire::Side::BUY,
                           .quantity = order.quantity(),
                           .reserve_price = reserve,
                           .borrow = borrow,
                           .makes_markets = session->options.makes_markets},
                          &marks);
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
  if (const Account& account = state.accounts.at(session->options.account_id);
      account.step == Step::passed_on) {
    wire::OrderRequestBody body;
    body.cancel(cancel);
    state.pass_request(account, id, body, now, refuse);
    return;
  }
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
  if (const Account& passed = state.accounts.at(session->options.account_id);
      passed.step == Step::passed_on) {
    wire::OrderRequestBody body;
    body.replace(replace);
    state.pass_request(passed, id, body, now, refuse);
    return;
  }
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
  const PortMarks marks(*state.ports);
  const wire::RejectReason verdict = account.risk->replace(
      ours,
      {.client_order_id = replacement, .quantity = replace.quantity(), .reserve_price = reserve},
      &marks);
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
  if (account.step == Step::passed_on) {
    wire::OrderRequestBody body;
    body.mass_cancel(cancel);
    state.pass_request(account, id, body, now, [&](wire::RejectReason reason) {
      state.refuse(*session, wire::ExecType::CANCEL_REJECTED, reason, theirs, 0, symbol, now);
    });
    return;
  }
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
    if (std::erase_if(state.releases, [&](const State::Release& release) {
          return release.request.correlation_id() == reply.correlation_id();
        }) != 0) {
      return;
    }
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
          state.held_elsewhere(account, reply.body().lease().holder_gateway_id(), now);
          return;
        }
        if (reply.body().lease().expires_at() <= now) {
          // This process stood still since, and the account is another's by now perhaps: the
          // engines must not be told that its orders are this gateway's.
          state.ask_lease(account, wire::LeaseAction::ACQUIRE, now);
          return;
        }
        account.lease_expires = reply.body().lease().expires_at();
        state.take_over(account, now);
        return;
      case Step::taking:
      case Step::passed_on:
        return;
      case Step::account:
      case Step::reloading: {
        if (reply.body()._d() != wire::RpcKind::ACCOUNT_LOAD) {
          return;
        }
        const wire::AccountPage& page = reply.body().account();
        const bool first = account.asked.body().account_load().after_symbol().size() == 0;
        if (!State::is_whole(account, page.counted(), first)) {
          state.ask_when_further(account, now);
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
        const bool first = account.asked.body().order_status().cursor() == 0;
        if (!State::has_what_was_told_elsewhere(account, page.counted(), first)) {
          account.step = Step::account;  // all of it again, from whoever answers now
          state.ask_when_further(account, now);
          return;
        }
        if (first) {
          for (const wire::Counted& market : page.counted()) {
            account.mark(market.market_id()).orders_as_of = market.report_seq();
          }
        }
        std::ranges::move(dds::reports_of(page), std::back_inserter(account.open_orders));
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

void Sessions::on_relay(const wire::RelayMessage& message, std::int64_t now) {
  State& state = *state_;
  state.clock = now;
  const std::uint64_t peer = message.from_gateway();
  switch (state.links.hear(message, now)) {
    case RelayLinks::Heard::nothing:
      return;
    case RelayLinks::Heard::after_a_gap:
      state.cut_off(peer, now);
      break;
    case RelayLinks::Heard::next:
      break;
  }
  switch (message.body()._d()) {
    case wire::RelayKind::OPEN_SESSION:
      state.serve(peer, message.session(), message.body().open(), *this);
      return;
    case wire::RelayKind::CLOSE_SESSION:
    case wire::RelayKind::SESSION_ORDER: {
      const auto found = state.served.find({peer, message.session()});
      if (found == state.served.end() || found->second->over) {
        return;
      }
      const SessionId ours = found->second->ours;
      if (message.body()._d() == wire::RelayKind::SESSION_ORDER) {
        State::ask_for(*this, ours, request_of(message), now, message.borrow());
      } else {
        found->second->over = true;
        close(ours, now);
      }
      return;
    }
    default:
      state.told_by_host(peer, message, now);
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
    if (account.step != Step::acquiring && account.step != Step::passed_on) {
      account.early.push_back(report);
    }
    return;
  }
  AccountRisk& risk = *account.risk;
  // A cancel, a replace and their refusals name the request first and the order second.
  const bool by_request = report.original_client_order_id() != 0 &&
                          (type == wire::ExecType::CANCELED || type == wire::ExecType::REPLACED ||
                           type == wire::ExecType::CANCEL_REJECTED);
  const Request* const request = by_request || type == wire::ExecType::MASS_CANCEL_DONE
                                     ? state.requests.find(report.client_order_id())
                                     : nullptr;
  if (type == wire::ExecType::CANCEL_REJECTED && request == nullptr) {
    return;  // the gateway had given up waiting for it, and told its session that it is refused
  }
  // The order of a replacement that is refused may have another id by now.
  const bool of_replacement = request != nullptr && request->kind == Request::Kind::replace &&
                              type == wire::ExecType::CANCEL_REJECTED;
  const std::uint64_t order_id = of_replacement ? request->order
                                 : by_request   ? report.original_client_order_id()
                                                : report.client_order_id();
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
    state.withdraw(order_id, state.clock);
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
      } else if (order != nullptr) {
        state.replaced_late(risk, order_id, report);
      } else {
        state.adopt(account, report);
      }
      break;
    case wire::ExecType::CANCEL_REJECTED:
      if (of_replacement && order != nullptr && order->replacement == report.client_order_id()) {
        state.replacement_refused(risk, order_id, *order);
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
  if (type == wire::ExecType::REPLACED && request == nullptr) {
    // Its session was told that it is refused: for all of them the order has changed by itself.
    wire::ExecutionReport changed = report;
    changed.exec_type(wire::ExecType::RESTATED);
    state.deliver(account, changed, owner, their_request, 0);
    return;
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

std::int64_t Sessions::given_at(std::uint64_t id) noexcept {
  return static_cast<std::int64_t>(id >> kOwnBits) * 1000;
}

void Sessions::leave(std::int64_t now) {
  state_->clock = now;
  state_->leaving = true;
  state_->end_served(0, now);
}

void Sessions::reports_lost(std::int64_t now) {
  State& state = *state_;
  std::vector<std::uint64_t> held;
  held.reserve(state.accounts.size());
  for (const auto& [id, account] : state.accounts) {
    if (account.step != Step::passed_on) {
      held.push_back(id);
    }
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
      constexpr std::size_t kGivenUpKept = 4'096;
      state.given_up.push_back(id);
      if (state.given_up.size() > kGivenUpKept) {
        state.given_up.pop_front();
      }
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
        Order* const order = state.orders.find(gone.order);
        const auto account = state.accounts.find(gone.account_id);
        if (order != nullptr && order->replacement == id && account != state.accounts.end() &&
            account->second.risk) {
          state.replacement_refused(*account->second.risk, gone.order, *order);
        }
      }
      if (const auto session = state.sessions.find(gone.session); session != state.sessions.end()) {
        state.refuse(session->second, wire::ExecType::CANCEL_REJECTED,
                     wire::RejectReason::EXCHANGE_BUSY, gone.session_request_id,
                     gone.session_order_id, "", now);
      }
    }
  }

  for (const SessionId id : std::exchange(state.turned_away, {})) {
    if (const auto session = state.sessions.find(id); session != state.sessions.end()) {
      SessionSink* const sink = session->second.sink;
      state.sessions.erase(session);
      sink->ended(EndReason::already_there);
    }
  }
  // A release that is lost would keep the account from every other gateway until the lease runs
  // out, which it has by the time this gives up.
  std::erase_if(state.releases, [&](State::Release& release) {
    if (now - release.asked_at >= state.options.release_again) {
      release.asked_at = now;
      state.ports->to_data_service(release.request);
    }
    return now - release.since >= kLongestLease;
  });
  std::vector<std::pair<std::uint64_t, EndReason>> lost;
  state.tick_relay(now);
  for (auto& [id, account] : state.accounts) {
    const bool has_lease = account.step != Step::acquiring && account.step != Step::passed_on;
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
      account.renew_at = state.next_renewal(now);
      state.ask_lease(account, wire::LeaseAction::RENEW, now);
      if (account.step == Step::active && now - account.taken_at >= kTakenAgainAfter) {
        // The engines are told now and then whose the orders are. Usually they know; one that was
        // told otherwise since, by a gateway that did not know better, says so, and the account is
        // loaded anew (`taken`).
        account.taken_at = now;
        for (const std::uint16_t market_id : std::vector(account.markets)) {
          state.take(id, market_id, now);
        }
      }
    }
  }
  for (const auto& [id, reason] : lost) {
    state.drop(id, reason, false, now);
  }
}

std::size_t Sessions::open_orders() const noexcept { return state_->orders.size(); }
std::size_t Sessions::releasing() const noexcept { return state_->releases.size(); }
std::size_t Sessions::accounts() const noexcept { return state_->accounts.size(); }

const AccountRisk* Sessions::risk_of(std::uint64_t account_id) const noexcept {
  const auto found = state_->accounts.find(account_id);
  return found != state_->accounts.end() ? found->second.risk.get() : nullptr;
}

std::optional<AccountStanding> Sessions::standing_of(std::uint64_t account_id) const {
  const auto found = state_->accounts.find(account_id);
  if (found == state_->accounts.end()) {
    return std::nullopt;
  }
  const Account& account = found->second;
  const PortMarks marks(*state_->ports);
  if (account.risk) {
    return AccountStanding{.cash = account.risk->cash(),
                           .reserved_cash = account.risk->reserved_cash(),
                           .positions = account.risk->positions(),
                           .standing = account.risk->standing(marks),
                           .borrowing_power = account.risk->borrowing_power(marks)};
  }
  if (account.host_told) {
    return AccountStanding{
        .cash = account.host_cash,
        .reserved_cash = account.host_reserved_cash,
        .positions = account.host_positions,
        .standing = AccountRisk::standing(account.host_cash, account.host_positions, marks),
        .borrowing_power = AccountRisk::borrowing_power(
            account.host_cash, account.host_reserved_cash, account.host_positions, marks)};
  }
  return std::nullopt;
}

std::size_t Sessions::passed_on() const noexcept {
  std::size_t sessions = 0;
  for (const auto& [id, account] : state_->accounts) {
    sessions += account.step == Step::passed_on ? account.sessions.size() : 0;
  }
  return sessions;
}

std::size_t Sessions::served_for_others() const noexcept { return state_->served.size(); }

}  // namespace dse::gateway
