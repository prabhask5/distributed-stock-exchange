#include "dse/gateway/sim/bots.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>

#include "dse/dds/schedule.hpp"
#include "dse/gateway/risk.hpp"
#include "dse/gateway/sim/stories.hpp"
#include "dse/world/weather.hpp"

namespace dse::gateway::sim {

namespace {

/// How often the bots think: ten times a second.
constexpr std::int64_t kThinkEvery = kNanosecondsPerSecond / 10;
/// What the traders have on its way leaves this often, all that has arrived by then in the order in
/// which it did: when each message arrived is worked out, to the microsecond, and not waited for.
/// Sent one by one each would cost the whole exchange a packet for every program, a thread that
/// wakes for every packet, and the engine a write to the disk.
constexpr std::int64_t kSendEvery = kNanosecondsPerSecond / 100;
/// A data service that has not answered is asked again after this long; a bot whose session
/// ended is started again after it.
constexpr std::int64_t kAgainAfter = 5 * kNanosecondsPerSecond;
/// The bots whose accounts and sessions are being got at a time.
constexpr std::size_t kOpenedAtOnce = 16;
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
  Why why = Why::quote;
  bool traded = false;
  /// The requests about it that `Seat::tag_of` has, the oldest first.
  std::vector<std::uint64_t> requests;
};

/// What the traders say is for people to read: a small trader's words and a firm's, so many a
/// second at most.
constexpr double kSaidBySmall = 4;
constexpr double kSaidByFirms = 3;
/// A small trader that has less than this left has lost it all, and begins anew.
constexpr double kBroke = 60;
constexpr double kPerDollar = 10'000;
/// The bots before this one need not know what they have.
constexpr std::size_t kTalkers = 9;

/// Whose trades nobody has anything to say about: they are what goes on all the time.
[[nodiscard]] constexpr bool talks(Bot bot) noexcept {
  return bot > Bot::taker && bot != Bot::high_speed;
}

}  // namespace

