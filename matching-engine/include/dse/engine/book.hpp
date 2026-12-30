#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "dse/engine/bitmap.hpp"
#include "dse/engine/types.hpp"
#include "dse/engine/zeroed.hpp"

/// The data structures of a book (§ Matching engine): the order pool, the indexes into
/// it, and the price ladder of one side. Nothing here allocates after it is
/// constructed, and nothing here decides anything about matching.
namespace dse::engine {

/// An order's place in the pool; 0 is no order.
using Handle = std::uint32_t;
inline constexpr Handle kNone = 0;

/// Where on its ladder an order's price is.
enum class Zone : std::uint8_t { window, below, above };

/// An open order: two cache lines, the first holding what a sweep reads.
struct Order {
  Quantity leaves = 0;
  std::uint64_t account_id = 0;
  /// The price that orders it on its ladder: the stop price while a stop waits.
  Price price = 0;
  /// The neighbours at the same price (and, outside the window, of the sorted list).
  Handle next = kNone;
  Handle prev = kNone;
  /// The level of the ladder's window, when `zone` is `window`.
  std::uint32_t slot = 0;
  /// Which of the market's books.
  std::uint16_t book = 0;
  Side side = Side::buy;
  Zone zone = Zone::window;
  Terms terms = Terms::none;
  /// A stop that has not been triggered: on a stop ladder, unseen.
  bool waiting_stop = false;
  /// Held for a cross: in its book's queue of such orders, on no ladder.
  bool held = false;
  SelfTradePrevention self_trade_prevention = SelfTradePrevention::cancel_newest;
  OrderType type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  std::uint64_t order_id = 0;
  Quantity quantity = 0;
  Quantity cumulative_quantity = 0;

  std::uint64_t gateway_id = 0;
  std::uint64_t client_order_id = 0;
  std::int64_t cumulative_notional = 0;
  Price limit_price = 0;
  /// Of an iceberg order the shares it shows at a time.
  Price stop_price = 0;
  std::int64_t expire_time = 0;
  /// The account's other orders, oldest first, in a ring.
  Handle account_next = kNone;
  Handle account_prev = kNone;
};
static_assert(sizeof(Order) == 128);

/// How many of its shares an order in the book shows. An iceberg order shows so many at a time
/// that a full piece is what is left at the end: the first may be smaller.
[[nodiscard]] inline Quantity shown(const Order& order) noexcept {
  return order.terms != Terms::iceberg || order.leaves == 0
             ? order.leaves
             : ((order.leaves - 1) % order.stop_price) + 1;
}
/// It is in the book and nobody sees it.
[[nodiscard]] inline bool dark(const Order& order) noexcept {
  return order.terms == Terms::hidden || order.terms == Terms::midpoint;
}

/// Every order of an engine, allocated once (§ Matching engine: no heap allocation per order).
///
/// Its room is address space until it is used: an order that was released is
/// the next to be used again, and only when there is none is one taken that
/// never was, in order of handle. So the memory the pool holds is that of the
/// most orders that were open at a time, not of the most that may be.
class OrderPool {
 public:
  explicit OrderPool(std::uint32_t capacity) : orders_(std::size_t{capacity} + 1) {}

  [[nodiscard]] std::uint32_t capacity() const noexcept {
    return static_cast<std::uint32_t>(orders_.size() - 1);
  }
  [[nodiscard]] std::uint32_t live() const noexcept { return live_; }

  /// A fresh order, or `kNone` when the pool is full.
  [[nodiscard]] Handle allocate() noexcept {
    Handle handle = free_;
    if (handle != kNone) {
      free_ = orders_[handle].next;
    } else if (unused_ < orders_.size()) {
      handle = unused_++;
    } else {
      return kNone;
    }
    orders_[handle] = Order{};
    ++live_;
    return handle;
  }

  void release(Handle handle) noexcept {
    orders_[handle].next = free_;
    orders_[handle].order_id = 0;
    free_ = handle;
    --live_;
  }

  [[nodiscard]] Order& operator[](Handle handle) noexcept { return orders_[handle]; }
  [[nodiscard]] const Order& operator[](Handle handle) const noexcept { return orders_[handle]; }

