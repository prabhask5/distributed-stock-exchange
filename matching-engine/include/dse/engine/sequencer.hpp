#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dse/engine/idle.hpp"
#include "dse/engine/journal.hpp"
#include "dse/engine/ring.hpp"
#include "dse/engine/types.hpp"

namespace dse::engine {

/// An input on its way to the sequencer, or stamped and on its way to its market's thread.
struct Routed {
  Input input;
  std::uint16_t market_id = 0;
  std::array<std::uint8_t, 6> reserved{};
};
static_assert(sizeof(Routed) == 112);

/// The timers that have been asked for and have not fired, soonest first;
/// those due at the same time in the order they were asked for. A fixed
/// number of them, allocated once.
class TimerQueue {
 public:
  explicit TimerQueue(std::size_t capacity) { heap_.reserve(capacity); }

  [[nodiscard]] bool empty() const noexcept { return heap_.empty(); }
  [[nodiscard]] bool full() const noexcept { return heap_.size() == heap_.capacity(); }
  [[nodiscard]] std::size_t size() const noexcept { return heap_.size(); }

  /// False when the queue is full.
  [[nodiscard]] bool add(const TimerRequest& request) noexcept {
    if (full()) {
      return false;
    }
    heap_.push_back({request, ++asked_});
    std::ranges::push_heap(heap_, later);
    return true;
  }

  /// When the soonest timer is due; the end of time when none waits.
  [[nodiscard]] std::int64_t next_due() const noexcept {
    return heap_.empty() ? std::numeric_limits<std::int64_t>::max() : heap_.front().request.due;
  }

  /// The soonest timer if it is due at `now`; it is taken out of the queue.
  [[nodiscard]] bool pop_due(std::int64_t now, TimerRequest& request) noexcept {
    if (heap_.empty() || heap_.front().request.due > now) {
      return false;
    }
    std::ranges::pop_heap(heap_, later);
    request = heap_.back().request;
    heap_.pop_back();
    return true;
  }

  /// Forgets a timer that a replayed journal shows has fired. False if it is not here.
  bool remove(std::uint16_t market_id, std::uint64_t timer_id) noexcept {
    const auto found = std::ranges::find_if(heap_, [&](const Entry& entry) {
      return entry.request.market_id == market_id && entry.request.timer_id == timer_id;
    });
    if (found == heap_.end()) {
      return false;
    }
    heap_.erase(found);
    std::ranges::make_heap(heap_, later);
    return true;
  }

  /// The waiting timers, soonest first: what a snapshot keeps.
  [[nodiscard]] std::vector<TimerRequest> waiting() const {
    std::vector<Entry> sorted = heap_;
    std::ranges::sort(sorted, [](const Entry& a, const Entry& b) { return later(b, a); });
    std::vector<TimerRequest> requests;
    requests.reserve(sorted.size());
    for (const Entry& entry : sorted) {
      requests.push_back(entry.request);
    }
    return requests;
  }

 private:
  struct Entry {
    TimerRequest request;
    std::uint64_t asked = 0;
  };

  /// Whether `a` fires after `b`.
  [[nodiscard]] static bool later(const Entry& a, const Entry& b) noexcept {
    return std::pair(a.request.due, a.asked) > std::pair(b.request.due, b.asked);
  }

  std::vector<Entry> heap_;
  std::uint64_t asked_ = 0;
};

/// Where a market's stamped inputs go, and where its numbering stands.
struct MarketRoute {
  std::uint16_t market_id = 0;
  /// The `input_seq` its next input gets: 1 for a new market, more after recovery.
  std::uint64_t next_input_seq = 1;
  SpscRing<Routed>* to_engine = nullptr;
  /// Woken when something is put on `to_engine`; may be null.
  Idler* engine = nullptr;
};

/// The sequencer (§ Matching engine): the one place that reads the clock and the one
/// writer of the journal. Each turn it takes the inputs that have arrived and
/// the timers that have come due, stamps each with its market's next
/// `input_seq` and the session time, appends it to the journal, commits, and
/// only then hands it to the thread of its market: an input reaches matching
/// when it is durable, so no report can leave for an input that is not.
///
/// The commit is a group commit: a batch is everything that had arrived when
/// the sequencer looked, up to `Journal::kMaxBatch` records. A lone input is
/// committed at once; under load the next batch fills while the previous one
/// is being written, so the number of commits follows the disk, not the load.
///
/// `Clock` is callable and returns the session time in nanoseconds. One
/// thread runs a sequencer.
template <class Clock>
class Sequencer {
 public:
  Sequencer(Journal& journal, std::vector<MarketRoute> routes,
            std::vector<SpscRing<Routed>*> inputs,
            std::vector<SpscRing<TimerRequest>*> timer_requests, TimerQueue& timers, Clock clock)
      : journal_(&journal),
        routes_(std::move(routes)),
        inputs_(std::move(inputs)),
        timer_requests_(std::move(timer_requests)),
        timers_(&timers),
        clock_(std::move(clock)) {
    outbox_.resize(Journal::kMaxBatch);
  }

