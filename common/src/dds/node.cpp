#include "dse/dds/node.hpp"

#include <algorithm>
#include <random>
#include <utility>

namespace dse::dds {

std::expected<NodeAnnouncer, std::string> NodeAnnouncer::create(Participant& participant,
                                                                wire::NodeKind kind,
                                                                std::string node_name,
                                                                std::uint64_t node_id) {
  auto writer = participant.writer(kNodeStatus);
  if (!writer) {
    return std::unexpected(std::move(writer.error()));
  }
  // Different at every start: a node that came back is another one to whoever counts rates.
  std::random_device device;
  std::uint64_t id = node_id;
  while (id == 0) {
    id = (std::uint64_t{device()} << 32U) | device();
  }
  constexpr std::size_t kLongestName = 63;
  node_name.resize(std::min(node_name.size(), kLongestName));
  wire::NodeStatus status;
  status.node_id(id);
  status.protocol_version(wire::PROTOCOL_VERSION);
  status.kind(kind);
  status.node_name(node_name);
  return NodeAnnouncer(*writer, std::move(status));
}

void NodeAnnouncer::tick(std::int64_t now, HealthState::Phase health, const NodeCounts& counts) {
  const bool news = status_.leads() != counts.leads || status_.hears() != counts.hears;
  const bool counted = due(now);
  if (!counted && !news) {
    return;
  }
  said_ = true;
  said_at_ = now;
  status_.health(health == HealthState::Phase::ready      ? wire::NodeHealth::NODE_READY
                 : health == HealthState::Phase::degraded ? wire::NodeHealth::NODE_DEGRADED
                                                          : wire::NodeHealth::NODE_STARTING);
  status_.messages(counts.messages);
  status_.fix_sessions(counts.fix_sessions);
  status_.web_connections(counts.web_connections);
  status_.leads(counts.leads);
  status_.hears(counts.hears);
  // Between two times it is due nobody counted them: what was said stands.
  if (counted) {
    status_.answers(counts.answers);
  }
  [[maybe_unused]] const bool written = writer_.write(status_);
}

}  // namespace dse::dds
