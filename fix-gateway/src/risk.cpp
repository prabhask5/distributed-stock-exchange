#include "dse/gateway/risk.hpp"

#include <algorithm>
#include <bit>

namespace dse::gateway {

namespace {

std::size_t slot_of(std::uint64_t id, std::size_t size) noexcept {
  // Ids count up: spread them, so that a run of ids is not a run of slots.
  return static_cast<std::size_t>((id * 0x9E3779B97F4A7C15ULL) >> 32U) & (size - 1);
}

std::int64_t leaves(std::int64_t quantity, std::int64_t filled) noexcept {
  return std::max<std::int64_t>(quantity - filled, 0);
}

}  // namespace

AccountRisk::AccountRisk(Money cash, std::span<const Holding> holdings, const RiskLimits& limits)
    : limits_(limits), cash_(cash) {
  orders_.resize(std::bit_ceil(std::max<std::size_t>(limits.max_open_orders, 1) * 2));
  spare_.resize(orders_.size());
  positions_.reserve(std::max<std::size_t>(holdings.size() * 2, 64));
  for (const Holding& holding : holdings) {
    positions_.push_back({.symbol = holding.symbol, .quantity = holding.quantity, .reserved = 0});
  }
}

AccountRisk::Order* AccountRisk::find(std::uint64_t id) noexcept {
  for (std::size_t slot = slot_of(id, orders_.size()), tries = 0; tries < orders_.size();
       slot = (slot + 1) & (orders_.size() - 1), ++tries) {
    Order& order = orders_[slot];
    if (!order.used && order.id == 0) {
      return nullptr;  // never used: the end of the run
    }
    if (order.used && order.id == id) {
      return &order;
    }
  }
  return nullptr;
}

const AccountRisk::Order* AccountRisk::find(std::uint64_t id) const noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the search changes nothing
  return const_cast<AccountRisk*>(this)->find(id);
}

void AccountRisk::make_again() noexcept {
  std::ranges::fill(spare_, Order{});
  for (const Order& order : orders_) {
    if (!order.used) {
      continue;
    }
    std::size_t slot = slot_of(order.id, spare_.size());
    while (spare_[slot].used) {
      slot = (slot + 1) & (spare_.size() - 1);
    }
    spare_[slot] = order;
  }
  orders_.swap(spare_);
  once_used_ = open_;
}

AccountRisk::Order* AccountRisk::free_slot(std::uint64_t id) noexcept {
  if ((once_used_ + 1) * 4 > orders_.size() * 3) {
    make_again();
  }
  for (std::size_t slot = slot_of(id, orders_.size()), tries = 0; tries < orders_.size();
       slot = (slot + 1) & (orders_.size() - 1), ++tries) {
    if (!orders_[slot].used) {
      once_used_ += orders_[slot].id == 0 ? 1 : 0;
      return &orders_[slot];
    }
  }
  return nullptr;
}

void AccountRisk::erase(Order& order) noexcept {
  // The slot stays marked as once used (its id is kept), so that a search
  // for an order further along the run goes past it.
  order.used = false;
  order.replacing = false;
  --open_;
}

AccountRisk::Position& AccountRisk::position_of(SymbolKey symbol) {
  for (Position& position : positions_) {
    if (position.symbol == symbol) {
      return position;
    }
  }
  positions_.push_back({.symbol = symbol});
  return positions_.back();
}

const AccountRisk::Position* AccountRisk::position_if(SymbolKey symbol) const noexcept {
  for (const Position& position : positions_) {
    if (position.symbol == symbol) {
      return &position;
    }
  }
  return nullptr;
}

