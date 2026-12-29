#include "dse/gateway/relay.hpp"

#include <algorithm>

#include "dse/wire/common.hpp"

namespace dse::gateway {

bool RelayLinks::send(std::uint64_t peer, std::uint64_t session, const wire::RelayBody& body,
                      std::int64_t now, bool borrow) {
  Link& link = links_[peer];
  wire::RelayMessage message;
  message.protocol_version(wire::PROTOCOL_VERSION);
  message.from_gateway(gateway_id_);
  message.to_gateway(peer);
  message.relay_seq(link.sent + 1);
  message.session(session);
  message.body(body);
  message.borrow(borrow);
  if (!send_(message)) {
    return false;
  }
  ++link.sent;
  link.sent_at = now;
  return true;
}

RelayLinks::Heard RelayLinks::hear(const wire::RelayMessage& message, std::int64_t now) {
  if (message.to_gateway() != gateway_id_ || message.protocol_version() != wire::PROTOCOL_VERSION) {
    return Heard::nothing;
  }
  Link& link = links_[message.from_gateway()];
  if (!link.heard) {
    // Its first: what it sent before this gateway could hear it is asked again by whoever needs it.
    link.heard = true;
    link.expected.resume_at(message.relay_seq());
  }
  const auto seen = link.expected.observe(message.relay_seq());
  if (seen.kind == dds::SequenceTracker::Kind::duplicate) {
    return Heard::nothing;
  }
  link.heard_at = now;
  if (seen.kind == dds::SequenceTracker::Kind::gap) {
    link.expected.resume_at(message.relay_seq() + 1);
    return Heard::after_a_gap;
  }
  return Heard::next;
}

std::vector<std::uint64_t> RelayLinks::tick(const std::vector<std::uint64_t>& peers,
                                            std::int64_t now) {
  std::vector<std::uint64_t> gone;
  for (auto& [peer, link] : links_) {
    link.in_use = link.in_use && std::ranges::contains(peers, peer);
  }
  for (const std::uint64_t peer : peers) {
    Link& link = links_[peer];
    if (!link.in_use) {
      link.in_use = true;
      link.heard_at = now;  // it has its time from when there is something between the two
    }
    if (now - link.heard_at >= kSilence) {
      link.in_use = false;
      gone.push_back(peer);
      continue;
    }
    if (now - link.sent_at >= kAliveEvery) {
      wire::RelayBody alive;
      alive.nothing(true);
      alive._d(wire::RelayKind::RELAY_ALIVE);
      [[maybe_unused]] const bool sent = send(peer, 0, alive, now);
    }
  }
  return gone;
}

}  // namespace dse::gateway
