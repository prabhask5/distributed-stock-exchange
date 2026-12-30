#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "dse/common/schedule.hpp"
#include "dse/data/database.hpp"

/// What the data service keeps of the engines' output (§ Data service): every
/// execution report, every order's latest state, every print, the last
/// prices, and the balances and positions that follow from the trades.
///
/// A market's execution reports are applied in the order of their
/// `report_seq`, each once: a report at or before the last one applied
/// changes nothing. That is what lets the consumer ask for a range again
/// after a crash without counting anything twice.
namespace dse::data {

/// The numbers of `idl/exec.idl` and `idl/common.idl` that the ledger acts on.
namespace code {
inline constexpr std::int64_t kBuy = 0;
inline constexpr std::int64_t kOrderAccepted = 0;
inline constexpr std::int64_t kTrade = 1;
inline constexpr std::int64_t kCanceled = 2;
inline constexpr std::int64_t kReplaced = 3;
inline constexpr std::int64_t kRejected = 4;
inline constexpr std::int64_t kExpired = 5;
inline constexpr std::int64_t kRestated = 6;
inline constexpr std::int64_t kTradeBreak = 9;
inline constexpr std::int64_t kOrdersTaken = 10;
/// An order is open in statuses 0 (open) and 1 (partially filled).
inline constexpr std::int64_t kLastOpenStatus = 1;
}  // namespace code

/// An execution report, field for field.
struct Execution {
  std::int64_t market_id = 0;
  /// Its number among all the market's reports: what it is applied by.
  std::int64_t report_seq = 0;
  std::int64_t market_seq = 0;
  std::int64_t stream_seq = 0;
  std::int64_t time = 0;
  std::int64_t gateway_id = 0;
  std::int64_t account_id = 0;
  std::int64_t client_order_id = 0;
  std::int64_t original_client_order_id = 0;
  std::int64_t order_id = 0;
  std::int64_t exec_id = 0;
  std::int64_t exec_type = 0;
  std::int64_t order_status = 0;
  std::int64_t reject_reason = 0;
  std::string symbol;
  std::int64_t side = 0;
  std::int64_t type = 0;
  std::int64_t time_in_force = 0;
  std::int64_t price = 0;
  std::int64_t stop_price = 0;
  std::int64_t quantity = 0;
  std::int64_t last_price = 0;
  std::int64_t last_quantity = 0;
  std::int64_t cumulative_quantity = 0;
  std::int64_t leaves_quantity = 0;
  std::int64_t cumulative_notional = 0;
  std::int64_t trade_id = 0;
  std::int64_t aggressor = 0;
  std::int64_t trade_condition = 0;
  std::int64_t affected_orders = 0;
  /// What the exchange takes for the trade, less than nothing for a reward; and how the order
  /// shows.
  std::int64_t fee = 0;
  std::int64_t display = 0;
  std::int64_t display_quantity = 0;

  friend bool operator==(const Execution&, const Execution&) = default;
};

/// A print from a market's market data.
struct Print {
  std::int64_t market_id = 0;
  std::int64_t stream_seq = 0;
  std::int64_t trade_id = 0;
  std::string symbol;
  std::int64_t time = 0;
  std::int64_t price = 0;
  std::int64_t quantity = 0;
  std::int64_t aggressor = 0;
  std::int64_t condition = 0;
};

/// A symbol's prices from its statistics.
struct Prices {
  std::int64_t market_id = 0;
  std::int64_t stream_seq = 0;
  std::string symbol;
  std::int64_t time = 0;
  /// 0 when the symbol has not traded today: the last price kept is then left alone.
  std::int64_t last = 0;
  std::int64_t previous_close = 0;
};

struct Account {
  std::int64_t account_id = 0;
  /// `guest`, `github` or `bot`.
  std::string kind = "guest";
  std::string display_name;
  std::optional<std::int64_t> github_id;
  std::string github_login;
  std::int64_t self_trade_prevention = 1;
  std::int64_t starting_balance = 0;
  std::int64_t created_at = 0;
  std::int64_t last_seen_at = 0;

  friend bool operator==(const Account&, const Account&) = default;
};

struct Position {
  std::string symbol;
  std::int64_t quantity = 0;
  /// What the shares cost: see `dse::cost_after`.
  std::int64_t cost = 0;

