#include "dse/engine/wire.hpp"

#include <algorithm>

#include <string_view>

namespace dse::engine {

namespace {

// The engine's enumerations are the wire's, value for value: a cast converts.
template <class Engine, class Wire>
constexpr bool same(Engine engine, Wire wire) {
  return static_cast<std::uint32_t>(engine) == static_cast<std::uint32_t>(wire);
}
static_assert(same(Side::buy, wire::Side::BUY) && same(Side::sell, wire::Side::SELL));
static_assert(same(OrderType::limit, wire::OrderType::LIMIT) &&
              same(OrderType::market, wire::OrderType::MARKET) &&
              same(OrderType::stop, wire::OrderType::STOP) &&
              same(OrderType::stop_limit, wire::OrderType::STOP_LIMIT));
static_assert(same(TimeInForce::day, wire::TimeInForce::DAY) &&
              same(TimeInForce::good_till_cancel, wire::TimeInForce::GOOD_TILL_CANCEL) &&
              same(TimeInForce::at_the_open, wire::TimeInForce::AT_THE_OPEN) &&
              same(TimeInForce::immediate_or_cancel, wire::TimeInForce::IMMEDIATE_OR_CANCEL) &&
              same(TimeInForce::fill_or_kill, wire::TimeInForce::FILL_OR_KILL) &&
              same(TimeInForce::good_till_date, wire::TimeInForce::GOOD_TILL_DATE) &&
              same(TimeInForce::at_the_close, wire::TimeInForce::AT_THE_CLOSE));
static_assert(same(SelfTradePrevention::account_default,
                   wire::SelfTradePrevention::ACCOUNT_DEFAULT) &&
              same(SelfTradePrevention::cancel_newest, wire::SelfTradePrevention::CANCEL_NEWEST) &&
              same(SelfTradePrevention::cancel_oldest, wire::SelfTradePrevention::CANCEL_OLDEST) &&
              same(SelfTradePrevention::cancel_both, wire::SelfTradePrevention::CANCEL_BOTH) &&
              same(SelfTradePrevention::decrement_and_cancel,
                   wire::SelfTradePrevention::DECREMENT_AND_CANCEL));
static_assert(
    same(RejectReason::none, wire::RejectReason::NONE) &&
    same(RejectReason::unknown_symbol, wire::RejectReason::UNKNOWN_SYMBOL) &&
    same(RejectReason::invalid_price_increment, wire::RejectReason::INVALID_PRICE_INCREMENT) &&
    same(RejectReason::duplicate_client_order_id, wire::RejectReason::DUPLICATE_CLIENT_ORDER_ID) &&
    same(RejectReason::too_late_to_cancel, wire::RejectReason::TOO_LATE_TO_CANCEL) &&
    same(RejectReason::exchange_busy, wire::RejectReason::EXCHANGE_BUSY) &&
    same(RejectReason::protocol_version_mismatch, wire::RejectReason::PROTOCOL_VERSION_MISMATCH) &&
    same(RejectReason::request_pending, wire::RejectReason::REQUEST_PENDING));
static_assert(same(ExecType::order_accepted, wire::ExecType::ORDER_ACCEPTED) &&
              same(ExecType::trade, wire::ExecType::TRADE) &&
              same(ExecType::canceled, wire::ExecType::CANCELED) &&
              same(ExecType::replaced, wire::ExecType::REPLACED) &&
              same(ExecType::rejected, wire::ExecType::REJECTED) &&
              same(ExecType::expired, wire::ExecType::EXPIRED) &&
              same(ExecType::restated, wire::ExecType::RESTATED) &&
              same(ExecType::cancel_rejected, wire::ExecType::CANCEL_REJECTED) &&
              same(ExecType::mass_cancel_done, wire::ExecType::MASS_CANCEL_DONE) &&
              same(ExecType::trade_break, wire::ExecType::TRADE_BREAK) &&
              same(ExecType::orders_taken, wire::ExecType::ORDERS_TAKEN));
static_assert(same(OrderStatus::open, wire::OrderStatus::OPEN) &&
              same(OrderStatus::partially_filled, wire::OrderStatus::PARTIALLY_FILLED) &&
              same(OrderStatus::filled, wire::OrderStatus::FILLED) &&
              same(OrderStatus::closed_canceled, wire::OrderStatus::CLOSED_CANCELED) &&
              same(OrderStatus::closed_rejected, wire::OrderStatus::CLOSED_REJECTED) &&
              same(OrderStatus::closed_expired, wire::OrderStatus::CLOSED_EXPIRED));
static_assert(same(TradeCondition::regular, wire::TradeCondition::REGULAR) &&
              same(TradeCondition::opening_cross, wire::TradeCondition::OPENING_CROSS) &&
              same(TradeCondition::closing_cross, wire::TradeCondition::CLOSING_CROSS) &&
              same(TradeCondition::reopening_cross, wire::TradeCondition::REOPENING_CROSS));
static_assert(same(Phase::closed, wire::Phase::CLOSED) &&
              same(Phase::pre_open, wire::Phase::PRE_OPEN) &&
              same(Phase::continuous, wire::Phase::CONTINUOUS) &&
              same(Phase::closing_call, wire::Phase::CLOSING_CALL) &&
              same(Phase::paused, wire::Phase::PAUSED) && same(Phase::halted, wire::Phase::HALTED));
static_assert(same(AdminAction::halt_symbol, wire::AdminAction::HALT_SYMBOL) &&
              same(AdminAction::resume_symbol, wire::AdminAction::RESUME_SYMBOL) &&
              same(AdminAction::halt_market, wire::AdminAction::HALT_MARKET) &&
              same(AdminAction::resume_market, wire::AdminAction::RESUME_MARKET) &&
              same(AdminAction::set_band_percent, wire::AdminAction::SET_BAND_PERCENT) &&
              same(AdminAction::cancel_account_orders, wire::AdminAction::CANCEL_ACCOUNT_ORDERS) &&
              same(AdminAction::end_trading_day, wire::AdminAction::END_TRADING_DAY));
static_assert(same(HaltReason::not_halted, wire::HaltReason::NOT_HALTED) &&
              same(HaltReason::limit_state_pause, wire::HaltReason::LIMIT_STATE_PAUSE) &&
              same(HaltReason::administrative, wire::HaltReason::ADMINISTRATIVE));
static_assert(same(MassCancelScope::symbol_orders, wire::MassCancelScope::SYMBOL_ORDERS) &&
              same(MassCancelScope::all_orders, wire::MassCancelScope::ALL_ORDERS));

template <class To, class From>
To as(From value) noexcept {
  return static_cast<To>(static_cast<std::uint32_t>(value));
}

template <class Text>
Symbol symbol_of(const Text& text) noexcept {
  return Symbol(std::string_view(text.c_str(), text.size()));
}

void fill(const Statistics& statistics, wire::Statistics& made) {
  made.previous_close(statistics.previous_close);
  made.open(statistics.open);
  made.high(statistics.high);
  made.low(statistics.low);
  made.last(statistics.last);
  made.volume(statistics.volume);
  made.notional(statistics.notional);
  made.reference_price(statistics.reference_price);
  made.lower_band(statistics.lower_band);
  made.upper_band(statistics.upper_band);
  made.limit_state(statistics.limit_state != 0);
}

}  // namespace

Leftover leftover_from(const wire::ExecutionReport& order) {
  return {.order_id = order.order_id(),
          .account_id = order.account_id(),
          .gateway_id = order.gateway_id(),
          .client_order_id = order.client_order_id(),
          .symbol = symbol_of(order.symbol()),
          .limit_price = order.price(),
          .stop_price = order.stop_price(),
          .quantity = order.quantity(),
          .cumulative_quantity = order.cumulative_quantity(),
          .cumulative_notional = order.cumulative_notional(),
          .side = as<Side>(order.side()),
          .type = as<OrderType>(order.type()),
          .time_in_force = as<TimeInForce>(order.time_in_force())};
}

bool from_wire(const wire::OrderRequest& request, Routed& routed) {
  routed = Routed{};
  routed.market_id = request.market_id();
  Input& input = routed.input;
  input.gateway_id = request.gateway_id();
  const wire::OrderRequestBody& body = request.body();
  switch (body._d()) {
    case wire::OrderRequestKind::NEW_ORDER: {
      const wire::OrderNew& order = body.new_order();
      input.kind = InputKind::new_order;
      input.account_id = order.account_id();
      input.client_order_id = order.client_order_id();
      input.symbol = symbol_of(order.symbol());
      input.side = as<Side>(order.side());
      input.type = as<OrderType>(order.type());
      input.time_in_force = as<TimeInForce>(order.time_in_force());
      input.price = order.price();
      input.stop_price = order.stop_price();
      input.quantity = order.quantity();
      // One of them at most: an all-or-none order is shown.
      input.terms = order.display() != wire::OrderDisplay::SHOWN
                        ? as<Terms>(static_cast<std::uint32_t>(order.display()) + 1)
                    : order.all_or_none() ? Terms::all_or_none
                                          : Terms::none;
      if (input.terms == Terms::iceberg) {
        input.stop_price = order.display_quantity();
      }
      input.self_trade_prevention = as<SelfTradePrevention>(order.self_trade_prevention());
      input.expire_time = order.expire_time();
      // A value the engine has no enumerator for is not an order it can take.
      return input.side <= Side::sell && input.type <= OrderType::stop_limit &&
             input.time_in_force <= TimeInForce::at_the_close &&
             input.self_trade_prevention <= SelfTradePrevention::decrement_and_cancel &&
             input.terms <= Terms::midpoint &&
             !(order.all_or_none() && order.display() != wire::OrderDisplay::SHOWN);
    }
    case wire::OrderRequestKind::CANCEL_ORDER: {
      const wire::OrderCancel& cancel = body.cancel();
      input.kind = InputKind::cancel;
      input.account_id = cancel.account_id();
      input.client_order_id = cancel.client_order_id();
      input.original_client_order_id = cancel.original_client_order_id();
      input.order_id = cancel.order_id();
      input.symbol = symbol_of(cancel.symbol());
      return true;
    }
    case wire::OrderRequestKind::REPLACE_ORDER: {
      const wire::OrderReplace& replace = body.replace();
      input.kind = InputKind::replace;
      input.account_id = replace.account_id();
      input.client_order_id = replace.client_order_id();
      input.original_client_order_id = replace.original_client_order_id();
      input.order_id = replace.order_id();
      input.symbol = symbol_of(replace.symbol());
      input.price = replace.price();
      input.stop_price = replace.stop_price();
      input.quantity = replace.quantity();
      return true;
    }
    case wire::OrderRequestKind::MASS_CANCEL: {
      const wire::OrderMassCancel& mass_cancel = body.mass_cancel();
      input.kind = InputKind::mass_cancel;
      input.account_id = mass_cancel.account_id();
      input.client_order_id = mass_cancel.client_order_id();
      input.scope = as<MassCancelScope>(mass_cancel.scope());
      input.symbol = symbol_of(mass_cancel.symbol());
      return input.scope <= MassCancelScope::all_orders;
    }
    case wire::OrderRequestKind::ADMIN: {
      const wire::AdminCommand& admin = body.admin();
      input.kind = InputKind::admin;
      input.admin_action = as<AdminAction>(admin.action());
      input.symbol = symbol_of(admin.symbol());
      input.account_id = admin.account_id();
      input.quantity = admin.value();
      return input.admin_action <= AdminAction::end_trading_day;
    }
    case wire::OrderRequestKind::TAKE_ORDERS: {
      const wire::OrderTake& take = body.take();
      input.kind = InputKind::take_orders;
      input.account_id = take.account_id();
      input.client_order_id = take.client_order_id();
      return true;
    }
  }
  return false;
}

void to_wire(const Numbered& numbered, wire::ExecutionReport& report) {
  const auto& made = std::get<Report>(numbered.output.body);
  report.market_id(numbered.output.market_id);
  report.market_seq(numbered.market_seq);
  report.stream_seq(numbered.stream_seq);
  report.timestamp(numbered.output.timestamp);
  report.gateway_id(made.gateway_id);
  report.account_id(made.account_id);
  report.client_order_id(made.client_order_id);
  report.original_client_order_id(made.original_client_order_id);
  report.order_id(made.order_id);
  report.exec_id(made.exec_id);
  report.exec_type(as<wire::ExecType>(made.exec_type));
  report.order_status(as<wire::OrderStatus>(made.order_status));
  report.reject_reason(as<wire::RejectReason>(made.reject_reason));
  report.symbol(made.symbol.text().data());
  report.side(as<wire::Side>(made.side));
  report.type(as<wire::OrderType>(made.type));
  report.time_in_force(as<wire::TimeInForce>(made.time_in_force));
  report.price(made.price);
  report.stop_price(made.stop_price);
  report.quantity(made.quantity);
  report.last_price(made.last_price);
  report.last_quantity(made.last_quantity);
  report.cumulative_quantity(made.cumulative_quantity);
  report.leaves_quantity(made.leaves_quantity);
  report.cumulative_notional(made.cumulative_notional);
  report.trade_id(made.trade_id);
  report.aggressor(made.aggressor);
  report.trade_condition(as<wire::TradeCondition>(made.condition));
  report.affected_orders(made.affected_orders);
  report.report_seq(numbered.report_seq);
  report.display(made.terms >= Terms::iceberg
                     ? static_cast<wire::OrderDisplay>(static_cast<std::uint8_t>(made.terms) - 1)
                     : wire::OrderDisplay::SHOWN);
  report.display_quantity(made.display_quantity);
  report.fee(made.fee);
}

void to_wire(const Numbered& numbered, wire::MarketDataUpdate& update) {
  update.market_id(numbered.output.market_id);
  update.market_seq(numbered.market_seq);
  update.stream_seq(numbered.stream_seq);
  update.timestamp(numbered.output.timestamp);
  struct Visitor {
    wire::MarketDataUpdate* update;

    void operator()(const Report& /*report*/) const {}
    void operator()(const Trade& trade) const {
      update->symbol(trade.symbol.text().data());
      wire::TradePrint print;
      print.trade_id(trade.trade_id);
      print.price(trade.price);
      print.quantity(trade.quantity);
      print.aggressor(as<wire::Side>(trade.aggressor));
      print.condition(as<wire::TradeCondition>(trade.condition));
      update->body().trade(print);
    }
    void operator()(const LevelUpdate& level) const {
      update->symbol(level.symbol.text().data());
      wire::LevelChange change;
      change.side(as<wire::Side>(level.side));
      change.price(level.price);
      change.quantity(level.quantity);
      change.order_count(level.order_count);
      update->body().level(change);
    }
    void operator()(const Statistics& statistics) const {
      update->symbol(statistics.symbol.text().data());
      wire::Statistics made;
      fill(statistics, made);
      update->body().statistics(made);
    }
    void operator()(const HaltUpdate& halt) const {
      update->symbol(halt.symbol.text().data());
      wire::HaltChange change;
      change.reason(as<wire::HaltReason>(halt.reason));
      change.scheduled_reopen(halt.scheduled_reopen);
      update->body().halt(change);
    }
    void operator()(const PhaseUpdate& phase) const {
      // No symbol: the whole market.
      update->symbol(phase.symbol.text().data());
      wire::PhaseChange change;
      change.phase(as<wire::Phase>(phase.phase));
      change.scheduled_end(phase.scheduled_end);
      update->body().phase(change);
    }
    void operator()(const Indicative& indicative) const {
      update->symbol(indicative.symbol.text().data());
      wire::AuctionIndicative made;
      made.has_price(indicative.has_price);
      made.price(indicative.price);
      made.matched_quantity(indicative.matched_quantity);
      made.imbalance_quantity(indicative.imbalance_quantity);
      made.imbalance_side(as<wire::Side>(indicative.imbalance_side));
      update->body().indicative(made);
    }
  };
  std::visit(Visitor{&update}, numbered.output.body);
}

std::uint32_t snapshot_chunks(const BookView& book) noexcept {
  const std::size_t levels = book.bids.size() + book.asks.size();
  const std::size_t chunks =
      (levels + wire::SNAPSHOT_LEVELS_PER_CHUNK - 1) / wire::SNAPSHOT_LEVELS_PER_CHUNK;
  return static_cast<std::uint32_t>(std::max<std::size_t>(chunks, 1));
}

void to_wire(const MarketView& view, const BookView& book, const SnapshotStamp& stamp,
             std::uint32_t chunk, wire::BookSnapshot& snapshot) {
  snapshot.market_id(view.market_id());
  snapshot.symbol(book.symbol.text().data());
  snapshot.market_seq(stamp.market_seq);
  snapshot.md_stream_seq(stamp.md_stream_seq);
  snapshot.timestamp(view.timestamp());
  snapshot.snapshot_id(stamp.snapshot_id);
  snapshot.chunk(chunk);
  snapshot.chunk_count(snapshot_chunks(book));
  snapshot.request_id(stamp.request_id);
  snapshot.phase(as<wire::Phase>(view.phase()));
  snapshot.halt_reason(as<wire::HaltReason>(book.halt));
  fill(book.statistics, snapshot.statistics());
  auto& levels = snapshot.levels();
  levels.clear();
  const std::size_t first = std::size_t{chunk} * wire::SNAPSHOT_LEVELS_PER_CHUNK;
  const std::size_t all = book.bids.size() + book.asks.size();
  for (std::size_t i = first; i < all && i < first + wire::SNAPSHOT_LEVELS_PER_CHUNK; ++i) {
    const bool bid = i < book.bids.size();
    const ViewLevel& level = bid ? book.bids[i] : book.asks[i - book.bids.size()];
    wire::LevelChange change;
    change.side(bid ? wire::Side::BUY : wire::Side::SELL);
    change.price(level.price);
    change.quantity(level.quantity);
    change.order_count(level.order_count);
    levels.push_back(change);
  }
}

}  // namespace dse::engine
