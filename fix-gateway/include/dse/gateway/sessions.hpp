#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "dse/gateway/id_table.hpp"
#include "dse/gateway/rate_limit.hpp"
#include "dse/gateway/risk.hpp"
#include "dse/wire/account.hpp"
#include "dse/wire/exec.hpp"
#include "dse/wire/orders.hpp"
#include "dse/wire/relay.hpp"
#include "dse/wire/rpc.hpp"

/// The one way into the exchange for every kind of client (§ Gateway): a FIX
/// session, a web connection and a simulated trader are each a session
/// bound to an account, and what they may do and how it is checked is here,
/// so that the three cannot behave differently.
namespace dse::gateway {

using SessionId = std::uint64_t;

enum class SessionKind : std::uint8_t {
  /// A FIX session: told of its own orders, and of the account's orders that
  /// no session of now placed (their reports name no order of its own:
  /// `client_order_id` is 0 and `order_id` says which).
  fix,
  /// A web connection: told of all its account's orders.
  web,
  /// A web connection of a guest account: the same, with a guest's rate.
  guest,
  /// One of the simulator's bots (§ Simulator): told of all its account's orders, with the bots'
  /// rate, which is higher than anyone's.
  bot,
};

/// Why a session ended other than by its own doing.
enum class EndReason : std::uint8_t {
  /// Another gateway has asked for the account (another device signed in):
  /// it was told to let go, or its renewal of the lease was refused.
  kicked,
  /// The lease could not be had or kept: the data service did not answer in time.
  lease_lost,
  /// The account is not there, or was merged or closed.
  no_account,
  /// It kept sending beyond its rate.
  rate_limit,
  /// Its credential has a session already, here or on another gateway.
  already_there,
};

/// What a session is told. Called from within the calls of `Sessions`.
class SessionSink {
 public:
  SessionSink() = default;
  SessionSink(const SessionSink&) = delete;
  SessionSink& operator=(const SessionSink&) = delete;
  SessionSink(SessionSink&&) = delete;
  SessionSink& operator=(SessionSink&&) = delete;
  virtual ~SessionSink() = default;

  /// The account is loaded and its lease held: orders are taken from now on.
  virtual void ready() = 0;
  /// An execution report: the engine's, or the gateway's own refusal of a
  /// request (then `order_id` is 0 and `reject_reason` says why).
  virtual void report(const wire::ExecutionReport& report) = 0;
  /// The session is over; nothing more is taken from it or told to it.
  virtual void ended(EndReason reason) = 0;
  /// The account's cash or shares were changed other than by its orders (a
  /// reset, a credit): `Sessions::risk_of` has what it has now.
  virtual void changed() {}
};

/// A symbol as the gateway needs to know it to take an order.
struct SymbolInfo {
  std::uint16_t market_id = 0;
  /// The most a share can trade at now (the upper band): what an order
  /// without a limit price is set aside at.
  std::int64_t far_band = 0;
  /// What a share last traded at, or closed at the day before; 0 when neither is known.
  std::int64_t last = 0;
  /// Shares that are left to borrow (§ Gateway, "Borrowing"); any number while nobody has said.
  std::int64_t borrowable = std::numeric_limits<std::int64_t>::max();
};

/// What `Sessions` needs of the world around it: the engines, the data
/// service, and what is known of a symbol.
class Ports {
 public:
  Ports() = default;
  Ports(const Ports&) = delete;
  Ports& operator=(const Ports&) = delete;
  Ports(Ports&&) = delete;
  Ports& operator=(Ports&&) = delete;
  virtual ~Ports() = default;