  /// Asks the processor to fetch the order's two cache lines: for an order
  /// that is about to be read, while there is other work to do meanwhile.
  void prefetch(Handle handle) const noexcept {
    const auto* const bytes = reinterpret_cast<const char*>(&orders_[handle]);  // NOLINT
    __builtin_prefetch(bytes);
    __builtin_prefetch(bytes + 64);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }

 private:
  Zeroed<Order> orders_;
  /// The orders that were released, the last first, linked through `next`.
  Handle free_ = kNone;
  /// The first handle that has never been used.
  Handle unused_ = 1;
  std::uint32_t live_ = 0;
};

/// 64 bits to 64 well-mixed bits (the finalizer of MurmurHash3).
[[nodiscard]] constexpr std::uint64_t mix(std::uint64_t value) noexcept {
  value ^= value >> 33U;
  value *= 0xff51afd7ed558ccdULL;
  value ^= value >> 33U;
  value *= 0xc4ceb9fe1a85ec53ULL;
  value ^= value >> 33U;
  return value;
}

/// Order ids count up, and the open orders are mostly the recent ones: hashed
/// by the number itself they sit side by side in the table, in a stretch a
/// few times the size of the book, instead of all over a table sized for the
/// most orders the engine can hold. No two ids share a slot.
struct ByOrderId {
  using Key = std::uint64_t;
  [[nodiscard]] static Key key(const Order& order) noexcept { return order.order_id; }
  [[nodiscard]] static std::uint64_t hash(Key key) noexcept { return key; }
};

struct ClientKey {
  std::uint64_t gateway_id = 0;
  std::uint64_t client_order_id = 0;
  friend bool operator==(const ClientKey&, const ClientKey&) = default;
};

struct ByClientOrderId {
  using Key = ClientKey;
  [[nodiscard]] static Key key(const Order& order) noexcept {
    return {order.gateway_id, order.client_order_id};
  }
  /// A gateway's ids count up too: each gateway's orders are a stretch of
  /// their own, starting where the gateway's id scatters it.
  [[nodiscard]] static std::uint64_t hash(const Key& key) noexcept {
    return mix(key.gateway_id) + key.client_order_id;
  }
};

/// Keyed by account, holding the account's oldest order.
struct ByAccount {
  using Key = std::uint64_t;
  [[nodiscard]] static Key key(const Order& order) noexcept { return order.account_id; }
  [[nodiscard]] static std::uint64_t hash(Key key) noexcept { return mix(key); }
};

/// An open-addressing hash table from a key that the order itself holds to
/// the order's handle (§ Matching engine). A slot is four bytes; keys are read from the
/// pool. Linear probing, deletion by shifting back, never more than half full.
///
/// The table counts the entries that are not in the slot their key hashes
/// to. Ids that count up hash to slots of their own, so that count is nearly
/// always 0, and then deleting is emptying one slot: no entry can want to
/// move back, and the keys of the entries behind it need not be read.
template <class Index>
class HandleTable {
 public:
  using Key = typename Index::Key;

  /// For up to `capacity` entries.
  HandleTable(const OrderPool& pool, std::uint32_t capacity)
      : pool_(&pool), slots_(std::bit_ceil((std::size_t{capacity} * 2) + 2)) {
    static_assert(kNone == 0, "an untouched slot is an empty one");
  }

  [[nodiscard]] Handle find(const Key& key) const noexcept {
    for (std::size_t slot = home(key);; slot = (slot + 1) & mask()) {
      const Handle handle = slots_[slot];
      if (handle == kNone || Index::key((*pool_)[handle]) == key) {
        return handle;
      }
    }
  }

  /// The order's key must not be in the table.
  void insert(Handle handle) noexcept {
    const std::size_t wanted = home(Index::key((*pool_)[handle]));
    std::size_t slot = wanted;
    while (slots_[slot] != kNone) {
      slot = (slot + 1) & mask();
    }
    slots_[slot] = handle;
    away_from_home_ += slot != wanted ? 1 : 0;
  }