struct Bots::State : Desk {
  State(Sessions& to, Ask asker, Options chosen, Voice says)
      : sessions(&to),
        ask(std::move(asker)),
        options(chosen),
        voice(std::move(says)),
        desk(chosen.seed),
        chance(chosen.seed ^ 0xB07ULL) {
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
    /// The ids of the requests a report may still name, and whose order each is about. A quote is
    /// moved thousands of times in a day: what each move leaves here goes with the next one.
    std::map<std::uint64_t, std::uint64_t> tag_of;
    /// The same by the engine's number for the order.
    std::map<std::uint64_t, std::uint64_t> tag_by_order;
    std::map<std::uint64_t, Working> orders;

    /// `request` is about the order `tag`, which is one of `orders`.
    void asks(std::uint64_t request, std::uint64_t tag) {
      tag_of[request] = tag;
      orders.at(tag).requests.push_back(request);
    }
    /// The order goes by the request `now`: no report names one from before it any more.
    void goes_by(Working& order, std::uint64_t now) {
      const auto before = std::ranges::lower_bound(order.requests, now);
      std::for_each(order.requests.begin(), before,
                    [&](std::uint64_t request) { tag_of.erase(request); });
      order.requests.erase(order.requests.begin(), before);
    }
    /// A request came to nothing.
    void forgets(Working& order, std::uint64_t request) {
      if (request != order.client_order_id && std::erase(order.requests, request) != 0) {
        tag_of.erase(request);
      }
    }
    void ends(std::map<std::uint64_t, Working>::iterator order) {
      for (const std::uint64_t request : order->second.requests) {
        tag_of.erase(request);
      }
      tag_by_order.erase(order->second.order_id);
      orders.erase(order);
    }

    void ready() override { ready_ = true; }
    void changed() override { owner->purse_of(*this); }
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
      seat.tag_by_order.clear();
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
    if (const auto before = seat.orders.find(order.tag); before != seat.orders.end()) {
      seat.ends(before);
    }
    seat.orders[order.tag] = {.client_order_id = sent.client_order_id(),
                              .symbol = sent.symbol(),
                              .price = order.price,
                              .leaves = order.quantity,
                              .why = order.why};
    seat.asks(sent.client_order_id(), order.tag);
    sessions->submit(seat.session, sent, last_now, order.borrow);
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
    seat.asks(sent.client_order_id(), tag);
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
    seat.asks(sent.client_order_id(), tag);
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
      tag = report.order_id() != 0 ? seat.tag_by_order.find(report.order_id())
                                   : seat.tag_by_order.end();
      if (tag == seat.tag_by_order.end()) {
        return;
      }
    }
    const std::uint64_t which = tag->second;
    const auto found = seat.orders.find(which);
    const auto done = [&] {
      if (found != seat.orders.end()) {
        seat.ends(found);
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
          if (order.order_id != report.order_id()) {
            seat.tag_by_order.erase(order.order_id);
            order.order_id = report.order_id();
            seat.tag_by_order[order.order_id] = which;
          }
          seat.goes_by(order, order.client_order_id);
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
        if (found != seat.orders.end() && !found->second.traded) {
          found->second.traded = true;
          say(seat, report, found->second.why);
        }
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
          seat.forgets(found->second, report.client_order_id());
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

  void raced(const Race& race) override {
    if (!voice.raced || race.symbol >= symbols.size()) {
      return;
    }
    wire::RaceRun run;
    run.symbol(simulator->listing(race.symbol).symbol.c_str());
    run.at(race.at);
    run.side(race.side == Side::buy ? wire::Side::BUY : wire::Side::SELL);
    run.price(race.price);
    for (const Race::Runner& runner : race.runners) {
      if (run.runners().size() == wire::RACE_RUNNERS) {
        break;
      }
      wire::RaceRunner each;
      each.trader(bot_name(runner.bot).c_str());
      each.pulls(runner.pulls);
      each.nanoseconds(runner.nanoseconds);
      each.won(runner.won);
      each.quantity(runner.quantity);
      run.runners().push_back(each);
    }
    voice.raced(run);
  }

  /// How the lead maker of one company after another keeps to its duties: each every few seconds.
  void tell_duties(std::int64_t now) {
    if (!voice.quoting || symbols.empty()) {
      return;
    }
    duty_next = (duty_next + 1) % symbols.size();
    const Duty duty = simulator->duty(duty_next);
    const auto part = [](double of) {
      return static_cast<std::uint32_t>(std::lround(of * 10'000));
    };
    wire::Quoting quoting;
    quoting.symbol(simulator->listing(duty_next).symbol.c_str());
    quoting.lead(bot_name(duty.lead).c_str());
    quoting.present_bp(part(duty.present));
    quoting.at_best_bp(part(duty.at_best));
    quoting.apart_bp(part(duty.apart));
    quoting.at(now);
    voice.quoting(quoting);
  }

  /// What the companies earn, and what the bank asks for money: what the patient funds go by.
  void mind_the_business(const std::vector<wire::Market>& markets) {
    if (!markets.empty()) {
      const std::int64_t today =
          trading::phase_at(dds::schedule_of(markets.front().schedule()), last_now).trading_day;
      if (today != trading_day) {
        trading_day = today;
        simulator->day(today);
        rate = world::economy_of(today).rate;
      }
    }
    for (std::size_t index = 0; index < symbols.size(); ++index) {
      if (const auto company = companies.find(symbols[index]); company != companies.end()) {
        constexpr std::int64_t kQuarters = 4;
        simulator->business(index, company->second.expected() * kQuarters, rate);
      }
    }
  }

  /// The trader says why it made this trade, if it is one that talks and not too much is said.
  void say(const Seat& seat, const wire::ExecutionReport& report, Why why) {
    if (!voice.said || !talks(seat.bot)) {
      return;
    }
    double& allowed = is_small(seat.bot) ? small_talk : firm_talk;
    if (allowed < 1 || (allowed < 2 && !chance.chance(0.3))) {
      return;
    }
    allowed -= 1;
    wire::Said said;
    said.account_id(seat.account_id);
    said.name(bot_name(seat.bot).c_str());
    said.symbol(report.symbol());
    said.side(report.side());
    said.quantity(report.last_quantity() + report.leaves_quantity());
    said.price(report.last_price());
    said.at(report.timestamp());
    said.why(static_cast<std::uint8_t>(why));
    voice.said(said);
  }

  /// What the trader of a seat has now, for whoever decides for it.
  void purse_of(const Seat& seat) {
    const AccountRisk* const risk = sessions->risk_of(seat.account_id);
    if (!simulator || risk == nullptr || static_cast<std::size_t>(seat.bot) <= kTalkers) {
      return;
    }
    std::vector<std::int64_t> shares;
    shares.reserve(symbols.size());
    for (const SymbolKey symbol : symbols) {
      shares.push_back(risk->position(symbol));
    }
    simulator->has(seat.bot, static_cast<double>(risk->cash()) / kPerDollar, shares);
  }

  /// A small trader that has lost it all begins anew, as anyone may: with what it began with.
  void mind_the_broke(std::int64_t now, const Books& books) {
    constexpr std::int64_t kEvery = 60 * kNanosecondsPerSecond;
    if (now - counted_at < kEvery) {
      return;
    }
    counted_at = now;
    for (const Seat& seat : seats) {
      const AccountRisk* const risk = sessions->risk_of(seat.account_id);
      if (!is_small(seat.bot) || risk == nullptr || risk->open_orders() != 0) {
        continue;
      }
      auto worth = static_cast<double>(risk->cash());
      for (const AccountRisk::Position& position : risk->positions()) {
        const Book* const book = books.find(position.symbol);
        const std::int64_t last = book != nullptr ? book->statistics.last() : 0;
        // Of what has not traded today nothing is known: nobody is broke for it.
        worth += static_cast<double>(position.quantity) *
                 static_cast<double>(last > 0 ? last : 1'000'000);
      }
      if (worth / kPerDollar >= kBroke) {
        continue;
      }
      wire::AccountChangeRequest change;
      change.action(wire::AccountAction::RESET);
      change.request_key(keys());
      change.account_id(seat.account_id);
      wire::ServiceRequest request;
      request.body().account_change(change);
      [[maybe_unused]] const std::uint64_t asked = ask(std::move(request));
      if (voice.said) {
        wire::Said said;
        said.account_id(seat.account_id);
        said.name(bot_name(seat.bot).c_str());
        said.at(now);
        said.why(static_cast<std::uint8_t>(Why::forced));
        voice.said(said);
      }
    }
  }

  /// What is to happen in the world now (§ News): asked for, and heard of when it is out.
  void mind_the_news(std::int64_t now, const Books& books,
                     const std::vector<wire::Instrument>& instruments,
                     const std::vector<wire::Market>& markets) {
    if (!voice.headline || markets.empty()) {
      return;
    }
    const double seconds =
        static_cast<double>(now - std::exchange(news_at, now)) / kNanosecondsPerSecond;
    const trading::Schedule schedule = dds::schedule_of(markets.front().schedule());
    const trading::PhaseWindow window = trading::phase_at(schedule, now);
    if (window.phase != trading::Phase::continuous || seconds > 60) {
      return;
    }
    std::vector<Subject> subjects;
    subjects.reserve(instruments.size());
    for (const wire::Instrument& instrument : instruments) {
      const SymbolKey key = symbol_key(instrument.symbol().c_str());
      const auto company = companies.find(key);
      const Book* const book = books.find(key);
      const std::int64_t last = book == nullptr               ? 0
                                : book->statistics.last() > 0 ? book->statistics.last()
                                                              : book->statistics.previous_close();
      Subject subject{.symbol = instrument.symbol().c_str(),
                      .name = instrument.display_name().c_str(),
                      .sector = instrument.sector().c_str(),
                      .price = last > 0 ? last : instrument.reference_price()};
      if (company != companies.end()) {
        const wire::Company& known = company->second;
        subject.fund = known.fund();
        subject.expected = known.expected();
        subject.results_day = known.results_day() > 0 ? known.results_day() : -1;
        subject.results_at = known.results_at_bp() / 10'000.0;
        subject.will_say = known.will_say();
        subject.will_expect = known.will_expect();
      }
      subjects.push_back(std::move(subject));
    }
    std::ranges::sort(subjects, {}, &Subject::symbol);
    const auto length = static_cast<double>(window.end - window.begin);
    for (const wire::Headline& headline :
         desk.turn(window.trading_day, static_cast<double>(now - window.begin) / length, seconds,
                   length / kNanosecondsPerSecond, subjects)) {
      voice.headline(headline);
    }
  }

  void heard(const wire::Headline& headline) {
    // One that was out before this gateway began is history.
    if (!simulator || headline.at() < begun_at) {
      return;
    }
    News news{.mood = headline.mood_bp() / 10'000.0,
              .forced = headline.forced(),
              .takeover = headline.takeover(),
              .exact = headline.kind() == wire::HeadlineKind::EXCHANGE_NEWS};
    for (const wire::HeadlineEffect& effect : headline.effects()) {
      const auto known = std::ranges::find(symbols, symbol_key(effect.symbol().c_str()));
      if (known != symbols.end()) {
        news.effects.push_back({.symbol = static_cast<std::size_t>(known - symbols.begin()),
                                .shift = effect.shift_bp() / 10'000.0});
      }
    }
    simulator->news(news);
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
    // First: an account and a session for each. The first bot's account decides which of several
    // gateways runs them all: it is on one gateway at a time, and the others wait for it here, for
    // as long as it takes, and ask for nothing else. Whoever has it opens the rest, a few at a
    // time: people whose gateway has gone are waiting for their accounts just then.
    bool ready = true;
    std::size_t under_way = 0;
    for (Seat& seat : seats) {
      if (seat.ready_) {
        continue;
      }
      ready = false;
      if (seat.account_id == 0) {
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
      } else if (!seat.open) {
        seat.open = true;
        seat.session = sessions->open(
            {.account_id = seat.account_id,
             .kind = SessionKind::bot,
             .cancel_on_disconnect = true,
             .only_here = true,
             .makes_markets = seat.bot <= Bot::maker_3 || seat.bot == Bot::high_speed},
            seat, now);
      }
      if (++under_way == kOpenedAtOnce || &seat == &seats.front()) {
        break;
      }
    }
    if (!ready) {
      return;
    }
    if (simulator && now - sent_at < kSendEvery && now >= sent_at) {
      return;
    }
    sent_at = now;
    // Then the market; made anew when there is more of it than it was made for.
    if (!simulator) {
      start(instruments, markets);
    } else if (!std::ranges::equal(instruments, listed, same)) {
      lost = true;
      return;
    }
    for (std::size_t index = 0; index < symbols.size(); ++index) {
      const Book* const book = books.find(symbols[index]);
      if (book == nullptr || !book->whole) {
        simulator->state(index, {});
        continue;
      }
      if (!begun[index]) {
        // The traders are new and the company is not: its price goes on from its last trade, or
        // before the day's first one from the close, and never from what it was listed at.
        begun[index] = true;
        const wire::Statistics& stands = book->statistics;
        if (const Price price = stands.last() > 0 ? stands.last() : stands.previous_close();
            price > 0) {
          simulator->begin(index, price);
        }
      }
      simulator->state(index, {.phase = phase_of(*book),
                               .best_bid = book->bids.empty() ? 0 : book->bids.front().price,
                               .best_ask = book->asks.empty() ? 0 : book->asks.front().price,
                               .bid_size = book->bids.empty() ? 0 : book->bids.front().quantity,
                               .ask_size = book->asks.empty() ? 0 : book->asks.front().quantity,
                               .last = book->statistics.last(),
                               .lower_band = book->statistics.lower_band(),
                               .upper_band = book->statistics.upper_band(),
                               .limit_state = book->statistics.limit_state()});
    }
    if (now - thought_at >= kThinkEvery) {
      const double seconds =
          std::min(1.0, static_cast<double>(now - thought_at) / kNanosecondsPerSecond);
      small_talk = std::min(2 * kSaidBySmall, small_talk + (kSaidBySmall * seconds));
      firm_talk = std::min(2 * kSaidByFirms, firm_talk + (kSaidByFirms * seconds));
      thought_at = now;
      mind_the_news(now, books, instruments, markets);
      mind_the_business(markets);
      tell_duties(now);
      mind_the_broke(now, books);
      simulator->tick(now);
    }
    simulator->deliver(now);
  }

  /// The same company, in the same shares: a price of before a split is of other ones.
  [[nodiscard]] static bool same(const wire::Instrument& one, const wire::Instrument& other) {
    return symbol_key(one.symbol().c_str()) == symbol_key(other.symbol().c_str()) &&
           one.splits() == other.splits();
  }

  void start(const std::vector<wire::Instrument>& instruments,
             const std::vector<wire::Market>& markets) {
    std::vector<Listing> listings;
    symbols.clear();
    for (const wire::Instrument& instrument : instruments) {
      const auto market = std::ranges::find_if(markets, [&](const wire::Market& one) {
        return one.market_id() == instrument.market_id();
      });
      Listing listing;
      listing.symbol = instrument.symbol().c_str();
      listing.sector = instrument.sector().c_str();
      listing.start = instrument.reference_price();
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
      if (const auto company = companies.find(symbol_key(listing.symbol));
          company != companies.end()) {
        listing.shares = company->second.shares();
        listing.base = company->second.base();
        listing.fund = company->second.fund();
      }
      symbols.push_back(symbol_key(listing.symbol));
      listings.push_back(std::move(listing));
    }
    begun.assign(symbols.size(), false);
    listed = instruments;
    // As many trades and quotes as the usual number of companies makes, however many there are:
    // what the server has for them does not grow with the exchange.
    constexpr double kUsualSymbols = 25;
    Options these = options;
    these.spread = kThinkEvery;
    these.rate *= std::min(1.0, kUsualSymbols / static_cast<double>(listings.size()));
    simulator = std::make_unique<Simulator>(std::move(listings), these, *this);
    trading_day = -1;
    begun_at = last_now;
    counted_at = last_now;
    news_at = last_now;
    for (const Seat& seat : seats) {
      purse_of(seat);
    }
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
  Voice voice;
  NewsDesk desk;
  Random chance;
  std::unordered_map<SymbolKey, wire::Company> companies;
  std::int64_t begun_at = 0;
  std::int64_t counted_at = 0;
  std::int64_t news_at = 0;
  std::int64_t trading_day = -1;
  std::int64_t rate = 300;
  std::size_t duty_next = 0;
  double small_talk = 0;
  double firm_talk = 0;
  std::array<Seat, kBots> seats{};
  std::unique_ptr<Simulator> simulator;
  std::vector<SymbolKey> symbols;
  /// What there was to trade when the simulator was made.
  std::vector<wire::Instrument> listed;
  /// Which of them the simulator knows the price of.
  std::vector<bool> begun;
  std::mt19937_64 key_source{std::random_device{}()};
  std::uint64_t next_id = 0;
  std::int64_t last_now = 0;
  std::int64_t thought_at = 0;
  std::int64_t sent_at = 0;
  std::int64_t started_again_at = 0;
  bool lost = false;
};

Bots::Bots(Sessions& sessions, Ask ask, Options options, Voice voice)
    : state_(std::make_unique<State>(sessions, std::move(ask), options, std::move(voice))) {}

Bots::~Bots() = default;

void Bots::tick(std::int64_t now, const Books& books,
                const std::vector<wire::Instrument>& instruments,
                const std::vector<wire::Market>& markets) {
  state_->tick(now, books, instruments, markets);
}

bool Bots::on_reply(const wire::ServiceReply& reply, std::int64_t /*now*/) {
  return state_->on_reply(reply);
}

void Bots::heard(const wire::Headline& headline) { state_->heard(headline); }

void Bots::named(std::string_view bot, std::string_view name) {
  if (!name.empty()) {
    state_->desk.named(bot, name);
  }
}

void Bots::told(const wire::Company& company) {
  state_->companies[symbol_key(company.symbol().c_str())] = company;
}

bool Bots::running() const noexcept { return state_->simulator != nullptr; }

std::size_t Bots::working() const noexcept {
  return state_->simulator ? state_->simulator->working() : 0;
}

std::size_t Bots::remembered() const noexcept {
  std::size_t all = 0;
  for (const auto& seat : state_->seats) {
    all += seat.tag_of.size();
  }
  return all;
}

std::vector<std::uint64_t> Bots::accounts() const {
  std::vector<std::uint64_t> made;
  for (const auto& seat : state_->seats) {
    made.push_back(seat.account_id);
  }
  return made;
}

}  // namespace dse::gateway::sim
