#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

#include "dse/engine/schedule.hpp"

/// The vocabulary of the matching engine (§ Matching engine and § Market rules): what goes into a
/// market and what comes out of it. Everything here is a fixed-size, trivially
/// copyable value, because inputs are journaled as they are and nothing on the
/// matching path owns memory.
namespace dse::engine {

/// A price in ticks of 1/10,000 dollar.
using Price = std::int64_t;
/// A quantity of shares.
using Quantity = std::int64_t;

// The numeric values of these enumerations are those of the wire types (idl/common.idl).
enum class Side : std::uint8_t { buy, sell };
enum class OrderType : std::uint8_t { limit, market, stop, stop_limit };
enum class TimeInForce : std::uint8_t {
  day,
  good_till_cancel,
  at_the_open,
  immediate_or_cancel,
  fill_or_kill,
  good_till_date,
  at_the_close,
};
enum class SelfTradePrevention : std::uint8_t {
  /// The account's own setting, which the gateway resolves; the engine treats it as cancel newest.
  account_default,
  cancel_newest,
  cancel_oldest,
  cancel_both,
  decrement_and_cancel,
};
/// What an order asks for besides its price (§ Market rules, "Orders that do not show"): one of
/// them at most. The values are in journals and snapshots.
enum class Terms : std::uint8_t {
  none,
  all_or_none,
  /// It shows so many shares at a time, and the rest when those are gone.
  iceberg,
  /// It rests at its price and is not shown.
  hidden,
  /// It rests, not shown, in the middle between the best bid and the best offer, wherever that is.
  midpoint,
};
enum class RejectReason : std::uint8_t {
  none,
  unknown_symbol,
  market_closed,
  symbol_halted,
  invalid_price_increment,
  invalid_quantity,
  price_outside_bands,
  tif_not_valid_in_phase,
  duplicate_client_order_id,
  unknown_order,
  too_late_to_cancel,
  exchange_busy,
  insufficient_buying_power,
  insufficient_shares,
  order_too_large,
  rate_limit_exceeded,
  protocol_version_mismatch,
  // The two below are the gateway's (§ Gateway); an engine never gives them.
  too_many_open_orders,
  request_pending,
};
enum class ExecType : std::uint8_t {
  order_accepted,
  trade,
  canceled,
  replaced,
  rejected,
  expired,
  /// The exchange changed the order: its quantity was decremented by self-trade prevention.
  restated,
  cancel_rejected,
  mass_cancel_done,
  trade_break,
  /// The answer to `take_orders`: `affected_orders` of the account are the asking gateway's now.
  orders_taken,
};
enum class OrderStatus : std::uint8_t {
  open,
  partially_filled,
  filled,
  closed_canceled,
  closed_rejected,
  closed_expired,
};
enum class MassCancelScope : std::uint8_t { symbol_orders, all_orders };
/// How a trade came about: in continuous matching, or in one of the crosses.
enum class TradeCondition : std::uint8_t { regular, opening_cross, closing_cross, reopening_cross };

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
  return side == Side::buy ? Side::sell : Side::buy;
}

/// What the exchange takes for a trade, in 1/10,000 of a dollar (§ Market rules, "Fees and
/// rewards"): who takes from the book pays 0.3 cents a share and who waited in it gets 0.2; of a
/// price under a dollar the taker pays 0.3 % and nobody gets anything. A cross is free.
[[nodiscard]] constexpr std::int64_t fee_of(Price price, Quantity quantity,
                                            bool aggressor) noexcept {
  constexpr Price kDollar = 10'000;
  if (price < kDollar) {
    return aggressor ? price * quantity * 3 / 1'000 : 0;
  }
  return (aggressor ? 30 : -20) * quantity;
}

/// A symbol of up to eight characters, packed into one integer so that it is
/// compared, hashed and journaled as one.
struct Symbol {
  std::uint64_t key = 0;