  /// Puts `replacement`, which has the same key, where `handle` is.
  void replace(Handle handle, Handle replacement) noexcept {
    slots_[slot_of(handle)] = replacement;
  }

  /// The order must be in the table, and still hold the key it was inserted with.
  void erase(Handle handle) noexcept {
    const std::size_t home_of_erased = home(Index::key((*pool_)[handle]));
    std::size_t hole = home_of_erased;
    while (slots_[hole] != handle) {
      hole = (hole + 1) & mask();
    }
    away_from_home_ -= hole != home_of_erased ? 1 : 0;
    for (std::size_t slot = (hole + 1) & mask(); away_from_home_ != 0 && slots_[slot] != kNone;
         slot = (slot + 1) & mask()) {
      // An entry may move back into the hole unless its home lies after the hole on its way here.
      const std::size_t wanted = home(Index::key((*pool_)[slots_[slot]]));
      if (((slot - wanted) & mask()) >= ((slot - hole) & mask())) {
        slots_[hole] = slots_[slot];
        away_from_home_ -= hole == wanted ? 1 : 0;
        hole = slot;
      }
    }
    slots_[hole] = kNone;
  }

  /// Asks the processor to fetch the slot a key hashes to.
  void prefetch(const Key& key) const noexcept { __builtin_prefetch(&slots_[home(key)]); }

  /// How many entries are not in the slot their key hashes to.
  [[nodiscard]] std::size_t away_from_home() const noexcept { return away_from_home_; }

 private:
  [[nodiscard]] std::size_t mask() const noexcept { return slots_.size() - 1; }
  [[nodiscard]] std::size_t home(const Key& key) const noexcept {
    return static_cast<std::size_t>(Index::hash(key)) & mask();
  }
  [[nodiscard]] std::size_t slot_of(Handle handle) const noexcept {
    std::size_t slot = home(Index::key((*pool_)[handle]));
    while (slots_[slot] != handle) {
      slot = (slot + 1) & mask();
    }
    return slot;
  }

  const OrderPool* pool_;
  /// Address space until a slot is written: zero is `kNone`.
  Zeroed<Handle> slots_;
  std::size_t away_from_home_ = 0;
};

/// Orders in the order they arrived, linked through the orders themselves:
/// the orders a book holds for its next cross (§ Market rules).
class Queue {
 public:
  [[nodiscard]] Handle first() const noexcept { return head_; }
  [[nodiscard]] static Handle after(const OrderPool& pool, Handle handle) noexcept {
    return pool[handle].next;
  }

  void push(OrderPool& pool, Handle handle) noexcept {
    Order& order = pool[handle];
    order.prev = tail_;
    order.next = kNone;
    if (tail_ != kNone) {
      pool[tail_].next = handle;
    } else {
      head_ = handle;
    }
    tail_ = handle;
  }

  void remove(OrderPool& pool, Handle handle) noexcept {
    const Order& order = pool[handle];
    if (order.prev != kNone) {
      pool[order.prev].next = order.next;
    } else {
      head_ = order.next;
    }
    if (order.next != kNone) {
      pool[order.next].prev = order.prev;
    } else {
      tail_ = order.prev;
    }
  }

 private:
  Handle head_ = kNone;
  Handle tail_ = kNone;
};

/// The hidden orders of one side of a book: the best price first, at one price as they arrived.
class HiddenList {
 public:
  explicit HiddenList(bool best_is_lowest) : best_is_lowest_(best_is_lowest) {}

  [[nodiscard]] Handle first() const noexcept { return head_; }
  [[nodiscard]] static Handle after(const OrderPool& pool, Handle handle) noexcept {
    return pool[handle].next;
  }

  void push(OrderPool& pool, Handle handle) noexcept {
    Order& order = pool[handle];
    // From the back: most are not better than the best.
    Handle before = tail_;
    while (before != kNone && (best_is_lowest_ ? pool[before].price > order.price
                                               : pool[before].price < order.price)) {
      before = pool[before].prev;
    }
    order.prev = before;
    order.next = before != kNone ? pool[before].next : head_;
    (before != kNone ? pool[before].next : head_) = handle;
    (order.next != kNone ? pool[order.next].prev : tail_) = handle;
  }

