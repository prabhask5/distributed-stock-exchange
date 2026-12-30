#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "dse/engine/types.hpp"
#include "outputs.hpp"

namespace dse::engine::test {

/// The reference matcher (§ Matching engine): the rules of § Market rules written the plainest
/// way, on `std::map` and `std::vector`, with no thought for speed. The engine
/// must produce exactly what this produces for any stream of inputs. It
/// shares nothing with the engine but the types of inputs and outputs and the
/// schedule's arithmetic.
class Model {
 public:
  Model(std::uint16_t market_id, std::span<const Instrument> instruments,
        const Schedule& schedule = {}, std::uint32_t max_gtc_days = 90);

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
    Terms terms = Terms::none;
    /// Of an iceberg order, the shares it shows at a time.
    Quantity piece = 0;
    Price limit_price = 0;
    Price stop_price = 0;
    Quantity quantity = 0;
    Quantity leaves = 0;
    Quantity filled = 0;
    std::int64_t notional = 0;
    std::int64_t expire_time = 0;
    /// The trading days that had closed when it was accepted.
    std::uint64_t accepted_in_session = 0;
    /// Where it is: a stop that has not been triggered, an order held for a
    /// cross, an order in the book, or (none of these) one on its way in.
    bool waiting = false;
    bool held = false;
    bool resting = false;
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
    Indicative published;
    /// Every trade of the trading day, when and at what price: what the reference price follows.
    std::vector<std::pair<std::int64_t, Price>> trades;
    /// An operator's band percentage, in hundredths of a percent; 0 for the rule's.
    std::int64_t band_percent = 0;
    HaltReason halt = HaltReason::not_halted;
    std::int64_t halt_due = 0;
    std::uint32_t generation = 0;
    bool bands_moved = false;
    bool tell = false;
  };

  enum class Outcome : std::uint8_t { filled, left_over, cancelled };
  enum class Cross : std::uint8_t { opening, closing, reopening };

  void new_order(const Input& input);
  void cancel(const Input& input);
  void replace(const Input& input);
  void mass_cancel(const Input& input);
  void take_orders(const Input& input);
  void timer(const Input& input);
  void admin(const Input& input);

  void place(Book& book, std::uint64_t order_id);
  void enter(Book& book, std::uint64_t order_id);
  Outcome sweep(Book& book, std::uint64_t order_id);
  void finish(Book& book);

  void enter_phase(const PhaseWindow& window);
  void arm_indicative();
  void end_phases();
  void end_day();
  void finish_all();

  // Price bands, limit state, pauses and halts.
  /// How long `session_seconds` of a 6 h 30 min session last on this schedule's clock.
  [[nodiscard]] std::int64_t wall(std::int64_t session_seconds) const;
  [[nodiscard]] bool trading(const Book& book) const;
  void record_trade(Book& book, Price price, Quantity quantity);
  void follow(Book& book);
  void set_bands(Book& book) const;
  void set_width();
  void conform(Book& book);
  void watch(Book& book);
  void pause(Book& book, HaltReason reason, std::int64_t due);
  void resume(Book& book);
  void reopen(Book& book);
  void arm_symbol_indicative(const Book& book);
  void publish_indicative(Book& book, Cross kind);
  [[nodiscard]] std::uint64_t symbol_timer(const Book& book, TimerKind kind) const;
  [[nodiscard]] static bool takes_part(const Order& order, Cross kind);
  /// An order's limit as a cross sees it: the band when it is beyond the band.
  [[nodiscard]] static Price within_bands(const Book& book, const Order& order);
  [[nodiscard]] bool calling() const;
  [[nodiscard]] bool past_cutoff() const;
  [[nodiscard]] bool locked_for_the_close(const Order& order) const;

  /// The orders of one side that take part in a cross, in the order they are filled.
  [[nodiscard]] static std::vector<std::uint64_t> participants(const Book& book, Side side,
                                                               Cross kind);
  /// What a cross would do: the indicative for it, with `has_price` false when nothing would trade.
  [[nodiscard]] static Indicative work_out(const Book& book, Cross kind);
  void cross(Book& book, Cross kind);

  [[nodiscard]] Book* find_book(Symbol symbol);
  /// The open order a cancel or replace names: its book and id, or why there is none.
  [[nodiscard]] Order* find_order(const Input& input, Book*& book, RejectReason& reason);
  [[nodiscard]] bool client_id_in_use(std::uint64_t gateway_id, std::uint64_t client_order_id,
                                      std::uint64_t except_order_id) const;
  /// How many shares of an order everybody sees.
  [[nodiscard]] static Quantity shown(const Order& order);
  /// The middle between the best shown bid and offer, 0 when there is none.
  [[nodiscard]] static Price middle_of(const Book& book);
  /// The resting orders of one side of the book that are shown, best first.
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
  Schedule schedule_;
  std::uint64_t max_gtc_days_;
  std::int64_t now_ = 0;
  bool started_ = false;
  Phase phase_ = Phase::closed;
  PhaseWindow window_;
  std::int64_t phase_due_ = 0;
  std::uint32_t generation_ = 0;
  std::uint64_t session_ = 0;
  /// Whether the bands are at twice their width: set when a phase begins and when a bands timer
  /// comes.
  bool doubled_ = true;
  std::uint64_t orders_accepted_ = 0;
  std::uint64_t reports_ = 0;
  std::uint64_t trades_ = 0;
  std::uint64_t queue_stamp_ = 0;
  /// A trial run changes a copy of the book and says nothing.
  bool silent_ = false;
};

}  // namespace dse::engine::test
