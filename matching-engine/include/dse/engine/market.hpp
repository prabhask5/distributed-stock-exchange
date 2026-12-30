#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include "dse/engine/bands.hpp"
#include "dse/engine/book.hpp"
#include "dse/engine/types.hpp"

namespace dse::engine {

struct MarketConfig {
  std::uint16_t market_id = 0;
  /// Open orders the market can hold; the pool is allocated at start.
  std::uint32_t max_orders = 4'000'000;
  /// Price levels in each ladder's window, centred on the instrument's reference price.
  std::size_t ladder_levels = 4096;
  /// The market's trading day.
  Schedule schedule;
  /// A good-till-cancel order expires at the close of this many trading days, its first included.
  std::uint32_t max_gtc_days = 90;
};

/// One market: the books of its symbols and the rules that match their orders
/// (§ Market rules). `process` turns one input into the outputs it causes, handed to
/// `Sink` in the order they happen:
///
///   sink.report(const Report&)         an execution report
///   sink.trade(const Trade&)           a trade print, after the two reports of its fill
///   sink.level(const LevelUpdate&)     a price level's new aggregate
///   sink.statistics(const Statistics&) once per symbol, after everything else it did, when it
///   traded sink.phase(const PhaseUpdate&)     the market has entered a phase sink.indicative(const
///   Indicative&) what a symbol's cross would do, during a call sink.timer(const TimerRequest&) the
///   market wants a `timer` input at that time
///
/// The trading day (§ Market rules) runs on those timers: a market that has seen no
/// input is not started; its first input starts it in the phase its schedule
/// puts that moment in, and from then on each phase ends when its timer comes.
///
/// The outputs are a function of the inputs alone: no clock, no randomness,
/// no iteration whose order depends on addresses. One thread uses a market.
template <class Sink>
class Market {
 public:
  Market(const MarketConfig& config, std::span<const Instrument> instruments, Sink& sink)
      : sink_(&sink),
        market_id_(config.market_id),
        pool_(config.max_orders),
        by_order_id_(pool_, config.max_orders),
        by_client_order_id_(pool_, config.max_orders),
        by_account_(pool_, config.max_orders),
        symbol_slots_(std::bit_ceil((instruments.size() * 2) + 2), kNoBook),
        schedule_(config.schedule),
        max_gtc_days_(config.max_gtc_days),
        step_(std::max<std::int64_t>(1, wall_time(config.schedule, kReferenceStep))) {
    books_.reserve(instruments.size());
    for (const Instrument& instrument : instruments) {
      std::size_t slot = mix(instrument.symbol.key) & (symbol_slots_.size() - 1);
      while (symbol_slots_[slot] != kNoBook) {
        slot = (slot + 1) & (symbol_slots_.size() - 1);
      }
      symbol_slots_[slot] = static_cast<std::uint16_t>(books_.size());
      books_.emplace_back(instrument, config.ladder_levels);
    }
    // The most a cross can involve; reserved, not touched, until one does.
    for (auto* interest : {&buy_interest_, &sell_interest_}) {
      interest->reserve(config.max_orders);
    }
    for (auto* handles : {&held_limits_, &scratch_handles_}) {
      handles->reserve(config.max_orders);
    }
    for (auto* levels : {&changed_bids_, &changed_asks_}) {
      levels->reserve(config.max_orders);
    }
  }

  Market(const Market&) = delete;
  Market& operator=(const Market&) = delete;
  Market(Market&&) = delete;
  Market& operator=(Market&&) = delete;
  ~Market() = default;

  void process(const Input& input) {
    now_ = input.timestamp;
    if (!started_) {
      start();
    }
    switch (input.kind) {
      case InputKind::new_order:
        new_order(input);
        break;
      case InputKind::cancel:
        cancel(input);
        break;
      case InputKind::replace:
        replace(input);
        break;
      case InputKind::mass_cancel:
        mass_cancel(input);
        break;
      case InputKind::timer:
        timer(input.client_order_id);
        break;
      case InputKind::admin:
        admin(input);
        break;
      case InputKind::take_orders:
        take_orders(input);
        break;
    }
#ifdef DSE_CHECK_INVARIANTS
    if (!check_invariants()) {
      std::abort();
    }
#endif
  }

  [[nodiscard]] std::uint32_t open_orders() const noexcept { return pool_.live(); }
  /// For a new market that had another journal before (§ Matching engine): its orders, executions
  /// and trades are numbered from after `number`, and the first input it gets closes `leftovers`.
  void start_after(std::uint64_t number, std::vector<Leftover> leftovers) {
    last_order_number_ = last_exec_id_ = last_trade_id_ = number;
    leftovers_ = std::move(leftovers);
  }

  [[nodiscard]] std::uint16_t market_id() const noexcept { return market_id_; }
  /// The phase the market is in; `closed` before its first input.
  [[nodiscard]] Phase phase() const noexcept { return phase_; }
  /// When the phase is scheduled to end.
  [[nodiscard]] std::int64_t phase_end() const noexcept { return window_.end; }
  [[nodiscard]] std::size_t symbols() const noexcept { return books_.size(); }

  /// What market data says of one symbol besides its levels.
  struct Image {
    Statistics statistics;
    HaltReason halt = HaltReason::not_halted;
    /// When a pause is due to end; 0 when nothing says.
    std::int64_t reopen = 0;
  };

  /// One symbol's book as its market data describes it: `begin(symbol)`,
  /// then `level(side, price, quantity, order_count)` for each price level,
  /// bids from the highest and then offers from the lowest. Only between inputs.
  template <class Begin, class Level>
  [[nodiscard]] Image image(std::size_t index, Begin begin, Level level) const {
    const Book& book = books_[index];
    begin(book.symbol);
    for (const Side side : {Side::buy, Side::sell}) {
      const Ladder& ladder = side == Side::buy ? book.bids : book.asks;
      Price price = 0;
      Quantity quantity = 0;
      std::uint32_t count = 0;
      for (Handle handle = ladder.best(pool_); handle != kNone;
           handle = ladder.after(pool_, handle)) {
        const Order& order = pool_[handle];
        if (count != 0 && order.price != price) {
          level(side, price, quantity, count);
          quantity = 0;
          count = 0;
        }
        price = order.price;
        quantity += shown(order);
        ++count;
      }
      if (count != 0) {
        level(side, price, quantity, count);
      }
    }
    return {.statistics = book.statistics, .halt = book.halt, .reopen = book.halt_due};
  }

  /// The position on the symbol's tick grid at which the window of its ladders starts; -1 for a
  /// symbol the market does not have.
  [[nodiscard]] std::int64_t window_base(Symbol symbol) const noexcept {
    for (const Book& book : books_) {
      if (book.symbol == symbol) {
        return book.bids.base();
      }
    }
    return -1;
  }

  /// Appends everything a market with the same instruments needs to carry on
  /// exactly as this one would (§ Matching engine, snapshots). Only between inputs.
  void save(std::vector<std::byte>& out) const {
    put(out, kSnapshotVersion);
    put(out, market_id_);
    put(out, last_order_number_);
    put(out, last_exec_id_);
    put(out, last_trade_id_);
    put(out, SavedDay{.window_begin = window_.begin,
                      .window_end = window_.end,
                      .trading_day = window_.trading_day,
                      .phase_due = phase_due_,
                      .session = session_,
                      .generation = generation_,
                      .phase = phase_,
                      .started = static_cast<std::uint8_t>(started_ ? 1 : 0),
                      .doubled = static_cast<std::uint8_t>(doubled_ ? 1 : 0)});
    put(out, static_cast<std::uint32_t>(leftovers_.size()));
    for (const Leftover& leftover : leftovers_) {
      put(out, leftover);
    }
    put(out, static_cast<std::uint32_t>(books_.size()));
    for (const Book& book : books_) {
      put(out, book.symbol.key);
      put(out, book.statistics);
      put(out, SavedIndicative{.price = book.published.price,
                               .matched_quantity = book.published.matched_quantity,
                               .imbalance_quantity = book.published.imbalance_quantity,
                               .imbalance_side = book.published.imbalance_side,
                               .has_price = static_cast<std::uint8_t>(book.published.has_price),
                               .has_traded = static_cast<std::uint8_t>(book.has_traded)});
      put(out, SavedHalt{.band_override = book.band_override,
                         .halt_due = book.halt_due,
                         .generation = book.generation,
                         .halt = book.halt});
      for (const typename Book::Step& step : book.steps) {
        put(out, step);
      }
      put(out, book.latest_step);
      // Each ladder's orders in priority order, each queue's as they arrived:
      // put back in this order, they queue as they did.
      for (const Ladder* ladder : {&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}) {
        std::uint32_t count = 0;
        for (Handle handle = ladder->best(pool_); handle != kNone;
             handle = ladder->after(pool_, handle)) {
          ++count;
        }
        put(out, count);
        for (Handle handle = ladder->best(pool_); handle != kNone;
             handle = ladder->after(pool_, handle)) {
          put(out, saved(pool_[handle]));
        }
      }
      for (const Queue* queue : {&book.held_bids, &book.held_asks}) {
        std::uint32_t count = 0;
        for (Handle handle = queue->first(); handle != kNone;
             handle = Queue::after(pool_, handle)) {
          ++count;
        }
        put(out, count);
        for (Handle handle = queue->first(); handle != kNone;
             handle = Queue::after(pool_, handle)) {
          put(out, saved(pool_[handle]));
        }
      }
      for (const Side side : {Side::buy, Side::sell}) {
        put_all(out, book.hidden(side));
        put_all(out, book.middle(side));
      }
    }
  }

  /// Takes the state `save` wrote from the front of `in`, which is advanced
  /// past it. The market must be new and have the instruments, in the order,
  /// of the one that saved. False when `in` is not such a state: the market
  /// is then not to be used.
  [[nodiscard]] bool load(std::span<const std::byte>& in) {
    std::uint32_t version = 0;
    std::uint16_t market_id = 0;
    std::uint32_t books = 0;
    std::uint32_t leftovers = 0;
    SavedDay day;
    if (pool_.live() != 0 || !get(in, version) || version > kSnapshotVersion ||
        version < kOldestSnapshot || !get(in, market_id) || market_id != market_id_ ||
        !get(in, last_order_number_) || !get(in, last_exec_id_) || !get(in, last_trade_id_) ||
        !get(in, day) || day.phase > Phase::closing_call || !get(in, leftovers)) {
      return false;
    }
    leftovers_.clear();
    for (std::uint32_t i = 0; i < leftovers; ++i) {
      if (!get(in, leftovers_.emplace_back())) {
        return false;
      }
    }
    if (!get(in, books) || books != books_.size()) {
      return false;
    }
    window_ = {.phase = day.phase,
               .begin = day.window_begin,
               .end = day.window_end,
               .trading_day = day.trading_day};
    phase_ = day.phase;
    phase_due_ = day.phase_due;
    session_ = day.session;
    generation_ = day.generation;
    started_ = day.started != 0;
    doubled_ = day.doubled != 0;
    if (phase_ == Phase::continuous) {
      plan_bands();
    }
    std::vector<Handle> loaded;
    for (Book& book : books_) {
      std::uint64_t symbol = 0;
      SavedIndicative indicative;
      SavedHalt halt;
      if (!get(in, symbol) || symbol != book.symbol.key || !get(in, book.statistics) ||
          !get(in, indicative) || !get(in, halt) || halt.halt > HaltReason::administrative) {
        return false;
      }
      book.band_override = halt.band_override;
      book.halt_due = halt.halt_due;
      book.generation = halt.generation;
      book.halt = halt.halt;
      book.recent = {};
      for (typename Book::Step& step : book.steps) {
        if (!get(in, step)) {
          return false;
        }
        book.recent.sum += step.sum;
        book.recent.count += step.count;
      }
      if (!get(in, book.latest_step)) {
        return false;
      }
      book.published = {.symbol = book.symbol,
                        .price = indicative.price,
                        .matched_quantity = indicative.matched_quantity,
                        .imbalance_quantity = indicative.imbalance_quantity,
                        .imbalance_side = indicative.imbalance_side,
                        .has_price = indicative.has_price != 0};
      book.has_traded = indicative.has_traded != 0;
      // The four ladders, the two queues of held orders, then of each side the hidden orders and
      // those in the middle, as they were saved.
      const int containers = version == kOldestSnapshot ? 6 : 10;
      for (int container = 0; container < containers; ++container) {
        std::uint32_t count = 0;
        if (!get(in, count)) {
          return false;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
          SavedOrder order_saved;
          const Handle handle = get(in, order_saved) ? pool_.allocate() : kNone;
          if (handle == kNone) {
            return false;
          }
          Order& order = pool_[handle];
          order.order_id = order_saved.order_id;
          order.account_id = order_saved.account_id;
          order.gateway_id = order_saved.gateway_id;
          order.client_order_id = order_saved.client_order_id;
          order.quantity = order_saved.quantity;
          order.leaves = order_saved.leaves;
          order.cumulative_quantity = order_saved.cumulative_quantity;
          order.cumulative_notional = order_saved.cumulative_notional;
          order.limit_price = order_saved.limit_price;
          order.stop_price = order_saved.stop_price;
          order.expire_time = order_saved.expire_time;
          order.side = order_saved.side;
          order.type = order_saved.type;
          order.time_in_force = order_saved.time_in_force;
          order.self_trade_prevention = order_saved.self_trade_prevention;
          order.terms = order_saved.terms;
          order.book = static_cast<std::uint16_t>(&book - books_.data());
          loaded.push_back(handle);
          if (order.leaves < 1 || order.terms > Terms::midpoint ||
              (order.terms == Terms::iceberg && order.stop_price < 1) ||
              dark(order) != (container >= 6)) {
            return false;
          }
          if (container >= 6) {
            order.price = order.limit_price;
            order.terms == Terms::hidden ? book.hidden(order.side).push(pool_, handle)
                                         : book.middle(order.side).push(pool_, handle);
            ++book.unseen;
            continue;
          }
          if (container >= 4) {
            order.held = true;
            (container == 4 ? book.held_bids : book.held_asks).push(pool_, handle);
            continue;
          }
          order.waiting_stop = container >= 2;
          order.price = order.waiting_stop ? order.stop_price : order.limit_price;
          const auto position = book.grid.index(order.price);
          if (!position) {
            return false;
          }
          std::array<Ladder*, 4>{&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}
              .at(static_cast<std::size_t>(container))
              ->push(pool_, handle, *position);
        }
      }
    }
    // An account's orders are linked oldest first, whatever book they are in.
    std::ranges::sort(loaded, {}, [this](Handle handle) { return pool_[handle].order_id; });
    for (const Handle handle : loaded) {
      index(handle);
    }
    for (Book& book : books_) {
      recentre(book);
    }
    return check_invariants();
  }

