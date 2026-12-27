#pragma once

#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dse/engine/journal.hpp"
#include "dse/engine/sequencer.hpp"
#include "dse/engine/snapshot.hpp"

/// An engine's state on disk and the way back to it (§ Matching engine): the snapshot
/// before the newest, then the journal's records after it, each given to its
/// market again. Because a market's outputs are a function of its inputs,
/// what the markets put out while replaying is what they put out the first
/// time, and what they are afterwards is what they were.
namespace dse::engine {

/// Appends the state of an engine between two inputs: every market with the
/// `input_seq` its next input gets, then the timers that are waiting.
template <class Market>
void save_state(std::span<Market* const> markets, std::span<const std::uint64_t> next_input_seq,
                const TimerQueue& timers, std::vector<std::byte>& out) {
  const auto put = [&out](const auto& value) {
    const auto bytes = std::as_bytes(std::span(&value, 1));
    out.insert(out.end(), bytes.begin(), bytes.end());
  };
  put(static_cast<std::uint32_t>(markets.size()));
  for (std::size_t i = 0; i < markets.size(); ++i) {
    put(next_input_seq[i]);
    markets[i]->save(out);
  }
  const std::vector<TimerRequest> waiting = timers.waiting();
  put(static_cast<std::uint32_t>(waiting.size()));
  for (const TimerRequest& request : waiting) {
    put(request);
  }
}

struct Recovered {
  /// Open at the end of what was replayed, ready for the next record.
  std::unique_ptr<Journal> journal;
  /// For each market, in the order given: the `input_seq` its next input gets.
  std::vector<std::uint64_t> next_input_seq;
  /// The snapshot recovery started from; 0 when it started from nothing.
  std::uint64_t snapshot_seq = 0;
  /// How many journal records were given to the markets again.
  std::uint64_t replayed = 0;
};

/// Brings new markets (with the instruments they had) and an empty timer
/// queue back to where the journal ends. The markets' sinks receive the
/// outputs of the replayed inputs, and must put the timers the markets ask
/// for straight into `timers`: a timer asked for during the replay may come
/// due later in the same replay, and is taken out of the queue then. An
/// error names what is wrong on disk.
template <class Market>
[[nodiscard]] std::expected<Recovered, std::string> recover(const JournalConfig& journal,
                                                            const std::filesystem::path& snapshots,
                                                            std::span<Market* const> markets,
                                                            TimerQueue& timers) {
  Recovered recovered;
  recovered.next_input_seq.assign(markets.size(), 1);

  // Not the newest: what the markets put out since the one before it is then there to be asked
  // for again, by a data service that had not recorded it all when the newest was written.
  if (const auto snapshot = read_earlier_snapshot(snapshots)) {
    std::span<const std::byte> state = snapshot->state;
    const auto get = [&state](auto& value) {
      if (state.size() < sizeof value) {
        return false;
      }
      std::memcpy(&value, state.data(), sizeof value);
      state = state.subspan(sizeof value);
      return true;
    };
    std::uint32_t count = 0;
    bool whole = get(count) && count == markets.size();
    for (std::size_t i = 0; whole && i < markets.size(); ++i) {
      whole = get(recovered.next_input_seq[i]) && markets[i]->load(state);
    }
    std::uint32_t waiting = 0;
    whole = whole && get(waiting);
    for (std::uint32_t i = 0; whole && i < waiting; ++i) {
      TimerRequest request;
      whole = get(request) && timers.add(request);
    }
    if (!whole || !state.empty()) {
      return std::unexpected(
          std::format("snapshot: the snapshot at record {} in {} does not fit this engine's "
                      "markets and instruments",
                      snapshot->journal_seq, snapshots.string()));
    }
    recovered.snapshot_seq = snapshot->journal_seq;
  }

  std::string problem;
  auto opened = Journal::open(journal, recovered.snapshot_seq, [&](const JournalRecord& record) {
    if (!problem.empty()) {
      return;
    }
    for (std::size_t i = 0; i < markets.size(); ++i) {
      if (markets[i]->market_id() != record.market_id) {
        continue;
      }
      if (record.input.input_seq != recovered.next_input_seq[i]) {
        problem = std::format("journal: record {} is input {} of market {}, where input {} is next",
                              record.journal_seq, record.input.input_seq, record.market_id,
                              recovered.next_input_seq[i]);
        return;
      }
      ++recovered.next_input_seq[i];
      if (record.input.kind == InputKind::timer) {
        timers.remove(record.market_id, record.input.client_order_id);
      }
      markets[i]->process(record.input);
      ++recovered.replayed;
      return;
    }
    problem = std::format("journal: record {} is for market {}, which this engine does not own",
                          record.journal_seq, record.market_id);
  });
  if (!opened) {
    return std::unexpected(std::move(opened).error());
  }
  if (!problem.empty()) {
    return std::unexpected(std::move(problem));
  }
  recovered.journal = std::move(*opened);
  return recovered;
}

}  // namespace dse::engine