std::int64_t AccountRisk::set_aside(const Order& order) noexcept {
  const std::int64_t left = leaves(order.quantity, order.filled);
  if (!order.replacing) {
    return order.buy ? order.reserve_price * left : left;
  }
  // Until the engine answers, the order may fill on its old terms and then
  // be replaced, or be replaced at once. The most it can still take is at
  // one of the two ends: replaced now, or filled entirely first.
  const std::int64_t new_left = leaves(order.new_quantity, order.filled);
  const std::int64_t beyond = std::max<std::int64_t>(order.new_quantity - order.quantity, 0);
  if (!order.buy) {
    return std::max(new_left, left + beyond);
  }
  return std::max(order.new_reserve_price * new_left,
                  (order.reserve_price * left) + (order.new_reserve_price * beyond));
}

void AccountRisk::account_for(const Order& order, std::int64_t sign) noexcept {
  if (order.buy) {
    reserved_cash_ += sign * set_aside(order);
  } else {
    position_of(order.symbol).reserved += sign * set_aside(order);
  }
}

wire::RejectReason AccountRisk::place(const OrderTerms& terms) {
  if (terms.quantity <= 0 || terms.reserve_price <= 0) {
    return wire::RejectReason::INVALID_QUANTITY;
  }
  if (terms.quantity > limits_.max_order_quantity ||
      terms.reserve_price > limits_.max_order_notional / terms.quantity) {
    return wire::RejectReason::ORDER_TOO_LARGE;
  }
  // An id of 0 is the mark of a slot never used.
  if (terms.client_order_id == 0 || find(terms.client_order_id) != nullptr) {
    return wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID;
  }
  if (open_ >= limits_.max_open_orders) {
    return wire::RejectReason::TOO_MANY_OPEN_ORDERS;
  }
  if (terms.buy) {
    if (terms.reserve_price * terms.quantity > buying_power()) {
      return wire::RejectReason::INSUFFICIENT_BUYING_POWER;
    }
  } else {
    const Position* const held = position_if(terms.symbol);
    if (held == nullptr || terms.quantity > held->quantity - held->reserved) {
      return wire::RejectReason::INSUFFICIENT_SHARES;
    }
  }
  Order* const slot = free_slot(terms.client_order_id);
  if (slot == nullptr) {
    return wire::RejectReason::TOO_MANY_OPEN_ORDERS;
  }
  *slot = Order{.id = terms.client_order_id,
                .symbol = terms.symbol,
                .buy = terms.buy,
                .used = true,
                .quantity = terms.quantity,
                .reserve_price = terms.reserve_price};
  ++open_;
  account_for(*slot, 1);
  return wire::RejectReason::NONE;
}

wire::RejectReason AccountRisk::replace(std::uint64_t original, const OrderTerms& replacement) {
  Order* const order = find(original);
  if (order == nullptr) {
    return wire::RejectReason::UNKNOWN_ORDER;
  }
  if (order->replacing) {
    return wire::RejectReason::REQUEST_PENDING;
  }
  if (replacement.quantity <= 0 || replacement.reserve_price <= 0) {
    return wire::RejectReason::INVALID_QUANTITY;
  }
  if (replacement.quantity > limits_.max_order_quantity ||
      replacement.reserve_price > limits_.max_order_notional / replacement.quantity) {
    return wire::RejectReason::ORDER_TOO_LARGE;
  }
  if (replacement.client_order_id == 0 ||
      (replacement.client_order_id != original && find(replacement.client_order_id) != nullptr)) {
    return wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID;
  }
  // What more it would set aside than it does now.
  const std::int64_t before = set_aside(*order);
  Order with = *order;
  with.replacing = true;
  with.new_id = replacement.client_order_id;
  with.new_quantity = replacement.quantity;
  with.new_reserve_price = replacement.reserve_price;
  const std::int64_t more = set_aside(with) - before;
  if (order->buy) {
    if (more > buying_power()) {
      return wire::RejectReason::INSUFFICIENT_BUYING_POWER;
    }
  } else if (const Position* const held = position_if(order->symbol);
             held == nullptr || more > held->quantity - held->reserved) {
    return wire::RejectReason::INSUFFICIENT_SHARES;
  }
  account_for(*order, -1);
  *order = with;
  account_for(*order, 1);
  return wire::RejectReason::NONE;
}

