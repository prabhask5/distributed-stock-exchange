#include <gtest/gtest.h>

#include <filesystem>
#include <random>
#include <vector>

#include "dse/engine/recovery.hpp"
#include "markets.hpp"

// Spec 04: replaying a journal gives exactly the outputs of the first run,
// and leaves the markets exactly as they were, with or without a snapshot on
// the way.

namespace dse::engine::test {
namespace {

using Engine = Market<Recorder>;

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
    input.stop_price = centre + ((static_cast<Price>(pick(0, 12)) - 6) * tick);
    input.quantity = static_cast<Quantity>(pick(1, 9)) * 10;
    const std::uint64_t type = pick(1, 10);
    input.type = type <= 7 ? OrderType::limit : static_cast<OrderType>(type - 7);
    input.self_trade_prevention = static_cast<SelfTradePrevention>(pick(0, 4));
    input.all_or_none = pick(1, 10) == 1;
  } else if (roll <= 85) {
    input.kind = InputKind::cancel;
    input.original_client_order_id = id - pick(1, 200);
  } else if (roll <= 98) {
    input.kind = InputKind::replace;
    input.original_client_order_id = id - pick(1, 200);
    input.quantity = static_cast<Quantity>(pick(1, 9)) * 10;
    input.price = 100'000;
  } else {
    input.kind = InputKind::mass_cancel;
    input.scope = MassCancelScope::all_orders;
  }
  return input;
}

/// Two markets with the same instruments, as an engine owning markets 1 and 2 has them.
struct Markets {
  Recorder recorder;
  Engine first{{.market_id = 1, .max_orders = 4096}, kInstruments, recorder};
  Engine second{{.market_id = 2, .max_orders = 4096}, kInstruments, recorder};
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
  /// How many outputs there were when record `snapshot_at` had been processed.
  std::size_t outputs_at_snapshot = 0;
  std::vector<std::byte> final_state;
  std::uint64_t records = 0;
};

/// Runs `count` inputs through a sequencer, its journal and the two markets,
/// taking a snapshot after `snapshot_at` records (0: none).
FirstRun first_run(const JournalConfig& journal_config, const std::filesystem::path& snapshots,
                   std::uint64_t count, std::uint64_t snapshot_at) {
  FirstRun run;
  Markets markets;
  TimerQueue timers(16);
  auto journal = Journal::open(journal_config, 0, [](const JournalRecord&) {}).value();
  SpscRing<Routed> from_gateway(8192);
  SpscRing<Routed> to_engine(8192);
  std::int64_t now = 0;
  Sequencer sequencer(
      *journal,
      {{.market_id = 1, .to_engine = &to_engine}, {.market_id = 2, .to_engine = &to_engine}},
      {&from_gateway}, nullptr, timers, [&now] { return now += 1000; });

  std::mt19937_64 random(11);
  for (std::uint64_t id = 1; id <= count; ++id) {
    Routed routed;
    routed.market_id = static_cast<std::uint16_t>(1 + (random() % 2));
    routed.input = next_input(random, id);
    EXPECT_TRUE(from_gateway.try_push(routed));
    // Irregular batches: sometimes one input to a commit, sometimes hundreds.
    if (random() % 50 != 0 && id != count && id != snapshot_at) {
      continue;
    }
    sequencer.poll();
    Routed sequenced;
    while (to_engine.try_pop(sequenced)) {
      markets.both.at(sequenced.market_id - 1U)->process(sequenced.input);
    }
    if (id == snapshot_at) {
      const std::array<std::uint64_t, 2> next{sequencer.next_input_seq(1),
                                              sequencer.next_input_seq(2)};
      EXPECT_EQ(journal->last_durable(), snapshot_at);
      EXPECT_TRUE(write_snapshot(snapshots, journal->last_durable(), markets.state(next, timers))
                      .has_value());
      run.outputs_at_snapshot = markets.recorder.outputs.size();
    }
  }
  EXPECT_TRUE(sequencer.settled());
  const std::array<std::uint64_t, 2> next{sequencer.next_input_seq(1), sequencer.next_input_seq(2)};
  run.final_state = markets.state(next, timers);
  run.outputs = std::move(markets.recorder.outputs);
  run.records = journal->last_durable();
  EXPECT_TRUE(markets.first.check_invariants());
  EXPECT_TRUE(markets.second.check_invariants());
  return run;
}

