#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "dse/wire/common.hpp"

/// Pre-trade risk (spec 07): what an account's open orders have set aside of
/// its cash and its shares, and whether there is room for one more. One
/// gateway holds an account at a time (its lease), so what is here is the
/// whole of the account's orders.
namespace dse::gateway {

/// Price × quantity, in the price's units (1/10,000 of a dollar).
using Money = std::int64_t;

/// A symbol as eight characters in a number, as the engine keeps it.
using SymbolKey = std::uint64_t;
[[nodiscard]] constexpr SymbolKey symbol_key(std::string_view text) noexcept {
  SymbolKey key = 0;
  for (std::size_t i = 0; i < text.size() && i < 8; ++i) {
    key |= static_cast<SymbolKey>(static_cast<unsigned char>(text[i])) << (8 * i);
  }
  return key;
}

struct RiskLimits {
  std::int64_t max_order_quantity = 1'000'000;
  /// $10,000,000.
  Money max_order_notional = 10'000'000LL * 10'000;
  std::size_t max_open_orders = 500;
};

/// What an order sets aside: `reserve_price` is its limit, or for an order
/// without one the far band at the time, the most it can trade at.
struct OrderTerms {
  std::uint64_t client_order_id = 0;
  SymbolKey symbol = 0;
  bool buy = true;
  std::int64_t quantity = 0;
  std::int64_t reserve_price = 0;
};

struct Holding {
  SymbolKey symbol = 0;
  std::int64_t quantity = 0;

  friend bool operator==(const Holding&, const Holding&) = default;
};

/// One account's cash, shares and open orders.
///
/// An order sets aside from the moment it is placed here, before the engine
/// has it: a buy its `reserve_price` for each share still to fill, a sell
/// the shares. A fill moves cash and shares and frees what was set aside for
/// the part filled; a buy that fills below its reserve price frees the
/// difference. Shares bought can be sold at once, and the cash of a sale
/// spent at once. There is no selling of shares the account does not have.
///
/// Nothing allocates after construction except the first holding of a new symbol.
class AccountRisk {
 public:
  AccountRisk(Money cash, std::span<const Holding> holdings, const RiskLimits& limits);

  /// A new order. `NONE` when it is taken, and then it is set aside for; else
  /// why not: `ORDER_TOO_LARGE`, `TOO_MANY_OPEN_ORDERS`,
  /// `DUPLICATE_CLIENT_ORDER_ID` (of an order that is open),
  /// `INSUFFICIENT_BUYING_POWER`, `INSUFFICIENT_SHARES`, `INVALID_QUANTITY`.
  [[nodiscard]] wire::RejectReason place(const OrderTerms& terms);

  /// A replacement of open order `original` by `replacement` (its new id,
  /// total quantity and price; symbol and side are the original's). Until
  /// the engine answers, the order sets aside the most it could take either
  /// way: replaced at once, or filled on its old terms first and then
  /// replaced for what the new quantity adds. One
  /// replacement at a time: `REQUEST_PENDING` while another is on its way;
  /// `UNKNOWN_ORDER` for an order that is not open.
  [[nodiscard]] wire::RejectReason replace(std::uint64_t original, const OrderTerms& replacement);
  /// The engine made the replacement: the order goes on under its new id and terms.
  void replaced(std::uint64_t original);
  /// The engine refused it: the order is as it was.
  void replace_refused(std::uint64_t original);

  /// A fill of `quantity` at `price`.
  void filled(std::uint64_t client_order_id, std::int64_t quantity, std::int64_t price);
  /// The order is no longer open (cancelled, expired, rejected): what is left of it is freed.
  void closed(std::uint64_t client_order_id);
  /// The exchange changed the order: its price was brought to a band, or its
  /// quantity cut by self-trade prevention. `left` is what is still to fill.
  void restated(std::uint64_t client_order_id, std::int64_t reserve_price, std::int64_t left);

  [[nodiscard]] Money cash() const noexcept { return cash_; }
  [[nodiscard]] Money reserved_cash() const noexcept { return reserved_cash_; }
  [[nodiscard]] Money buying_power() const noexcept { return cash_ - reserved_cash_; }
  [[nodiscard]] std::int64_t position(SymbolKey symbol) const noexcept;
  [[nodiscard]] std::int64_t reserved_shares(SymbolKey symbol) const noexcept;
  [[nodiscard]] std::size_t open_orders() const noexcept { return open_; }
  [[nodiscard]] bool is_open(std::uint64_t client_order_id) const noexcept;

  /// Whether what is set aside is exactly what the open orders call for, and
  /// within what the account has. For tests.
  [[nodiscard]] bool consistent() const noexcept;

 private:
  struct Order {
    std::uint64_t id = 0;
    SymbolKey symbol = 0;
    bool buy = true;
    bool used = false;
    /// A replacement is on its way: its id, quantity and price.
    bool replacing = false;
    std::int64_t quantity = 0;
    std::int64_t filled = 0;
    std::int64_t reserve_price = 0;
    std::uint64_t new_id = 0;
    std::int64_t new_quantity = 0;
    std::int64_t new_reserve_price = 0;
  };
  struct Position {
    SymbolKey symbol = 0;
    std::int64_t quantity = 0;
    std::int64_t reserved = 0;
  };

  [[nodiscard]] Order* find(std::uint64_t id) noexcept;
  [[nodiscard]] const Order* find(std::uint64_t id) const noexcept;
  [[nodiscard]] Order* free_slot(std::uint64_t id) noexcept;
  void erase(Order& order) noexcept;
  void make_again() noexcept;
  [[nodiscard]] Position& position_of(SymbolKey symbol);
  [[nodiscard]] const Position* position_if(SymbolKey symbol) const noexcept;
  /// What the order sets aside now, in cash or in shares. While a
  /// replacement is on its way: the most it can still take whether it is
  /// replaced at once or fills on its old terms first.
  [[nodiscard]] static std::int64_t set_aside(const Order& order) noexcept;
  /// Takes what the order sets aside off the totals, or puts it on.
  void account_for(const Order& order, std::int64_t sign) noexcept;

  RiskLimits limits_;
  Money cash_ = 0;
  Money reserved_cash_ = 0;
  std::size_t open_ = 0;
  /// Open addressing by order id, at most half full of open orders. A slot
  /// whose order has gone keeps its id, so that searches go past it; when
  /// those and the open ones fill three quarters, the table is made again in
  /// `spare_`, which is why there are two.
  std::vector<Order> orders_;
  std::vector<Order> spare_;
  std::size_t once_used_ = 0;
  std::vector<Position> positions_;
};

}  // namespace dse::gateway
