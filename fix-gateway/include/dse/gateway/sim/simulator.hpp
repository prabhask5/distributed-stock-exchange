#pragma once

// The simulator (§ Simulator): bots that give every symbol a live, two-sided market. A hidden
// fair value per symbol (geometric Brownian motion from the seed's volatility, a factor its
// sector shares, rare jumps, and a pull toward the last close while the market is closed),
// market makers who quote ladders around it; noise traders; and traders who go by what the prices
// do: after a move, against it, at the crosses alone, a little at a time, one symbol against
// another.
//
// It knows nothing of DDS, sessions or the engine. It is told the time, what the market
// shows (`state`), and what became of its orders (`event`); it says what to send through a
// `Desk`. Everything it does is a function of its seed and of those calls, in their order:
// two simulators given the same are the same (the determinism test).

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dse/gateway/sim/firms.hpp"

namespace dse::gateway::sim {

/// Prices in the exchange's units: ten-thousandths of a dollar.
using Price = std::int64_t;

inline constexpr std::int64_t kNanosecondsPerSecond = 1'000'000'000;

/// A symbol as the simulator is told of it.
struct Listing {
  std::string symbol;
  std::string sector;
  /// Where the fair value starts until the market says where the symbol stands (`begin`).
  Price start = 0;
  /// A year's volatility of the fair value, in hundredths of a percent (§ Simulator).
  std::uint32_t volatility = 3000;
  std::int64_t round_lot = 100;
  /// The tick table: (from price, tick), ascending.
  std::vector<std::pair<Price, Price>> ticks;
  /// How long its market trades continuously in a day, in seconds: the fair value moves a
  /// day's worth of volatility in that time, whatever the length of the day.
  std::int64_t day_seconds = 23'400;
  /// Shares there are of it, and its price when the index was 1,000 (§ News, the index).
  std::int64_t shares = 0;
  Price base = 0;
  /// It holds all the others: its value is theirs together.
  bool fund = false;
};

enum class Phase : std::uint8_t { closed, pre_open, continuous, closing_call, paused, halted };

/// What the market shows of a symbol: everything a person on the terminal could see.
struct Shown {
  Phase phase = Phase::closed;
  /// 0 when there is none.
  Price best_bid = 0;
  Price best_ask = 0;
  Price last = 0;
  Price lower_band = 0;
  Price upper_band = 0;
  /// § Market rules: a quote is at a band.
  bool limit_state = false;
};

enum class Side : std::uint8_t { buy, sell };
enum class Kind : std::uint8_t { limit, market, stop, stop_limit };
enum class Stands : std::uint8_t { day, ioc, at_the_open, at_the_close };

/// The bots, each an account of its own (`bot_name`): the firms in the order of `kFirms`, and after
/// them the small traders (`small_trader`).
/// `noise` and `taker` are the noise traders: those whose orders wait, and those who trade at once.
/// With one account for both, the new order that meets a waiting one of the same account is
/// cancelled (self-trade prevention), and nobody trades for as long as one is the best price.
/// `contrarian` trades against a move, `auctions` at the opening and closing crosses, `steady` a
/// small piece at a time in a few symbols a day, `pairs` the laggard of a sector against its
/// leader.
enum class Bot : std::uint8_t {
  maker_1,
  maker_2,
  maker_3,
  noise,
  taker,
  momentum,
  contrarian,
  auctions,
  steady,
  pairs,
  high_speed,
  news,
  index_fund,
  short_seller,
  activist,
  world_events,
  value,
  growth,
  big_blocks,
  cautious,
  takeovers,
  leveraged,
  machine,
  giant,
};
inline constexpr std::size_t kBots = kFirms.size() + kCrowd;
[[nodiscard]] constexpr Bot small_trader(std::size_t index) noexcept {
  return static_cast<Bot>(kFirms.size() + index);
}
[[nodiscard]] constexpr bool is_small(Bot bot) noexcept {
  return static_cast<std::size_t>(bot) >= kFirms.size();
}
[[nodiscard]] std::string bot_name(Bot bot);

/// Why a trader trades: what it says of the trade to whoever watches (§ Web API, the wire).
enum class Why : std::uint8_t {
  /// A quote, which has no reason but the spread.
  quote,
  impulse,
  /// What the news says.
  news,
  /// The price goes its way, or has gone too far.
  rise,
  fall,
  cheap,
  dear,
  /// A piece of something larger.
  plan,
  auction,
  pair,
  habit,
  rumour,
  /// It has to: its lenders want their money back.
  forced,
};

/// A headline, as the traders hear it.
struct News {
  struct Effect {
    std::size_t symbol = 0;
    /// What it makes of the company's worth: -0.1 is a tenth less.
    double shift = 0;
  };
  std::vector<Effect> effects;
  /// What it does to how everybody feels, from -1 to 1.
  double mood = 0;
  /// It is about a simulated trader, who has to sell what the headline names.
  bool forced = false;
  /// One company offers to buy another.
  bool takeover = false;
};

struct Order {
  Bot bot = Bot::noise;
  /// The bot's own name for the order: unique among its orders for ever.
  std::uint64_t tag = 0;
  std::size_t symbol = 0;
  Side side = Side::buy;
  Kind kind = Kind::limit;
  Stands stands = Stands::day;
  Price price = 0;
  Price stop = 0;
  std::int64_t quantity = 0;
  Why why = Why::quote;
  /// It may borrow: a fund's order.
  bool borrow = false;

