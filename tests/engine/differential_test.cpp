#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "markets.hpp"

// § Matching engine: the engine and the reference model are given the same random
// streams and must put out exactly the same thing for every input. A stream
// that makes them differ is cut down to the few inputs that still do, printed,
// and, with DSE_SAVE_FAILING=<directory>, saved in the form the regression
// test below replays (tests/engine/regressions/*.inputs).
//
//   DSE_DIFFERENTIAL_STREAMS, DSE_DIFFERENTIAL_INPUTS   how many, how long (defaults below)
//   DSE_DIFFERENTIAL_SEED                               the first stream's seed

namespace dse::engine::test {
namespace {

#ifdef DSE_SANITIZED
constexpr std::uint64_t kDefaultStreams = 8;
#else
constexpr std::uint64_t kDefaultStreams = 64;
#endif
constexpr std::uint64_t kDefaultInputs = 20'000;
// The run the unsanitized build makes: long enough for the counts below.
constexpr std::uint64_t kFullRun = 64 * kDefaultInputs;
// The model has no pool to fill up: the stream keeps the engine's well below its capacity.
constexpr std::uint32_t kPoolSize = 4096;
constexpr std::uint32_t kCrowded = 3000;

std::uint64_t setting(const char* name, std::uint64_t otherwise) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment while tests run
  const char* const text = std::getenv(name);
  return text == nullptr ? otherwise : std::strtoull(text, nullptr, 10);
}

/// An order the stream knows was accepted: something to cancel or replace.
struct Known {
  std::uint64_t gateway_id = 0;
  std::uint64_t client_order_id = 0;
  std::uint64_t order_id = 0;
  std::uint64_t account_id = 0;
  Symbol symbol;
  OrderType type = OrderType::limit;
  Price price = 0;
  Price stop_price = 0;
  Quantity quantity = 0;
};

/// Makes inputs that keep three small books busy: prices close enough to
/// cross often, few enough accounts to meet themselves, and every kind of
/// order, instruction and mistake.
class Stream {
 public:
  explicit Stream(std::uint64_t seed) : random_(seed) {}

  Input next(std::uint32_t open_orders) {
    Input input;
    input.gateway_id = pick(1, 2);
    input.account_id = pick(1, 6);
    input.client_order_id = ++last_client_order_id_.at(input.gateway_id);
    // About four of the test schedule's five-minute trading days in a stream of 20,000 inputs.
    input.timestamp = (time_ += static_cast<std::int64_t>(pick(0, 120'000'000)));

    const std::uint64_t roll = pick(1, 100);
    if (chance(1) && chance(40)) {
      admin(input);
    } else if (chance(1)) {
      // The account moves to this gateway, with whatever orders it has.
      input.kind = InputKind::take_orders;
    } else if (open_orders > kCrowded || (roll > 99 && chance(60))) {
      input.kind = InputKind::mass_cancel;
      input.scope = chance(50) ? MassCancelScope::all_orders : MassCancelScope::symbol_orders;
      input.symbol = symbol();
    } else if (roll > 89 && !known_.empty()) {
      replace(input);
    } else if (roll > 72 && !known_.empty()) {
      cancel(input);
    } else {
      new_order(input);
    }
    return input;
  }

  /// Learns from what the input caused which orders exist.
  void observe(const std::vector<Output>& outputs) {
    for (const Output& output : outputs) {
      const Report* const report = std::get_if<Report>(&output);
      if (report == nullptr || report->order_id == 0) {
        continue;
      }
      // Most closed orders are forgotten; a few stay, to be cancelled too late.
      const bool closed = report->order_status != OrderStatus::open &&
                          report->order_status != OrderStatus::partially_filled;
      if (closed && chance(90)) {
        std::erase_if(known_,
                      [&](const Known& known) { return known.order_id == report->order_id; });
      }
      if (closed || (report->exec_type != ExecType::order_accepted &&
                     report->exec_type != ExecType::replaced)) {
        continue;
      }
      if (report->exec_type == ExecType::replaced) {
        std::erase_if(known_,
                      [&](const Known& known) { return known.order_id == report->order_id; });
      }
      const Known known{.gateway_id = report->gateway_id,
                        .client_order_id = report->client_order_id,
                        .order_id = report->order_id,
                        .account_id = report->account_id,
                        .symbol = report->symbol,
                        .type = report->type,
                        .price = report->price,
                        .stop_price = report->stop_price,
                        .quantity = report->quantity};
      if (known_.size() < kRemembered) {
        known_.push_back(known);
      } else {
        known_.at(pick(0, kRemembered - 1)) = known;
      }
    }
  }

