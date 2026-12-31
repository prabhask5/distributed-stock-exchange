#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <set>

#include <map>
#include <random>
#include <string>
#include <vector>

#include "dds_loopback.hpp"
#include "dse/dds/bundle.hpp"
#include "dse/engine/publisher.hpp"

// § Messaging and § Matching engine on real Fast DDS: what the engine puts out reaches the
// gateway it is for and every reader of market data, numbered so that a gap
// shows, and a consumer that missed a range gets it again.

namespace dse::engine {
namespace {

using test::collect;
using test::DdsLoopback;
using test::eventually;
using ::testing::ElementsAre;

constexpr std::uint16_t kMarket = 3;

/// An engine's publisher with a gateway (7), another gateway (8) and a data service around it.
struct Exchange {
  explicit Exchange(std::size_t window = 1000, std::vector<Symbol> symbols = {})
      : engine(loopback.join("engine")),
        gateway(loopback.join("gateway-7")),
        other_gateway(loopback.join("gateway-8")),
        data_service(loopback.join("data-service")) {
    const std::array<Publisher::Market, 1> markets{
        Publisher::Market{.market_id = kMarket,
                          .retransmit_window = window,
                          .symbols = std::move(symbols),
                          .snapshot_interval = kInterval}};
    publisher = Publisher::create(*engine, markets, {&outputs}).value();
    const dds::ContentFilter mine = dds::gateway_filter(7);
    const dds::ContentFilter theirs = dds::gateway_filter(8);
    reports_7 = gateway->reader(dds::kExecutionReports, partition, &mine).value();
    reports_8 = other_gateway->reader(dds::kExecutionReports, partition, &theirs).value();
    all_reports = data_service->reader(dds::kExecutionReports, partition).value();
    market_data = data_service->reader(dds::kMarketData, partition).value();
    requests = gateway->writer(dds::kRetransmitRequests, partition.front()).value();
    replies = gateway->reader(dds::kRetransmitReplies, partition).value();
    snapshots = data_service->reader(dds::kSnapshots, partition).value();
    // Both ends of every pair: a writer sends nothing to a reader it has not matched yet.
    if (!eventually([&] {
          const Publisher::Readers readers = publisher->readers(kMarket);
          return readers.reports == 3 && readers.market_data == 1 && readers.replies == 1 &&
                 readers.snapshots == 1 && snapshots.matched() == 1 && reports_7.matched() == 1 &&
                 reports_8.matched() == 1 && all_reports.matched() == 1 &&
                 market_data.matched() == 1 && requests.matched() == 1 && replies.matched() == 1;
        })) {
      throw std::runtime_error("the exchange did not come together");
    }
  }

  /// What a market would put out for a fill between gateways 7 and 8: two reports, a print, a
  /// level.
  void put_out_a_fill(std::uint64_t trade_id) {
    Report passive;
    passive.gateway_id = 7;
    passive.trade_id = trade_id;
    Report active;
    active.gateway_id = 8;
    active.trade_id = trade_id;
    for (const OutputRecord& output : std::array<OutputRecord, 4>{{
             {.timestamp = 50, .market_id = kMarket, .body = passive},
             {.timestamp = 50, .market_id = kMarket, .body = active},
             {.timestamp = 50, .market_id = kMarket, .body = Trade{.trade_id = trade_id}},
             {.timestamp = 50, .market_id = kMarket, .body = LevelUpdate{}},
         }}) {
      ASSERT_TRUE(outputs.try_push(output));
    }
  }

  /// Asks for `first..last` and returns the replies up to the one that ends the answer.
  std::vector<wire::RetransmitReply> ask(wire::StreamKind stream, std::uint64_t first,
                                         std::uint64_t last, std::uint64_t request_id) {
    wire::RetransmitRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.market_id(kMarket);
    request.requester_id(700);
    request.request_id(request_id);
    request.stream(stream);
    request.first_seq(first);
    request.last_seq(last);
    request.gateway_id(7);
    EXPECT_TRUE(requests.write(request));
    std::vector<wire::RetransmitReply> answer;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    bool done = false;
    while (!done && std::chrono::steady_clock::now() < deadline) {
      publisher->poll();
      replies.take([&](const wire::RetransmitReply& reply) {
        answer.push_back(reply);
        done = done || reply.body()._d() == wire::RetransmitKind::RANGE_DONE ||
               reply.body()._d() == wire::RetransmitKind::OUT_OF_WINDOW;
      });
    }
    return answer;
  }

