#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "dse/gateway/api/web.hpp"
#include "dse/gateway/sessions.hpp"

namespace dse::gateway::api {

/// `OrderSweep` by the gateway's own sessions: the account is taken as any
/// session takes it (its lease, and with it the account's orders from
/// whichever gateway had them), every order is cancelled with one mass
/// cancel, and the session is closed again. Single-threaded like the rest
/// of the core; `tick` moves it on.
class SessionSweep final : public OrderSweep {
 public:
  /// A sweep that the engines have not answered after `patience` has failed.
  explicit SessionSweep(Sessions& sessions, std::int64_t patience = 5'000'000'000);
  SessionSweep(const SessionSweep&) = delete;
  SessionSweep& operator=(const SessionSweep&) = delete;
  SessionSweep(SessionSweep&&) = delete;
  SessionSweep& operator=(SessionSweep&&) = delete;
  ~SessionSweep() override;

  void cancel_all(std::uint64_t account_id, std::function<void(bool)> done) override;
  /// The time, in Unix nanoseconds, every turn: sweeps whose account is
  /// ready are sent, those that were answered or have waited too long end.
  void tick(std::int64_t now);

  /// Sweeps that have not ended.
  [[nodiscard]] std::size_t waiting() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway::api
