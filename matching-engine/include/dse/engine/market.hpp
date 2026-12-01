#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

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
/// (spec 05). `process` turns one input into the outputs it causes, handed to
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
/// The trading day (spec 05) runs on those timers: a market that has seen no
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
        max_gtc_days_(config.max_gtc_days) {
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
    }
#ifdef DSE_CHECK_INVARIANTS
    if (!check_invariants()) {
      std::abort();
    }
#endif
  }

  [[nodiscard]] std::uint32_t open_orders() const noexcept { return pool_.live(); }
  [[nodiscard]] std::uint16_t market_id() const noexcept { return market_id_; }
  /// The phase the market is in; `closed` before its first input.
  [[nodiscard]] Phase phase() const noexcept { return phase_; }

  /// Appends everything a market with the same instruments needs to carry on
  /// exactly as this one would (spec 04, snapshots). Only between inputs.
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
                      .started = static_cast<std::uint8_t>(started_ ? 1 : 0)});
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
    SavedDay day;
    if (pool_.live() != 0 || !get(in, version) || version != kSnapshotVersion ||
        !get(in, market_id) || market_id != market_id_ || !get(in, last_order_number_) ||
        !get(in, last_exec_id_) || !get(in, last_trade_id_) || !get(in, day) ||
        day.phase > Phase::closing_call || !get(in, books) || books != books_.size()) {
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
    std::vector<Handle> loaded;
    for (Book& book : books_) {
      std::uint64_t symbol = 0;
      SavedIndicative indicative;
      if (!get(in, symbol) || symbol != book.symbol.key || !get(in, book.statistics) ||
          !get(in, indicative)) {
        return false;
      }
      book.published = {.symbol = book.symbol,
                        .price = indicative.price,
                        .matched_quantity = indicative.matched_quantity,
                        .imbalance_quantity = indicative.imbalance_quantity,
                        .imbalance_side = indicative.imbalance_side,
                        .has_price = indicative.has_price != 0};
      book.has_traded = indicative.has_traded != 0;
      // The four ladders, then the two queues of held orders, as they were saved.
      for (int container = 0; container < 6; ++container) {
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
          order.all_or_none = order_saved.all_or_none != 0;
          order.book = static_cast<std::uint16_t>(&book - books_.data());
          loaded.push_back(handle);
          if (order.leaves < 1) {
            return false;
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
    return check_invariants();
  }

  /// Whether the books are whole (spec 04): every ladder agrees with its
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
      // During a call the book fills up without matching: only continuous trading keeps it apart.
      const Handle bid = first_divisible(book.bids);
      const Handle ask = first_divisible(book.asks);
      if (phase_ == Phase::continuous && bid != kNone && ask != kNone &&
          pool_[bid].price >= pool_[ask].price) {
        return false;
      }
    }
    return open == pool_.live();
  }

 private:
  static constexpr std::uint16_t kNoBook = 0xFFFF;
  static constexpr unsigned kOrderIdBits = 48;
  static constexpr std::uint32_t kSnapshotVersion = 2;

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
    std::array<std::uint8_t, 2> reserved{};
  };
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
    std::uint8_t all_or_none = 0;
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
            .all_or_none = static_cast<std::uint8_t>(order.all_or_none ? 1 : 0)};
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
    Book(const Instrument& instrument, std::size_t levels)
        : symbol(instrument.symbol),
          grid(instrument),
          bids(false, levels, base_for(instrument, levels)),
          asks(true, levels, base_for(instrument, levels)),
          buy_stops(true, levels, base_for(instrument, levels)),
          sell_stops(false, levels, base_for(instrument, levels)) {
      statistics.symbol = symbol;
      statistics.previous_close = instrument.reference_price;
    }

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
    Statistics statistics;
    /// What was last published as this symbol's indicative, in the current call.
    Indicative published;
    /// Whether it has traded on this trading day.
    bool has_traded = false;
    /// The trades since stops were last looked at, and since the input began.
    bool trades_to_check = false;
    bool traded_this_input = false;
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
      report.stop_price = input.stop_price;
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
    order.all_or_none = input.all_or_none;
    order.self_trade_prevention =
        input.self_trade_prevention == SelfTradePrevention::account_default
            ? SelfTradePrevention::cancel_newest
            : input.self_trade_prevention;
    order.quantity = input.quantity;
    order.leaves = input.quantity;
    order.limit_price = has_limit ? input.price : 0;
    order.stop_price = is_stop ? input.stop_price : 0;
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
      const Quantity less = order.leaves - leaves;
      order.quantity = input.quantity;
      order.leaves = leaves;
      // An order held for a cross is on no ladder: there is no level to tell.
      const Aggregate level =
          order.held ? Aggregate{} : ladder_of(book, order).reduced(pool_, handle, less);
      emit(describe(order, ExecType::replaced, input.client_order_id, replaced_client_order_id));
      if (less > 0 && !order.waiting_stop && !order.held) {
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

  // --- an order's way through the book ----------------------------------------

  /// An order that may trade now: sweeps the other side, then rests or is
  /// cancelled according to its type and time in force.
  void enter(Book& book, Handle handle) {
    Order& order = pool_[handle];
    const bool at_market = order.type == OrderType::market || order.type == OrderType::stop;
    order.price = order.limit_price;
    const bool all_or_nothing =
        order.all_or_none || order.time_in_force == TimeInForce::fill_or_kill;
    Sweep result = Sweep::left_over;
    if (!all_or_nothing || sweep(book, handle, true) == Sweep::filled) {
      result = sweep(book, handle, false);
    }
    if (result == Sweep::filled) {
      unindex(handle);
      pool_.release(handle);
    } else if (result == Sweep::left_over) {
      const bool may_rest = !at_market && order.time_in_force != TimeInForce::immediate_or_cancel &&
                            order.time_in_force != TimeInForce::fill_or_kill;
      if (may_rest) {
        rest(book, handle);
      } else {
        emit(describe(order, ExecType::canceled, order.client_order_id, 0));
        unindex(handle);
        pool_.release(handle);
      }
    }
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

    Sweep result = Sweep::left_over;
    for (Handle resting = resting_side.best(pool_); resting != kNone && remaining > 0;) {
      Order& other = pool_[resting];
      if (!at_market &&
          (order.side == Side::buy ? other.price > order.price : other.price < order.price)) {
        break;
      }
      if (other.price != level_price) {
        leave_level();
        level_price = other.price;
      }
      const Handle next = resting_side.after(pool_, resting);

      if (other.account_id == order.account_id) {
        // Self-trade prevention, by the incoming order's instruction (spec 05).
        const SelfTradePrevention mode = order.self_trade_prevention;
        if (mode == SelfTradePrevention::cancel_oldest) {
          if (!rehearsal) {
            level = resting_side.remove(pool_, resting);
            level_changed = true;
            emit(describe(other, ExecType::canceled, other.client_order_id, 0));
            unindex(resting);
            pool_.release(resting);
          }
          resting = next;
          continue;
        }
        result = Sweep::cancelled;
        if (rehearsal) {
          return result;
        }
        if (mode == SelfTradePrevention::decrement_and_cancel) {
          const Quantity less = std::min(remaining, other.leaves);
          other.leaves -= less;
          other.quantity -= less;
          level = resting_side.reduced(pool_, resting, less);
          if (other.leaves == 0) {
            level = resting_side.remove(pool_, resting);
            emit(describe(other, ExecType::canceled, other.client_order_id, 0));
            unindex(resting);
            pool_.release(resting);
          } else {
            emit(describe(other, ExecType::restated, other.client_order_id, 0));
          }
          level_changed = true;
          remaining -= less;
          order.leaves = remaining;
          order.quantity -= less;
          if (remaining > 0) {
            emit(describe(order, ExecType::restated, order.client_order_id, 0));
            result = Sweep::left_over;
            resting = next;
            continue;
          }
        } else if (mode == SelfTradePrevention::cancel_both) {
          level = resting_side.remove(pool_, resting);
          level_changed = true;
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

      if (other.all_or_none && other.leaves > remaining) {
        // It cannot fill entirely: passed over, and it does not block what is behind it.
        resting = next;
        continue;
      }

      const Quantity quantity = std::min(remaining, other.leaves);
      remaining -= quantity;
      if (!rehearsal) {
        const Price price = other.price;
        const std::int64_t notional = price * quantity;
        other.leaves -= quantity;
        other.cumulative_quantity += quantity;
        other.cumulative_notional += notional;
        order.leaves = remaining;
        order.cumulative_quantity += quantity;
        order.cumulative_notional += notional;
        level = resting_side.reduced(pool_, resting, quantity);
        if (other.leaves == 0) {
          level = resting_side.remove(pool_, resting);
        }
        level_changed = true;

        const std::uint64_t trade_id = ++last_trade_id_;
        Report passive = describe(other, ExecType::trade, other.client_order_id, 0);
        passive.trade_id = trade_id;
        passive.last_price = price;
        passive.last_quantity = quantity;
        emit(passive);
        Report active = describe(order, ExecType::trade, order.client_order_id, 0);
        active.trade_id = trade_id;
        active.last_price = price;
        active.last_quantity = quantity;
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
      resting = next;
    }
    if (!rehearsal) {
      leave_level();
    }
    return remaining == 0 ? Sweep::filled : result;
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
  /// triggered, where the phase and its own instructions say (spec 05).
  void place(Book& book, Handle handle) {
    Order& order = pool_[handle];
    if (order.time_in_force == TimeInForce::at_the_open ||
        order.time_in_force == TimeInForce::at_the_close) {
      hold(book, handle);
      return;
    }
    if (order.waiting_stop) {
      if (phase_ == Phase::continuous && book.has_traded &&
          stop_reached(order, book.statistics.last)) {
        order.waiting_stop = false;
        enter(book, handle);
      } else {
        wait(book, handle);
      }
      return;
    }
    if (phase_ == Phase::continuous) {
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
    const Aggregate level = (order.side == Side::buy ? book.bids : book.asks)
                                .push(pool_, handle, book.grid.index_at_or_below(order.price));
    emit_level(book, order.side, order.price, level);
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
    level = ladder_of(book, order).remove(pool_, handle);
    return !order.waiting_stop;
  }

  // --- the trading day ----------------------------------------------------------

  enum class Cross : std::uint8_t { opening, closing };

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
    enter_phase(phase_at(schedule_, now_));
  }

  void timer(std::uint64_t id) {
    if (timer_generation(id) != generation_) {
      return;  // of a phase that has ended, or the wake that started the market
    }
    if (timer_kind(id) == TimerKind::phase_end) {
      end_phases();
    } else if (timer_kind(id) == TimerKind::indicative && calling()) {
      for (Book& book : books_) {
        publish_indicative(book);
      }
      arm_indicative();
    }
  }

  /// Makes `window` the market's phase, says so, and asks to be told when it ends.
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
      if (ending == Phase::pre_open || ending == Phase::closing_call) {
        // What the crosses' prints reached, and the day's figures with them.
        for (Book& book : books_) {
          finish(book);
        }
      }
      if (ending == Phase::closing_call) {
        end_day();
      }
    }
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
      if (book.has_traded) {
        book.statistics.previous_close = book.statistics.last;
      }
      book.statistics.open = book.statistics.high = book.statistics.low = 0;
      book.statistics.last = 0;
      book.statistics.volume = 0;
      book.statistics.notional = 0;
      book.has_traded = false;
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
      return kind != Cross::closing;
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
    const Queue& queue = side == Side::buy ? book.held_bids : book.held_asks;
    for (Handle handle = queue.first(); handle != kNone; handle = Queue::after(pool_, handle)) {
      const Order& order = pool_[handle];
      if (!takes_part(order, kind) || order.all_or_none) {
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
    const Ladder& ladder = side == Side::buy ? book.bids : book.asks;
    for (Handle handle = ladder.best(pool_); handle != kNone;
         handle = ladder.after(pool_, handle)) {
      const Order& order = pool_[handle];
      if (order.all_or_none) {
        continue;
      }
      for (; held != held_limits_.end() && !better(side, order.price, pool_[*held].limit_price);
           ++held) {
        interest.push_back({*held, pool_[*held].limit_price, pool_[*held].leaves, false});
      }
      interest.push_back({handle, order.price, order.leaves, false});
    }
    for (; held != held_limits_.end(); ++held) {
      interest.push_back({*held, pool_[*held].limit_price, pool_[*held].leaves, false});
    }
  }

  /// Whether price `a` is better than `b` for an order on `side`.
  [[nodiscard]] static bool better(Side side, Price a, Price b) noexcept {
    return side == Side::buy ? a > b : a < b;
  }

  /// The price of a cross (spec 05): the one at which the most trades; among
  /// those, the one that leaves the least unmatched; among those, the one
  /// closest to `reference`; among those, the higher.
  [[nodiscard]] CrossPrice cross_price(Price reference) const noexcept {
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
      if (matched > 0 &&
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
    const Cross kind = phase_ == Phase::pre_open ? Cross::opening : Cross::closing;
    gather(book, Side::buy, kind, buy_interest_);
    gather(book, Side::sell, kind, sell_interest_);
    const CrossPrice found = cross_price(reference_for(book, kind));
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

  /// A single-price cross of one symbol (spec 05): everything that can trade
  /// at the cross price does, at that price, in the order `gather` gives.
  /// Then the held orders that were only for this cross are cancelled.
  void cross(Book& book, Cross kind) {
    gather(book, Side::buy, kind, buy_interest_);
    gather(book, Side::sell, kind, sell_interest_);
    const CrossPrice found = cross_price(reference_for(book, kind));
    const TradeCondition condition =
        kind == Cross::opening ? TradeCondition::opening_cross : TradeCondition::closing_cross;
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
    order.leaves -= quantity;
    order.cumulative_quantity += quantity;
    order.cumulative_notional += price * quantity;
    if (!order.held) {
      Ladder& ladder = order.side == Side::buy ? book.bids : book.asks;
      Aggregate level = ladder.reduced(pool_, handle, quantity);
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
      sink_->statistics(book.statistics);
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
    // An at-the-open order is for the cross that ends a pre-open, and an
    // at-the-close order is taken until the cutoff before the closing cross.
    // Neither can be a stop.
    const bool at_the_open = input.time_in_force == TimeInForce::at_the_open;
    const bool at_the_close = input.time_in_force == TimeInForce::at_the_close;
    if (((at_the_open || at_the_close) && is_stop) || (at_the_open && phase_ != Phase::pre_open) ||
        (at_the_close && past_cutoff())) {
      return RejectReason::tif_not_valid_in_phase;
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

  static void record_trade(Book& book, Price price, Quantity quantity,
                           std::int64_t notional) noexcept {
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
    while (handle != kNone && pool_[handle].all_or_none) {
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
    report.stop_price = order.stop_price;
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
  // Scratch for the crosses and the end of the day, with room for every order.
  std::vector<Interest> buy_interest_;
  std::vector<Interest> sell_interest_;
  std::vector<Handle> held_limits_;
  std::vector<Handle> scratch_handles_;
  std::vector<LevelUpdate> changed_bids_;
  std::vector<LevelUpdate> changed_asks_;
  std::uint64_t last_order_number_ = 0;
  std::uint64_t last_exec_id_ = 0;
  std::uint64_t last_trade_id_ = 0;
};

}  // namespace dse::engine