void AccountRisk::replaced(std::uint64_t original) {
  Order* const order = find(original);
  if (order == nullptr || !order->replacing) {
    return;
  }
  account_for(*order, -1);
  Order next = *order;
  next.id = order->new_id;
  next.quantity = order->new_quantity;
  next.reserve_price = order->new_reserve_price;
  next.replacing = false;
  if (leaves(next.quantity, next.filled) == 0) {
    // Replaced down to what had already filled: nothing is left open.
    erase(*order);
    return;
  }
  if (next.id == order->id) {
    *order = next;
    account_for(*order, 1);
    return;
  }
  erase(*order);
  if (Order* const slot = free_slot(next.id)) {
    *slot = next;
    slot->used = true;
    ++open_;
    account_for(*slot, 1);
  }
}

void AccountRisk::replace_refused(std::uint64_t original) {
  Order* const order = find(original);
  if (order == nullptr || !order->replacing) {
    return;
  }
  account_for(*order, -1);
  order->replacing = false;
  account_for(*order, 1);
}

void AccountRisk::filled(std::uint64_t client_order_id, std::int64_t quantity, std::int64_t price) {
  Order* const order = find(client_order_id);
  if (order == nullptr || quantity <= 0) {
    return;
  }
  account_for(*order, -1);
  order->filled += quantity;
  Position& position = position_of(order->symbol);
  if (order->buy) {
    cash_ -= price * quantity;
    position.quantity += quantity;
  } else {
    cash_ += price * quantity;
    position.quantity -= quantity;
  }
  // While a replacement is on its way the order stays, whatever is left of it:
  // the engine's answer says what it is then.
  if (leaves(order->quantity, order->filled) == 0 && !order->replacing) {
    erase(*order);
    return;
  }
  account_for(*order, 1);
}

void AccountRisk::closed(std::uint64_t client_order_id) {
  if (Order* const order = find(client_order_id)) {
    account_for(*order, -1);
    erase(*order);
  }
}

void AccountRisk::restated(std::uint64_t client_order_id, std::int64_t reserve_price,
                           std::int64_t left) {
  Order* const order = find(client_order_id);
  if (order == nullptr) {
    return;
  }
  account_for(*order, -1);
  order->reserve_price = reserve_price;
  order->quantity = order->filled + std::max<std::int64_t>(left, 0);
  if (left <= 0 && !order->replacing) {
    erase(*order);
    return;
  }
  account_for(*order, 1);
}

std::int64_t AccountRisk::position(SymbolKey symbol) const noexcept {
  const Position* const held = position_if(symbol);
  return held != nullptr ? held->quantity : 0;
}

std::int64_t AccountRisk::reserved_shares(SymbolKey symbol) const noexcept {
  const Position* const held = position_if(symbol);
  return held != nullptr ? held->reserved : 0;
}

bool AccountRisk::is_open(std::uint64_t client_order_id) const noexcept {
  return find(client_order_id) != nullptr;
}

bool AccountRisk::consistent() const noexcept {
  Money cash = 0;
  std::size_t open = 0;
  std::vector<Position> shares = positions_;
  for (Position& position : shares) {
    position.reserved = 0;
  }
  for (const Order& order : orders_) {
    if (!order.used) {
      continue;
    }
    ++open;
    if (order.buy) {
      cash += set_aside(order);
      continue;
    }
    for (Position& position : shares) {
      if (position.symbol == order.symbol) {
        position.reserved += set_aside(order);
      }
    }
  }
  if (cash != reserved_cash_ || open != open_ || reserved_cash_ < 0 || reserved_cash_ > cash_) {
    return false;
  }
  for (std::size_t i = 0; i < shares.size(); ++i) {
    if (shares[i].reserved != positions_[i].reserved || positions_[i].reserved < 0 ||
        positions_[i].reserved > positions_[i].quantity) {
      return false;
    }
  }
  return true;
}

}  // namespace dse::gateway