  void remove(OrderPool& pool, Handle handle) noexcept {
    const Order& order = pool[handle];
    (order.prev != kNone ? pool[order.prev].next : head_) = order.next;
    (order.next != kNone ? pool[order.next].prev : tail_) = order.prev;
  }

 private:
  bool best_is_lowest_;
  Handle head_ = kNone;
  Handle tail_ = kNone;
};

/// Prices to positions on a ladder and back, by the instrument's tick table:
/// each valid price is one step from the next.
class TickGrid {
 public:
  explicit TickGrid(const Instrument& instrument) noexcept : rules_(instrument.tick_rules) {
    std::int64_t first = 0;
    for (std::size_t i = 0; i < rules_; ++i) {
      from_.at(i) = instrument.tick_table.at(i).from_price;
      tick_.at(i) = instrument.tick_table.at(i).tick;
      first_.at(i) = first;
      if (i + 1 < rules_) {
        first += (instrument.tick_table.at(i + 1).from_price - from_.at(i)) / tick_.at(i);
      }
    }
  }

  /// The position of `price`, or nothing when it is not a valid price.
  [[nodiscard]] std::optional<std::int64_t> index(Price price) const noexcept {
    if (price <= 0 || price > kMaxPrice) {
      return std::nullopt;
    }
    const std::size_t rule = rule_of(price);
    const Price offset = price - from_.at(rule);
    if (offset % tick_.at(rule) != 0) {
      return std::nullopt;
    }
    return first_.at(rule) + (offset / tick_.at(rule));
  }

  /// The position of the highest valid price at or below `price`: of `price`
  /// itself when it is valid.
  [[nodiscard]] std::int64_t index_at_or_below(Price price) const noexcept {
    const std::size_t rule = rule_of(price);
    return first_.at(rule) + ((price - from_.at(rule)) / tick_.at(rule));
  }

 private:
  [[nodiscard]] std::size_t rule_of(Price price) const noexcept {
    std::size_t rule = 0;
    while (rule + 1 < rules_ && price >= from_.at(rule + 1)) {
      ++rule;
    }
    return rule;
  }

  std::size_t rules_;
  std::array<Price, kMaxTickRules> from_{};
  std::array<Price, kMaxTickRules> tick_{};
  std::array<std::int64_t, kMaxTickRules> first_{};
};

/// What a price level holds.
struct Aggregate {
  Quantity quantity = 0;
  std::uint32_t count = 0;
};

/// One side of a book, or the waiting stops of one side (§ Matching engine).
///
/// Prices near the market are a dense array of levels, the *window*, with a
/// bit per level saying whether it holds orders; each level is a first-in
/// first-out list of its orders. The few prices outside the window are two
/// lists sorted by price, then by arrival.
///
/// The ladder knows which end is best: the lowest price for offers and for
/// buy stops (`best_is_lowest`), the highest for bids and for sell stops.
class Ladder {
 public:
  /// `levels` is rounded up to a multiple of 4,096. The window starts at grid position `base`.
  Ladder(bool best_is_lowest, std::size_t levels, std::int64_t base)
      : best_is_lowest_(best_is_lowest),
        base_(base),
        occupied_(levels),
        levels_(occupied_.size()) {}

  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }

  /// The grid position the window starts at, and how many levels it has.
  [[nodiscard]] std::int64_t base() const noexcept { return base_; }
  [[nodiscard]] std::size_t window() const noexcept { return levels_.size(); }

  /// Moves the window of a ladder that holds no orders.
  void rebase(std::int64_t base) noexcept { base_ = base; }

