#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "dse/common/health.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/topics.hpp"

namespace dse::dds {

/// What a node says of itself besides who it is.
struct NodeCounts {
  std::uint64_t messages = 0;
  std::uint32_t fix_sessions = 0;
  std::uint32_t web_connections = 0;
  bool leads = false;
  std::uint64_t hears = 0;
  std::vector<wire::AnswerTimes> answers;
};

/// A gateway's or a data service's place on `dse.node.v1` (§ Messaging): it says
/// who it is, how it is and how much it has done, once a second, so that
/// the topology can be shown (§ Web API, `GET /api/v1/topology`). An engine
/// says the like of itself on `dse.engine.v1`.
class NodeAnnouncer {
 public:
  /// `node_id` is the instance's own where others know it by one (a gateway's, which its orders
  /// and its leases carry); 0 for one made here, different at every start.
  [[nodiscard]] static std::expected<NodeAnnouncer, std::string> create(Participant& participant,
                                                                        wire::NodeKind kind,
                                                                        std::string node_name,
                                                                        std::uint64_t node_id = 0);

  /// Says it again when a second has passed since the last time. `now` is of
  /// any clock that goes forward, in nanoseconds.
  void tick(std::int64_t now, HealthState::Phase health, const NodeCounts& counts);

  /// Whether `tick` would say it now, had nothing changed: what takes work to count is counted
  /// then.
  [[nodiscard]] bool due(std::int64_t now) const noexcept {
    return !said_ || now - said_at_ >= kEvery;
  }

  [[nodiscard]] std::uint64_t node_id() const noexcept { return status_.node_id(); }

 private:
  static constexpr std::int64_t kEvery = 1'000'000'000;

  NodeAnnouncer(Writer<wire::NodeStatus> writer, wire::NodeStatus status)
      : writer_(writer), status_(std::move(status)) {}

  Writer<wire::NodeStatus> writer_;
  wire::NodeStatus status_;
  std::int64_t said_at_ = 0;
  bool said_ = false;
};

}  // namespace dse::dds
