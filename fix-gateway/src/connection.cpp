#include "dse/gateway/connection.hpp"

#include <format>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dse/dds/topics.hpp"

namespace dse::gateway {

namespace {

/// One market's traffic: orders to its engine, and its reports and market data back.
struct MarketLink {
  std::uint16_t market_id = 0;
  dds::Writer<wire::OrderRequest> orders;
  dds::Reader<wire::ExecutionReport> reports;
  dds::Reader<wire::MarketDataUpdate> market_data;
};

}  // namespace

struct Connection::State final : Ports {
  State(dds::Participant& joined, const ConnectionOptions& given)
      : participant(&joined), options(given), sessions(given.sessions, *this) {}

  bool to_engine(const wire::OrderRequest& request) override {
    for (MarketLink& link : links) {
      if (link.market_id == request.market_id()) {
        if (link.orders.write(request)) {
          return true;
        }
        break;
      }
    }
    ++refused;
    return false;
  }

  void to_data_service(const wire::ServiceRequest& request) override {
    // One that is not written is asked again when no answer comes.
    [[maybe_unused]] const bool written = requests.write(request);
  }

  [[nodiscard]] std::optional<SymbolInfo> symbol(SymbolKey key) const override {
    const auto found = known.find(key);
    return found != known.end() ? std::optional(found->second) : std::nullopt;
  }

  /// A market the reference data tells of for the first time: its engine is written to and read.
  void meet(std::uint16_t market_id) {
    for (const MarketLink& link : links) {
      if (link.market_id == market_id) {
        return;
      }
    }
    const std::vector<std::string> partition{dds::market_partition(market_id)};
    const dds::ContentFilter mine = dds::gateway_filter(options.sessions.gateway_id);
    auto orders = participant->writer(dds::kOrders, partition.front());
    auto reports = participant->reader(dds::kExecutionReports, partition, &mine);
    auto market_data = participant->reader(dds::kMarketData, partition);
    if (!orders || !reports || !market_data) {
      ++refused;
      return;
    }
    links.push_back({.market_id = market_id,
                     .orders = *orders,
                     .reports = std::move(*reports),
                     .market_data = std::move(*market_data)});
  }

  dds::Participant* participant;
  ConnectionOptions options;
  Sessions sessions;
  dds::Reader<wire::ReferenceRecord> reference;
  dds::Writer<wire::ServiceRequest> requests;
  dds::Reader<wire::ServiceReply> replies;
  dds::Reader<wire::AccountEvent> events;
  std::vector<MarketLink> links;
  std::unordered_map<SymbolKey, SymbolInfo> known;
  std::uint64_t refused = 0;
  /// The questions that are not the sessions': their ids have the top bit, the sessions' do not.
  std::uint64_t asked = 0;
  Replies* others = nullptr;
};

namespace {
constexpr std::uint64_t kOthers = std::uint64_t{1} << 63;
}  // namespace

Connection::Connection(std::unique_ptr<State> state) : state_(std::move(state)) {}
Connection::~Connection() = default;

std::expected<std::unique_ptr<Connection>, std::string> Connection::create(
    dds::Participant& participant, const ConnectionOptions& options) {
  if (options.sessions.gateway_id == 0) {
    return std::unexpected("a gateway has an id that is not 0");
  }
  auto state = std::make_unique<State>(participant, options);
  const std::vector<std::string> shard{dds::shard_partition(options.shard)};
  auto reference = participant.reader(dds::kReference);
  auto requests = participant.writer(dds::kRpcRequests, shard.front());
  auto replies = participant.reader(dds::kRpcReplies, shard);
  auto events = participant.reader(dds::kAccountEvents, shard);
  for (const std::string* error :
       {reference ? nullptr : &reference.error(), requests ? nullptr : &requests.error(),
        replies ? nullptr : &replies.error(), events ? nullptr : &events.error()}) {
    if (error != nullptr) {
      return std::unexpected(*error);
    }
  }
  state->reference = std::move(*reference);
  state->requests = *requests;
  state->replies = std::move(*replies);
  state->events = std::move(*events);
  return std::unique_ptr<Connection>(new Connection(std::move(state)));
}

std::size_t Connection::poll(std::int64_t now) {
  State& state = *state_;
  std::size_t taken = state.reference.take([&](const wire::ReferenceRecord& record) {
    if (record.kind() == wire::ReferenceKind::MARKET_RECORD) {
      state.meet(record.body().market().market_id());
      return;
    }
    const wire::Instrument& instrument = record.body().instrument();
    state.meet(instrument.market_id());
    // The band is kept: reference data comes again when it changes.
    state.known[symbol_key(instrument.symbol().c_str())].market_id = instrument.market_id();
  });
  for (MarketLink& link : state.links) {
    taken += link.market_data.take([&](const wire::MarketDataUpdate& update) {
      if (update.body()._d() != wire::MarketDataKind::STATISTICS) {
        return;
      }
      const auto found = state.known.find(symbol_key(update.symbol().c_str()));
      if (found != state.known.end()) {
        found->second.far_band = update.body().statistics().upper_band();
      }
    });
    taken += link.reports.take(
        [&](const wire::ExecutionReport& report) { state.sessions.on_report(report); });
  }
  taken += state.replies.take([&](const wire::ServiceReply& reply) {
    if ((reply.correlation_id() & kOthers) == 0) {
      state.sessions.on_reply(reply, now);
    } else if (state.others != nullptr &&
               reply.requester_id() == state.options.sessions.gateway_id) {
      state.others->on_reply(reply, now);
    }
  });
  taken += state.events.take(
      [&](const wire::AccountEvent& event) { state.sessions.on_event(event, now); });
  state.sessions.tick(now);
  return taken;
}

std::uint64_t Connection::ask(wire::ServiceRequest request) {
  State& state = *state_;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.requester_id(state.options.sessions.gateway_id);
  request.correlation_id(kOthers | ++state.asked);
  state.to_data_service(request);
  return request.correlation_id();
}

void Connection::answers_to(Replies* replies) noexcept { state_->others = replies; }

Sessions& Connection::sessions() noexcept { return state_->sessions; }
std::size_t Connection::markets() const noexcept { return state_->links.size(); }
std::size_t Connection::symbols() const noexcept { return state_->known.size(); }
std::uint64_t Connection::refused_orders() const noexcept { return state_->refused; }

}  // namespace dse::gateway