  /// Adds the order behind every order at its price. `position` is the grid
  /// position of `order.price`. Returns what the level holds now.
  Aggregate push(OrderPool& pool, Handle handle, std::int64_t position) noexcept {
    Order& order = pool[handle];
    ++count_;
    if (position < base_) {
      order.zone = Zone::below;
      return insert_sorted(pool, handle, below_head_, below_tail_);
    }
    if (position >= base_ + static_cast<std::int64_t>(levels_.size())) {
      order.zone = Zone::above;
      return insert_sorted(pool, handle, above_head_, above_tail_);
    }
    order.zone = Zone::window;
    order.slot = static_cast<std::uint32_t>(position - base_);
    Level& level = levels_[order.slot];
    order.prev = level.tail;
    order.next = kNone;
    if (level.tail != kNone) {
      pool[level.tail].next = handle;
    } else {
      level.head = handle;
      occupied_.set(order.slot);
    }
    level.tail = handle;
    level.quantity += shown(order);
    ++level.count;
    return {level.quantity, level.count};
  }

  /// Takes the order out. Returns what its level holds now.
  Aggregate remove(OrderPool& pool, Handle handle) noexcept {
    Order& order = pool[handle];
    --count_;
    if (order.zone != Zone::window) {
      Handle& head = order.zone == Zone::below ? below_head_ : above_head_;
      Handle& tail = order.zone == Zone::below ? below_tail_ : above_tail_;
      unlink(pool, order, head, tail);
      return outside(pool, order.zone == Zone::below ? below_head_ : above_head_, order.price);
    }
    Level& level = levels_[order.slot];
    unlink(pool, order, level.head, level.tail);
    level.quantity -= shown(order);
    --level.count;
    if (level.head == kNone) {
      occupied_.clear(order.slot);
    }
    return {level.quantity, level.count};
  }

  /// Tells the level that the order shows `by` shares less than it did.
  Aggregate reduced(const OrderPool& pool, Handle handle, Quantity by) noexcept {
    const Order& order = pool[handle];
    if (order.zone != Zone::window) {
      return outside(pool, order.zone == Zone::below ? below_head_ : above_head_, order.price);
    }
    Level& level = levels_[order.slot];
    level.quantity -= by;
    return {level.quantity, level.count};
  }

  /// The first order in priority, or `kNone`.
  [[nodiscard]] Handle best(const OrderPool& pool) const noexcept {
    if (best_is_lowest_) {
      if (below_head_ != kNone) {
        return below_head_;
      }
      const std::size_t slot = occupied_.next_at_or_above(0);
      return slot != OccupancyBitmap::npos ? levels_[slot].head : above_head_;
    }
    if (above_tail_ != kNone) {
      return group_head(pool, above_tail_);
    }
    const std::size_t slot = occupied_.prev_at_or_below(levels_.size() - 1);
    if (slot != OccupancyBitmap::npos) {
      return levels_[slot].head;
    }
    return below_tail_ != kNone ? group_head(pool, below_tail_) : kNone;
  }

  /// The order after `handle` in priority, or `kNone`.
  [[nodiscard]] Handle after(const OrderPool& pool, Handle handle) const noexcept {
    const Order& order = pool[handle];
    if (order.zone == Zone::window) {
      if (order.next != kNone) {
        return order.next;
      }
      return best_is_lowest_ ? from_window_up(std::size_t{order.slot} + 1)
                             : from_window_down(pool, order.slot);
    }
    if (best_is_lowest_) {
      if (order.next != kNone) {
        return order.next;
      }
      return order.zone == Zone::below ? from_window_up(0) : kNone;
    }
    if (order.next != kNone && pool[order.next].price == order.price) {
      return order.next;
    }
    // The end of this price: the price before it in the list is the next worse one.
    const Handle before = pool[group_head(pool, handle)].prev;
    if (before != kNone) {
      return group_head(pool, before);
    }
    return order.zone == Zone::above ? from_window_down(pool, levels_.size()) : kNone;
  }

