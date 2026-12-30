#include "outputs.hpp"

#include <cstdlib>
#include <array>
#include <charconv>
#include <format>
#include <sstream>

namespace dse::engine::test {

namespace {

constexpr std::uint64_t kOrderNumberMask = (std::uint64_t{1} << 48U) - 1;

// The instruments of the engine tests (markets.hpp), for their reference prices.
constexpr std::array<Instrument, 3> kReferencePrices{
    make_instrument("ACME", 100'000),
    make_instrument("PENNY", 5'000),
    make_instrument("BIG", 5'000'000),
};

constexpr std::array<std::string_view, 7> kTimeInForce{"day", "gtc", "ato", "ioc",
                                                       "fok", "gtd", "atc"};
constexpr std::array<std::string_view, 5> kSelfTrade{"default", "newest", "oldest", "both",
                                                     "decrement"};
constexpr std::array<std::string_view, 11> kExecType{
    "accepted", "trade",           "canceled",         "replaced",    "rejected",    "expired",
    "restated", "cancel_rejected", "mass_cancel_done", "trade_break", "orders_taken"};
constexpr std::array<std::string_view, 6> kStatus{"open",     "partial",  "filled",
                                                  "canceled", "rejected", "expired"};
constexpr std::array<std::string_view, 4> kCondition{"regular", "opening", "closing", "reopening"};
constexpr std::array<std::string_view, 6> kPhase{"closed",       "pre_open", "continuous",
                                                 "closing_call", "paused",   "halted"};
constexpr std::array<std::string_view, 7> kTimer{
    "wake", "phase_end", "indicative", "bands", "limit_state", "reopen", "symbol_indicative"};
constexpr std::array<std::string_view, 3> kHalt{"resumed", "limit_state_pause", "administrative"};
constexpr std::array<std::string_view, 7> kAdmin{
    "halt", "resume", "halt_market", "resume_market", "band", "cancel_account", "end_day"};
constexpr std::array<std::string_view, 19> kReason{"none",
                                                   "unknown_symbol",
                                                   "market_closed",
                                                   "symbol_halted",
                                                   "invalid_price_increment",
                                                   "invalid_quantity",
                                                   "price_outside_bands",
                                                   "tif_not_valid_in_phase",
                                                   "duplicate_client_order_id",
                                                   "unknown_order",
                                                   "too_late_to_cancel",
                                                   "exchange_busy",
                                                   "insufficient_buying_power",
                                                   "insufficient_shares",
                                                   "order_too_large",
                                                   "rate_limit_exceeded",
                                                   "protocol_version_mismatch",
                                                   "too_many_open_orders",
                                                   "request_pending"};

std::string_view side_text(Side side) { return side == Side::buy ? "buy" : "sell"; }

/// "@10.02", "market", "stop 10.00" or "stop 10.00 @10.02".
std::string how_text(OrderType type, Price price, Price stop_price) {
  switch (type) {
    case OrderType::limit:
      return "@" + price_text(price);
    case OrderType::market:
      return "market";
    case OrderType::stop:
      return "stop " + price_text(stop_price);
    case OrderType::stop_limit:
      return "stop " + price_text(stop_price) + " @" + price_text(price);
  }
  return "?";
}

std::string report_text(const Report& report) {
  std::string text(kExecType.at(static_cast<std::size_t>(report.exec_type)));
  text += std::format(" cl={}", report.client_order_id);
  if (report.original_client_order_id != 0) {
    text += std::format(" orig={}", report.original_client_order_id);
  }
  if (report.order_id != 0) {
    text += std::format(" order={}", report.order_id & kOrderNumberMask);
  }
  const bool about_an_order = report.exec_type != ExecType::cancel_rejected &&
                              report.exec_type != ExecType::mass_cancel_done &&
                              report.exec_type != ExecType::orders_taken;
  if (about_an_order) {
    text += std::format(" {} {} {} {}", side_text(report.side), report.quantity,
                        report.symbol.text().data(),
                        how_text(report.type, report.price, report.stop_price));
    if (report.time_in_force != TimeInForce::day) {
      text += std::format(" {}", kTimeInForce.at(static_cast<std::size_t>(report.time_in_force)));
    }
    if (report.exec_type != ExecType::rejected) {
      text += std::format(" leaves={}", report.leaves_quantity);
      if (report.cumulative_quantity != 0) {
        text += std::format(" cum={} notional={}", report.cumulative_quantity,
                            price_text(report.cumulative_notional));
      }
      text += std::format(" {}", kStatus.at(static_cast<std::size_t>(report.order_status)));
    }
  }
  if (report.exec_type == ExecType::trade) {
    text += std::format(" {}@{} trade={}", report.last_quantity, price_text(report.last_price),
                        report.trade_id);
    if (report.aggressor) {
      text += " aggressor";
    }
    if (report.condition != TradeCondition::regular) {
      text += std::format(" {}", kCondition.at(static_cast<std::size_t>(report.condition)));
    }
  }
  if (report.reject_reason != RejectReason::none) {
    text += std::format(" reason={}", kReason.at(static_cast<std::size_t>(report.reject_reason)));
  }
  if (report.exec_type == ExecType::mass_cancel_done ||
      report.exec_type == ExecType::orders_taken) {
    text += std::format(" affected={}", report.affected_orders);
  }
  if (report.gateway_id != 1) {
    text += std::format(" gw={}", report.gateway_id);
  }
  return text;
}

std::vector<std::string_view> words_of(std::string_view line) {
  std::vector<std::string_view> words;
  while (true) {
    const auto start = line.find_first_not_of(' ');
    if (start == std::string_view::npos) {
      return words;
    }
    const auto end = line.find(' ', start);
    words.push_back(line.substr(start, end == std::string_view::npos ? end : end - start));
    if (end == std::string_view::npos) {
      return words;
    }
    line.remove_prefix(end);
  }
}

template <class Number>
bool parse_number(std::string_view text, Number& number) {
  const auto* const end = text.data() + text.size();
  const auto [parsed, error] = std::from_chars(text.data(), end, number);
  return !text.empty() && error == std::errc{} && parsed == end;
}

/// Dollars with up to four decimals, to ticks.
bool parse_price(std::string_view text, Price& price) {
  const auto dot = text.find('.');
  Price dollars = 0;
  if (!parse_number(text.substr(0, dot), dollars)) {
    return false;
  }
  Price fraction = 0;
  if (dot != std::string_view::npos) {
    std::string_view digits = text.substr(dot + 1);
    if (digits.empty() || digits.size() > 4 || !parse_number(digits, fraction)) {
      return false;
    }
    for (std::size_t i = digits.size(); i < 4; ++i) {
      fraction *= 10;
    }
  }
  price = dollars * 10'000 + (dollars < 0 || text.starts_with('-') ? -fraction : fraction);
  return true;
}

template <std::size_t N>
bool parse_name(std::string_view text, const std::array<std::string_view, N>& names,
                std::size_t& index) {
  for (index = 0; index < N; ++index) {
    if (names.at(index) == text) {
      return true;
    }
  }
  return false;
}

}  // namespace

std::string time_text(std::int64_t time) {
  const std::int64_t seconds = time / kNanosecondsPerSecond;
  const std::int64_t rest = time % kNanosecondsPerSecond;
  if (rest == 0) {
    return std::to_string(seconds);
  }
  std::string text = std::format("{}.{:09}", seconds, rest);
  while (text.ends_with('0')) {
    text.pop_back();
  }
  return text;
}

std::string price_text(Price price) {
  const bool negative = price < 0;
  const Price magnitude = negative ? -price : price;
  std::string text =
      std::format("{}{}.{:04}", negative ? "-" : "", magnitude / 10'000, magnitude % 10'000);
  while (text.ends_with('0') && text[text.size() - 3] != '.') {
    text.pop_back();
  }
  return text;
}

std::string to_text(const Output& output) {
  struct Visitor {
    std::string operator()(const Report& report) const { return report_text(report); }
    std::string operator()(const Trade& trade) const {
      std::string text =
          std::format("print {} {}@{} {} trade={}", trade.symbol.text().data(), trade.quantity,
                      price_text(trade.price), side_text(trade.aggressor), trade.trade_id);
      if (trade.condition != TradeCondition::regular) {
        text += std::format(" {}", kCondition.at(static_cast<std::size_t>(trade.condition)));
      }
      return text;
    }
    std::string operator()(const LevelUpdate& level) const {
      return std::format("level {} {} {} {} {}", level.symbol.text().data(),
                         level.side == Side::buy ? "bid" : "ask", price_text(level.price),
                         level.quantity, level.order_count);
    }
    std::string operator()(const Statistics& statistics) const {
      // The previous close is shown once a day has closed with a trade: until
      // then it is the instrument's reference price, which the tables know.
      std::string previous;
      for (const Instrument& instrument : kReferencePrices) {
        if (instrument.symbol == statistics.symbol &&
            instrument.reference_price != statistics.previous_close) {
          previous = std::format(" previous_close={}", price_text(statistics.previous_close));
        }
      }
      std::string text = std::format(
          "statistics {}{} open={} high={} low={} last={} volume={} notional={}",
          statistics.symbol.text().data(), previous, price_text(statistics.open),
          price_text(statistics.high), price_text(statistics.low), price_text(statistics.last),
          statistics.volume, price_text(statistics.notional));
      if (statistics.reference_price != statistics.previous_close) {
        text += std::format(" ref={}", price_text(statistics.reference_price));
      }
      text += std::format(" bands={}..{}", price_text(statistics.lower_band),
                          price_text(statistics.upper_band));
      if (statistics.limit_state != 0) {
        text += " limit";
      }
      return text;
    }
    std::string operator()(const HaltUpdate& halt) const {
      std::string text = std::format("halt {} {}", halt.symbol.text().data(),
                                     kHalt.at(static_cast<std::size_t>(halt.reason)));
      if (halt.scheduled_reopen != 0) {
        text += std::format(" until={}", time_text(halt.scheduled_reopen));
      }
      return text;
    }
    std::string operator()(const PhaseUpdate& phase) const {
      return std::format(
          "phase {} {} until={}", phase.symbol == Symbol() ? "*" : phase.symbol.text().data(),
          kPhase.at(static_cast<std::size_t>(phase.phase)), time_text(phase.scheduled_end));
    }
    std::string operator()(const Indicative& indicative) const {
      if (!indicative.has_price) {
        return std::format("indicative {} none", indicative.symbol.text().data());
      }
      std::string text = std::format("indicative {} {} matched={}", indicative.symbol.text().data(),
                                     price_text(indicative.price), indicative.matched_quantity);
      if (indicative.imbalance_quantity != 0) {
        text += std::format(" imbalance={} {}", indicative.imbalance_quantity,
                            side_text(indicative.imbalance_side));
      }
      return text;
    }
    std::string operator()(const TimerRequest& request) const {
      const TimerKind kind = timer_kind(request.timer_id);
      std::string text = std::format("timer {}", kTimer.at(static_cast<std::size_t>(kind)));
      if (kind >= TimerKind::limit_state) {
        text += std::format(" {}",
                            kReferencePrices.at(timer_book(request.timer_id)).symbol.text().data());
      }
      return text + std::format(" at={}", time_text(request.due));
    }
  };
  return std::visit(Visitor{}, output);
}

std::optional<Input> parse_input(std::string_view line, std::string& error) {
  const std::vector<std::string_view> words = words_of(line);
  const auto fail = [&](std::string_view why) -> std::optional<Input> {
    error = std::format("'{}': {}", line, why);
    return std::nullopt;
  };
  Input input;
  input.gateway_id = 1;
  if (!words.empty() && words[0] == "admin") {
    std::size_t action = 0;
    if (words.size() < 2 || !parse_name(words[1], kAdmin, action)) {
      return fail("admin halt|resume|halt_market|resume_market|band|cancel_account|end_day");
    }
    input.kind = InputKind::admin;
    input.gateway_id = 0;
    input.admin_action = static_cast<AdminAction>(action);
    const bool about_a_symbol = input.admin_action == AdminAction::halt_symbol ||
                                input.admin_action == AdminAction::resume_symbol ||
                                input.admin_action == AdminAction::set_band_percent;
    if (about_a_symbol) {
      if (words.size() < 3) {
        return fail("which symbol");
      }
      input.symbol = Symbol(words[2]);
    }
    if (input.admin_action == AdminAction::set_band_percent &&
        (words.size() < 4 || !parse_number(words[3], input.quantity))) {
      return fail("admin band <symbol> <hundredths of a percent>");
    }
    if (input.admin_action == AdminAction::cancel_account_orders &&
        (words.size() < 3 || !parse_number(words[2], input.account_id))) {
      return fail("admin cancel_account <account>");
    }
    return input;
  }
  if (words.size() < 3) {
    return fail("too short");
  }
  if (!parse_number(words[1], input.account_id) || !parse_number(words[2], input.client_order_id)) {
    return fail("account and id are numbers");
  }
  std::size_t next = 3;
  // The options any kind of input may end with.
  const auto option = [&](std::string_view word) {
    if (word.starts_with("gw=")) {
      return parse_number(word.substr(3), input.gateway_id);
    }
    if (word.starts_with("order=")) {
      std::uint64_t number = 0;
      if (!parse_number(word.substr(6), number)) {
        return false;
      }
      // As printed: without the market's bits. Rule tables use market 1.
      input.order_id = number == 0 ? 0 : (std::uint64_t{1} << 48U) | number;
      return true;
    }
    return false;
  };

  if (words[0] == "new") {
    if (words.size() < 7) {
      return fail("new <account> <id> buy|sell <quantity> <symbol> <how>");
    }
    input.kind = InputKind::new_order;
    if (words[3] != "buy" && words[3] != "sell") {
      return fail("side is buy or sell");
    }
    input.side = words[3] == "buy" ? Side::buy : Side::sell;
    if (!parse_number(words[4], input.quantity)) {
      return fail("bad quantity");
    }
    input.symbol = Symbol(words[5]);
    next = 6;
    if (words[next] == "market") {
      input.type = OrderType::market;
      ++next;
    } else if (words[next] == "stop") {
      input.type = OrderType::stop;
      if (next + 1 >= words.size() || !parse_price(words[next + 1], input.stop_price)) {
        return fail("bad stop price");
      }
      next += 2;
    }
    if (next < words.size() && words[next].starts_with('@')) {
      if (input.type == OrderType::market || !parse_price(words[next].substr(1), input.price)) {
        return fail("bad price");
      }
      input.type = input.type == OrderType::stop ? OrderType::stop_limit : OrderType::limit;
      ++next;
    } else if (input.type == OrderType::limit) {
      return fail("how: @<price>, market, stop <price> or stop <price> @<price>");
    }
    for (; next < words.size(); ++next) {
      std::size_t index = 0;
      if (parse_name(words[next], kTimeInForce, index)) {
        input.time_in_force = static_cast<TimeInForce>(index);
      } else if (words[next] == "aon") {
        input.terms = Terms::all_or_none;
      } else if (words[next] == "hidden") {
        input.terms = Terms::hidden;
      } else if (words[next] == "midpoint") {
        input.terms = Terms::midpoint;
      } else if (words[next].starts_with("shows=")) {
        input.terms = Terms::iceberg;
        input.stop_price = std::strtoll(std::string(words[next].substr(6)).c_str(), nullptr, 10);
      } else if (words[next].starts_with("stp=") &&
                 parse_name(words[next].substr(4), kSelfTrade, index)) {
        input.self_trade_prevention = static_cast<SelfTradePrevention>(index);
      } else if (!option(words[next])) {
        return fail(std::format("unknown word '{}'", words[next]));
      }
    }
    return input;
  }

  if (words[0] == "cancel" || words[0] == "replace") {
    const bool is_replace = words[0] == "replace";
    if (words.size() < (is_replace ? 6U : 5U) ||
        !parse_number(words[3], input.original_client_order_id)) {
      return fail(is_replace ? "replace <account> <id> <order's id> <symbol> <quantity> …"
                             : "cancel <account> <id> <order's id> <symbol>");
    }
    input.kind = is_replace ? InputKind::replace : InputKind::cancel;
    input.symbol = Symbol(words[4]);
    next = 5;
    if (is_replace) {
      if (!parse_number(words[5], input.quantity)) {
        return fail("bad quantity");
      }
      next = 6;
      if (next < words.size() && words[next].starts_with('@')) {
        if (!parse_price(words[next].substr(1), input.price)) {
          return fail("bad price");
        }
        ++next;
      }
      if (next + 1 < words.size() && words[next] == "stop") {
        if (!parse_price(words[next + 1], input.stop_price)) {
          return fail("bad stop price");
        }
        next += 2;
      }
    }
    for (; next < words.size(); ++next) {
      if (!option(words[next])) {
        return fail(std::format("unknown word '{}'", words[next]));
      }
    }
    return input;
  }

  if (words[0] == "masscancel") {
    input.kind = InputKind::mass_cancel;
    input.scope = MassCancelScope::all_orders;
    for (; next < words.size(); ++next) {
      if (option(words[next])) {
        continue;
      }
      if (input.scope == MassCancelScope::symbol_orders) {
        return fail(std::format("unknown word '{}'", words[next]));
      }
      input.scope = MassCancelScope::symbol_orders;
      input.symbol = Symbol(words[next]);
    }
    return input;
  }
  if (words[0] == "timer") {
    input.kind = InputKind::timer;
    return input;
  }
  if (words[0] == "take") {
    input.kind = InputKind::take_orders;
    for (; next < words.size(); ++next) {
      if (!option(words[next])) {
        return fail(std::format("unknown word '{}'", words[next]));
      }
    }
    return input;
  }
  return fail("starts with new, cancel, replace, masscancel, take, timer or admin");
}

std::string to_text(const Input& input) {
  std::string text;
  const std::string symbol = input.symbol.text().data();
  switch (input.kind) {
    case InputKind::new_order:
      text = std::format("new {} {} {} {} {} {}", input.account_id, input.client_order_id,
                         side_text(input.side), input.quantity, symbol,
                         how_text(input.type, input.price, input.stop_price));
      if (input.time_in_force != TimeInForce::day) {
        text += std::format(" {}", kTimeInForce.at(static_cast<std::size_t>(input.time_in_force)));
      }
      switch (input.terms) {
        case Terms::none:
          break;
        case Terms::all_or_none:
          text += " aon";
          break;
        case Terms::iceberg:
          text += std::format(" shows={}", input.stop_price);
          break;
        case Terms::hidden:
          text += " hidden";
          break;
        case Terms::midpoint:
          text += " midpoint";
          break;
      }
      if (input.self_trade_prevention != SelfTradePrevention::account_default) {
        text += std::format(" stp={}",
                            kSelfTrade.at(static_cast<std::size_t>(input.self_trade_prevention)));
      }
      break;
    case InputKind::cancel:
      text = std::format("cancel {} {} {} {}", input.account_id, input.client_order_id,
                         input.original_client_order_id, symbol);
      break;
    case InputKind::replace:
      text = std::format("replace {} {} {} {} {} @{} stop {}", input.account_id,
                         input.client_order_id, input.original_client_order_id, symbol,
                         input.quantity, price_text(input.price), price_text(input.stop_price));
      break;
    case InputKind::mass_cancel:
      text = std::format("masscancel {} {}", input.account_id, input.client_order_id);
      if (input.scope == MassCancelScope::symbol_orders) {
        text += " " + symbol;
      }
      break;
    case InputKind::timer:
      text = std::format("timer {} {}", input.account_id, input.client_order_id);
      break;
    case InputKind::take_orders:
      text = std::format("take {} {}", input.account_id, input.client_order_id);
      break;
    case InputKind::admin:
      text = std::format("admin {}", kAdmin.at(static_cast<std::size_t>(input.admin_action)));
      if (input.admin_action == AdminAction::cancel_account_orders) {
        text += std::format(" {}", input.account_id);
      } else if (input.symbol != Symbol()) {
        text += " " + symbol;
      }
      if (input.admin_action == AdminAction::set_band_percent) {
        text += std::format(" {}", input.quantity);
      }
      return text;
  }
  if (input.order_id != 0) {
    text += std::format(" order={}", input.order_id & kOrderNumberMask);
  }
  if (input.gateway_id != 1) {
    text += std::format(" gw={}", input.gateway_id);
  }
  return text;
}

}  // namespace dse::engine::test
