#include <gtest/gtest.h>

#include <filesystem>
#include <random>
#include <vector>

#include "dse/engine/recovery.hpp"
#include "markets.hpp"

// § Matching engine: replaying a journal gives exactly the outputs of the first run,
// and leaves the markets exactly as they were, with or without a snapshot on
// the way.

namespace dse::engine::test {
namespace {

std::filesystem::path scratch(const char* what) {
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("dse-replay-") + std::to_string(::getpid()) + "-" +
       ::testing::UnitTest::GetInstance()->current_test_info()->name() + "-" + what);
  std::filesystem::remove_all(path);
  return path;
}

/// A stream busy enough to trade, cancel, replace and trigger stops in two markets.
Input next_input(std::mt19937_64& random, std::uint64_t id) {
  const auto pick = [&](std::uint64_t low, std::uint64_t high) {
    return std::uniform_int_distribution<std::uint64_t>(low, high)(random);
  };
  Input input;
  input.gateway_id = 1;
  input.account_id = pick(1, 5);
  input.client_order_id = id;
  input.symbol = kInstruments.at(pick(0, 2)).symbol;
  const std::uint64_t roll = pick(1, 100);
  if (roll <= 70) {
    input.kind = InputKind::new_order;
    input.side = pick(0, 1) == 0 ? Side::buy : Side::sell;
    const Price centre = input.symbol == Symbol("PENNY") ? 5'000
                         : input.symbol == Symbol("BIG") ? 5'000'000
                                                         : 100'000;
    const Price tick = input.symbol == Symbol("PENNY") ? 1 : 100;
    input.price = centre + ((static_cast<Price>(pick(0, 12)) - 6) * tick);
    if (pick(1, 40) == 1) {
      // Beyond the bands: brought to one, where it may put the symbol in limit state.
      input.price = input.side == Side::buy ? centre * 2 : centre / 2;
    }
    input.stop_price = centre + ((static_cast<Price>(pick(0, 12)) - 6) * tick);
    input.quantity = static_cast<Quantity>(pick(1, 9)) * 10;
    const std::uint64_t type = pick(1, 10);
    input.type = type <= 7 ? OrderType::limit : static_cast<OrderType>(type - 7);
    input.self_trade_prevention = static_cast<SelfTradePrevention>(pick(0, 4));
    input.terms = pick(1, 10) == 1 ? Terms::all_or_none : Terms::none;
  } else if (roll <= 85) {
    input.kind = InputKind::cancel;
    input.original_client_order_id = id - pick(1, 200);
  } else if (roll <= 98) {
    input.kind = InputKind::replace;
    input.original_client_order_id = id - pick(1, 200);
    input.quantity = static_cast<Quantity>(pick(1, 9)) * 10;
    input.price = 100'000;
  } else if (roll == 99) {
    input.kind = InputKind::mass_cancel;
    input.scope = MassCancelScope::all_orders;
  } else {
    // An operator: a halt, more often its end, or a band narrow enough to be reached.
    input.kind = InputKind::admin;
    const std::uint64_t what = pick(1, 10);
    input.admin_action = what <= 2   ? AdminAction::halt_symbol
                         : what <= 6 ? AdminAction::resume_symbol
                                     : AdminAction::set_band_percent;
    input.quantity = static_cast<Quantity>(pick(0, 4)) * 50;
  }
  return input;
}

/// Records what the markets put out, and passes their timer requests on: to
/// the sequencer's ring while the engine runs, straight into the queue of
/// waiting timers while a journal is replayed.
struct Sink : Recorder {
  SpscRing<TimerRequest>* to_sequencer = nullptr;
  TimerQueue* waiting = nullptr;

