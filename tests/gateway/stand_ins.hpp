#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "dse/dds/report_rows.hpp"
#include "dse/gateway/sessions.hpp"

// The engines and the data service as the gateway's tests stand in for
// them: what the gateway sent is kept, and the test says what they answer.

namespace dse::gateway {

using wire::ExecType;
using wire::RejectReason;

inline constexpr std::int64_t kSecond = 1'000'000'000;
inline constexpr std::int64_t kStart = 1'800'000'000 * kSecond;
inline constexpr Money kDollar = 10'000;
inline constexpr std::uint64_t kGateway = 501;
inline constexpr std::uint64_t kAccount = 1'000'042;

/// What a session was told.
struct Client : SessionSink {
  void ready() override { ++readies; }
  void report(const wire::ExecutionReport& report) override { reports.push_back(report); }
  void ended(EndReason reason) override { ends.push_back(reason); }

  /// The reports since the last look.
  std::vector<wire::ExecutionReport> take() { return std::exchange(reports, {}); }

  int readies = 0;
  std::vector<wire::ExecutionReport> reports;
  std::vector<EndReason> ends;
};

/// The engines and the data service as the gateway sees them: what it sent
/// is kept, and the test answers.
struct World : Ports {
  bool to_engine(const wire::OrderRequest& request) override {
    if (!engine_up) {
      return false;
    }
    to_engines.push_back(request);
    return true;
  }
  void to_data_service(const wire::ServiceRequest& request) override { to_data.push_back(request); }
  [[nodiscard]] std::optional<SymbolInfo> symbol(SymbolKey symbol) const override {
    if (symbol == symbol_key("QUILO")) {
      return SymbolInfo{.market_id = 1, .far_band = quilo_band, .last = quilo_last};
    }
    if (symbol == symbol_key("NIGHT")) {
      return SymbolInfo{.market_id = 2, .far_band = 30 * kDollar};
    }
    return std::nullopt;
  }

  [[nodiscard]] std::vector<std::uint16_t> markets(std::int64_t /*now*/) const override {
    return at_work;
  }

  std::vector<wire::OrderRequest> take_orders() { return std::exchange(to_engines, {}); }
  std::vector<wire::ServiceRequest> take_asked() { return std::exchange(to_data, {}); }

  bool engine_up = true;
  std::vector<std::uint16_t> at_work{1, 2};
  std::int64_t quilo_band = 55 * kDollar;
  std::int64_t quilo_last = 50 * kDollar;
  std::vector<wire::OrderRequest> to_engines;
  std::vector<wire::ServiceRequest> to_data;
};

struct Gateway {
  Gateway() : sessions({.gateway_id = kGateway}, world) {}

  /// The data service's answer to `request`, with `body`.
  static wire::ServiceReply reply_to(const wire::ServiceRequest& request) {
    wire::ServiceReply reply;
    reply.protocol_version(wire::PROTOCOL_VERSION);
    reply.requester_id(request.requester_id());
    reply.correlation_id(request.correlation_id());
    reply.status(wire::RpcStatus::RPC_OK);
    return reply;
  }

  void grant(const wire::ServiceRequest& request, bool granted = true,
             std::uint64_t holder = kGateway) {
    wire::LeaseReply lease;
    lease.granted(granted);
    lease.holder_gateway_id(holder);
    lease.expires_at(now + (15 * kSecond));
    wire::ServiceReply reply = reply_to(request);
    reply.body().lease(lease);
    sessions.on_reply(reply, now);
    if (granted) {
      taken();
    }
  }

  /// The engines' answers to being told that an account's orders are this gateway's: they are, and
  /// `affected` of them were another's. Whatever else they were sent stays to be looked at.
  void taken(std::uint32_t affected = 0, std::uint64_t report_seq = 0) {
    for (const wire::OrderRequest& request : world.take_orders()) {
      if (request.body()._d() != wire::OrderRequestKind::TAKE_ORDERS) {
        world.to_engines.push_back(request);
        continue;
      }
      wire::ExecutionReport report;
      report.market_id(request.market_id());
      report.gateway_id(request.gateway_id());
      report.account_id(request.body().take().account_id());
      report.client_order_id(request.body().take().client_order_id());
      report.exec_type(ExecType::ORDERS_TAKEN);
      report.affected_orders(affected);
      report.report_seq(report_seq);
      sessions.on_report(report);
    }
  }

  /// Opens a session and lets the data service answer: the lease, the
  /// account with `dollars` and 500 QUILO, and its open orders.
  SessionId open(Client& client, SessionOptions options = {},
                 const std::vector<wire::ExecutionReport>& open_orders = {},
                 std::int64_t dollars = 100'000) {
    options.account_id = options.account_id == 0 ? kAccount : options.account_id;
    const SessionId id = sessions.open(options, client, now);
    load(options.account_id, open_orders, dollars);
    return id;
  }