  constexpr Symbol() = default;
  /// Characters beyond the eighth are not part of a symbol.
  explicit constexpr Symbol(std::string_view text) noexcept {
    for (std::size_t i = 0; i < text.size() && i < 8; ++i) {
      key |= static_cast<std::uint64_t>(static_cast<unsigned char>(text[i])) << (8 * i);
    }
  }

  /// The characters, without padding.
  [[nodiscard]] std::array<char, 9> text() const noexcept {
    std::array<char, 9> characters{};
    for (std::size_t i = 0; i < 8; ++i) {
      characters.at(i) = static_cast<char>((key >> (8 * i)) & 0xFFU);
    }
    return characters;
  }

  friend constexpr bool operator==(Symbol, Symbol) = default;
};

enum class InputKind : std::uint8_t {
  new_order,
  cancel,
  replace,
  mass_cancel,
  /// A timer the market asked for has come due (§ Matching engine): `client_order_id` is the
  /// timer's id.
  timer,
  /// An operator's command (§ Matching engine): `admin_action` says which, about `symbol`
  /// or `account_id`; `quantity` is its parameter.
  admin,
  /// The gateway of the input has taken the account (its lease): the
  /// account's open orders are that gateway's from now on.
  take_orders,
};

/// What an operator can tell a market to do (§ Matching engine).
enum class AdminAction : std::uint8_t {
  halt_symbol,
  resume_symbol,
  /// Every symbol of the market, as if each were halted or resumed.
  halt_market,
  resume_market,
  /// `quantity` is the symbol's band percentage in hundredths of a percent; 0 for the rule's.
  set_band_percent,
  cancel_account_orders,
  end_trading_day,
};

/// Why a symbol is not trading while its market is.
enum class HaltReason : std::uint8_t { not_halted, limit_state_pause, administrative };

/// One input to a market, as the sequencer stamped it: the journal's record.
struct Input {
  /// Counts the market's inputs from 1.
  std::uint64_t input_seq = 0;
  /// Session time in nanoseconds; the only time the engine knows.
  std::int64_t timestamp = 0;
  std::uint64_t gateway_id = 0;
  std::uint64_t account_id = 0;
  /// The gateway's id for this request.
  std::uint64_t client_order_id = 0;
  /// The order a cancel or replace names: by the gateway's id for it, or by
  /// the exchange's when that is not 0.
  std::uint64_t original_client_order_id = 0;
  std::uint64_t order_id = 0;
  Symbol symbol;
  Price price = 0;
  /// Of an iceberg order, which is never a stop, the shares it shows at a time.
  Price stop_price = 0;
  Quantity quantity = 0;
  std::int64_t expire_time = 0;
  InputKind kind = InputKind::new_order;
  Side side = Side::buy;
  OrderType type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  SelfTradePrevention self_trade_prevention = SelfTradePrevention::account_default;
  MassCancelScope scope = MassCancelScope::symbol_orders;
  Terms terms = Terms::none;
  /// Which command an `admin` input is. With it the record is whole words with no bytes left
  /// undefined: it is written to the journal as it is.
  AdminAction admin_action = AdminAction::halt_symbol;

  friend bool operator==(const Input&, const Input&) = default;
};
static_assert(sizeof(Input) == 104);
static_assert(std::has_unique_object_representations_v<Input>);

