#include "model.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <tuple>

namespace dse::engine::test {

namespace {

constexpr unsigned kOrderNumberBits = 48;

// The times of § Market rules, in seconds of a session of 6 h 30 min.
constexpr std::int64_t kSession = 23'400;
constexpr std::int64_t kFifteenMinutes = 900;
constexpr std::int64_t kTwentyFiveMinutes = 1'500;
constexpr std::int64_t kFiveMinutes = 300;

bool is_stop(OrderType type) { return type == OrderType::stop || type == OrderType::stop_limit; }
bool has_limit(OrderType type) { return type == OrderType::limit || type == OrderType::stop_limit; }

}  // namespace

Model::Model(std::uint16_t market_id, std::span<const Instrument> instruments,
             const Schedule& schedule, std::uint32_t max_gtc_days)
    : market_id_(market_id), schedule_(schedule), max_gtc_days_(max_gtc_days) {
  for (const Instrument& instrument : instruments) {
    books_.push_back(Book{.instrument = instrument});
    books_.back().statistics.symbol = instrument.symbol;
    books_.back().statistics.previous_close = instrument.reference_price;
    books_.back().statistics.reference_price = instrument.reference_price;
    set_bands(books_.back());
    books_.back().bands_moved = false;
  }
}

void Model::process(const Input& input) {
  now_ = input.timestamp;
  if (!started_) {
    // The first input starts the market in the phase its schedule puts that moment in.
    started_ = true;
    enter_phase(phase_at(schedule_, now_));
    finish_all();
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
      timer(input);
      break;
    case InputKind::admin:
      admin(input);
      break;
    case InputKind::take_orders:
      take_orders(input);
      break;
  }
}

// --- price bands, limit state, pauses and halts -----------------------------------

std::int64_t Model::wall(std::int64_t session_seconds) const {
  return session_seconds * (schedule_.continuous_seconds + schedule_.closing_call_seconds) *
         kNanosecondsPerSecond / kSession;
}

bool Model::trading(const Book& book) const {
  return phase_ == Phase::continuous && book.halt == HaltReason::not_halted;
}

void Model::set_width() {
  // Narrow from 15 session-minutes after the scheduled start of continuous
  // trading until 25 before its end; wide the rest of the time.
  const std::int64_t narrow = window_.begin + wall(kFifteenMinutes);
  const std::int64_t widen = window_.end - wall(kTwentyFiveMinutes);
  doubled_ = phase_ != Phase::continuous || now_ < narrow || now_ >= widen;
  for (Book& book : books_) {
    set_bands(book);
  }
}

void Model::set_bands(Book& book) const {
  const Price reference = book.statistics.reference_price;
  Price width = 0;
  if (book.band_percent != 0) {
    width = reference * book.band_percent / 10'000;
  } else if (reference > 30'000) {
    width = book.instrument.tier == 2 ? reference / 10 : reference / 20;
  } else if (reference >= 7'500) {
    width = reference / 5;
  } else {
    width = std::min<Price>(reference * 3 / 4, 1'500);
  }
  if (doubled_) {
    width += width;
  }
  // The valid prices nearest the edges, inside them.
  Price lower = std::max<Price>(reference - width, 1);
  while (!valid_price(book.instrument, lower)) {
    ++lower;
  }
  Price upper = std::min(reference + width, kMaxPrice);
  while (upper > lower && !valid_price(book.instrument, upper)) {
    --upper;
  }
  if (lower != book.statistics.lower_band || upper != book.statistics.upper_band) {
    book.statistics.lower_band = lower;
    book.statistics.upper_band = upper;
    book.bands_moved = true;
  }
}

void Model::record_trade(Book& book, Price price, Quantity quantity) {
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
  book.trades.emplace_back(now_, price);
}

void Model::follow(Book& book) {
  // The mean of the trades in this ten-session-second step of the clock and the 29 before it.
  const std::int64_t step = std::max<std::int64_t>(1, wall(10));
  std::int64_t sum = 0;
  std::int64_t count = 0;
  for (const auto& [time, price] : book.trades) {
    if (time / step > (now_ / step) - 30) {
      sum += price;
      ++count;
    }
  }
  if (count == 0) {
    return;
  }
  const Price mean = sum / count;
  const Price reference = book.statistics.reference_price;
  if (std::max(mean, reference) - std::min(mean, reference) >= (reference + 99) / 100) {
    book.statistics.reference_price = mean;
    set_bands(book);
  }
}

void Model::conform(Book& book) {
  for (const Side side : {Side::buy, Side::sell}) {
    const Price band = side == Side::buy ? book.statistics.upper_band : book.statistics.lower_band;
    std::vector<std::uint64_t> beyond;
    std::vector<Price> levels;
    for (const std::uint64_t order_id : resting(book, side)) {
      const Order& order = book.orders.at(order_id);
      if (side == Side::buy ? order.limit_price > band : order.limit_price < band) {
        beyond.push_back(order_id);
        if (levels.empty() || levels.back() != order.limit_price) {
          levels.push_back(order.limit_price);
        }
      }
    }
    for (const std::uint64_t order_id : beyond) {
      book.orders.at(order_id).resting = false;
    }
    for (const Price price : levels) {
      emit_level(book, side, price);
    }
    for (const std::uint64_t order_id : beyond) {
      Order& order = book.orders.at(order_id);
      order.limit_price = band;
      order.queued = ++queue_stamp_;
      order.resting = true;
      emit(describe(book, order, ExecType::restated, order.client_order_id, 0));
    }
    if (!beyond.empty()) {
      emit_level(book, side, band);
    }
  }
}

void Model::watch(Book& book) {
  bool at_a_band = false;
  if (trading(book)) {
    const std::vector<std::uint64_t> bids = resting(book, Side::buy);
    const std::vector<std::uint64_t> asks = resting(book, Side::sell);
    at_a_band =
        (!bids.empty() && book.orders.at(bids.front()).limit_price == book.statistics.upper_band) ||
        (!asks.empty() && book.orders.at(asks.front()).limit_price == book.statistics.lower_band);
  }
  if (at_a_band == (book.statistics.limit_state != 0)) {
    return;
  }
  book.statistics.limit_state = at_a_band ? 1 : 0;
  book.tell = true;
  if (at_a_band) {
    ++book.generation;
    outputs_.emplace_back(TimerRequest{.due = now_ + wall(15),
                                       .timer_id = symbol_timer(book, TimerKind::limit_state),
                                       .market_id = market_id_});
  }
}

std::uint64_t Model::symbol_timer(const Book& book, TimerKind kind) const {
  return timer_id(kind, static_cast<std::uint16_t>(&book - books_.data()), book.generation);
}

void Model::pause(Book& book, HaltReason reason, std::int64_t due) {
  book.halt = reason;
  book.halt_due = due;
  ++book.generation;
  if (book.statistics.limit_state != 0) {
    book.statistics.limit_state = 0;
    book.tell = true;
  }
  outputs_.emplace_back(
      HaltUpdate{.symbol = book.instrument.symbol, .scheduled_reopen = due, .reason = reason});
  if (reason == HaltReason::limit_state_pause) {
    outputs_.emplace_back(TimerRequest{
        .due = due, .timer_id = symbol_timer(book, TimerKind::reopen), .market_id = market_id_});
  }
  if (phase_ == Phase::continuous) {
    book.published = Indicative{.symbol = book.instrument.symbol};
    arm_symbol_indicative(book);
  }
}

void Model::arm_symbol_indicative(const Book& book) {
  const std::int64_t next = now_ + kNanosecondsPerSecond;
  if (book.halt == HaltReason::administrative || next < book.halt_due) {
    outputs_.emplace_back(TimerRequest{.due = next,
                                       .timer_id = symbol_timer(book, TimerKind::symbol_indicative),
                                       .market_id = market_id_});
  }
}

void Model::resume(Book& book) {
  book.halt = HaltReason::not_halted;
  book.halt_due = 0;
  ++book.generation;
  outputs_.emplace_back(HaltUpdate{.symbol = book.instrument.symbol});
}

void Model::reopen(Book& book) {
  if (phase_ == Phase::continuous) {
    cross(book, Cross::reopening);
  }
  resume(book);
  finish(book);
}

void Model::publish_indicative(Book& book, Cross kind) {
  const Indicative indicative = work_out(book, kind);
  if (book.published != indicative) {
    book.published = indicative;
    outputs_.emplace_back(indicative);
  }
}

void Model::admin(const Input& input) {
  Book* const book = find_book(input.symbol);
  switch (input.admin_action) {
    case AdminAction::halt_symbol:
    case AdminAction::halt_market:
      for (Book& each : books_) {
        const bool meant = input.admin_action == AdminAction::halt_market || &each == book;
        if (meant && each.halt != HaltReason::administrative) {
          pause(each, HaltReason::administrative, 0);
          finish(each);
        }
      }
      break;
    case AdminAction::resume_symbol:
    case AdminAction::resume_market:
      for (Book& each : books_) {
        const bool meant = input.admin_action == AdminAction::resume_market || &each == book;
        if (meant && each.halt == HaltReason::administrative) {
          reopen(each);
        }
      }
      break;
    case AdminAction::set_band_percent:
      if (book != nullptr && input.quantity >= 0 && input.quantity <= 5'000) {
        book->band_percent = input.quantity;
        set_bands(*book);
        finish(*book);
      }
      break;
    case AdminAction::cancel_account_orders: {
      // Every order of the account, oldest first, whatever it is.
      std::vector<std::pair<std::uint64_t, Book*>> theirs;
      for (Book& each : books_) {
        for (const auto& [order_id, order] : each.orders) {
          if (order.account_id == input.account_id) {
            theirs.emplace_back(order_id, &each);
          }
        }
      }
      std::ranges::sort(theirs);
      for (const auto& [order_id, where] : theirs) {
        const Order order = where->orders.at(order_id);
        emit(describe(*where, order, ExecType::canceled, order.client_order_id, 0));
        where->orders.erase(order_id);
        if (order.resting && order.terms != Terms::hidden && order.terms != Terms::midpoint) {
          emit_level(*where, order.side, order.limit_price);
        }
        finish(*where);
      }
      break;
    }
    case AdminAction::end_trading_day: {
      if (phase_ == Phase::closed) {
        break;
      }
      for (Book& each : books_) {
        cross(each, Cross::closing);
      }
      // Closed from now until the pre-open that would have followed this day's close.
      PhaseWindow closed = window_;
      while (closed.phase != Phase::closed) {
        closed = phase_at(schedule_, closed.end);
      }
      closed.begin = now_;
      enter_phase(closed);
      finish_all();
      end_day();
      break;
    }
  }
}

void Model::finish_all() {
  for (Book& book : books_) {
    finish(book);
  }
}

// --- the trading day -------------------------------------------------------------

bool Model::calling() const { return phase_ == Phase::pre_open || phase_ == Phase::closing_call; }

bool Model::past_cutoff() const {
  return phase_ == Phase::closing_call &&
         now_ >= window_.end - (schedule_.closing_cutoff_seconds * kNanosecondsPerSecond);
}

bool Model::locked_for_the_close(const Order& order) const {
  return order.time_in_force == TimeInForce::at_the_close && past_cutoff();
}

void Model::enter_phase(const PhaseWindow& window) {
  window_ = window;
  phase_ = window.phase;
  ++generation_;
  phase_due_ = phase_ == Phase::pre_open ? opening_cross_time(window, market_id_) : window.end;
  outputs_.emplace_back(PhaseUpdate{.symbol = {}, .scheduled_end = window.end, .phase = phase_});
  outputs_.emplace_back(TimerRequest{.due = phase_due_,
                                     .timer_id = timer_id(TimerKind::phase_end, 0, generation_),
                                     .market_id = market_id_});
  if (phase_ == Phase::continuous) {
    // The moments the bands narrow and widen again, if this continuous phase has both.
    const std::int64_t narrow = window_.begin + wall(kFifteenMinutes);
    const std::int64_t widen = window_.end - wall(kTwentyFiveMinutes);
    for (const std::int64_t due : {narrow, widen}) {
      if (narrow < widen && due > now_ && due < window_.end) {
        outputs_.emplace_back(TimerRequest{.due = due,
                                           .timer_id = timer_id(TimerKind::bands, 0, generation_),
                                           .market_id = market_id_});
      }
    }
  }
  set_width();
  for (Book& book : books_) {
    if (book.halt == HaltReason::limit_state_pause) {
      // A pause does not outlast continuous trading.
      resume(book);
    } else if (book.halt == HaltReason::administrative && phase_ == Phase::continuous) {
      book.published = Indicative{.symbol = book.instrument.symbol};
      arm_symbol_indicative(book);
    }
  }
  if (calling()) {
    for (Book& book : books_) {
      book.published = Indicative{.symbol = book.instrument.symbol};
    }
    arm_indicative();
  }
}

void Model::arm_indicative() {
  const std::int64_t next = now_ + kNanosecondsPerSecond;
  if (next < phase_due_) {
    outputs_.emplace_back(TimerRequest{.due = next,
                                       .timer_id = timer_id(TimerKind::indicative, 0, generation_),
                                       .market_id = market_id_});
  }
}

void Model::timer(const Input& input) {
  const std::uint64_t id = input.client_order_id;
  const TimerKind kind = timer_kind(id);
  if (kind == TimerKind::limit_state || kind == TimerKind::reopen ||
      kind == TimerKind::symbol_indicative) {
    if (timer_book(id) >= books_.size()) {
      return;
    }
    Book& book = books_.at(timer_book(id));
    if (timer_generation(id) != book.generation) {
      return;
    }
    if (kind == TimerKind::limit_state && book.statistics.limit_state != 0) {
      pause(book, HaltReason::limit_state_pause, now_ + wall(kFiveMinutes));
      finish(book);
    } else if (kind == TimerKind::reopen && book.halt == HaltReason::limit_state_pause) {
      reopen(book);
    } else if (kind == TimerKind::symbol_indicative && book.halt != HaltReason::not_halted &&
               phase_ == Phase::continuous) {
      publish_indicative(book, Cross::reopening);
      arm_symbol_indicative(book);
    }
    return;
  }
  if (kind == TimerKind::wake || timer_generation(id) != generation_) {
    return;
  }
  if (kind == TimerKind::indicative && calling()) {
    for (Book& book : books_) {
      if (book.halt == HaltReason::not_halted) {
        publish_indicative(book, phase_ == Phase::pre_open ? Cross::opening : Cross::closing);
      }
    }
    arm_indicative();
  } else if (kind == TimerKind::bands) {
    set_width();
    finish_all();
  } else if (kind == TimerKind::phase_end) {
    end_phases();
  }
}

void Model::end_phases() {
  // Every phase that has ended by now ends, in turn.
  while (now_ >= phase_due_) {
    const Phase ending = phase_;
    if (ending == Phase::pre_open || ending == Phase::closing_call) {
      for (Book& book : books_) {
        cross(book, ending == Phase::pre_open ? Cross::opening : Cross::closing);
      }
    }
    enter_phase(phase_at(schedule_, window_.end));
    finish_all();
    if (ending == Phase::closing_call) {
      end_day();
    }
  }
}

void Model::end_day() {
  ++session_;
  // The orders that do not outlive the day, oldest first.
  std::vector<std::pair<std::uint64_t, Book*>> expiring;
  for (Book& book : books_) {
    for (const auto& [order_id, order] : book.orders) {
      bool expires = true;
      if (order.time_in_force == TimeInForce::good_till_cancel) {
        expires = session_ - order.accepted_in_session >= max_gtc_days_;
      } else if (order.time_in_force == TimeInForce::good_till_date) {
        expires = order.expire_time <= now_;
      }
      if (expires) {
        expiring.emplace_back(order_id, &book);
      }
    }
    if (book.has_traded) {
      book.statistics.previous_close = book.statistics.last;
    }
    // The day's figures start over; the bands are around the previous close again.
    const Statistics fresh{.symbol = book.statistics.symbol,
                           .previous_close = book.statistics.previous_close,
                           .reference_price = book.statistics.previous_close,
                           .lower_band = book.statistics.lower_band,
                           .upper_band = book.statistics.upper_band,
                           .limit_state = book.statistics.limit_state};
    book.statistics = fresh;
    book.has_traded = false;
    book.trades.clear();
    set_bands(book);
    book.tell = true;
  }
  std::ranges::sort(expiring);
  for (const auto& [order_id, book] : expiring) {
    const Order order = book->orders.at(order_id);
    Report report = describe(*book, order, ExecType::expired, order.client_order_id, 0);
    report.order_status = OrderStatus::closed_expired;
    report.leaves_quantity = 0;
    emit(report);
    book->orders.erase(order_id);
    if (order.resting && order.terms != Terms::hidden && order.terms != Terms::midpoint) {
      emit_level(*book, order.side, order.limit_price);
    }
  }
  finish_all();
}

bool Model::takes_part(const Order& order, Cross kind) {
  if (order.time_in_force == TimeInForce::at_the_open) {
    return kind == Cross::opening;
  }
  if (order.time_in_force == TimeInForce::at_the_close) {
    return kind == Cross::closing;
  }
  return true;  // a market order held since the call or the pause began
}

Price Model::within_bands(const Book& book, const Order& order) {
  return order.side == Side::buy ? std::min(order.limit_price, book.statistics.upper_band)
                                 : std::max(order.limit_price, book.statistics.lower_band);
}

std::vector<std::uint64_t> Model::participants(const Book& book, Side side, Cross kind) {
  struct Ranked {
    // Market orders first; then the best price; at one price the held orders
    // before the book's; then the earlier.
    int limit = 0;
    Price worse = 0;
    int from_book = 0;
    std::uint64_t queued = 0;
    std::uint64_t order_id = 0;
    auto operator<=>(const Ranked&) const = default;
  };
  std::vector<Ranked> ranked;
  for (const auto& [order_id, order] : book.orders) {
    if (order.side != side || order.terms == Terms::all_or_none || order.terms == Terms::midpoint ||
        order.leaves == 0) {
      continue;
    }
    if (order.held) {
      if (!takes_part(order, kind)) {
        continue;
      }
    } else if (!order.resting) {
      continue;
    }
    const bool at_market = order.held && order.type == OrderType::market;
    ranked.push_back({.limit = at_market ? 0 : 1,
                      .worse = at_market           ? 0
                               : side == Side::buy ? -order.limit_price
                                                   : order.limit_price,
                      .from_book = order.held                     ? 0
                                   : order.terms == Terms::hidden ? 2
                                                                  : 1,
                      .queued = order.queued,
                      .order_id = order_id});
  }
  std::ranges::sort(ranked);
  std::vector<std::uint64_t> ids;
  ids.reserve(ranked.size());
  for (const Ranked& entry : ranked) {
    ids.push_back(entry.order_id);
  }
  return ids;
}

Indicative Model::work_out(const Book& book, Cross kind) {
  const std::vector<std::uint64_t> buys = participants(book, Side::buy, kind);
  const std::vector<std::uint64_t> sells = participants(book, Side::sell, kind);
  const auto at_market = [&](std::uint64_t order_id) {
    const Order& order = book.orders.at(order_id);
    return order.held && order.type == OrderType::market;
  };
  // Every limit price of either side is a candidate.
  std::vector<Price> candidates;
  for (const auto* side : {&buys, &sells}) {
    for (const std::uint64_t order_id : *side) {
      if (!at_market(order_id)) {
        candidates.push_back(within_bands(book, book.orders.at(order_id)));
      }
    }
  }
  std::ranges::sort(candidates);
  const Price reference = kind != Cross::opening && book.has_traded
                              ? book.statistics.last
                              : book.statistics.previous_close;
  const auto distance = [reference](Price price) {
    return price > reference ? price - reference : reference - price;
  };

  Indicative best{.symbol = book.instrument.symbol};
  for (const Price price : candidates) {
    // Nothing trades outside the bands, a cross no more than anything else.
    if (price < book.statistics.lower_band || price > book.statistics.upper_band) {
      continue;
    }
    Quantity wanted = 0;
    Quantity offered = 0;
    for (const std::uint64_t order_id : buys) {
      const Order& order = book.orders.at(order_id);
      wanted += at_market(order_id) || within_bands(book, order) >= price ? order.leaves : 0;
    }
    for (const std::uint64_t order_id : sells) {
      const Order& order = book.orders.at(order_id);
      offered += at_market(order_id) || within_bands(book, order) <= price ? order.leaves : 0;
    }
    const Quantity matched = std::min(wanted, offered);
    const Quantity unmatched = wanted > offered ? wanted - offered : offered - wanted;
    // The most traded; then the least left over; then the closest to the
    // reference price; then the higher (candidates come in rising order).
    const bool is_better =
        matched > best.matched_quantity ||
        (matched == best.matched_quantity &&
         (unmatched < best.imbalance_quantity ||
          (unmatched == best.imbalance_quantity && distance(price) <= distance(best.price))));
    if (matched > 0 && is_better) {
      best.has_price = true;
      best.price = price;
      best.matched_quantity = matched;
      best.imbalance_quantity = unmatched;
      best.imbalance_side = wanted >= offered ? Side::buy : Side::sell;
    }
  }
  return best;
}

void Model::cross(Book& book, Cross kind) {
  // A symbol under an administrative halt has no opening or closing cross.
  const bool runs = kind == Cross::reopening || book.halt != HaltReason::administrative;
  const Indicative plan = runs ? work_out(book, kind) : Indicative{};
  const std::vector<std::uint64_t> buys = participants(book, Side::buy, kind);
  const std::vector<std::uint64_t> sells = participants(book, Side::sell, kind);
  const TradeCondition condition = kind == Cross::opening   ? TradeCondition::opening_cross
                                   : kind == Cross::closing ? TradeCondition::closing_cross
                                                            : TradeCondition::reopening_cross;
  // The levels of the book that the cross takes from, each once, in the order it reaches them.
  std::vector<Price> bid_levels;
  std::vector<Price> ask_levels;
  std::size_t buy = 0;
  std::size_t sell = 0;
  Quantity left = plan.has_price ? plan.matched_quantity : 0;
  while (left > 0) {
    const std::uint64_t trade_id = ++trades_;
    const Quantity quantity = std::min(
        {book.orders.at(buys.at(buy)).leaves, book.orders.at(sells.at(sell)).leaves, left});
    for (const bool buying : {true, false}) {
      const std::uint64_t order_id = buying ? buys.at(buy) : sells.at(sell);
      Order& order = book.orders.at(order_id);
      order.leaves -= quantity;
      order.filled += quantity;
      order.notional += plan.price * quantity;
      if (order.resting && order.terms != Terms::hidden) {
        std::vector<Price>& levels = buying ? bid_levels : ask_levels;
        if (levels.empty() || levels.back() != order.limit_price) {
          levels.push_back(order.limit_price);
        }
      }
      Report report = describe(book, order, ExecType::trade, order.client_order_id, 0);
      report.trade_id = trade_id;
      report.last_price = plan.price;
      report.last_quantity = quantity;
      report.condition = condition;
      emit(report);
      if (order.leaves == 0) {
        book.orders.erase(order_id);
        ++(buying ? buy : sell);
      }
    }
    outputs_.emplace_back(Trade{.symbol = book.instrument.symbol,
                                .trade_id = trade_id,
                                .price = plan.price,
                                .quantity = quantity,
                                .aggressor = Side::buy,
                                .condition = condition});
    record_trade(book, plan.price, quantity);
    left -= quantity;
  }
  for (const Price price : bid_levels) {
    emit_level(book, Side::buy, price);
  }
  for (const Price price : ask_levels) {
    emit_level(book, Side::sell, price);
  }
  // The held orders that were only for this cross have missed it: oldest first.
  std::vector<std::uint64_t> missed;
  for (const auto& [order_id, order] : book.orders) {
    if (order.held && takes_part(order, kind)) {
      missed.push_back(order_id);
    }
  }
  for (const std::uint64_t order_id : missed) {
    const Order& order = book.orders.at(order_id);
    emit(describe(book, order, ExecType::canceled, order.client_order_id, 0));
    book.orders.erase(order_id);
  }
}

// --- the rules -------------------------------------------------------------------

void Model::new_order(const Input& input) {
  Book* const book = find_book(input.symbol);
  RejectReason reason = RejectReason::none;
  const bool at_the_open = input.time_in_force == TimeInForce::at_the_open;
  const bool at_the_close = input.time_in_force == TimeInForce::at_the_close;
  // What is checked first is the rule, so one reason comes at two places.
  // NOLINTBEGIN(bugprone-branch-clone)
  if (book == nullptr) {
    reason = RejectReason::unknown_symbol;
  } else if (phase_ == Phase::closed) {
    reason = RejectReason::market_closed;
  } else if (input.quantity < 1 || input.quantity > kMaxQuantity) {
    reason =
        RejectReason::invalid_quantity;
  } else if ((has_limit(input.type) && !valid_price(book->instrument, input.price)) ||
             (is_stop(input.type) && !valid_price(book->instrument, input.stop_price))) {
    reason = RejectReason::invalid_price_increment;
  } else if (input.terms >= Terms::iceberg &&
             (input.type != OrderType::limit || at_the_open || at_the_close ||
              input.time_in_force == TimeInForce::fill_or_kill ||
              (input.time_in_force == TimeInForce::immediate_or_cancel &&
               input.terms != Terms::midpoint))) {
    reason = RejectReason::tif_not_valid_in_phase;
  } else if (input.terms == Terms::iceberg &&
             (input.stop_price < 1 || input.stop_price >= input.quantity)) {
    reason = RejectReason::invalid_quantity;
  } else if (((at_the_open || at_the_close) && is_stop(input.type)) ||
             (at_the_open && phase_ != Phase::pre_open) || (at_the_close && past_cutoff())) {
    reason = RejectReason::tif_not_valid_in_phase;
  } else if (book->halt != HaltReason::not_halted &&
             (input.time_in_force == TimeInForce::immediate_or_cancel ||
              input.time_in_force == TimeInForce::fill_or_kill)) {
    // A paused or halted symbol takes orders for its reopening, not ones that cannot wait.
    reason = RejectReason::symbol_halted;
  } else if ((at_the_open || at_the_close) && has_limit(input.type) &&
             (input.price < book->statistics.lower_band ||
              input.price > book->statistics.upper_band)) {
    reason = RejectReason::price_outside_bands;
  } else if (client_id_in_use(input.gateway_id, input.client_order_id, 0)) {
    reason = RejectReason::duplicate_client_order_id;
  }
  // NOLINTEND(bugprone-branch-clone)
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
  order.terms = input.terms;
  order.piece = input.terms == Terms::iceberg ? input.stop_price : 0;
  order.limit_price = has_limit(input.type) ? input.price : 0;
  order.stop_price = is_stop(input.type) ? input.stop_price : 0;
  order.quantity = input.quantity;
  order.leaves = input.quantity;
  order.expire_time = input.expire_time;
  order.accepted_in_session = session_;
  order.waiting = is_stop(input.type);
  book->orders.emplace(order.order_id, order);
  emit(describe(*book, order, ExecType::order_accepted, order.client_order_id, 0));
  place(*book, order.order_id);
  finish(*book);
}

void Model::place(Book& book, std::uint64_t order_id) {
  Order& order = book.orders.at(order_id);
  order.queued = ++queue_stamp_;
  order.held = false;
  order.resting = false;
  if (order.time_in_force == TimeInForce::at_the_open ||
      order.time_in_force == TimeInForce::at_the_close) {
    order.held = true;
    return;
  }
  if (order.waiting) {
    if (!trading(book) || !book.has_traded || !stop_reached(order, book.statistics.last)) {
      return;
    }
    // Its price has been reached before it came: it is an ordinary order from here.
    order.waiting = false;
  }
  // A limit beyond the band on the side it would trade towards is brought to the band.
  if (has_limit(order.type) && within_bands(book, order) != order.limit_price) {
    order.limit_price = within_bands(book, order);
    emit(describe(book, order, ExecType::restated, order.client_order_id, 0));
  }
  if (trading(book)) {
    enter(book, order_id);
    return;
  }
  // No matching now: what cannot wait is cancelled, a market order waits for
  // the cross of the call it came in, a limit order rests.
  const bool at_market = order.type == OrderType::market || order.type == OrderType::stop;
  const bool immediate = order.time_in_force == TimeInForce::immediate_or_cancel ||
                         order.time_in_force == TimeInForce::fill_or_kill;
  if (immediate || (at_market && phase_ == Phase::closed)) {
    emit(describe(book, order, ExecType::canceled, order.client_order_id, 0));
    book.orders.erase(order_id);
  } else if (at_market) {
    order.held = true;
  } else {
    order.resting = true;
    if (order.terms != Terms::hidden && order.terms != Terms::midpoint) {
      emit_level(book, order.side, order.limit_price);
    }
  }
}

void Model::cancel(const Input& input) {
  Book* book = nullptr;
  RejectReason reason = RejectReason::none;
  const Order* const order = find_order(input, book, reason);
  if (order == nullptr) {
    refuse(input, reason);
    return;
  }
  if (locked_for_the_close(*order)) {
    refuse(input, RejectReason::too_late_to_cancel);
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
  if (phase_ == Phase::closed) {
    refuse(input, RejectReason::market_closed);
    return;
  }
  if (locked_for_the_close(*order)) {
    refuse(input, RejectReason::too_late_to_cancel);
    return;
  }
  if (input.quantity < 1 || input.quantity > kMaxQuantity) {
    refuse(input, RejectReason::invalid_quantity);
    return;
  }
  if ((has_limit(order->type) && !valid_price(book->instrument, limit_price)) ||
      (order->waiting && !valid_price(book->instrument, stop_price))) {
    refuse(input, RejectReason::invalid_price_increment);
    return;
  }
  if (order->held && has_limit(order->type) &&
      (limit_price < book->statistics.lower_band || limit_price > book->statistics.upper_band)) {
    refuse(input, RejectReason::price_outside_bands);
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
  const Quantity shown_before = shown(*order);
  order->gateway_id = input.gateway_id;
  order->client_order_id = input.client_order_id;
  order->quantity = input.quantity;
  order->leaves = leaves;
  order->limit_price = limit_price;
  order->stop_price = stop_price;
  emit(describe(*book, *order, ExecType::replaced, input.client_order_id, replaced_id));
  if (keeps_priority) {
    if (shown(*order) != shown_before && order->resting && order->terms != Terms::hidden &&
        order->terms != Terms::midpoint) {
      emit_level(*book, order->side, order->limit_price);
    }
  } else {
    // To the back of the queue, as if it arrived now: out of its old level
    // first, when it was in the book.
    const bool was_resting = order->resting;
    order->resting = false;
    if (was_resting && order->terms != Terms::hidden && order->terms != Terms::midpoint) {
      emit_level(*book, order->side, old_price);
    }
    place(*book, order->order_id);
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
      if (order.account_id == input.account_id && !locked_for_the_close(order)) {
        mine.emplace_back(order_id, &book);
      }
    }
  }
  std::ranges::sort(mine);
  for (const auto& [order_id, book] : mine) {
    close(*book, order_id, input);
    finish(*book);
  }
  Report done = answer(input);
  done.exec_type = ExecType::mass_cancel_done;
  done.order_status = OrderStatus::closed_canceled;
  done.affected_orders = static_cast<std::uint32_t>(mine.size());
  emit(done);
}

void Model::take_orders(const Input& input) {
  // The account's orders, oldest first: across books, by order id. One whose id the taking
  // gateway already uses for another order stays with the gateway it had.
  std::vector<std::pair<std::uint64_t, Book*>> mine;
  for (Book& book : books_) {
    for (const auto& [order_id, order] : book.orders) {
      if (order.account_id == input.account_id) {
        mine.emplace_back(order_id, &book);
      }
    }
  }
  std::ranges::sort(mine);
  std::uint32_t taken = 0;
  for (const auto& [order_id, book] : mine) {
    Order& order = book->orders.at(order_id);
    if (order.gateway_id != input.gateway_id &&
        !client_id_in_use(input.gateway_id, order.client_order_id, order_id)) {
      order.gateway_id = input.gateway_id;
      ++taken;
    }
  }
  Report done = answer(input);
  done.exec_type = ExecType::orders_taken;
  done.affected_orders = taken;
  emit(done);
}

void Model::enter(Book& book, std::uint64_t order_id) {
  const Order entering = book.orders.at(order_id);
  const bool at_market = entering.type == OrderType::market || entering.type == OrderType::stop;
  const bool all_or_nothing =
      entering.terms == Terms::all_or_none || entering.time_in_force == TimeInForce::fill_or_kill;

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
    book.orders.at(order_id).resting = true;
    if (entering.terms != Terms::hidden && entering.terms != Terms::midpoint) {
      emit_level(book, entering.side, entering.limit_price);
    }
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
  // Where the middle is when the order comes: it stays there for the whole of the sweep.
  const Price middle = middle_of(book);
  // Orders that it has passed over: it does not come back to them.
  std::set<std::uint64_t> passed;

  Price level_price = 0;
  bool level_changed = false;
  const auto leave_level = [&] {
    if (level_changed) {
      emit_level(book, opposite(side), level_price);
      level_changed = false;
    }
  };

  while (true) {
    Order& order = book.orders.at(order_id);
    if (order.leaves == 0) {
      break;
    }
    Price limit = order.limit_price;
    if (order.terms == Terms::midpoint) {
      if (middle == 0) {
        break;
      }
      limit = side == Side::buy ? std::min(limit, middle) : std::max(limit, middle);
    }
    // The next: the best price; at one price first what is shown, then the middle, then what is
    // hidden; then the earliest.
    struct Next {
      Price worse = 0;
      int kind = 0;
      std::uint64_t queued = 0;
      std::uint64_t order_id = 0;
      auto operator<=>(const Next&) const = default;
    };
    std::optional<Next> next;
    for (const auto& [id, one] : book.orders) {
      if (one.side == side || !one.resting || passed.contains(id)) {
        continue;
      }
      Price price = one.limit_price;
      int kind = 0;
      if (one.terms == Terms::midpoint) {
        if (middle == 0 ||
            (one.side == Side::buy ? one.limit_price < middle : one.limit_price > middle)) {
          continue;
        }
        price = middle;
        kind = 1;
      } else if (one.terms == Terms::hidden) {
        price = within_bands(book, one);
        kind = 2;
      }
      const Next found{.worse = side == Side::buy ? price : -price,
                       .kind = kind,
                       // Hidden orders beyond the band stand at it, the best limit still first.
                       .queued = one.queued,
                       .order_id = id};
      const auto rank = [&](const Next& entry) {
        const Order& its = book.orders.at(entry.order_id);
        const Price own = its.terms == Terms::hidden
                              ? (side == Side::buy ? its.limit_price : -its.limit_price)
                              : 0;
        return std::tuple(entry.worse, entry.kind, own, entry.queued);
      };
      if (!next || rank(found) < rank(*next)) {
        next = found;
      }
    }
    if (!next) {
      break;
    }
    const std::uint64_t other_id = next->order_id;
    Order& other = book.orders.at(other_id);
    const Price price = side == Side::buy ? next->worse : -next->worse;
    const bool in_sight = next->kind == 0;
    if (!at_market && (side == Side::buy ? price > limit : price < limit)) {
      break;
    }
    // No trade outside the bands: the sweep goes no further.
    if (side == Side::buy ? price > book.statistics.upper_band
                          : price < book.statistics.lower_band) {
      break;
    }
    if (in_sight && price != level_price) {
      leave_level();
      level_price = price;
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
          level_changed = level_changed || in_sight;
          continue;
        case SelfTradePrevention::cancel_both:
          emit(describe(book, other, ExecType::canceled, other.client_order_id, 0));
          book.orders.erase(other_id);
          level_changed = level_changed || in_sight;
          break;
        case SelfTradePrevention::decrement_and_cancel: {
          const Quantity less = std::min(order.leaves, other.leaves);
          other.leaves -= less;
          other.quantity -= less;
          order.leaves -= less;
          order.quantity -= less;
          level_changed = level_changed || in_sight;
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

    if (other.terms == Terms::all_or_none && other.leaves > order.leaves) {
      passed.insert(other_id);
      continue;
    }

    const Quantity piece = in_sight ? shown(other) : other.leaves;
    const Quantity quantity = std::min(order.leaves, piece);
    for (Order* const party : {&other, &order}) {
      party->leaves -= quantity;
      party->filled += quantity;
      party->notional += price * quantity;
    }
    level_changed = level_changed || in_sight;
    const std::uint64_t trade_id = ++trades_;
    Report passive = describe(book, other, ExecType::trade, other.client_order_id, 0);
    passive.trade_id = trade_id;
    passive.last_price = price;
    passive.last_quantity = quantity;
    passive.fee = price < 10'000 ? 0 : -20 * quantity;
    emit(passive);
    Report active = describe(book, order, ExecType::trade, order.client_order_id, 0);
    active.trade_id = trade_id;
    active.last_price = price;
    active.last_quantity = quantity;
    active.fee = price < 10'000 ? price * quantity * 3 / 1'000 : 30 * quantity;
    active.aggressor = true;
    emit(active);
    if (!silent_) {
      outputs_.emplace_back(Trade{.symbol = book.instrument.symbol,
                                  .trade_id = trade_id,
                                  .price = price,
                                  .quantity = quantity,
                                  .aggressor = side});
    }

    record_trade(book, price, quantity);

    if (other.leaves == 0) {
      book.orders.erase(other_id);
    } else if (in_sight && quantity == piece) {
      // The next piece of an iceberg order is behind everybody at its price.
      other.queued = ++queue_stamp_;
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
    }
    for (const std::uint64_t order_id : triggered) {
      place(book, order_id);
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
    conform(book);
  }
  watch(book);
  if (book.tell) {
    book.tell = false;
    outputs_.emplace_back(book.statistics);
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

Quantity Model::shown(const Order& order) {
  if (order.terms != Terms::iceberg || order.leaves == 0) {
    return order.leaves;
  }
  // Full pieces from the end: what is over comes first.
  const Quantity over = order.leaves % order.piece;
  return over == 0 ? order.piece : over;
}

Price Model::middle_of(const Book& book) {
  const std::vector<std::uint64_t> bids = resting(book, Side::buy);
  const std::vector<std::uint64_t> asks = resting(book, Side::sell);
  if (bids.empty() || asks.empty()) {
    return 0;
  }
  const Price bid = book.orders.at(bids.front()).limit_price;
  const Price ask = book.orders.at(asks.front()).limit_price;
  const Price middle = (bid + ask) / 2;
  return bid >= ask || middle < book.statistics.lower_band || middle > book.statistics.upper_band
             ? 0
             : middle;
}

std::vector<std::uint64_t> Model::resting(const Book& book, Side side) {
  std::vector<const Order*> found;
  for (const auto& [order_id, order] : book.orders) {
    if (order.side == side && order.resting && order.terms != Terms::hidden &&
        order.terms != Terms::midpoint) {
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
      level.quantity += shown(order);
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
  if (order.resting && order.terms != Terms::hidden && order.terms != Terms::midpoint) {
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
  report.display_quantity = order.piece;
  report.terms = order.terms;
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