  /// Whether the window, its bitmap and the lists agree, and hold `count()` orders in order.
  [[nodiscard]] bool consistent(const OrderPool& pool) const {
    std::size_t orders = 0;
    for (std::size_t slot = 0; slot < levels_.size(); ++slot) {
      const Level& level = levels_[slot];
      Aggregate sum;
      Handle previous = kNone;
      for (Handle handle = level.head; handle != kNone; handle = pool[handle].next) {
        const Order& order = pool[handle];
        if (order.zone != Zone::window || order.slot != slot || order.prev != previous) {
          return false;
        }
        sum.quantity += shown(order);
        ++sum.count;
        previous = handle;
      }
      if (previous != level.tail || sum.quantity != level.quantity || sum.count != level.count ||
          occupied_.test(slot) != (sum.count != 0)) {
        return false;
      }
      orders += sum.count;
    }
    for (const Zone zone : {Zone::below, Zone::above}) {
      Handle previous = kNone;
      for (Handle handle = zone == Zone::below ? below_head_ : above_head_; handle != kNone;
           handle = pool[handle].next) {
        const Order& order = pool[handle];
        if (order.zone != zone || order.prev != previous ||
            (previous != kNone && pool[previous].price > order.price)) {
          return false;
        }
        previous = handle;
        ++orders;
      }
      if (previous != (zone == Zone::below ? below_tail_ : above_tail_)) {
        return false;
      }
    }
    return orders == count_ && occupied_.consistent();
  }

 private:
  struct Level {
    Quantity quantity = 0;
    Handle head = kNone;
    Handle tail = kNone;
    std::uint32_t count = 0;
  };

  static void unlink(OrderPool& pool, const Order& order, Handle& head, Handle& tail) noexcept {
    if (order.prev != kNone) {
      pool[order.prev].next = order.next;
    } else {
      head = order.next;
    }
    if (order.next != kNone) {
      pool[order.next].prev = order.prev;
    } else {
      tail = order.prev;
    }
  }

  /// Into a list sorted by price: after every order at its price or below.
  static Aggregate insert_sorted(OrderPool& pool, Handle handle, Handle& head,
                                 Handle& tail) noexcept {
    Order& order = pool[handle];
    Handle before = tail;
    while (before != kNone && pool[before].price > order.price) {
      before = pool[before].prev;
    }
    order.prev = before;
    order.next = before != kNone ? pool[before].next : head;
    if (before != kNone) {
      pool[before].next = handle;
    } else {
      head = handle;
    }
    if (order.next != kNone) {
      pool[order.next].prev = handle;
    } else {
      tail = handle;
    }
    return outside(pool, head, order.price);
  }

  /// What a price outside the window holds: the list is short, so it is counted.
  [[nodiscard]] static Aggregate outside(const OrderPool& pool, Handle head, Price price) noexcept {
    Aggregate sum;
    for (Handle handle = head; handle != kNone && pool[handle].price <= price;
         handle = pool[handle].next) {
      if (pool[handle].price == price) {
        sum.quantity += shown(pool[handle]);
        ++sum.count;
      }
    }
    return sum;
  }

  /// The first order at the price of `handle`, in a sorted list.
  [[nodiscard]] static Handle group_head(const OrderPool& pool, Handle handle) noexcept {
    const Price price = pool[handle].price;
    while (pool[handle].prev != kNone && pool[pool[handle].prev].price == price) {
      handle = pool[handle].prev;
    }
    return handle;
  }

  /// The best order at window level `slot` or above, then of the list above.
  [[nodiscard]] Handle from_window_up(std::size_t slot) const noexcept {
    const std::size_t next = occupied_.next_at_or_above(slot);
    return next != OccupancyBitmap::npos ? levels_[next].head : above_head_;
  }

  /// The best order below window level `slot`, then of the list below.
  [[nodiscard]] Handle from_window_down(const OrderPool& pool, std::size_t slot) const noexcept {
    const std::size_t next =
        slot == 0 ? OccupancyBitmap::npos : occupied_.prev_at_or_below(slot - 1);
    if (next != OccupancyBitmap::npos) {
      return levels_[next].head;
    }
    return below_tail_ != kNone ? group_head(pool, below_tail_) : kNone;
  }

  bool best_is_lowest_;
  std::int64_t base_;
  std::size_t count_ = 0;
  OccupancyBitmap occupied_;
  std::vector<Level> levels_;
  Handle below_head_ = kNone;
  Handle below_tail_ = kNone;
  Handle above_head_ = kNone;
  Handle above_tail_ = kNone;
};

}  // namespace dse::engine