  /// Whether the books are whole (§ Matching engine): every ladder agrees with its
  /// bitmap and its orders, every open order is found by its ids and through
  /// its account, and no bid meets an offer unless one of them is all-or-none.
  [[nodiscard]] bool check_invariants() const {
    std::size_t open = 0;
    const auto indexed = [this](Handle handle, const Book& book) {
      const Order& order = pool_[handle];
      return order.leaves > 0 && order.leaves + order.cumulative_quantity == order.quantity &&
             &books_[order.book] == &book && by_order_id_.find(order.order_id) == handle &&
             by_client_order_id_.find({order.gateway_id, order.client_order_id}) == handle &&
             in_account_ring(handle);
    };
    for (const Book& book : books_) {
      for (const Ladder* ladder : {&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}) {
        if (!ladder->consistent(pool_)) {
          return false;
        }
        const bool is_stop_ladder = ladder == &book.buy_stops || ladder == &book.sell_stops;
        for (Handle handle = ladder->best(pool_); handle != kNone;
             handle = ladder->after(pool_, handle)) {
          if (pool_[handle].waiting_stop != is_stop_ladder || pool_[handle].held ||
              !indexed(handle, book)) {
            return false;
          }
          ++open;
        }
      }
      for (const Queue* queue : {&book.held_bids, &book.held_asks}) {
        const Side side = queue == &book.held_bids ? Side::buy : Side::sell;
        for (Handle handle = queue->first(); handle != kNone;
             handle = Queue::after(pool_, handle)) {
          if (!pool_[handle].held || pool_[handle].side != side || !indexed(handle, book)) {
            return false;
          }
          ++open;
        }
      }
      std::uint32_t unseen = 0;
      const auto count_dark = [&](const auto& orders, Side side, Terms terms) {
        for (Handle handle = orders.first(); handle != kNone;
             handle = orders.after(pool_, handle)) {
          if (pool_[handle].terms != terms || pool_[handle].side != side || pool_[handle].held ||
              !indexed(handle, book)) {
            return false;
          }
          ++unseen;
        }
        return true;
      };
      for (const Side side : {Side::buy, Side::sell}) {
        if (!count_dark(book.hidden(side), side, Terms::hidden) ||
            !count_dark(book.middle(side), side, Terms::midpoint)) {
          return false;
        }
      }
      if (unseen != book.unseen) {
        return false;
      }
      open += unseen;
      // During a call the book fills up without matching: only continuous trading keeps it apart.
      const Handle bid = first_divisible(book.bids);
      const Handle ask = first_divisible(book.asks);
      if (trading(book) && bid != kNone && ask != kNone && pool_[bid].price >= pool_[ask].price) {
        return false;
      }
      // No bid rests above the upper band and no offer below the lower.
      const Handle best_bid = book.bids.best(pool_);
      const Handle best_ask = book.asks.best(pool_);
      if ((best_bid != kNone && pool_[best_bid].price > book.statistics.upper_band) ||
          (best_ask != kNone && pool_[best_ask].price < book.statistics.lower_band)) {
        return false;
      }
      // In limit state exactly when it trades and a quote is at a band.
      const bool at_a_band =
          trading(book) &&
          ((best_bid != kNone && pool_[best_bid].price == book.statistics.upper_band) ||
           (best_ask != kNone && pool_[best_ask].price == book.statistics.lower_band));
      if (at_a_band != (book.statistics.limit_state != 0)) {
        return false;
      }
    }
    return open == pool_.live();
  }

 private:
  static constexpr std::uint16_t kNoBook = 0xFFFF;
  static constexpr unsigned kOrderIdBits = 48;
  static constexpr std::uint32_t kSnapshotVersion = 5;
  /// Of the releases before orders that do not show.
  static constexpr std::uint32_t kOldestSnapshot = 4;
  /// The widest band an operator can set for a symbol: 50 %, in hundredths of a percent.
  static constexpr std::int64_t kMaxBandPercent = 5'000;

  /// Where the market is in its trading day, as a snapshot holds it.
  struct SavedDay {
    std::int64_t window_begin = 0;
    std::int64_t window_end = 0;
    std::int64_t trading_day = 0;
    std::int64_t phase_due = 0;
    std::uint64_t session = 0;
    std::uint32_t generation = 0;
    Phase phase = Phase::closed;
    std::uint8_t started = 0;
    std::uint8_t doubled = 0;
    std::uint8_t reserved = 0;
  };

  /// A symbol's band setting and its pause or halt.
  struct SavedHalt {
    std::int64_t band_override = 0;
    std::int64_t halt_due = 0;
    std::uint32_t generation = 0;
    HaltReason halt = HaltReason::not_halted;
    std::array<std::uint8_t, 3> reserved{};
  };
  static_assert(std::has_unique_object_representations_v<SavedHalt>);
  static_assert(std::has_unique_object_representations_v<SavedDay>);

  /// A symbol's last published indicative and whether it has traded today.
  struct SavedIndicative {
    Price price = 0;
    Quantity matched_quantity = 0;
    Quantity imbalance_quantity = 0;
    Side imbalance_side = Side::buy;
    std::uint8_t has_price = 0;
    std::uint8_t has_traded = 0;
    std::array<std::uint8_t, 5> reserved{};
  };
  static_assert(std::has_unique_object_representations_v<SavedIndicative>);

  /// An open order as a snapshot holds it: what cannot be worked out again.
  struct SavedOrder {
    std::uint64_t order_id = 0;
    std::uint64_t account_id = 0;
    std::uint64_t gateway_id = 0;
    std::uint64_t client_order_id = 0;
    Quantity quantity = 0;
    Quantity leaves = 0;
    Quantity cumulative_quantity = 0;
    std::int64_t cumulative_notional = 0;
    Price limit_price = 0;
    Price stop_price = 0;
    std::int64_t expire_time = 0;
    Side side = Side::buy;
    OrderType type = OrderType::limit;
    TimeInForce time_in_force = TimeInForce::day;
    SelfTradePrevention self_trade_prevention = SelfTradePrevention::cancel_newest;
    Terms terms = Terms::none;
    std::array<std::uint8_t, 3> reserved{};
  };
  static_assert(std::has_unique_object_representations_v<SavedOrder>);

  [[nodiscard]] static SavedOrder saved(const Order& order) noexcept {
    return {.order_id = order.order_id,
            .account_id = order.account_id,
            .gateway_id = order.gateway_id,
            .client_order_id = order.client_order_id,
            .quantity = order.quantity,
            .leaves = order.leaves,
            .cumulative_quantity = order.cumulative_quantity,
            .cumulative_notional = order.cumulative_notional,
            .limit_price = order.limit_price,
            .stop_price = order.stop_price,
            .expire_time = order.expire_time,
            .side = order.side,
            .type = order.type,
            .time_in_force = order.time_in_force,
            .self_trade_prevention = order.self_trade_prevention,
            .terms = order.terms};
  }

  /// How many orders a list has, and each of them.
  void put_all(std::vector<std::byte>& out, const auto& orders) const {
    std::uint32_t count = 0;
    for (Handle handle = orders.first(); handle != kNone; handle = orders.after(pool_, handle)) {
      ++count;
    }
    put(out, count);
    for (Handle handle = orders.first(); handle != kNone; handle = orders.after(pool_, handle)) {
      put(out, saved(pool_[handle]));
    }
  }

  template <class Value>
  static void put(std::vector<std::byte>& out, const Value& value) {
    static_assert(std::has_unique_object_representations_v<Value>);
    const auto bytes = std::as_bytes(std::span(&value, 1));
    out.insert(out.end(), bytes.begin(), bytes.end());
  }

  template <class Value>
  [[nodiscard]] static bool get(std::span<const std::byte>& in, Value& value) {
    if (in.size() < sizeof(Value)) {
      return false;
    }
    std::memcpy(&value, in.data(), sizeof(Value));
    in = in.subspan(sizeof(Value));
    return true;
  }

  struct Book {
    Book(const Instrument& traded, std::size_t levels)
        : symbol(traded.symbol),
          grid(traded),
          bids(false, levels, base_for(traded, levels)),
          asks(true, levels, base_for(traded, levels)),
          buy_stops(true, levels, base_for(traded, levels)),
          sell_stops(false, levels, base_for(traded, levels)),
          instrument(traded) {
      statistics.symbol = symbol;
      statistics.previous_close = instrument.reference_price;
      statistics.reference_price = instrument.reference_price;
      // Wide, as outside continuous trading; a market sets them again when it starts.
      const Bands bands =
          bands_around(instrument, instrument.reference_price,
                       band_width(instrument.reference_price, instrument.tier, true));
      statistics.lower_band = bands.lower;
      statistics.upper_band = bands.upper;
    }

    /// The trades of one ten-session-second step of the clock: their prices added up, and how many.
    struct Step {
      std::int64_t sum = 0;
      std::int64_t count = 0;
    };
    /// Five session-minutes of steps.
    static constexpr std::size_t kSteps = 30;

    /// The window's first grid position: the reference price in the middle.
    static std::int64_t base_for(const Instrument& instrument, std::size_t levels) {
      const std::int64_t centre =
          TickGrid(instrument)
              .index_at_or_below(std::clamp<Price>(instrument.reference_price, 1, kMaxPrice));
      return std::max<std::int64_t>(0, centre - static_cast<std::int64_t>(levels / 2));
    }

