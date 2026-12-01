#include "dse/data/rpc.hpp"

#include <vector>

#include "dse/dds/topics.hpp"

namespace dse::data {

namespace {

/// One page of a market's symbols with the prices an engine starts from:
/// what the market data last said, and until the symbol has any, its
/// reference price as previous close and no last trade.
wire::RpcStatus last_prices(Store& store, const wire::LastPricesRequest& request,
                            wire::LastPricesPage& page) {
  return store.read([&](Database& database) {
    auto market = database.prepare("SELECT 1 FROM markets WHERE market_id = ?");
    auto rows = database.prepare(
        "SELECT i.symbol, COALESCE(p.last, 0), COALESCE(p.previous_close, i.reference_price)"
        " FROM instruments i LEFT JOIN last_prices p ON p.symbol = i.symbol"
        " WHERE i.market_id = ? AND i.symbol > ? ORDER BY i.symbol LIMIT ?");
    if (!market || !rows) {
      return wire::RpcStatus::RPC_BUSY;
    }
    market->bind(1, std::int64_t{request.market_id()});
    const auto known = market->step();
    if (!known) {
      return wire::RpcStatus::RPC_BUSY;
    }
    if (!*known) {
      return wire::RpcStatus::RPC_NOT_FOUND;
    }
    // One row more than a page holds says whether another page follows.
    rows->bind(1, std::int64_t{request.market_id()})
        .bind(2, std::string_view(request.after_symbol().c_str()))
        .bind(3, std::int64_t{wire::RPC_PAGE_ROWS} + 1);
    page.last_page(true);
    while (true) {
      const auto more = rows->step();
      if (!more) {
        return wire::RpcStatus::RPC_BUSY;
      }
      if (!*more) {
        return wire::RpcStatus::RPC_OK;
      }
      if (page.prices().size() == wire::RPC_PAGE_ROWS) {
        page.last_page(false);
        return wire::RpcStatus::RPC_OK;
      }
      wire::LastPrice price;
      price.symbol(rows->text(0));
      price.last(rows->integer(1));
      price.previous_close(rows->integer(2));
      page.prices().push_back(price);
    }
  });
}

/// A body of `kind` with nothing in it: what a reply that is not `RPC_OK` carries.
void empty_body(wire::RpcKind kind, wire::RpcReplyBody& body) {
  switch (kind) {
    case wire::RpcKind::LAST_PRICES:
      body.last_prices(wire::LastPricesPage{});
      break;
    case wire::RpcKind::HISTORY:
      body.history(wire::HistoryPage{});
      break;
    case wire::RpcKind::ORDER_STATUS:
      body.order_status(wire::OrderStatusPage{});
      break;
    case wire::RpcKind::ACCOUNT_LOAD:
      body.account(wire::AccountPage{});
      break;
    case wire::RpcKind::LEASE:
      body.lease(wire::LeaseReply{});
      break;
    case wire::RpcKind::CREDENTIAL_CHECK:
      body.credential_check(wire::CredentialCheckReply{});
      break;
  }
}

}  // namespace

wire::ServiceReply answer(Store& store, const wire::ServiceRequest& request) {
  wire::ServiceReply reply;
  reply.protocol_version(wire::PROTOCOL_VERSION);
  reply.requester_id(request.requester_id());
  reply.correlation_id(request.correlation_id());
  const wire::RpcKind kind = request.body()._d();
  empty_body(kind, reply.body());
  if (request.protocol_version() != wire::PROTOCOL_VERSION) {
    reply.status(wire::RpcStatus::RPC_VERSION_MISMATCH);
    return reply;
  }
  switch (kind) {
    case wire::RpcKind::LAST_PRICES: {
      wire::LastPricesPage page;
      reply.status(last_prices(store, request.body().last_prices(), page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().last_prices(page);
      }
      break;
    }
    case wire::RpcKind::HISTORY:
    case wire::RpcKind::ORDER_STATUS:
    case wire::RpcKind::ACCOUNT_LOAD:
    case wire::RpcKind::LEASE:
    case wire::RpcKind::CREDENTIAL_CHECK:
      reply.status(wire::RpcStatus::RPC_INVALID);
      break;
  }
  return reply;
}

struct RpcServer::State {
  Store* store = nullptr;
  dds::Reader<wire::ServiceRequest> requests;
  dds::Writer<wire::ServiceReply> replies;
  std::uint64_t refused = 0;
};

RpcServer::RpcServer(std::unique_ptr<State> state) : state_(std::move(state)) {}
RpcServer::~RpcServer() = default;

std::expected<std::unique_ptr<RpcServer>, std::string> RpcServer::create(
    dds::Participant& participant, Store& store, std::uint32_t shard) {
  const std::vector<std::string> partition{dds::shard_partition(shard)};
  auto requests = participant.reader(dds::kRpcRequests, partition);
  if (!requests) {
    return std::unexpected(std::move(requests.error()));
  }
  auto replies = participant.writer(dds::kRpcReplies, partition.front());
  if (!replies) {
    return std::unexpected(std::move(replies.error()));
  }
  auto state = std::make_unique<State>();
  state->store = &store;
  state->requests = std::move(*requests);
  state->replies = *replies;
  return std::unique_ptr<RpcServer>(new RpcServer(std::move(state)));
}

std::size_t RpcServer::poll() {
  return state_->requests.take([this](const wire::ServiceRequest& request) {
    state_->refused += state_->replies.write(answer(*state_->store, request)) ? 0 : 1;
  });
}

bool RpcServer::wait(std::chrono::milliseconds timeout) { return state_->requests.wait(timeout); }

std::int32_t RpcServer::askers() const { return state_->requests.matched(); }
std::int32_t RpcServer::listeners() const { return state_->replies.matched(); }
std::uint64_t RpcServer::refused_replies() const noexcept { return state_->refused; }

}  // namespace dse::data
