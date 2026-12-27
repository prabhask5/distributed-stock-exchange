#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <utility>

#include "dse/dds/sequence.hpp"

namespace dse::dds {

/// Follows one stream through its gaps (§ Messaging): gives its messages to the
/// consumer in order, each once, keeps those that come early, and says
/// which range to ask the sender for again and when.
///
/// It sends nothing itself. The consumer asks with a `RetransmitRequest` for
/// the range `ask` names, feeds the messages of the answer to `arrive` like
/// any other, and tells the follower how the answer ended.
template <class Message>
class Follower {
 public:
  struct Options {
    /// Messages kept while they wait for earlier ones. One more is dropped
    /// and asked for again later.
    std::size_t held_limit = 16'384;
    /// A request that has no answer after this long is made again.
    std::int64_t retry = 1'000'000'000;
  };

  struct Range {
    std::uint64_t first = 0;
    std::uint64_t last = 0;

    friend constexpr bool operator==(const Range&, const Range&) = default;
  };

  Follower() = default;
  explicit Follower(const Options& options) : options_(options) {}

  /// Whether the stream is being followed. One that is not takes nothing.
  [[nodiscard]] bool joined() const noexcept { return joined_; }
  /// Follows the stream from `seq` on: the next message to apply.
  void join_at(std::uint64_t seq) {
    joined_ = true;
    tracker_.resume_at(seq);
    held_.erase(held_.begin(), held_.lower_bound(seq));
  }

  /// The number of the next message to apply.
  [[nodiscard]] std::uint64_t next() const noexcept { return tracker_.next(); }
  [[nodiscard]] std::size_t held() const noexcept { return held_.size(); }
  /// Messages that came a second time.
  [[nodiscard]] std::uint64_t repeats() const noexcept { return repeats_; }

  /// One message, live or sent again. `apply` is called with it if it is the
  /// next of the stream, and then with those that were kept and now follow.
  template <class Apply>
  void arrive(std::uint64_t seq, const Message& message, const Apply& apply) {
    if (!joined_) {
      return;
    }
    const SequenceTracker::Observation seen = tracker_.observe(seq);
    if (seen.kind == SequenceTracker::Kind::duplicate) {
      ++repeats_;
      return;
    }
    if (seen.kind == SequenceTracker::Kind::gap) {
      if (held_.size() < options_.held_limit) {
        held_.emplace(seq, message);
      }
      return;
    }
    apply(message);
    release(apply);
  }

  /// The range to ask the sender for now, if something is missing and no
  /// request for it is on its way. The caller sends the request and numbers
  /// it `request_id` (not 0). `known_last` is the last number the stream is
  /// known to have reached, if anything says (0 otherwise): what lies
  /// between is missing too, though nothing after it has arrived.
  [[nodiscard]] std::optional<Range> ask(std::uint64_t request_id, std::int64_t now,
                                         std::uint64_t known_last = 0) {
    if (!joined_ || (open_request_ != 0 && now - asked_at_ < options_.retry)) {
      return std::nullopt;
    }
    const std::uint64_t next = tracker_.next();
    Range range{.first = next};
    if (!held_.empty() && held_.begin()->first > next) {
      range.last = held_.begin()->first - 1;
    } else if (known_last >= next) {
      range.last = known_last;
    } else {
      open_request_ = 0;
      return std::nullopt;
    }
    open_request_ = request_id;
    asked_at_ = now;
    return range;
  }

  /// The sender has answered request `request_id` as far as it will. What is
  /// still missing is asked for at the next `ask`.
  void done(std::uint64_t request_id) noexcept {
    if (request_id == open_request_) {
      open_request_ = 0;
    }
  }

  /// The sender no longer has the beginning of what request `request_id`
  /// asked for: the stream goes on at `first_available`. Returns how many
  /// messages are lost for good, after applying what was kept and follows. `lost` is called
  /// before that when any are: what is kept does not follow on from what was applied.
  template <class Lost, class Apply>
  std::uint64_t out_of_window(std::uint64_t request_id, std::uint64_t first_available,
                              const Lost& lost, const Apply& apply) {
    if (request_id != open_request_) {
      return 0;
    }
    open_request_ = 0;
    const std::uint64_t next = tracker_.next();
    if (first_available <= next) {
      return 0;
    }
    tracker_.resume_at(first_available);
    held_.erase(held_.begin(), held_.lower_bound(first_available));
    lost();
    release(apply);
    return first_available - next;
  }

 private:
  template <class Apply>
  void release(const Apply& apply) {
    while (!held_.empty() && held_.begin()->first <= tracker_.next()) {
      const auto first = held_.begin();
      if (tracker_.observe(first->first).kind == SequenceTracker::Kind::in_order) {
        apply(first->second);
      }
      held_.erase(first);
    }
  }

  Options options_;
  SequenceTracker tracker_;
  std::map<std::uint64_t, Message> held_;
  std::uint64_t open_request_ = 0;
  std::int64_t asked_at_ = 0;
  std::uint64_t repeats_ = 0;
  bool joined_ = false;
};

}  // namespace dse::dds
