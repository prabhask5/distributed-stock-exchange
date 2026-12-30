#include "dse/gateway/api/history.hpp"
#include "dse/dds/report_rows.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <utility>

#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/reasons.hpp"

namespace dse::gateway::api {
namespace {

[[nodiscard]] OrderType type_of(wire::OrderType type) {
  switch (type) {
    case wire::OrderType::LIMIT:
      return OrderType::limit;
    case wire::OrderType::MARKET:
      return OrderType::market;
    case wire::OrderType::STOP:
      return OrderType::stop;
    case wire::OrderType::STOP_LIMIT:
      return OrderType::stop_limit;
  }
  return OrderType::limit;
}

[[nodiscard]] TimeInForce time_in_force_of(wire::TimeInForce time_in_force) {
  switch (time_in_force) {
    case wire::TimeInForce::DAY:
      return TimeInForce::day;
    case wire::TimeInForce::GOOD_TILL_CANCEL:
      return TimeInForce::gtc;
    case wire::TimeInForce::AT_THE_OPEN:
      return TimeInForce::at_the_open;
    case wire::TimeInForce::IMMEDIATE_OR_CANCEL:
      return TimeInForce::ioc;
    case wire::TimeInForce::FILL_OR_KILL:
      return TimeInForce::fok;
    case wire::TimeInForce::GOOD_TILL_DATE:
      return TimeInForce::gtd;
    case wire::TimeInForce::AT_THE_CLOSE:
      return TimeInForce::at_the_close;
  }
  return TimeInForce::day;
}

[[nodiscard]] ExecKind kind_of(wire::ExecType type) {
  switch (type) {
    case wire::ExecType::ORDER_ACCEPTED:
      return ExecKind::accepted;
    case wire::ExecType::TRADE:
      return ExecKind::trade;
    case wire::ExecType::CANCELED:
      return ExecKind::canceled;
    case wire::ExecType::REPLACED:
      return ExecKind::replaced;
    case wire::ExecType::REJECTED:
      return ExecKind::rejected;
    case wire::ExecType::EXPIRED:
      return ExecKind::expired;
    case wire::ExecType::RESTATED:
      return ExecKind::restated;
    case wire::ExecType::CANCEL_REJECTED:
      return ExecKind::cancel_rejected;
    case wire::ExecType::MASS_CANCEL_DONE:
    case wire::ExecType::ORDERS_TAKEN:
      return ExecKind::mass_cancel_done;
    case wire::ExecType::TRADE_BREAK:
      return ExecKind::trade_break;
  }
  return ExecKind::accepted;
}

[[nodiscard]] OrderState state_of(wire::OrderStatus status) {
  switch (status) {
    case wire::OrderStatus::OPEN:
      return OrderState::open;
    case wire::OrderStatus::PARTIALLY_FILLED:
      return OrderState::partially_filled;
    case wire::OrderStatus::FILLED:
      return OrderState::filled;
    case wire::OrderStatus::CLOSED_CANCELED:
      return OrderState::canceled;
    case wire::OrderStatus::CLOSED_REJECTED:
      return OrderState::rejected;
    case wire::OrderStatus::CLOSED_EXPIRED:
      return OrderState::expired;
  }
  return OrderState::open;
}

[[nodiscard]] std::optional<std::string> price_if(std::int64_t price) {
  return price != 0 ? std::optional{price_text(price)} : std::nullopt;
}

/// `exec_id` as FIX has it in `17`: the engine's number within its market, or the gateway's own.
[[nodiscard]] std::string execution_id(const wire::ExecutionReport& report, std::uint64_t local) {
  return report.exec_id() == 0
             ? "G" + std::to_string(local)
             : "E" + std::to_string(report.market_id()) + "-" + std::to_string(report.exec_id());
}

[[nodiscard]] std::string_view kind_text(wire::AccountKind kind) {
  switch (kind) {
    case wire::AccountKind::GUEST:
      return "guest";
    case wire::AccountKind::GITHUB:
      return "github";
    case wire::AccountKind::BOT:
      return "bot";
  }
  return "guest";
}

[[nodiscard]] LeaderRow row_of(const wire::LeaderboardRow& row) {
  return {.rank = row.rank(),
          .name = row.display_name().c_str(),
          .kind = std::string{kind_text(row.kind())},
          .equity = price_text(row.equity()),
          .return_percent = percent_text(row.return_bp())};
}

[[nodiscard]] std::optional<std::string> next_of(std::uint64_t cursor) {
  return cursor != 0 ? std::optional{std::to_string(cursor)} : std::nullopt;
}

[[nodiscard]] int hex(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

}  // namespace

std::optional<std::string> average_cost(std::int64_t quantity, std::int64_t cost) {
  if (quantity == 0) {
    return std::nullopt;
  }
  // Of borrowed shares both are below nothing, and what is said is what they were sold at.
  const std::int64_t shares = quantity < 0 ? -quantity : quantity;
  const std::int64_t money = quantity < 0 ? -cost : cost;
  return price_text((money + (shares / 2)) / shares);
}

Side side_of(wire::Side side) noexcept { return side == wire::Side::BUY ? Side::buy : Side::sell; }

TradeCondition condition_of(wire::TradeCondition condition) noexcept {
  switch (condition) {
    case wire::TradeCondition::REGULAR:
      return TradeCondition::regular;
    case wire::TradeCondition::OPENING_CROSS:
      return TradeCondition::opening_cross;
    case wire::TradeCondition::CLOSING_CROSS:
      return TradeCondition::closing_cross;
    case wire::TradeCondition::REOPENING_CROSS:
      return TradeCondition::reopening_cross;
  }
  return TradeCondition::regular;
}

std::string time_text(std::int64_t unix_nanoseconds) {
  using std::chrono::duration_cast;
  const std::chrono::sys_time<std::chrono::microseconds> time{
      duration_cast<std::chrono::microseconds>(std::chrono::nanoseconds{unix_nanoseconds})};
  const auto day = std::chrono::floor<std::chrono::days>(time);
  const std::chrono::year_month_day date{day};
  const std::chrono::hh_mm_ss clock{time - day};
  std::string text = "0000-00-00T00:00:00.000000Z";
  const auto put = [&text](std::size_t at, std::size_t width, std::int64_t value) {
    for (std::size_t i = width; i-- > 0;) {
      text[at + i] = static_cast<char>('0' + (value % 10));
      value /= 10;
    }
  };
  put(0, 4, static_cast<int>(date.year()));
  put(5, 2, static_cast<unsigned>(date.month()));
  put(8, 2, static_cast<unsigned>(date.day()));
  put(11, 2, clock.hours().count());
  put(14, 2, clock.minutes().count());
  put(17, 2, clock.seconds().count());
  put(20, 6, clock.subseconds().count());
  return text;
}

std::optional<std::int64_t> read_time(std::string_view text) {
  constexpr std::size_t kToSeconds = 19;  // 2026-12-02T14:30:00
  if (text.size() <= kToSeconds || text.back() != 'Z' || text[4] != '-' || text[7] != '-' ||
      text[10] != 'T' || text[13] != ':' || text[16] != ':') {
    return std::nullopt;
  }
  bool digits = true;
  const auto number = [&](std::size_t at, std::size_t width) {
    std::int64_t value = 0;
    for (std::size_t i = at; i < at + width; ++i) {
      digits = digits && text[i] >= '0' && text[i] <= '9';
      value = (value * 10) + (text[i] - '0');
    }
    return value;
  };
  const std::int64_t year = number(0, 4);
  const std::int64_t month = number(5, 2);
  const std::int64_t day = number(8, 2);
  const std::int64_t hour = number(11, 2);
  const std::int64_t minute = number(14, 2);
  const std::int64_t second = number(17, 2);
  std::int64_t nanoseconds = 0;
  if (const std::string_view fraction = text.substr(kToSeconds, text.size() - kToSeconds - 1);
      !fraction.empty()) {
    if (fraction.front() != '.' || fraction.size() < 2 || fraction.size() > 10) {
      return std::nullopt;
    }
    nanoseconds = number(kToSeconds + 1, fraction.size() - 1);
    for (std::size_t i = fraction.size() - 1; i < 9; ++i) {
      nanoseconds *= 10;
    }
  }
  const std::chrono::year_month_day date{std::chrono::year{static_cast<int>(year)},
                                         std::chrono::month{static_cast<unsigned>(month)},
                                         std::chrono::day{static_cast<unsigned>(day)}};
  // From 1970 to 2200: every time the exchange has anything of, and nanoseconds since the
  // epoch that 64 bits hold (they run out in 2262).
  constexpr std::int64_t kFirstYear = 1970;
  constexpr std::int64_t kLastYear = 2200;
  if (!digits || !date.ok() || hour > 23 || minute > 59 || second > 59 || year < kFirstYear ||
      year > kLastYear) {
    return std::nullopt;
  }
  const std::int64_t days = std::chrono::sys_days{date}.time_since_epoch().count();
  return ((((((days * 24) + hour) * 60) + minute) * 60 + second) * 1'000'000'000) + nanoseconds;
}

Exec exec_of(const wire::ExecutionReport& report, std::uint64_t local, std::int64_t now) {
  const wire::ExecType type = report.exec_type();
  const bool traded = type == wire::ExecType::TRADE || type == wire::ExecType::TRADE_BREAK;
  const bool refused = report.reject_reason() != wire::RejectReason::NONE;
  const std::int64_t filled = report.cumulative_quantity();
  return {
      .v = kVersion,
      .exec_type = kind_of(type),
      .exec_id = execution_id(report, local),
      .order_id =
          report.order_id() != 0 ? std::optional{std::to_string(report.order_id())} : std::nullopt,
      .client_id = std::nullopt,
      .original_client_id = std::nullopt,
      .symbol = report.symbol().c_str(),
      .side = side_of(report.side()),
      .order_type = type_of(report.type()),
      .time_in_force = time_in_force_of(report.time_in_force()),
      .status = state_of(report.order_status()),
      .quantity = report.quantity(),
      .price = price_if(report.price()),
      .stop_price = price_if(report.stop_price()),
      .display = report.display() == wire::OrderDisplay::SHOWN
                     ? std::nullopt
                     : std::optional{static_cast<Display>(
                           static_cast<std::uint32_t>(report.display()) - 1)},
      .display_quantity = report.display() == wire::OrderDisplay::ICEBERG
                              ? std::optional{report.display_quantity()}
                              : std::nullopt,
      .leaves = report.leaves_quantity(),
      .filled = filled,
      // To the nearest ten-thousandth of a dollar.
      .average_price =
          filled > 0
              ? std::optional{price_text((report.cumulative_notional() + (filled / 2)) / filled)}
              : std::nullopt,
      .last_price = traded ? std::optional{price_text(report.last_price())} : std::nullopt,
      .last_quantity = traded ? std::optional{report.last_quantity()} : std::nullopt,
      .trade_id = traded ? std::optional{std::to_string(report.trade_id())} : std::nullopt,
      .fee = traded && report.fee() != 0 ? std::optional{price_text(report.fee())} : std::nullopt,
      .reason =
          refused ? std::optional{std::string{reason_code(report.reject_reason())}} : std::nullopt,
      .text =
          refused ? std::optional{std::string{reason_text(report.reject_reason())}} : std::nullopt,
      .affected = type == wire::ExecType::MASS_CANCEL_DONE ? std::optional{report.affected_orders()}
                                                           : std::nullopt,
      .time = time_text(report.timestamp() != 0 ? report.timestamp() : now)};
}

Candles candles_of(std::string symbol, std::uint32_t interval, const wire::HistoryPage& page) {
  Candles body{.v = kVersion,
               .symbol = std::move(symbol),
               .interval = interval,
               .candles = {},
               .next = next_of(page.next_cursor())};
  // Both kinds are candles on the wire, a day's too.
  if (page.rows()._d() == wire::HistoryKind::CANDLES ||
      page.rows()._d() == wire::HistoryKind::DAY_STATS) {
    for (const wire::Candle& candle : page.rows().candles()) {
      body.candles.push_back({.time = time_text(candle.start_time()),
                              .open = price_text(candle.open()),
                              .high = price_text(candle.high()),
                              .low = price_text(candle.low()),
                              .close = price_text(candle.close()),
                              .volume = candle.volume()});
    }
  }
  return body;
}

Trades trades_of(std::string symbol, const wire::HistoryPage& page) {
  Trades body{.v = kVersion,
              .symbol = std::move(symbol),
              .trades = {},
              .next = next_of(page.next_cursor())};
  if (page.rows()._d() == wire::HistoryKind::TRADES) {
    for (const wire::TradeRecord& trade : page.rows().trades()) {
      body.trades.push_back({.trade_id = std::to_string(trade.trade_id()),
                             .time = time_text(trade.time()),
                             .price = price_text(trade.price()),
                             .quantity = trade.quantity(),
                             .aggressor = side_of(trade.aggressor()),
                             .condition = condition_of(trade.condition())});
    }
  }
  return body;
}

Executions executions_of(const wire::HistoryPage& page) {
  Executions body{.v = kVersion, .executions = {}, .next = next_of(page.next_cursor())};
  if (page.rows()._d() == wire::HistoryKind::EXECUTIONS) {
    for (const wire::ExecutionReport& report :
         dds::reports_of(page.rows().executions(), page.more())) {
      body.executions.push_back(exec_of(report, 0, 0));
    }
  }
  return body;
}

Orders orders_of(const wire::OrderStatusPage& page, std::string_view symbol) {
  Orders body{.v = kVersion, .orders = {}, .next = next_of(page.next_cursor())};
  for (const wire::ExecutionReport& report : dds::reports_of(page)) {
    if (symbol.empty() || symbol == report.symbol().c_str()) {
      body.orders.push_back(exec_of(report, 0, 0));
    }
  }
  return body;
}

std::string percent_text(std::int64_t hundredths) {
  const std::uint64_t magnitude = hundredths < 0
                                      ? std::uint64_t{0} - static_cast<std::uint64_t>(hundredths)
                                      : static_cast<std::uint64_t>(hundredths);
  const std::uint64_t cents = magnitude % 100;
  return std::string{hundredths < 0 ? "-" : ""} + std::to_string(magnitude / 100) + "." +
         (cents < 10 ? "0" : "") + std::to_string(cents);
}

Leaderboard leaderboard_of(wire::LeaderboardPeriod period, const wire::LeaderboardPage& page) {
  Leaderboard body{.v = kVersion,
                   .period = period == wire::LeaderboardPeriod::PERIOD_DAY     ? "day"
                             : period == wire::LeaderboardPeriod::PERIOD_WEEK  ? "week"
                             : period == wire::LeaderboardPeriod::PERIOD_MONTH ? "month"
                                                                               : "all",
                   .rows = {},
                   .own = page.own().rank() != 0 ? std::optional{row_of(page.own())} : std::nullopt,
                   .accounts = page.accounts(),
                   .computed_at = page.computed_at() > 0
                                      ? std::optional{time_text(page.computed_at())}
                                      : std::nullopt};
  for (const wire::LeaderboardRow& row : page.rows()) {
    body.rows.push_back(row_of(row));
  }
  return body;
}

std::string write(const Candles& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Trades& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Orders& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Executions& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Leaderboard& body) { return glz::write_json(body).value_or(std::string{}); }

std::optional<std::string> query_value(std::string_view query, std::string_view name) {
  while (!query.empty()) {
    const auto end = query.find('&');
    const std::string_view pair = query.substr(0, end);
    query = end == std::string_view::npos ? std::string_view{} : query.substr(end + 1);
    if (pair.size() <= name.size() || !pair.starts_with(name) || pair[name.size()] != '=') {
      continue;
    }
    const std::string_view raw = pair.substr(name.size() + 1);
    std::string value;
    for (std::size_t i = 0; i < raw.size(); ++i) {
      if (raw[i] == '%' && i + 2 < raw.size() && hex(raw[i + 1]) >= 0 && hex(raw[i + 2]) >= 0) {
        value += static_cast<char>((hex(raw[i + 1]) * 16) + hex(raw[i + 2]));
        i += 2;
      } else {
        value += raw[i] == '+' ? ' ' : raw[i];
      }
    }
    return value;
  }
  return std::nullopt;
}

}  // namespace dse::gateway::api