    Symbol symbol;
    TickGrid grid;
    Ladder bids;
    Ladder asks;
    /// Waiting stops, ordered by stop price: buys trigger from the lowest up.
    Ladder buy_stops;
    Ladder sell_stops;
    /// Orders held for a cross, in the order they arrived: market orders taken
    /// during a call, and at-the-open and at-the-close orders.
    Queue held_bids;
    Queue held_asks;
    /// Orders that rest and are not shown: at a price of their own, and in the middle. How many
    /// there are, so that a book without any does not look.
    HiddenList hidden_bids{false};
    HiddenList hidden_asks{true};
    Queue middle_bids;
    Queue middle_asks;
    std::uint32_t unseen = 0;
    [[nodiscard]] HiddenList& hidden(Side side) noexcept {
      return side == Side::buy ? hidden_bids : hidden_asks;
    }
    [[nodiscard]] const HiddenList& hidden(Side side) const noexcept {
      return side == Side::buy ? hidden_bids : hidden_asks;
    }
    [[nodiscard]] Queue& middle(Side side) noexcept {
      return side == Side::buy ? middle_bids : middle_asks;
    }
    [[nodiscard]] const Queue& middle(Side side) const noexcept {
      return side == Side::buy ? middle_bids : middle_asks;
    }
    Statistics statistics;
    /// What was last published as this symbol's indicative, in the current call.
    Indicative published;
    /// An operator's band percentage for the symbol, in hundredths of a percent; 0 for the rule's.
    std::int64_t band_override = 0;
    /// The trades of the last five session-minutes, by step of the clock,
    /// each step in the place its number has in the ring; the step of the
    /// latest trade; and all the steps together, whose mean is what the
    /// reference price follows.
    std::array<Step, kSteps> steps{};
    std::int64_t latest_step = 0;
    Step recent;
    /// Why the symbol is not trading though its market may be, and when a pause is due to end.
    HaltReason halt = HaltReason::not_halted;
    std::int64_t halt_due = 0;
    /// Counts the symbol's limit states, pauses and halts: what its timers are checked against.
    std::uint32_t generation = 0;
    /// Whether it has traded on this trading day.
    bool has_traded = false;
    /// The trades since stops were last looked at, and since the input began.
    bool trades_to_check = false;
    bool traded_this_input = false;
    /// The bands have moved and the book has not been brought inside them yet.
    bool bands_moved = false;
    /// Its statistics have changed since they were last published.
    bool tell = false;
    /// Something has happened that can put it in limit state: an order has
    /// come to rest at a band, the bands have moved, or it trades again.
    bool look_at_bands = true;
    /// What the bands are worked out from; not needed while matching.
    Instrument instrument;
    Price lowest_unchecked = 0;
    Price highest_unchecked = 0;
  };

  enum class Sweep : std::uint8_t {
    /// The order is completely filled.
    filled,
    /// Quantity is left and the order is still there.
    left_over,
    /// Self-trade prevention cancelled the order.
    cancelled,
  };

  // --- inputs ------------------------------------------------------------------

  void new_order(const Input& input) {
    Book* const book = find_book(input.symbol);
    RejectReason reason = book == nullptr ? RejectReason::unknown_symbol : validate(*book, input);
    Handle handle = kNone;
    if (reason == RejectReason::none) {
      handle = pool_.allocate();
      if (handle == kNone) {
        reason = RejectReason::exchange_busy;
      }
    }
    if (reason != RejectReason::none) {
      Report report = answer(input);
      report.exec_type = ExecType::rejected;
      report.order_status = OrderStatus::closed_rejected;
      report.reject_reason = reason;
      report.side = input.side;
      report.type = input.type;
      report.time_in_force = input.time_in_force;
      report.price = input.price;
      report.stop_price = input.terms == Terms::iceberg ? 0 : input.stop_price;
      report.display_quantity = input.terms == Terms::iceberg ? input.stop_price : 0;
      report.terms = input.terms;
      report.quantity = input.quantity;
      emit(report);
      return;
    }

    Order& order = pool_[handle];
    const bool is_stop = input.type == OrderType::stop || input.type == OrderType::stop_limit;
    const bool has_limit = input.type == OrderType::limit || input.type == OrderType::stop_limit;
    order.order_id = (std::uint64_t{market_id_} << kOrderIdBits) | ++last_order_number_;
    order.account_id = input.account_id;
    order.gateway_id = input.gateway_id;
    order.client_order_id = input.client_order_id;
    order.book = static_cast<std::uint16_t>(book - books_.data());
    order.side = input.side;
    order.type = input.type;
    order.time_in_force = input.time_in_force;
    order.terms = input.terms;
    order.self_trade_prevention =
        input.self_trade_prevention == SelfTradePrevention::account_default
            ? SelfTradePrevention::cancel_newest
            : input.self_trade_prevention;
    order.quantity = input.quantity;
    order.leaves = input.quantity;
    order.limit_price = has_limit ? input.price : 0;
    order.stop_price = is_stop || input.terms == Terms::iceberg ? input.stop_price : 0;
    // A good-till-cancel order remembers the trading day it came on instead.
    order.expire_time = input.time_in_force == TimeInForce::good_till_cancel
                            ? static_cast<std::int64_t>(session_)
                            : input.expire_time;
    order.waiting_stop = is_stop;
    index(handle);
    emit(describe(order, ExecType::order_accepted, input.client_order_id, 0));
    place(*book, handle);
    finish(*book);
  }

  void cancel(const Input& input) {
    RejectReason reason = RejectReason::none;
    const Handle handle = find_order(input, reason);
    if (handle == kNone) {
      refuse(input, reason);
      return;
    }
    if (locked_for_the_close(pool_[handle])) {
      refuse(input, RejectReason::too_late_to_cancel);
      return;
    }
    Book& book = books_[pool_[handle].book];
    close(book, handle, input);
    finish(book);
  }

  void replace(const Input& input) {
    RejectReason reason = RejectReason::none;
    const Handle handle = find_order(input, reason);
    if (handle == kNone) {
      refuse(input, reason);
      return;
    }
    Order& order = pool_[handle];
    Book& book = books_[order.book];
    const bool has_limit = order.type == OrderType::limit || order.type == OrderType::stop_limit;
    const Price limit_price = has_limit ? input.price : 0;
    const Price stop_price = order.waiting_stop ? input.stop_price : order.stop_price;
    if (phase_ == Phase::closed) {
      reason = RejectReason::market_closed;
    } else if (locked_for_the_close(order)) {
      reason = RejectReason::too_late_to_cancel;
    } else if (input.quantity < 1 || input.quantity > kMaxQuantity) {
      reason = RejectReason::invalid_quantity;
    } else if ((has_limit && !book.grid.index(limit_price)) ||
               (order.waiting_stop && !book.grid.index(stop_price))) {
      reason = RejectReason::invalid_price_increment;
    } else if (order.held && has_limit &&
               (limit_price < book.statistics.lower_band ||
                limit_price > book.statistics.upper_band)) {
      // An order for a cross is not brought to the band.
      reason = RejectReason::price_outside_bands;
    } else if (const Handle other =
                   by_client_order_id_.find({input.gateway_id, input.client_order_id});
               other != kNone && other != handle) {
      reason = RejectReason::duplicate_client_order_id;
    }
    if (reason != RejectReason::none) {
      refuse(input, reason);
      return;
    }

    if (input.quantity <= order.cumulative_quantity) {
      // Nothing would be left to fill: the remainder is cancelled.
      close(book, handle, input);
      finish(book);
      return;
    }
    const std::uint64_t replaced_client_order_id = order.client_order_id;
    by_client_order_id_.erase(handle);
    order.gateway_id = input.gateway_id;
    order.client_order_id = input.client_order_id;
    by_client_order_id_.insert(handle);

    const Quantity leaves = input.quantity - order.cumulative_quantity;
    const bool keeps_priority = limit_price == order.limit_price &&
                                stop_price == order.stop_price && leaves <= order.leaves;
    if (keeps_priority) {
      const Quantity shown_before = shown(order);
      order.quantity = input.quantity;
      order.leaves = leaves;
      const Quantity less = shown_before - shown(order);
      // An order held for a cross, or that is not shown, is on no ladder: there is no level to
      // tell.
      const Aggregate level = order.held || dark(order)
                                  ? Aggregate{}
                                  : ladder_of(book, order).reduced(pool_, handle, less);
      emit(describe(order, ExecType::replaced, input.client_order_id, replaced_client_order_id));
      if (less != 0 && !order.waiting_stop && !order.held && !dark(order)) {
        emit_level(book, order.side, order.price, level);
      }
    } else {
      // A new price or more quantity: the order goes to the back, as if it arrived now.
      Aggregate level;
      const Price old_price = order.price;
      const bool was_in_the_book = take_out(book, handle, level);
      order.quantity = input.quantity;
      order.leaves = leaves;
      order.limit_price = limit_price;
      order.stop_price = stop_price;
      emit(describe(order, ExecType::replaced, input.client_order_id, replaced_client_order_id));
      if (was_in_the_book) {
        emit_level(book, order.side, old_price, level);
      }
      place(book, handle);
    }
    finish(book);
  }

  void mass_cancel(const Input& input) {
    Book* only = nullptr;
    if (input.scope == MassCancelScope::symbol_orders) {
      only = find_book(input.symbol);
      if (only == nullptr) {
        refuse(input, RejectReason::unknown_symbol);
        return;
      }
    }
    std::uint32_t cancelled = 0;
    // The account's orders from the oldest; the ring's head moves on when it is cancelled.
    Handle handle = by_account_.find(input.account_id);
    bool more = handle != kNone;
    while (more) {
      const Handle next = pool_[handle].account_next;
      more = next != by_account_.find(input.account_id);
      Book& book = books_[pool_[handle].book];
      if ((only == nullptr || only == &book) && !locked_for_the_close(pool_[handle])) {
        close(book, handle, input);
        finish(book);
        ++cancelled;
      }
      handle = next;
    }
    Report done = answer(input);
    done.exec_type = ExecType::mass_cancel_done;
    done.order_status = OrderStatus::closed_canceled;
    done.affected_orders = cancelled;
    emit(done);
  }

  /// The gateway of `input` holds the account now: the account's open orders
  /// become that gateway's. Reports about them go to it from here on, and it
  /// names them by the ids they have. An order whose id the gateway already
  /// uses for another order stays where it was (the ids are the gateways' own
  /// and follow the clock, so this is not expected to happen).
  void take_orders(const Input& input) {
    std::uint32_t taken = 0;
    Handle handle = by_account_.find(input.account_id);
    bool more = handle != kNone;
    while (more) {
      const Handle next = pool_[handle].account_next;
      more = next != by_account_.find(input.account_id);
      Order& order = pool_[handle];
      if (order.gateway_id != input.gateway_id &&
          by_client_order_id_.find({input.gateway_id, order.client_order_id}) == kNone) {
        by_client_order_id_.erase(handle);
        order.gateway_id = input.gateway_id;
        by_client_order_id_.insert(handle);
        ++taken;
      }
      handle = next;
    }
    Report done = answer(input);
    done.exec_type = ExecType::orders_taken;
    done.affected_orders = taken;
    emit(done);
  }

  // --- an order's way through the book ----------------------------------------

  /// An order that may trade now: sweeps the other side, then rests or is
  /// cancelled according to its type and time in force.
  void enter(Book& book, Handle handle) {
    Order& order = pool_[handle];
    order.price = order.limit_price;
    const bool all_or_nothing =
        order.terms == Terms::all_or_none || order.time_in_force == TimeInForce::fill_or_kill;
    if (order.terms == Terms::midpoint) {
      // It trades in the middle or better, and not at all while there is no middle.
      const Price middle = middle_of(book);
      if (middle == 0) {
        rest_or_go(book, handle);
        return;
      }
      order.price =
          order.side == Side::buy ? std::min(order.price, middle) : std::max(order.price, middle);
    }
    Sweep result = Sweep::left_over;
    if (!all_or_nothing || sweep(book, handle, true) == Sweep::filled) {
      result = sweep(book, handle, false);
    }
    if (result == Sweep::filled) {
      unindex(handle);
      pool_.release(handle);
    } else if (result == Sweep::left_over) {
      rest_or_go(book, handle);
    }
  }

