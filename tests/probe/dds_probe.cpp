// dse-dds-probe: a stand-in for the three services on the DDS domain, for the
// tests that need real processes on real networks before the services exist
// to play the part: discovery on Docker networks (tests/deploy) and one build
// talking to another (tests/compat). Configured like a service (§ Topology).
//
//   dse-dds-probe server               run the discovery server of DSE_DISCOVERY_SERVER
//   dse-dds-probe publish              write a sample on every topic five times a second
//   dse-dds-probe subscribe <seconds>  exit 0 once a sample of every topic has arrived
//   dse-dds-probe flood                write execution reports, some ten thousand a second
//   dse-dds-probe drink                take execution reports; says `heard` at the first
//
// publish, flood, drink and server run until SIGTERM.

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <format>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "dse/common/config.hpp"
#include "dse/dds/bundle.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/report_rows.hpp"

namespace dse {
namespace {

constexpr std::uint16_t kMarket = 1;
constexpr std::uint64_t kGateway = 7;
constexpr std::uint64_t kOtherGateway = 8;
constexpr std::chrono::milliseconds kPublishInterval{200};
constexpr std::uint64_t kFloodBatch = 20;

volatile std::sig_atomic_t g_stop = 0;

void on_signal(int /*signal*/) { g_stop = 1; }

void say(std::string_view text) {
  std::fputs(std::format("{}\n", text).c_str(), stdout);
  std::fflush(stdout);
}

int fail(std::string_view text) {
  std::fputs(std::format("dse-dds-probe: {}\n", text).c_str(), stderr);
  return 1;
}

wire::ExecutionReport report(std::uint64_t gateway, std::uint64_t count) {
  wire::ExecutionReport made;
  made.market_id(kMarket);
  made.gateway_id(gateway);
  made.stream_seq(count);
  made.symbol("ACME");
  return made;
}

wire::MarketDataUpdate market_data(std::uint64_t count) {
  wire::TradePrint trade;
  trade.trade_id(count);
  trade.price(1'234'500);
  trade.quantity(100);
  wire::MarketDataUpdate made;
  made.market_id(kMarket);
  made.stream_seq(count);
  made.symbol("ACME");
  made.body().trade(trade);
  return made;
}

int run_server(const Config& config) {
  const auto options = dds::DiscoveryServerOptions::from(config);
  if (!options) {
    return fail("DSE_DISCOVERY_SERVER is off");
  }
  const auto server = dds::DiscoveryServer::start(*options);
  if (!server) {
    return fail(server.error());
  }
  say(std::format("discovery server on {}", to_string(options->listen)));
  while (g_stop == 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  return 0;
}

int run_publish(dds::Participant& participant) {
  const std::string market = dds::market_partition(kMarket);
  const std::string shard = dds::shard_partition(0);
  auto orders = participant.writer(dds::kOrders, market).value();
  auto reports = participant.writer(dds::kExecutionReports, market).value();
  auto updates = participant.writer(dds::kMarketData, market).value();
  dds::Bundler<wire::ExecutionReportPubSubType> report_bundles;
  report_bundles.writes_to(participant.writer(dds::kExecutionBundles, market).value());
  dds::Bundler<wire::MarketDataUpdatePubSubType> update_bundles;
  update_bundles.writes_to(participant.writer(dds::kMarketDataBundles, market).value());
  dds::Bundler<wire::OrderRequestPubSubType> order_bundles;
  order_bundles.writes_to(participant.writer(dds::kOrderBundles, market).value());
  auto snapshots = participant.writer(dds::kSnapshots, market).value();
  auto retransmit_requests = participant.writer(dds::kRetransmitRequests, market).value();
  auto retransmit_replies = participant.writer(dds::kRetransmitReplies, market).value();
  auto engine_status = participant.writer(dds::kEngineStatus).value();
  auto node_status = participant.writer(dds::kNodeStatus).value();
  auto reference = participant.writer(dds::kReference).value();
  auto rpc_requests = participant.writer(dds::kRpcRequests, shard).value();
  auto rpc_replies = participant.writer(dds::kRpcReplies, shard).value();
  auto account_events = participant.writer(dds::kAccountEvents, shard).value();
  auto relayed = participant.writer(dds::kRelay, dds::gateway_partition(kGateway)).value();
  auto copied = participant.writer(dds::kCopies, shard).value();
  auto times = participant.writer(dds::kGatewayTimes).value();
  auto firms = participant.writer(dds::kFirms).value();
  auto results = participant.writer(dds::kResults).value();
  auto floor = participant.writer(dds::kFloor).value();
  auto news_asked = participant.writer(dds::kNewsAsked).value();
  auto news = participant.writer(dds::kNews).value();
  auto said = participant.writer(dds::kSaid).value();
  auto companies = participant.writer(dds::kCompanies).value();
  auto races = participant.writer(dds::kRaces).value();
  auto quoting = participant.writer(dds::kQuoting).value();
  auto closed_firms = participant.writer(dds::kClosedFirms).value();
  auto records = participant.writer(dds::kRecords).value();
  auto days = participant.writer(dds::kDays).value();
  auto pauses = participant.writer(dds::kWholePause).value();
  auto fortunes = participant.writer(dds::kFortunes).value();
  auto exchange_days = participant.writer(dds::kExchangeDays).value();
  auto margin_calls = participant.writer(dds::kMarginCalls).value();
  say("publishing");

  for (std::uint64_t count = 1; g_stop == 0; ++count) {
    bool written = true;

    wire::OrderRequest order;
    order.protocol_version(wire::PROTOCOL_VERSION);
    order.market_id(kMarket);
    order.gateway_id(kGateway);
    order.gateway_seq(count);
    order.body().new_order(wire::OrderNew{});
    written = orders.write(order) && written;

    // A subscriber filters on its gateway: the other gateway's reports must not reach it.
    written = reports.write(report(kOtherGateway, count)) && written;
    written = reports.write(report(kGateway, count)) && written;
    written = updates.write(market_data(count)) && written;
    written = report_bundles.add(report(kOtherGateway, count)) == 0 && written;
    written = report_bundles.add(report(kGateway, count)) == 0 && written;
    written = report_bundles.flush() == 0 && written;
    written = update_bundles.add(market_data(count)) == 0 && written;
    written = update_bundles.flush() == 0 && written;
    written = order_bundles.add(order) == 0 && written;
    written = order_bundles.flush() == 0 && written;

    wire::BookSnapshot snapshot;
    snapshot.market_id(kMarket);
    snapshot.symbol("ACME");
    snapshot.snapshot_id(count);
    snapshot.chunk_count(1);
    written = snapshots.write(snapshot) && written;

    wire::RetransmitRequest retransmit_request;
    retransmit_request.protocol_version(wire::PROTOCOL_VERSION);
    retransmit_request.market_id(kMarket);
    retransmit_request.request_id(count);
    written = retransmit_requests.write(retransmit_request) && written;

    wire::RetransmitReply retransmit_reply;
    retransmit_reply.protocol_version(wire::PROTOCOL_VERSION);
    retransmit_reply.market_id(kMarket);
    retransmit_reply.request_id(count);
    retransmit_reply.body().update(market_data(count));
    written = retransmit_replies.write(retransmit_reply) && written;

    wire::EngineStatus status;
    status.engine_id(1);
    status.protocol_version(wire::PROTOCOL_VERSION);
    status.node_name("probe");
    status.health(wire::EngineHealth::ENGINE_READY);
    written = engine_status.write(status) && written;

    wire::NodeStatus node;
    node.node_id(1);
    node.protocol_version(wire::PROTOCOL_VERSION);
    node.kind(wire::NodeKind::NODE_GATEWAY);
    node.node_name("probe");
    node.health(wire::NodeHealth::NODE_READY);
    node.messages(count);
    written = node_status.write(node) && written;

    wire::Instrument instrument;
    instrument.symbol("ACME");
    wire::ReferenceRecord record;
    record.kind(wire::ReferenceKind::INSTRUMENT_RECORD);
    record.id("ACME");
    record.revision(static_cast<std::uint32_t>(count));
    record.body().instrument(instrument);
    written = reference.write(record) && written;

    wire::ServiceRequest rpc_request;
    rpc_request.protocol_version(wire::PROTOCOL_VERSION);
    rpc_request.correlation_id(count);
    rpc_request.body().order_status(wire::OrderStatusRequest{});
    written = rpc_requests.write(rpc_request) && written;

    // A full page: a reply that only arrives if fragmentation works on this network.
    wire::OrderStatusPage page;
    for (std::uint64_t row = 1; row <= wire::RPC_PAGE_ROWS; ++row) {
      dds::put_report(page.orders(), page.more(), report(kGateway, row));
    }
    wire::ServiceReply rpc_reply;
    rpc_reply.protocol_version(wire::PROTOCOL_VERSION);
    rpc_reply.correlation_id(count);
    rpc_reply.body().order_status(page);
    written = rpc_replies.write(rpc_reply) && written;

    wire::AccountEvent event;
    event.kind(wire::AccountEventKind::ACCOUNT_CREDITED);
    event.account_id(1);
    event.amount(static_cast<std::int64_t>(count));
    written = account_events.write(event) && written;

    wire::RelayMessage relay;
    relay.protocol_version(wire::PROTOCOL_VERSION);
    relay.from_gateway(kOtherGateway);
    relay.to_gateway(kGateway);
    relay.relay_seq(count);
    relay.body().report(dds::row_of(report(kOtherGateway, count)));
    relay.more(dds::more_of(report(kOtherGateway, count)));
    written = relayed.write(relay) && written;

    // As much of a database as goes in one message: many datagrams.
    wire::CopyChange change;
    change.seq(count);
    change.parts(1);
    change.bytes().assign(wire::COPY_BYTES, 1);
    wire::CopyMessage copy;
    copy.protocol_version(wire::PROTOCOL_VERSION);
    copy.from_copy(1);
    copy.body().change(change);
    written = copied.write(copy) && written;

    wire::GatewayTimes timed;
    timed.gateway_id(kGateway);
    timed.engines().emplace_back().engine_id(1);
    written = times.write(timed) && written;

    wire::FirmFigures figures;
    figures.account_id(1);
    figures.minutes().assign(wire::FIRM_MINUTES, 1);
    written = firms.write(figures) && written;
    wire::ResultChunk results_now;
    results_now.rows().resize(wire::RESULT_ROWS);
    written = results.write(results_now) && written;
    wire::FloorSecond second;
    second.cells().resize(wire::FLOOR_CELLS);
    written = floor.write(second) && written;
    // The longest of each: a reader that takes less would drop it.
    wire::Headline headline;
    headline.id(count);
    headline.effects().resize(wire::HEADLINE_EFFECTS);
    written = news_asked.write(headline) && written;
    written = news.write(headline) && written;
    wire::Said remark;
    remark.account_id(count);
    written = said.write(remark) && written;
    wire::Company company;
    company.symbol("QUILO");
    company.shares(871'000'000);
    written = companies.write(company) && written;
    wire::RaceRun race;
    race.symbol("QUILO");
    race.runners().resize(wire::RACE_RUNNERS);
    written = races.write(race) && written;
    wire::Quoting lead;
    lead.symbol("QUILO");
    lead.present_bp(9'950);
    written = quoting.write(lead) && written;
    wire::ClosedFirms closed;
    closed.firms().resize(wire::CLOSED_FIRMS);
    written = closed_firms.write(closed) && written;
    wire::RecordSet most;
    most.record(1);
    most.value(1204);
    written = records.write(most) && written;
    wire::DayReport day;
    day.best().resize(wire::DAY_ROWS);
    day.down().resize(wire::DAY_ROWS);
    written = days.write(day) && written;
    wire::WholePause pause;
    pause.level(1);
    written = pauses.write(pause) && written;
    wire::Fortune fortune;
    fortune.account_id(7);
    fortune.days().resize(wire::FORTUNE_POINTS);
    written = fortunes.write(fortune) && written;
    wire::ExchangeDays all_days;
    all_days.days().resize(wire::FORTUNE_POINTS);
    written = exchange_days.write(all_days) && written;
    wire::MarginCall call;
    call.account_id(7);
    written = margin_calls.write(call) && written;

    if (!written && orders.matched() > 0) {
      say("a write was refused");
    }
    std::this_thread::sleep_for(kPublishInterval);
  }
  return 0;
}

int run_flood(dds::Participant& participant) {
  auto reports = participant.writer(dds::kExecutionReports, dds::market_partition(kMarket)).value();
  say("flooding");
  for (std::uint64_t count = 1; g_stop == 0; ++count) {
    // The oldest gives way when a reader is behind, or gone: nothing here waits for one.
    [[maybe_unused]] const bool written = reports.write(report(kGateway, count));
    // Without a pause the writer is locked nearly all the time, and what a new reader asks to be
    // sent again is not sent before it has left the history: the reader waits for as long as the
    // flood goes on. An engine that is this busy has moments between its batches.
    if (count % kFloodBatch == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  return 0;
}

int run_drink(dds::Participant& participant) {
  const std::vector<std::string> market{dds::market_partition(kMarket)};
  auto reports = participant.reader(dds::kExecutionReports, market).value();
  bool heard = false;
  while (g_stop == 0) {
    const std::size_t taken = reports.take([](const wire::ExecutionReport& /*report*/) {});
    if (taken > 0 && !heard) {
      heard = true;
      say("heard");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return 0;
}

/// One topic of the subscriber: its reader and whether a valid sample has come.
struct Expectation {
  std::string_view topic;
  bool met = false;
  std::string problem;
};

/// `unwritten`: the topics the other build does not have.
int run_subscribe(dds::Participant& participant, std::chrono::seconds timeout,
                  std::span<const std::string_view> unwritten) {
  const std::vector<std::string> market{dds::market_partition(kMarket)};
  const std::vector<std::string> shard{dds::shard_partition(0)};
  const dds::ContentFilter mine = dds::gateway_filter(kGateway);
  auto orders = participant.reader(dds::kOrders, market).value();
  auto reports = participant.reader(dds::kExecutionReports, market, &mine).value();
  auto updates = participant.reader(dds::kMarketData, market).value();
  dds::BundleReader<wire::ExecutionReportPubSubType> report_bundles{
      participant.reader(dds::kExecutionBundles, market, &mine).value()};
  dds::BundleReader<wire::MarketDataUpdatePubSubType> update_bundles{
      participant.reader(dds::kMarketDataBundles, market).value()};
  dds::BundleReader<wire::OrderRequestPubSubType> order_bundles{
      participant.reader(dds::kOrderBundles, market).value()};
  auto snapshots = participant.reader(dds::kSnapshots, market).value();
  auto retransmit_requests = participant.reader(dds::kRetransmitRequests, market).value();
  auto retransmit_replies = participant.reader(dds::kRetransmitReplies, market).value();
  auto engine_status = participant.reader(dds::kEngineStatus).value();
  auto node_status = participant.reader(dds::kNodeStatus).value();
  auto reference = participant.reader(dds::kReference).value();
  auto rpc_requests = participant.reader(dds::kRpcRequests, shard).value();
  auto rpc_replies = participant.reader(dds::kRpcReplies, shard).value();
  auto account_events = participant.reader(dds::kAccountEvents, shard).value();
  const std::vector<std::string> own{dds::gateway_partition(kGateway)};
  auto relayed = participant.reader(dds::kRelay, own).value();
  auto copied = participant.reader(dds::kCopies, shard).value();
  auto times = participant.reader(dds::kGatewayTimes).value();
  auto firms = participant.reader(dds::kFirms).value();
  auto results = participant.reader(dds::kResults).value();
  auto floor = participant.reader(dds::kFloor).value();
  auto news_asked = participant.reader(dds::kNewsAsked).value();
  auto news = participant.reader(dds::kNews).value();
  auto said = participant.reader(dds::kSaid).value();
  auto companies = participant.reader(dds::kCompanies).value();
  auto races = participant.reader(dds::kRaces).value();
  auto quoting = participant.reader(dds::kQuoting).value();
  auto closed_firms = participant.reader(dds::kClosedFirms).value();
  auto records = participant.reader(dds::kRecords).value();
  auto days = participant.reader(dds::kDays).value();
  auto pauses = participant.reader(dds::kWholePause).value();
  auto fortunes = participant.reader(dds::kFortunes).value();
  auto exchange_days = participant.reader(dds::kExchangeDays).value();
  auto margin_calls = participant.reader(dds::kMarginCalls).value();

  std::vector<Expectation> expectations;
  expectations.reserve(dds::kAllTopics.size());
  for (const dds::TopicDescription* topic : dds::kAllTopics) {
    expectations.push_back(
        {.topic = topic->name, .met = std::ranges::contains(unwritten, topic->name)});
  }
  // Marks a topic met, or records what was wrong.
  const auto check = [&](const auto& topic, bool valid, std::string_view what) {
    Expectation& expectation =
        *std::ranges::find(expectations, topic.description.name, &Expectation::topic);
    if (!valid) {
      expectation.problem = what;
    } else if (!expectation.met) {
      expectation.met = true;
      say(std::format("received {}", expectation.topic));
    }
  };
  const auto version = [](std::uint32_t v) { return v == wire::PROTOCOL_VERSION; };

  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (g_stop == 0 && std::chrono::steady_clock::now() < deadline) {
    orders.take([&](const wire::OrderRequest& s) {
      check(dds::kOrders, version(s.protocol_version()) && s.market_id() == kMarket,
            "unexpected order");
    });
    reports.take([&](const wire::ExecutionReport& s) {
      check(dds::kExecutionReports, s.gateway_id() == kGateway,
            "another gateway's execution report");
    });
    updates.take([&](const wire::MarketDataUpdate& s) {
      check(dds::kMarketData, s.body()._d() == wire::MarketDataKind::TRADE_PRINT,
            "unexpected market data");
    });
    report_bundles.take([&](const wire::ExecutionReport& s) {
      check(dds::kExecutionBundles, s.gateway_id() == kGateway && s.symbol() == "ACME",
            "another gateway's execution report");
    });
    update_bundles.take([&](const wire::MarketDataUpdate& s) {
      check(dds::kMarketDataBundles, s.body()._d() == wire::MarketDataKind::TRADE_PRINT,
            "unexpected market data");
    });
    order_bundles.take([&](const wire::OrderRequest& s) {
      check(dds::kOrderBundles, version(s.protocol_version()) && s.market_id() == kMarket,
            "unexpected order");
    });
    snapshots.take([&](const wire::BookSnapshot& s) {
      check(dds::kSnapshots, s.chunk_count() == 1, "unexpected snapshot");
    });
    retransmit_requests.take([&](const wire::RetransmitRequest& s) {
      check(dds::kRetransmitRequests, version(s.protocol_version()),
            "unexpected retransmit request");
    });
    retransmit_replies.take([&](const wire::RetransmitReply& s) {
      check(dds::kRetransmitReplies, s.body()._d() == wire::RetransmitKind::MARKET_DATA_MESSAGE,
            "unexpected retransmit reply");
    });
    engine_status.take([&](const wire::EngineStatus& s) {
      check(dds::kEngineStatus, version(s.protocol_version()) && s.node_name() == "probe",
            "unexpected engine status");
    });
    node_status.take([&](const wire::NodeStatus& s) {
      check(dds::kNodeStatus, version(s.protocol_version()) && s.node_name() == "probe",
            "unexpected node status");
    });
    reference.take([&](const wire::ReferenceRecord& s) {
      check(dds::kReference, s.body()._d() == wire::ReferenceKind::INSTRUMENT_RECORD,
            "unexpected reference");
    });
    rpc_requests.take([&](const wire::ServiceRequest& s) {
      check(dds::kRpcRequests, version(s.protocol_version()), "unexpected service request");
    });
    rpc_replies.take([&](const wire::ServiceReply& s) {
      check(dds::kRpcReplies,
            s.body()._d() == wire::RpcKind::ORDER_STATUS &&
                s.body().order_status().orders().size() == wire::RPC_PAGE_ROWS,
            "incomplete service reply");
    });
    account_events.take([&](const wire::AccountEvent& s) {
      check(dds::kAccountEvents, s.kind() == wire::AccountEventKind::ACCOUNT_CREDITED,
            "unexpected account event");
    });
    relayed.take([&](const wire::RelayMessage& s) {
      check(dds::kRelay, version(s.protocol_version()) && s.to_gateway() == kGateway,
            "a message for another gateway");
    });
    copied.take([&](const wire::CopyMessage& s) {
      check(dds::kCopies,
            s.body()._d() == wire::CopyKind::COPY_CHANGE &&
                s.body().change().bytes().size() == wire::COPY_BYTES,
            "an incomplete change of a copy");
    });
    times.take([&](const wire::GatewayTimes& s) {
      check(dds::kGatewayTimes, s.gateway_id() == kGateway && s.engines().size() == 1,
            "unexpected times");
    });
    firms.take([&](const wire::FirmFigures& s) {
      check(dds::kFirms, s.account_id() == 1 && s.minutes().size() == wire::FIRM_MINUTES,
            "incomplete figures of a firm");
    });
    results.take([&](const wire::ResultChunk& s) {
      check(dds::kResults, s.rows().size() == wire::RESULT_ROWS, "an incomplete chunk of results");
    });
    floor.take([&](const wire::FloorSecond& s) {
      check(dds::kFloor, s.cells().size() == wire::FLOOR_CELLS,
            "an incomplete second of the floor");
    });
    news_asked.take([&](const wire::Headline& s) {
      check(dds::kNewsAsked, s.effects().size() == wire::HEADLINE_EFFECTS,
            "an incomplete headline");
    });
    news.take([&](const wire::Headline& s) {
      check(dds::kNews, s.effects().size() == wire::HEADLINE_EFFECTS, "an incomplete headline");
    });
    said.take(
        [&](const wire::Said& s) { check(dds::kSaid, s.account_id() != 0, "a remark of nobody"); });
    companies.take([&](const wire::Company& s) {
      check(dds::kCompanies, s.shares() == 871'000'000, "a company without its shares");
    });
    races.take([&](const wire::RaceRun& s) {
      check(dds::kRaces, s.runners().size() == wire::RACE_RUNNERS, "an incomplete race");
    });
    quoting.take([&](const wire::Quoting& s) {
      check(dds::kQuoting, s.present_bp() == 9'950, "another record of a lead market maker");
    });
    closed_firms.take([&](const wire::ClosedFirms& s) {
      check(dds::kClosedFirms, s.firms().size() == wire::CLOSED_FIRMS,
            "an incomplete list of closed firms");
    });
    records.take([&](const wire::RecordSet& s) {
      check(dds::kRecords, s.value() == 1204, "another record");
    });
    days.take([&](const wire::DayReport& s) {
      check(dds::kDays, s.down().size() == wire::DAY_ROWS, "an incomplete report of a day");
    });
    pauses.take([&](const wire::WholePause& s) {
      check(dds::kWholePause, s.level() == 1, "another pause");
    });
    fortunes.take([&](const wire::Fortune& s) {
      check(dds::kFortunes, s.days().size() == wire::FORTUNE_POINTS,
            "an incomplete line over time");
    });
    exchange_days.take([&](const wire::ExchangeDays& s) {
      check(dds::kExchangeDays, s.days().size() == wire::FORTUNE_POINTS,
            "an incomplete list of days");
    });
    margin_calls.take([&](const wire::MarginCall& s) {
      check(dds::kMarginCalls, s.account_id() == 7, "a margin call of another account");
    });

    bool done = true;
    for (const Expectation& expectation : expectations) {
      if (!expectation.problem.empty()) {
        return fail(std::format("{}: {}", expectation.topic, expectation.problem));
      }
      done = done && expectation.met;
    }
    if (done) {
      say("received every topic");
      return 0;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  for (const Expectation& expectation : expectations) {
    if (!expectation.met) {
      std::fputs(std::format("dse-dds-probe: nothing on {}\n", expectation.topic).c_str(), stderr);
    }
  }
  return 1;
}

int run(int argc, char** argv) {
  const std::vector<std::string_view> arguments(argv + 1, argv + argc);
  const std::string_view command = arguments.empty() ? std::string_view{} : arguments.front();
  unsigned seconds = 0;
  const bool subscribe =
      command == "subscribe" && arguments.size() >= 2 &&
      std::from_chars(arguments[1].data(), arguments[1].data() + arguments[1].size(), seconds).ec ==
          std::errc{};
  const bool alone = arguments.size() == 1 && (command == "server" || command == "publish" ||
                                               command == "flood" || command == "drink");
  if (!subscribe && !alone) {
    std::fputs(
        "usage: dse-dds-probe server | publish | flood | drink | subscribe <seconds> "
        "[<topic nobody writes>...]\n",
        stderr);
    return 2;
  }

  std::signal(SIGTERM, on_signal);
  std::signal(SIGINT, on_signal);
  // The data service's defaults, so that `server` has a discovery server to run.
  const auto loaded = load_config(Component::data_service, process_environment());
  if (!loaded) {
    for (const std::string& error : loaded.error()) {
      std::fputs(std::format("dse-dds-probe: {}\n", error).c_str(), stderr);
    }
    return 2;
  }
  if (command == "server") {
    return run_server(loaded->config);
  }
  const auto participant = dds::Participant::create(dds::ParticipantOptions::from(loaded->config));
  if (!participant) {
    return fail(participant.error());
  }
  if (command == "flood") {
    return run_flood(**participant);
  }
  if (command == "drink") {
    return run_drink(**participant);
  }
  return subscribe ? run_subscribe(**participant, std::chrono::seconds(seconds),
                                   std::span(arguments).subspan(2))
                   : run_publish(**participant);
}

}  // namespace
}  // namespace dse

int main(int argc, char** argv) { return dse::run(argc, argv); }
