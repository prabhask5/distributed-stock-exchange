#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <utility>

#include "dse/gateway/sessions.hpp"

/// Who owes too much has positions closed for it (§ Gateway, "Borrowing"): a session of the
/// account like any other cancels its open orders and then sells what it has, or buys back what it
/// owes, the largest first and no more than it takes. Its orders go the way of everybody's.
namespace dse::gateway {

struct MarginDeskOptions {
  /// Between one order and the next, so that the one before has been answered.
  std::int64_t between_orders = 1'000'000'000;
  /// An account that still owes too much after this long is let go of: trading may be paused. The
  /// data service says so again for as long as it does.
  std::int64_t patience = 60'000'000'000;
  /// The most of one order, in price × quantity: a large position goes in pieces.
  Money piece = 2'000'000 * std::int64_t{10'000};
};

/// Single-threaded.
class MarginDesk {
 public:
  using Told = std::function<void(std::uint64_t account_id, SymbolKey symbol, bool sold)>;
  /// `told` is called when the first position of an account is being closed.
  MarginDesk(Sessions& sessions, const Marks& marks, Told told, MarginDeskOptions options = {})
      : sessions_(&sessions), marks_(&marks), told_(std::move(told)), options_(options) {}
  MarginDesk(const MarginDesk&) = delete;
  MarginDesk& operator=(const MarginDesk&) = delete;
  MarginDesk(MarginDesk&&) = delete;
  MarginDesk& operator=(MarginDesk&&) = delete;
  ~MarginDesk();

  /// An account owes too much; one that is being seen to is not begun with again.
  void call(std::uint64_t account_id, std::int64_t now);
  void tick(std::int64_t now);
  [[nodiscard]] std::size_t open() const noexcept { return jobs_.size(); }

 private:
  struct Job final : SessionSink {
    void ready() override { is_ready = true; }
    void report(const wire::ExecutionReport& /*report*/) override {}
    void ended(EndReason /*reason*/) override { over = true; }
    SessionId session = 0;
    bool is_ready = false;
    bool over = false;
    bool cancelled = false;
    bool said = false;
    std::int64_t began = 0;
    std::int64_t next_at = 0;
  };
  /// The next order; true when the account needs none.
  bool close_some(std::uint64_t account_id, Job& job, std::int64_t now);

  Sessions* sessions_;
  const Marks* marks_;
  Told told_;
  MarginDeskOptions options_;
  std::map<std::uint64_t, std::unique_ptr<Job>> jobs_;
  std::uint64_t last_id_ = 0;
  std::int64_t now_ = 0;
};

}  // namespace dse::gateway
