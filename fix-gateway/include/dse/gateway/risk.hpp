#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/id_table.hpp"
#include "dse/wire/common.hpp"

/// Pre-trade risk (§ Gateway): what an account's open orders have set aside of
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

/// The symbol a key is of, as text.
[[nodiscard]] inline std::string symbol_text(SymbolKey key) {
  std::string text;
  for (; key != 0; key >>= 8) {
    text += static_cast<char>(key & 0xFF);
  }
  return text;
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
  /// Whoever gave the order agrees to borrow for it: money for what the cash does not pay, shares
  /// for what the account does not have.
  bool borrow = false;
  /// A market maker, which borrows shares for a moment and need not find them first (§ Gateway,
  /// "Borrowing").
  bool makes_markets = false;
};

/// What a share of a symbol is worth now, to tell what an account that borrows is worth: its last
/// price, or 0 when none is known.
class Marks {
 public:
  Marks() = default;
  Marks(const Marks&) = delete;
  Marks& operator=(const Marks&) = delete;
  Marks(Marks&&) = delete;
  Marks& operator=(Marks&&) = delete;
  virtual ~Marks() = default;
  [[nodiscard]] virtual std::int64_t mark(SymbolKey symbol) const = 0;
  /// Shares of a symbol that are left to borrow, by everybody together.
  [[nodiscard]] virtual std::int64_t borrowable(SymbolKey /*symbol*/) const {
    return std::numeric_limits<std::int64_t>::max();
  }
};

/// § Gateway, "Borrowing": what an account has of its own must be half of all it has a stake in,
/// the shares it owes and its open orders with it, when it takes on more; and a quarter of what it
/// has and three tenths of what it owes at any time, or the exchange closes positions for it.
struct Standing {
  /// What the account is worth: its cash, its shares, less the shares it owes.
  Money equity = 0;
  /// What it has in shares and what it owes in shares, both above nothing.
  Money held = 0;
  Money owed = 0;
  /// What it borrows in money: how far its cash is below nothing.
  Money borrowed = 0;

  [[nodiscard]] Money needed() const noexcept { return (held / 4) + (owed / 10 * 3); }
  [[nodiscard]] bool too_low() const noexcept {
    return (borrowed > 0 || owed > 0) && equity < needed();
  }
};

struct Holding {
  SymbolKey symbol = 0;
  std::int64_t quantity = 0;
  /// What the shares cost (`dse::cost_after`).
  Money cost = 0;

  friend bool operator==(const Holding&, const Holding&) = default;
};

/// One account's cash, shares and open orders.
///
/// An order sets aside from the moment it is placed here, before the engine
/// has it: a buy its `reserve_price` for each share still to fill, a sell
/// the shares. A fill moves cash and shares and frees what was set aside for
/// the part filled; a buy that fills below its reserve price frees the
/// difference. Shares bought can be sold at once, and the cash of a sale
/// spent at once. Shares that the account does not have are sold, and cash that it does not have is
/// spent, only by an order that says so (`OrderTerms::borrow`), and only as far as § Gateway,
/// "Borrowing" allows. What takes a stake back is always allowed.
///
/// Nothing allocates after construction except the first holding of a new symbol.
class AccountRisk {
 public:
  AccountRisk(Money cash, std::span<const Holding> holdings, const RiskLimits& limits);

  /// A new order. `NONE` when it is taken, and then it is set aside for; else
  /// why not: `ORDER_TOO_LARGE`, `TOO_MANY_OPEN_ORDERS`,
  /// `DUPLICATE_CLIENT_ORDER_ID` (of an order that is open),
  /// `INSUFFICIENT_BUYING_POWER`, `INSUFFICIENT_SHARES`, `INVALID_QUANTITY`.
  /// `marks` is asked only when the order borrows or the account has borrowed; without it nobody
  /// borrows.
  [[nodiscard]] wire::RejectReason place(const OrderTerms& terms, const Marks* marks = nullptr);

  /// A replacement of open order `original` by `replacement` (its new id,
  /// total quantity and price; symbol and side are the original's). Until
  /// the engine answers, the order sets aside the most it could take either
  /// way: replaced at once, or filled on its old terms first and then
  /// replaced for what the new quantity adds. One
  /// replacement at a time: `REQUEST_PENDING` while another is on its way;
  /// `UNKNOWN_ORDER` for an order that is not open.
  [[nodiscard]] wire::RejectReason replace(std::uint64_t original, const OrderTerms& replacement,
                                           const Marks* marks = nullptr);
  /// The engine made the replacement: the order goes on under its new id and terms.
  void replaced(std::uint64_t original);
  /// The order is another than it was taken for: under this id, on these terms. For a replacement
  /// that was given up on and had been made all the same; one that was asked for since stays on
  /// its way.
  void became(std::uint64_t original, const OrderTerms& now);
  /// The engine refused it: the order is as it was, and gone if it filled meanwhile.
  void replace_refused(std::uint64_t original);