  /// What is left of an order that could not trade now rests, or is cancelled when it cannot wait.
  void rest_or_go(Book& book, Handle handle) {
    Order& order = pool_[handle];
    const bool at_market = order.type == OrderType::market || order.type == OrderType::stop;
    if (!at_market && order.time_in_force != TimeInForce::immediate_or_cancel &&
        order.time_in_force != TimeInForce::fill_or_kill) {
      rest(book, handle);
      return;
    }
    emit(describe(order, ExecType::canceled, order.client_order_id, 0));
    unindex(handle);
    pool_.release(handle);
  }

  /// The middle between the best bid and the best offer that are shown; 0 when there is none.
  [[nodiscard]] Price middle_of(const Book& book) const noexcept {
    const Handle bid = book.bids.best(pool_);
    const Handle ask = book.asks.best(pool_);
    if (bid == kNone || ask == kNone || pool_[bid].price >= pool_[ask].price) {
      return 0;
    }
    const Price middle = (pool_[bid].price + pool_[ask].price) / 2;
    return middle < book.statistics.lower_band || middle > book.statistics.upper_band ? 0 : middle;
  }

  /// The orders that are not shown, as a sweep meets them: those in the middle at the price it had
  /// when the sweep began, and the hidden ones at theirs, brought to the band.
  struct Unseen {
    Price middle = 0;
    Handle in_middle = kNone;
    Handle hidden = kNone;
  };
  [[nodiscard]] Unseen unseen_for(const Book& book, Side resting) const noexcept {
    return book.unseen == 0 ? Unseen{}
                            : Unseen{.middle = middle_of(book),
                                     .in_middle = book.middle(resting).first(),
                                     .hidden = book.hidden(resting).first()};
  }
  /// The next of them that comes before a shown order at `lit` (0: there is none), with its price;
  /// `kNone` when the shown one is next.
  [[nodiscard]] Handle next_unseen(const Book& book, Unseen& unseen, Side resting, Price lit,
                                   Price& better_price) const noexcept {
    // In the middle: whose own limit allows it. A limit does not change during a sweep.
    while (unseen.in_middle != kNone &&
           (unseen.middle == 0 ||
            better(resting, unseen.middle, pool_[unseen.in_middle].limit_price))) {
      unseen.in_middle = Queue::after(pool_, unseen.in_middle);
    }
    Price hidden = 0;
    if (unseen.hidden != kNone) {
      const Price limit = pool_[unseen.hidden].limit_price;
      hidden = resting == Side::buy ? std::min(limit, book.statistics.upper_band)
                                    : std::max(limit, book.statistics.lower_band);
      if (hidden < book.statistics.lower_band || hidden > book.statistics.upper_band) {
        unseen.hidden = kNone;
        hidden = 0;
      }
    }
    const bool middle_first =
        unseen.in_middle != kNone && (hidden == 0 || !better(resting, hidden, unseen.middle));
    better_price = middle_first ? unseen.middle : hidden;
    if (better_price == 0 || (lit != 0 && !better(resting, better_price, lit))) {
      return kNone;
    }
    Handle& next = middle_first ? unseen.in_middle : unseen.hidden;
    const Handle found = next;
    next = pool_[found].next;
    return found;
  }

  /// Matches the order against the other side, best price first. With
  /// `rehearsal` nothing changes and nothing is emitted: the answer is what a
  /// real sweep would end with, which is how fill-or-kill and all-or-none
  /// orders learn whether they can fill completely.
  Sweep sweep(Book& book, Handle handle, bool rehearsal) {
    Order& order = pool_[handle];
    Ladder& resting_side = order.side == Side::buy ? book.asks : book.bids;
    const bool at_market = order.type == OrderType::market || order.type == OrderType::stop;
    Quantity remaining = order.leaves;
    // The level being swept, to report once what it holds when the sweep leaves it.
    Price level_price = 0;
    Aggregate level;
    bool level_changed = false;
    const auto leave_level = [&] {
      if (level_changed) {
        emit_level(book, opposite(order.side), level_price, level);
        level_changed = false;
      }
    };

    // Of the orders that show only a part: in a rehearsal, what they have behind it at this price,
    // which comes after everything else that is shown there.
    Quantity behind = 0;
    const Side resting_on = opposite(order.side);
    Unseen unseen = unseen_for(book, resting_on);

    Sweep result = Sweep::left_over;
    Handle lit = resting_side.best(pool_);
    while (remaining > 0) {
      if (behind > 0 && (lit == kNone || pool_[lit].price != level_price)) {
        remaining -= std::min(remaining, std::exchange(behind, 0));
        continue;
      }
      Price price = lit != kNone ? pool_[lit].price : 0;
      Handle resting = lit;
      bool in_sight = true;
      if (book.unseen != 0) [[unlikely]] {
        Price better_price = 0;
        // Taken from where it is only when it is within reach: it is not looked at twice.
        if (const Handle dark_one = next_unseen(book, unseen, resting_on, price, better_price);
            dark_one != kNone) {
          resting = dark_one;
          price = better_price;
          in_sight = false;
        }
      }
      if (resting == kNone) {
        break;
      }
      Order& other = pool_[resting];
      if (!rehearsal) {
        // A filled order leaves the indexes and its account's ring: what that
        // touches is asked for now, and is there when the fill has been reported.
        prefetch_unindex(other);
      }
      if (!at_market && (order.side == Side::buy ? price > order.price : price < order.price)) {
        break;
      }
      // Nothing trades outside the bands: that is as far as any order sweeps.
      if (order.side == Side::buy ? price > book.statistics.upper_band
                                  : price < book.statistics.lower_band) {
        break;
      }
      if (in_sight) {
        if (price != level_price) {
          leave_level();
          level_price = price;
        }
        lit = resting_side.after(pool_, resting);
        if (lit != kNone) {
          pool_.prefetch(lit);
        }
      }
      // Out of the book, with what its level shows now.
      const auto out = [&] {
        if (in_sight) {
          level = resting_side.remove(pool_, resting);
          level_changed = true;
        } else {
          forget(book, resting);
        }
      };
      // It shows fewer than it did, or more: another piece of an iceberg order.
      const auto showed = [&](Quantity before) {
        if (in_sight) {
          level = resting_side.reduced(pool_, resting, before - shown(other));
          level_changed = true;
        }
      };

      if (other.account_id == order.account_id) {
        // Self-trade prevention, by the incoming order's instruction (§ Market rules).
        const SelfTradePrevention mode = order.self_trade_prevention;
        if (mode == SelfTradePrevention::cancel_oldest) {
          if (!rehearsal) {
            out();
            emit(describe(other, ExecType::canceled, other.client_order_id, 0));
            unindex(resting);
            pool_.release(resting);
          }
          continue;
        }
        result = Sweep::cancelled;
        if (rehearsal) {
          return result;
        }
        if (mode == SelfTradePrevention::decrement_and_cancel) {
          const Quantity less = std::min(remaining, other.leaves);
          const Quantity before = shown(other);
          other.leaves -= less;
          other.quantity -= less;
          showed(before);
          if (other.leaves == 0) {
            out();
            emit(describe(other, ExecType::canceled, other.client_order_id, 0));
            unindex(resting);
            pool_.release(resting);
          } else {
            emit(describe(other, ExecType::restated, other.client_order_id, 0));
          }
          remaining -= less;
          order.leaves = remaining;
          order.quantity -= less;
          if (remaining > 0) {
            emit(describe(order, ExecType::restated, order.client_order_id, 0));
            result = Sweep::left_over;
            continue;
          }
        } else if (mode == SelfTradePrevention::cancel_both) {
          out();
          emit(describe(other, ExecType::canceled, other.client_order_id, 0));
          unindex(resting);
          pool_.release(resting);
        }
        leave_level();
        emit(describe(order, ExecType::canceled, order.client_order_id, 0));
        unindex(handle);
        pool_.release(handle);
        return result;
      }

      if (other.terms == Terms::all_or_none && other.leaves > remaining) {
        // It cannot fill entirely: passed over, and it does not block what is behind it.
        continue;
      }

      const Quantity before = shown(other);
      const Quantity quantity = std::min(remaining, before);
      remaining -= quantity;
      if (rehearsal) {
        behind += other.leaves - before;
        continue;
      }
      const std::int64_t notional = price * quantity;
      other.leaves -= quantity;
      other.cumulative_quantity += quantity;
      other.cumulative_notional += notional;
      order.leaves = remaining;
      order.cumulative_quantity += quantity;
      order.cumulative_notional += notional;
      showed(before);
      if (other.leaves == 0) {
        out();
      } else if (quantity == before) {
        // Its next piece, behind everybody at this price.
        resting_side.remove(pool_, resting);
        level = resting_side.push(pool_, resting, book.grid.index_at_or_below(other.price));
        if (lit == kNone || pool_[lit].price != price) {
          lit = resting;
        }
      }

      const std::uint64_t trade_id = ++last_trade_id_;
      Report passive = describe(other, ExecType::trade, other.client_order_id, 0);
      passive.trade_id = trade_id;
      passive.last_price = price;
      passive.last_quantity = quantity;
      passive.fee = fee_of(price, quantity, false);
      emit(passive);
      Report active = describe(order, ExecType::trade, order.client_order_id, 0);
      active.trade_id = trade_id;
      active.last_price = price;
      active.last_quantity = quantity;
      active.fee = fee_of(price, quantity, true);
      active.aggressor = true;
      emit(active);
      sink_->trade(Trade{.symbol = book.symbol,
                         .trade_id = trade_id,
                         .price = price,
                         .quantity = quantity,
                         .aggressor = order.side});
      record_trade(book, price, quantity, notional);
      if (other.leaves == 0) {
        unindex(resting);
        pool_.release(resting);
      }
    }
    if (!rehearsal) {
      leave_level();
    }
    return remaining == 0 ? Sweep::filled : result;
  }

  /// Takes an order that is not shown off its list.
  void forget(Book& book, Handle handle) noexcept {
    const Order& order = pool_[handle];
    order.terms == Terms::hidden ? book.hidden(order.side).remove(pool_, handle)
                                 : book.middle(order.side).remove(pool_, handle);
    --book.unseen;
  }

  /// Puts a stop on its ladder to wait for its price.
  void wait(Book& book, Handle handle) {
    Order& order = pool_[handle];
    order.price = order.stop_price;
    (order.side == Side::buy ? book.buy_stops : book.sell_stops)
        .push(pool_, handle, book.grid.index_at_or_below(order.price));
  }

  /// Ends an order that is on a ladder because `request` says so: reports it
  /// to the gateway that asked, then its level.
  void close(Book& book, Handle handle, const Input& request) {
    Order& order = pool_[handle];
    prefetch_unindex(order);
    Aggregate level;
    const bool was_in_the_book = take_out(book, handle, level);
    Report report =
        describe(order, ExecType::canceled, request.client_order_id, order.client_order_id);
    report.gateway_id = request.gateway_id;
    emit(report);
    if (was_in_the_book) {
      emit_level(book, order.side, order.price, level);
    }
    unindex(handle);
    pool_.release(handle);
  }

  /// Puts an order that has been accepted, re-queued by a replace, or
  /// triggered, where the phase and its own instructions say (§ Market rules).
  void place(Book& book, Handle handle) {
    Order& order = pool_[handle];
    if (order.time_in_force == TimeInForce::at_the_open ||
        order.time_in_force == TimeInForce::at_the_close) {
      hold(book, handle);
      return;
    }
    if (order.waiting_stop) {
      if (!(trading(book) && book.has_traded && stop_reached(order, book.statistics.last))) {
        wait(book, handle);
        return;
      }
      // Reached already: it goes on as the limit or market order it becomes.
      order.waiting_stop = false;
    }
    // A limit beyond the band on its aggressive side is brought to the band.
    const bool has_limit = order.type == OrderType::limit || order.type == OrderType::stop_limit;
    const Price band =
        order.side == Side::buy ? book.statistics.upper_band : book.statistics.lower_band;
    if (has_limit &&
        (order.side == Side::buy ? order.limit_price > band : order.limit_price < band)) {
      order.limit_price = band;
      emit(describe(order, ExecType::restated, order.client_order_id, 0));
    }
    if (trading(book)) {
      enter(book, handle);
      return;
    }
    // Nothing matches now. What cannot wait is cancelled; a market order waits
    // for the cross of the call it came in; a limit order rests.
    const bool at_market = order.type == OrderType::market || order.type == OrderType::stop;
    const bool immediate = order.time_in_force == TimeInForce::immediate_or_cancel ||
                           order.time_in_force == TimeInForce::fill_or_kill;
    if (immediate || (at_market && phase_ == Phase::closed)) {
      emit(describe(order, ExecType::canceled, order.client_order_id, 0));
      unindex(handle);
      pool_.release(handle);
    } else if (at_market) {
      hold(book, handle);
    } else {
      rest(book, handle);
    }
  }

