#include "dse/data/rpc.hpp"

#include <chrono>
#include <vector>

#include "dse/data/accounts.hpp"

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
    case wire::RpcKind::ACCOUNT_CHANGE:
      body.account_change(wire::AccountChangeReply{});
      break;
  }
}

/// One page of an account: who it is, its cash, and its positions by symbol.
/// An account that was merged or closed is nobody's any more.
wire::RpcStatus account_page(Store& store, const wire::AccountLoadRequest& request,
                             wire::AccountPage& page) {
  return store.read([&](Database& database) {
    const auto id = static_cast<std::int64_t>(request.account_id());
    auto account = database.prepare(
        "SELECT a.kind, a.display_name, a.self_trade_prevention, COALESCE(b.cash, 0)"
        " FROM accounts a LEFT JOIN balances b ON b.account_id = a.account_id"
        " WHERE a.account_id = ? AND a.merged_into IS NULL AND a.closed_at IS NULL");
    auto positions = database.prepare(
        "SELECT symbol, quantity FROM positions WHERE account_id = ? AND symbol > ?"
        " ORDER BY symbol LIMIT ?");
    if (!account || !positions) {
      return wire::RpcStatus::RPC_BUSY;
    }
    account->bind(1, id);
    const auto found = account->step();
    if (!found) {
      return wire::RpcStatus::RPC_BUSY;
    }
    if (!*found) {
      return wire::RpcStatus::RPC_NOT_FOUND;
    }
    const std::string kind = account->text(0);
    page.account_id(request.account_id());
    page.kind(kind == "github" ? wire::AccountKind::GITHUB
              : kind == "bot"  ? wire::AccountKind::BOT
                               : wire::AccountKind::GUEST);
    page.display_name(account->text(1));
    page.self_trade_prevention(
        static_cast<wire::SelfTradePrevention>(static_cast<std::uint32_t>(account->integer(2))));
    page.cash(account->integer(3));
    positions->bind(1, id)
        .bind(2, std::string_view(request.after_symbol().c_str()))
        .bind(3, std::int64_t{wire::RPC_PAGE_ROWS} + 1);
    page.last_page(true);
    while (true) {
      const auto more = positions->step();
      if (!more) {
        return wire::RpcStatus::RPC_BUSY;
      }
      if (!*more) {
        return wire::RpcStatus::RPC_OK;
      }
      if (page.positions().size() == wire::RPC_PAGE_ROWS) {
        page.last_page(false);
        return wire::RpcStatus::RPC_OK;
      }
      wire::Position position;
      position.symbol(positions->text(0));
      position.quantity(positions->integer(1));
      page.positions().push_back(position);
    }
  });
}

/// Makes the change in a transaction of its own, committed before the answer.
wire::RpcStatus account_change(Store& store, const wire::AccountChangeRequest& request,
                               std::int64_t now, wire::AccountChangeReply& reply) {
  AccountChange change;
  switch (request.action()) {
    case wire::AccountAction::CREATE_GUEST:
      change.action = AccountAction::create_guest;
      break;
    case wire::AccountAction::SIGN_IN_GITHUB:
      change.action = AccountAction::sign_in_github;
      break;
    case wire::AccountAction::RESET:
      change.action = AccountAction::reset;
      break;
    case wire::AccountAction::MERGE:
      change.action = AccountAction::merge;
      break;
    default:
      // An action of a later version of the contract.
      return wire::RpcStatus::RPC_INVALID;
  }
  switch (request.keep()) {
    case wire::MergeKeep::KEEP_GUEST:
      change.keep = MergeKeep::guest;
      break;
    case wire::MergeKeep::KEEP_GITHUB:
      change.keep = MergeKeep::github;
      break;
    case wire::MergeKeep::KEEP_BOTH:
      change.keep = MergeKeep::both;
      break;
    default:
      return wire::RpcStatus::RPC_INVALID;
  }
  change.request_key = request.request_key();
  change.account_id = static_cast<std::int64_t>(request.account_id());
  change.other_account_id = static_cast<std::int64_t>(request.other_account_id());
  change.github_id = static_cast<std::int64_t>(request.github_id());
  change.github_login = request.github_login().c_str();

  AccountChanged changed;
  const auto written = store.write_now([&](Database& database) {
    return change_account(database, change, now).transform([&](const AccountChanged& made) {
      changed = made;
    });
  });
  if (!written) {
    return wire::RpcStatus::RPC_BUSY;
  }
  switch (changed.status) {
    case ChangeStatus::not_found:
      return wire::RpcStatus::RPC_NOT_FOUND;
    case ChangeStatus::invalid:
      return wire::RpcStatus::RPC_INVALID;
    case ChangeStatus::done:
      break;
  }
  reply.account_id(static_cast<std::uint64_t>(changed.account_id));
  reply.existed(changed.existed);
  return wire::RpcStatus::RPC_OK;
}

}  // namespace

