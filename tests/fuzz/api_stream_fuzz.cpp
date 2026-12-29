#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dse/gateway/api/stream.hpp"

// The WebSocket's core (§ Web API) with a client that sends anything: every line of the input
// is a message on a connection that is a session of an account, through the real `Sessions`
// to an engine that accepts what it is sent. Whatever comes back to the client is a message
// of the contract, and the account's books stay consistent.

namespace {

namespace gateway = dse::gateway;
namespace api = dse::gateway::api;
namespace wire = dse::wire;

constexpr std::uint64_t kGateway = 501;
constexpr std::uint64_t kAccount = 1'000'042;
constexpr std::int64_t kStart = 1'800'000'000'000'000'000;
constexpr gateway::WsId kClient = 7;

/// What the core sends: each text must be one the contract has.
struct Wire : api::WsSender {
  static void check(const std::string& text) {
    if (!text.empty() && !api::read_server(text)) {
      std::abort();
    }
  }
  void send(gateway::WsId /*connection*/, std::string text) override { check(text); }
  void close(gateway::WsId /*connection*/, std::string text) override {
    check(text);
    closed = true;
  }
  void subscribe(gateway::WsId /*connection*/, std::string /*topic*/) override {}
  void unsubscribe(gateway::WsId /*connection*/, std::string /*topic*/) override {}
  void broadcast(std::string /*topic*/, std::string text) override { check(text); }
  [[nodiscard]] bool behind() const override { return false; }
  bool closed = false;
};

struct Market : api::WsMarket {
  [[nodiscard]] bool listed(std::string_view symbol) const override {
    return symbol == "QUILO" || symbol == "NIGHT";
  }
  [[nodiscard]] const gateway::Book* book(std::string_view /*symbol*/) const override {
    return nullptr;
  }
  [[nodiscard]] std::string market_name(std::uint16_t /*market_id*/) const override {
    return "main";
  }
  [[nodiscard]] const gateway::Books& books() const override { return none; }
  gateway::Books none;
  [[nodiscard]] bool has_market(std::string_view name) const override { return name == "main"; }
  [[nodiscard]] std::int64_t ends(std::uint16_t /*market_id*/,
                                  wire::Phase /*phase*/) const override {
    return 0;
  }
};

/// The engines and the data service: what the sessions send is kept for the loop to answer.
struct World : gateway::Ports {
  bool to_engine(const wire::OrderRequest& request) override {
    to_engines.push_back(request);
    return true;
  }
  void to_data_service(const wire::ServiceRequest& request) override { to_data.push_back(request); }
  [[nodiscard]] std::optional<gateway::SymbolInfo> symbol(
      gateway::SymbolKey symbol) const override {
    if (symbol == gateway::symbol_key("QUILO")) {
      return gateway::SymbolInfo{.market_id = 1, .far_band = 550'000};
    }
    return std::nullopt;
  }
  [[nodiscard]] std::vector<std::uint16_t> markets(std::int64_t /*now*/) const override {
    return {1};
  }
  std::vector<wire::OrderRequest> to_engines;
  std::vector<wire::ServiceRequest> to_data;
};

/// The data service's questions of the WebSocket's own.
struct Desk : gateway::fix::Asker {
  std::uint64_t ask(wire::ServiceRequest request) override {
    request.correlation_id((std::uint64_t{1} << 63U) | ++last);
    asked.push_back(std::move(request));
    return asked.back().correlation_id();
  }
  std::uint64_t last = 0;
  std::vector<wire::ServiceRequest> asked;
};

wire::ServiceReply reply_to(const wire::ServiceRequest& request) {
  wire::ServiceReply reply;
  reply.protocol_version(wire::PROTOCOL_VERSION);
  reply.requester_id(request.requester_id());
  reply.correlation_id(request.correlation_id());
  reply.status(wire::RpcStatus::RPC_OK);
  return reply;
}

struct Exchange {
  Exchange()
      : sessions({.gateway_id = kGateway, .max_orders = 256}, world),
        stream(wire_out, market, {.sessions = &sessions, .asker = &desk}) {
    stream.tick(now);
  }