  /// Puts a limit order on its side of the book, behind what is at its price, and tells the level.
  void rest(Book& book, Handle handle) {
    Order& order = pool_[handle];
    order.price = order.limit_price;
    if (dark(order)) {
      order.terms == Terms::hidden ? book.hidden(order.side).push(pool_, handle)
                                   : book.middle(order.side).push(pool_, handle);
      ++book.unseen;
      return;
    }
    const Aggregate level = (order.side == Side::buy ? book.bids : book.asks)
                                .push(pool_, handle, book.grid.index_at_or_below(order.price));
    emit_level(book, order.side, order.price, level);
    book.look_at_bands =
        book.look_at_bands || order.price == (order.side == Side::buy ? book.statistics.upper_band
                                                                      : book.statistics.lower_band);
  }

  /// Keeps an order for a cross.
  void hold(Book& book, Handle handle) {
    Order& order = pool_[handle];
    order.held = true;
    (order.side == Side::buy ? book.held_bids : book.held_asks).push(pool_, handle);
  }

  /// Takes an order out of wherever it waits. True, with what its level holds
  /// now, when that was the book itself and not a stop ladder or the held orders.
  bool take_out(Book& book, Handle handle, Aggregate& level) {
    Order& order = pool_[handle];
    if (order.held) {
      (order.side == Side::buy ? book.held_bids : book.held_asks).remove(pool_, handle);
      order.held = false;
      return false;
    }
    if (dark(order)) {
      forget(book, handle);
      return false;
    }
    level = ladder_of(book, order).remove(pool_, handle);
    return !order.waiting_stop;
  }

  // --- the trading day ----------------------------------------------------------

  enum class Cross : std::uint8_t { opening, closing, reopening };

  /// An order as a cross sees it.
  struct Interest {
    Handle handle = kNone;
    /// The limit; meaningless for a market order.
    Price price = 0;
    Quantity quantity = 0;
    bool at_market = false;
  };

  /// What a cross would do, or did.
  struct CrossPrice {
    bool found = false;
    Price price = 0;
    Quantity matched = 0;
    Quantity buy_quantity = 0;
    Quantity sell_quantity = 0;
  };

  [[nodiscard]] bool calling() const noexcept {
    return phase_ == Phase::pre_open || phase_ == Phase::closing_call;
  }

  /// Whether the symbol's orders match as they come: its market is in
  /// continuous trading and it is neither paused nor halted.
  [[nodiscard]] bool trading(const Book& book) const noexcept {
    return phase_ == Phase::continuous && book.halt == HaltReason::not_halted;
  }

  /// An at-the-close order after the cutoff: it can no longer be cancelled or changed.
  [[nodiscard]] bool locked_for_the_close(const Order& order) const noexcept {
    return order.time_in_force == TimeInForce::at_the_close && past_cutoff();
  }

  [[nodiscard]] bool past_cutoff() const noexcept {
    return phase_ == Phase::closing_call &&
           now_ >= window_.end - (schedule_.closing_cutoff_seconds * kNanosecondsPerSecond);
  }

  void start() {
    started_ = true;
    for (const Leftover& leftover : std::exchange(leftovers_, {})) {
      close_leftover(leftover);
    }
    enter_phase(phase_at(schedule_, now_));
    settle_all();
  }

  /// Tells the owner of an order that was open in a journal that is lost that it is cancelled.
  void close_leftover(const Leftover& order) {
    Report report;
    report.gateway_id = order.gateway_id;
    report.account_id = order.account_id;
    report.client_order_id = order.client_order_id;
    report.order_id = order.order_id;
    report.symbol = order.symbol;
    report.price = order.limit_price;
    report.stop_price = order.stop_price;
    report.quantity = order.quantity;
    report.cumulative_quantity = order.cumulative_quantity;
    report.cumulative_notional = order.cumulative_notional;
    report.side = order.side;
    report.type = order.type;
    report.time_in_force = order.time_in_force;
    report.exec_type = ExecType::canceled;
    report.order_status = OrderStatus::closed_canceled;
    emit(report);
  }

  /// Everything a change of phase or of the bands leaves to do in each book.
  void settle_all() {
    for (Book& book : books_) {
      finish(book);
    }
  }

  /// When the bands of the continuous phase in `window_` narrow, and when they widen again:
  /// 15 session-minutes after its scheduled start and 25 before its end (§ Market rules).
  void plan_bands() noexcept {
    narrow_at_ = window_.begin + wall_time(schedule_, kNarrowAfter);
    widen_at_ = window_.end - wall_time(schedule_, kWidenBefore);
  }

  void timer(std::uint64_t id) {
    const std::uint32_t generation = timer_generation(id);
    switch (timer_kind(id)) {
      case TimerKind::wake:
        break;
      case TimerKind::phase_end:
        if (generation == generation_) {
          end_phases();
        }
        break;
      case TimerKind::bands:
        if (generation == generation_) {
          widen_or_narrow();
          settle_all();
        }
        break;
      case TimerKind::indicative:
        if (generation == generation_ && calling()) {
          for (Book& book : books_) {
            if (book.halt == HaltReason::not_halted) {
              publish_indicative(book);
            }
          }
          arm_indicative();
        }
        break;
      case TimerKind::limit_state:
      case TimerKind::reopen:
      case TimerKind::symbol_indicative:
        if (timer_book(id) < books_.size() && generation == books_[timer_book(id)].generation) {
          symbol_timer(books_[timer_book(id)], timer_kind(id));
        }
        break;
    }
  }

  void symbol_timer(Book& book, TimerKind kind) {
    if (kind == TimerKind::limit_state) {
      // Fifteen session-seconds in limit state: a pause of five session-minutes.
      if (book.statistics.limit_state != 0) {
        pause(book, HaltReason::limit_state_pause, now_ + wall_time(schedule_, kPause));
        finish(book);
      }
    } else if (kind == TimerKind::reopen) {
      if (book.halt == HaltReason::limit_state_pause) {
        reopen(book);
      }
    } else if (book.halt != HaltReason::not_halted && phase_ == Phase::continuous) {
      publish_indicative(book);
      arm_symbol_indicative(book);
    }
  }

  [[nodiscard]] std::uint64_t symbol_timer_id(const Book& book, TimerKind kind) const noexcept {
    return timer_id(kind, static_cast<std::uint16_t>(&book - books_.data()), book.generation);
  }

  /// Stops the symbol's trading: for a pause until `due`, for a halt until an operator resumes it.
  void pause(Book& book, HaltReason reason, std::int64_t due) {
    book.look_at_bands = true;
    book.halt = reason;
    book.halt_due = due;
    ++book.generation;
    if (book.statistics.limit_state != 0) {
      book.statistics.limit_state = 0;
      book.tell = true;
    }
    sink_->halt(HaltUpdate{.symbol = book.symbol, .scheduled_reopen = due, .reason = reason});
    if (reason == HaltReason::limit_state_pause) {
      sink_->timer(TimerRequest{.due = due,
                                .timer_id = symbol_timer_id(book, TimerKind::reopen),
                                .market_id = market_id_});
    }
    if (phase_ == Phase::continuous) {
      book.published = Indicative{.symbol = book.symbol};
      arm_symbol_indicative(book);
    }
  }

  /// Asks for the next second's indicative of a symbol that waits for its
  /// reopening cross, if it waits that long.
  void arm_symbol_indicative(const Book& book) {
    const std::int64_t next = now_ + kNanosecondsPerSecond;
    if (book.halt == HaltReason::administrative || next < book.halt_due) {
      sink_->timer(TimerRequest{.due = next,
                                .timer_id = symbol_timer_id(book, TimerKind::symbol_indicative),
                                .market_id = market_id_});
    }
  }

  /// Ends the symbol's pause or halt. In continuous trading that is its
  /// reopening cross and then trading; otherwise it is in its market's phase again.
  void reopen(Book& book) {
    if (phase_ == Phase::continuous) {
      cross(book, Cross::reopening);
    }
    resume(book);
    finish(book);
  }

  void resume(Book& book) {
    book.look_at_bands = true;
    book.halt = HaltReason::not_halted;
    book.halt_due = 0;
    ++book.generation;
    sink_->halt(HaltUpdate{.symbol = book.symbol});
  }

  /// Makes `window` the market's phase, says so, and asks to be told when it
  /// ends. What that leaves to do in the books is for `settle_all`.
  void enter_phase(const PhaseWindow& window) {
    window_ = window;
    phase_ = window.phase;
    ++generation_;
    phase_due_ = window.end;
    if (phase_ == Phase::pre_open) {
      // The opening cross ends the pre-open a little early, at a moment nobody is told.
      phase_due_ = opening_cross_time(window, market_id_);
    }
    sink_->phase(PhaseUpdate{.symbol = {}, .scheduled_end = window.end, .phase = phase_});
    sink_->timer(TimerRequest{.due = phase_due_,
                              .timer_id = timer_id(TimerKind::phase_end, 0, generation_),
                              .market_id = market_id_});
    if (phase_ == Phase::continuous) {
      plan_bands();
      for (const std::int64_t due : {narrow_at_, widen_at_}) {
        if (narrow_at_ < widen_at_ && due > now_ && due < window_.end) {
          sink_->timer(TimerRequest{.due = due,
                                    .timer_id = timer_id(TimerKind::bands, 0, generation_),
                                    .market_id = market_id_});
        }
      }
    }
    widen_or_narrow();
    for (Book& book : books_) {
      book.look_at_bands = true;
      if (book.halt == HaltReason::limit_state_pause) {
        // Continuous trading has ended under a pause: the symbol goes with its market.
        resume(book);
      } else if (book.halt == HaltReason::administrative && phase_ == Phase::continuous) {
        book.published = Indicative{.symbol = book.symbol};
        arm_symbol_indicative(book);
      }
    }
    if (calling()) {
      // A call starts with nothing indicated for any symbol.
      for (Book& book : books_) {
        book.published = Indicative{.symbol = book.symbol};
      }
      arm_indicative();
    }
  }

  /// Asks for the next second's indicative prices, if the call lasts that long.
  void arm_indicative() {
    const std::int64_t next = now_ + kNanosecondsPerSecond;
    if (next < phase_due_) {
      sink_->timer(TimerRequest{.due = next,
                                .timer_id = timer_id(TimerKind::indicative, 0, generation_),
                                .market_id = market_id_});
    }
  }

  /// Ends the phase whose time has come, and any after it that have ended
  /// too: a timer can be late by as long as the engine was down.
  void end_phases() {
    while (now_ >= phase_due_) {
      const Phase ending = phase_;
      if (ending == Phase::pre_open || ending == Phase::closing_call) {
        for (Book& book : books_) {
          cross(book, ending == Phase::pre_open ? Cross::opening : Cross::closing);
        }
      }
      enter_phase(phase_at(schedule_, window_.end));
      // What the crosses' prints reached, and the day's figures with them.
      settle_all();
      if (ending == Phase::closing_call) {
        end_day();
      }
    }
  }

  // --- an operator's commands -----------------------------------------------------

  void admin(const Input& input) {
    Book* const book = find_book(input.symbol);
    switch (input.admin_action) {
      case AdminAction::halt_symbol:
        if (book != nullptr) {
          halt(*book);
        }
        break;
      case AdminAction::resume_symbol:
        if (book != nullptr && book->halt == HaltReason::administrative) {
          reopen(*book);
        }
        break;
      case AdminAction::halt_market:
        for (Book& each : books_) {
          halt(each);
        }
        break;
      case AdminAction::resume_market:
        for (Book& each : books_) {
          if (each.halt == HaltReason::administrative) {
            reopen(each);
          }
        }
        break;
      case AdminAction::set_band_percent:
        if (book != nullptr && input.quantity >= 0 && input.quantity <= kMaxBandPercent) {
          book->band_override = input.quantity;
          set_bands(*book);
          finish(*book);
        }
        break;
      case AdminAction::cancel_account_orders:
        cancel_account(input.account_id);
        break;
      case AdminAction::end_trading_day:
        end_day_early();
        break;
    }
  }