TEST(Replay, AJournalReplayedFromItsStartGivesTheSameOutputsAndTheSameState) {
  const JournalConfig journal{.directory = scratch("journal"),
                              .sync = JournalSync::none,
                              .segment_records = Journal::kMaxBatch};
  const std::filesystem::path snapshots = scratch("snapshots");
  const FirstRun run = first_run(journal, snapshots, 30'000, 0);
  ASSERT_EQ(run.records, 30'000U);
  ASSERT_GT(run.outputs.size(), 60'000U);

  Markets markets;
  TimerQueue timers(16);
  const auto recovered = recover<Engine>(journal, snapshots, markets.both, timers);
  ASSERT_TRUE(recovered.has_value()) << recovered.error();
  EXPECT_EQ(recovered->snapshot_seq, 0U);
  EXPECT_EQ(recovered->replayed, 30'000U);
  EXPECT_EQ(recovered->journal->last_appended(), 30'000U);
  EXPECT_TRUE(markets.recorder.outputs == run.outputs) << "every output, in order";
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

  Markets markets;
  TimerQueue timers(16);
  const auto recovered = recover<Engine>(journal, snapshots, markets.both, timers);
  ASSERT_TRUE(recovered.has_value()) << recovered.error();
  EXPECT_EQ(recovered->snapshot_seq, 21'000U);
  EXPECT_EQ(recovered->replayed, 9'000U);
  // The outputs of the replayed records are the tail of the first run's.
  const std::vector<Output> tail(
      run.outputs.begin() + static_cast<std::ptrdiff_t>(run.outputs_at_snapshot),
      run.outputs.end());
  EXPECT_TRUE(markets.recorder.outputs == tail);
  EXPECT_TRUE(markets.state(recovered->next_input_seq, timers) == run.final_state);
  EXPECT_TRUE(markets.first.check_invariants());
  EXPECT_TRUE(markets.second.check_invariants());

  // With the snapshot the journal before it is not needed any more.
  recovered->journal->discard_before(recovered->snapshot_seq + 1);
  std::filesystem::remove_all(journal.directory);
  std::filesystem::remove_all(snapshots);
}

TEST(Replay, AMarketLoadedFromItsSnapshotGoesOnExactlyAsTheOneThatSavedIt) {
  std::mt19937_64 random(12);
  Recorder original_outputs;
  Engine original({.market_id = 1, .max_orders = 4096}, kInstruments, original_outputs);
  for (std::uint64_t id = 1; id <= 5'000; ++id) {
    original.process(next_input(random, id));
  }
  std::vector<std::byte> saved;
  original.save(saved);
  ASSERT_GT(original.open_orders(), 20U) << "a snapshot of an empty market proves little";

  Recorder copy_outputs;
  Engine copy({.market_id = 1, .max_orders = 4096}, kInstruments, copy_outputs);
  std::span<const std::byte> remaining = saved;
  ASSERT_TRUE(copy.load(remaining));
  EXPECT_TRUE(remaining.empty());
  EXPECT_EQ(copy.open_orders(), original.open_orders());

  original_outputs.outputs.clear();
  for (std::uint64_t id = 5'001; id <= 10'000; ++id) {
    const Input input = next_input(random, id);
    original.process(input);
    copy.process(input);
  }
  EXPECT_TRUE(copy_outputs.outputs == original_outputs.outputs);
  EXPECT_GT(copy_outputs.outputs.size(), 10'000U);
}

TEST(Replay, ASnapshotOfOtherMarketsOrInstrumentsIsRefused) {
  Recorder recorder;
  Engine market({.market_id = 1, .max_orders = 64}, kInstruments, recorder);
  std::vector<std::byte> saved;
  market.save(saved);

  Engine other_market({.market_id = 2, .max_orders = 64}, kInstruments, recorder);
  std::span<const std::byte> bytes = saved;
  EXPECT_FALSE(other_market.load(bytes));

  const std::array<Instrument, 1> fewer{make_instrument("ACME", 100'000)};
  Engine other_instruments({.market_id = 1, .max_orders = 64}, fewer, recorder);
  bytes = saved;
  EXPECT_FALSE(other_instruments.load(bytes));

  Engine truncated({.market_id = 1, .max_orders = 64}, kInstruments, recorder);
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
