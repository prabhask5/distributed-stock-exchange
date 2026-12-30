#pragma once

// What the funds and the small traders want (§ Simulator, "The crowd"). Each fund has an opinion of
// its own of what a company is worth: it reads the news its own way, changes its mind slowly, and
// works large orders in small pieces while the price is not where it thinks it should be. They
// disagree, and that is why there is trade. A small trader goes by its habits.
//
// It is told what everybody sees of each symbol and what has been in the news, and says what each
// of them wants to trade; the simulator sends it. Nobody here knows the future.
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
  /// How far it moves on an ordinary day, as a share of the price.
  double sigma = 0.02;
  /// Round lots that trade in a second, usually; and how much more than usual goes on now.
  double flow = 1;
  double busy = 1;
  bool fund = false;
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

/// How a fund decides.
struct Trait {
  Bot bot = Bot::value;
  /// How many large orders it works at a time, how long one takes in minutes of a day of six and a
  /// half hours, and how much of the trading in the company it is at most.
  int plans = 2;
  double minutes = 40;
  double share = 0.06;
  /// How far the price has to be from its opinion before it does something, in ordinary days'
  /// moves.
  double threshold = 0.5;
  /// How differently from the others it reads a headline, and from when to when, in seconds, it
  /// trades on one at once.
  double misreads = 0.4;
  double from = 5;
  double to = 60;
  double often = 1.5;
  /// How much it goes by what a company earns, and not by what the price has been: from 0 to 1.
  /// Such a fund pays this much more or less than most for what a share earns.
  double reckons = 0;
  double pays = 0;
  /// It goes with what the price does (1), or not (0).
  double follows = 0;
  /// It only sells (-1) or only buys (1) for its opinion.
  int only = 0;
  /// Its large orders are its customers', who have reasons of their own.
  bool for_others = false;
};
[[nodiscard]] std::span<const Trait> traits() noexcept;

class Minds {
 public:
  Minds(std::size_t symbols, std::uint64_t seed, double rate);

  /// Where a symbol stands as they come to it: their opinions are around it.
  void begin(std::size_t symbol, Price price, double sigma);
  /// What a share earns in a year (0: nobody knows) and the bank's rate, in hundredths of a
  /// percent.
  void business(std::size_t symbol, Price earns, std::int64_t rate);
  void news(const News& news, std::int64_t now);
  /// What a trader has: told when it begins, and kept from its fills after that.
  void has(Bot bot, double cash, std::span<const std::int64_t> shares);
  void filled(Bot bot, std::size_t symbol, Side side, std::int64_t quantity, Price price);
  /// The whole market breaks: everybody wants out, by this much (0 to 1).
  void panic(double much) noexcept { panic_ = much; }

  /// `seconds` have passed, of a day of `day_seconds`: calls `wish` with what each trader wants
  /// now.
  void act(std::int64_t now, double seconds, double day_seconds, std::span<const Seen> seen,
           const std::function<void(const Wish&)>& wish);

  /// How the traders feel, from -1 (panic) to 1 (frenzy).
  [[nodiscard]] double mood() const noexcept { return mood_; }
  /// What a fund thinks a share is worth, 0 when it has no opinion: for tests.
  [[nodiscard]] Price opinion(Bot bot, std::size_t symbol) const;

 private:
  struct Purse {
    /// In dollars.
    double cash = 0;
    std::vector<std::int64_t> shares;
    bool known = false;
  };
  /// A large order that is worked in pieces.
  struct Plan {
    bool on = false;
    std::size_t symbol = 0;
    Side side = Side::buy;
    double left = 0;
    double due = 0;
    double share = 0;
    bool forced = false;
  };
  struct Told {
    News news;
    std::int64_t at = 0;
  };
  using Ask = std::function<void(const Wish&)>;

  /// How far the price is below what a fund thinks, in ordinary days' moves.
  [[nodiscard]] double wants(std::size_t fund, std::size_t symbol, const Seen& seen) const;
  /// How much more a fund may take on in a symbol: 0 at its limit.
  [[nodiscard]] double room(Bot bot, std::size_t symbol, Side side,
                            std::span<const Seen> seen) const;
  void think(double seconds, double day_seconds, std::span<const Seen> seen);
  void after_the_news(std::int64_t now, double seconds, std::span<const Seen> seen,
                      const Ask& wish);
  void large_orders(double seconds, double day_seconds, std::span<const Seen> seen,
                    const Ask& wish);
  void high_speed(double seconds, std::span<const Seen> seen, const Ask& wish);
  void at_the_close(double day_seconds, std::span<const Seen> seen, const Ask& wish);
  void small(std::int64_t now, double seconds, std::span<const Seen> seen, const Ask& wish);
  void small_one(std::size_t index, std::int64_t now, std::span<const Seen> seen, const Ask& wish);
  /// The headline that moves `symbol` most of those of the last two minutes, and its age.
  [[nodiscard]] const Told* about(std::size_t symbol, std::int64_t now) const;
  [[nodiscard]] static double shift_of(const News& news, std::size_t symbol);
  [[nodiscard]] std::size_t any_symbol(std::span<const Seen> seen);

  Random random_;
  double rate_;
  double mood_ = 0;
  double panic_ = 0;
  double thought_ = 0;
  std::vector<Purse> purses_;
  std::vector<Told> told_;
  /// By fund and symbol, the logarithm of the price it would pay; 0 while it has none.
  std::vector<std::vector<double>> opinions_;
  std::vector<double> sigmas_;
  /// The logarithm of what a share is worth by what it earns, for a fund that reckons as most do; 0
  /// while nobody knows.
  std::vector<double> reckoned_;
  std::vector<std::vector<Plan>> plans_;
  std::vector<bool> closed_out_;
};

}  // namespace dse::gateway::sim