  DdsLoopback loopback;
  std::unique_ptr<dds::Participant> engine;
  std::unique_ptr<dds::Participant> gateway;
  std::unique_ptr<dds::Participant> other_gateway;
  std::unique_ptr<dds::Participant> data_service;
  std::vector<std::string> partition{dds::market_partition(kMarket)};
  SpscRing<OutputRecord> outputs{4096};
  std::unique_ptr<Publisher> publisher;
  dds::Reader<wire::ExecutionReport> reports_7;
  dds::Reader<wire::ExecutionReport> reports_8;
  dds::Reader<wire::ExecutionReport> all_reports;
  dds::Reader<wire::MarketDataUpdate> market_data;
  dds::Writer<wire::RetransmitRequest> requests;
  dds::Reader<wire::RetransmitReply> replies;
  dds::Reader<wire::BookSnapshot> snapshots;

  /// Every symbol's book once in a tenth of a second of the clock the tests hand over.
  static constexpr std::int64_t kInterval = 100'000'000;

  /// Puts out one level of a book, as a market would.
  void put_out_a_level(std::string_view symbol, Side side, Price price, Quantity quantity) {
    ASSERT_TRUE(outputs.try_push({.timestamp = 60,
                                  .market_id = kMarket,
                                  .body = LevelUpdate{.symbol = Symbol(symbol),
                                                      .price = price,
                                                      .quantity = quantity,
                                                      .order_count = 1,
                                                      .side = side}}));
  }
};

/// A book as a consumer builds it from snapshots and updates: price to quantity, bids negative.
using ConsumerBook = std::map<std::pair<wire::Side, std::int64_t>, std::int64_t>;

void apply(ConsumerBook& book, const wire::LevelChange& level) {
  if (level.quantity() == 0) {
    book.erase({level.side(), level.price()});
  } else {
    book[{level.side(), level.price()}] = level.quantity();
  }
}

// § Messaging, "Bundles": whoever reads bundles gets each message once in them, and once more one
// by one for as long as somebody is there who reads no bundles.
TEST(Publisher, WritesBundlesAndTheSameOneByOneWhileSomebodyReadsNoBundles) {
  Exchange exchange;  // whose readers are of a release before the bundles
  const auto newer = exchange.loopback.join("gateway-7, newer");
  const dds::ContentFilter mine = dds::gateway_filter(7);
  dds::BundleReader<wire::ExecutionReportPubSubType> reports{
      newer->reader(dds::kExecutionBundles, exchange.partition, &mine).value()};
  dds::BundleReader<wire::MarketDataUpdatePubSubType> market_data{
      newer->reader(dds::kMarketDataBundles, exchange.partition).value()};
  ASSERT_TRUE(eventually([&] {
    const Publisher::Readers readers = exchange.publisher->readers(kMarket);
    return readers.report_bundles == 1 && readers.market_data_bundles == 1 &&
           reports.reader().matched() == 1 && market_data.reader().matched() == 1;
  }));
  constexpr std::uint64_t kFills = 100;
  for (std::uint64_t fill = 1; fill <= kFills; ++fill) {
    exchange.put_out_a_fill(fill);
  }
  exchange.publisher->poll();
  std::vector<std::uint64_t> told;
  std::vector<std::uint64_t> seen;
  ASSERT_TRUE(eventually([&] {
    reports.take([&](const wire::ExecutionReport& report) {
      EXPECT_EQ(report.gateway_id(), 7U) << "another gateway's";
      told.push_back(report.stream_seq());
    });
    market_data.take(
        [&](const wire::MarketDataUpdate& update) { seen.push_back(update.stream_seq()); });
    return told.size() >= kFills && seen.size() >= 2 * kFills;
  }));
  std::vector<std::uint64_t> counted(2 * kFills);
  std::ranges::iota(counted, std::uint64_t{1});
  EXPECT_EQ(seen, counted);
  counted.resize(kFills);
  EXPECT_EQ(told, counted);
  EXPECT_EQ(reports.malformed() + market_data.malformed(), 0U);
  EXPECT_EQ(collect(exchange.reports_7, kFills).size(), kFills);
  EXPECT_EQ(collect(exchange.all_reports, 2 * kFills).size(), 2 * kFills);
  EXPECT_EQ(collect(exchange.market_data, 2 * kFills).size(), 2 * kFills);
  EXPECT_EQ(exchange.publisher->refused_writes(), 0U);
}

TEST(Publisher, EachGatewayGetsItsOwnReportsNumberedWithoutGapsAndMarketDataGoesToAll) {
  Exchange exchange;
  for (std::uint64_t trade = 1; trade <= 5; ++trade) {
    exchange.put_out_a_fill(trade);
  }
  EXPECT_EQ(exchange.publisher->poll(), 20U);
  EXPECT_EQ(exchange.publisher->refused_writes(), 0U);

  std::vector<std::uint64_t> stream_7;
  std::vector<std::uint64_t> market_seq_7;
  for (const wire::ExecutionReport& report : collect(exchange.reports_7, 5)) {
    EXPECT_EQ(report.gateway_id(), 7U);
    EXPECT_EQ(report.market_id(), kMarket);
    EXPECT_EQ(report.timestamp(), 50);
    stream_7.push_back(report.stream_seq());
    market_seq_7.push_back(report.market_seq());
  }
  EXPECT_THAT(stream_7, ElementsAre(1, 2, 3, 4, 5));
  // Every fourth output of the market is gateway 7's.
  EXPECT_THAT(market_seq_7, ElementsAre(1, 5, 9, 13, 17));

  std::vector<std::uint64_t> stream_8;
  for (const wire::ExecutionReport& report : collect(exchange.reports_8, 5)) {
    EXPECT_EQ(report.gateway_id(), 8U);
    stream_8.push_back(report.stream_seq());
  }
  EXPECT_THAT(stream_8, ElementsAre(1, 2, 3, 4, 5));

  EXPECT_EQ(collect(exchange.all_reports, 10).size(), 10U) << "the data service reads every report";

  std::vector<std::uint64_t> market_data_stream;
  for (const wire::MarketDataUpdate& update : collect(exchange.market_data, 10)) {
    market_data_stream.push_back(update.stream_seq());
  }
  EXPECT_THAT(market_data_stream, ElementsAre(1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
}

// The gateway's stream is 1..5; it asks for 2..4 as it would after a gap.
TEST(Publisher, AConsumerThatMissedARangeGetsItAgain) {
  Exchange exchange;
  for (std::uint64_t trade = 1; trade <= 5; ++trade) {
    exchange.put_out_a_fill(trade);
  }
  exchange.publisher->poll();
  const std::vector<wire::ExecutionReport> live = collect(exchange.reports_7, 5);
  ASSERT_EQ(live.size(), 5U);

  const auto answer = exchange.ask(wire::StreamKind::EXECUTION_REPORTS, 2, 4, 1);
  ASSERT_EQ(answer.size(), 4U);
  for (std::size_t i = 0; i < 3; ++i) {
    ASSERT_EQ(answer[i].body()._d(), wire::RetransmitKind::EXECUTION_REPORT_MESSAGE);
    EXPECT_EQ(answer[i].requester_id(), 700U);
    EXPECT_EQ(answer[i].request_id(), 1U);
    EXPECT_TRUE(answer[i].body().report() == live[i + 1]) << "the report as it was first sent";
  }
  ASSERT_EQ(answer[3].body()._d(), wire::RetransmitKind::RANGE_DONE);
  EXPECT_EQ(answer[3].body().last_seq(), 4U);

  const auto prints = exchange.ask(wire::StreamKind::MARKET_DATA, 9, 99, 2);
  ASSERT_EQ(prints.size(), 3U);
  EXPECT_EQ(prints[0].body().update().stream_seq(), 9U);
  EXPECT_EQ(prints[1].body().update().stream_seq(), 10U);
  EXPECT_EQ(prints[2].body().last_seq(), 10U) << "the stream ends at 10";
}

// A consumer that is far behind asks for thousands of outputs. The markets'
// new outputs do not wait for that answer: it goes out a slice to a turn of
// the publisher, and each turn publishes what is new first.
TEST(Publisher, ALongAnswerGoesOutASliceAtATimeAndWhatIsNewIsNotHeldUp) {
  Exchange exchange;
  constexpr std::uint64_t kTrades = 300;  // 600 reports to all gateways
  for (std::uint64_t trade = 1; trade <= kTrades; ++trade) {
    exchange.put_out_a_fill(trade);
  }
  std::size_t published = 0;
  while (const std::size_t some = exchange.publisher->poll()) {
    published += some;
  }
  ASSERT_EQ(published, kTrades * 4) << "a fill is four outputs";
  ASSERT_EQ(collect(exchange.all_reports, 2 * kTrades).size(), 2 * kTrades);

  wire::RetransmitRequest request;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.market_id(kMarket);
  request.requester_id(700);
  request.request_id(1);
  request.stream(wire::StreamKind::ALL_EXECUTION_REPORTS);
  request.first_seq(1);
  request.last_seq(2 * kTrades);
  ASSERT_TRUE(exchange.requests.write(request));
  // The request arrives; the turn that takes it sends the first slice and no more.
  std::size_t answered = 0;
  ASSERT_TRUE(eventually([&] { return exchange.publisher->poll() != 0; }));
  ASSERT_TRUE(eventually([&] {
    answered += exchange.replies.take([](const wire::RetransmitReply&) {});
    return answered == Publisher::kAnswerSlice;
  }));
  EXPECT_TRUE(collect(exchange.replies, 1, std::chrono::milliseconds(200)).empty());

  // A new fill meanwhile is published by the very next turn, with the next slice after it.
  exchange.put_out_a_fill(kTrades + 1);
  EXPECT_EQ(exchange.publisher->poll(), 4U + 1U) << "four new outputs, and one slice";
  const auto fresh = collect(exchange.all_reports, 2);
  ASSERT_EQ(fresh.size(), 2U);
  EXPECT_EQ(fresh[0].report_seq(), (2 * kTrades) + 1);
  ASSERT_TRUE(eventually([&] {
    answered += exchange.replies.take([](const wire::RetransmitReply&) {});
    return answered == 2 * Publisher::kAnswerSlice;
  }));

  // The rest of the answer, a turn at a time: every report asked for, then where it ended.
  std::vector<wire::RetransmitReply> rest;
  ASSERT_TRUE(eventually([&] {
    exchange.publisher->poll();
    exchange.replies.take([&](const wire::RetransmitReply& reply) { rest.push_back(reply); });
    return !rest.empty() && rest.back().body()._d() == wire::RetransmitKind::RANGE_DONE;
  }));
  EXPECT_EQ(answered + rest.size(), (2 * kTrades) + 1);
  EXPECT_EQ(rest.back().body().last_seq(), 2 * kTrades);
  EXPECT_EQ(rest[rest.size() - 2].body().report().report_seq(), 2 * kTrades);
  EXPECT_EQ(exchange.publisher->poll(), 0U) << "nothing left to answer";
}

// On a machine that is too slow for what the markets put out, there is always something new.
TEST(Publisher, WhoAsksIsAnsweredThoughThereIsAlwaysSomethingNewToPublish) {
  Exchange exchange;
  exchange.put_out_a_fill(1);
  std::uint64_t trade = 1;
  const auto fill_up = [&] {
    while (exchange.outputs.size() + 4 <= 4 * Publisher::kMostAtOnce) {
      exchange.put_out_a_fill(++trade);
    }
  };
  fill_up();
  wire::RetransmitRequest request;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.market_id(kMarket);
  request.requester_id(700);
  request.request_id(1);
  request.stream(wire::StreamKind::ALL_EXECUTION_REPORTS);
  request.first_seq(1);
  request.last_seq(2);
  ASSERT_TRUE(exchange.requests.write(request));
  std::size_t answered = 0;
  ASSERT_TRUE(eventually([&] {
    EXPECT_LE(exchange.publisher->poll(), Publisher::kMostAtOnce + 2);
    EXPECT_GE(exchange.outputs.size(), Publisher::kMostAtOnce) << "it is behind all the time";
    fill_up();
    answered += exchange.replies.take([](const wire::RetransmitReply&) {});
    return answered == 3;
  })) << "the two reports, and the end of the answer";
}

// A market answers sixteen requests at a time; one more is passed over, and asked again.
TEST(Publisher, ARequestBeyondThoseBeingAnsweredIsPassedOver) {
  Exchange exchange;
  for (std::uint64_t trade = 1; trade <= 100; ++trade) {
    exchange.put_out_a_fill(trade);
  }
  exchange.publisher->poll();
  wire::RetransmitRequest request;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.market_id(kMarket);
  request.requester_id(700);
  request.stream(wire::StreamKind::ALL_EXECUTION_REPORTS);
  request.first_seq(1);
  request.last_seq(200);
  for (std::uint64_t id = 1; id <= Publisher::kMaxAnswering + 1; ++id) {
    request.request_id(id);
    ASSERT_TRUE(exchange.requests.write(request));
  }
  std::set<std::uint64_t> finished;
  ASSERT_TRUE(eventually([&] {
    exchange.publisher->poll();
    exchange.replies.take([&](const wire::RetransmitReply& reply) {
      if (reply.body()._d() == wire::RetransmitKind::RANGE_DONE) {
        finished.insert(reply.request_id());
      }
    });
    return finished.size() == Publisher::kMaxAnswering &&
           exchange.publisher->ignored_requests() == 1;
  }));
  EXPECT_FALSE(finished.contains(Publisher::kMaxAnswering + 1));
}

TEST(Publisher, AReaderOfEveryReportGetsARangeOfAllGatewaysReportsByTheirOwnNumber) {
  Exchange exchange;
  for (std::uint64_t trade = 1; trade <= 4; ++trade) {
    exchange.put_out_a_fill(trade);
  }
  exchange.publisher->poll();
  // Live, every report carries its number among all the market's reports.
  std::vector<std::uint64_t> live;
  for (const wire::ExecutionReport& report : collect(exchange.all_reports, 8)) {
    live.push_back(report.report_seq());
  }
  EXPECT_THAT(live, ElementsAre(1, 2, 3, 4, 5, 6, 7, 8));

  // Reports 3 to 6, whichever gateway they went to: what the data service asks after a restart.
  const auto answer = exchange.ask(wire::StreamKind::ALL_EXECUTION_REPORTS, 3, 6, 91);
  ASSERT_EQ(answer.size(), 5U);
  std::vector<std::uint64_t> seqs;
  std::vector<std::uint64_t> gateways;
  for (std::size_t i = 0; i < 4; ++i) {
    ASSERT_EQ(answer[i].body()._d(), wire::RetransmitKind::EXECUTION_REPORT_MESSAGE);
    EXPECT_EQ(answer[i].request_id(), 91U);
    seqs.push_back(answer[i].body().report().report_seq());
    gateways.push_back(answer[i].body().report().gateway_id());
  }
  EXPECT_THAT(seqs, ElementsAre(3, 4, 5, 6));
  EXPECT_THAT(gateways, ElementsAre(7, 8, 7, 8));
  ASSERT_EQ(answer[4].body()._d(), wire::RetransmitKind::RANGE_DONE);
  EXPECT_EQ(answer[4].body().last_seq(), 6U);
}

TEST(Publisher, ARangeThatHasLeftTheWindowIsAnsweredWithWhereTheWindowStarts) {
  Exchange exchange(4);
  for (std::uint64_t trade = 1; trade <= 10; ++trade) {
    exchange.put_out_a_fill(trade);
  }
  exchange.publisher->poll();
  // A window of 4 reports holds the last two fills: gateway 7's reports 9 and 10.
  const auto answer = exchange.ask(wire::StreamKind::EXECUTION_REPORTS, 3, 10, 1);
  ASSERT_EQ(answer.size(), 1U);
  ASSERT_EQ(answer[0].body()._d(), wire::RetransmitKind::OUT_OF_WINDOW);
  EXPECT_EQ(answer[0].body().first_available_seq(), 9U);
}

TEST(Publisher, OutputsOfAReplayAreNumberedAndKeptButNotSentAgain) {
  Exchange exchange;
  Report report;
  report.gateway_id = 7;
  exchange.publisher->replayed({.market_id = kMarket, .body = report});
  exchange.publisher->replayed({.market_id = kMarket, .body = report});
  EXPECT_EQ(exchange.publisher->outbox(kMarket)->execution_seq(7), 2U);
  EXPECT_TRUE(collect(exchange.reports_7, 1, std::chrono::milliseconds(300)).empty());

  // What comes after the replay carries on the numbering, and the replayed can be asked for.
  ASSERT_TRUE(exchange.outputs.try_push({.market_id = kMarket, .body = report}));
  exchange.publisher->poll();
  const auto live = collect(exchange.reports_7, 1);
  ASSERT_EQ(live.size(), 1U);
  EXPECT_EQ(live.front().stream_seq(), 3U);
  EXPECT_EQ(exchange.ask(wire::StreamKind::EXECUTION_REPORTS, 1, 2, 1).size(), 3U);
}

TEST(Publisher, ARequestInAnotherProtocolVersionIsNotAnswered) {
  Exchange exchange;
  wire::RetransmitRequest request;
  request.protocol_version(wire::PROTOCOL_VERSION + 1);
  request.market_id(kMarket);
  ASSERT_TRUE(exchange.requests.write(request));
  ASSERT_TRUE(eventually([&] {
    exchange.publisher->poll();
    return exchange.publisher->ignored_requests() == 1;
  }));
  EXPECT_TRUE(collect(exchange.replies, 1, std::chrono::milliseconds(300)).empty());
}

TEST(Publisher, EverySymbolsBookIsPublishedOnceInEveryIntervalOneSymbolAfterTheOther) {
  Exchange exchange(1000, {Symbol("ACME"), Symbol("PENNY")});
  exchange.put_out_a_level("ACME", Side::buy, 99'900, 10);
  exchange.put_out_a_level("ACME", Side::sell, 100'100, 30);
  exchange.put_out_a_level("PENNY", Side::buy, 4'900, 500);
  ASSERT_TRUE(exchange.outputs.try_push(
      {.timestamp = 61,
       .market_id = kMarket,
       .body = PhaseUpdate{.scheduled_end = 9'000, .phase = Phase::continuous}}));
  EXPECT_EQ(exchange.publisher->poll(), 4U);

  // The first symbol at once, the second half an interval later, and nothing in between.
  const std::int64_t start = 5'000'000'000;
  EXPECT_EQ(exchange.publisher->snapshots(start), 1U);
  EXPECT_EQ(exchange.publisher->snapshots(start + 1), 0U);
  EXPECT_EQ(exchange.publisher->snapshots(start + (Exchange::kInterval / 2)), 1U);
  EXPECT_EQ(exchange.publisher->snapshots(start + Exchange::kInterval - 1), 0U);
  // A change in between is in the next round's snapshot.
  exchange.put_out_a_level("ACME", Side::buy, 99'900, 0);
  EXPECT_EQ(exchange.publisher->poll(), 1U);
  EXPECT_EQ(exchange.publisher->snapshots(start + Exchange::kInterval), 1U);

  const std::vector<wire::BookSnapshot> seen = collect(exchange.snapshots, 3);
  ASSERT_EQ(seen.size(), 3U);
  EXPECT_STREQ(seen[0].symbol().c_str(), "ACME");
  EXPECT_EQ(seen[0].market_id(), kMarket);
  EXPECT_EQ(seen[0].md_stream_seq(), 4U) << "the four updates published before it";
  EXPECT_EQ(seen[0].market_seq(), 4U);
  EXPECT_EQ(seen[0].timestamp(), 61);
  EXPECT_EQ(seen[0].phase(), wire::Phase::CONTINUOUS);
  EXPECT_EQ(seen[0].halt_reason(), wire::HaltReason::NOT_HALTED);
  EXPECT_EQ(seen[0].chunk(), 0U);
  EXPECT_EQ(seen[0].chunk_count(), 1U);
  EXPECT_EQ(seen[0].request_id(), 0U);
  ASSERT_EQ(seen[0].levels().size(), 2U);
  EXPECT_EQ(seen[0].levels()[0].side(), wire::Side::BUY);
  EXPECT_EQ(seen[0].levels()[0].price(), 99'900);
  EXPECT_EQ(seen[0].levels()[0].quantity(), 10);
  EXPECT_EQ(seen[0].levels()[1].side(), wire::Side::SELL);
  EXPECT_EQ(seen[0].levels()[1].price(), 100'100);

  EXPECT_STREQ(seen[1].symbol().c_str(), "PENNY");
  ASSERT_EQ(seen[1].levels().size(), 1U);
  EXPECT_EQ(seen[1].levels()[0].quantity(), 500);
  EXPECT_NE(seen[1].snapshot_id(), seen[0].snapshot_id());

  EXPECT_STREQ(seen[2].symbol().c_str(), "ACME");
  EXPECT_EQ(seen[2].md_stream_seq(), 5U);
  ASSERT_EQ(seen[2].levels().size(), 1U);
  EXPECT_EQ(seen[2].levels()[0].side(), wire::Side::SELL);
}

TEST(Publisher, ASnapshotAndTheUpdatesAfterItAreTheBookOfAConsumerThatSawEveryUpdate) {
  Exchange exchange(1000, {Symbol("ACME")});
  std::mt19937 random(5);
  ConsumerBook from_the_start;
  ConsumerBook from_a_snapshot;
  std::uint64_t snapshot_seq = 0;
  std::uint64_t applied = 0;
  std::int64_t now = 1;
  const auto take_updates = [&] {
    exchange.market_data.take([&](const wire::MarketDataUpdate& update) {
      ++applied;
      apply(from_the_start, update.body().level());
      // The late consumer applies what comes after its snapshot, and nothing before it has one.
      if (snapshot_seq != 0 && update.stream_seq() > snapshot_seq) {
        apply(from_a_snapshot, update.body().level());
      }
    });
  };
  const auto put_out = [&](int updates) {
    for (int i = 0; i < updates; ++i) {
      const Side side = random() % 2 == 0 ? Side::buy : Side::sell;
      const Price price = (side == Side::buy ? 99'900 : 100'100) +
                          (static_cast<Price>(random() % 40) * (side == Side::buy ? -100 : 100));
      exchange.put_out_a_level("ACME", side, price, static_cast<Quantity>(random() % 4) * 10);
    }
    exchange.publisher->poll();
  };

  put_out(500);
  ASSERT_TRUE(eventually([&] {
    take_updates();
    return applied == 500;
  }));
  // The late consumer arrives: it takes the next snapshot, whole, and goes on from there.
  ASSERT_EQ(exchange.publisher->snapshots(now), 1U);
  const std::vector<wire::BookSnapshot> snapshot = collect(exchange.snapshots, 1);
  ASSERT_EQ(snapshot.size(), 1U);
  ASSERT_EQ(snapshot[0].chunk_count(), 1U);
  snapshot_seq = snapshot[0].md_stream_seq();
  EXPECT_EQ(snapshot_seq, 500U);
  for (const wire::LevelChange& level : snapshot[0].levels()) {
    apply(from_a_snapshot, level);
  }
  EXPECT_TRUE(from_a_snapshot == from_the_start);

  put_out(500);
  ASSERT_TRUE(eventually([&] {
    take_updates();
    return applied == 1000;
  }));
  EXPECT_FALSE(from_the_start.empty());
  EXPECT_TRUE(from_a_snapshot == from_the_start);
  // And the next snapshot is that book too.
  now += Exchange::kInterval;
  ASSERT_EQ(exchange.publisher->snapshots(now), 1U);
  const std::vector<wire::BookSnapshot> later = collect(exchange.snapshots, 1);
  ASSERT_EQ(later.size(), 1U);
  ConsumerBook from_the_later_one;
  for (const wire::LevelChange& level : later[0].levels()) {
    apply(from_the_later_one, level);
  }
  EXPECT_EQ(later[0].md_stream_seq(), 1000U);
  EXPECT_TRUE(from_the_later_one == from_the_start);
}

TEST(Publisher, MarketDataThatIsNoLongerKeptIsAnsweredWithEveryBookAtOnce) {
  Exchange exchange(4, {Symbol("ACME"), Symbol("PENNY"), Symbol("BIG")});
  for (Price i = 0; i < 10; ++i) {
    exchange.put_out_a_level("ACME", Side::buy, 99'900 - (i * 100), 10);
  }
  exchange.publisher->poll();
  // A round under way: ACME's book has gone out, the others are not due yet.
  const std::int64_t now = 1'000;
  ASSERT_EQ(exchange.publisher->snapshots(now), 1U);
  ASSERT_EQ(collect(exchange.snapshots, 1).size(), 1U);
  EXPECT_EQ(exchange.publisher->snapshots(now + 5), 0U);

  // Updates 1 to 3 have left the window of four.
  const auto answer = exchange.ask(wire::StreamKind::MARKET_DATA, 1, 3, 44);
  ASSERT_EQ(answer.size(), 1U);
  ASSERT_EQ(answer[0].body()._d(), wire::RetransmitKind::OUT_OF_WINDOW);
  EXPECT_EQ(answer[0].body().first_available_seq(), 7U);

  // The round starts over without waiting, and says whose request it answers.
  EXPECT_EQ(exchange.publisher->snapshots(now + 5), 1U);
  EXPECT_EQ(exchange.publisher->snapshots(now + 5 + Exchange::kInterval - 1), 2U);
  const std::vector<wire::BookSnapshot> books = collect(exchange.snapshots, 3);
  ASSERT_EQ(books.size(), 3U);
  EXPECT_STREQ(books[0].symbol().c_str(), "ACME");
  EXPECT_STREQ(books[1].symbol().c_str(), "PENNY");
  EXPECT_STREQ(books[2].symbol().c_str(), "BIG");
  for (const wire::BookSnapshot& book : books) {
    EXPECT_EQ(book.request_id(), 44U);
    EXPECT_EQ(book.md_stream_seq(), 10U);
  }
  EXPECT_EQ(books[0].levels().size(), 10U);
  EXPECT_TRUE(books[1].levels().empty()) << "an empty book is published too";

  // The round after it is an ordinary one again. A request for execution reports starts none.
  EXPECT_EQ(exchange.publisher->snapshots(now + 5 + (2 * Exchange::kInterval) - 1), 3U);
  for (const wire::BookSnapshot& book : collect(exchange.snapshots, 3)) {
    EXPECT_EQ(book.request_id(), 0U);
  }
}

TEST(Publisher, ADeepBookGoesOutInChunksOfOneSnapshot) {
  Exchange exchange(1000, {Symbol("ACME")});
  for (Price i = 0; i < 300; ++i) {
    exchange.put_out_a_level("ACME", Side::sell, 100'000 + (i * 100), 10 + i);
  }
  EXPECT_EQ(exchange.publisher->poll(), 300U);
  // A snapshot is sent best-effort: what is lost of one comes with the next.
  std::vector<wire::BookSnapshot> chunks;
  for (std::int64_t round = 0; round < 20 && chunks.size() != 3; ++round) {
    EXPECT_EQ(exchange.publisher->snapshots(1 + (round * Exchange::kInterval)), 3U);
    chunks = collect(exchange.snapshots, 3, std::chrono::seconds(1));
  }
  ASSERT_EQ(chunks.size(), 3U);
  std::size_t levels = 0;
  for (std::uint32_t i = 0; i < 3; ++i) {
    EXPECT_EQ(chunks[i].chunk(), i);
    EXPECT_EQ(chunks[i].chunk_count(), 3U);
    EXPECT_EQ(chunks[i].snapshot_id(), chunks[0].snapshot_id());
    EXPECT_EQ(chunks[i].md_stream_seq(), 300U);
    for (const wire::LevelChange& level : chunks[i].levels()) {
      EXPECT_EQ(level.price(), 100'000 + (static_cast<Price>(levels) * 100));
      ++levels;
    }
  }
  EXPECT_EQ(levels, 300U);
  EXPECT_EQ(exchange.publisher->refused_writes(), 0U);
}

}  // namespace
}  // namespace dse::engine
