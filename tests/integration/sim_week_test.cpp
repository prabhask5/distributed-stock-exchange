// What § Simulator promises, measured: the simulator's bots against the real matching
// engine, in process, for a simulated week of compressed days. Six symbols of the seed's kinds
// (a penny stock, a dear one, sectors shared and not); only bots trade.
//
//   - every symbol has a two-sided book within 10 s of the open, and during at least 99 % of
//     continuous trading (while it is not paused, halted or at a band),
//   - spreads and the day's range stay within what § Simulator sets,
//   - at least one limit state in the week, across the symbols,
//   - the engine refuses almost nothing the bots send.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "dse/engine/market.hpp"
#include "dse/engine/sequencer.hpp"
#include "dse/engine/view.hpp"
#include "dse/gateway/sim/simulator.hpp"

namespace dse {
namespace {

using engine::Input;
using engine::InputKind;
using engine::kNanosecondsPerSecond;
using engine::Phase;
using engine::Report;
using engine::Schedule;
using engine::ScheduleKind;
using engine::Symbol;
using gateway::sim::Bot;
using gateway::sim::Event;
using gateway::sim::Listing;
using gateway::sim::Order;
using gateway::sim::Price;
using gateway::sim::Shown;
using gateway::sim::Simulator;

constexpr std::int64_t kSecond = kNanosecondsPerSecond;
constexpr std::uint16_t kMarket = 1;
constexpr std::uint64_t kGateway = 1;

/// A compressed day of 34 minutes: closed 2, pre-open 1, continuous 30, closing call 1.
constexpr Schedule kDay{.kind = ScheduleKind::compressed,
                        .closed_seconds = 120,
                        .pre_open_seconds = 60,
                        .continuous_seconds = 1800,
                        .closing_call_seconds = 60,
                        .closing_cutoff_seconds = 10};
constexpr std::int64_t kCycle = 120 + 60 + 1800 + 60;
#ifdef DSE_SANITIZED
constexpr int kDays = 2;
#else
constexpr int kDays = 5;
#endif

struct Seeded {
  const char* symbol;
  const char* sector;
  Price price;
  std::uint32_t volatility;
};
constexpr std::array<Seeded, 6> kSymbols{{
    {"QUILO", "Industrials", 482'000, 3000},
    {"ZEPHA", "Industrials", 8'725'000, 2500},
    {"NIMBQ", "Technology", 231'800, 5000},
    {"WYNDL", "Technology", 94'400, 4500},
    {"TALLO", "Materials", 21'000, 6000},
    {"MIRRW", "Financials", 1'124'000, 2000},
}};

/// The engine's outputs, kept for the harness: market data into the view, reports in order.
struct Sink {
  engine::MarketView* view = nullptr;
  engine::TimerQueue* timers = nullptr;
  std::int64_t now = 0;
  std::vector<Report> reports;
  /// When each symbol last traded.
  std::map<std::uint64_t, std::int64_t> last_trade;
  /// How often a symbol has come to a band, and which are at one.
  std::int64_t limit_states = 0;
  std::map<std::uint64_t, bool> limited;

  void apply(const auto& body) {
    view->apply(engine::OutputRecord{.timestamp = now, .market_id = kMarket, .body = body});
  }
  void report(const Report& report) { reports.push_back(report); }
  void trade(const engine::Trade& trade) {
    last_trade[trade.symbol.key] = now;
    apply(trade);
  }
  void level(const engine::LevelUpdate& level) { apply(level); }
  void statistics(const engine::Statistics& statistics) {
    // As it is told: one that lasts less than a second is one.
    const bool at_a_band = statistics.limit_state != 0;
    limit_states += at_a_band && !limited[statistics.symbol.key] ? 1 : 0;
    limited[statistics.symbol.key] = at_a_band;
    apply(statistics);
  }
  void phase(const engine::PhaseUpdate& phase) { apply(phase); }
  void indicative(const engine::Indicative& indicative) { apply(indicative); }
  void halt(const engine::HaltUpdate& halt) { apply(halt); }
  void timer(const engine::TimerRequest& request) const { ASSERT_TRUE(timers->add(request)); }
};

/// The bots' desk: their orders become the engine's inputs, its reports their events.
struct Harness final : gateway::sim::Desk {
  struct Order_ {
    std::uint64_t id = 0;
    Price price = 0;
    std::int64_t leaves = 0;
    Symbol symbol;
  };
  Harness()
      : market(
            {.market_id = kMarket, .max_orders = 200'000, .ladder_levels = 8192, .schedule = kDay},
            instruments(), sink) {
    sink.view = &view;
    sink.timers = &timers;
  }

  static std::vector<engine::Instrument> instruments() {
    std::vector<engine::Instrument> made;
    made.reserve(kSymbols.size());
    for (const Seeded& seeded : kSymbols) {
      made.push_back(engine::make_instrument(seeded.symbol, seeded.price));
    }
    return made;
  }
  static std::vector<Symbol> symbols() {
    std::vector<Symbol> made;
    made.reserve(kSymbols.size());
    for (const Seeded& seeded : kSymbols) {
      made.emplace_back(seeded.symbol);
    }
    return made;
  }

  void process(Input input) {
    input.input_seq = ++inputs;
    input.timestamp = now;
    sink.now = now;
    market.process(input);
  }

  /// The clock to `time`, with every timer that comes due on the way.
  void advance(std::int64_t time) {
    engine::TimerRequest due;
    while (timers.pop_due(time, due)) {
      now = std::max(now, due.due);
      Input input;
      input.kind = InputKind::timer;
      input.client_order_id = due.timer_id;
      process(input);
    }
    now = std::max(now, time);
  }

  void place(const Order& order) override {
    ++sent;
    const std::uint64_t id = ++next_id;
    Input input;
    input.kind = InputKind::new_order;
    input.gateway_id = kGateway;
    input.account_id = static_cast<std::uint64_t>(order.bot) + 1;
    input.client_order_id = id;
    input.symbol = Symbol(kSymbols.at(order.symbol).symbol);
    input.side = order.side == gateway::sim::Side::buy ? engine::Side::buy : engine::Side::sell;
    input.type = order.kind == gateway::sim::Kind::limit    ? engine::OrderType::limit
                 : order.kind == gateway::sim::Kind::stop   ? engine::OrderType::stop
                 : order.kind == gateway::sim::Kind::market ? engine::OrderType::market
                                                            : engine::OrderType::stop_limit;
    input.time_in_force =
        order.stands == gateway::sim::Stands::day   ? engine::TimeInForce::day
        : order.stands == gateway::sim::Stands::ioc ? engine::TimeInForce::immediate_or_cancel
        : order.stands == gateway::sim::Stands::at_the_open ? engine::TimeInForce::at_the_open
                                                            : engine::TimeInForce::at_the_close;
    input.price = order.price;
    input.stop_price = order.stop;
    input.quantity = order.quantity;
    owner[id] = {order.bot, order.tag};
    current[{order.bot, order.tag}] = {
        .id = id, .price = order.price, .leaves = order.quantity, .symbol = input.symbol};
    process(input);
  }
  void replace(Bot bot, std::uint64_t tag, Price price, std::int64_t quantity) override {
    ++sent;
    const auto found = current.find({bot, tag});
    if (found == current.end()) {
      return;
    }
    const std::uint64_t id = ++next_id;
    owner[id] = {bot, tag};
    Input input;
    input.kind = InputKind::replace;
    input.gateway_id = kGateway;
    input.account_id = static_cast<std::uint64_t>(bot) + 1;
    input.client_order_id = id;
    input.original_client_order_id = found->second.id;
    input.price = price;
    input.quantity = quantity;
    input.symbol = found->second.symbol;
    process(input);
  }
  void cancel(Bot bot, std::uint64_t tag) override {
    ++sent;
    const auto found = current.find({bot, tag});
    if (found == current.end()) {
      return;
    }
    const std::uint64_t id = ++next_id;
    owner[id] = {bot, tag};
    Input input;
    input.kind = InputKind::cancel;
    input.gateway_id = kGateway;
    input.account_id = static_cast<std::uint64_t>(bot) + 1;
    input.client_order_id = id;
    input.original_client_order_id = found->second.id;
    input.symbol = found->second.symbol;
    process(input);
  }

  /// The reports since the last call, as the bots' events.
  void tell(Simulator& simulator) {
    for (const Report& report : std::exchange(sink.reports, {})) {
      const auto who = owner.find(report.client_order_id);
      if (who == owner.end()) {
        continue;
      }
      const auto [bot, tag] = who->second;
      const auto known = current.find({bot, tag});
      Order_ order = known == current.end() ? Order_{} : known->second;
      order.symbol = report.symbol;
      using engine::ExecType;
      switch (report.exec_type) {
        case ExecType::order_accepted:
        case ExecType::replaced:
        case ExecType::restated:
          order.id = report.client_order_id;
          order.price = report.price;
          order.leaves = report.leaves_quantity;
          current[{bot, tag}] = order;
          simulator.event({.what = Event::What::open,
                           .bot = bot,
                           .tag = tag,
                           .quantity = order.leaves,
                           .price = order.price});
          break;
        case ExecType::trade:
          simulator.event({.what = Event::What::fill,
                           .bot = bot,
                           .tag = tag,
                           .quantity = report.last_quantity,
                           .price = report.last_price});
          if (report.leaves_quantity == 0) {
            current.erase({bot, tag});
            simulator.event({.what = Event::What::done, .bot = bot, .tag = tag});
          }
          break;
        case ExecType::rejected:
          ++refused;
          [[fallthrough]];
        case ExecType::canceled:
        case ExecType::expired:
          current.erase({bot, tag});
          simulator.event({.what = Event::What::done, .bot = bot, .tag = tag});
          break;
        case ExecType::cancel_rejected:
          // The order is as it was: said so, so that the bot does not wait for it.
          if (known != current.end()) {
            simulator.event({.what = Event::What::open,
                             .bot = bot,
                             .tag = tag,
                             .quantity = order.leaves,
                             .price = order.price});
          }
          break;
        default:
          break;
      }
    }
  }

  /// What the market shows of symbol `index`.
  [[nodiscard]] Shown shown(std::size_t index) {
    const engine::BookView* const book = view.find(Symbol(kSymbols.at(index).symbol));
    Shown shown;
    shown.phase = static_cast<gateway::sim::Phase>(view.phase());
    if (book->halt == engine::HaltReason::limit_state_pause) {
      shown.phase = gateway::sim::Phase::paused;
    } else if (book->halt == engine::HaltReason::administrative) {
      shown.phase = gateway::sim::Phase::halted;
    }
    shown.best_bid = book->bids.empty() ? 0 : book->bids.front().price;
    shown.best_ask = book->asks.empty() ? 0 : book->asks.front().price;
    shown.last = book->statistics.last;
    shown.lower_band = book->statistics.lower_band;
    shown.upper_band = book->statistics.upper_band;
    shown.limit_state = book->statistics.limit_state != 0;
    return shown;
  }

  Sink sink;
  engine::MarketView view{kMarket, symbols()};
  engine::TimerQueue timers{4096};
  engine::Market<Sink> market;
  std::int64_t now = 0;
  std::uint64_t inputs = 0;
  std::uint64_t next_id = 0;
  std::map<std::uint64_t, std::pair<Bot, std::uint64_t>> owner;
  std::map<std::pair<Bot, std::uint64_t>, Order_> current;
  std::int64_t sent = 0;
  std::int64_t refused = 0;
};

TEST(SimulatedWeek, EverySymbolIsTwoSidedSpreadsAreNarrowAndBandsAreSometimesReached) {
  Harness harness;
  std::vector<Listing> listings;
  listings.reserve(kSymbols.size());
  for (const Seeded& seeded : kSymbols) {
    listings.push_back({.symbol = seeded.symbol,
                        .sector = seeded.sector,
                        .start = seeded.price,
                        .volatility = seeded.volatility,
                        .ticks = {{0, 1}, {10'000, 100}},
                        .day_seconds = kDay.continuous_seconds});
  }
  Simulator simulator(std::move(listings), {.seed = 42, .rate = 20}, harness);

  // From the start of a day's cycle, as the engine counts them.
  const std::int64_t start = ((1'800'000'000 / kCycle) + 1) * kCycle * kSecond;
  harness.now = start;
  harness.view.seed(harness.market);
  Input wake;
  wake.kind = InputKind::timer;
  wake.client_order_id = engine::timer_id(engine::TimerKind::wake, 0, 0);
  harness.process(wake);

  struct Tally {
    std::int64_t seconds = 0;
    std::int64_t two_sided = 0;
    std::int64_t late_opens = 0;
    std::vector<double> spreads;
    /// Each spread as a share of what is allowed at its price.
    std::vector<double> allowed;
    Price high = 0;
    Price low = 0;
    std::vector<double> ranges;
    /// When it last traded, and for how many seconds nobody has while it was open.
    std::int64_t traded = 0;
    std::int64_t silent = 0;
    std::int64_t longest_silence = 0;
  };
  std::vector<Tally> tallies(kSymbols.size());

  const std::int64_t end = start + (kDays * kCycle * kSecond);
  std::int64_t continuous_since = -1;
  std::int64_t last_second = start;
  constexpr std::size_t kOffered = 1;
  bool offered = false;
  for (std::int64_t now = start; now < end; now += kSecond / 10) {
    harness.advance(now);
    harness.tell(simulator);
    for (std::size_t index = 0; index < kSymbols.size(); ++index) {
      simulator.state(index, harness.shown(index));
    }
    simulator.tick(now);
    harness.tell(simulator);

    const bool continuous = harness.view.phase() == Phase::continuous;
    if (continuous && continuous_since < 0) {
      continuous_since = now;
    }
    // On the last day somebody offers to buy one of the companies, for a third more than it trades
    // at: that is what takes a price to its band.
    if (!offered && continuous && now > start + ((kDays - 1) * kCycle * kSecond) &&
        now > continuous_since + (kDay.continuous_seconds * kSecond / 2)) {
      offered = true;
      simulator.news(
          {.effects = {{.symbol = kOffered, .shift = 0.33}}, .mood = 0.1, .takeover = true});
    }
    if (!continuous && continuous_since >= 0) {
      // The day's continuous trading is over: its range, for each symbol.
      for (Tally& tally : tallies) {
        if (tally.low > 0) {
          tally.ranges.push_back(
              (static_cast<double>(tally.high) / static_cast<double>(tally.low)) - 1);
        }
        tally.high = 0;
        tally.low = 0;
      }
      continuous_since = -1;
    }
    if (now - last_second < kSecond) {
      continue;
    }
    last_second = now;
    for (std::size_t index = 0; index < kSymbols.size(); ++index) {
      Tally& tally = tallies[index];
      const Shown shown = harness.shown(index);
      if (!continuous || shown.phase != gateway::sim::Phase::continuous || shown.limit_state) {
        continue;
      }
      if (shown.last > 0) {
        tally.high = std::max(tally.high, shown.last);
        tally.low = tally.low == 0 ? shown.last : std::min(tally.low, shown.last);
      }
      const bool two_sided = shown.best_bid > 0 && shown.best_ask > 0;
      const std::int64_t into = now - continuous_since;
      if (into >= 10 * kSecond && into < 11 * kSecond && !two_sided) {
        ++tally.late_opens;
      }
      if (into < 10 * kSecond) {
        continue;
      }
      ++tally.seconds;
      // Seconds in which nobody traded though the symbol was open; a pause is not of them.
      const std::int64_t traded = harness.sink.last_trade[Symbol(kSymbols.at(index).symbol).key];
      tally.silent = traded > tally.traded ? 0 : tally.silent + 1;
      tally.traded = traded;
      tally.longest_silence = std::max(tally.longest_silence, tally.silent);
      if (two_sided) {
        ++tally.two_sided;
        const double mid = static_cast<double>(shown.best_bid + shown.best_ask) / 2;
        const auto spread = static_cast<double>(shown.best_ask - shown.best_bid);
        tally.spreads.push_back(spread / mid);
        // Against what § Simulator allows at this price: 1 % of it, or three ticks.
        const double tick = mid < 10'000 ? 1 : 100;
        tally.allowed.push_back(spread / std::max(0.01 * mid, 3 * tick));
      }
    }
  }

  const std::int64_t limit_states = harness.sink.limit_states;
  for (std::size_t index = 0; index < kSymbols.size(); ++index) {
    Tally& tally = tallies[index];
    SCOPED_TRACE(kSymbols.at(index).symbol);
    ASSERT_GT(tally.seconds, 0);
    EXPECT_EQ(tally.late_opens, 0) << "two-sided within 10 s of the open";
    EXPECT_GE(static_cast<double>(tally.two_sided) / static_cast<double>(tally.seconds), 0.99);
    std::ranges::sort(tally.spreads);
    const double median = tally.spreads.at(tally.spreads.size() / 2);
    const double worst = tally.spreads.at(tally.spreads.size() * 99 / 100);
    // The ranges of § Simulator: a median spread under 1 % of the price or three ticks, whichever
    // is wider (a cent is half a percent of a $2 stock), and the 99th percentile under 5 %.
    std::ranges::sort(tally.allowed);
    EXPECT_LE(tally.allowed.at(tally.allowed.size() / 2), 1.0) << "median spread " << median;
    EXPECT_LT(worst, 0.05) << "99th percentile of the spread";
    // A day's range between 0.2 % and 25 %: the market moves, and not without bound.
    for (const double range : tally.ranges) {
      EXPECT_GT(range, 0.002);
      // But for the company that somebody offered a third more for.
      EXPECT_LT(range, index == kOffered ? 0.5 : 0.25);
    }
    RecordProperty(
        std::string(kSymbols.at(index).symbol) + ".two_sided",
        std::to_string(static_cast<double>(tally.two_sided) / static_cast<double>(tally.seconds)));
    RecordProperty(std::string(kSymbols.at(index).symbol) + ".median_spread",
                   std::to_string(median));
    // One order a second crosses the spread: a symbol is not quoted and untraded.
    EXPECT_LT(tally.longest_silence, 30) << "seconds without a trade";
    RecordProperty(std::string(kSymbols.at(index).symbol) + ".quiet",
                   std::to_string(tally.longest_silence));
  }
  EXPECT_GE(limit_states, 1) << "at least one limit state in the week";
  EXPECT_LT(static_cast<double>(harness.refused), 0.02 * static_cast<double>(harness.sent))
      << harness.refused << " of " << harness.sent << " refused";
  RecordProperty("limit_states", std::to_string(limit_states));
  RecordProperty("messages", std::to_string(harness.sent));
}

}  // namespace
}  // namespace dse
