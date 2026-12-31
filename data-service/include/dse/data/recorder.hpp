#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dse/data/store.hpp"
#include "dse/dds/participant.hpp"
#include "dse/wire/exec.hpp"

/// The data service as a reader of the engines' output (§ Messaging and § Data service):
/// every market's execution reports, followed as one stream by `report_seq`,
/// and its market data by `stream_seq`, written to the ledger through the store.
///
/// Nothing is applied out of order and nothing twice. What arrives ahead of
/// something missing is kept aside while the engine is asked for the missing
/// range. The engine is also asked for whatever follows the last thing
/// applied when the recorder starts (the database says where that is) and
/// then every few seconds, which is how the end of a stream that got lost
/// without anything after it to show the gap is still found.
namespace dse::data {

struct RecorderOptions {
  /// The markets to record: all that the reference data has.
  std::vector<std::uint16_t> markets;
  /// Names this reader in its requests; replies to others are passed over.
  std::uint64_t requester_id = 0;
  /// A request that has not been answered for this long is made again.
  std::chrono::milliseconds retry{2000};
  /// How often each stream asks for anything after what it has.
  std::chrono::milliseconds sweep{5000};
  /// How many messages an engine answers at most at a time (`Publisher::kMaxRetransmitted`).
  std::uint64_t longest_answer = 4096;
  /// The most messages kept aside per stream while a gap is open; what would
  /// be more is dropped and asked for again later.
  std::size_t held_limit = 100'000;
  /// Told of every execution report as it is recorded: in order, each once.
  std::function<void(const wire::ExecutionReport&)> heard;
};

class Recorder {
 public:
  [[nodiscard]] static std::expected<std::unique_ptr<Recorder>, std::string> create(
      dds::Participant& participant, Store& store, RecorderOptions options);

  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;
  Recorder(Recorder&&) = delete;
  Recorder& operator=(Recorder&&) = delete;
  ~Recorder();

  /// One turn: takes what has arrived, queues what is in order for the
  /// store, and asks for what is missing. `now` is nanoseconds of a clock
  /// that does not go back. Returns how many messages it took.
  std::size_t poll(std::int64_t now);

  struct Counters {
    /// Queued for the ledger, in order.
    std::uint64_t reports = 0;
    std::uint64_t market_data = 0;
    /// Seen before: dropped.
    std::uint64_t repeats = 0;
    std::uint64_t requests = 0;
    /// No longer kept by the engine when asked for: gone for good.
    std::uint64_t lost_reports = 0;
    std::uint64_t lost_market_data = 0;
  };
  [[nodiscard]] Counters counters() const noexcept;

  /// The next `report_seq` and market-data `stream_seq` a market waits for.
  [[nodiscard]] std::uint64_t next_report(std::uint16_t market_id) const noexcept;
  [[nodiscard]] std::uint64_t next_market_data(std::uint16_t market_id) const noexcept;

  /// Whether every market's engine is matched: its writers and the reader of this one's requests.
  [[nodiscard]] bool connected() const;

  /// Wakes `waker` when anything arrives.
  void wake(dds::Waker& waker);

  /// Whether an engine that is matched has not answered a request for `within`, however often it
  /// was asked: then it is not there as this side believes, and no asking will change it.
  [[nodiscard]] bool unheard(std::int64_t now, std::chrono::nanoseconds within) const;

  /// Messages kept aside behind a gap, in all streams.
  [[nodiscard]] std::size_t held() const noexcept;

 private:
  struct State;
  explicit Recorder(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace dse::data