  /// To the engine of the request's market. False when it could not be written.
  virtual bool to_engine(const wire::OrderRequest& request) = 0;
  virtual void to_data_service(const wire::ServiceRequest& request) = 0;
  [[nodiscard]] virtual std::optional<SymbolInfo> symbol(SymbolKey symbol) const = 0;
  /// The markets whose engine is at work now.
  [[nodiscard]] virtual std::vector<std::uint16_t> markets(std::int64_t now) const = 0;
  /// To another gateway. False when it could not be written, or that one is not reached.
  virtual bool to_gateway(const wire::RelayMessage& /*message*/) { return false; }
};

struct SessionOptions {
  std::uint64_t account_id = 0;
  SessionKind kind = SessionKind::fix;
  /// When the session ends, the account's open orders are cancelled.
  bool cancel_on_disconnect = false;
  /// The session waits, for as long as it takes, until its account is on no other gateway, and is
  /// not passed on to one: of several gateways that each open it, one has it at a time.
  bool only_here = false;
  /// The account is a market maker's.
  bool makes_markets = false;
  /// What a FIX session logged on with: it has one session at a time, over all gateways.
  std::uint64_t credential_id = 0;
};

struct SessionsOptions {
  /// This gateway instance: random at each start.
  std::uint64_t gateway_id = 0;
  RiskLimits limits;
  /// How fast a session of each kind may send (§ Security).
  RateLimit fix_rate = kFixRate;
  RateLimit web_rate = kWebRate;
  RateLimit guest_rate = kGuestRate;
  /// … and all guests' sessions together.
  RateLimit all_guests_rate = kAllGuestsRate;
  RateLimit bot_rate = kBotRate;
  /// Orders open at a time, over all accounts; the memory is taken at start.
  std::size_t max_orders = 65'536;
  /// A request that has no report after this long is answered `exchange busy`.
  std::int64_t report_timeout = 5'000'000'000;
  /// A lease is renewed this often, and a request to the data service asked again.
  std::int64_t lease_renewal = 5'000'000'000;
  std::int64_t ask_again = 2'000'000'000;
  std::int64_t release_again = 1'000'000'000;
  /// A lease is taken to be lost this long before the data service says it
  /// runs out, to allow for the difference between the clocks.
  std::int64_t lease_margin = 2'000'000'000;
  /// An account is loaded without the word of an engine that does not say within this that it has
  /// taken the account's orders over.
  std::int64_t taken_within = 1'000'000'000;
  /// The data service is asked again after this while it is behind the engines.
  std::int64_t ask_when_behind = 10'000'000;
  /// How long a session waits for its account before it ends with `lease_lost`.
  std::int64_t start_timeout = 20'000'000'000;
  /// The sessions of an account that another gateway has are passed on to that one. How long it
  /// has to answer before it is told to let go of the account instead.
  std::int64_t relay_patience = 3'000'000'000;
};

/// What an account has, as its sessions are to be told.
struct AccountStanding {
  Money cash = 0;
  Money reserved_cash = 0;
  /// Every symbol the account has had shares of or orders in, in no order.
  std::span<const AccountRisk::Position> positions;
  /// What it is worth and owes, and what an order that borrows may take on.
  Standing standing;
  Money borrowing_power = 0;

  [[nodiscard]] Money buying_power() const noexcept { return cash - reserved_cash; }
};

/// The sessions of one gateway. Single-threaded: everything is driven by its
/// calls, with `now` in Unix nanoseconds from one clock.
///
/// An account is loaded when its first session opens: the lease is acquired
/// (asked again until it is given, which tells the holder to let go); every
/// engine is told that the account's orders are this gateway's now; and when
/// they have said so, the account and its open orders are loaded from the
/// data service, once it counts what the engines had put out by then. So each
/// fill is either in what is loaded or told to this gateway, and never both.
/// Then its sessions are ready. While it is held, every order is checked against the
/// account's cash and shares (`AccountRisk`) before it goes to the engine,
/// and every execution report is applied to them. When the lease is lost the
/// account's sessions end; its orders stay where they are.
///
/// Of several gateways any may be the one a client comes to. The sessions of an account that
/// another gateway has are passed on to it (`relay`): it opens them as sessions of its own, takes
/// what they ask and tells what they are told, so that an account's orders are checked in one
/// place however many gateways its clients are on.
class Sessions {
 public:
  Sessions(const SessionsOptions& options, Ports& ports);
  Sessions(const Sessions&) = delete;
  Sessions& operator=(const Sessions&) = delete;
  Sessions(Sessions&&) = delete;
  Sessions& operator=(Sessions&&) = delete;
  ~Sessions();

