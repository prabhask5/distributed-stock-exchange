#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dse/dds/participant.hpp"
#include "dse/engine/outputs.hpp"

namespace dse::engine {

/// The engine's way out to DDS (specs 03 and 04): one thread takes the
/// markets' outputs off their rings, numbers each (`Outbox`), writes
/// execution reports to `dse.exec.v1` and everything else to `dse.md.v1` in
/// the market's partition, and answers `dse.retransmit.request.v1` from what
/// the outboxes still keep.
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

  struct Market {
    std::uint16_t market_id = 0;
    /// How many outputs of each stream stay available (`DSE_RETRANSMIT_WINDOW`).
    std::size_t retransmit_window = 1'000'000;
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

  /// A market's outbox: its counters go into a snapshot and come back from one.
  [[nodiscard]] Outbox* outbox(std::uint16_t market_id) noexcept;

  /// Numbers and keeps an output without writing it: for the outputs of the
  /// journal's replay at start, which were published before the restart.
  void replayed(const OutputRecord& output) noexcept;

  /// How many readers a market's writers are matched with now: of execution
  /// reports, of market data, and of retransmission replies. A reader that
  /// has not been matched yet gets nothing of what is written meanwhile.
  struct Readers {
    std::int32_t reports = 0;
    std::int32_t market_data = 0;
    std::int32_t replies = 0;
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
