#include "dse/gateway/sim/bots.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <random>
#include <string>
#include <utility>

#include "dse/gateway/risk.hpp"

namespace dse::gateway::sim {

namespace {

/// How often the bots think: ten times a second.
constexpr std::int64_t kThinkEvery = kNanosecondsPerSecond / 10;
/// A data service that has not answered is asked again after this long; a bot whose session
/// ended is started again after it.
constexpr std::int64_t kAgainAfter = 5 * kNanosecondsPerSecond;
/// A trading day under the real schedule: 9:30 to 16:00.
constexpr std::int64_t kRealDaySeconds = 23'400;

[[nodiscard]] Phase phase_of(const Book& book) {
  if (book.halt == wire::HaltReason::LIMIT_STATE_PAUSE) {
    return Phase::paused;
  }
  if (book.halt == wire::HaltReason::ADMINISTRATIVE) {
    return Phase::halted;
  }
  switch (book.phase) {
    case wire::Phase::PRE_OPEN:
      return Phase::pre_open;
    case wire::Phase::CONTINUOUS:
      return Phase::continuous;
    case wire::Phase::CLOSING_CALL:
      return Phase::closing_call;
    case wire::Phase::PAUSED:
      return Phase::paused;
    case wire::Phase::HALTED:
      return Phase::halted;
    default:
      return Phase::closed;
  }
}

/// A bot's order as the gateway knows it.
struct Working {
  std::uint64_t client_order_id = 0;
  std::uint64_t order_id = 0;
  wire::Symbol symbol;
  Price price = 0;
  std::int64_t leaves = 0;
};

}  // namespace

struct Bots::State : Desk {
  State(Sessions& to, Ask asker, Options chosen)
      : sessions(&to), ask(std::move(asker)), options(chosen) {
    for (std::size_t bot = 0; bot < kBots; ++bot) {
      seats.at(bot).owner = this;
      seats.at(bot).bot = static_cast<Bot>(bot);
    }
  }
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;
  ~State() override { stop(); }

  /// One bot: its account, its session, and its orders.
  struct Seat final : SessionSink {
    State* owner = nullptr;
    Bot bot = Bot::noise;
    std::uint64_t account_id = 0;
    std::uint64_t asked = 0;
    std::int64_t asked_at = 0;
    SessionId session = 0;
    bool open = false;
    bool ready_ = false;
    /// Each request's id, and whose order it is about.
    std::map<std::uint64_t, std::uint64_t> tag_of;
    std::map<std::uint64_t, Working> orders;

    void ready() override { ready_ = true; }
    void report(const wire::ExecutionReport& report) override { owner->reported(*this, report); }
    void ended(EndReason /*reason*/) override {
      open = false;
      ready_ = false;
      owner->lost = true;
    }
  };

  void stop() {
    simulator.reset();
    for (Seat& seat : seats) {
      if (seat.open) {
        seat.open = false;
        sessions->close(seat.session, last_now);
      }
      seat.ready_ = false;
      // Asked for again by its name: the account may be gone, with a data service that lost its
      // disk, and its number be another's.
      seat.account_id = 0;
      seat.asked = 0;
      seat.asked_at = 0;
      seat.tag_of.clear();
      seat.orders.clear();
    }
  }

  // --- Desk ------------------------------------------------------------------------------

  Seat& seat_of(Bot bot) { return seats.at(static_cast<std::size_t>(bot)); }

  void place(const Order& order) override {
    Seat& seat = seat_of(order.bot);
    const Listing& listing = simulator->listing(order.symbol);
    wire::OrderNew sent;
    sent.client_order_id(++next_id);
    sent.symbol(listing.symbol.c_str());
    sent.side(order.side == Side::buy ? wire::Side::BUY : wire::Side::SELL);
    sent.type(order.kind == Kind::limit    ? wire::OrderType::LIMIT
              : order.kind == Kind::market ? wire::OrderType::MARKET
              : order.kind == Kind::stop   ? wire::OrderType::STOP
                                           : wire::OrderType::STOP_LIMIT);
    sent.time_in_force(order.stands == Stands::day   ? wire::TimeInForce::DAY
                       : order.stands == Stands::ioc ? wire::TimeInForce::IMMEDIATE_OR_CANCEL
                       : order.stands == Stands::at_the_open ? wire::TimeInForce::AT_THE_OPEN
                                                             : wire::TimeInForce::AT_THE_CLOSE);
    sent.price(order.price);
    sent.stop_price(order.stop);
    sent.quantity(order.quantity);
    sent.self_trade_prevention(wire::SelfTradePrevention::CANCEL_NEWEST);
    seat.tag_of[sent.client_order_id()] = order.tag;
    seat.orders[order.tag] = {.client_order_id = sent.client_order_id(),
                              .symbol = sent.symbol(),
                              .price = order.price,
                              .leaves = order.quantity};
    sessions->submit(seat.session, sent, last_now);
  }

