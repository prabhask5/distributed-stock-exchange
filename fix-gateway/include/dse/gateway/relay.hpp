#pragma once

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include "dse/dds/sequence.hpp"
#include "dse/wire/relay.hpp"

/// Between two gateways (§ Gateway, "Any gateway serves any account"): the messages of the one to
/// the other in their order, each once, and whether the other is still there.
namespace dse::gateway {

/// A client's request as it is passed on, with what of a new order goes at the end of the message;
/// and the request that such a message has.
struct PassedOn {
  wire::RelayOrder order;
  wire::ReportMore more;
};
[[nodiscard]] PassedOn relayed(const wire::OrderRequestBody& request);
[[nodiscard]] wire::OrderRequestBody request_of(const wire::RelayMessage& message);

class RelayLinks {
 public:
  /// Gives a message to the gateway it is for. False when that cannot be reached.
  using Send = std::function<bool(const wire::RelayMessage&)>;

  RelayLinks(std::uint64_t gateway_id, Send send)
      : gateway_id_(gateway_id), send_(std::move(send)) {}

  /// False when the message has not gone: then the other has missed nothing.
  bool send(std::uint64_t peer, std::uint64_t session, const wire::RelayBody& body,
            std::int64_t now, bool borrow = false, const wire::ReportMore& more = {});

  enum class Heard : std::uint8_t {
    /// The next of what the other gateway sends: to be acted on.
    next,
    /// Not for this gateway, or seen before.
    nothing,
    /// To be acted on, but something before it is lost: no session between the two is what the
    /// other takes it to be.
    after_a_gap,
  };
  Heard hear(const wire::RelayMessage& message, std::int64_t now);

  /// Says that this gateway is there to those of `peers` that have not heard from it for a
  /// second, and returns those of them that have been silent for too long to be there.
  std::vector<std::uint64_t> tick(const std::vector<std::uint64_t>& peers, std::int64_t now);

  /// How long a gateway may say nothing before it counts as gone.
  static constexpr std::int64_t kSilence = 4'000'000'000;
  static constexpr std::int64_t kAliveEvery = 1'000'000'000;

 private:
  struct Link {
    std::uint64_t sent = 0;
    std::int64_t sent_at = 0;
    std::int64_t heard_at = 0;
    bool heard = false;
    /// There is a session between the two: it is listened for.
    bool in_use = false;
    dds::SequenceTracker expected;
  };

  std::uint64_t gateway_id_;
  Send send_;
  std::unordered_map<std::uint64_t, Link> links_;
};

}  // namespace dse::gateway
