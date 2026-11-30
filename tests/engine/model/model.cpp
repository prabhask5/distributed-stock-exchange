#include "model.hpp"

#include <algorithm>

namespace dse::engine::test {

namespace {

constexpr unsigned kOrderNumberBits = 48;

bool is_stop(OrderType type) { return type == OrderType::stop || type == OrderType::stop_limit; }
bool has_limit(OrderType type) { return type == OrderType::limit || type == OrderType::stop_limit; }

}  // namespace

Model::Model(std::uint16_t market_id, std::span<const Instrument> instruments)
    : market_id_(market_id) {
  for (const Instrument& instrument : instruments) {
    books_.push_back(Book{.instrument = instrument});
    books_.back().statistics.symbol = instrument.symbol;
  }
}

void Model::process(const Input& input) {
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
      break;
  }
}

// --- the rules -------------------------------------------------------------------

void Model::new_order(const Input& input) {
  Book* const book = find_book(input.symbol);
  RejectReason reason = RejectReason::none;
  if (book == nullptr) {
    reason = RejectReason::unknown_symbol;
  } else if (input.quantity < 1 || input.quantity > kMaxQuantity) {
    reason = RejectReason::invalid_quantity;
  } else if ((has_limit(input.type) && !valid_price(book->instrument, input.price)) ||
             (is_stop(input.type) && !valid_price(book->instrument, input.stop_price))) {
    reason = RejectReason::invalid_price_increment;
  } else if (input.time_in_force == TimeInForce::at_the_open ||
             input.time_in_force == TimeInForce::at_the_close) {
    reason = RejectReason::tif_not_valid_in_phase;
  } else if (client_id_in_use(input.gateway_id, input.client_order_id, 0)) {
    reason = RejectReason::duplicate_client_order_id;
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

  Order order;
  order.order_id = (std::uint64_t{market_id_} << kOrderNumberBits) | ++orders_accepted_;
  order.account_id = input.account_id;
  order.gateway_id = input.gateway_id;
  order.client_order_id = input.client_order_id;
  order.side = input.side;
  order.type = input.type;
  order.time_in_force = input.time_in_force;
  order.self_trade_prevention = input.self_trade_prevention == SelfTradePrevention::account_default
                                    ? SelfTradePrevention::cancel_newest
                                    : input.self_trade_prevention;
  order.all_or_none = input.all_or_none;
  order.limit_price = has_limit(input.type) ? input.price : 0;
  order.stop_price = is_stop(input.type) ? input.stop_price : 0;
  order.quantity = input.quantity;
  order.leaves = input.quantity;
  order.waiting = is_stop(input.type);
  order.queued = ++queue_stamp_;
  book->orders.emplace(order.order_id, order);
  emit(describe(*book, order, ExecType::order_accepted, order.client_order_id, 0));

  if (!order.waiting) {
    enter(*book, order.order_id);
  } else if (book->has_traded && stop_reached(order, book->statistics.last)) {
    book->orders.at(order.order_id).waiting = false;
    enter(*book, order.order_id);
  }
  finish(*book);
}

void Model::cancel(const Input& input) {
  Book* book = nullptr;
  RejectReason reason = RejectReason::none;
  const Order* const order = find_order(input, book, reason);
  if (order == nullptr) {
    refuse(input, reason);
    return;
  }
  close(*book, order->order_id, input);
  finish(*book);
}

void Model::replace(const Input& input) {
  Book* book = nullptr;
  RejectReason reason = RejectReason::none;
  Order* const order = find_order(input, book, reason);
  if (order == nullptr) {
    refuse(input, reason);
    return;
  }
  const Price limit_price = has_limit(order->type) ? input.price : 0;
  const Price stop_price = order->waiting ? input.stop_price : order->stop_price;
  if (input.quantity < 1 || input.quantity > kMaxQuantity) {
    refuse(input, RejectReason::invalid_quantity);
    return;
  }
  if ((has_limit(order->type) && !valid_price(book->instrument, limit_price)) ||
      (order->waiting && !valid_price(book->instrument, stop_price))) {
    refuse(input, RejectReason::invalid_price_increment);
    return;
  }
  if (client_id_in_use(input.gateway_id, input.client_order_id, order->order_id)) {
    refuse(input, RejectReason::duplicate_client_order_id);
    return;
  }
  if (input.quantity <= order->filled) {
    close(*book, order->order_id, input);
    finish(*book);
    return;
  }

  const std::uint64_t replaced_id = order->client_order_id;
  const Price old_price = order->limit_price;
  const Quantity leaves = input.quantity - order->filled;
  const bool keeps_priority = limit_price == order->limit_price &&
                              stop_price == order->stop_price && leaves <= order->leaves;
  const bool smaller = leaves < order->leaves;
  order->gateway_id = input.gateway_id;
  order->client_order_id = input.client_order_id;
  order->quantity = input.quantity;
  order->leaves = leaves;
  order->limit_price = limit_price;
  order->stop_price = stop_price;
  emit(describe(*book, *order, ExecType::replaced, input.client_order_id, replaced_id));
  if (keeps_priority) {
    if (smaller && !order->waiting) {
      emit_level(*book, order->side, order->limit_price);
    }
  } else {
    // To the back of the queue, as if it arrived now. Until it is back in the
    // book it is not part of its old level.
    order->queued = ++queue_stamp_;
    if (order->waiting) {
      if (book->has_traded && stop_reached(*order, book->statistics.last)) {
        order->waiting = false;
        enter(*book, order->order_id);
      }
    } else {
      const std::uint64_t order_id = order->order_id;
      Order moving = *order;
      book->orders.erase(order_id);
      emit_level(*book, moving.side, old_price);
      book->orders.emplace(order_id, moving);
      enter(*book, order_id);
    }
  }
  finish(*book);
}

void Model::mass_cancel(const Input& input) {
  Book* only = nullptr;
  if (input.scope == MassCancelScope::symbol_orders) {
    only = find_book(input.symbol);
    if (only == nullptr) {
      refuse(input, RejectReason::unknown_symbol);
      return;
    }
  }
  // The account's orders, oldest first: across books, by order id.
  std::vector<std::pair<std::uint64_t, Book*>> mine;
  for (Book& book : books_) {
    if (only != nullptr && only != &book) {
      continue;
    }
    for (const auto& [order_id, order] : book.orders) {
      if (order.account_id == input.account_id) {
        mine.emplace_back(order_id, &book);
      }
    }
  }
  std::ranges::sort(mine);
  for (const auto& [order_id, book] : mine) {
    close(*book, order_id, input);
  }
  Report done = answer(input);
  done.exec_type = ExecType::mass_cancel_done;
  done.order_status = OrderStatus::closed_canceled;
  done.affected_orders = static_cast<std::uint32_t>(mine.size());
  emit(done);
}

void Model::enter(Book& book, std::uint64_t order_id) {
  const Order entering = book.orders.at(order_id);
  const bool at_market = entering.type == OrderType::market || entering.type == OrderType::stop;
  const bool all_or_nothing =
      entering.all_or_none || entering.time_in_force == TimeInForce::fill_or_kill;

  Outcome outcome = Outcome::left_over;
  bool goes_ahead = true;
  if (all_or_nothing) {
    // Try it on a copy of the book: it happens only if it would fill completely.
    Model trial = *this;
    trial.silent_ = true;
    Book& trial_book = trial.books_.at(static_cast<std::size_t>(&book - books_.data()));
    goes_ahead = trial.sweep(trial_book, order_id) == Outcome::filled;
  }
  if (goes_ahead) {
    outcome = sweep(book, order_id);
  }
  if (outcome != Outcome::left_over) {
    return;
  }
  const bool may_rest = !at_market && entering.time_in_force != TimeInForce::immediate_or_cancel &&
                        entering.time_in_force != TimeInForce::fill_or_kill;
  if (may_rest) {
    emit_level(book, entering.side, entering.limit_price);
  } else {
    const Order& order = book.orders.at(order_id);
    emit(describe(book, order, ExecType::canceled, order.client_order_id, 0));
    book.orders.erase(order_id);
  }
}

Model::Outcome Model::sweep(Book& book, std::uint64_t order_id) {
  // The incoming order is in `book.orders` but is not resting: it is skipped below.
  const bool at_market = book.orders.at(order_id).type == OrderType::market ||
                         book.orders.at(order_id).type == OrderType::stop;
  const Side side = book.orders.at(order_id).side;
  const std::vector<std::uint64_t> others = resting(book, opposite(side));

  Price level_price = 0;
  bool level_changed = false;
  const auto leave_level = [&] {
    if (level_changed) {
      emit_level(book, opposite(side), level_price);
      level_changed = false;
    }
  };

  for (const std::uint64_t other_id : others) {
    Order& order = book.orders.at(order_id);
    Order& other = book.orders.at(other_id);
    if (order.leaves == 0) {
      break;
    }
    if (!at_market && (side == Side::buy ? other.limit_price > order.limit_price
                                         : other.limit_price < order.limit_price)) {
      break;
    }
    if (other.limit_price != level_price) {
      leave_level();
      level_price = other.limit_price;
    }

    if (other.account_id == order.account_id) {
      // An order that must fill completely cannot when it meets its own account's
      // order, unless its instruction is to cancel that one and go on.
      if (silent_ && order.self_trade_prevention != SelfTradePrevention::cancel_oldest) {
        return Outcome::cancelled;
      }
      switch (order.self_trade_prevention) {
        case SelfTradePrevention::cancel_oldest:
          emit(describe(book, other, ExecType::canceled, other.client_order_id, 0));
          book.orders.erase(other_id);
          level_changed = true;
          continue;
        case SelfTradePrevention::cancel_both:
          emit(describe(book, other, ExecType::canceled, other.client_order_id, 0));
          book.orders.erase(other_id);
          level_changed = true;
          break;
        case SelfTradePrevention::decrement_and_cancel: {
          const Quantity less = std::min(order.leaves, other.leaves);
          other.leaves -= less;
          other.quantity -= less;
          order.leaves -= less;
          order.quantity -= less;
          level_changed = true;
          if (other.leaves == 0) {
            emit(describe(book, other, ExecType::canceled, other.client_order_id, 0));
            book.orders.erase(other_id);
          } else {
            emit(describe(book, other, ExecType::restated, other.client_order_id, 0));
          }
          if (order.leaves > 0) {
            emit(describe(book, order, ExecType::restated, order.client_order_id, 0));
            continue;
          }
          break;
        }
        case SelfTradePrevention::account_default:
        case SelfTradePrevention::cancel_newest:
          break;
      }
      // The incoming order is cancelled.
      leave_level();
      emit(describe(book, order, ExecType::canceled, order.client_order_id, 0));
      book.orders.erase(order_id);
      return Outcome::cancelled;
    }

    if (other.all_or_none && other.leaves > order.leaves) {
      continue;
    }

    const Quantity quantity = std::min(order.leaves, other.leaves);
    const Price price = other.limit_price;
    for (Order* const party : {&other, &order}) {
      party->leaves -= quantity;
      party->filled += quantity;
      party->notional += price * quantity;
    }
    level_changed = true;
    const std::uint64_t trade_id = ++trades_;
    Report passive = describe(book, other, ExecType::trade, other.client_order_id, 0);
    passive.trade_id = trade_id;
    passive.last_price = price;
    passive.last_quantity = quantity;
    emit(passive);
    Report active = describe(book, order, ExecType::trade, order.client_order_id, 0);
    active.trade_id = trade_id;
    active.last_price = price;
    active.last_quantity = quantity;
    active.aggressor = true;
    emit(active);
    if (!silent_) {
      outputs_.emplace_back(Trade{.symbol = book.instrument.symbol,
                                  .trade_id = trade_id,
                                  .price = price,
                                  .quantity = quantity,
                                  .aggressor = side});
    }

    Statistics& statistics = book.statistics;
    if (!book.has_traded) {
      book.has_traded = true;
      statistics.open = statistics.high = statistics.low = price;
    }
    statistics.high = std::max(statistics.high, price);
    statistics.low = std::min(statistics.low, price);
    statistics.last = price;
    statistics.volume += quantity;
    statistics.notional += price * quantity;
    book.unchecked_trades.push_back(price);
    book.traded_this_input = true;

    if (other.leaves == 0) {
      book.orders.erase(other_id);
    }
  }
  leave_level();
  if (book.orders.at(order_id).leaves == 0) {
    book.orders.erase(order_id);
    return Outcome::filled;
  }
  return Outcome::left_over;
}

void Model::finish(Book& book) {
  while (!book.unchecked_trades.empty()) {
    const Price highest = std::ranges::max(book.unchecked_trades);
    const Price lowest = std::ranges::min(book.unchecked_trades);
    book.unchecked_trades.clear();

    // Buy stops reached by the highest trade, from the lowest stop price; then
    // sell stops reached by the lowest trade, from the highest stop price.
    std::vector<const Order*> buys;
    std::vector<const Order*> sells;
    for (const auto& [order_id, order] : book.orders) {
      if (!order.waiting) {
        continue;
      }
      if (order.side == Side::buy && order.stop_price <= highest) {
        buys.push_back(&order);
      } else if (order.side == Side::sell && order.stop_price >= lowest) {
        sells.push_back(&order);
      }
    }
    std::ranges::sort(buys, [](const Order* a, const Order* b) {
      return std::pair(a->stop_price, a->queued) < std::pair(b->stop_price, b->queued);
    });
    std::ranges::sort(sells, [](const Order* a, const Order* b) {
      return std::pair(-a->stop_price, a->queued) < std::pair(-b->stop_price, b->queued);
    });
    std::vector<std::uint64_t> triggered;
    triggered.reserve(buys.size() + sells.size());
    for (const Order* order : buys) {
      triggered.push_back(order->order_id);
    }
    for (const Order* order : sells) {
      triggered.push_back(order->order_id);
    }
    // Triggered together, so none of them is a waiting stop any more when the first enters.
    for (const std::uint64_t order_id : triggered) {
      book.orders.at(order_id).waiting = false;
      book.orders.at(order_id).queued = 0;
    }
    for (const std::uint64_t order_id : triggered) {
      book.orders.at(order_id).queued = ++queue_stamp_;
      enter(book, order_id);
    }
  }
  if (book.traded_this_input) {
    book.traded_this_input = false;
    if (!silent_) {
      outputs_.emplace_back(book.statistics);
    }
  }
}

// --- helpers ---------------------------------------------------------------------

Model::Book* Model::find_book(Symbol symbol) {
  for (Book& book : books_) {
    if (book.instrument.symbol == symbol) {
      return &book;
    }
  }
  return nullptr;
}

Model::Order* Model::find_order(const Input& input, Book*& book, RejectReason& reason) {
  reason = RejectReason::unknown_order;
  for (Book& candidate : books_) {
    for (auto& [order_id, order] : candidate.orders) {
      const bool named = input.order_id != 0
                             ? order_id == input.order_id
                             : order.gateway_id == input.gateway_id &&
                                   order.client_order_id == input.original_client_order_id;
      if (!named) {
        continue;
      }
      if (order.account_id != input.account_id || candidate.instrument.symbol != input.symbol) {
        return nullptr;
      }
      book = &candidate;
      return &order;
    }
  }
  const std::uint64_t number = input.order_id & ((std::uint64_t{1} << kOrderNumberBits) - 1);
  if (input.order_id != 0 && (input.order_id >> kOrderNumberBits) == market_id_ && number >= 1 &&
      number <= orders_accepted_) {
    reason = RejectReason::too_late_to_cancel;
  }
  return nullptr;
}

bool Model::client_id_in_use(std::uint64_t gateway_id, std::uint64_t client_order_id,
                             std::uint64_t except_order_id) const {
  for (const Book& book : books_) {
    for (const auto& [order_id, order] : book.orders) {
      if (order_id != except_order_id && order.gateway_id == gateway_id &&
          order.client_order_id == client_order_id) {
        return true;
      }
    }
  }
  return false;
}

std::vector<std::uint64_t> Model::resting(const Book& book, Side side) {
  std::vector<const Order*> found;
  for (const auto& [order_id, order] : book.orders) {
    // `queued` 0 marks a triggered stop that has not entered yet.
    if (order.side == side && !order.waiting && order.queued != 0 && order.leaves > 0 &&
        order.type != OrderType::market && order.type != OrderType::stop) {
      found.push_back(&order);
    }
  }
  std::ranges::sort(found, [side](const Order* a, const Order* b) {
    const Price better_a = side == Side::buy ? -a->limit_price : a->limit_price;
    const Price better_b = side == Side::buy ? -b->limit_price : b->limit_price;
    return std::pair(better_a, a->queued) < std::pair(better_b, b->queued);
  });
  std::vector<std::uint64_t> ids;
  ids.reserve(found.size());
  for (const Order* order : found) {
    ids.push_back(order->order_id);
  }
  return ids;
}

bool Model::valid_price(const Instrument& instrument, Price price) {
  if (price <= 0 || price > kMaxPrice) {
    return false;
  }
  TickRule rule = instrument.tick_table.at(0);
  for (std::size_t i = 1; i < instrument.tick_rules; ++i) {
    if (price >= instrument.tick_table.at(i).from_price) {
      rule = instrument.tick_table.at(i);
    }
  }
  return (price - rule.from_price) % rule.tick == 0;
}

bool Model::stop_reached(const Order& order, Price last) {
  return order.side == Side::buy ? last >= order.stop_price : last <= order.stop_price;
}

void Model::emit(Report report) {
  if (silent_) {
    return;
  }
  report.exec_id = ++reports_;
  outputs_.emplace_back(report);
}

void Model::emit_level(const Book& book, Side side, Price price) {
  if (silent_) {
    return;
  }
  LevelUpdate level{.symbol = book.instrument.symbol, .price = price, .side = side};
  for (const std::uint64_t order_id : resting(book, side)) {
    const Order& order = book.orders.at(order_id);
    if (order.limit_price == price) {
      level.quantity += order.leaves;
      ++level.order_count;
    }
  }
  outputs_.emplace_back(level);
}

void Model::close(Book& book, std::uint64_t order_id, const Input& request) {
  const Order order = book.orders.at(order_id);
  // The answer goes to the gateway that asked, whichever gateway the order came through.
  Report report =
      describe(book, order, ExecType::canceled, request.client_order_id, order.client_order_id);
  report.gateway_id = request.gateway_id;
  emit(report);
  book.orders.erase(order_id);
  if (!order.waiting) {
    emit_level(book, order.side, order.limit_price);
  }
}

Report Model::describe(const Book& book, const Order& order, ExecType exec_type,
                       std::uint64_t request_id, std::uint64_t original) {
  Report report;
  report.gateway_id = order.gateway_id;
  report.account_id = order.account_id;
  report.client_order_id = request_id;
  report.original_client_order_id = original;
  report.order_id = order.order_id;
  report.symbol = book.instrument.symbol;
  report.price = order.limit_price;
  report.stop_price = order.stop_price;
  report.quantity = order.quantity;
  report.cumulative_quantity = order.filled;
  report.cumulative_notional = order.notional;
  report.side = order.side;
  report.type = order.type;
  report.time_in_force = order.time_in_force;
  report.exec_type = exec_type;
  if (exec_type == ExecType::canceled) {
    report.order_status = OrderStatus::closed_canceled;
  } else {
    report.leaves_quantity = order.leaves;
    report.order_status = order.leaves == 0  ? OrderStatus::filled
                          : order.filled > 0 ? OrderStatus::partially_filled
                                             : OrderStatus::open;
  }
  return report;
}

Report Model::answer(const Input& input) {
  Report report;
  report.gateway_id = input.gateway_id;
  report.account_id = input.account_id;
  report.client_order_id = input.client_order_id;
  report.original_client_order_id = input.original_client_order_id;
  report.order_id = input.order_id;
  report.symbol = input.symbol;
  return report;
}

void Model::refuse(const Input& input, RejectReason reason) {
  Report report = answer(input);
  report.exec_type = ExecType::cancel_rejected;
  report.order_status = OrderStatus::closed_rejected;
  report.reject_reason = reason;
  emit(report);
}

}  // namespace dse::engine::test