  void replace(Bot bot, std::uint64_t tag, Price price, std::int64_t quantity) override {
    Seat& seat = seat_of(bot);
    const auto found = seat.orders.find(tag);
    if (found == seat.orders.end()) {
      return;
    }
    wire::OrderReplace sent;
    sent.client_order_id(++next_id);
    sent.original_client_order_id(found->second.client_order_id);
    sent.order_id(found->second.order_id);
    sent.symbol(found->second.symbol);
    sent.price(price);
    sent.quantity(quantity);
    seat.tag_of[sent.client_order_id()] = tag;
    sessions->replace(seat.session, sent, last_now);
  }

  void cancel(Bot bot, std::uint64_t tag) override {
    Seat& seat = seat_of(bot);
    const auto found = seat.orders.find(tag);
    if (found == seat.orders.end()) {
      return;
    }
    wire::OrderCancel sent;
    sent.client_order_id(++next_id);
    sent.original_client_order_id(found->second.client_order_id);
    sent.order_id(found->second.order_id);
    sent.symbol(found->second.symbol);
    seat.tag_of[sent.client_order_id()] = tag;
    sessions->cancel(seat.session, sent, last_now);
  }

  /// A report about a bot's order, as the bots' events.
  void reported(Seat& seat, const wire::ExecutionReport& report) {
    if (!simulator) {
      return;
    }
    auto tag = seat.tag_of.find(report.client_order_id());
    if (tag == seat.tag_of.end()) {
      // A fill of a resting order names the request that placed it, or the order alone.
      tag = std::ranges::find_if(seat.tag_of, [&](const auto& entry) {
        const auto order = seat.orders.find(entry.second);
        return order != seat.orders.end() && report.order_id() != 0 &&
               order->second.order_id == report.order_id();
      });
      if (tag == seat.tag_of.end()) {
        return;
      }
    }
    const std::uint64_t which = tag->second;
    const auto found = seat.orders.find(which);
    const auto done = [&] {
      if (found != seat.orders.end()) {
        std::erase_if(seat.tag_of, [&](const auto& entry) { return entry.second == which; });
        seat.orders.erase(found);
      }
      simulator->event({.what = Event::What::done, .bot = seat.bot, .tag = which});
    };
    switch (report.exec_type()) {
      case wire::ExecType::ORDER_ACCEPTED:
      case wire::ExecType::REPLACED:
      case wire::ExecType::RESTATED:
        if (found != seat.orders.end()) {
          Working& order = found->second;
          order.client_order_id =
              report.client_order_id() != 0 ? report.client_order_id() : order.client_order_id;
          order.order_id = report.order_id();
          order.price = report.price();
          order.leaves = report.leaves_quantity();
          simulator->event({.what = Event::What::open,
                            .bot = seat.bot,
                            .tag = which,
                            .quantity = order.leaves,
                            .price = order.price});
        }
        break;
      case wire::ExecType::TRADE:
        simulator->event({.what = Event::What::fill,
                          .bot = seat.bot,
                          .tag = which,
                          .quantity = report.last_quantity(),
                          .price = report.last_price()});
        if (report.leaves_quantity() == 0) {
          done();
        } else if (found != seat.orders.end()) {
          found->second.leaves = report.leaves_quantity();
        }
        break;
      case wire::ExecType::CANCELED:
      case wire::ExecType::EXPIRED:
      case wire::ExecType::REJECTED:
        done();
        break;
      case wire::ExecType::CANCEL_REJECTED:
        // The order is as it was, if it is still there: said so, so that the bot moves on.
        if (found != seat.orders.end()) {
          simulator->event({.what = Event::What::open,
                            .bot = seat.bot,
                            .tag = which,
                            .quantity = found->second.leaves,
                            .price = found->second.price});
        }
        break;
      default:
        break;
    }
  }

  // --- the steps ---------------------------------------------------------------------------

