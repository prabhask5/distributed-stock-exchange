#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <fstream>

#include "dds_loopback.hpp"
#include "dse/common/http.hpp"
#include "dse/data/database.hpp"
#include "dse/dds/topics.hpp"
#include "dse/gateway/connection.hpp"
#include "process.hpp"
#include "support.hpp"

// Specs 03 and 07: the gateway's sessions on real Fast DDS against the real
// `dse-matching-engine` and `dse-data-service`. What the session tests say
// with stand-ins is checked here against the programs themselves.

namespace dse::gateway {
namespace {

using dse::test::DdsLoopback;
using dse::test::eventually;
using dse::test::Process;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using wire::ExecType;

constexpr std::int64_t kPrice = 1'000'000;  // $100.00
constexpr Money kDollar = 10'000;

std::int64_t wall_clock() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

struct Client : SessionSink {
  void ready() override { is_ready = true; }
  void report(const wire::ExecutionReport& report) override { reports.push_back(report); }
  void ended(EndReason reason) override { ends.push_back(reason); }
  std::vector<wire::ExecutionReport> take() { return std::exchange(reports, {}); }

  bool is_ready = false;
  std::vector<wire::ExecutionReport> reports;
  std::vector<EndReason> ends;
};

/// A data service and an engine of one market that trades all day, on a
/// domain of the test's own.
struct Exchange {
  Exchange()
      : discovery_port(dse::test::free_port()),
        data_health(dse::test::free_port()),
        engine_health(dse::test::free_port()) {
    std::filesystem::create_directories(scratch.directory() / "seed");
    std::ofstream(scratch.directory() / "seed" / "exchange.toml") << R"(
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = 86400
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[instrument]]
symbol = "TESTA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000
)";
    const std::string discovery = "127.0.0.1:" + std::to_string(discovery_port);
    const std::string domain = std::to_string(1 + (discovery_port % 200));
    data_service = std::make_unique<Process>(
        DSE_DATA_SERVICE_BINARY, std::vector<std::string>{},
        std::map<std::string, std::string>{
            {"DSE_DATA_DIR", (scratch.directory() / "data").string()},
            {"DSE_SEED_DIR", (scratch.directory() / "seed").string()},
            {"DSE_DISCOVERY_SERVER", discovery},
            {"DSE_DISCOVERY", discovery},
            {"DSE_DOMAIN_ID", domain},
            {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(data_health)}});
    engine = std::make_unique<Process>(
        DSE_MATCHING_ENGINE_BINARY, std::vector<std::string>{},
        std::map<std::string, std::string>{
            {"DSE_DATA_DIR", (scratch.directory() / "engine").string()},
            {"DSE_DISCOVERY", discovery},
            {"DSE_DOMAIN_ID", domain},
            {"DSE_MAX_ORDERS", "20000"},
            {"DSE_JOURNAL_SEGMENT_RECORDS", "4096"},
            {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(engine_health)}});
    options.discovery = {SocketAddress{.host = "127.0.0.1", .port = discovery_port}};
    options.domain_id = static_cast<std::uint32_t>(std::stoul(domain));
  }

  [[nodiscard]] bool ready() const {
    return eventually(
        [this] {
          return std::ranges::all_of(
              std::array{data_health, engine_health}, [](std::uint16_t port) {
                const auto health = http_get({.host = "127.0.0.1", .port = port}, "/health",
                                             std::chrono::seconds(2));
                return health && health->status == 200;
              });
        },
        std::chrono::seconds(40));
  }

  [[nodiscard]] std::unique_ptr<dds::Participant> join(const std::string& name) const {
    dds::ParticipantOptions mine = options;
    mine.name = name;
    return DdsLoopback::join(std::move(mine));
  }

  /// Gives an account shares, as the books would have them after a credit:
  /// written beside the running service, which reads them when it loads the account.
  void give(std::uint64_t account, const std::string& symbol, std::int64_t quantity) const {
    data::Database database =
        std::move(data::Database::open(scratch.directory() / "data" / "dse.db").value());
    ASSERT_TRUE(database.execute(
        std::format("INSERT INTO adjustments (account_id, time, reason, symbol, quantity)"
                    " VALUES ({0}, 1, 'credit', '{1}', {2});"
                    "INSERT INTO positions (account_id, symbol, quantity) VALUES ({0}, '{1}', {2})",
                    account, symbol, quantity)));
  }

  data::test::Scratch scratch;
  std::uint16_t discovery_port;
  std::uint16_t data_health;
  std::uint16_t engine_health;
  std::unique_ptr<Process> data_service;
  std::unique_ptr<Process> engine;
  dds::ParticipantOptions options;
};

/// One gateway: its participant and its connection, turned by the test.
struct Gateway {
  Gateway(const Exchange& exchange, std::uint64_t id)
      : participant(exchange.join("gateway")),
        connection(
            std::move(Connection::create(*participant, {.sessions = {.gateway_id = id}}).value())) {
  }

