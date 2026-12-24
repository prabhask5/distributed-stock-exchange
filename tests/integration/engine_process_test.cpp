#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <csignal>
#include <format>
#include <fstream>
#include <regex>
#include <thread>

#include "dds_loopback.hpp"
#include "dse/common/http.hpp"
#include "dse/dds/topics.hpp"
#include "dse/engine/process.hpp"
#include "dse/engine/snapshot.hpp"
#include "process.hpp"
#include "support.hpp"

// Spec 04, the engine as a process: the real `dse-matching-engine` beside the
// real `dse-data-service`, with the test in the place of a gateway on DDS.

namespace dse::engine {
namespace {

using dse::test::collect;
using dse::test::DdsLoopback;
using dse::test::eventually;
using dse::test::Process;
using ::testing::HasSubstr;

constexpr std::uint64_t kGateway = 7;
constexpr std::int64_t kPrice = 1'000'000;  // $100.00

/// Two markets of one symbol each. `main` trades all day but for three
/// seconds, so an order sent at any moment is taken; `night` has a trading
/// day of six seconds, so one closes while a test watches.
void write_seed(const std::filesystem::path& directory) {
  std::filesystem::create_directories(directory);
  std::ofstream(directory / "exchange.toml") << R"(
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = 86400
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[market]]
id = 2
name = "night"
closed_seconds = 2
pre_open_seconds = 1
continuous_seconds = 2
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[instrument]]
symbol = "TESTA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000

[[instrument]]
symbol = "TESTB"
market = 2
name = "Example B"
sector = "Energy"
reference_price = "20.00"
volatility = 2000
)";
}

/// A data service with the test's seed, and the test as a gateway beside it.
struct Exchange {
  // A DDS domain of its own as well as a discovery server (spec 03): the
  // exchanges of the tests running beside this one are then on other ports.
  Exchange()
      : discovery_port(dse::test::free_port()), domain(std::to_string(dse::test::own_domain())) {
    write_seed(scratch.directory() / "seed");
    const std::string discovery = "127.0.0.1:" + std::to_string(discovery_port);
    const std::uint16_t health = dse::test::free_port();
    data_service =
        std::make_unique<Process>(DSE_DATA_SERVICE_BINARY, std::vector<std::string>{},
                                  std::map<std::string, std::string>{
                                      {"DSE_DATA_DIR", (scratch.directory() / "data").string()},
                                      {"DSE_SEED_DIR", (scratch.directory() / "seed").string()},
                                      {"DSE_DISCOVERY_SERVER", discovery},
                                      {"DSE_DISCOVERY", discovery},
                                      {"DSE_DOMAIN_ID", domain},
                                      {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(health)}});
    dds::ParticipantOptions options;
    options.name = "gateway";
    options.domain_id = static_cast<std::uint32_t>(std::stoul(domain));
    options.discovery = {SocketAddress{.host = "127.0.0.1", .port = discovery_port}};
    gateway = DdsLoopback::join(std::move(options));
    for (const std::uint16_t market : {std::uint16_t{1}, std::uint16_t{2}}) {
      const std::vector<std::string> partition{dds::market_partition(market)};
      reports.push_back(gateway->reader(dds::kExecutionReports, partition).value());
      orders.push_back(gateway->writer(dds::kOrders, partition.front()).value());
    }
    statuses = gateway->reader(dds::kEngineStatus).value();
  }

  /// Sends the next request of the gateway's stream to `market`.
  void send(std::uint16_t market, wire::OrderRequest request) {
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.market_id(market);
    request.gateway_id(kGateway);
    request.gateway_seq(++sent.at(market - 1U));
    ASSERT_TRUE(orders.at(market - 1U).write(request));
  }

  /// A good-till-cancel limit order, which rests in every phase but closed.
  [[nodiscard]] static wire::OrderRequest order(std::uint64_t id, wire::Side side,
                                                std::int64_t price = kPrice,
                                                const char* symbol = "TESTA") {
    wire::OrderNew body;
    body.account_id(side == wire::Side::BUY ? 100 : 200);
    body.client_order_id(id);
    body.symbol(symbol);
    body.side(side);
    body.type(wire::OrderType::LIMIT);
    body.time_in_force(wire::TimeInForce::GOOD_TILL_CANCEL);
    body.price(price);
    body.quantity(10);
    wire::OrderRequest request;
    request.body().new_order(body);
    return request;
  }