  void tick(std::int64_t now, const Books& books, const std::vector<wire::Instrument>& instruments,
            const std::vector<wire::Market>& markets) {
    last_now = now;
    if (lost) {
      // A session ended (the lease went elsewhere, the gateway drains): start again later.
      lost = false;
      stop();
      started_again_at = now + kAgainAfter;
    }
    if (now < started_again_at || instruments.empty()) {
      return;
    }
    // First: the bots' accounts.
    bool accounts = true;
    for (Seat& seat : seats) {
      if (seat.account_id != 0) {
        continue;
      }
      accounts = false;
      // Not at once after an answer that is none: that would be asked without a pause.
      if (now - seat.asked_at >= kAgainAfter) {
        wire::AccountChangeRequest change;
        change.action(wire::AccountAction::CREATE_BOT);
        change.request_key(keys());
        change.bot_name(bot_name(seat.bot));
        wire::ServiceRequest request;
        request.body().account_change(change);
        seat.asked = ask(std::move(request));
        seat.asked_at = now;
      }
    }
    if (!accounts) {
      return;
    }
    // Then their sessions. The first bot's account decides which of several gateways runs them
    // all: it is on one gateway at a time, and the others wait for it here, for as long as it
    // takes. Whoever has it opens the rest.
    bool ready = true;
    for (Seat& seat : seats) {
      if (!seat.open) {
        seat.open = true;
        seat.session = sessions->open({.account_id = seat.account_id,
                                       .kind = SessionKind::bot,
                                       .cancel_on_disconnect = true,
                                       .only_here = true},
                                      seat, now);
      }
      ready = ready && seat.ready_;
      if (!ready) {
        break;
      }
    }
    if (!ready) {
      return;
    }
    // Then the market; made anew when there is more of it than it was made for.
    if (!simulator) {
      start(books, instruments, markets);
    } else if (symbols.size() != instruments.size()) {
      lost = true;
      return;
    }
    for (std::size_t index = 0; index < symbols.size(); ++index) {
      const Book* const book = books.find(symbols[index]);
      if (book == nullptr || !book->whole) {
        simulator->state(index, {});
        continue;
      }
      simulator->state(index, {.phase = phase_of(*book),
                               .best_bid = book->bids.empty() ? 0 : book->bids.front().price,
                               .best_ask = book->asks.empty() ? 0 : book->asks.front().price,
                               .last = book->statistics.last(),
                               .lower_band = book->statistics.lower_band(),
                               .upper_band = book->statistics.upper_band(),
                               .limit_state = book->statistics.limit_state()});
    }
    if (now - thought_at >= kThinkEvery) {
      thought_at = now;
      simulator->tick(now);
    }
  }

  void start(const Books& books, const std::vector<wire::Instrument>& instruments,
             const std::vector<wire::Market>& markets) {
    std::vector<Listing> listings;
    symbols.clear();
    for (const wire::Instrument& instrument : instruments) {
      const auto market = std::ranges::find_if(markets, [&](const wire::Market& one) {
        return one.market_id() == instrument.market_id();
      });
      const Book* const book = books.find(symbol_key(instrument.symbol().c_str()));
      Listing listing;
      listing.symbol = instrument.symbol().c_str();
      listing.sector = instrument.sector().c_str();
      listing.start = book != nullptr && book->statistics.last() > 0 ? book->statistics.last()
                                                                     : instrument.reference_price();
      // A data service of a contract that had no volatility says 0: the seed's default.
      listing.volatility = instrument.volatility() != 0 ? instrument.volatility() : 3000;
      listing.round_lot = std::max<std::int64_t>(instrument.round_lot(), 1);
      for (const wire::TickRule& rule : instrument.tick_table()) {
        listing.ticks.emplace_back(rule.from_price(), rule.tick());
      }
      listing.day_seconds =
          market == markets.end() || market->schedule().kind() == wire::ScheduleKind::REAL
              ? kRealDaySeconds
              : std::max<std::int64_t>(market->schedule().continuous_seconds(), 1);
      symbols.push_back(symbol_key(listing.symbol));
      listings.push_back(std::move(listing));
    }
    simulator = std::make_unique<Simulator>(std::move(listings), options, *this);
  }

  bool on_reply(const wire::ServiceReply& reply) {
    for (Seat& seat : seats) {
      if (seat.asked == 0 || reply.correlation_id() != seat.asked) {
        continue;
      }
      seat.asked = 0;
      if (reply.status() == wire::RpcStatus::RPC_OK &&
          reply.body()._d() == wire::RpcKind::ACCOUNT_CHANGE) {
        seat.account_id = reply.body().account_change().account_id();
      }
      return true;
    }
    return false;
  }

  /// A request key no other change has: random, from the seed and a count.
  std::uint64_t keys() { return key_source() | 1U; }

  Sessions* sessions;
  Ask ask;
  Options options;
  std::array<Seat, kBots> seats{};
  std::unique_ptr<Simulator> simulator;
  std::vector<SymbolKey> symbols;
  std::mt19937_64 key_source{std::random_device{}()};
  std::uint64_t next_id = 0;
  std::int64_t last_now = 0;
  std::int64_t thought_at = 0;
  std::int64_t started_again_at = 0;
  bool lost = false;
};

Bots::Bots(Sessions& sessions, Ask ask, Options options)
    : state_(std::make_unique<State>(sessions, std::move(ask), options)) {}

Bots::~Bots() = default;

void Bots::tick(std::int64_t now, const Books& books,
                const std::vector<wire::Instrument>& instruments,
                const std::vector<wire::Market>& markets) {
  state_->tick(now, books, instruments, markets);
}

bool Bots::on_reply(const wire::ServiceReply& reply, std::int64_t /*now*/) {
  return state_->on_reply(reply);
}

bool Bots::running() const noexcept { return state_->simulator != nullptr; }

std::size_t Bots::working() const noexcept {
  return state_->simulator ? state_->simulator->working() : 0;
}

std::vector<std::uint64_t> Bots::accounts() const {
  std::vector<std::uint64_t> made;
  for (const auto& seat : state_->seats) {
    made.push_back(seat.account_id);
  }
  return made;
}

}  // namespace dse::gateway::sim