  /// The data service's answers to a session just opened, if its account
  /// was not loaded already: see `open`.
  void load(std::uint64_t account_id = kAccount,
            const std::vector<wire::ExecutionReport>& open_orders = {},
            std::int64_t dollars = 100'000) {
    auto asked = world.take_asked();
    // A lease given back before, by a session that has closed, needs no answer.
    std::erase_if(asked, [](const wire::ServiceRequest& request) {
      return request.body()._d() == wire::RpcKind::LEASE &&
             request.body().lease().action() == wire::LeaseAction::RELEASE;
    });
    if (asked.empty()) {
      return;  // the account was loaded already
    }
    EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::ACQUIRE);
    grant(asked[0]);
    asked = world.take_asked();
    EXPECT_EQ(asked[0].body()._d(), wire::RpcKind::ACCOUNT_LOAD);
    wire::Position position;
    position.symbol("QUILO");
    position.quantity(500);
    // Bought at $40.
    position.cost(20'000 * kDollar);
    wire::AccountPage page;
    page.account_id(account_id);
    page.cash(dollars * kDollar);
    page.positions({position});
    page.last_page(true);
    wire::ServiceReply reply = reply_to(asked[0]);
    reply.body().account(page);
    sessions.on_reply(reply, now);
    asked = world.take_asked();
    EXPECT_EQ(asked[0].body()._d(), wire::RpcKind::ORDER_STATUS);
    EXPECT_TRUE(asked[0].body().order_status().open_only());
    wire::OrderStatusPage orders;
    for (const wire::ExecutionReport& order : open_orders) {
      dds::put_report(orders.orders(), orders.more(), order);
    }
    reply = reply_to(asked[0]);
    reply.body().order_status(orders);
    sessions.on_reply(reply, now);
  }

  /// The data service's answers to every session that waits for its account, each with `dollars`
  /// and nothing else in it.
  void load_all(std::int64_t dollars = 0) {
    for (auto asked = world.take_asked(); !asked.empty(); asked = world.take_asked()) {
      for (const wire::ServiceRequest& request : asked) {
        if (request.body()._d() == wire::RpcKind::LEASE) {
          grant(request);
          continue;
        }
        wire::ServiceReply reply = reply_to(request);
        if (request.body()._d() == wire::RpcKind::ACCOUNT_LOAD) {
          wire::AccountPage page;
          page.account_id(request.body().account_load().account_id());
          page.cash(dollars * kDollar);
          page.last_page(true);
          reply.body().account(page);
        } else {
          reply.body().order_status(wire::OrderStatusPage{});
        }
        sessions.on_reply(reply, now);
      }
    }
  }

  static wire::OrderNew order(std::uint64_t id, wire::Side side, std::int64_t quantity,
                              std::int64_t dollars, const char* symbol = "QUILO") {
    wire::OrderNew order;
    order.account_id(666);  // not the session's: the gateway puts the right one
    order.client_order_id(id);
    order.symbol(symbol);
    order.side(side);
    order.type(wire::OrderType::LIMIT);
    order.price(dollars * kDollar);
    order.quantity(quantity);
    return order;
  }

  /// The engine's report about the order of `request`.
  [[nodiscard]] static wire::ExecutionReport from_engine(const wire::OrderRequest& request,
                                                         ExecType type) {
    wire::ExecutionReport report;
    report.market_id(request.market_id());
    report.gateway_id(request.gateway_id());
    report.exec_type(type);
    switch (request.body()._d()) {
      case wire::OrderRequestKind::NEW_ORDER: {
        const wire::OrderNew& order = request.body().new_order();
        report.account_id(order.account_id());
        report.client_order_id(order.client_order_id());
        report.symbol(order.symbol());
        report.side(order.side());
        report.price(order.price());
        report.quantity(order.quantity());
        report.leaves_quantity(order.quantity());
        report.order_id(order.client_order_id() + 7);
        break;
      }
      case wire::OrderRequestKind::CANCEL_ORDER:
        report.account_id(request.body().cancel().account_id());
        report.client_order_id(request.body().cancel().client_order_id());
        report.original_client_order_id(request.body().cancel().original_client_order_id());
        break;
      case wire::OrderRequestKind::REPLACE_ORDER:
        report.account_id(request.body().replace().account_id());
        report.client_order_id(request.body().replace().client_order_id());
        report.original_client_order_id(request.body().replace().original_client_order_id());
        report.price(request.body().replace().price());
        report.quantity(request.body().replace().quantity());
        report.leaves_quantity(request.body().replace().quantity());
        break;
      default:
        report.account_id(request.body().mass_cancel().account_id());
        report.client_order_id(request.body().mass_cancel().client_order_id());
        break;
    }
    return report;
  }

  /// A fill of `quantity` at `dollars` of the order of `request`.
  void fill(const wire::OrderRequest& request, std::int64_t quantity, std::int64_t dollars,
            std::int64_t leaves) {
    wire::ExecutionReport report = from_engine(request, ExecType::TRADE);
    report.last_quantity(quantity);
    report.last_price(dollars * kDollar);
    report.leaves_quantity(leaves);
    sessions.on_report(report);
  }

  /// Places an order and has the engine accept it. Returns what went to the engine.
  wire::OrderRequest placed(SessionId session, Client& client, const wire::OrderNew& order) {
    sessions.submit(session, order, now);
    const auto sent = world.take_orders();
    EXPECT_EQ(sent.size(), 1U);
    if (sent.empty()) {
      return {};
    }
    sessions.on_report(from_engine(sent[0], ExecType::ORDER_ACCEPTED));
    client.take();
    return sent[0];
  }

  World world;
  Sessions sessions;
  std::int64_t now = kStart;
};

}  // namespace dse::gateway