  /// Turns the gateway until `done` holds.
  [[nodiscard]] bool until(const std::function<bool()>& done) const {
    return eventually([&] {
      connection->poll(wall_clock());
      return done();
    });
  }

  /// Turns it until `client` has been told `count` reports, and returns them.
  [[nodiscard]] std::vector<wire::ExecutionReport> reports(Client& client,
                                                           std::size_t count) const {
    EXPECT_TRUE(until([&] { return client.reports.size() >= count; }))
        << client.reports.size() << " of " << count << " reports";
    return client.take();
  }

  std::unique_ptr<dds::Participant> participant;
  std::unique_ptr<Connection> connection;
};

wire::OrderNew order(std::uint64_t id, wire::Side side, std::int64_t quantity, std::int64_t price,
                     wire::OrderType type = wire::OrderType::LIMIT) {
  wire::OrderNew made;
  made.client_order_id(id);
  made.symbol("TESTA");
  made.side(side);
  made.type(type);
  made.time_in_force(type == wire::OrderType::LIMIT ? wire::TimeInForce::GOOD_TILL_CANCEL
                                                    : wire::TimeInForce::IMMEDIATE_OR_CANCEL);
  made.price(price);
  made.quantity(quantity);
  return made;
}

TEST(Gateway, SessionsTradeThroughTheRealEngineAndASecondGatewayTakesAnAccountOver) {
  const Exchange exchange;
  ASSERT_TRUE(exchange.ready()) << exchange.engine->standard_error();
  Gateway gateway(exchange, 601);
  ASSERT_TRUE(gateway.until(
      [&] { return gateway.connection->markets() == 1 && gateway.connection->symbols() == 1; }));

  // Two guests, made as the web API will make them; the second is given shares to sell.
  const auto helper = exchange.join("helper");
  const std::vector<std::string> shard{dds::shard_partition(0)};
  auto requests = helper->writer(dds::kRpcRequests, shard.front()).value();
  auto replies = helper->reader(dds::kRpcReplies, shard).value();
  const auto guest = [&](std::uint64_t key) -> std::uint64_t {
    wire::AccountChangeRequest body;
    body.action(wire::AccountAction::CREATE_GUEST);
    body.request_key(key);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(9);
    request.correlation_id(key);
    request.body().account_change(body);
    std::uint64_t account = 0;
    EXPECT_TRUE(eventually([&] {
      EXPECT_TRUE(requests.write(request));
      for (const wire::ServiceReply& reply :
           dse::test::collect(replies, 1, std::chrono::milliseconds(500))) {
        if (reply.correlation_id() == key && reply.status() == wire::RpcStatus::RPC_OK) {
          account = reply.body().account_change().account_id();
        }
      }
      return account != 0;
    }));
    return account;
  };
  const std::uint64_t buyer_account = guest(1);
  const std::uint64_t seller_account = guest(2);
  exchange.give(seller_account, "TESTA", 500);

  Client buyer;
  Client seller;
  const SessionId buying =
      gateway.connection->sessions().open({.account_id = buyer_account}, buyer, wall_clock());
  const SessionId selling =
      gateway.connection->sessions().open({.account_id = seller_account}, seller, wall_clock());
  ASSERT_TRUE(gateway.until([&] { return buyer.is_ready && seller.is_ready; }));
  const AccountRisk& buyer_risk = *gateway.connection->sessions().risk_of(buyer_account);
  const AccountRisk& seller_risk = *gateway.connection->sessions().risk_of(seller_account);
  EXPECT_EQ(buyer_risk.cash(), 100'000 * kDollar);
  EXPECT_EQ(seller_risk.position(symbol_key("TESTA")), 500);

  // A buy rests.
  gateway.connection->sessions().submit(buying, order(1, wire::Side::BUY, 100, kPrice),
                                        wall_clock());
  auto told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::ORDER_ACCEPTED);
  EXPECT_EQ(told[0].client_order_id(), 1U);
  EXPECT_NE(told[0].order_id(), 0U);
  EXPECT_EQ(buyer_risk.reserved_cash(), 10'000 * kDollar);

  // A sell of 40 meets it: both are told, and both accounts are what the trade makes them.
  gateway.connection->sessions().submit(selling, order(1, wire::Side::SELL, 40, kPrice),
                                        wall_clock());
  told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::TRADE);
  EXPECT_EQ(told[0].client_order_id(), 1U);
  EXPECT_EQ(told[0].last_quantity(), 40);
  EXPECT_EQ(told[0].leaves_quantity(), 60);
  ASSERT_TRUE(gateway.until([&] {
    return std::ranges::any_of(seller.reports, [](const wire::ExecutionReport& report) {
      return report.exec_type() == ExecType::TRADE;
    });
  }));
  seller.take();
  EXPECT_EQ(buyer_risk.cash(), 96'000 * kDollar);
  EXPECT_EQ(buyer_risk.position(symbol_key("TESTA")), 40);
  EXPECT_EQ(buyer_risk.reserved_cash(), 6'000 * kDollar);
  EXPECT_EQ(seller_risk.cash(), 104'000 * kDollar);
  EXPECT_EQ(seller_risk.position(symbol_key("TESTA")), 460);
  EXPECT_EQ(seller_risk.reserved_shares(symbol_key("TESTA")), 0);
  EXPECT_EQ(gateway.connection->sessions().open_orders(), 1U);

  // The buy is replaced: what is left of it, at $99.
  wire::OrderReplace replace;
  replace.client_order_id(2);
  replace.original_client_order_id(1);
  replace.symbol("TESTA");
  replace.price(kPrice - 10'000);
  replace.quantity(100);
  gateway.connection->sessions().replace(buying, replace, wall_clock());
  told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::REPLACED) << static_cast<int>(told[0].reject_reason());
  EXPECT_EQ(told[0].client_order_id(), 2U);
  EXPECT_EQ(told[0].original_client_order_id(), 1U);
  EXPECT_EQ(buyer_risk.reserved_cash(), 5'940 * kDollar);
  EXPECT_TRUE(buyer_risk.consistent());

  // And cancelled under its new number.
  wire::OrderCancel cancel;
  cancel.client_order_id(3);
  cancel.original_client_order_id(2);
  cancel.symbol("TESTA");
  gateway.connection->sessions().cancel(buying, cancel, wall_clock());
  told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCELED) << static_cast<int>(told[0].reject_reason());
  EXPECT_EQ(told[0].client_order_id(), 3U);
  EXPECT_EQ(told[0].original_client_order_id(), 2U);
  EXPECT_EQ(buyer_risk.reserved_cash(), 0);
  EXPECT_EQ(gateway.connection->sessions().open_orders(), 0U);

  // A cancel of what is not there is refused by the gateway itself.
  gateway.connection->sessions().cancel(buying, cancel, wall_clock());
  told = gateway.reports(buyer, 1);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCEL_REJECTED);
  EXPECT_EQ(told[0].reject_reason(), wire::RejectReason::UNKNOWN_ORDER);

  // An order without a limit is set aside at the upper band, which the trade's statistics gave.
  gateway.connection->sessions().submit(selling, order(2, wire::Side::SELL, 10, kPrice),
                                        wall_clock());
  ASSERT_EQ(gateway.reports(seller, 1).size(), 1U);
  gateway.connection->sessions().submit(
      buying, order(4, wire::Side::BUY, 10, 0, wire::OrderType::MARKET), wall_clock());
  ASSERT_TRUE(gateway.until([&] {
    return std::ranges::any_of(buyer.reports, [](const wire::ExecutionReport& report) {
      return report.exec_type() == ExecType::TRADE && report.leaves_quantity() == 0;
    });
  })) << (buyer.reports.empty() ? -1 : static_cast<int>(buyer.reports[0].reject_reason()));
  buyer.take();
  EXPECT_EQ(buyer_risk.position(symbol_key("TESTA")), 50);
  EXPECT_EQ(buyer_risk.cash(), 95'000 * kDollar);
  EXPECT_EQ(buyer_risk.reserved_cash(), 0);
  EXPECT_TRUE(buyer_risk.consistent());

  // The buyer leaves an order resting, and signs in through another gateway.
  gateway.connection->sessions().submit(buying, order(5, wire::Side::BUY, 5, kPrice - 100'000),
                                        wall_clock());
  ASSERT_EQ(gateway.reports(buyer, 1).size(), 1U);
  Gateway second(exchange, 602);
  ASSERT_TRUE(second.until([&] { return second.connection->symbols() == 1; }));
  Client moved;
  second.connection->sessions().open({.account_id = buyer_account}, moved, wall_clock());
  ASSERT_TRUE(eventually([&] {
    gateway.connection->poll(wall_clock());
    second.connection->poll(wall_clock());
    return moved.is_ready;
  }));
  // The first gateway was told to let go, and did.
  EXPECT_THAT(buyer.ends, ElementsAre(EndReason::kicked));
  EXPECT_EQ(gateway.connection->sessions().risk_of(buyer_account), nullptr);
  EXPECT_THAT(seller.ends, IsEmpty());
  // The second has the account as the trades left it, with its resting order set aside for.
  const AccountRisk& moved_risk = *second.connection->sessions().risk_of(buyer_account);
  EXPECT_EQ(moved_risk.cash(), 95'000 * kDollar);
  EXPECT_EQ(moved_risk.position(symbol_key("TESTA")), 50);
  EXPECT_EQ(moved_risk.reserved_cash(), 450 * kDollar);
  EXPECT_EQ(second.connection->sessions().open_orders(), 1U);
  EXPECT_EQ(gateway.connection->refused_orders(), 0U);
}

}  // namespace
}  // namespace dse::gateway
