#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <thread>
#include <variant>
#include <vector>

#include "dse/engine/ring.hpp"
#include "dse/engine/types.hpp"

/// A market's outputs on their way out (§ Messaging and § Matching engine): from the engine
/// thread through a ring to the publisher, which numbers them, keeps the
/// recent ones for retransmission, and writes them to DDS.
namespace dse::engine {

/// One output of a market, as its thread hands it over.
struct OutputRecord {
  /// The session time of the input that caused it.
  std::int64_t timestamp = 0;
  std::uint16_t market_id = 0;
  std::variant<Report, Trade, LevelUpdate, Statistics, PhaseUpdate, Indicative, HaltUpdate> body;
};
static_assert(std::is_trivially_copyable_v<OutputRecord>);

/// The sink a market's thread gives its `Market`: every output goes on the
/// ring to the publisher. No output is ever dropped: when the ring is full
/// the engine thread waits for the publisher, and the wait reaches the
/// gateways as `exchange busy` through the rings behind it.
class RingSink {
 public:
  /// `timers` is where the market's timer requests go, on their way to the sequencer.
  RingSink(SpscRing<OutputRecord>& ring, SpscRing<TimerRequest>& timers) noexcept
      : ring_(&ring), timers_(&timers) {}

  /// Before each input: what its outputs are stamped with.
  void begin(std::uint16_t market_id, std::int64_t timestamp) noexcept {
    market_id_ = market_id;
    timestamp_ = timestamp;
  }

  void report(const Report& report) noexcept { push(report); }
  void trade(const Trade& trade) noexcept { push(trade); }
  void level(const LevelUpdate& level) noexcept { push(level); }
  void statistics(const Statistics& statistics) noexcept { push(statistics); }
  void phase(const PhaseUpdate& phase) noexcept { push(phase); }
  void indicative(const Indicative& indicative) noexcept { push(indicative); }
  void halt(const HaltUpdate& halt) noexcept { push(halt); }
  void timer(const TimerRequest& request) noexcept {
    while (!timers_->try_push(request)) {
      std::this_thread::yield();
    }
  }

 private:
  template <class Body>
  void push(const Body& body) noexcept {
    const OutputRecord record{.timestamp = timestamp_, .market_id = market_id_, .body = body};
    while (!ring_->try_push(record)) {
      std::this_thread::yield();
    }
  }

  SpscRing<OutputRecord>* ring_;
  SpscRing<TimerRequest>* timers_;
  std::uint16_t market_id_ = 0;
  std::int64_t timestamp_ = 0;
};

/// Which of a market's two streams an output belongs to (§ Messaging).
enum class Stream : std::uint8_t { execution_reports, market_data };

/// An output with its numbers: `market_seq` orders all of a market's outputs,
/// `stream_seq` counts its stream — the market's market data, or the market's
/// execution reports to one gateway.
struct Numbered {
  std::uint64_t market_seq = 0;
  std::uint64_t stream_seq = 0;
  /// For an execution report: its number among all the market's reports, to
  /// whatever gateway. 0 for market data.
  std::uint64_t report_seq = 0;
  OutputRecord output;

  [[nodiscard]] Stream stream() const noexcept {
    return std::holds_alternative<Report>(output.body) ? Stream::execution_reports
                                                       : Stream::market_data;
  }
  /// The gateway of an execution report; 0 for market data.
  [[nodiscard]] std::uint64_t gateway_id() const noexcept {
    const Report* const report = std::get_if<Report>(&output.body);
    return report != nullptr ? report->gateway_id : 0;
  }
};

/// Numbers one market's outputs and keeps the most recent of them, so that a
/// consumer that missed some can ask for them again (§ Messaging).
///
/// The numbers are a function of the outputs, which are a function of the
/// journal: replaying the journal through a new market and a new `Outbox`
/// gives every output the numbers it had. After recovery from a snapshot the
/// counters come from the snapshot (`save`, `load`) and the outputs from
/// before it are no longer kept.
class Outbox {
 public:
  /// Keeps the last `window` outputs of each stream. `gateways` is how many
  /// gateways' execution-report streams it can count.
  Outbox(std::uint16_t market_id, std::size_t window, std::size_t gateways = 256);

  [[nodiscard]] std::uint16_t market_id() const noexcept { return market_id_; }

  /// Counts from after `number` in every stream, a gateway's that has had no report yet too: for a
  /// new outbox whose market had another journal before (§ Matching engine).
  void start_after(std::uint64_t number) noexcept {
    begins_after_ = market_seq_ = market_data_seq_ = reports_before_ = number;
    overflow_.stream_seq = number;
  }

  /// Numbers the output and keeps it. The reference is valid until the next call.
  const Numbered& add(const OutputRecord& output) noexcept;

  [[nodiscard]] std::uint64_t market_seq() const noexcept { return market_seq_; }
  /// The last `stream_seq` of the market-data stream, and of a gateway's execution reports.
  [[nodiscard]] std::uint64_t market_data_seq() const noexcept { return market_data_seq_; }
  [[nodiscard]] std::uint64_t execution_seq(std::uint64_t gateway_id) const noexcept;
  /// The last `report_seq`: how many execution reports the market has put out.
  [[nodiscard]] std::uint64_t report_seq() const noexcept {
    return reports_before_ + reports_.written;
  }

  /// What a request for `first..last` of a stream gets.
  struct Range {
    /// The oldest `stream_seq` still kept, when `first` is older than that; 0 otherwise.
    std::uint64_t first_available = 0;
    /// The last `stream_seq` handed to `send`; `first - 1` when there was nothing to send.
    std::uint64_t last_sent = 0;
  };