  void timer(const TimerRequest& request) {
    outputs.emplace_back(request);
    if (to_sequencer != nullptr) {
      EXPECT_TRUE(to_sequencer->try_push(request));
    }
    if (waiting != nullptr) {
      EXPECT_TRUE(waiting->add(request));
    }
  }
};

using Engine = Market<Sink>;

/// Two markets with the same instruments, as an engine owning markets 1 and 2
/// has them, on the five-minute trading day of the engine tests.
struct Markets {
  Sink sink;
  Engine first{{.market_id = 1, .max_orders = 4096, .schedule = kTestSchedule}, kInstruments, sink};
  Engine second{
      {.market_id = 2, .max_orders = 4096, .schedule = kTestSchedule}, kInstruments, sink};
  std::array<Engine*, 2> both{&first, &second};

  [[nodiscard]] std::vector<std::byte> state(std::span<const std::uint64_t> next,
                                             const TimerQueue& timers) const {
    std::vector<std::byte> bytes;
    save_state<Engine>(both, next, timers, bytes);
    return bytes;
  }
};

/// What a first run leaves: the outputs of every input and the state at the end.
struct FirstRun {
  std::vector<Output> outputs;
  /// The record a snapshot was taken after, and how many outputs there were then.
  std::uint64_t snapshot_seq = 0;
  std::size_t outputs_at_snapshot = 0;
  std::vector<std::byte> final_state;
  std::uint64_t records = 0;
};

/// Runs `count` orders through a sequencer, its journal and the two markets
/// over four trading days, timers and all, taking a snapshot once `snapshot_after`
/// records are in the journal (0: none).
FirstRun first_run(const JournalConfig& journal_config, const std::filesystem::path& snapshots,
                   std::uint64_t count, std::uint64_t snapshot_after) {
  FirstRun run;
  Markets markets;
  TimerQueue timers(64);
  auto journal = Journal::open(journal_config, 0, [](const JournalRecord&) {}).value();
  SpscRing<Routed> from_gateway(8192);
  SpscRing<Routed> to_engine(8192);
  SpscRing<TimerRequest> timer_requests(64);
  markets.sink.to_sequencer = &timer_requests;
  // Two seconds pass between the sequencer's turns: 600 turns are four days.
  std::int64_t now = kTestStart;
  Sequencer sequencer(
      *journal,
      {{.market_id = 1, .to_engine = &to_engine}, {.market_id = 2, .to_engine = &to_engine}},
      {&from_gateway}, {&timer_requests}, timers,
      [&now] { return now += 2 * kNanosecondsPerSecond; });
  const auto turn = [&] {
    sequencer.poll();
    Routed sequenced;
    while (to_engine.try_pop(sequenced)) {
      markets.both.at(sequenced.market_id - 1U)->process(sequenced.input);
    }
  };

  std::mt19937_64 random(11);
  for (std::uint64_t id = 1; id <= count; ++id) {
    Routed routed;
    routed.market_id = static_cast<std::uint16_t>(1 + (random() % 2));
    routed.input = next_input(random, id);
    EXPECT_TRUE(from_gateway.try_push(routed));
    // Irregular batches: sometimes one input to a commit, sometimes hundreds.
    if (random() % 50 != 0 && id != count) {
      continue;
    }
    turn();
    if (snapshot_after != 0 && run.snapshot_seq == 0 && journal->last_durable() >= snapshot_after) {
      // Between two inputs, with every timer the markets asked for in the queue.
      sequencer.absorb_timer_requests();
      const std::array<std::uint64_t, 2> next{sequencer.next_input_seq(1),
                                              sequencer.next_input_seq(2)};
      run.snapshot_seq = journal->last_durable();
      EXPECT_TRUE(
          write_snapshot(snapshots, run.snapshot_seq, markets.state(next, timers)).has_value());
      run.outputs_at_snapshot = markets.sink.outputs.size();
    }
  }
  EXPECT_TRUE(sequencer.settled());
  sequencer.absorb_timer_requests();
  const std::array<std::uint64_t, 2> next{sequencer.next_input_seq(1), sequencer.next_input_seq(2)};
  run.final_state = markets.state(next, timers);
  run.outputs = std::move(markets.sink.outputs);
  run.records = journal->last_durable();
  EXPECT_TRUE(markets.first.check_invariants());
  EXPECT_TRUE(markets.second.check_invariants());
  EXPECT_FALSE(timers.empty()) << "each market always waits for the end of its phase";
  return run;
}

TEST(Replay, AJournalReplayedFromItsStartGivesTheSameOutputsAndTheSameState) {
  const JournalConfig journal{.directory = scratch("journal"),
                              .sync = JournalSync::none,
                              .segment_records = Journal::kMaxBatch};
  const std::filesystem::path snapshots = scratch("snapshots");
  const FirstRun run = first_run(journal, snapshots, 30'000, 0);
  // The orders, and the timers that ran four trading days in each market.
  ASSERT_GT(run.records, 30'200U);
  ASSERT_GT(run.outputs.size(), 60'000U);
  ASSERT_GT(std::ranges::count_if(
                run.outputs,
                [](const Output& output) { return std::holds_alternative<PhaseUpdate>(output); }),
            24);

  Markets markets;
  TimerQueue timers(64);
  markets.sink.waiting = &timers;
  const auto recovered = recover<Engine>(journal, snapshots, markets.both, timers);
  ASSERT_TRUE(recovered.has_value()) << recovered.error();
  EXPECT_EQ(recovered->snapshot_seq, 0U);
  EXPECT_EQ(recovered->replayed, run.records);
  EXPECT_EQ(recovered->journal->last_appended(), run.records);
  EXPECT_TRUE(markets.sink.outputs == run.outputs) << "every output, in order";
  // The books, the phase each market is in, and the timers it waits for.
  EXPECT_TRUE(markets.state(recovered->next_input_seq, timers) == run.final_state)
      << "byte for byte";

  std::filesystem::remove_all(journal.directory);
}

TEST(Replay, FromASnapshotOnlyTheRecordsAfterItAreReplayedToTheSameState) {
  const JournalConfig journal{.directory = scratch("journal"),
                              .sync = JournalSync::none,
                              .segment_records = Journal::kMaxBatch};
  const std::filesystem::path snapshots = scratch("snapshots");
  const FirstRun run = first_run(journal, snapshots, 30'000, 21'000);
  ASSERT_GE(run.snapshot_seq, 21'000U);

  Markets markets;
  TimerQueue timers(64);
  markets.sink.waiting = &timers;
  const auto recovered = recover<Engine>(journal, snapshots, markets.both, timers);
  ASSERT_TRUE(recovered.has_value()) << recovered.error();
  EXPECT_EQ(recovered->snapshot_seq, run.snapshot_seq);
  EXPECT_EQ(recovered->replayed, run.records - run.snapshot_seq);
  // The outputs of the replayed records are the tail of the first run's.
  const std::vector<Output> tail(
      run.outputs.begin() + static_cast<std::ptrdiff_t>(run.outputs_at_snapshot),
      run.outputs.end());
  EXPECT_TRUE(markets.sink.outputs == tail);
  EXPECT_TRUE(markets.state(recovered->next_input_seq, timers) == run.final_state);
  EXPECT_TRUE(markets.first.check_invariants());
  EXPECT_TRUE(markets.second.check_invariants());

  // With the snapshot the journal before it is not needed any more.
  recovered->journal->discard_before(recovered->snapshot_seq + 1);
  std::filesystem::remove_all(journal.directory);
  std::filesystem::remove_all(snapshots);
}

// A market saved in the middle of a call: orders held for the cross, the last
// indicative, the phase. The copy runs the cross and the rest of the day the same.
TEST(Replay, AMarketSavedDuringACallCrossesAndClosesExactlyAsTheOneThatSavedIt) {
  Pair pair(4096, 4096, 340 * kNanosecondsPerSecond);
  for (const char* const line :
       {"new 1 1 sell 100 ACME @10.00", "new 2 2 buy 60 ACME @10.02", "new 3 3 buy 50 ACME market",
        "new 4 4 buy 20 ACME @10.00 ato", "new 5 5 sell 30 ACME @10.01 atc",
        "new 6 6 buy 40 ACME @9.99 gtc", "new 7 7 sell 10 ACME stop 9.90"}) {
    std::string error;
    pair.process(parse_input(line, error).value_or(Input{}));
  }
  while (pair.advance(345 * kNanosecondsPerSecond)) {
  }
  std::vector<std::byte> saved;
  pair.engine.save(saved);

  Recorder copy_outputs;
  Market<Recorder> copy({.market_id = kMarketId, .max_orders = 4096, .schedule = kTestSchedule},
                        kInstruments, copy_outputs);
  std::span<const std::byte> remaining = saved;
  ASSERT_TRUE(copy.load(remaining));
  EXPECT_TRUE(remaining.empty());
  EXPECT_EQ(copy.phase(), Phase::pre_open);
  EXPECT_EQ(copy.open_orders(), 7U);

  // The rest of the day and the start of the next, timer by timer.
  std::size_t compared = 0;
  while (pair.advance(700 * kNanosecondsPerSecond)) {
    Input timer;
    timer.kind = InputKind::timer;
    timer.input_seq = pair.inputs;
    timer.timestamp = pair.now;
    // The timer the pair has just given the original is the one the copy gets.
    timer.client_order_id = pair.last_timer;
    copy_outputs.outputs.clear();
    copy.process(timer);
    ASSERT_TRUE(copy_outputs.outputs == pair.recorder.outputs) << "at " << time_text(pair.now);
    compared += copy_outputs.outputs.size();
  }
  EXPECT_GT(compared, 20U);
  std::vector<std::byte> original_end;
  std::vector<std::byte> copy_end;
  pair.engine.save(original_end);
  copy.save(copy_end);
  EXPECT_TRUE(original_end == copy_end);
}

// § Matching engine: the journal of a market is lost. The new market closes the orders that were
// open in it with its first input, whether or not it was saved and loaded before, and numbers on.
TEST(Replay, AMarketWhoseJournalIsLostClosesWhatWasOpenAndNumbersOn) {
  constexpr std::uint64_t kAfter = std::uint64_t{1} << 32;
  const std::vector<Leftover> open{{.order_id = (std::uint64_t{kMarketId} << 48U) | 17,
                                    .account_id = 5,
                                    .gateway_id = 9,
                                    .client_order_id = 31,
                                    .symbol = Symbol("ACME"),
                                    .limit_price = 100'000,
                                    .quantity = 50,
                                    .cumulative_quantity = 20,
                                    .cumulative_notional = 2'000'000,
                                    .side = Side::sell,
                                    .time_in_force = TimeInForce::good_till_cancel},
                                   {.order_id = (std::uint64_t{kMarketId} << 48U) | 18,
                                    .account_id = 6,
                                    .gateway_id = 9,
                                    .client_order_id = 32,
                                    .symbol = Symbol("ACME"),
                                    .quantity = 10}};
  const MarketConfig config{.market_id = kMarketId, .max_orders = 4096, .schedule = kTestSchedule};
  Recorder outputs;
  Market<Recorder> market(config, kInstruments, outputs);
  market.start_after(kAfter, open);
  std::vector<std::byte> saved;
  market.save(saved);
  // As a first start does it: what was saved is loaded into the market that saved it.
  std::span<const std::byte> state = saved;
  ASSERT_TRUE(market.load(state));
  EXPECT_TRUE(state.empty());

  Input wake;
  wake.kind = InputKind::timer;
  wake.input_seq = 1;
  wake.timestamp = 400 * kNanosecondsPerSecond;
  wake.client_order_id = timer_id(TimerKind::wake, 0, 0);
  market.process(wake);
  std::vector<Report> reports;
  for (const auto& output : outputs.outputs) {
    if (const Report* const report = std::get_if<Report>(&output)) {
      reports.push_back(*report);
    }
  }
  ASSERT_EQ(reports.size(), 2U);
  EXPECT_EQ(reports[0].exec_type, ExecType::canceled);
  EXPECT_EQ(reports[0].order_status, OrderStatus::closed_canceled);
  EXPECT_EQ(reports[0].order_id, open[0].order_id);
  EXPECT_EQ(reports[0].account_id, 5U);
  EXPECT_EQ(reports[0].gateway_id, 9U);
  EXPECT_EQ(reports[0].client_order_id, 31U);
  EXPECT_EQ(reports[0].cumulative_quantity, 20);
  EXPECT_EQ(reports[0].leaves_quantity, 0);
  EXPECT_EQ(reports[0].exec_id, kAfter + 1);
  EXPECT_EQ(reports[1].order_id, open[1].order_id);

  // Once: the next input finds nothing left to close, and a new order has a new number.
  outputs.outputs.clear();
  std::string error;
  Input order = parse_input("new 1 1 buy 10 ACME @10.00 gtc", error).value_or(Input{});
  order.input_seq = 2;
  order.timestamp = wake.timestamp + 1;
  market.process(order);
  const Report* const accepted = std::get_if<Report>(&outputs.outputs.front());
  ASSERT_NE(accepted, nullptr);
  EXPECT_EQ(accepted->exec_type, ExecType::order_accepted);
  EXPECT_EQ(accepted->order_id, (std::uint64_t{kMarketId} << 48U) | (kAfter + 1));
  EXPECT_EQ(accepted->exec_id, kAfter + 3);
}

// A market saved with one symbol paused after a limit state, one under an
// operator's halt and band, and a reference price that has followed trades.
TEST(Replay, AMarketSavedDuringAPauseAndAHaltReopensExactlyAsTheOneThatSavedIt) {
  Pair pair(4096, 4096, 400 * kNanosecondsPerSecond);
  const auto give = [&pair](const char* line) {
    std::string error;
    pair.process(parse_input(line, error).value_or(Input{}));
  };
  for (const char* const line :
       {"new 1 1 sell 10 ACME @10.20", "new 2 2 buy 10 ACME @10.20", "new 3 3 buy 100 ACME @11.00",
        "admin band PENNY 100", "new 4 4 sell 50 PENNY @0.52", "admin halt PENNY",
        "new 5 5 buy 50 PENNY @0.53", "new 6 6 buy 20 BIG @500.00"}) {
    give(line);
  }
  // Fifteen session-seconds later ACME pauses; orders for its reopening come in.
  while (pair.advance(400'500'000'000)) {
  }
  give("new 7 7 sell 60 ACME @10.40");
  give("new 8 8 sell 20 ACME market");
  std::vector<std::byte> saved;
  pair.engine.save(saved);

  Recorder copy_outputs;
  Market<Recorder> copy({.market_id = kMarketId, .max_orders = 4096, .schedule = kTestSchedule},
                        kInstruments, copy_outputs);
  std::span<const std::byte> remaining = saved;
  ASSERT_TRUE(copy.load(remaining));
  EXPECT_TRUE(remaining.empty());

  // Both get the same from here: the timers of the pause, the operator, orders, the day's end.
  std::size_t compared = 0;
  bool reopened = false;
  const auto same_after = [&](const Input& input) {
    Input stamped = input;
    stamped.input_seq = pair.inputs;
    stamped.timestamp = pair.now;
    copy_outputs.outputs.clear();
    copy.process(stamped);
    ASSERT_TRUE(copy_outputs.outputs == pair.recorder.outputs) << "at " << time_text(pair.now);
    compared += copy_outputs.outputs.size();
    for (const Output& output : copy_outputs.outputs) {
      const Trade* const trade = std::get_if<Trade>(&output);
      reopened = reopened || (trade != nullptr && trade->symbol == Symbol("ACME") &&
                              trade->condition == TradeCondition::reopening_cross);
    }
  };
  const auto timers_until = [&](std::int64_t time) {
    while (pair.advance(time)) {
      Input timer;
      timer.kind = InputKind::timer;
      timer.client_order_id = pair.last_timer;
      same_after(timer);
    }
  };
  timers_until(404 * kNanosecondsPerSecond);
  EXPECT_TRUE(reopened) << "the pause ended with its cross in the copy too";
  for (const char* const line :
       {"admin resume PENNY", "new 9 9 buy 10 PENNY @0.60", "new 9 10 sell 10 ACME @9.00"}) {
    std::string error;
    const Input input = parse_input(line, error).value_or(Input{});
    pair.process(input);
    same_after(input);
  }
  timers_until(700 * kNanosecondsPerSecond);
  EXPECT_GT(compared, 60U);
  std::vector<std::byte> original_end;
  std::vector<std::byte> copy_end;
  pair.engine.save(original_end);
  copy.save(copy_end);
  EXPECT_TRUE(original_end == copy_end);
}

TEST(Replay, AMarketLoadedFromItsSnapshotGoesOnExactlyAsTheOneThatSavedIt) {
  std::mt19937_64 random(12);
  Recorder original_outputs;
  Market<Recorder> original({.market_id = 1, .max_orders = 4096}, kInstruments, original_outputs);
  const auto at = [](Input input, std::uint64_t id) {
    input.timestamp = (9000 * kNanosecondsPerSecond) + static_cast<std::int64_t>(id);
    return input;
  };
  for (std::uint64_t id = 1; id <= 5'000; ++id) {
    original.process(at(next_input(random, id), id));
  }
  std::vector<std::byte> saved;
  original.save(saved);
  ASSERT_GT(original.open_orders(), 20U) << "a snapshot of an empty market proves little";

  Recorder copy_outputs;
  Market<Recorder> copy({.market_id = 1, .max_orders = 4096}, kInstruments, copy_outputs);
  std::span<const std::byte> remaining = saved;
  ASSERT_TRUE(copy.load(remaining));
  EXPECT_TRUE(remaining.empty());
  EXPECT_EQ(copy.open_orders(), original.open_orders());

  original_outputs.outputs.clear();
  for (std::uint64_t id = 5'001; id <= 10'000; ++id) {
    const Input input = at(next_input(random, id), id);
    original.process(input);
    copy.process(input);
  }
  EXPECT_TRUE(copy_outputs.outputs == original_outputs.outputs);
  EXPECT_GT(copy_outputs.outputs.size(), 10'000U);
}

TEST(Replay, ASnapshotOfOtherMarketsOrInstrumentsIsRefused) {
  Recorder recorder;
  using Plain = Market<Recorder>;
  Plain market({.market_id = 1, .max_orders = 64}, kInstruments, recorder);
  std::vector<std::byte> saved;
  market.save(saved);

  Plain other_market({.market_id = 2, .max_orders = 64}, kInstruments, recorder);
  std::span<const std::byte> bytes = saved;
  EXPECT_FALSE(other_market.load(bytes));

  const std::array<Instrument, 1> fewer{make_instrument("ACME", 100'000)};
  Plain other_instruments({.market_id = 1, .max_orders = 64}, fewer, recorder);
  bytes = saved;
  EXPECT_FALSE(other_instruments.load(bytes));

  Plain truncated({.market_id = 1, .max_orders = 64}, kInstruments, recorder);
  bytes = std::span(saved).first(saved.size() - 1);
  EXPECT_FALSE(truncated.load(bytes));
}

TEST(Replay, AJournalWhoseInputsDoNotFollowOnIsRefused) {
  const JournalConfig config{.directory = scratch("journal"),
                             .sync = JournalSync::none,
                             .segment_records = Journal::kMaxBatch};
  {
    auto journal = Journal::open(config, 0, [](const JournalRecord&) {}).value();
    Input input;
    input.input_seq = 1;
    journal->append(1, input);
    input.input_seq = 3;
    journal->append(1, input);
    ASSERT_TRUE(journal->commit().has_value());
  }
  Markets markets;
  TimerQueue timers(16);
  const auto recovered = recover<Engine>(config, scratch("snapshots"), markets.both, timers);
  ASSERT_FALSE(recovered.has_value());
  EXPECT_EQ(recovered.error(), "journal: record 2 is input 3 of market 1, where input 2 is next");
  std::filesystem::remove_all(config.directory);
}

}  // namespace
}  // namespace dse::engine::test
