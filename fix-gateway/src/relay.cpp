#include "dse/gateway/relay.hpp"

#include <algorithm>

#include "dse/wire/common.hpp"

namespace dse::gateway {

namespace {

template <class To, class From>
To copied(const From& from) {
  To to;
  to.account_id(from.account_id());
  to.client_order_id(from.client_order_id());
  to.symbol(from.symbol());
  to.side(from.side());
  to.type(from.type());
  to.time_in_force(from.time_in_force());
  to.price(from.price());
  to.stop_price(from.stop_price());
  to.quantity(from.quantity());
  to.all_or_none(from.all_or_none());
  to.self_trade_prevention(from.self_trade_prevention());
  to.expire_time(from.expire_time());
  return to;
}

/// Everything but a new order is the same inside the relay's message.
template <class To, class From>
To copied_request(const From& from) {
  To to;
  switch (from._d()) {
    case wire::OrderRequestKind::NEW_ORDER:
      break;
    case wire::OrderRequestKind::CANCEL_ORDER:
      to.cancel(from.cancel());
      break;
    case wire::OrderRequestKind::REPLACE_ORDER:
      to.replace(from.replace());
      break;
    case wire::OrderRequestKind::MASS_CANCEL:
      to.mass_cancel(from.mass_cancel());
      break;
    case wire::OrderRequestKind::ADMIN:
      to.admin(from.admin());
      break;
    case wire::OrderRequestKind::TAKE_ORDERS:
      to.take(from.take());
      break;
  }
  return to;
}

}  // namespace

PassedOn relayed(const wire::OrderRequestBody& request) {
  PassedOn on{.order = copied_request<wire::RelayOrder>(request), .more = {}};
  if (request._d() == wire::OrderRequestKind::NEW_ORDER) {
    on.order.new_order(copied<wire::RelayOrderNew>(request.new_order()));
    on.more.display(request.new_order().display());
    on.more.display_quantity(request.new_order().display_quantity());
  }
  return on;
}

wire::OrderRequestBody request_of(const wire::RelayMessage& message) {
  const wire::RelayOrder& order = message.body().order();
  auto request = copied_request<wire::OrderRequestBody>(order);
  if (order._d() == wire::OrderRequestKind::NEW_ORDER) {
    auto placed = copied<wire::OrderNew>(order.new_order());
    placed.display(message.more().display());
    placed.display_quantity(message.more().display_quantity());
    request.new_order(placed);
  }
  return request;
}

bool RelayLinks::send(std::uint64_t peer, std::uint64_t session, const wire::RelayBody& body,
                      std::int64_t now, bool borrow, const wire::ReportMore& more) {
  Link& link = links_[peer];
  wire::RelayMessage message;
  message.protocol_version(wire::PROTOCOL_VERSION);
  message.from_gateway(gateway_id_);
  message.to_gateway(peer);
  message.relay_seq(link.sent + 1);
  message.session(session);
  message.body(body);
  message.borrow(borrow);
  message.more(more);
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
