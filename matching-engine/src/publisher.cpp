#include "dse/engine/publisher.hpp"

#include <format>

#include "dse/dds/topics.hpp"
#include "dse/engine/wire.hpp"
#include "dse/wire/retransmit.hpp"

namespace dse::engine {

namespace {

struct MarketOut {
  MarketOut(std::uint16_t market_id, std::size_t window) : outbox(market_id, window) {}

  Outbox outbox;
  dds::Writer<wire::ExecutionReport> reports;
  dds::Writer<wire::MarketDataUpdate> market_data;
  dds::Writer<wire::RetransmitReply> replies;
  dds::Reader<wire::RetransmitRequest> requests;
};

}  // namespace

struct Publisher::State {
  std::vector<std::unique_ptr<MarketOut>> markets;
  std::vector<SpscRing<OutputRecord>*> outputs;
  // Reused for every write, so that publishing allocates nothing.
  wire::ExecutionReport report;
  wire::MarketDataUpdate update;
  wire::RetransmitReply reply;
  std::uint64_t refused_writes = 0;
  std::uint64_t ignored_requests = 0;

  [[nodiscard]] MarketOut* market(std::uint16_t market_id) noexcept {
    for (const auto& candidate : markets) {
      if (candidate->outbox.market_id() == market_id) {
        return candidate.get();
      }
    }
    return nullptr;
  }

  void publish(MarketOut& out, const Numbered& numbered) {
    bool written = false;
    if (numbered.stream() == Stream::execution_reports) {
      to_wire(numbered, report);
      written = out.reports.write(report);
    } else {
      to_wire(numbered, update);
      written = out.market_data.write(update);
    }
    refused_writes += written ? 0 : 1;
  }

  void answer(MarketOut& out, const wire::RetransmitRequest& request) {
    if (request.protocol_version() != wire::PROTOCOL_VERSION ||
        request.market_id() != out.outbox.market_id()) {
      ++ignored_requests;
      return;
    }
    reply.protocol_version(wire::PROTOCOL_VERSION);
    reply.market_id(request.market_id());
    reply.requester_id(request.requester_id());
    reply.request_id(request.request_id());
    const Stream stream = request.stream() == wire::StreamKind::MARKET_DATA
                              ? Stream::market_data
                              : Stream::execution_reports;
    const Outbox::Range range =
        out.outbox.range(stream, request.gateway_id(), request.first_seq(), request.last_seq(),
                         kMaxRetransmitted, [&](const Numbered& numbered) {
                           if (stream == Stream::execution_reports) {
                             to_wire(numbered, report);
                             reply.body().report(report);
                           } else {
                             to_wire(numbered, update);
                             reply.body().update(update);
                           }
                           refused_writes += out.replies.write(reply) ? 0 : 1;
                         });
    if (range.first_available != 0) {
      reply.body().first_available_seq(range.first_available);
    } else {
      reply.body().last_seq(range.last_sent);
    }
    refused_writes += out.replies.write(reply) ? 0 : 1;
  }
};

Publisher::Publisher(std::unique_ptr<State> state) : state_(std::move(state)) {}
Publisher::~Publisher() = default;

std::expected<std::unique_ptr<Publisher>, std::string> Publisher::create(
    dds::Participant& participant, std::span<const Market> markets,
    std::vector<SpscRing<OutputRecord>*> outputs) {
  auto state = std::make_unique<State>();
  state->outputs = std::move(outputs);
  for (const Market& market : markets) {
    auto out = std::make_unique<MarketOut>(market.market_id, market.retransmit_window);
    const std::vector<std::string> partition{dds::market_partition(market.market_id)};
    auto reports = participant.writer(dds::kExecutionReports, partition.front());
    auto market_data = participant.writer(dds::kMarketData, partition.front());
    auto replies = participant.writer(dds::kRetransmitReplies, partition.front());
    auto requests = participant.reader(dds::kRetransmitRequests, partition);
    for (const std::string* error :
         {reports ? nullptr : &reports.error(), market_data ? nullptr : &market_data.error(),
          replies ? nullptr : &replies.error(), requests ? nullptr : &requests.error()}) {
      if (error != nullptr) {
        return std::unexpected(std::format("market {}: {}", market.market_id, *error));
      }
    }
    out->reports = *reports;
    out->market_data = *market_data;
    out->replies = *replies;
    out->requests = std::move(*requests);
    state->markets.push_back(std::move(out));
  }
  return std::unique_ptr<Publisher>(new Publisher(std::move(state)));
}

std::size_t Publisher::poll() {
  std::size_t work = 0;
  OutputRecord output;
  for (SpscRing<OutputRecord>* const ring : state_->outputs) {
    while (ring->try_pop(output)) {
      ++work;
      if (MarketOut* const out = state_->market(output.market_id)) {
        state_->publish(*out, out->outbox.add(output));
      }
    }
  }
  for (const auto& out : state_->markets) {
    work += out->requests.take(
        [&](const wire::RetransmitRequest& request) { state_->answer(*out, request); });
  }
  return work;
}

Outbox* Publisher::outbox(std::uint16_t market_id) noexcept {
  MarketOut* const out = state_->market(market_id);
  return out != nullptr ? &out->outbox : nullptr;
}

void Publisher::replayed(const OutputRecord& output) noexcept {
  if (MarketOut* const out = state_->market(output.market_id)) {
    out->outbox.add(output);
  }
}

Publisher::Readers Publisher::readers(std::uint16_t market_id) const {
  const MarketOut* const out = state_->market(market_id);
  if (out == nullptr) {
    return {};
  }
  return {.reports = out->reports.matched(),
          .market_data = out->market_data.matched(),
          .replies = out->replies.matched()};
}

std::uint64_t Publisher::refused_writes() const noexcept { return state_->refused_writes; }
std::uint64_t Publisher::ignored_requests() const noexcept { return state_->ignored_requests; }

}  // namespace dse::engine
