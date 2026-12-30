#pragma once

// The simulator's bots against the real matching engine, in one process and with a clock of its
// own: what the simulated week and the test of realism run. Only bots trade.

#include <algorithm>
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

namespace dse::test {

using engine::Input;
using engine::InputKind;
using engine::Report;
using engine::Symbol;
using gateway::sim::Bot;
using gateway::sim::Event;
using gateway::sim::Order;
using gateway::sim::Price;
using gateway::sim::Shown;
using gateway::sim::Simulator;

inline constexpr std::uint16_t kMarket = 1;
inline constexpr std::uint64_t kGateway = 1;

struct Seeded {
  std::string symbol;
  std::string sector;
  Price price = 0;
  std::uint32_t volatility = 0;
  std::int64_t shares = 0;
  bool fund = false;
};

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

  /// What traded and how often a price of a book changed, by symbol.
  struct Count {
    std::int64_t trades = 0;
    std::int64_t shares = 0;
    std::int64_t levels = 0;
    /// Trades that took the same side as the one before, of those of continuous trading.
    std::int64_t same_side = 0;
    std::int64_t regular = 0;
    engine::Side side = engine::Side::buy;
  };
  std::map<std::uint64_t, Count> counts;

  void apply(const auto& body) {
    view->apply(engine::OutputRecord{.timestamp = now, .market_id = kMarket, .body = body});
  }
  void report(const Report& report) { reports.push_back(report); }
  void trade(const engine::Trade& trade) {
    last_trade[trade.symbol.key] = now;
    Count& count = counts[trade.symbol.key];
    ++count.trades;
    count.shares += trade.quantity;
    if (trade.condition == engine::TradeCondition::regular) {
      count.same_side += count.regular > 0 && trade.aggressor == count.side ? 1 : 0;
      count.side = trade.aggressor;
      ++count.regular;
    }
    apply(trade);
  }
  void level(const engine::LevelUpdate& level) {
    ++counts[level.symbol.key].levels;
    apply(level);
  }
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
  Harness(std::vector<Seeded> seeded, const engine::Schedule& day)
      : listed(std::move(seeded)),
        view(kMarket, symbols()),
        market(
            {.market_id = kMarket, .max_orders = 400'000, .ladder_levels = 8192, .schedule = day},
            instruments(), sink) {
    sink.view = &view;
    sink.timers = &timers;
  }

  [[nodiscard]] std::vector<engine::Instrument> instruments() const {
    std::vector<engine::Instrument> made;
    made.reserve(listed.size());
    for (const Seeded& seeded : listed) {
      made.push_back(engine::make_instrument(seeded.symbol, seeded.price));
    }
    return made;
  }
  [[nodiscard]] std::vector<Symbol> symbols() const {
    std::vector<Symbol> made;
    made.reserve(listed.size());
    for (const Seeded& seeded : listed) {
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
    input.symbol = Symbol(listed.at(order.symbol).symbol);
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

  std::vector<gateway::sim::Race> races;
  void raced(const gateway::sim::Race& race) override { races.push_back(race); }

  /// What a bot's trades brought in, in dollars, and what they left it.
  struct Purse {
    double cash = 0;
    double fees = 0;
    std::map<std::uint64_t, std::int64_t> shares;
  };
  std::map<Bot, Purse> purses;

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
          if (order.id != 0 && order.id != report.client_order_id) {
            owner.erase(order.id);
          }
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
        case ExecType::trade: {
          Purse& purse = purses[bot];
          const std::int64_t way = report.side == engine::Side::buy ? 1 : -1;
          purse.cash -=
              static_cast<double>((way * report.last_quantity * report.last_price) + report.fee) /
              10'000;
          purse.fees += static_cast<double>(report.fee) / 10'000;
          purse.shares[report.symbol.key] += way * report.last_quantity;
          simulator.event({.what = Event::What::fill,
                           .bot = bot,
                           .tag = tag,
                           .quantity = report.last_quantity,
                           .price = report.last_price});
          if (report.leaves_quantity == 0) {
            current.erase({bot, tag});
            owner.erase(report.client_order_id);
            simulator.event({.what = Event::What::done, .bot = bot, .tag = tag});
          }
          break;
        }
        case ExecType::rejected:
          ++refused;
          [[fallthrough]];
        case ExecType::canceled:
        case ExecType::expired:
          current.erase({bot, tag});
          owner.erase(who);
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
    const engine::BookView* const book = view.find(Symbol(listed.at(index).symbol));
    Shown shown;
    shown.phase = static_cast<gateway::sim::Phase>(view.phase());
    if (book->halt == engine::HaltReason::limit_state_pause) {
      shown.phase = gateway::sim::Phase::paused;
    } else if (book->halt == engine::HaltReason::administrative) {
      shown.phase = gateway::sim::Phase::halted;
    }
    shown.best_bid = book->bids.empty() ? 0 : book->bids.front().price;
    shown.best_ask = book->asks.empty() ? 0 : book->asks.front().price;
    shown.bid_size = book->bids.empty() ? 0 : book->bids.front().quantity;
    shown.ask_size = book->asks.empty() ? 0 : book->asks.front().quantity;
    shown.last = book->statistics.last;
    shown.lower_band = book->statistics.lower_band;
    shown.upper_band = book->statistics.upper_band;
    shown.limit_state = book->statistics.limit_state != 0;
    return shown;
  }

  std::vector<Seeded> listed;
  Sink sink;
  engine::MarketView view;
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

}  // namespace dse::test