  friend bool operator==(const Order&, const Order&) = default;
};

/// Where the simulator's orders go: a gateway's sessions, or a test.
class Desk {
 public:
  Desk() = default;
  Desk(const Desk&) = delete;
  Desk& operator=(const Desk&) = delete;
  Desk(Desk&&) = delete;
  Desk& operator=(Desk&&) = delete;
  virtual ~Desk() = default;

  virtual void place(const Order& order) = 0;
  /// The order `tag` of `bot`, now at `price` for `quantity` (cancel/replace: the rules of § Market
  /// rules, priority rules apply to bots as to anyone).
  virtual void replace(Bot bot, std::uint64_t tag, Price price, std::int64_t quantity) = 0;
  virtual void cancel(Bot bot, std::uint64_t tag) = 0;
};

/// What became of an order.
struct Event {
  enum class What : std::uint8_t {
    /// It rests, at `price` for `quantity` (what is left of it): after it was taken, after a
    /// replace, or after a replace was refused and it rests as it was.
    open,
    /// Some of it traded: `quantity` at `price`.
    fill,
    /// It is over: traded in full, cancelled, expired or refused.
    done,
  };
  What what = What::open;
  Bot bot = Bot::noise;
  std::uint64_t tag = 0;
  std::int64_t quantity = 0;
  Price price = 0;
};

struct Options {
  /// `DSE_SIM_SEED`: the same seed and the same calls give the same orders.
  std::uint64_t seed = 1;
  /// `DSE_SIM_RATE`: how much goes on. Order messages a second a symbol at most, on average over a
  /// day, by the market makers and those who trade on impulse; the others scale with it.
  double rate = 100;
};

class Simulator {
 public:
  Simulator(std::vector<Listing> listings, Options options, Desk& desk);
  Simulator(const Simulator&) = delete;
  Simulator& operator=(const Simulator&) = delete;
  Simulator(Simulator&&) = delete;
  Simulator& operator=(Simulator&&) = delete;
  ~Simulator();

  /// The time is `now` (Unix nanoseconds, from the one clock the caller has): the fair values
  /// move to it and the bots act. Called often, ten times a second or more.
  void tick(std::int64_t now);
  /// What the market shows of symbol `index` now.
  void state(std::size_t index, const Shown& shown);
  /// Where a symbol stands as the traders come to it: its value goes on from there.
  void begin(std::size_t index, Price price);
  /// What became of a bot's order.
  void event(const Event& event);
  /// A headline is out.
  void news(const News& news);
  /// What a small trader or one of the funds has now: its cash, in dollars, and its shares by
  /// symbol. Told once, before it trades; its fills are counted from there.
  void has(Bot bot, double cash, std::span<const std::int64_t> shares);

  /// How the traders feel, from -1 (panic) to 1 (frenzy).
  [[nodiscard]] double mood() const noexcept;
  [[nodiscard]] std::size_t symbols() const noexcept;
  [[nodiscard]] const Listing& listing(std::size_t index) const;
  /// The hidden fair value: for tests, never for an API.
  [[nodiscard]] Price fair(std::size_t index) const;
  /// Orders of the bots that are open or on their way.
  [[nodiscard]] std::size_t working() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

/// The tick at `price` from a listing's table, and `price` put on the grid toward `side`'s
/// caution: down for a bid, up for an offer.
[[nodiscard]] Price tick_at(const Listing& listing, Price price);
[[nodiscard]] Price on_grid(const Listing& listing, Price price, Side side);

}  // namespace dse::gateway::sim