  /// Opens a session; `sink` must outlive it. It is told `ready` or `ended`.
  SessionId open(const SessionOptions& options, SessionSink& sink, std::int64_t now);
  /// The client has gone. With cancel on disconnect its account's orders are cancelled.
  void close(SessionId session, std::int64_t now);

  /// A new order of session `id`. `order.client_order_id` is the session's own number for
  /// it, unique among the session's open orders; reports carry it back.
  /// What is wrong with it is told as a rejected report. With `borrow` it may take money and shares
  /// that the account does not have (§ Gateway, "Borrowing").
  void submit(SessionId id, wire::OrderNew order, std::int64_t now, bool borrow = false);
  /// Cancels the order that session `id` numbered `original_client_order_id`;
  /// or, when that is 0, the order of the session's account that the
  /// exchange numbered `order_id`: one that an earlier session placed, or
  /// that was open when this gateway took the account.
  void cancel(SessionId id, const wire::OrderCancel& cancel, std::int64_t now);
  /// Replaces the order named as a cancel names it. One that the session did
  /// not place is the session's from the replacement on, under
  /// `client_order_id`.
  void replace(SessionId id, const wire::OrderReplace& replace, std::int64_t now);
  void mass_cancel(SessionId id, const wire::OrderMassCancel& cancel, std::int64_t now);

  /// A message of session `id` that is not about an order (a market data
  /// request) counts against its rate like any other. False when it is
  /// beyond the rate: it is not to be acted on, and a session that has kept
  /// at it is ended (`rate_limit`) from within this call.
  [[nodiscard]] bool counted(SessionId id, std::int64_t now);

  /// What arrives: the data service's answers and events, the engines' reports.
  void on_reply(const wire::ServiceReply& reply, std::int64_t now);
  void on_event(const wire::AccountEvent& event, std::int64_t now);
  void on_relay(const wire::RelayMessage& message, std::int64_t now);
  void on_report(const wire::ExecutionReport& report);
  /// Execution reports were lost for good (§ Messaging: the engine no longer has
  /// them): what is known of any account may be wrong. Every account is let
  /// go and its sessions end with `lease_lost`; logging on again loads the
  /// account from the data service, which has every report.
  void reports_lost(std::int64_t now);
  /// Time has passed: leases are renewed, requests asked again or given up.
  void tick(std::int64_t now);

  /// When the oldest request went to an engine that nothing has answered; 0 when none waits.
  [[nodiscard]] std::int64_t unanswered_since();

  /// When this gateway gave an order or a request its id, in Unix nanoseconds: ids carry the clock.
  [[nodiscard]] static std::int64_t given_at(std::uint64_t id) noexcept;

  /// The gateway is stopping: the sessions it serves for other gateways end at once, so that
  /// their clients go on where the account is taken next, and it serves no more of them. Its own
  /// clients are their front ends' to log out.
  void leave(std::int64_t now);
  /// How many accounts it has let go of without a word yet that the data service knows.
  [[nodiscard]] std::size_t releasing() const noexcept;

  /// What the account has now, here or on the gateway that has it; nothing until that is known.
  [[nodiscard]] std::optional<AccountStanding> standing_of(std::uint64_t account_id) const;
  /// Sessions here that another gateway serves, and sessions of other gateways served here.
  [[nodiscard]] std::size_t passed_on() const noexcept;
  [[nodiscard]] std::size_t served_for_others() const noexcept;

  /// For tests and metrics.
  [[nodiscard]] std::size_t open_orders() const noexcept;
  [[nodiscard]] std::size_t accounts() const noexcept;
  [[nodiscard]] const AccountRisk* risk_of(std::uint64_t account_id) const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway
