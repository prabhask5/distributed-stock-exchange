#pragma once

// What the firms that go by the news, by a plan or by speed do, and what the small traders do (§
// Simulator, "The crowd"). It is told what everybody sees of each symbol and what has been in the
// news, and says what each of them wants to trade; the simulator sends it. Nobody here knows the
// future: who is quick after a headline is only quicker.
//
// A function of its seed and of its calls, in their order, like the simulator it is a part of.

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "dse/gateway/sim/firms.hpp"
#include "dse/gateway/sim/random.hpp"
#include "dse/gateway/sim/simulator.hpp"

namespace dse::gateway::sim {

/// A symbol as whoever decides sees it.
struct Seen {
  Shown shown;
  std::size_t sector = 0;
  std::int64_t round_lot = 100;
  /// How far the price has moved over half a minute, over two, and since the last close.
  double lately = 0;
  double moved = 0;
  double today = 0;
  /// How much of what the news says the price has yet to follow, as a share of the price: known to
  /// whoever has read it.
  double gap = 0;
  /// How much more than usual goes on in it: 1 on an ordinary moment.
  double busy = 1;
};

/// What a trader wants: `quantity` shares at once, at what the book has.
struct Wish {
  Bot bot = Bot::taker;
  std::size_t symbol = 0;
  Side side = Side::buy;
  std::int64_t quantity = 0;
  Stands stands = Stands::ioc;
  Why why = Why::impulse;
};

class Minds {
 public:
  Minds(std::size_t symbols, std::uint64_t seed, double rate);

  void news(const News& news, std::int64_t now);
  /// What a trader has: told when it begins, and kept from its fills after that.
  void has(Bot bot, double cash, std::span<const std::int64_t> shares);
  void filled(Bot bot, std::size_t symbol, Side side, std::int64_t quantity, Price price);

  /// `seconds` have passed: calls `wish` with what each trader wants now.
  void act(std::int64_t now, double seconds, std::span<const Seen> seen,
           const std::function<void(const Wish&)>& wish);

  /// How the traders feel, from -1 (panic) to 1 (frenzy).
  [[nodiscard]] double mood() const noexcept { return mood_; }

 private:
  struct Purse {
    /// In dollars.
    double cash = 0;
    std::vector<std::int64_t> shares;
    bool known = false;
  };
  /// Something a firm works on over a while.
  struct Plan {
    bool on = false;
    std::size_t symbol = 0;
    Side side = Side::buy;
    std::int64_t lots_left = 0;
    std::int64_t lots = 0;
    double every = 0;
    double due = 0;
  };
  struct Told {
    News news;
    std::int64_t at = 0;
  };
  using Ask = std::function<void(const Wish&)>;

  void after_the_news(std::int64_t now, double seconds, std::span<const Seen> seen,
                      const Ask& wish);
  void high_speed(double seconds, std::span<const Seen> seen, const Ask& wish);
  void planned(double seconds, std::span<const Seen> seen, const Ask& wish);
  void at_the_close(std::span<const Seen> seen, const Ask& wish);
  void small(std::int64_t now, double seconds, std::span<const Seen> seen, const Ask& wish);
  void small_one(std::size_t index, std::int64_t now, std::span<const Seen> seen, const Ask& wish);
  /// The headline that moves `symbol` most of those of the last two minutes, and its age.
  [[nodiscard]] const Told* about(std::size_t symbol, std::int64_t now) const;
  [[nodiscard]] static double shift_of(const News& news, std::size_t symbol);
  [[nodiscard]] std::size_t any_symbol(std::span<const Seen> seen);

  Random random_;
  double rate_;
  double mood_ = 0;
  std::vector<Purse> purses_;
  std::vector<Told> told_;
  std::array<Plan, kFirms.size()> plans_{};
  std::vector<bool> closed_out_;
  /// The day's strategy of the firm that has another every day.
  int machine_ = 0;
  bool was_open_ = false;
};

}  // namespace dse::gateway::sim