/// An execution report: what happened to one order because of one input.
struct Report {
  std::uint64_t gateway_id = 0;
  std::uint64_t account_id = 0;
  /// The request this answers (for a fill of a resting order, the order's own id).
  std::uint64_t client_order_id = 0;
  std::uint64_t original_client_order_id = 0;
  std::uint64_t order_id = 0;
  std::uint64_t exec_id = 0;
  std::uint64_t trade_id = 0;
  Symbol symbol;
  Price price = 0;
  Price stop_price = 0;
  Quantity quantity = 0;
  Price last_price = 0;
  Quantity last_quantity = 0;
  Quantity cumulative_quantity = 0;
  Quantity leaves_quantity = 0;
  std::int64_t cumulative_notional = 0;
  /// Of an iceberg order, the shares it shows at a time.
  Quantity display_quantity = 0;
  /// Of a trade: what the exchange takes, less than nothing when it gives (`fee_of`).
  std::int64_t fee = 0;
  std::uint32_t affected_orders = 0;
  ExecType exec_type = ExecType::order_accepted;
  OrderStatus order_status = OrderStatus::open;
  RejectReason reject_reason = RejectReason::none;
  Side side = Side::buy;
  OrderType type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  /// True on the report of the side that took liquidity; neither side of a cross did.
  bool aggressor = false;
  TradeCondition condition = TradeCondition::regular;
  Terms terms = Terms::none;

  friend bool operator==(const Report&, const Report&) = default;
};

/// An order a market has not got but has to close: it was open in a journal that is lost.
struct Leftover {
  std::uint64_t order_id = 0;
  std::uint64_t account_id = 0;
  std::uint64_t gateway_id = 0;
  std::uint64_t client_order_id = 0;
  Symbol symbol;
  Price limit_price = 0;
  Price stop_price = 0;
  Quantity quantity = 0;
  Quantity cumulative_quantity = 0;
  std::int64_t cumulative_notional = 0;
  Side side = Side::buy;
  OrderType type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  std::array<std::uint8_t, 5> reserved{};
};
static_assert(std::has_unique_object_representations_v<Leftover>);

/// A trade print.
struct Trade {
  Symbol symbol;
  std::uint64_t trade_id = 0;
  Price price = 0;
  Quantity quantity = 0;
  /// The side that took liquidity; `buy` in a cross, where no side did.
  Side aggressor = Side::buy;
  TradeCondition condition = TradeCondition::regular;

  friend bool operator==(const Trade&, const Trade&) = default;
};

/// The new state of one price level; quantity 0 removes it.
struct LevelUpdate {
  Symbol symbol;
  Price price = 0;
  Quantity quantity = 0;
  std::uint32_t order_count = 0;
  Side side = Side::buy;

  friend bool operator==(const LevelUpdate&, const LevelUpdate&) = default;
};

/// A symbol's statistics after an input that changed any of them.
struct Statistics {
  Symbol symbol;
  /// The last trade of the trading day before; the instrument's reference price before any.
  Price previous_close = 0;
  Price open = 0;
  Price high = 0;
  Price low = 0;
  Price last = 0;
  Quantity volume = 0;
  std::int64_t notional = 0;
  /// What the price bands are around, and the bands: nothing trades outside them (§ Market rules).
  Price reference_price = 0;
  Price lower_band = 0;
  Price upper_band = 0;
  /// 1 while the best bid is at the upper band or the best offer at the lower.
  std::uint8_t limit_state = 0;
  std::array<std::uint8_t, 7> reserved{};

  friend bool operator==(const Statistics&, const Statistics&) = default;
};

/// A symbol has stopped trading while its market trades, or trades again
/// (`not_halted`).
struct HaltUpdate {
  Symbol symbol;
  /// When a pause is due to end with its reopening cross; 0 when nothing says.
  std::int64_t scheduled_reopen = 0;
  HaltReason reason = HaltReason::not_halted;

  friend bool operator==(const HaltUpdate&, const HaltUpdate&) = default;
};

/// The market has entered a phase.
struct PhaseUpdate {
  Symbol symbol;
  /// When the phase is due to end; 0 when nothing says.
  std::int64_t scheduled_end = 0;
  Phase phase = Phase::closed;

  friend bool operator==(const PhaseUpdate&, const PhaseUpdate&) = default;
};

/// What a cross would do if it ran now (§ Market rules): published during a call.
struct Indicative {
  Symbol symbol;
  /// The price the cross would be at; meaningless when `has_price` is false.
  Price price = 0;
  /// What would trade at that price, and what would be left over on `imbalance_side`.
  Quantity matched_quantity = 0;
  Quantity imbalance_quantity = 0;
  Side imbalance_side = Side::buy;
  /// False when no price would trade anything.
  bool has_price = false;

