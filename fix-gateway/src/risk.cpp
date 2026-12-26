#include "dse/gateway/risk.hpp"

#include <algorithm>

#include "dse/common/cost.hpp"

namespace dse::gateway {

namespace {

std::int64_t leaves(std::int64_t quantity, std::int64_t filled) noexcept {
  return std::max<std::int64_t>(quantity - filled, 0);
}

}  // namespace

AccountRisk::AccountRisk(Money cash, std::span<const Holding> holdings, const RiskLimits& limits)
    : limits_(limits), cash_(cash), orders_(limits.max_open_orders) {
  positions_.reserve(std::max<std::size_t>(holdings.size() * 2, 64));
  for (const Holding& holding : holdings) {
    positions_.push_back({.symbol = holding.symbol,
                          .quantity = holding.quantity,
                          .reserved = 0,
                          .cost = holding.cost});
  }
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
  if (terms.client_order_id == 0 || orders_.find(terms.client_order_id) != nullptr) {
    return wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID;
  }
  if (orders_.full()) {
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
  adopt(terms, 0);
  return wire::RejectReason::NONE;
}

void AccountRisk::adopt(const OrderTerms& terms, std::int64_t filled) {
  if (const Order* const order =
          orders_.insert(terms.client_order_id, Order{.id = terms.client_order_id,
                                                      .symbol = terms.symbol,
                                                      .buy = terms.buy,
                                                      .quantity = terms.quantity,
                                                      .filled = filled,
                                                      .reserve_price = terms.reserve_price})) {
    account_for(*order, 1);
  }
}

wire::RejectReason AccountRisk::replace(std::uint64_t original, const OrderTerms& replacement) {
  Order* const order = orders_.find(original);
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
  if (replacement.client_order_id == 0 || (replacement.client_order_id != original &&
                                           orders_.find(replacement.client_order_id) != nullptr)) {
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

void AccountRisk::reset_to(Money cash, std::span<const Holding> holdings) {
  cash_ = cash;
  for (Position& position : positions_) {
    position.quantity = 0;
    position.cost = 0;
  }
  for (const Holding& holding : holdings) {
    Position& position = position_of(holding.symbol);
    position.quantity = holding.quantity;
    position.cost = holding.cost;
  }
}

void AccountRisk::replaced(std::uint64_t original) {
  Order* const order = orders_.find(original);
  if (order == nullptr || !order->replacing) {
    return;
  }
  account_for(*order, -1);
  order->replacing = false;
  account_for(*order, 1);
  became(original, {.client_order_id = order->new_id,
                    .quantity = order->new_quantity,
                    .reserve_price = order->new_reserve_price});
}

void AccountRisk::became(std::uint64_t original, const OrderTerms& now_is) {
  Order* const order = orders_.find(original);
  if (order == nullptr) {
    return;
  }
  account_for(*order, -1);
  Order next = *order;
  next.id = now_is.client_order_id;
  next.quantity = now_is.quantity;
  next.reserve_price = now_is.reserve_price;
  orders_.erase(original);
  // Replaced down to what had already filled, nothing is left open.
  if (leaves(next.quantity, next.filled) != 0 || next.replacing) {
    if (const Order* const now = orders_.insert(next.id, next)) {
      account_for(*now, 1);
    }
  }
}

void AccountRisk::replace_refused(std::uint64_t original) {
  Order* const order = orders_.find(original);
  if (order == nullptr || !order->replacing) {
    return;
  }
  account_for(*order, -1);
  order->replacing = false;
  if (leaves(order->quantity, order->filled) == 0) {
    orders_.erase(original);  // it was kept for the answer alone
    return;
  }
  account_for(*order, 1);
}

void AccountRisk::moved(SymbolKey symbol, std::int64_t shares, std::int64_t price) {
  Position& position = position_of(symbol);
  cash_ -= price * shares;
  position.cost = cost_after(position.quantity, position.cost, shares, price);
  position.quantity += shares;
}

void AccountRisk::filled(std::uint64_t client_order_id, std::int64_t quantity, std::int64_t price,
                         bool counted) {
  Order* const order = orders_.find(client_order_id);
  if (order == nullptr || quantity <= 0) {
    return;
  }
  account_for(*order, -1);
  order->filled += quantity;
  if (!counted) {
    moved(order->symbol, order->buy ? quantity : -quantity, price);
  }
  // While a replacement is on its way the order stays, whatever is left of it:
  // the engine's answer says what it is then.
  if (leaves(order->quantity, order->filled) == 0 && !order->replacing) {
    orders_.erase(client_order_id);
    return;
  }
  account_for(*order, 1);
}

void AccountRisk::closed(std::uint64_t client_order_id) {
  if (Order* const order = orders_.find(client_order_id)) {
    account_for(*order, -1);
    orders_.erase(client_order_id);
  }
}

void AccountRisk::restated(std::uint64_t client_order_id, std::int64_t reserve_price,
                           std::int64_t left) {
  Order* const order = orders_.find(client_order_id);
  if (order == nullptr) {
    return;
  }
  account_for(*order, -1);
  order->reserve_price = reserve_price;
  order->quantity = order->filled + std::max<std::int64_t>(left, 0);
  if (left <= 0 && !order->replacing) {
    orders_.erase(client_order_id);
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
  return orders_.find(client_order_id) != nullptr;
}

bool AccountRisk::consistent() const noexcept {
  Money cash = 0;
  std::vector<Position> shares = positions_;
  for (Position& position : shares) {
    position.reserved = 0;
  }
  orders_.for_each([&](std::uint64_t, const Order& order) {
    if (order.buy) {
      cash += set_aside(order);
      return;
    }
    for (Position& position : shares) {
      if (position.symbol == order.symbol) {
        position.reserved += set_aside(order);
      }
    }
  });
  if (cash != reserved_cash_ || reserved_cash_ < 0 || reserved_cash_ > cash_) {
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