  /// Everything that was asked of the data service is answered, and every order accepted,
  /// until nothing more comes of it.
  void settle() {
    for (int round = 0; round < 8; ++round) {
      const auto asked = std::exchange(desk.asked, {});
      const auto to_data = std::exchange(world.to_data, {});
      const auto orders = std::exchange(world.to_engines, {});
      if (asked.empty() && to_data.empty() && orders.empty()) {
        return;
      }
      for (const wire::ServiceRequest& request : asked) {
        wire::ServiceReply reply = reply_to(request);
        if (request.body()._d() == wire::RpcKind::CREDENTIAL_CHECK) {
          wire::CredentialCheckReply check;
          check.valid(true);
          check.account_id(kAccount);
          check.scope(wire::TokenScope::SCOPE_TRADE);
          reply.body().credential_check(check);
        } else {
          wire::AccountPage page;
          page.account_id(kAccount);
          page.last_page(true);
          reply.body().account(page);
        }
        (void)stream.on_reply(reply);
      }
      for (const wire::ServiceRequest& request : to_data) {
        wire::ServiceReply reply = reply_to(request);
        switch (request.body()._d()) {
          case wire::RpcKind::LEASE: {
            wire::LeaseReply lease;
            lease.granted(true);
            lease.holder_gateway_id(kGateway);
            lease.expires_at(now + 15'000'000'000);
            reply.body().lease(lease);
            break;
          }
          case wire::RpcKind::ACCOUNT_LOAD: {
            wire::Position held;
            held.symbol("QUILO");
            held.quantity(500);
            held.cost(240'000'000);
            wire::AccountPage page;
            page.account_id(kAccount);
            page.cash(1'000'000'000);
            page.positions({held});
            page.last_page(true);
            reply.body().account(page);
            break;
          }
          default:
            reply.body().order_status({});
            break;
        }
        sessions.on_reply(reply, now);
      }
      for (const wire::OrderRequest& request : orders) {
        // The engine takes a new order and an account, and says so; anything else it leaves
        // unanswered, which is a case of its own (the report that never comes).
        if (request.body()._d() == wire::OrderRequestKind::TAKE_ORDERS) {
          wire::ExecutionReport taken;
          taken.market_id(request.market_id());
          taken.gateway_id(request.gateway_id());
          taken.account_id(request.body().take().account_id());
          taken.client_order_id(request.body().take().client_order_id());
          taken.exec_type(wire::ExecType::ORDERS_TAKEN);
          sessions.on_report(taken);
          continue;
        }
        if (request.body()._d() != wire::OrderRequestKind::NEW_ORDER) {
          continue;
        }
        const wire::OrderNew& order = request.body().new_order();
        wire::ExecutionReport accepted;
        accepted.market_id(request.market_id());
        accepted.gateway_id(request.gateway_id());
        accepted.account_id(order.account_id());
        accepted.client_order_id(order.client_order_id());
        accepted.order_id(++last_order);
        accepted.exec_id(last_order);
        accepted.exec_type(wire::ExecType::ORDER_ACCEPTED);
        accepted.symbol(order.symbol());
        accepted.side(order.side());
        accepted.type(order.type());
        accepted.price(order.price());
        accepted.quantity(order.quantity());
        accepted.leaves_quantity(order.quantity());
        sessions.on_report(accepted);
      }
    }
  }

  std::int64_t now = kStart;
  World world;
  Desk desk;
  Wire wire_out;
  Market market;
  gateway::Sessions sessions;
  api::WebSocketApi stream;
  std::uint64_t last_order = 0;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  std::string_view text(reinterpret_cast<const char*>(data), size);
  Exchange exchange;
  gateway::WsOpened opened;
  opened.id = kClient;
  opened.address = "198.51.100.7";
  opened.authorization = "Bearer dse_FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAK";
  exchange.stream.opened(opened);
  exchange.settle();
  // A message a line; time moves a little with each, so that not every input ends in the
  // rate limit.
  constexpr int kMostMessages = 64;
  for (int sent = 0; !text.empty() && sent < kMostMessages && !exchange.wire_out.closed; ++sent) {
    const auto end = text.find('\n');
    const std::string_view message = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    exchange.now += 200'000'000;
    exchange.stream.tick(exchange.now);
    exchange.stream.message(kClient, message);
    exchange.settle();
    exchange.stream.flush();
  }
  const gateway::AccountRisk* const risk = exchange.sessions.risk_of(kAccount);
  if (risk != nullptr && !risk->consistent()) {
    std::abort();
  }
  exchange.stream.closed(kClient);
  return 0;
}
