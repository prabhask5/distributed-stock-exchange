#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "dse/engine/types.hpp"
#include "outputs.hpp"

namespace dse::engine::test {

/// The reference matcher (spec 04): the rules of spec 05 written the plainest
/// way, on `std::map` and `std::vector`, with no thought for speed. The engine
/// must produce exactly what this produces for any stream of inputs. It
/// shares nothing with the engine but the types of inputs and outputs.
class Model {
 public:
  Model(std::uint16_t market_id, std::span<const Instrument> instruments);

  /// Appends to `outputs()` what the input causes.
  void process(const Input& input);

  [[nodiscard]] const std::vector<Output>& outputs() const noexcept { return outputs_; }
  void clear() noexcept { outputs_.clear(); }

 private:
  struct Order {
    std::uint64_t order_id = 0;
    std::uint64_t account_id = 0;
    std::uint64_t gateway_id = 0;
    std::uint64_t client_order_id = 0;
    Side side = Side::buy;
    OrderType type = OrderType::limit;
    TimeInForce time_in_force = TimeInForce::day;
    SelfTradePrevention self_trade_prevention = SelfTradePrevention::cancel_newest;
    bool all_or_none = false;
    Price limit_price = 0;
    Price stop_price = 0;
    Quantity quantity = 0;
    Quantity leaves = 0;
    Quantity filled = 0;
    std::int64_t notional = 0;
    /// A stop that has not been triggered.
    bool waiting = false;
    /// When it joined the queue it is in; smaller is earlier.
    std::uint64_t queued = 0;
  };

  struct Book {
    Instrument instrument;
    /// Every open order of the symbol, by exchange order id.
    std::map<std::uint64_t, Order> orders;
    /// The trade prices that stops have not been checked against yet.
    std::vector<Price> unchecked_trades;
    Statistics statistics;
    bool has_traded = false;
    bool traded_this_input = false;
  };

  enum class Outcome : std::uint8_t { filled, left_over, cancelled };

  void new_order(const Input& input);
  void cancel(const Input& input);
  void replace(const Input& input);
  void mass_cancel(const Input& input);

  void enter(Book& book, std::uint64_t order_id);
  Outcome sweep(Book& book, std::uint64_t order_id);
  void finish(Book& book);

  [[nodiscard]] Book* find_book(Symbol symbol);
  /// The open order a cancel or replace names: its book and id, or why there is none.
  [[nodiscard]] Order* find_order(const Input& input, Book*& book, RejectReason& reason);
  [[nodiscard]] bool client_id_in_use(std::uint64_t gateway_id, std::uint64_t client_order_id,
                                      std::uint64_t except_order_id) const;
  /// The resting orders of one side of the book, best first.
  [[nodiscard]] static std::vector<std::uint64_t> resting(const Book& book, Side side);
  [[nodiscard]] static bool valid_price(const Instrument& instrument, Price price);
  [[nodiscard]] static bool stop_reached(const Order& order, Price last);

  void emit(Report report);
  void emit_level(const Book& book, Side side, Price price);
  void close(Book& book, std::uint64_t order_id, const Input& request);
  [[nodiscard]] static Report describe(const Book& book, const Order& order, ExecType exec_type,
                                       std::uint64_t request_id, std::uint64_t original);
  [[nodiscard]] static Report answer(const Input& input);
  void refuse(const Input& input, RejectReason reason);

  std::vector<Output> outputs_;
  std::uint16_t market_id_;
  std::vector<Book> books_;
  std::uint64_t orders_accepted_ = 0;
  std::uint64_t reports_ = 0;
  std::uint64_t trades_ = 0;
  std::uint64_t queue_stamp_ = 0;
  /// A trial run changes a copy of the book and says nothing.
  bool silent_ = false;
};

}  // namespace dse::engine::test