wire::ServiceReply answer(Store& store, const wire::ServiceRequest& request, std::int64_t now) {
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
    case wire::RpcKind::ACCOUNT_LOAD: {
      wire::AccountPage page;
      reply.status(account_page(store, request.body().account_load(), page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().account(page);
      }
      break;
    }
    case wire::RpcKind::ACCOUNT_CHANGE: {
      wire::AccountChangeReply changed;
      reply.status(account_change(store, request.body().account_change(), now, changed));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().account_change(changed);
      }
      break;
    }
    case wire::RpcKind::HISTORY:
    case wire::RpcKind::ORDER_STATUS:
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
  dds::Writer<wire::AccountEvent> events;
  std::uint64_t refused = 0;
  std::uint64_t changes = 0;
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
  auto events = participant.writer(dds::kAccountEvents, partition.front());
  if (!events) {
    return std::unexpected(std::move(events.error()));
  }
  auto state = std::make_unique<State>();
  state->store = &store;
  state->events = *events;
  state->requests = std::move(*requests);
  state->replies = *replies;
  return std::unique_ptr<RpcServer>(new RpcServer(std::move(state)));
}

std::size_t RpcServer::poll() {
  return state_->requests.take([this](const wire::ServiceRequest& request) {
    const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
    state_->refused += state_->replies.write(answer(*state_->store, request, now)) ? 0 : 1;
    state_->changes += request.body()._d() == wire::RpcKind::ACCOUNT_CHANGE ? 1 : 0;
  });
}

std::size_t RpcServer::publish_events() {
  const auto events =
      state_->store->read([](Database& database) { return unpublished_events(database); });
  if (!events) {
    return 0;
  }
  for (const AccountEventRow& row : *events) {
    wire::AccountEvent event;
    event.kind(static_cast<wire::AccountEventKind>(static_cast<std::uint32_t>(row.kind)));
    event.account_id(static_cast<std::uint64_t>(row.account_id));
    event.other_account_id(static_cast<std::uint64_t>(row.other_account_id));
    event.amount(row.amount);
    event.event_seq(static_cast<std::uint64_t>(row.event_seq));
    if (!state_->events.write(event)) {
      ++state_->refused;
      break;
    }
    state_->store->write([row](Database& database) { return mark_published(database, row); });
  }
  // Marked before the next look, so that none is published twice in one life.
  state_->store->flush();
  return events->size();
}

std::uint64_t RpcServer::account_changes() const noexcept { return state_->changes; }

bool RpcServer::wait(std::chrono::milliseconds timeout) { return state_->requests.wait(timeout); }

std::int32_t RpcServer::askers() const { return state_->requests.matched(); }
std::int32_t RpcServer::listeners() const { return state_->replies.matched(); }
std::uint64_t RpcServer::refused_replies() const noexcept { return state_->refused; }

}  // namespace dse::data