  /// One turn. Returns how many records it took in or handed on; 0 means
  /// there was nothing to do. After a journal error it does nothing more.
  std::size_t poll() {
    if (!error_.empty()) {
      return 0;
    }
    std::size_t work = forward();
    const std::size_t before = stamped_;
    if (stamped_ < outbox_.size()) {
      const std::int64_t now = clock_();
      absorb_timer_requests();
      fire_timers(now);
      take_inputs(now);
      work += stamped_ - before;
      if (stamped_ > committed_) {
        if (auto committed = journal_->commit(); !committed) {
          error_ = std::move(committed).error();
          return work;
        }
        committed_ = stamped_;
        ++commits_;
        work += forward();
      }
    }
    return work;
  }

  /// Moves every timer request that has arrived into the queue of waiting
  /// timers. A turn does this by itself; a snapshot needs it done first, so
  /// that the queue it saves holds every timer the markets have asked for.
  void absorb_timer_requests() noexcept { take_timer_requests(); }

  /// Why the sequencer stopped; empty while it runs.
  [[nodiscard]] const std::string& error() const noexcept { return error_; }
  /// Inputs for markets this engine does not own; they are dropped.
  [[nodiscard]] std::uint64_t misrouted() const noexcept { return misrouted_; }
  [[nodiscard]] std::uint64_t commits() const noexcept { return commits_; }
  /// A market's next `input_seq`, or 0 for a market this sequencer does not have.
  [[nodiscard]] std::uint64_t next_input_seq(std::uint16_t market_id) const noexcept {
    for (const MarketRoute& route : routes_) {
      if (route.market_id == market_id) {
        return route.next_input_seq;
      }
    }
    return 0;
  }
  /// True when everything stamped has been committed and handed on.
  [[nodiscard]] bool settled() const noexcept { return stamped_ == 0; }

 private:
  [[nodiscard]] MarketRoute* route_of(std::uint16_t market_id) noexcept {
    for (MarketRoute& route : routes_) {
      if (route.market_id == market_id) {
        return &route;
      }
    }
    return nullptr;
  }

  void stamp(MarketRoute& route, Input& input, std::int64_t now) noexcept {
    input.input_seq = route.next_input_seq++;
    input.timestamp = now;
    journal_->append(route.market_id, input);
    outbox_[stamped_++] = Routed{.input = input, .market_id = route.market_id};
  }

  /// A request is taken only while the queue has room for it, so that none
  /// is lost: the rest wait in their ring.
  void take_timer_requests() noexcept {
    TimerRequest request;
    for (SpscRing<TimerRequest>* const ring : timer_requests_) {
      while (!timers_->full() && ring->try_pop(request)) {
        static_cast<void>(timers_->add(request));
      }
    }
  }

  void fire_timers(std::int64_t now) noexcept {
    TimerRequest due;
    while (stamped_ < outbox_.size() && timers_->pop_due(now, due)) {
      MarketRoute* const route = route_of(due.market_id);
      if (route == nullptr) {
        ++misrouted_;
        continue;
      }
      Input input;
      input.kind = InputKind::timer;
      input.client_order_id = due.timer_id;
      stamp(*route, input, now);
    }
  }

  /// From each source in turn, so that a busy gateway does not starve another.
  void take_inputs(std::int64_t now) noexcept {
    bool any = true;
    while (any && stamped_ < outbox_.size()) {
      any = false;
      for (std::size_t i = 0; i < inputs_.size() && stamped_ < outbox_.size(); ++i) {
        Routed arrived;
        if (!inputs_[i]->try_pop(arrived)) {
          continue;
        }
        any = true;
        MarketRoute* const route = route_of(arrived.market_id);
        if (route == nullptr) {
          ++misrouted_;
          continue;
        }
        stamp(*route, arrived.input, now);
      }
    }
  }

  /// Hands committed records to their markets, in order, as far as the rings have room.
  std::size_t forward() noexcept {
    std::size_t moved = 0;
    while (forwarded_ < committed_) {
      const Routed& record = outbox_[forwarded_];
      MarketRoute* const route = route_of(record.market_id);
      if (!route->to_engine->try_push(record)) {
        break;
      }
      if (route->engine != nullptr) {
        route->engine->notify();
      }
      ++forwarded_;
      ++moved;
    }
    if (forwarded_ == stamped_) {
      forwarded_ = committed_ = stamped_ = 0;
    }
    return moved;
  }

  Journal* journal_;
  std::vector<MarketRoute> routes_;
  std::vector<SpscRing<Routed>*> inputs_;
  /// One from each matching thread.
  std::vector<SpscRing<TimerRequest>*> timer_requests_;
  TimerQueue* timers_;
  Clock clock_;
  /// The records of the batches not yet handed on: [0, forwarded_) are with
  /// their markets, [forwarded_, committed_) are durable, [committed_, stamped_)
  /// are in the journal's open batch.
  std::vector<Routed> outbox_;
  std::size_t forwarded_ = 0;
  std::size_t committed_ = 0;
  std::size_t stamped_ = 0;
  std::uint64_t misrouted_ = 0;
  std::uint64_t commits_ = 0;
  std::string error_;
};

}  // namespace dse::engine