  void halt(Book& book) {
    if (book.halt != HaltReason::administrative) {
      pause(book, HaltReason::administrative, 0);
      finish(book);
    }
  }

  /// Every open order of the account, oldest first, whatever it is and
  /// whenever: each is reported cancelled to the gateway it came through.
  void cancel_account(std::uint64_t account_id) {
    // The oldest is where the account's orders are found from; cancelled, the next one is.
    for (Handle handle = by_account_.find(account_id); handle != kNone;
         handle = by_account_.find(account_id)) {
      Order& order = pool_[handle];
      Book& book = books_[order.book];
      Aggregate level;
      const bool was_in_the_book = take_out(book, handle, level);
      emit(describe(order, ExecType::canceled, order.client_order_id, 0));
      if (was_in_the_book) {
        emit_level(book, order.side, order.price, level);
      }
      unindex(handle);
      pool_.release(handle);
      finish(book);
    }
  }

  /// The closing crosses now, wherever the day is, and the market is closed
  /// until the pre-open that would have followed.
  void end_day_early() {
    if (phase_ == Phase::closed) {
      return;
    }
    for (Book& book : books_) {
      cross(book, Cross::closing);
    }
    PhaseWindow next = window_;
    while (next.phase != Phase::closed) {
      next = phase_at(schedule_, next.end);
    }
    next.begin = now_;
    enter_phase(next);
    settle_all();
    end_day();
  }

  /// After the closing cross: orders that do not outlive the day expire, and
  /// each symbol's last trade becomes its previous close.
  void end_day() {
    ++session_;
    scratch_handles_.clear();
    for (Book& book : books_) {
      for (const Ladder* ladder : {&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}) {
        for (Handle handle = ladder->best(pool_); handle != kNone;
             handle = ladder->after(pool_, handle)) {
          if (expires(pool_[handle])) {
            scratch_handles_.push_back(handle);
          }
        }
      }
      for (const Queue* queue : {&book.held_bids, &book.held_asks}) {
        for (Handle handle = queue->first(); handle != kNone;
             handle = Queue::after(pool_, handle)) {
          if (expires(pool_[handle])) {
            scratch_handles_.push_back(handle);
          }
        }
      }
      for (const Side side : {Side::buy, Side::sell}) {
        const auto collect = [&](const auto& orders) {
          for (Handle handle = orders.first(); handle != kNone;
               handle = orders.after(pool_, handle)) {
            if (expires(pool_[handle])) {
              scratch_handles_.push_back(handle);
            }
          }
        };
        collect(book.hidden(side));
        collect(book.middle(side));
      }
      if (book.has_traded) {
        book.statistics.previous_close = book.statistics.last;
      }
      book.statistics.open = book.statistics.high = book.statistics.low = 0;
      book.statistics.last = 0;
      book.statistics.volume = 0;
      book.statistics.notional = 0;
      book.has_traded = false;
      // The new day's bands are around the previous close.
      book.statistics.reference_price = book.statistics.previous_close;
      book.steps = {};
      book.recent = {};
      set_bands(book);
      book.tell = true;
    }
    // Oldest first.
    std::ranges::sort(scratch_handles_, {},
                      [this](Handle handle) { return pool_[handle].order_id; });
    for (const Handle handle : scratch_handles_) {
      Order& order = pool_[handle];
      Book& book = books_[order.book];
      Aggregate level;
      const bool was_in_the_book = take_out(book, handle, level);
      emit(describe(order, ExecType::expired, order.client_order_id, 0));
      if (was_in_the_book) {
        emit_level(book, order.side, order.price, level);
      }
      unindex(handle);
      pool_.release(handle);
    }
    for (Book& book : books_) {
      recentre(book);
    }
    // The books inside their new bands, and each symbol's figures as the new day begins with them.
    settle_all();
  }

  /// Keeps the ladders' windows around where the symbol trades: when its
  /// reference price is more than a quarter of the window from the window's
  /// middle, the window is put around it and every order back in its place.
  /// Nothing a market puts out depends on where the window is.
  void recentre(Book& book) {
    const std::int64_t centre = book.grid.index_at_or_below(
        std::clamp<Price>(book.statistics.reference_price, 1, kMaxPrice));
    const auto window = static_cast<std::int64_t>(book.bids.window());
    const std::int64_t middle = book.bids.base() + (window / 2);
    if (std::max(centre, middle) - std::min(centre, middle) <= window / 4) {
      return;
    }
    const std::int64_t base = std::max<std::int64_t>(0, centre - (window / 2));
    for (Ladder* const ladder : {&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}) {
      // Out from the best on and in again in the same order: each price's queue is as it was.
      scratch_handles_.clear();
      for (Handle handle = ladder->best(pool_); handle != kNone; handle = ladder->best(pool_)) {
        ladder->remove(pool_, handle);
        scratch_handles_.push_back(handle);
      }
      ladder->rebase(base);
      for (const Handle handle : scratch_handles_) {
        ladder->push(pool_, handle, book.grid.index_at_or_below(pool_[handle].price));
      }
    }
  }

  /// Whether an order ends with the trading day that has just closed.
  [[nodiscard]] bool expires(const Order& order) const noexcept {
    switch (order.time_in_force) {
      case TimeInForce::good_till_cancel:
        return session_ - static_cast<std::uint64_t>(order.expire_time) >= max_gtc_days_;
      case TimeInForce::good_till_date:
        return order.expire_time <= now_;
      case TimeInForce::day:
      case TimeInForce::at_the_open:
      case TimeInForce::immediate_or_cancel:
      case TimeInForce::fill_or_kill:
      case TimeInForce::at_the_close:
        return true;
    }
    return true;
  }

  /// Whether a held order takes part in this kind of cross.
  [[nodiscard]] static bool takes_part(const Order& order, Cross kind) noexcept {
    if (order.time_in_force == TimeInForce::at_the_open) {
      return kind == Cross::opening;
    }
    if (order.time_in_force == TimeInForce::at_the_close) {
      return kind == Cross::closing;
    }
    return true;  // a market order taken during the call
  }

  /// One side's interest in a cross, in the order it is filled: market orders
  /// first, as they arrived; then by price, the best first; at one price the
  /// held orders (at-the-open, at-the-close) before the book's, each as they
  /// arrived. All-or-none orders take no part.
  void gather(Book& book, Side side, Cross kind, std::vector<Interest>& interest) {
    interest.clear();
    held_limits_.clear();
    // A limit beyond the band stands for the band: it keeps its place, and nothing trades outside.
    const auto within = [&book, side](Price price) {
      return side == Side::buy ? std::min(price, book.statistics.upper_band)
                               : std::max(price, book.statistics.lower_band);
    };
    const Queue& queue = side == Side::buy ? book.held_bids : book.held_asks;
    for (Handle handle = queue.first(); handle != kNone; handle = Queue::after(pool_, handle)) {
      const Order& order = pool_[handle];
      if (!takes_part(order, kind) || order.terms == Terms::all_or_none) {
        continue;
      }
      if (order.type == OrderType::market) {
        interest.push_back({handle, 0, order.leaves, true});
        continue;
      }
      // Kept sorted, best price first, the earlier first at one price.
      auto place = held_limits_.end();
      while (place != held_limits_.begin() &&
             better(side, order.limit_price, pool_[*(place - 1)].limit_price)) {
        --place;
      }
      held_limits_.insert(place, handle);
    }
    auto held = held_limits_.begin();
    // At one price what is not shown comes last.
    Handle hidden = book.hidden(side).first();
    const auto hidden_before = [&](Price price) {
      for (; hidden != kNone && better(side, pool_[hidden].price, price);
           hidden = pool_[hidden].next) {
        for (; held != held_limits_.end() &&
               !better(side, pool_[hidden].price, pool_[*held].limit_price);
             ++held) {
          interest.push_back({*held, within(pool_[*held].limit_price), pool_[*held].leaves, false});
        }
        interest.push_back({hidden, within(pool_[hidden].price), pool_[hidden].leaves, false});
      }
    };
    const Ladder& ladder = side == Side::buy ? book.bids : book.asks;
    for (Handle handle = ladder.best(pool_); handle != kNone;
         handle = ladder.after(pool_, handle)) {
      const Order& order = pool_[handle];
      if (order.terms == Terms::all_or_none) {
        continue;
      }
      hidden_before(order.price);
      for (; held != held_limits_.end() && !better(side, order.price, pool_[*held].limit_price);
           ++held) {
        interest.push_back({*held, within(pool_[*held].limit_price), pool_[*held].leaves, false});
      }
      interest.push_back({handle, within(order.price), order.leaves, false});
    }
    hidden_before(side == Side::buy ? 0 : kMaxPrice + 1);
    for (; held != held_limits_.end(); ++held) {
      interest.push_back({*held, within(pool_[*held].limit_price), pool_[*held].leaves, false});
    }
  }

  /// Whether price `a` is better than `b` for an order on `side`.
  [[nodiscard]] static bool better(Side side, Price a, Price b) noexcept {
    return side == Side::buy ? a > b : a < b;
  }

  /// The price of a cross (§ Market rules): the one at which the most trades; among
  /// those, the one that leaves the least unmatched; among those, the one
  /// closest to `reference`; among those, the higher.
  [[nodiscard]] CrossPrice cross_price(const Book& book, Price reference) const noexcept {
    CrossPrice best;
    Quantity market_buys = 0;
    Quantity limit_buys = 0;
    std::size_t first_limit_buy = 0;
    for (const Interest& buy : buy_interest_) {
      (buy.at_market ? market_buys : limit_buys) += buy.quantity;
      first_limit_buy += buy.at_market ? 1 : 0;
    }
    Quantity sells_at_or_below = 0;
    std::size_t sell = 0;
    for (; sell < sell_interest_.size() && sell_interest_[sell].at_market; ++sell) {
      sells_at_or_below += sell_interest_[sell].quantity;
    }
    // Every limit price of either side is a candidate, taken from the lowest up.
    // Buys are sorted from the highest price: `buy` walks them from the back.
    std::size_t buy = buy_interest_.size();
    Quantity buys_below = 0;
    while (sell < sell_interest_.size() || buy > first_limit_buy) {
      Price price = 0;
      if (buy > first_limit_buy && (sell == sell_interest_.size() ||
                                    buy_interest_[buy - 1].price <= sell_interest_[sell].price)) {
        price = buy_interest_[buy - 1].price;
      } else {
        price = sell_interest_[sell].price;
      }
      for (; sell < sell_interest_.size() && sell_interest_[sell].price <= price; ++sell) {
        sells_at_or_below += sell_interest_[sell].quantity;
      }
      const Quantity buys = market_buys + limit_buys - buys_below;
      const Quantity matched = std::min(buys, sells_at_or_below);
      const Quantity unmatched =
          buys > sells_at_or_below ? buys - sells_at_or_below : sells_at_or_below - buys;
      const Quantity best_unmatched = best.buy_quantity > best.sell_quantity
                                          ? best.buy_quantity - best.sell_quantity
                                          : best.sell_quantity - best.buy_quantity;
      const auto distance = [reference](Price from) {
        return from > reference ? from - reference : reference - from;
      };
      // Prices come in rising order, so at a tie on everything the later one is the higher.
      // A cross is inside the bands like any trade: a price outside them is no candidate.
      const bool inside =
          price >= book.statistics.lower_band && price <= book.statistics.upper_band;
      if (inside && matched > 0 &&
          (matched > best.matched ||
           (matched == best.matched &&
            (unmatched < best_unmatched ||
             (unmatched == best_unmatched && distance(price) <= distance(best.price)))))) {
        best = {.found = true,
                .price = price,
                .matched = matched,
                .buy_quantity = buys,
                .sell_quantity = sells_at_or_below};
      }
      // The buys at this price do not want a higher one.
      for (; buy > first_limit_buy && buy_interest_[buy - 1].price <= price; --buy) {
        buys_below += buy_interest_[buy - 1].quantity;
      }
    }
    return best;
  }