  friend bool operator==(const Position&, const Position&) = default;
};

/// The ledger on one connection, with its statements prepared once. For the
/// store's writer: every call is to be inside a transaction of the caller's.
class Ledger {
 public:
  [[nodiscard]] static std::expected<Ledger, std::string> on(Database& database);

  /// Creates the account with its starting balance as cash.
  [[nodiscard]] std::expected<void, std::string> create_account(const Account& account);

  /// Applies one report: keeps it, brings its order up to date, and for a
  /// trade moves cash and shares. False, changing nothing, when the market's
  /// reports have already been applied that far.
  ///
  /// Of a simulated trader only its trades are kept, and its orders while they are open: it puts
  /// a quote, moves it and pulls it a thousand times a second, which nobody asks about.
  [[nodiscard]] std::expected<bool, std::string> apply(const Execution& execution);

  /// Keeps a print; one that is already there is left as it is.
  [[nodiscard]] std::expected<void, std::string> apply(const Print& print);

  /// Keeps the prints of the trades that are newer than the market's last print and are among its
  /// newest reports: for when the market's data was lost and its reports were not.
  [[nodiscard]] std::expected<std::int64_t, std::string> print_what_was_reported(
      std::int64_t market_id);

  /// Keeps a symbol's last price and previous close.
  [[nodiscard]] std::expected<void, std::string> apply(const Prices& prices);

 private:
  Ledger() = default;
  [[nodiscard]] std::expected<void, std::string> market_data_read_to(std::int64_t market_id,
                                                                     std::int64_t stream_seq);

  [[nodiscard]] std::expected<bool, std::string> is_bot(std::int64_t account_id);
  [[nodiscard]] std::expected<void, std::string> keep(const Execution& execution);
  [[nodiscard]] std::expected<void, std::string> bring_order_up_to_date(const Execution& execution,
                                                                        bool bot);
  [[nodiscard]] std::expected<bool, std::string> keep(const Print& print);
  [[nodiscard]] std::expected<void, std::string> add_to_candles(const Print& print);

  std::vector<Statement> statements_;
  /// Each market's trading day, for telling which day a print belongs to.
  std::vector<std::pair<std::int64_t, trading::Schedule>> schedules_;
  /// Whether an account is a simulated trader's, which it is for good.
  std::unordered_map<std::int64_t, bool> bots_;
  Database* database_ = nullptr;
};

/// The candle intervals kept, in seconds (§ Data service).
inline constexpr std::array<std::int64_t, 4> kCandleIntervals{1, 60, 300, 3600};

/// The trading day of `market`'s schedule that `time` is in, and when that
/// day is taken to start: what a day's statistics are kept by. Nothing for a
/// market the database does not have.
struct TradingDay {
  std::int64_t day = 0;
  std::int64_t start_time = 0;

  friend bool operator==(const TradingDay&, const TradingDay&) = default;
};
[[nodiscard]] std::expected<std::optional<TradingDay>, std::string> trading_day_of(
    Database& database, std::int64_t market_id, std::int64_t time);

/// How far a market's streams have been applied: its execution reports by
/// `report_seq`, its market data by `stream_seq`. 0 for none.
struct AppliedTo {
  std::int64_t report_seq = 0;
  std::int64_t md_stream_seq = 0;

  friend bool operator==(const AppliedTo&, const AppliedTo&) = default;
};
[[nodiscard]] std::expected<AppliedTo, std::string> applied_to(Database& database,
                                                               std::int64_t market_id);

[[nodiscard]] std::expected<std::optional<Account>, std::string> find_account(
    Database& database, std::int64_t account_id);
[[nodiscard]] std::expected<std::int64_t, std::string> cash_of(Database& database,
                                                               std::int64_t account_id);
/// By symbol.
[[nodiscard]] std::expected<std::vector<Position>, std::string> positions_of(
    Database& database, std::int64_t account_id);

/// Whether the balances and positions kept are what the accounts' starting
/// balances and the executions give: derived state checked against its source.
[[nodiscard]] std::expected<bool, std::string> ledger_is_consistent(Database& database);

/// Makes the balances and positions again from the accounts and the
/// executions (`dse-data-service rebuild`), in the caller's transaction.
[[nodiscard]] std::expected<void, std::string> rebuild(Database& database);

}  // namespace dse::data