 private:
  static constexpr std::size_t kRemembered = 400;

  std::uint64_t pick(std::uint64_t low, std::uint64_t high) {
    return std::uniform_int_distribution<std::uint64_t>(low, high)(random_);
  }
  bool chance(std::uint64_t percent) { return pick(1, 100) <= percent; }

  Symbol symbol() {
    if (chance(1)) {
      return Symbol("NOPE");
    }
    return kInstruments.at(pick(0, kInstruments.size() - 1)).symbol;
  }

  /// A price near where the symbol trades, on its tick unless a mistake is
  /// wanted. Buyers mostly bid below the centre and sellers offer above it, so
  /// that books build up between the trades.
  Price price_near(Symbol symbol, Side side) {
    Price centre = 100'000;
    Price tick = 100;
    if (symbol == Symbol("PENNY")) {
      centre = 5'000;
      tick = 1;
    } else if (symbol == Symbol("BIG")) {
      centre = 5'000'000;
    }
    const Price away = static_cast<Price>(pick(0, 15)) - 3;
    Price price = centre + ((side == Side::buy ? -away : away) * tick);
    if (chance(3)) {
      // Far from the market: outside the ladder's window, and across the $1 tick change.
      price = chance(50) ? price / 20 : price * 20;
      price -= price % (price >= 10'000 ? 100 : 1);
    }
    if (chance(1)) {
      price += 7;
    }
    return std::max<Price>(price, chance(1) ? 0 : 1);
  }

  Quantity quantity() {
    if (chance(1)) {
      return chance(50) ? 0 : kMaxQuantity + 1;
    }
    return static_cast<Quantity>(pick(1, 12)) * (chance(80) ? 10 : 1);
  }

  void new_order(Input& input) {
    input.kind = InputKind::new_order;
    input.symbol = symbol();
    input.side = chance(50) ? Side::buy : Side::sell;
    input.quantity = quantity();
    const std::uint64_t type = pick(1, 100);
    input.type = type <= 72   ? OrderType::limit
                 : type <= 82 ? OrderType::market
                 : type <= 91 ? OrderType::stop
                              : OrderType::stop_limit;
    input.price = price_near(input.symbol, input.side);
    // A stop is usually on the far side of the market from where it would trade.
    input.stop_price = price_near(input.symbol, chance(80) ? opposite(input.side) : input.side);
    const std::uint64_t tif = pick(1, 100);
    input.time_in_force = tif <= 45   ? TimeInForce::day
                          : tif <= 60 ? TimeInForce::good_till_cancel
                          : tif <= 72 ? TimeInForce::immediate_or_cancel
                          : tif <= 80 ? TimeInForce::fill_or_kill
                          : tif <= 88 ? TimeInForce::good_till_date
                          : tif <= 94 ? TimeInForce::at_the_open
                                      : TimeInForce::at_the_close;
    input.terms = chance(8) ? Terms::all_or_none : Terms::none;
    if (chance(18)) {
      input.terms = static_cast<Terms>(pick(2, 4));
      if (!chance(4)) {
        // Mostly one that is taken.
        input.type = OrderType::limit;
        input.time_in_force = chance(70) ? TimeInForce::day : TimeInForce::good_till_cancel;
      }
      if (input.terms == Terms::iceberg) {
        input.stop_price = static_cast<Quantity>(pick(1, 40));
      }
    }
    input.self_trade_prevention = static_cast<SelfTradePrevention>(pick(0, 4));
    // Good till some moment in the next ten minutes: this trading day's close or one of the next.
    input.expire_time = time_ + static_cast<std::int64_t>(pick(0, 600)) * kNanosecondsPerSecond;
    if (chance(1) && !known_.empty()) {
      // An id that may still belong to an open order.
      const Known& other = known_.at(pick(0, known_.size() - 1));
      input.gateway_id = other.gateway_id;
      input.client_order_id = other.client_order_id;
    }
  }

  /// An operator's command: mostly halts and resumptions, of one symbol or of all.
  void admin(Input& input) {
    const std::int64_t time = input.timestamp;
    input = Input{};
    input.timestamp = time;
    input.kind = InputKind::admin;
    const std::uint64_t what = pick(1, 100);
    // Resumed more often than halted, so that symbols trade most of the time.
    input.admin_action = what <= 8    ? AdminAction::halt_symbol
                         : what <= 48 ? AdminAction::resume_symbol
                         : what <= 50 ? AdminAction::halt_market
                         : what <= 60 ? AdminAction::resume_market
                         : what <= 88 ? AdminAction::set_band_percent
                         : what <= 98 ? AdminAction::cancel_account_orders
                                      : AdminAction::end_trading_day;
    if (input.admin_action == AdminAction::halt_symbol ||
        input.admin_action == AdminAction::resume_symbol ||
        input.admin_action == AdminAction::set_band_percent) {
      input.symbol = symbol();
    }
    if (input.admin_action == AdminAction::set_band_percent) {
      // The rule's again, a narrow or a wide one, or one that is not allowed.
      // Often narrow enough for ordinary orders to reach the bands.
      input.quantity = chance(25)   ? 0
                       : chance(60) ? static_cast<Quantity>(pick(1, 8)) * 25
                       : chance(80) ? static_cast<Quantity>(pick(1, 60)) * 25
                                    : static_cast<Quantity>(pick(5'001, 9'000));
    }
    if (input.admin_action == AdminAction::cancel_account_orders) {
      input.account_id = pick(1, 7);
    }
  }

  /// Names a known order the way a gateway would, with the occasional mistake.
  void name(Input& input, const Known& known) {
    input.account_id = chance(95) ? known.account_id : pick(1, 6);
    input.symbol = chance(97) ? known.symbol : symbol();
    if (chance(15)) {
      input.order_id = chance(90) ? known.order_id : known.order_id + pick(1, 100'000);
    } else {
      input.gateway_id = known.gateway_id;
      input.client_order_id = ++last_client_order_id_.at(input.gateway_id);
      input.original_client_order_id =
          chance(97) ? known.client_order_id : known.client_order_id + 1'000'000;
    }
  }

  void cancel(Input& input) {
    input.kind = InputKind::cancel;
    name(input, known_.at(pick(0, known_.size() - 1)));
  }

  void replace(Input& input) {
    input.kind = InputKind::replace;
    const Known& known = known_.at(pick(0, known_.size() - 1));
    name(input, known);
    input.quantity = chance(40) ? known.quantity : quantity();
    const Side side = chance(50) ? Side::buy : Side::sell;
    input.price = chance(50) ? known.price : price_near(known.symbol, side);
    input.stop_price = chance(60) ? known.stop_price : price_near(known.symbol, side);
  }

  std::mt19937_64 random_;
  std::int64_t time_ = kTestStart;
  std::array<std::uint64_t, 3> last_client_order_id_{};
  std::vector<Known> known_;
};

// Good-till-cancel orders last three trading days here, so that some expire within a stream.
constexpr std::uint32_t kGtcDays = 3;

bool same(const Pair& pair) {
  return pair.recorder.outputs == pair.model.outputs() && pair.engine.check_invariants() &&
         pair.view_is_the_book();
}

/// Whether engine and model disagree on `inputs`, each given at its time with
/// the timers that come due before it, or the engine breaks its invariants;
/// `where` is the first input at which they do.
bool differ(const std::vector<Input>& inputs, std::size_t& where) {
  Pair pair(kPoolSize, 4096, kTestStart, kGtcDays);
  for (where = 0; where < inputs.size(); ++where) {
    while (pair.advance(inputs[where].timestamp)) {
      if (!same(pair)) {
        return true;
      }
    }
    pair.process(inputs[where]);
    if (!same(pair)) {
      return true;
    }
  }
  return false;
}

/// Drops inputs, in halves and then smaller pieces, for as long as the rest still differs.
std::vector<Input> minimize(std::vector<Input> inputs) {
  std::size_t where = 0;
  for (std::size_t piece = inputs.size() / 2; piece >= 1; piece /= 2) {
    for (std::size_t start = 0; start + piece <= inputs.size();) {
      std::vector<Input> without = inputs;
      without.erase(without.begin() + static_cast<std::ptrdiff_t>(start),
                    without.begin() + static_cast<std::ptrdiff_t>(start + piece));
      if (differ(without, where)) {
        without.resize(where + 1);
        inputs = std::move(without);
      } else {
        start += piece;
      }
    }
  }
  return inputs;
}

/// The stream as text, each input after the moment it is given at.
std::string written(const std::vector<Input>& inputs) {
  std::string text;
  std::int64_t time = -1;
  for (const Input& input : inputs) {
    if (input.timestamp != time) {
      time = input.timestamp;
      text += "at " + time_text(time) + "\n";
    }
    text += to_text(input) + "\n";
  }
  return text;
}

std::string describe(const std::vector<Input>& inputs) {
  std::string text = written(inputs);
  Pair pair(kPoolSize, 4096, kTestStart, kGtcDays);
  bool agreed = true;
  for (const Input& input : inputs) {
    // Stops at the first difference, whether a timer or the input shows it.
    while (agreed && pair.advance(input.timestamp)) {
      agreed = same(pair);
    }
    if (!agreed) {
      text += "at a timer before: " + to_text(input) + "\n";
      break;
    }
    pair.process(input);
    agreed = same(pair);
    if (!agreed) {
      break;
    }
  }
  text += "the engine:\n";
  for (const std::string& line : Pair::lines(pair.recorder.outputs)) {
    text += "  " + line + "\n";
  }
  text += "the model:\n";
  for (const std::string& line : Pair::lines(pair.model.outputs())) {
    text += "  " + line + "\n";
  }
  if (!pair.engine.check_invariants()) {
    text += "the engine's invariants do not hold\n";
  }
  if (!pair.view_is_the_book()) {
    text += "the market data applied so far does not give the engine's books\n";
  }
  return text;
}

void save(const std::vector<Input>& inputs, std::uint64_t seed) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment while tests run
  const char* const directory = std::getenv("DSE_SAVE_FAILING");
  if (directory == nullptr) {
    return;
  }
  std::ofstream file(std::filesystem::path(directory) / std::format("seed-{}.inputs", seed));
  file << written(inputs);
}

TEST(Differential, EngineAndModelAgreeOnRandomStreams) {
  const std::uint64_t streams = setting("DSE_DIFFERENTIAL_STREAMS", kDefaultStreams);
  const std::uint64_t length = setting("DSE_DIFFERENTIAL_INPUTS", kDefaultInputs);
  const std::uint64_t first_seed = setting("DSE_DIFFERENTIAL_SEED", 1);
  std::uint64_t trades = 0;
  std::uint64_t reports = 0;
  // What the streams made happen, so that agreement is known to be about something.
  struct {
    std::array<std::uint64_t, 11> exec_types{};
    std::array<std::uint64_t, 17> reasons{};
    std::uint64_t stop_fills = 0;
    std::uint64_t outside_window = 0;
    std::uint32_t deepest_book = 0;
    std::uint64_t phases = 0;
    std::uint64_t indicatives = 0;
    std::uint64_t cross_trades = 0;
    std::uint64_t reopening_trades = 0;
    std::uint64_t limit_states = 0;
    std::uint64_t reference_moves = 0;
    std::array<std::uint64_t, 3> halts{};
  } seen;
  for (std::uint64_t seed = first_seed; seed < first_seed + streams; ++seed) {
    Stream stream(seed);
    Pair pair(kPoolSize, 4096, kTestStart, kGtcDays);
    std::vector<Input> inputs;
    inputs.reserve(length);
    // What an input, or a timer, made happen; and the stream learns which orders exist.
    const auto count = [&] {
      for (const Output& output : pair.model.outputs()) {
        trades += std::holds_alternative<Trade>(output) ? 1 : 0;
        reports += std::holds_alternative<Report>(output) ? 1 : 0;
        seen.phases += std::holds_alternative<PhaseUpdate>(output) ? 1 : 0;
        if (const Report* const report = std::get_if<Report>(&output)) {
          ++seen.exec_types.at(static_cast<std::size_t>(report->exec_type));
          ++seen.reasons.at(static_cast<std::size_t>(report->reject_reason));
          const bool was_stop =
              report->type == OrderType::stop || report->type == OrderType::stop_limit;
          seen.stop_fills += report->exec_type == ExecType::trade && was_stop ? 1 : 0;
        } else if (const LevelUpdate* const level = std::get_if<LevelUpdate>(&output)) {
          // ACME's window is $10 ± $20.48: these levels are in the lists outside it.
          seen.outside_window += level->symbol == Symbol("ACME") && level->price > 400'000 ? 1 : 0;
        } else if (const Indicative* const indicative = std::get_if<Indicative>(&output)) {
          seen.indicatives += indicative->has_price ? 1 : 0;
        } else if (const Trade* const trade = std::get_if<Trade>(&output)) {
          seen.cross_trades += trade->condition != TradeCondition::regular ? 1 : 0;
          seen.reopening_trades += trade->condition == TradeCondition::reopening_cross ? 1 : 0;
        } else if (const HaltUpdate* const halt = std::get_if<HaltUpdate>(&output)) {
          ++seen.halts.at(static_cast<std::size_t>(halt->reason));
        } else if (const Statistics* const statistics = std::get_if<Statistics>(&output)) {
          seen.limit_states += statistics->limit_state;
          seen.reference_moves += statistics->reference_price != statistics->previous_close ? 1 : 0;
        }
      }
      seen.deepest_book = std::max(seen.deepest_book, pair.engine.open_orders());
      stream.observe(pair.model.outputs());
    };
    for (std::uint64_t i = 0; i < length; ++i) {
      inputs.push_back(stream.next(pair.engine.open_orders()));
      // The timers due before the input come first, and must agree too.
      bool agreed = true;
      while (agreed && pair.advance(inputs.back().timestamp)) {
        agreed = pair.recorder.outputs == pair.model.outputs();
        count();
      }
      if (agreed) {
        pair.process(inputs.back());
        agreed = pair.recorder.outputs == pair.model.outputs();
      }
      // The invariants cost a walk of every level: always at a difference, otherwise now and then.
      if (!agreed ||
          (i % 97 == 0 && !(pair.engine.check_invariants() && pair.view_is_the_book()))) {
        const std::vector<Input> smallest = minimize(inputs);
        save(smallest, seed);
        FAIL() << "seed " << seed << " differs at input " << i << "; the shortest stream that "
               << "still does (" << smallest.size() << " inputs):\n"
               << describe(smallest);
      }
      count();
    }
    ASSERT_TRUE(pair.engine.check_invariants()) << "seed " << seed;
    ASSERT_TRUE(pair.view_is_the_book()) << "seed " << seed;
  }
  // A stream in which nothing happens would agree too.
  EXPECT_GT(trades, streams * length / 20);
  EXPECT_GT(reports, streams * length);
  // Each of these is a path through the engine; a full-length run takes all of them often.
  if (streams * length >= kFullRun) {
    for (const ExecType happened :
         {ExecType::order_accepted, ExecType::trade, ExecType::canceled, ExecType::replaced,
          ExecType::rejected, ExecType::expired, ExecType::restated, ExecType::cancel_rejected,
          ExecType::mass_cancel_done, ExecType::orders_taken}) {
      EXPECT_GT(seen.exec_types.at(static_cast<std::size_t>(happened)), 1000U)
          << "execution type " << static_cast<int>(happened);
    }
    for (const RejectReason happened :
         {RejectReason::unknown_symbol, RejectReason::market_closed,
          RejectReason::invalid_price_increment, RejectReason::invalid_quantity,
          RejectReason::tif_not_valid_in_phase, RejectReason::duplicate_client_order_id,
          RejectReason::unknown_order, RejectReason::too_late_to_cancel,
          RejectReason::symbol_halted, RejectReason::price_outside_bands}) {
      EXPECT_GT(seen.reasons.at(static_cast<std::size_t>(happened)), 1000U)
          << "reject reason " << static_cast<int>(happened);
    }
    EXPECT_GT(seen.stop_fills, 10'000U);
    EXPECT_GT(seen.outside_window, 1000U);
    EXPECT_GT(seen.deepest_book, 300U);
    // Every stream runs through several trading days: four phases a day, crosses twice.
    EXPECT_GT(seen.phases, streams * 12);
    EXPECT_GT(seen.indicatives, 1000U);
    EXPECT_GT(seen.cross_trades, 1000U);
    // Bands: limit states, the pauses some of them become, operators' halts, reopening crosses.
    // These are rarer: a few in every stream.
    EXPECT_GT(seen.limit_states, 300U);
    EXPECT_GT(seen.reference_moves, 1000U);
    EXPECT_GT(seen.halts.at(static_cast<std::size_t>(HaltReason::limit_state_pause)), 300U);
    EXPECT_GT(seen.halts.at(static_cast<std::size_t>(HaltReason::administrative)), 300U);
    EXPECT_GT(seen.reopening_trades, 1000U);
  }
  RecordProperty("inputs", std::to_string(streams * length));
  RecordProperty("trades", std::to_string(trades));
  RecordProperty("pauses", std::to_string(seen.halts.at(1)));
  RecordProperty("halts", std::to_string(seen.halts.at(2)));
  RecordProperty("limit_states", std::to_string(seen.limit_states));
  RecordProperty("reference_moves", std::to_string(seen.reference_moves));
  RecordProperty("reopening_trades", std::to_string(seen.reopening_trades));
  RecordProperty("cross_trades", std::to_string(seen.cross_trades));
  RecordProperty("symbol_halted", std::to_string(seen.reasons.at(3)));
  RecordProperty("price_outside_bands", std::to_string(seen.reasons.at(6)));
  RecordProperty("restated", std::to_string(seen.exec_types.at(6)));
  RecordProperty("expired", std::to_string(seen.exec_types.at(5)));
}

// Streams that once made the engine and the model differ, each cut down to
// the inputs that mattered.
TEST(Differential, SavedFailingStreamsAgreeNow) {
  std::size_t files = 0;
  for (const auto& entry :
       std::filesystem::directory_iterator(DSE_SOURCE_DIR "/tests/engine/regressions")) {
    if (entry.path().extension() != ".inputs") {
      continue;
    }
    SCOPED_TRACE(entry.path().filename().string());
    ++files;
    std::ifstream file(entry.path());
    std::vector<Input> inputs;
    std::int64_t time = 0;
    for (std::string line; std::getline(file, line);) {
      if (line.empty() || line.starts_with('#')) {
        continue;
      }
      if (line.starts_with("at ")) {
        time = static_cast<std::int64_t>(std::stod(line.substr(3)) * 1e9);
        continue;
      }
      std::string error;
      const auto input = parse_input(line, error);
      ASSERT_TRUE(input.has_value()) << error;
      inputs.push_back(input.value_or(Input{}));
      inputs.back().timestamp = time;
    }
    ASSERT_FALSE(inputs.empty());
    std::size_t where = 0;
    EXPECT_FALSE(differ(inputs, where)) << describe(inputs);
  }
  EXPECT_GT(files, 0U);
}

// The saved form is the form inputs are printed in: what is saved replays as it was.
TEST(Differential, AnInputSurvivesBeingWrittenAndReadBack) {
  Stream stream(7);
  for (int i = 0; i < 5'000; ++i) {
    Input input = stream.next(0);
    // Not part of the text: the sequencer's stamps, and fields the kind does not use.
    input.timestamp = 0;
    input.expire_time = 0;
    std::string error;
    const auto read = parse_input(to_text(input), error);
    ASSERT_TRUE(read.has_value()) << error;
    EXPECT_EQ(to_text(read.value_or(Input{})), to_text(input));
  }
}

}  // namespace
}  // namespace dse::engine::test