  /// The price the last trade or the previous close gives a cross to lean on.
  [[nodiscard]] static Price reference_for(const Book& book, Cross kind) noexcept {
    return kind != Cross::opening && book.has_traded ? book.statistics.last
                                                     : book.statistics.previous_close;
  }

  /// Publishes what the symbol's cross would do now, if that has changed.
  void publish_indicative(Book& book) {
    const Cross kind = phase_ == Phase::continuous ? Cross::reopening
                       : phase_ == Phase::pre_open ? Cross::opening
                                                   : Cross::closing;
    gather(book, Side::buy, kind, buy_interest_);
    gather(book, Side::sell, kind, sell_interest_);
    const CrossPrice found = cross_price(book, reference_for(book, kind));
    Indicative indicative{.symbol = book.symbol};
    if (found.found) {
      indicative.has_price = true;
      indicative.price = found.price;
      indicative.matched_quantity = found.matched;
      indicative.imbalance_side =
          found.buy_quantity >= found.sell_quantity ? Side::buy : Side::sell;
      indicative.imbalance_quantity = found.buy_quantity >= found.sell_quantity
                                          ? found.buy_quantity - found.sell_quantity
                                          : found.sell_quantity - found.buy_quantity;
    }
    if (book.published != indicative) {
      book.published = indicative;
      sink_->indicative(indicative);
    }
  }

  /// A single-price cross of one symbol (§ Market rules): everything that can trade
  /// at the cross price does, at that price, in the order `gather` gives.
  /// Then the held orders that were only for this cross are cancelled. A
  /// symbol under an administrative halt has no opening or closing cross:
  /// the orders that were only for it are cancelled all the same.
  void cross(Book& book, Cross kind) {
    gather(book, Side::buy, kind, buy_interest_);
    gather(book, Side::sell, kind, sell_interest_);
    const bool runs = kind == Cross::reopening || book.halt != HaltReason::administrative;
    const CrossPrice found = runs ? cross_price(book, reference_for(book, kind)) : CrossPrice{};
    const TradeCondition condition = kind == Cross::opening   ? TradeCondition::opening_cross
                                     : kind == Cross::closing ? TradeCondition::closing_cross
                                                              : TradeCondition::reopening_cross;
    changed_bids_.clear();
    changed_asks_.clear();
    std::size_t buy = 0;
    std::size_t sell = 0;
    Quantity left = found.found ? found.matched : 0;
    while (left > 0) {
      Interest& buyer = buy_interest_[buy];
      Interest& seller = sell_interest_[sell];
      const Quantity quantity = std::min({buyer.quantity, seller.quantity, left});
      const std::uint64_t trade_id = ++last_trade_id_;
      fill_in_cross(book, buyer, quantity, found.price, trade_id, condition, changed_bids_);
      fill_in_cross(book, seller, quantity, found.price, trade_id, condition, changed_asks_);
      sink_->trade(Trade{.symbol = book.symbol,
                         .trade_id = trade_id,
                         .price = found.price,
                         .quantity = quantity,
                         .aggressor = Side::buy,
                         .condition = condition});
      record_trade(book, found.price, quantity, found.price * quantity);
      left -= quantity;
      buy += buyer.quantity == 0 ? 1 : 0;
      sell += seller.quantity == 0 ? 1 : 0;
    }
    // The book's levels the cross took from: bids from the highest, then offers from the lowest.
    for (const LevelUpdate& level : changed_bids_) {
      sink_->level(level);
    }
    for (const LevelUpdate& level : changed_asks_) {
      sink_->level(level);
    }
    // What was only for this cross and is still there has missed it.
    scratch_handles_.clear();
    for (const Queue* queue : {&book.held_bids, &book.held_asks}) {
      for (Handle handle = queue->first(); handle != kNone; handle = Queue::after(pool_, handle)) {
        if (takes_part(pool_[handle], kind)) {
          scratch_handles_.push_back(handle);
        }
      }
    }
    std::ranges::sort(scratch_handles_, {},
                      [this](Handle handle) { return pool_[handle].order_id; });
    for (const Handle handle : scratch_handles_) {
      Order& order = pool_[handle];
      Aggregate level;
      take_out(book, handle, level);
      emit(describe(order, ExecType::canceled, order.client_order_id, 0));
      unindex(handle);
      pool_.release(handle);
    }
  }

  /// One side of one trade of a cross: the order's report, and its level if it was in the book.
  void fill_in_cross(Book& book, Interest& interest, Quantity quantity, Price price,
                     std::uint64_t trade_id, TradeCondition condition,
                     std::vector<LevelUpdate>& changed) {
    const Handle handle = interest.handle;
    Order& order = pool_[handle];
    interest.quantity -= quantity;
    const Quantity before = shown(order);
    order.leaves -= quantity;
    order.cumulative_quantity += quantity;
    order.cumulative_notional += price * quantity;
    if (!order.held && !dark(order)) {
      Ladder& ladder = order.side == Side::buy ? book.bids : book.asks;
      Aggregate level = ladder.reduced(pool_, handle, before - shown(order));
      if (order.leaves == 0) {
        level = ladder.remove(pool_, handle);
      }
      // Orders at one price follow each other: the level's last state is what is told.
      if (!changed.empty() && changed.back().price == order.price) {
        changed.back().quantity = level.quantity;
        changed.back().order_count = level.count;
      } else {
        changed.push_back({.symbol = book.symbol,
                           .price = order.price,
                           .quantity = level.quantity,
                           .order_count = level.count,
                           .side = order.side});
      }
    } else if (order.leaves == 0) {
      Aggregate none;
      take_out(book, handle, none);
    }
    Report report = describe(order, ExecType::trade, order.client_order_id, 0);
    report.trade_id = trade_id;
    report.last_price = price;
    report.last_quantity = quantity;
    report.condition = condition;
    emit(report);
    if (order.leaves == 0) {
      unindex(handle);
      pool_.release(handle);
    }
  }

  /// After the input's own work: the stops its trades reached enter, in price
  /// then time order, buys first; their trades may reach more. Then the
  /// statistics, if anything traded.
  void finish(Book& book) {
    while (book.trades_to_check) {
      book.trades_to_check = false;
      const Price highest = book.highest_unchecked;
      const Price lowest = book.lowest_unchecked;
      Handle first = kNone;
      Handle last = kNone;
      const auto collect = [&](Ladder& stops, bool buys) {
        for (Handle handle = stops.best(pool_);
             handle != kNone &&
             (buys ? pool_[handle].price <= highest : pool_[handle].price >= lowest);
             handle = stops.best(pool_)) {
          stops.remove(pool_, handle);
          pool_[handle].next = kNone;
          if (last != kNone) {
            pool_[last].next = handle;
          } else {
            first = handle;
          }
          last = handle;
        }
      };
      collect(book.buy_stops, true);
      collect(book.sell_stops, false);
      while (first != kNone) {
        const Handle handle = first;
        first = pool_[handle].next;
        pool_[handle].waiting_stop = false;
        place(book, handle);
      }
    }
    if (book.traded_this_input) {
      book.traded_this_input = false;
      book.tell = true;
      follow(book);
    }
    if (book.bands_moved) {
      book.bands_moved = false;
      book.tell = true;
      book.look_at_bands = true;
      conform(book);
    }
    // No bid is above the upper band and no offer below the lower, so the
    // symbol is in limit state exactly when an order rests at one of them.
    if (book.look_at_bands || book.statistics.limit_state != 0) {
      book.look_at_bands = false;
      watch(book);
    }
    if (book.tell) {
      book.tell = false;
      sink_->statistics(book.statistics);
    }
  }

  /// Brings the book inside bands that have moved: the bids above the upper
  /// band and the offers below the lower one go to the band, behind what is
  /// there, the best first. Their old levels are told, then each order is
  /// reported restated, then the band's level.
  void conform(Book& book) {
    for (const Side side : {Side::buy, Side::sell}) {
      Ladder& ladder = side == Side::buy ? book.bids : book.asks;
      const Price band =
          side == Side::buy ? book.statistics.upper_band : book.statistics.lower_band;
      scratch_handles_.clear();
      for (Handle handle = ladder.best(pool_);
           handle != kNone && better(side, pool_[handle].price, band);
           handle = ladder.best(pool_)) {
        const Price price = pool_[handle].price;
        const Aggregate level = ladder.remove(pool_, handle);
        scratch_handles_.push_back(handle);
        if (level.count == 0) {
          emit_level(book, side, price, level);
        }
      }
      Aggregate level;
      for (const Handle handle : scratch_handles_) {
        Order& order = pool_[handle];
        order.limit_price = band;
        order.price = band;
        level = ladder.push(pool_, handle, book.grid.index_at_or_below(band));
        emit(describe(order, ExecType::restated, order.client_order_id, 0));
      }
      if (!scratch_handles_.empty()) {
        emit_level(book, side, band, level);
      }
    }
  }

  /// Limit state (§ Market rules): the best offer is at the lower band or the best
  /// bid at the upper one, in a symbol that is trading. Entering it starts
  /// the fifteen session-seconds after which the symbol pauses.
  void watch(Book& book) {
    bool at_a_band = false;
    if (trading(book)) {
      const Handle bid = book.bids.best(pool_);
      const Handle ask = book.asks.best(pool_);
      at_a_band = (bid != kNone && pool_[bid].price == book.statistics.upper_band) ||
                  (ask != kNone && pool_[ask].price == book.statistics.lower_band);
    }
    if (at_a_band == (book.statistics.limit_state != 0)) {
      return;
    }
    book.statistics.limit_state = at_a_band ? 1 : 0;
    book.tell = true;
    if (at_a_band) {
      ++book.generation;
      sink_->timer(TimerRequest{.due = now_ + wall_time(schedule_, kLimitState),
                                .timer_id = symbol_timer_id(book, TimerKind::limit_state),
                                .market_id = market_id_});
    }
  }

  // --- helpers -----------------------------------------------------------------

  [[nodiscard]] Book* find_book(Symbol symbol) noexcept {
    for (std::size_t slot = mix(symbol.key) & (symbol_slots_.size() - 1);;
         slot = (slot + 1) & (symbol_slots_.size() - 1)) {
      const std::uint16_t book = symbol_slots_[slot];
      if (book == kNoBook) {
        return nullptr;
      }
      if (books_[book].symbol == symbol) {
        return &books_[book];
      }
    }
  }

  [[nodiscard]] RejectReason validate(const Book& book, const Input& input) const noexcept {
    if (phase_ == Phase::closed) {
      return RejectReason::market_closed;
    }
    if (input.quantity < 1 || input.quantity > kMaxQuantity) {
      return RejectReason::invalid_quantity;
    }
    const bool is_stop = input.type == OrderType::stop || input.type == OrderType::stop_limit;
    const bool has_limit = input.type == OrderType::limit || input.type == OrderType::stop_limit;
    if ((has_limit && !book.grid.index(input.price)) ||
        (is_stop && !book.grid.index(input.stop_price))) {
      return RejectReason::invalid_price_increment;
    }
    // What is not shown rests in the book: a limit order, and not for a cross. An order in the
    // middle may also trade there at once or not at all.
    if (input.terms >= Terms::iceberg) {
      const bool rests = input.time_in_force == TimeInForce::day ||
                         input.time_in_force == TimeInForce::good_till_cancel ||
                         input.time_in_force == TimeInForce::good_till_date;
      const bool at_once =
          input.terms == Terms::midpoint && input.time_in_force == TimeInForce::immediate_or_cancel;
      if (input.type != OrderType::limit || (!rests && !at_once)) {
        return RejectReason::tif_not_valid_in_phase;
      }
      if (input.terms == Terms::iceberg &&
          (input.stop_price < 1 || input.stop_price >= input.quantity)) {
        return RejectReason::invalid_quantity;
      }
    }
    // An at-the-open order is for the cross that ends a pre-open, and an
    // at-the-close order is taken until the cutoff before the closing cross.
    // Neither can be a stop.
    const bool at_the_open = input.time_in_force == TimeInForce::at_the_open;
    const bool at_the_close = input.time_in_force == TimeInForce::at_the_close;
    if (((at_the_open || at_the_close) && is_stop) || (at_the_open && phase_ != Phase::pre_open) ||
        (at_the_close && past_cutoff())) {
      return RejectReason::tif_not_valid_in_phase;
    }
    // A paused or halted symbol takes orders for its reopening, not ones that cannot wait for it.
    if (book.halt != HaltReason::not_halted &&
        (input.time_in_force == TimeInForce::immediate_or_cancel ||
         input.time_in_force == TimeInForce::fill_or_kill)) {
      return RejectReason::symbol_halted;
    }
    // An order for a cross is not brought to the band: its price is inside, or it is refused.
    if ((at_the_open || at_the_close) && has_limit &&
        (input.price < book.statistics.lower_band || input.price > book.statistics.upper_band)) {
      return RejectReason::price_outside_bands;
    }
    if (by_client_order_id_.find({input.gateway_id, input.client_order_id}) != kNone) {
      return RejectReason::duplicate_client_order_id;
    }
    return RejectReason::none;
  }