  /// Calls `send(const Numbered&)` for the outputs `first..last` of a stream
  /// (a gateway's execution reports, or the market data when `stream` says
  /// so), in order, at most `limit` of them. Nothing is sent when `first` is
  /// no longer kept.
  template <class Send>
  [[nodiscard]] Range range(Stream stream, std::uint64_t gateway_id, std::uint64_t first,
                            std::uint64_t last, std::size_t limit, Send send) const {
    const Kept& kept = stream == Stream::market_data ? market_data_ : reports_;
    Range result{.last_sent = first - 1};
    const std::uint64_t newest =
        stream == Stream::market_data ? market_data_seq_ : execution_seq(gateway_id);
    last = std::min(last, newest);
    if (first == 0 || first > last) {
      return result;
    }
    // The stream's outputs are linked newest to oldest: walk back to `first`.
    std::uint64_t position = stream == Stream::market_data ? kept.written : newest_of(gateway_id);
    std::uint64_t at_first = 0;
    while (position != 0 && kept.holds(position) &&
           kept.at(position).numbered.stream_seq >= first) {
      at_first = position;
      position = kept.at(position).previous;
    }
    if (at_first == 0 || kept.at(at_first).numbered.stream_seq != first) {
      // `first` has been overwritten: say where the stream starts now.
      result.first_available = at_first == 0 ? newest + 1 : kept.at(at_first).numbered.stream_seq;
      return result;
    }
    // Forwards from there: every later slot, skipping other gateways' reports.
    for (position = at_first; position <= kept.written && limit > 0; ++position) {
      const Numbered& numbered = kept.at(position).numbered;
      if (stream == Stream::execution_reports && numbered.gateway_id() != gateway_id) {
        continue;
      }
      if (numbered.stream_seq > last) {
        break;
      }
      send(numbered);
      result.last_sent = numbered.stream_seq;
      --limit;
    }
    return result;
  }

  /// Calls `send(const Numbered&)` for the market's execution reports
  /// `first..last` by `report_seq`, to every gateway, in order, at most
  /// `limit` of them. Nothing is sent when `first` is no longer kept.
  template <class Send>
  [[nodiscard]] Range all_reports(std::uint64_t first, std::uint64_t last, std::size_t limit,
                                  Send send) const {
    Range result{.last_sent = first - 1};
    last = std::min(last, report_seq());
    if (first == 0 || first > last) {
      return result;
    }
    // The n-th report since this outbox began is at position n.
    if (first <= reports_before_ || !reports_.holds(first - reports_before_)) {
      const std::uint64_t oldest =
          reports_.written > reports_.size ? reports_.written - reports_.size + 1 : 1;
      result.first_available = reports_before_ + oldest;
      return result;
    }
    for (std::uint64_t seq = first; seq <= last && limit > 0; ++seq, --limit) {
      send(reports_.at(seq - reports_before_).numbered);
      result.last_sent = seq;
    }
    return result;
  }

  /// The counters, for a snapshot; and back. `load` is for a new outbox.
  void save(std::vector<std::byte>& out) const;
  [[nodiscard]] bool load(std::span<const std::byte>& in);

 private:
  struct Slot {
    Numbered numbered;
    /// The position of the stream's previous output; 0 when there is none.
    std::uint64_t previous = 0;
  };

  struct Release {
    void operator()(Slot* slots) const noexcept {
      std::free(slots);  // NOLINT(*-no-malloc): the counterpart of the calloc in Kept
    }
  };

  /// The last `size` outputs of a kind, by position: the n-th written is
  /// position n. The memory is asked for zeroed and not touched until an
  /// output is kept in it, so a window of a million outputs costs an idle
  /// engine nothing (§ Performance, idle memory).
  struct Kept {
    explicit Kept(std::size_t window)
        // NOLINTNEXTLINE(*-no-malloc): zero pages on demand, which new would touch
        : slots(static_cast<Slot*>(std::calloc(window, sizeof(Slot)))), size(window) {
      if (slots == nullptr) {
        throw std::bad_alloc();
      }
    }

    std::unique_ptr<Slot, Release> slots;
    std::size_t size;
    std::uint64_t written = 0;

    [[nodiscard]] bool holds(std::uint64_t position) const noexcept {
      return position != 0 && position <= written && written - position < size;
    }
    [[nodiscard]] const Slot& at(std::uint64_t position) const noexcept {
      return slots.get()[(position - 1) % size];
    }
    [[nodiscard]] Slot& next() noexcept { return slots.get()[written++ % size]; }
  };
  static_assert(std::is_trivially_copyable_v<Slot>);

  struct Gateway {
    std::uint64_t gateway_id = 0;
    std::uint64_t stream_seq = 0;
    /// The position in `reports_` of its newest report.
    std::uint64_t newest = 0;
  };

  [[nodiscard]] Gateway* gateway(std::uint64_t gateway_id) noexcept;
  [[nodiscard]] const Gateway* find_gateway(std::uint64_t gateway_id) const noexcept;
  [[nodiscard]] std::uint64_t newest_of(std::uint64_t gateway_id) const noexcept;

  std::uint16_t market_id_;
  /// What a gateway's stream begins after.
  std::uint64_t begins_after_ = 0;
  std::uint64_t market_seq_ = 0;
  std::uint64_t market_data_seq_ = 0;
  /// The reports put out before this outbox began: those of before the
  /// snapshot it was loaded from, which it does not keep.
  std::uint64_t reports_before_ = 0;
  Kept reports_;
  Kept market_data_;
  /// Open addressing by gateway id; a gateway id of 0 marks a free slot.
  std::vector<Gateway> gateways_;
  std::size_t gateway_count_ = 0;
  /// Reports of gateways beyond the table's capacity are counted here, as one stream.
  Gateway overflow_;
};

}  // namespace dse::engine