  friend bool operator==(const Indicative&, const Indicative&) = default;
};

/// What a market's timers are for (§ Matching engine). A timer's id says which, for
/// which of the market's books (0 when it is for the market), and in which
/// generation of the market's phases or of that book's halts: a timer whose
/// generation is no longer the current one is stale and its input is ignored.
enum class TimerKind : std::uint8_t {
  /// Sent once by the engine to a market that has just started.
  wake,
  /// The market's phase is due to end.
  phase_end,
  /// A second has passed in a call: publish the indicative prices.
  indicative,
  /// The bands narrow after the start of continuous trading, or widen before its end.
  bands,
  /// A symbol has been in limit state for 15 session-seconds.
  limit_state,
  /// A symbol's pause is due to end.
  reopen,
  /// A second has passed for a symbol that waits for its reopening cross.
  symbol_indicative,
};

[[nodiscard]] constexpr std::uint64_t timer_id(TimerKind kind, std::uint16_t book,
                                               std::uint32_t generation) noexcept {
  return (static_cast<std::uint64_t>(kind) << 56U) | (std::uint64_t{book} << 32U) | generation;
}
[[nodiscard]] constexpr TimerKind timer_kind(std::uint64_t id) noexcept {
  return static_cast<TimerKind>(id >> 56U);
}
[[nodiscard]] constexpr std::uint32_t timer_generation(std::uint64_t id) noexcept {
  return static_cast<std::uint32_t>(id);
}
[[nodiscard]] constexpr std::uint16_t timer_book(std::uint64_t id) noexcept {
  return static_cast<std::uint16_t>(id >> 32U);
}

/// A market's request to be given a `timer` input at session time `due`.
struct TimerRequest {
  std::int64_t due = 0;
  std::uint64_t timer_id = 0;
  std::uint16_t market_id = 0;
  std::array<std::uint8_t, 6> reserved{};

  friend bool operator==(const TimerRequest&, const TimerRequest&) = default;
};
static_assert(std::has_unique_object_representations_v<TimerRequest>);

/// The largest quantity an order may have. Keeps every sum of quantities and
/// every price × quantity of a book inside 64 bits.
inline constexpr Quantity kMaxQuantity = 1'000'000'000;
/// The largest price an order may have: $100,000,000.
inline constexpr Price kMaxPrice = 1'000'000'000'000;

/// Up to this many price steps; an instrument without its own uses the default table (§ Market
/// rules).
inline constexpr std::size_t kMaxTickRules = 8;

/// Prices at or above `from_price` move in steps of `tick`.
struct TickRule {
  Price from_price = 0;
  Price tick = 1;
};

struct Instrument {
  Symbol symbol;
  /// Where the price ladder is centred until the bands move it (§ Matching engine).
  Price reference_price = 0;
  /// Ascending by `from_price`, the first starting at 0; `tick_rules` of them are used.
  std::array<TickRule, kMaxTickRules> tick_table{};
  std::size_t tick_rules = 0;
  /// The Limit Up–Limit Down tier, 1 or 2: how wide the bands are above $3 (§ Market rules).
  std::uint8_t tier = 1;
};

/// The default tick table: $0.0001 below $1.00 and $0.01 from there.
[[nodiscard]] constexpr Instrument make_instrument(std::string_view symbol,
                                                   Price reference_price) noexcept {
  Instrument instrument;
  instrument.symbol = Symbol(symbol);
  instrument.reference_price = reference_price;
  instrument.tick_table.at(0) = {.from_price = 0, .tick = 1};
  instrument.tick_table.at(1) = {.from_price = 10'000, .tick = 100};
  instrument.tick_rules = 2;
  return instrument;
}

}  // namespace dse::engine