  /// The open order a cancel or replace names, or `kNone` and why not.
  [[nodiscard]] Handle find_order(const Input& input, RejectReason& reason) const noexcept {
    Handle handle = kNone;
    reason = RejectReason::unknown_order;
    if (input.order_id != 0) {
      handle = by_order_id_.find(input.order_id);
      const std::uint64_t number = input.order_id & ((std::uint64_t{1} << kOrderIdBits) - 1);
      if (handle == kNone && (input.order_id >> kOrderIdBits) == market_id_ && number >= 1 &&
          number <= last_order_number_) {
        // The id was given out, so the order existed and is closed.
        reason = RejectReason::too_late_to_cancel;
      }
    } else {
      handle = by_client_order_id_.find({input.gateway_id, input.original_client_order_id});
    }
    if (handle != kNone && (pool_[handle].account_id != input.account_id ||
                            books_[pool_[handle].book].symbol != input.symbol)) {
      handle = kNone;
    }
    if (handle != kNone) {
      reason = RejectReason::none;
    }
    return handle;
  }

  [[nodiscard]] static bool stop_reached(const Order& order, Price last) noexcept {
    return order.side == Side::buy ? last >= order.stop_price : last <= order.stop_price;
  }

  [[nodiscard]] static Ladder& ladder_of(Book& book, const Order& order) noexcept {
    if (order.waiting_stop) {
      return order.side == Side::buy ? book.buy_stops : book.sell_stops;
    }
    return order.side == Side::buy ? book.bids : book.asks;
  }

  void record_trade(Book& book, Price price, Quantity quantity, std::int64_t notional) noexcept {
    // Into its step of the clock, for the reference price. The steps that
    // have passed since the last trade take the places of the oldest, which
    // are out of the five minutes now.
    if (step_of_ != now_) {
      // One division for all the trades of an input.
      step_of_ = now_;
      step_number_ = now_ / step_;
    }
    const std::int64_t number = step_number_;
    if (number != book.latest_step) {
      const std::int64_t passed = number - book.latest_step;
      const auto places = static_cast<std::int64_t>(Book::kSteps);
      for (std::int64_t k = 1; k <= (passed < 0 || passed > places ? places : passed); ++k) {
        typename Book::Step& old =
            book.steps.at(static_cast<std::size_t>((book.latest_step + k) % places));
        book.recent.sum -= old.sum;
        book.recent.count -= old.count;
        old = {};
      }
      book.latest_step = number;
    }
    typename Book::Step& step = book.steps.at(static_cast<std::size_t>(number) % Book::kSteps);
    step.sum += price;
    ++step.count;
    book.recent.sum += price;
    ++book.recent.count;
    Statistics& statistics = book.statistics;
    if (!book.has_traded) {
      book.has_traded = true;
      statistics.open = statistics.high = statistics.low = price;
    }
    statistics.high = std::max(statistics.high, price);
    statistics.low = std::min(statistics.low, price);
    statistics.last = price;
    statistics.volume += quantity;
    statistics.notional += notional;
    if (!book.trades_to_check) {
      book.trades_to_check = true;
      book.lowest_unchecked = book.highest_unchecked = price;
    }
    book.lowest_unchecked = std::min(book.lowest_unchecked, price);
    book.highest_unchecked = std::max(book.highest_unchecked, price);
    book.traded_this_input = true;
  }

  /// The reference price follows the trades (§ Market rules): after an input that
  /// traded, it becomes the mean price of the trades of the last five
  /// session-minutes if that mean is one percent or more away from it. The
  /// bands move with it.
  void follow(Book& book) noexcept {
    if (book.recent.count == 0) {
      return;
    }
    const Price mean = book.recent.sum / book.recent.count;
    const Price reference = book.statistics.reference_price;
    const Price away = mean > reference ? mean - reference : reference - mean;
    if (away * 100 >= reference) {
      book.statistics.reference_price = mean;
      set_bands(book);
    }
  }

  /// Puts the symbol's bands where its reference price and the time of day say.
  void set_bands(Book& book) noexcept {
    const Price reference = book.statistics.reference_price;
    const Bands bands =
        bands_around(book.instrument, reference,
                     band_width(reference, book.instrument.tier, doubled_, book.band_override));
    if (bands.lower != book.statistics.lower_band || bands.upper != book.statistics.upper_band) {
      book.statistics.lower_band = bands.lower;
      book.statistics.upper_band = bands.upper;
      book.bands_moved = true;
    }
  }

  /// The bands are twice as wide except in the middle of continuous trading.
  void widen_or_narrow() noexcept {
    doubled_ = phase_ != Phase::continuous || now_ < narrow_at_ || now_ >= widen_at_;
    for (Book& book : books_) {
      set_bands(book);
    }
  }

  void index(Handle handle) noexcept {
    by_order_id_.insert(handle);
    by_client_order_id_.insert(handle);
    Order& order = pool_[handle];
    const Handle oldest = by_account_.find(order.account_id);
    if (oldest == kNone) {
      order.account_next = order.account_prev = handle;
      by_account_.insert(handle);
    } else {
      const Handle newest = pool_[oldest].account_prev;
      order.account_prev = newest;
      order.account_next = oldest;
      pool_[newest].account_next = handle;
      pool_[oldest].account_prev = handle;
    }
  }

  /// Asks for the memory `unindex` will touch for this order.
  void prefetch_unindex(const Order& order) const noexcept {
    by_order_id_.prefetch(order.order_id);
    by_client_order_id_.prefetch({order.gateway_id, order.client_order_id});
    pool_.prefetch(order.account_prev);
    pool_.prefetch(order.account_next);
  }

  void unindex(Handle handle) noexcept {
    by_order_id_.erase(handle);
    by_client_order_id_.erase(handle);
    const Order& order = pool_[handle];
    if (order.account_next == handle) {
      by_account_.erase(handle);
      return;
    }
    if (by_account_.find(order.account_id) == handle) {
      by_account_.replace(handle, order.account_next);
    }
    pool_[order.account_prev].account_next = order.account_next;
    pool_[order.account_next].account_prev = order.account_prev;
  }

  [[nodiscard]] bool in_account_ring(Handle handle) const noexcept {
    const Handle oldest = by_account_.find(pool_[handle].account_id);
    Handle member = oldest;
    for (std::uint32_t steps = 0; member != kNone && steps <= pool_.live(); ++steps) {
      if (member == handle) {
        return true;
      }
      member = pool_[member].account_next;
      if (member == oldest) {
        break;
      }
    }
    return false;
  }

  /// The best order of a side that is not all-or-none.
  [[nodiscard]] Handle first_divisible(const Ladder& ladder) const noexcept {
    Handle handle = ladder.best(pool_);
    while (handle != kNone && pool_[handle].terms == Terms::all_or_none) {
      handle = ladder.after(pool_, handle);
    }
    return handle;
  }

  /// A report that answers `input` about no particular order.
  [[nodiscard]] Report answer(const Input& input) const noexcept {
    Report report;
    report.gateway_id = input.gateway_id;
    report.account_id = input.account_id;
    report.client_order_id = input.client_order_id;
    report.original_client_order_id = input.original_client_order_id;
    report.order_id = input.order_id;
    report.symbol = input.symbol;
    return report;
  }

  /// A report of an order as it is now.
  [[nodiscard]] Report describe(const Order& order, ExecType exec_type, std::uint64_t request_id,
                                std::uint64_t original_client_order_id) const noexcept {
    Report report;
    report.gateway_id = order.gateway_id;
    report.account_id = order.account_id;
    report.client_order_id = request_id;
    report.original_client_order_id = original_client_order_id;
    report.order_id = order.order_id;
    report.symbol = books_[order.book].symbol;
    report.price = order.limit_price;
    report.stop_price = order.terms == Terms::iceberg ? 0 : order.stop_price;
    report.display_quantity = order.terms == Terms::iceberg ? order.stop_price : 0;
    report.terms = order.terms;
    report.quantity = order.quantity;
    report.cumulative_quantity = order.cumulative_quantity;
    report.cumulative_notional = order.cumulative_notional;
    report.side = order.side;
    report.type = order.type;
    report.time_in_force = order.time_in_force;
    report.exec_type = exec_type;
    if (exec_type == ExecType::canceled) {
      report.order_status = OrderStatus::closed_canceled;
      report.leaves_quantity = 0;
    } else if (exec_type == ExecType::expired) {
      report.order_status = OrderStatus::closed_expired;
      report.leaves_quantity = 0;
    } else {
      report.leaves_quantity = order.leaves;
      report.order_status = order.leaves == 0               ? OrderStatus::filled
                            : order.cumulative_quantity > 0 ? OrderStatus::partially_filled
                                                            : OrderStatus::open;
    }
    return report;
  }

  void emit(Report report) {
    report.exec_id = ++last_exec_id_;
    sink_->report(std::as_const(report));
  }

  void emit_level(const Book& book, Side side, Price price, Aggregate level) {
    sink_->level(LevelUpdate{.symbol = book.symbol,
                             .price = price,
                             .quantity = level.quantity,
                             .order_count = level.count,
                             .side = side});
  }

  /// A cancel, replace or mass cancel that was not carried out.
  void refuse(const Input& input, RejectReason reason) {
    Report report = answer(input);
    report.exec_type = ExecType::cancel_rejected;
    report.order_status = OrderStatus::closed_rejected;
    report.reject_reason = reason;
    emit(report);
  }

  Sink* sink_;
  std::uint16_t market_id_;
  OrderPool pool_;
  HandleTable<ByOrderId> by_order_id_;
  HandleTable<ByClientOrderId> by_client_order_id_;
  HandleTable<ByAccount> by_account_;
  std::vector<Book> books_;
  std::vector<std::uint16_t> symbol_slots_;
  Schedule schedule_;
  std::uint64_t max_gtc_days_;
  /// The time of the input being processed: the only clock a market has.
  std::int64_t now_ = 0;
  bool started_ = false;
  Phase phase_ = Phase::closed;
  /// The phase's place in the schedule, and when its timer is due (the opening cross comes early).
  PhaseWindow window_;
  std::int64_t phase_due_ = 0;
  /// Counts the phases the market has entered: what its timers are checked against.
  std::uint32_t generation_ = 0;
  /// Counts the trading days that have closed.
  std::uint64_t session_ = 0;
  /// Whether the bands are at twice their width now, and when that changes in continuous trading.
  bool doubled_ = true;
  std::int64_t narrow_at_ = 0;
  std::int64_t widen_at_ = 0;
  /// Ten session-seconds on the wall clock: the step the reference price's trades are kept by.
  std::int64_t step_;
  /// The step `now_` is in, worked out at the first trade of an input.
  std::int64_t step_of_ = -1;
  std::int64_t step_number_ = 0;
  // Scratch for the crosses and the end of the day, with room for every order.
  std::vector<Interest> buy_interest_;
  std::vector<Interest> sell_interest_;
  std::vector<Handle> held_limits_;
  std::vector<Handle> scratch_handles_;
  std::vector<LevelUpdate> changed_bids_;
  std::vector<LevelUpdate> changed_asks_;
  /// What the first input closes; empty from then on.
  std::vector<Leftover> leftovers_;
  std::uint64_t last_order_number_ = 0;
  std::uint64_t last_exec_id_ = 0;
  std::uint64_t last_trade_id_ = 0;
};

}  // namespace dse::engine
