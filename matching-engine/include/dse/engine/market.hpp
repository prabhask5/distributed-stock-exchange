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
};

/// One market: the books of its symbols and the rules that match their orders
/// (spec 05). `process` turns one input into the outputs it causes, handed to
/// `Sink` in the order they happen:
///
///   sink.report(const Report&)        an execution report
///   sink.trade(const Trade&)          a trade print, after the two reports of its fill
///   sink.level(const LevelUpdate&)    a price level's new aggregate
///   sink.statistics(const Statistics&) once, last, when the input traded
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
        symbol_slots_(std::bit_ceil((instruments.size() * 2) + 2), kNoBook) {
    books_.reserve(instruments.size());
    for (const Instrument& instrument : instruments) {
      std::size_t slot = mix(instrument.symbol.key) & (symbol_slots_.size() - 1);
      while (symbol_slots_[slot] != kNoBook) {
        slot = (slot + 1) & (symbol_slots_.size() - 1);
      }
      symbol_slots_[slot] = static_cast<std::uint16_t>(books_.size());
      books_.emplace_back(instrument, config.ladder_levels);
    }
  }

  Market(const Market&) = delete;
  Market& operator=(const Market&) = delete;
  Market(Market&&) = delete;
  Market& operator=(Market&&) = delete;
  ~Market() = default;

  void process(const Input& input) {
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
        // TODO(M3): the trading day, band windows and expiries run on timers.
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

  /// Appends everything a market with the same instruments needs to carry on
  /// exactly as this one would (spec 04, snapshots). Only between inputs.
  void save(std::vector<std::byte>& out) const {
    put(out, kSnapshotVersion);
    put(out, market_id_);
    put(out, last_order_number_);
    put(out, last_exec_id_);
    put(out, last_trade_id_);
    put(out, static_cast<std::uint32_t>(books_.size()));
    for (const Book& book : books_) {
      put(out, book.symbol.key);
      put(out, book.statistics);
      put(out, static_cast<std::uint8_t>(book.has_traded ? 1 : 0));
      // Each ladder's orders in priority order: put back in this order, they queue as they did.
      for (const Ladder* ladder : {&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}) {
        std::uint32_t count = 0;
        for (Handle handle = ladder->best(pool_); handle != kNone;
             handle = ladder->after(pool_, handle)) {
          ++count;
        }
        put(out, count);
        for (Handle handle = ladder->best(pool_); handle != kNone;
             handle = ladder->after(pool_, handle)) {
          const Order& order = pool_[handle];
          put(out, SavedOrder{.order_id = order.order_id,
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
                              .all_or_none = static_cast<std::uint8_t>(order.all_or_none ? 1 : 0)});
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
    if (pool_.live() != 0 || !get(in, version) || version != kSnapshotVersion ||
        !get(in, market_id) || market_id != market_id_ || !get(in, last_order_number_) ||
        !get(in, last_exec_id_) || !get(in, last_trade_id_) || !get(in, books) ||
        books != books_.size()) {
      return false;
    }
    std::vector<Handle> loaded;
    for (Book& book : books_) {
      std::uint64_t symbol = 0;
      std::uint8_t has_traded = 0;
      if (!get(in, symbol) || symbol != book.symbol.key || !get(in, book.statistics) ||
          !get(in, has_traded)) {
        return false;
      }
      book.has_traded = has_traded != 0;
      for (Ladder* ladder : {&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}) {
        const bool stops = ladder == &book.buy_stops || ladder == &book.sell_stops;
        std::uint32_t count = 0;
        if (!get(in, count)) {
          return false;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
          SavedOrder saved;
          const Handle handle = get(in, saved) ? pool_.allocate() : kNone;
          if (handle == kNone) {
            return false;
          }
          Order& order = pool_[handle];
          order.order_id = saved.order_id;
          order.account_id = saved.account_id;
          order.gateway_id = saved.gateway_id;
          order.client_order_id = saved.client_order_id;
          order.quantity = saved.quantity;
          order.leaves = saved.leaves;
          order.cumulative_quantity = saved.cumulative_quantity;
          order.cumulative_notional = saved.cumulative_notional;
          order.limit_price = saved.limit_price;
          order.stop_price = saved.stop_price;
          order.expire_time = saved.expire_time;
          order.side = saved.side;
          order.type = saved.type;
          order.time_in_force = saved.time_in_force;
          order.self_trade_prevention = saved.self_trade_prevention;
          order.all_or_none = saved.all_or_none != 0;
          order.waiting_stop = stops;
          order.book = static_cast<std::uint16_t>(&book - books_.data());
          order.price = stops ? order.stop_price : order.limit_price;
          const auto position = book.grid.index(order.price);
          if (!position || order.leaves < 1) {
            return false;
          }
          ladder->push(pool_, handle, *position);
          loaded.push_back(handle);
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
    std::size_t resting = 0;
    for (const Book& book : books_) {
      for (const Ladder* ladder : {&book.bids, &book.asks, &book.buy_stops, &book.sell_stops}) {
        if (!ladder->consistent(pool_)) {
          return false;
        }
        for (Handle handle = ladder->best(pool_); handle != kNone;
             handle = ladder->after(pool_, handle)) {
          const Order& order = pool_[handle];
          const bool is_stop_ladder = ladder == &book.buy_stops || ladder == &book.sell_stops;
          if (order.leaves <= 0 || order.leaves + order.cumulative_quantity != order.quantity ||
              order.waiting_stop != is_stop_ladder || &books_[order.book] != &book ||
              by_order_id_.find(order.order_id) != handle ||
              by_client_order_id_.find({order.gateway_id, order.client_order_id}) != handle ||
              !in_account_ring(handle)) {
            return false;
          }
          ++resting;
        }
      }
      const Handle bid = first_divisible(book.bids);
      const Handle ask = first_divisible(book.asks);
      if (bid != kNone && ask != kNone && pool_[bid].price >= pool_[ask].price) {
        return false;
      }
    }
    return resting == pool_.live();
  }

 private:
  static constexpr std::uint16_t kNoBook = 0xFFFF;
  static constexpr unsigned kOrderIdBits = 48;
  static constexpr std::uint32_t kSnapshotVersion = 1;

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
    Statistics statistics;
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
    order.expire_time = input.expire_time;
    order.waiting_stop = is_stop;
    index(handle);
    emit(describe(order, ExecType::order_accepted, input.client_order_id, 0));

    if (!is_stop) {
      enter(*book, handle);
    } else if (book->has_traded && stop_reached(order, book->statistics.last)) {
      order.waiting_stop = false;
      enter(*book, handle);
    } else {
      wait(*book, handle);
    }
    finish(*book);
  }

  void cancel(const Input& input) {
    RejectReason reason = RejectReason::none;
    const Handle handle = find_order(input, reason);
    if (handle == kNone) {
      refuse(input, reason);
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
    if (input.quantity < 1 || input.quantity > kMaxQuantity) {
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
    Ladder& ladder = ladder_of(book, order);
    if (keeps_priority) {
      const Quantity less = order.leaves - leaves;
      order.quantity = input.quantity;
      order.leaves = leaves;
      const Aggregate level = ladder.reduced(pool_, handle, less);
      emit(describe(order, ExecType::replaced, input.client_order_id, replaced_client_order_id));
      if (less > 0 && !order.waiting_stop) {
        emit_level(book, order.side, order.price, level);
      }
    } else {
      // A new price or more quantity: the order goes to the back, as if it arrived now.
      const Aggregate level = ladder.remove(pool_, handle);
      const Price old_price = order.price;
      order.quantity = input.quantity;
      order.leaves = leaves;
      order.limit_price = limit_price;
      order.stop_price = stop_price;
      emit(describe(order, ExecType::replaced, input.client_order_id, replaced_client_order_id));
      if (!order.waiting_stop) {
        emit_level(book, order.side, old_price, level);
        enter(book, handle);
      } else if (book.has_traded && stop_reached(order, book.statistics.last)) {
        order.waiting_stop = false;
        enter(book, handle);
      } else {
        wait(book, handle);
      }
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
      if (only == nullptr || only == &book) {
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
        const Aggregate level = (order.side == Side::buy ? book.bids : book.asks)
                                    .push(pool_, handle, book.grid.index_at_or_below(order.price));
        emit_level(book, order.side, order.price, level);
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
    const Aggregate level = ladder_of(book, order).remove(pool_, handle);
    Report report =
        describe(order, ExecType::canceled, request.client_order_id, order.client_order_id);
    report.gateway_id = request.gateway_id;
    emit(report);
    if (!order.waiting_stop) {
      emit_level(book, order.side, order.price, level);
    }
    unindex(handle);
    pool_.release(handle);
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
        enter(book, handle);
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
    if (input.quantity < 1 || input.quantity > kMaxQuantity) {
      return RejectReason::invalid_quantity;
    }
    const bool is_stop = input.type == OrderType::stop || input.type == OrderType::stop_limit;
    const bool has_limit = input.type == OrderType::limit || input.type == OrderType::stop_limit;
    if ((has_limit && !book.grid.index(input.price)) ||
        (is_stop && !book.grid.index(input.stop_price))) {
      return RejectReason::invalid_price_increment;
    }
    // TODO(M3): the opening and closing crosses take these.
    if (input.time_in_force == TimeInForce::at_the_open ||
        input.time_in_force == TimeInForce::at_the_close) {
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
  std::uint64_t last_order_number_ = 0;
  std::uint64_t last_exec_id_ = 0;
  std::uint64_t last_trade_id_ = 0;
};

}  // namespace dse::engine
