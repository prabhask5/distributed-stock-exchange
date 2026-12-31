#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dse/dds/participant.hpp"
#include "dse/engine/outputs.hpp"
#include "dse/engine/view.hpp"

namespace dse::engine {

/// The engine's way out to DDS (§ Messaging and § Matching engine): one thread takes the
/// markets' outputs off their rings, numbers each (`Outbox`), writes
/// execution reports to `dse.exec.v1` and everything else to `dse.md.v1` in
/// the market's partition, and answers `dse.retransmit.request.v1` from what
/// the outboxes still keep. It follows each market's books as its market
/// data describes them (`MarketView`) and writes them to `dse.snapshot.v1`,
/// every symbol once in every interval.
///
/// A write that Fast DDS refuses (a reader that has stopped acknowledging
/// fills a keep-all history) is counted, not retried: the output keeps its
/// number, the readers that are alive see the gap in `stream_seq`, and they
/// ask for it again.
class Publisher {
 public:
  /// The most outputs one retransmission request is answered with; `RANGE_DONE`
  /// says where it stopped, and the consumer asks for the rest.
  static constexpr std::size_t kMaxRetransmitted = 4096;
  /// An answer is written this many outputs at a time, one such slice to a
  /// `poll`, between which the markets' new outputs are published: a
  /// consumer that is behind does not hold up the ones that are not.
  static constexpr std::size_t kAnswerSlice = 64;
  /// The outputs of one matching thread that one `poll` publishes at most. On a machine too slow
  /// for what the markets put out there is always one more: whoever asks for something again is
  /// answered all the same, and the books are published.
  static constexpr std::size_t kMostAtOnce = 512;
  /// The requests a market answers at a time; one beyond them is not taken,
  /// and its sender asks again.
  static constexpr std::size_t kMaxAnswering = 16;

  struct Market {
    std::uint16_t market_id = 0;
    /// How many outputs of each stream stay available (`DSE_RETRANSMIT_WINDOW`).
    std::size_t retransmit_window = 1'000'000;
    /// The market's symbols: the books that snapshots are published of.
    std::vector<Symbol> symbols;
    /// Every symbol's book is published once in this many nanoseconds
    /// (`DSE_SNAPSHOT_INTERVAL`); 0 for no snapshots.
    std::int64_t snapshot_interval = 1'000'000'000;
  };

  [[nodiscard]] static std::expected<std::unique_ptr<Publisher>, std::string> create(
      dds::Participant& participant, std::span<const Market> markets,
      std::vector<SpscRing<OutputRecord>*> outputs);

  Publisher(const Publisher&) = delete;
  Publisher& operator=(const Publisher&) = delete;
  Publisher(Publisher&&) = delete;
  Publisher& operator=(Publisher&&) = delete;
  ~Publisher();

  /// One turn: publishes what has been put out and answers what has been
  /// asked. Returns how many outputs and requests it handled.
  std::size_t poll();

  /// Writes an execution report that belongs to no stream: its numbers are 0,
  /// it is not kept, and it cannot be asked for again. For what the engine
  /// says about a request that never reached a market (`exchange busy`).
  void publish_unnumbered(const OutputRecord& report);

  /// Publishes the book snapshots that are due at `now` (nanoseconds of any
  /// clock that does not go back) and returns how many chunks it wrote. A
  /// market's symbols are spread over the interval, one after the other, so
  /// that no turn writes them all. A snapshot holds exactly the market data
  /// published before it. When a consumer has asked for market data that is
  /// no longer kept, the market's round starts over at once and its
  /// snapshots carry that request's id.
  std::size_t snapshots(std::int64_t now);

  /// A market's books as published: to be seeded from the market
  /// (`MarketView::seed`) before its first output is published.
  [[nodiscard]] MarketView* view(std::uint16_t market_id) noexcept;

  /// A market's outbox: its counters go into a snapshot and come back from one.
  [[nodiscard]] Outbox* outbox(std::uint16_t market_id) noexcept;

  /// Numbers and keeps an output without writing it: for the outputs of the
  /// journal's replay at start, which were published before the restart. The
  /// view is not changed: it is seeded from the market when the replay is done.
  void replayed(const OutputRecord& output) noexcept;

  /// How many readers a market's writers are matched with now: of execution
  /// reports, of market data, and of retransmission replies. A reader that
  /// has not been matched yet gets nothing of what is written meanwhile.
  struct Readers {
    std::int32_t reports = 0;
    std::int32_t market_data = 0;
    std::int32_t report_bundles = 0;
    std::int32_t market_data_bundles = 0;
    std::int32_t replies = 0;
    std::int32_t snapshots = 0;
  };
  [[nodiscard]] Readers readers(std::uint16_t market_id) const;

  /// Writes Fast DDS refused, and requests not answered (another protocol
  /// version, or a market this engine does not own).
  [[nodiscard]] std::uint64_t refused_writes() const noexcept;
  [[nodiscard]] std::uint64_t ignored_requests() const noexcept;

 private:
  struct State;
  explicit Publisher(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace dse::engine
