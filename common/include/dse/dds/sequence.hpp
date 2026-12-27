#pragma once

#include <cstdint>

namespace dse::dds {

/// Follows one stream's `stream_seq` (§ Messaging): numbers count from 1 without
/// gaps, so anything else is a duplicate or a gap to recover.
///
/// The tracker never moves past a gap by itself. The consumer keeps the
/// message that arrived early, asks for the missing range, feeds the
/// retransmitted messages in order, and then feeds what it kept; or it gives
/// up on the range and calls `resume_at`.
class SequenceTracker {
 public:
  enum class Kind : std::uint8_t {
    /// The next message of the stream: process it.
    in_order,
    /// Already seen: drop it.
    duplicate,
    /// Ahead of the stream: `first_missing`..`last_missing` have not arrived.
    gap,
  };

  struct Observation {
    Kind kind = Kind::in_order;
    /// The inclusive range to ask for when `kind` is `gap`; 0 otherwise.
    std::uint64_t first_missing = 0;
    std::uint64_t last_missing = 0;

    friend constexpr bool operator==(const Observation&, const Observation&) = default;
  };

  /// Classifies `seq` and, when it is in order, expects its successor next.
  [[nodiscard]] constexpr Observation observe(std::uint64_t seq) noexcept {
    if (seq == next_) {
      ++next_;
      return {};
    }
    if (seq < next_) {
      return {.kind = Kind::duplicate};
    }
    return {.kind = Kind::gap, .first_missing = next_, .last_missing = seq - 1};
  }

  /// The sequence number the stream continues with.
  [[nodiscard]] constexpr std::uint64_t next() const noexcept { return next_; }

  /// Continues the stream at `seq`: after a snapshot or a query replaced the
  /// messages before it, or when joining a stream that is already running.
  constexpr void resume_at(std::uint64_t seq) noexcept { next_ = seq; }

 private:
  std::uint64_t next_ = 1;
};

/// What an engine's numbers begin after: 0 for a market's first journal, and for one that is begun
/// anew the next multiple of this beyond what is recorded (§ Matching engine). Whoever followed the
/// journal before finds a gap at the change, which it knows by the number that follows it.
inline constexpr std::uint64_t kJournalStride = std::uint64_t{1} << 32;

/// What the numbers of a new journal begin after, when the numbers up to `recorded` are known to
/// be taken. The last ones may not have been recorded: a million more are passed over for them.
[[nodiscard]] constexpr std::uint64_t new_journal_after(std::uint64_t recorded) noexcept {
  constexpr std::uint64_t kUnrecorded = std::uint64_t{1} << 20;
  return recorded == 0 ? 0 : ((recorded + kUnrecorded) / kJournalStride + 1) * kJournalStride;
}

/// How many messages are missing between the one expected `next` and `available`, the first that
/// can still be had: those of the journal `available` is of. What an earlier journal still had
/// to say when it was lost, nobody knows.
[[nodiscard]] constexpr std::uint64_t missing_between(std::uint64_t next,
                                                      std::uint64_t available) noexcept {
  const std::uint64_t begun = ((available - 1) / kJournalStride * kJournalStride) + 1;
  return available <= next ? 0 : available - (next < begun ? begun : next);
}

}  // namespace dse::dds
