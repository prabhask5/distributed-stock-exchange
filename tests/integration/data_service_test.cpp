#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <csignal>
#include <format>
#include <fstream>
#include <map>
#include <set>

#include "dds_loopback.hpp"
#include "dse/common/http.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "dse/data/reference.hpp"
#include "dse/data/rpc.hpp"
#include "dse/dds/topics.hpp"
#include "process.hpp"
#include "support.hpp"

// Spec 06 on real Fast DDS. Reference data reaches whoever joins, whenever.
// An engine gets the prices it starts from. The process does both, from the
// database it finds or seeds.

namespace dse::data {
namespace {

using dse::test::collect;
using dse::test::DdsLoopback;
using dse::test::eventually;
using test::Scratch;
using ::testing::HasSubstr;

/// Markets 1 and 2, with `count` instruments S000, S001, … in market 1 and one in market 2.
Seed many_instruments(int count) {
  Seed seed;
  seed.markets.push_back({.market_id = 1, .name = "main"});
  seed.markets.push_back({.market_id = 2,
                          .name = "night",
                          .schedule_kind = "real",
                          .closed_seconds = 100,
                          .pre_open_seconds = 20,
                          .continuous_seconds = 300,
                          .closing_call_seconds = 30,
                          .closing_cutoff_seconds = 10,
                          .max_gtc_days = 5,
                          .holidays = {2026'12'25, 2027'01'01}});
  for (int i = 0; i < count; ++i) {
    seed.instruments.push_back({.symbol = std::format("S{:03}", i),
                                .market_id = 1,
                                .display_name = std::format("Example {}", i),
                                .sector = "Technology",
                                .reference_price = 100'000 + (i * 100),
                                .volatility = 3000});
  }
  seed.instruments.push_back({.symbol = "NIGHT",
                              .market_id = 2,
                              .display_name = "Night Example",
                              .sector = "Energy",
                              .tier = 2,
                              .round_lot = 10,
                              .reference_price = 5'125,
                              .volatility = 7000,
                              .tick_table = {{0, 25}, {10'000, 500}}});
  return seed;
}

TEST(ReferenceData, ARecordCarriesEveryFieldOfItsMarketOrInstrument) {
  const Seed seed = many_instruments(1);
  const wire::ReferenceRecord market = to_wire(seed.markets[1], 1);
  EXPECT_EQ(market.kind(), wire::ReferenceKind::MARKET_RECORD);
  EXPECT_STREQ(market.id().c_str(), "2");
  EXPECT_EQ(market.revision(), 1U);
  const wire::Market& night = market.body().market();
  EXPECT_EQ(night.market_id(), 2);
  EXPECT_STREQ(night.name().c_str(), "night");
  EXPECT_EQ(night.max_gtc_days(), 5U);
  EXPECT_EQ(night.instruments(), 1U);
  EXPECT_EQ(night.schedule().kind(), wire::ScheduleKind::REAL);
  EXPECT_EQ(night.schedule().closed_seconds(), 100U);
  EXPECT_EQ(night.schedule().pre_open_seconds(), 20U);
  EXPECT_EQ(night.schedule().continuous_seconds(), 300U);
  EXPECT_EQ(night.schedule().closing_call_seconds(), 30U);
  EXPECT_EQ(night.schedule().closing_cutoff_seconds(), 10U);
  ASSERT_EQ(night.schedule().holidays().size(), 2U);
  EXPECT_EQ(night.schedule().holidays()[0], 2026'12'25U);
  const wire::ReferenceRecord main_record = to_wire(seed.markets[0], 40);
  EXPECT_EQ(main_record.body().market().schedule().kind(), wire::ScheduleKind::COMPRESSED);

  SeedInstrument changed = seed.instruments[1];
  changed.revision = 4;
  const wire::ReferenceRecord record = to_wire(changed);
  EXPECT_EQ(record.kind(), wire::ReferenceKind::INSTRUMENT_RECORD);
  EXPECT_STREQ(record.id().c_str(), "NIGHT");
  EXPECT_EQ(record.revision(), 4U);
  const wire::Instrument& instrument = record.body().instrument();
  EXPECT_STREQ(instrument.symbol().c_str(), "NIGHT");
  EXPECT_EQ(instrument.market_id(), 2);
  EXPECT_STREQ(instrument.display_name().c_str(), "Night Example");
  EXPECT_STREQ(instrument.sector().c_str(), "Energy");
  EXPECT_EQ(instrument.tier(), 2);
  EXPECT_EQ(instrument.round_lot(), 10U);
  EXPECT_EQ(instrument.reference_price(), 5'125);
  ASSERT_EQ(instrument.tick_table().size(), 2U);
  EXPECT_EQ(instrument.tick_table()[1].from_price(), 10'000);
  EXPECT_EQ(instrument.tick_table()[1].tick(), 500);

  // An instrument without a tick table of its own is published with the exchange's.
  const wire::ReferenceRecord plain_record = to_wire(seed.instruments[0]);
  const wire::Instrument& plain = plain_record.body().instrument();
  ASSERT_EQ(plain.tick_table().size(), 2U);
  EXPECT_EQ(plain.tick_table()[0].from_price(), 0);
  EXPECT_EQ(plain.tick_table()[0].tick(), 1);
  EXPECT_EQ(plain.tick_table()[1].from_price(), 10'000);
  EXPECT_EQ(plain.tick_table()[1].tick(), 100);
}

TEST(ReferenceData, EveryRecordReachesAParticipantThatJoinsAfterItWasPublished) {
  const DdsLoopback loopback;
  const auto service = loopback.join("data-service");
  auto writer = service->writer(dds::kReference).value();
  const Seed seed = many_instruments(40);
  EXPECT_EQ(publish_reference_data(writer, seed), 43U);

  // A gateway that starts later still gets all of it: the topic keeps each record's last sample.
  const auto gateway = loopback.join("gateway");
  auto reader = gateway->reader(dds::kReference).value();
  std::set<std::string> markets;
  std::set<std::string> instruments;
  for (const wire::ReferenceRecord& record : collect(reader, 43)) {
    (record.kind() == wire::ReferenceKind::MARKET_RECORD ? markets : instruments)
        .insert(record.id().c_str());
  }
  EXPECT_EQ(markets, (std::set<std::string>{"1", "2"}));
  EXPECT_EQ(instruments.size(), 41U);
  EXPECT_TRUE(instruments.contains("S039"));

  // A changed record replaces its old sample: one more arrives, with the new revision.
  SeedInstrument changed = seed.instruments[0];
  changed.reference_price = 123'400;
  changed.revision = 2;
  ASSERT_TRUE(writer.write(to_wire(changed)));
  const auto again = collect(reader, 1);
  ASSERT_EQ(again.size(), 1U);
  EXPECT_STREQ(again[0].id().c_str(), "S000");
  EXPECT_EQ(again[0].revision(), 2U);
  EXPECT_EQ(again[0].body().instrument().reference_price(), 123'400);
}

/// A data service's store and RPC server, and an engine that asks it.
struct Exchange {
  explicit Exchange(int instruments)
      : store(std::move(*Store::open(scratch.file()))),
        service(loopback.join("data-service")),
        engine(loopback.join("engine")) {
    const Seed seed = many_instruments(instruments);
    EXPECT_TRUE(store->write_now(
        [&seed](Database& database) { return load_seed(database, seed).transform([](bool) {}); }));
    server = RpcServer::create(*service, *store, 3).value();
    const std::vector<std::string> partition{dds::shard_partition(3)};
    requests = engine->writer(dds::kRpcRequests, partition.front()).value();
    replies = engine->reader(dds::kRpcReplies, partition).value();
    if (!eventually([&] {
          return server->askers() == 1 && server->listeners() == 1 && requests.matched() == 1 &&
                 replies.matched() == 1;
        })) {
      throw std::runtime_error("the engine and the data service did not match");
    }
  }

  wire::ServiceReply ask(const wire::ServiceRequest& request) {
    EXPECT_TRUE(requests.write(request));
    wire::ServiceReply reply;
    bool answered = false;
    EXPECT_TRUE(eventually([&] {
      server->poll();
      replies.take([&](const wire::ServiceReply& got) {
        reply = got;
        answered = true;
      });
      return answered;
    }));
    return reply;
  }

  static wire::ServiceRequest last_prices(std::uint16_t market, const std::string& after,
                                          std::uint64_t correlation) {
    wire::LastPricesRequest body;
    body.market_id(market);
    body.after_symbol(after);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(correlation);
    request.body().last_prices(body);
    return request;
  }

  Scratch scratch;
  DdsLoopback loopback;
  std::unique_ptr<Store> store;
  std::unique_ptr<dds::Participant> service;
  std::unique_ptr<dds::Participant> engine;
  std::unique_ptr<RpcServer> server;
  dds::Writer<wire::ServiceRequest> requests;
  dds::Reader<wire::ServiceReply> replies;
};

TEST(Rpc, AnEngineGetsItsMarketsPricesInPagesBySymbol) {
  Exchange exchange(70);
  const wire::ServiceReply first = exchange.ask(Exchange::last_prices(1, "", 501));
  EXPECT_EQ(first.protocol_version(), wire::PROTOCOL_VERSION);
  EXPECT_EQ(first.requester_id(), 77U);
  EXPECT_EQ(first.correlation_id(), 501U);
  ASSERT_EQ(first.status(), wire::RpcStatus::RPC_OK);
  const wire::LastPricesPage& page = first.body().last_prices();
  ASSERT_EQ(page.prices().size(), 64U);
  EXPECT_FALSE(page.last_page());
  EXPECT_STREQ(page.prices()[0].symbol().c_str(), "S000");
  EXPECT_EQ(page.prices()[0].previous_close(), 100'000) << "its reference price until it trades";
  EXPECT_EQ(page.prices()[0].last(), 0) << "no trade yet";
  EXPECT_STREQ(page.prices()[63].symbol().c_str(), "S063");

  const wire::ServiceReply second = exchange.ask(Exchange::last_prices(1, "S063", 502));
  ASSERT_EQ(second.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(second.body().last_prices().prices().size(), 6U);
  EXPECT_TRUE(second.body().last_prices().last_page());
  EXPECT_STREQ(second.body().last_prices().prices()[5].symbol().c_str(), "S069");
  EXPECT_EQ(second.body().last_prices().prices()[5].previous_close(), 106'900);

  // The other market's symbols are its own; past the last symbol there is an empty last page.
  const wire::ServiceReply night = exchange.ask(Exchange::last_prices(2, "", 503));
  ASSERT_EQ(night.body().last_prices().prices().size(), 1U);
  EXPECT_STREQ(night.body().last_prices().prices()[0].symbol().c_str(), "NIGHT");
  EXPECT_TRUE(night.body().last_prices().last_page());
  const wire::ServiceReply past = exchange.ask(Exchange::last_prices(1, "S069", 504));
  EXPECT_EQ(past.status(), wire::RpcStatus::RPC_OK);
  EXPECT_TRUE(past.body().last_prices().prices().empty());
  EXPECT_TRUE(past.body().last_prices().last_page());
}

TEST(Rpc, OnceASymbolHasMarketDataItsPricesAreWhatThatLastSaid) {
  Exchange exchange(3);
  ASSERT_TRUE(exchange.store->write_now([](Database& database) -> std::expected<void, std::string> {
    auto ledger = Ledger::on(database);
    if (!ledger) {
      return std::unexpected(ledger.error());
    }
    return ledger->apply(Prices{.market_id = 1,
                                .stream_seq = 8,
                                .symbol = "S001",
                                .time = 50,
                                .last = 101'500,
                                .previous_close = 100'700});
  }));
  const wire::ServiceReply reply = exchange.ask(Exchange::last_prices(1, "", 1));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  const auto& prices = reply.body().last_prices().prices();
  ASSERT_EQ(prices.size(), 3U);
  EXPECT_EQ(prices[0].last(), 0) << "S000 has not traded";
  EXPECT_EQ(prices[0].previous_close(), 100'000);
  EXPECT_STREQ(prices[1].symbol().c_str(), "S001");
  EXPECT_EQ(prices[1].last(), 101'500);
  EXPECT_EQ(prices[1].previous_close(), 100'700);
}

TEST(Rpc, AMarketOfExactlyOnePageIsOneLastPage) {
  Exchange exchange(64);
  const wire::ServiceReply reply = exchange.ask(Exchange::last_prices(1, "", 1));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(reply.body().last_prices().prices().size(), 64U);
  EXPECT_TRUE(reply.body().last_prices().last_page());
}

TEST(Rpc, WhatCannotBeAnsweredIsAnsweredWithWhy) {
  Exchange exchange(2);
  const wire::ServiceReply unknown = exchange.ask(Exchange::last_prices(9, "", 601));
  EXPECT_EQ(unknown.status(), wire::RpcStatus::RPC_NOT_FOUND);
  EXPECT_EQ(unknown.correlation_id(), 601U);
  EXPECT_EQ(unknown.body()._d(), wire::RpcKind::LAST_PRICES) << "a body of the kind asked";

  wire::ServiceRequest old = Exchange::last_prices(1, "", 602);
  old.protocol_version(wire::PROTOCOL_VERSION + 1);
  const wire::ServiceReply mismatch = exchange.ask(old);
  EXPECT_EQ(mismatch.status(), wire::RpcStatus::RPC_VERSION_MISMATCH);
  EXPECT_EQ(mismatch.protocol_version(), wire::PROTOCOL_VERSION);
  EXPECT_TRUE(mismatch.body().last_prices().prices().empty());
  EXPECT_EQ(exchange.server->refused_replies(), 0U);
}

TEST(Rpc, TheSameRequestAgainGetsTheSameAnswer) {
  Exchange exchange(70);
  const wire::ServiceRequest request = Exchange::last_prices(1, "S010", 700);
  const wire::ServiceReply first = exchange.ask(request);
  const wire::ServiceReply again = exchange.ask(request);
  EXPECT_TRUE(first == again);
  EXPECT_EQ(first.body().last_prices().prices().size(), 59U);
}

// --- the process -------------------------------------------------------------------

/// `dse-data-service` running in a data directory of the test's, with a
/// discovery server of its own, and a gateway beside it on the same domain.
struct Running {
  explicit Running(const Scratch& scratch, std::map<std::string, std::string> settings = {})
      : health_port(dse::test::free_port()) {
    const std::string discovery = "127.0.0.1:" + std::to_string(dse::test::free_port());
    settings.try_emplace("DSE_DATA_DIR", scratch.directory().string());
    settings.try_emplace("DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed");
    settings.try_emplace("DSE_DISCOVERY_SERVER", discovery);
    settings.try_emplace("DSE_DISCOVERY", discovery);
    settings.try_emplace("DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(health_port));
    process = std::make_unique<dse::test::Process>(DSE_DATA_SERVICE_BINARY,
                                                   std::vector<std::string>{}, settings);
    dds::ParticipantOptions options;
    options.name = "gateway";
    options.discovery = {SocketAddress{
        .host = "127.0.0.1",
        .port = static_cast<std::uint16_t>(std::stoi(discovery.substr(discovery.find(':') + 1)))}};
    gateway = DdsLoopback::join(std::move(options));
  }

  [[nodiscard]] bool ready() const {
    return eventually([this] {
      const auto health =
          http_get({.host = "127.0.0.1", .port = health_port}, "/health", std::chrono::seconds(2));
      return health && health->status == 200;
    });
  }

  /// How many markets and instruments the service publishes.
  [[nodiscard]] std::pair<std::size_t, std::size_t> published(std::size_t expected) const {
    auto reader = gateway->reader(dds::kReference).value();
    std::size_t markets = 0;
    std::size_t instruments = 0;
    for (const wire::ReferenceRecord& record : collect(reader, expected)) {
      ++(record.kind() == wire::ReferenceKind::MARKET_RECORD ? markets : instruments);
    }
    return {markets, instruments};
  }

  void stop() const {
    process->send_signal(SIGTERM);
    EXPECT_EQ(process->wait_for_exit(std::chrono::seconds(20)), 0) << process->standard_error();
  }

  std::uint16_t health_port;
  std::unique_ptr<dse::test::Process> process;
  std::unique_ptr<dds::Participant> gateway;
};

TEST(DataServiceProcess, SeedsAnEmptyDatabasePublishesItAndAnswersAnEngine) {
  const Scratch scratch;
  const Running service(scratch);
  ASSERT_TRUE(service.ready()) << service.process->standard_error();
  EXPECT_TRUE(std::filesystem::exists(scratch.file("dse.db")));
  EXPECT_EQ(service.published(27), (std::pair<std::size_t, std::size_t>{3, 24}));

  // The engine of market 1 asks for the prices it starts from.
  const std::vector<std::string> partition{dds::shard_partition(0)};
  auto requests = service.gateway->writer(dds::kRpcRequests, partition.front()).value();
  auto replies = service.gateway->reader(dds::kRpcReplies, partition).value();
  ASSERT_TRUE(eventually([&] { return requests.matched() == 1 && replies.matched() == 1; }));
  ASSERT_TRUE(requests.write(Exchange::last_prices(1, "", 9)));
  const auto answer = collect(replies, 1);
  ASSERT_EQ(answer.size(), 1U);
  ASSERT_EQ(answer[0].status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(answer[0].body().last_prices().prices().size(), 8U);
  EXPECT_STREQ(answer[0].body().last_prices().prices()[0].symbol().c_str(), "DRAXL");
  EXPECT_EQ(answer[0].body().last_prices().prices()[0].previous_close(), 8'725'000);

  service.stop();
  EXPECT_THAT(service.process->standard_output(), HasSubstr("3 markets, 24 instruments"));
  EXPECT_THAT(service.process->standard_output(), HasSubstr("published 27 reference records"));
  EXPECT_EQ(service.process->standard_error(), "");
}

TEST(DataServiceProcess, KeepsItsDatabaseAcrossRestartsUnlessToldToReset) {
  const Scratch scratch;
  {
    const Running first(scratch);
    ASSERT_TRUE(first.ready()) << first.process->standard_error();
    first.stop();
  }
  // What an operator added is still there after a restart: the seed is not loaded again.
  {
    Database database = std::move(*Database::open(scratch.file("dse.db")));
    ASSERT_TRUE(database.execute(
        "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
        " reference_price, volatility) VALUES ('ADDED', 1, 'Added Example', 'Energy', 1, 100,"
        " 120000, 2000)"));
  }
  {
    const Running second(scratch);
    ASSERT_TRUE(second.ready()) << second.process->standard_error();
    EXPECT_EQ(second.published(28), (std::pair<std::size_t, std::size_t>{3, 25}));
    second.stop();
  }
  // DSE_SEED=reset starts over from the seed.
  {
    const Running third(scratch, {{"DSE_SEED", "reset"}});
    ASSERT_TRUE(third.ready()) << third.process->standard_error();
    EXPECT_EQ(third.published(27), (std::pair<std::size_t, std::size_t>{3, 24}));
    third.stop();
    EXPECT_THAT(third.process->standard_output(), HasSubstr("starting from an empty database"));
  }
}

TEST(DataServiceProcess, AnEmptyDatabaseWithoutAUsableSeedDoesNotStart) {
  const Scratch scratch;
  const Scratch seeds;
  std::ofstream(seeds.directory() / "bad.toml") << "[[market]]\nid = 1\nname = \"main\"\n"
                                                   "[[instrument]]\nsymbol = \"abc\"\n";
  const Running service(scratch, {{"DSE_SEED_DIR", seeds.directory().string()}});
  EXPECT_EQ(service.process->wait_for_exit(std::chrono::seconds(20)), 1);
  const std::string errors = service.process->standard_error();
  EXPECT_THAT(errors, HasSubstr("dse-data-service: the database has no reference data and the "
                                "seed cannot be used:"));
  EXPECT_THAT(errors, HasSubstr("bad.toml: instrument abc: a symbol is capital letters"));
  EXPECT_THAT(errors, HasSubstr("bad.toml: instrument abc: market must be"));

  const Scratch other;
  const Running missing(other, {{"DSE_SEED_DIR", "/nonexistent/seed"}});
  EXPECT_EQ(missing.process->wait_for_exit(std::chrono::seconds(20)), 1);
  EXPECT_THAT(missing.process->standard_error(), HasSubstr("cannot read the seed directory"));
}

TEST(DataServiceProcess, ADataDirectoryItCannotUseIsARunTimeFailure) {
  const Scratch scratch;
  std::ofstream(scratch.directory() / "file") << "not a directory";
  const Running service(scratch, {{"DSE_DATA_DIR", (scratch.directory() / "file" / "x").string()}});
  EXPECT_EQ(service.process->wait_for_exit(std::chrono::seconds(20)), 1);
  EXPECT_THAT(service.process->standard_error(), HasSubstr("cannot create the data directory"));
}

}  // namespace
}  // namespace dse::data
