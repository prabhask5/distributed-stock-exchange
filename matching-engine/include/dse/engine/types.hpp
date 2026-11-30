#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

/// The vocabulary of the matching engine (specs 04 and 05): what goes into a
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

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
  return side == Side::buy ? Side::sell : Side::buy;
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
  /// A timer the market asked for has come due (spec 04): `client_order_id` is the timer's id.
  timer,
};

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
  Price stop_price = 0;
  Quantity quantity = 0;
  std::int64_t expire_time = 0;
  InputKind kind = InputKind::new_order;
  Side side = Side::buy;
  OrderType type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  SelfTradePrevention self_trade_prevention = SelfTradePrevention::account_default;
  MassCancelScope scope = MassCancelScope::symbol_orders;
  bool all_or_none = false;
  /// Makes the record whole words with no bytes left undefined: it is written to the journal as it
  /// is.
  std::uint8_t reserved = 0;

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
  std::uint32_t affected_orders = 0;
  ExecType exec_type = ExecType::order_accepted;
  OrderStatus order_status = OrderStatus::open;
  RejectReason reject_reason = RejectReason::none;
  Side side = Side::buy;
  OrderType type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  bool aggressor = false;

  friend bool operator==(const Report&, const Report&) = default;
};

/// A trade print.
struct Trade {
  Symbol symbol;
  std::uint64_t trade_id = 0;
  Price price = 0;
  Quantity quantity = 0;
  Side aggressor = Side::buy;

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

/// A symbol's statistics after an input that traded.
struct Statistics {
  Symbol symbol;
  Price open = 0;
  Price high = 0;
  Price low = 0;
  Price last = 0;
  Quantity volume = 0;
  std::int64_t notional = 0;

  friend bool operator==(const Statistics&, const Statistics&) = default;
};

/// The largest quantity an order may have. Keeps every sum of quantities and
/// every price × quantity of a book inside 64 bits.
inline constexpr Quantity kMaxQuantity = 1'000'000'000;
/// The largest price an order may have: $100,000,000.
inline constexpr Price kMaxPrice = 1'000'000'000'000;

/// Up to this many price steps; an instrument without its own uses the default table (spec 05).
inline constexpr std::size_t kMaxTickRules = 8;

/// Prices at or above `from_price` move in steps of `tick`.
struct TickRule {
  Price from_price = 0;
  Price tick = 1;
};

struct Instrument {
  Symbol symbol;
  /// Where the price ladder is centred until the bands move it (spec 04).
  Price reference_price = 0;
  /// Ascending by `from_price`, the first starting at 0; `tick_rules` of them are used.
  std::array<TickRule, kMaxTickRules> tick_table{};
  std::size_t tick_rules = 0;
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