  [[nodiscard]] static wire::OrderRequest cancel(std::uint64_t id, std::uint64_t of) {
    wire::OrderCancel body;
    body.account_id(100);
    body.client_order_id(id);
    body.original_client_order_id(of);
    body.symbol("TESTA");
    wire::OrderRequest request;
    request.body().cancel(body);
    return request;
  }

  /// The next `count` execution reports of `market`.
  [[nodiscard]] std::vector<wire::ExecutionReport> next_reports(std::uint16_t market,
                                                                std::size_t count) {
    return collect(reports.at(market - 1U), count);
  }

  data::test::Scratch scratch;
  std::uint16_t discovery_port;
  std::string domain;
  std::unique_ptr<Process> data_service;
  std::unique_ptr<dds::Participant> gateway;
  std::vector<dds::Reader<wire::ExecutionReport>> reports;
  std::vector<dds::Writer<wire::OrderRequest>> orders;
  dds::Reader<wire::EngineStatus> statuses;
  std::array<std::uint64_t, 2> sent{};
};

/// `dse-matching-engine` in a data directory of the test's.
struct Engine {
  Engine(const Exchange& exchange, const std::string& name,
         std::map<std::string, std::string> settings = {})
      : health_port(dse::test::free_port()) {
    settings.try_emplace("DSE_DATA_DIR", (exchange.scratch.directory() / name).string());
    settings.try_emplace("DSE_DISCOVERY", "127.0.0.1:" + std::to_string(exchange.discovery_port));
    settings.try_emplace("DSE_DOMAIN_ID", exchange.domain);
    settings.try_emplace("DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(health_port));
    settings.try_emplace("DSE_NODE_NAME", name);
    settings.try_emplace("DSE_MAX_ORDERS", "20000");
    settings.try_emplace("DSE_JOURNAL_SEGMENT_RECORDS", "4096");
    settings.try_emplace("DSE_LOG_LEVEL", "info");
    process =
        std::make_unique<Process>(DSE_MATCHING_ENGINE_BINARY, std::vector<std::string>{}, settings);
  }

  [[nodiscard]] std::string health() const {
    const auto answer =
        http_get({.host = "127.0.0.1", .port = health_port}, "/health", std::chrono::seconds(2));
    return answer ? std::format("{} {}", answer->status, answer->body) : std::string("no answer");
  }

  [[nodiscard]] bool ready() const {
    return eventually([this] { return health().starts_with("200"); }, std::chrono::seconds(40));
  }

  /// A counter of the engine's `/metrics`; -1 when it is not there.
  [[nodiscard]] std::int64_t metric(const std::string& name) const {
    const auto answer =
        http_get({.host = "127.0.0.1", .port = health_port}, "/metrics", std::chrono::seconds(2));
    std::smatch found;
    if (answer && std::regex_search(answer->body, found, std::regex("\n" + name + " (\\d+)"))) {
      return std::stoll(found[1]);
    }
    return -1;
  }

  void kill() const {
    process->send_signal(SIGKILL);
    ASSERT_TRUE(process->wait_for_exit(std::chrono::seconds(10)).has_value());
  }

  void stop() const {
    process->send_signal(SIGTERM);
    EXPECT_EQ(process->wait_for_exit(std::chrono::seconds(20)), 0) << process->standard_error();
  }

  std::uint16_t health_port;
  std::unique_ptr<Process> process;
};

/// Waits until the engine's readers and writers of `market` have found the test's.
[[nodiscard]] bool connected(Exchange& exchange, std::uint16_t market) {
  return eventually([&] {
    return exchange.orders.at(market - 1U).matched() >= 1 &&
           exchange.reports.at(market - 1U).matched() >= 1;
  });
}

TEST(EngineSetup, AMarketIsConfiguredFromItsReferenceRecord) {
  wire::Market record;
  record.market_id(4);
  record.max_gtc_days(30);
  record.schedule().kind(wire::ScheduleKind::REAL);
  record.schedule().closed_seconds(10);
  record.schedule().pre_open_seconds(20);
  record.schedule().continuous_seconds(30);
  record.schedule().closing_call_seconds(40);
  record.schedule().closing_cutoff_seconds(5);
  record.schedule().holidays({2026'12'25, 2027'01'01});

  const MarketConfig config = market_from(record, 5000);
  EXPECT_EQ(config.market_id, 4);
  EXPECT_EQ(config.max_orders, 5000U);
  EXPECT_EQ(config.max_gtc_days, 30U);
  EXPECT_EQ(config.schedule.kind, ScheduleKind::real);
  EXPECT_EQ(config.schedule.closed_seconds, 10);
  EXPECT_EQ(config.schedule.pre_open_seconds, 20);
  EXPECT_EQ(config.schedule.continuous_seconds, 30);
  EXPECT_EQ(config.schedule.closing_call_seconds, 40);
  EXPECT_EQ(config.schedule.closing_cutoff_seconds, 5);
  ASSERT_EQ(config.schedule.holiday_count, 2U);
  EXPECT_EQ(config.schedule.holidays.at(1), 2027'01'01U);
}

TEST(EngineSetup, AnInstrumentIsTakenOnlyIfItCanBeTraded) {
  wire::Instrument record;
  record.symbol("TESTA");
  record.reference_price(51'250);
  record.tier(2);
  wire::TickRule low;
  low.from_price(0);
  low.tick(25);
  wire::TickRule high;
  high.from_price(10'000);
  high.tick(500);
  record.tick_table({low, high});

  const auto made = instrument_from(record);
  ASSERT_TRUE(made.has_value());
  EXPECT_EQ(made->symbol, Symbol("TESTA"));
  EXPECT_EQ(made->reference_price, 51'250);
  EXPECT_EQ(made->tier, 2);
  ASSERT_EQ(made->tick_rules, 2U);
  EXPECT_EQ(made->tick_table.at(1).from_price, 10'000);
  EXPECT_EQ(made->tick_table.at(1).tick, 500);

  wire::Instrument unpriced = record;
  unpriced.reference_price(0);
  EXPECT_FALSE(instrument_from(unpriced).has_value());
  wire::Instrument no_ticks = record;
  no_ticks.tick_table({});
  EXPECT_FALSE(instrument_from(no_ticks).has_value());
  wire::Instrument falling = record;
  falling.tick_table({high, low});
  EXPECT_FALSE(instrument_from(falling).has_value());
}

TEST(EngineProcess, StartsFromTheReferenceDataTakesOrdersAndSaysWhatItOwns) {
  Exchange exchange;
  const Engine engine(exchange, "engine", {{"DSE_ENGINE_THREADS", "2"}});
  ASSERT_TRUE(engine.ready()) << engine.process->standard_error();
  ASSERT_TRUE(connected(exchange, 1));

  // It says which markets are its own, and where each is in its day.
  wire::EngineStatus status;
  ASSERT_TRUE(eventually([&] {
    exchange.statuses.take([&](const wire::EngineStatus& seen) { status = seen; });
    return status.health() == wire::EngineHealth::ENGINE_READY && status.markets().size() == 2;
  }));
  EXPECT_STREQ(status.node_name().c_str(), "engine");
  EXPECT_EQ(status.protocol_version(), wire::PROTOCOL_VERSION);
  EXPECT_EQ(status.markets()[0].market_id(), 1);
  EXPECT_EQ(status.markets()[1].market_id(), 2);

  // A buy rests; the sell that meets it trades with it.
  exchange.send(1, Exchange::order(1, wire::Side::BUY));
  auto reports = exchange.next_reports(1, 1);
  ASSERT_EQ(reports.size(), 1U);
  EXPECT_EQ(reports[0].exec_type(), wire::ExecType::ORDER_ACCEPTED);
  EXPECT_EQ(reports[0].client_order_id(), 1U);
  EXPECT_EQ(reports[0].gateway_id(), kGateway);
  EXPECT_EQ(reports[0].report_seq(), 1U);
  EXPECT_EQ(reports[0].stream_seq(), 1U);
  EXPECT_GT(reports[0].timestamp(), 0);

  exchange.send(1, Exchange::order(2, wire::Side::SELL));
  reports = exchange.next_reports(1, 3);
  ASSERT_EQ(reports.size(), 3U);
  EXPECT_EQ(std::ranges::count_if(reports,
                                  [](const wire::ExecutionReport& report) {
                                    return report.exec_type() == wire::ExecType::TRADE;
                                  }),
            2);
  EXPECT_EQ(reports[2].report_seq(), 4U);
  EXPECT_EQ(reports[2].last_price(), kPrice);

  engine.stop();
}

// Spec 03: the data service's answers to every gateway come to whoever reads the topic. The
// engine asks for prices once, at its start; a reader it left open would fill, and the data
// service would keep each answer for it and in the end refuse them.
TEST(EngineProcess, OnceItHasItsPricesItNoLongerReadsTheAnswersOfTheDataService) {
  Exchange exchange;
  const Engine engine(exchange, "engine");
  ASSERT_TRUE(engine.ready()) << engine.process->standard_error();
  // Two writers made at the same moment: the engine is found for the one, and never for the other.
  auto orders = exchange.gateway->writer(dds::kOrders, dds::market_partition(1)).value();
  const auto answers = exchange.gateway->writer(dds::kRpcReplies, dds::shard_partition(0)).value();
  ASSERT_TRUE(eventually([&] { return orders.matched() >= 1; }));
  std::this_thread::sleep_for(std::chrono::seconds(2));
  EXPECT_EQ(answers.matched(), 0);
  engine.stop();
}

TEST(EngineProcess, ARequestDeliveredTwiceIsMatchedOnceAndAMissingOneIsCounted) {
  Exchange exchange;
  const Engine engine(exchange, "engine", {{"DSE_MARKETS", "main"}});
  ASSERT_TRUE(engine.ready()) << engine.process->standard_error();
  ASSERT_TRUE(connected(exchange, 1));

  exchange.send(1, Exchange::order(1, wire::Side::BUY));
  // The same request again, as Fast DDS delivers one after a lost match (spec 03).
  exchange.sent[0] = 0;
  exchange.send(1, Exchange::order(1, wire::Side::BUY));
  // Request 2 never arrives.
  exchange.sent[0] = 2;
  exchange.send(1, Exchange::order(3, wire::Side::BUY));

  const auto reports = exchange.next_reports(1, 2);
  ASSERT_EQ(reports.size(), 2U);
  EXPECT_EQ(reports[0].client_order_id(), 1U);
  EXPECT_EQ(reports[1].client_order_id(), 3U);
  EXPECT_EQ(reports[1].exec_type(), wire::ExecType::ORDER_ACCEPTED);
  EXPECT_TRUE(eventually([&] { return engine.metric("dse_engine_requests_repeated_total") == 1; }));
  EXPECT_EQ(engine.metric("dse_engine_requests_missing_total"), 1);
  EXPECT_THAT(collect(exchange.reports[0], 1, std::chrono::milliseconds(300)),
              ::testing::IsEmpty());
}

TEST(EngineProcess, KilledAndStartedAgainItHasItsOrdersAndCountsOn) {
  Exchange exchange;
  {
    const Engine first(exchange, "engine", {{"DSE_MARKETS", "main"}});
    ASSERT_TRUE(first.ready()) << first.process->standard_error();
    ASSERT_TRUE(connected(exchange, 1));
    exchange.send(1, Exchange::order(1, wire::Side::BUY));
    exchange.send(1, Exchange::order(2, wire::Side::BUY, kPrice - 100));
    ASSERT_EQ(exchange.next_reports(1, 2).size(), 2U);
    first.kill();
  }
  ASSERT_TRUE(
      eventually([&] { return exchange.orders[0].matched() == 0; }, std::chrono::seconds(30)));

  const Engine second(exchange, "engine", {{"DSE_MARKETS", "main"}});
  ASSERT_TRUE(second.ready()) << second.process->standard_error();
  ASSERT_TRUE(connected(exchange, 1));
  // The log is written by a thread of its own, a moment later.
  EXPECT_TRUE(eventually([&] {
    return second.process->standard_output().contains(
        "recovered from the snapshot at record 0 and 3 journal records after it");
  })) << second.process->standard_output();

  // The order from before the kill is there to cancel, and the numbers go on.
  exchange.send(1, Exchange::cancel(3, 1));
  const auto reports = exchange.next_reports(1, 1);
  ASSERT_EQ(reports.size(), 1U);
  EXPECT_EQ(reports[0].exec_type(), wire::ExecType::CANCELED)
      << "client order " << reports[0].client_order_id() << " reject "
      << static_cast<int>(reports[0].reject_reason()) << "\n"
      << second.process->standard_output();
  EXPECT_EQ(reports[0].original_client_order_id(), 1U);
  EXPECT_EQ(reports[0].report_seq(), 3U);
  EXPECT_EQ(reports[0].stream_seq(), 3U);
  second.stop();
}

TEST(EngineProcess, SnapshotsEverySoManyRecordsAndStartsAgainFromTheNewest) {
  constexpr std::uint64_t kOrders = 9000;
  Exchange exchange;
  const std::map<std::string, std::string> settings{
      {"DSE_MARKETS", "main"}, {"DSE_SNAPSHOT_RECORDS", "3000"}, {"DSE_JOURNAL_SYNC", "none"}};
  const std::filesystem::path directory = exchange.scratch.directory() / "engine";
  std::uint64_t newest = 0;
  {
    const Engine first(exchange, "engine", settings);
    ASSERT_TRUE(first.ready()) << first.process->standard_error();
    ASSERT_TRUE(connected(exchange, 1));
    // Bids a cent apart, none of which trades, in three bursts: each is enough for a snapshot.
    for (std::uint64_t burst = 1; burst <= 3; ++burst) {
      for (std::uint64_t id = ((burst - 1) * kOrders / 3) + 1; id <= burst * kOrders / 3; ++id) {
        exchange.send(1, Exchange::order(id, wire::Side::BUY,
                                         kPrice - (static_cast<std::int64_t>(id % 500) * 100)));
      }
      ASSERT_EQ(exchange.next_reports(1, kOrders / 3).size(), kOrders / 3);
      ASSERT_TRUE(eventually([&] {
        return first.metric("dse_engine_snapshots_total") == static_cast<std::int64_t>(burst);
      })) << first.metric("dse_engine_snapshots_total");
    }

    // The newest two are kept, and the journal before the older of them is gone.
    const std::vector<std::uint64_t> kept = list_snapshots(directory / "snapshots");
    // A snapshot is at the record that made it due, or at the one after when
    // that arrived in the same batch: the journal has one record more than
    // there are orders, the timer that began the market's day.
    ASSERT_EQ(kept.size(), 2U);
    EXPECT_THAT(kept[0], ::testing::AnyOf(6000U, 6001U));
    EXPECT_THAT(kept[1], ::testing::AnyOf(9000U, 9001U));
    newest = kept[1];
    EXPECT_FALSE(
        std::filesystem::exists(directory / "journal" / "journal-00000000000000000001.seg"));
    first.kill();
  }
  ASSERT_TRUE(
      eventually([&] { return exchange.orders[0].matched() == 0; }, std::chrono::seconds(30)));

  const Engine second(exchange, "engine", settings);
  ASSERT_TRUE(second.ready()) << second.process->standard_error();
  ASSERT_TRUE(connected(exchange, 1));
  // The log is written by a thread of its own, a moment later.
  const std::string recovered =
      std::format("recovered from the snapshot at record {} and {} journal records after it",
                  newest, kOrders + 1 - newest);
  EXPECT_TRUE(eventually([&] { return second.process->standard_output().contains(recovered); }))
      << second.process->standard_output();

  // An order from before the snapshots is there, and the numbers go on from all of them.
  exchange.send(1, Exchange::cancel(kOrders + 1, 1));
  const auto reports = exchange.next_reports(1, 1);
  ASSERT_EQ(reports.size(), 1U);
  EXPECT_EQ(reports[0].exec_type(), wire::ExecType::CANCELED);
  EXPECT_EQ(reports[0].report_seq(), kOrders + 1);
  second.stop();

  // A data directory is not read with another segment size.
  auto other = settings;
  other["DSE_JOURNAL_SEGMENT_RECORDS"] = "8192";
  const Engine third(exchange, "engine", other);
  EXPECT_EQ(third.process->wait_for_exit(std::chrono::seconds(40)), 2);
  EXPECT_THAT(third.process->standard_error(), HasSubstr("DSE_JOURNAL_SEGMENT_RECORDS"));
}

TEST(EngineProcess, TheCloseOfATradingDayIsASnapshot) {
  Exchange exchange;
  const Engine engine(exchange, "engine", {{"DSE_MARKETS", "night"}});
  ASSERT_TRUE(engine.ready()) << engine.process->standard_error();
  // A day of `night` is six seconds.
  EXPECT_TRUE(eventually([&] { return engine.metric("dse_engine_snapshots_total") >= 1; },
                         std::chrono::seconds(30)));
  const auto kept = list_snapshots(exchange.scratch.directory() / "engine" / "snapshots");
  ASSERT_FALSE(kept.empty());
  EXPECT_GT(kept.back(), 0U);
  engine.stop();
}

TEST(EngineProcess, AMarketHasOneEngine) {
  Exchange exchange;
  const Engine main(exchange, "engine-main", {{"DSE_MARKETS", "main"}});
  const Engine night(exchange, "engine-night", {{"DSE_MARKETS", "night"}});
  ASSERT_TRUE(main.ready()) << main.process->standard_error();
  ASSERT_TRUE(night.ready()) << night.process->standard_error();

  // Each takes the orders of its own market only.
  ASSERT_TRUE(connected(exchange, 1));
  ASSERT_TRUE(connected(exchange, 2));
  exchange.send(1, Exchange::order(1, wire::Side::BUY));
  const auto reports = exchange.next_reports(1, 1);
  ASSERT_EQ(reports.size(), 1U);
  EXPECT_EQ(reports[0].market_id(), 1);
  EXPECT_EQ(exchange.orders[0].matched(), 1);
  EXPECT_EQ(exchange.orders[1].matched(), 1);

  // A third, told to own both, does not start, and says who has the market.
  const Engine both(exchange, "engine-both", {{"DSE_MARKETS", "night,main"}});
  EXPECT_EQ(both.process->wait_for_exit(std::chrono::seconds(40)), 2);
  EXPECT_THAT(
      both.process->standard_error(),
      ::testing::AnyOf(HasSubstr("market main (1) is owned by the engine on node engine-main"),
                       HasSubstr("market night (2) is owned by the engine on node engine-night")));
  // The two that run are not disturbed by it.
  EXPECT_THAT(main.health(), HasSubstr("200"));
  main.stop();
  night.stop();
}

TEST(EngineProcess, OfTwoThatStartTogetherForOneMarketOneGivesWay) {
  Exchange exchange;
  const Engine one(exchange, "engine-one", {{"DSE_MARKETS", "main"}});
  const Engine two(exchange, "engine-two", {{"DSE_MARKETS", "main"}});
  // One of them is ready; the other has exited with status 2.
  ASSERT_TRUE(
      eventually([&] { return one.health().starts_with("200") || two.health().starts_with("200"); },
                 std::chrono::seconds(40)));
  const Engine& winner = one.health().starts_with("200") ? one : two;
  const Engine& loser = &winner == &one ? two : one;
  EXPECT_EQ(loser.process->wait_for_exit(std::chrono::seconds(40)), 2)
      << loser.process->standard_error();
  EXPECT_THAT(loser.process->standard_error(), HasSubstr("market main (1) is owned by the engine"));
  EXPECT_THAT(winner.health(), HasSubstr("200"));
  winner.stop();
}

TEST(EngineProcess, WithoutReferenceDataItWaitsAndStopsWhenTold) {
  Exchange exchange;
  // A market the data service does not have.
  const Engine engine(exchange, "engine", {{"DSE_MARKETS", "nowhere"}});
  ASSERT_TRUE(eventually([&] { return engine.health().starts_with("503"); }));
  std::this_thread::sleep_for(std::chrono::seconds(2));
  EXPECT_THAT(engine.health(), HasSubstr("starting: reference data"));
  engine.stop();
}

}  // namespace
}  // namespace dse::engine