  /// A fill of `quantity` at `price`. `counted` when the cash and the shares the account was
  /// given have it already: then only the order moves on.
  void filled(std::uint64_t client_order_id, std::int64_t quantity, std::int64_t price,
              bool counted = false);
  /// A fill of an order that is not open here: `shares` more (or fewer) at `price`.
  void moved(SymbolKey symbol, std::int64_t shares, std::int64_t price);
  /// An order that is open at the engine and that this account did not
  /// place here (it was open when the gateway took the account, or its report
  /// came after the gateway had given up waiting for it): set aside for
  /// without asking whether there is room.
  void adopt(const OrderTerms& terms, std::int64_t filled);

  /// The account's cash and shares were changed from outside (a reset, a
  /// merge, a credit): what it has now. Its open orders stay as they are.
  void reset_to(Money cash, std::span<const Holding> holdings);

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
  /// Whether it owes cash or shares.
  [[nodiscard]] bool owes() const noexcept { return cash_ < 0 || short_positions_ > 0; }
  [[nodiscard]] Standing standing(const Marks& marks) const {
    return standing(cash_, positions_, marks);
  }
  /// What an order that borrows may still take on, in price × quantity.
  [[nodiscard]] Money borrowing_power(const Marks& marks) const {
    return borrowing_power(cash_, reserved_cash_, positions_, marks);
  }
  [[nodiscard]] std::size_t open_orders() const noexcept { return orders_.size(); }
  [[nodiscard]] bool is_open(std::uint64_t client_order_id) const noexcept;

  /// Whether what is set aside is exactly what the open orders call for, and
  /// within what the account has. For tests.
  [[nodiscard]] bool consistent() const noexcept;

  /// A symbol's shares, and how many of them open sell orders have set aside.
  struct Position {
    SymbolKey symbol = 0;
    /// Below nothing for shares that it owes.
    std::int64_t quantity = 0;
    std::int64_t reserved = 0;
    /// What the shares cost: kept through every fill as the data service keeps it.
    Money cost = 0;
  };
  /// The two of an account that another gateway has, by what that one says of it.
  [[nodiscard]] static Standing standing(Money cash, std::span<const Position> positions,
                                         const Marks& marks);
  [[nodiscard]] static Money borrowing_power(Money cash, Money reserved_cash,
                                             std::span<const Position> positions,
                                             const Marks& marks);
  /// Every symbol the account has had shares of or orders in, in no order.
  [[nodiscard]] std::span<const Position> positions() const noexcept { return positions_; }

 private:
  struct Order {
    std::uint64_t id = 0;
    SymbolKey symbol = 0;
    bool buy = true;
    /// A replacement is on its way: its id, quantity and price.
    bool replacing = false;
    std::int64_t quantity = 0;
    std::int64_t filled = 0;
    std::int64_t reserve_price = 0;
    std::uint64_t new_id = 0;
    std::int64_t new_quantity = 0;
    std::int64_t new_reserve_price = 0;
  };
  [[nodiscard]] Position& position_of(SymbolKey symbol);
  [[nodiscard]] const Position* position_if(SymbolKey symbol) const noexcept;
  /// What the order sets aside now, in cash or in shares. While a
  /// replacement is on its way: the most it can still take whether it is
  /// replaced at once or fills on its old terms first.
  [[nodiscard]] static std::int64_t set_aside(const Order& order) noexcept;
  /// Takes what the order sets aside off the totals, or puts it on.
  void account_for(const Order& order, std::int64_t sign) noexcept;
  /// Cash that is not the proceeds of shares it owes.
  [[nodiscard]] Money own_cash(const Marks* marks) const;
  /// Whether a buy or a sell that sets `more` aside beyond now is allowed.
  [[nodiscard]] wire::RejectReason room_for(const OrderTerms& terms, std::int64_t more,
                                            const Marks* marks) const;
  void recount_short(std::int64_t before, std::int64_t after) noexcept;

  RiskLimits limits_;
  Money cash_ = 0;
  Money reserved_cash_ = 0;
  IdTable<Order> orders_;
  std::vector<Position> positions_;
  std::size_t short_positions_ = 0;
};

}  // namespace dse::gateway
