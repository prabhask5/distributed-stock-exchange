#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "dds_loopback.hpp"
#include "dse/engine/publisher.hpp"

// Specs 03 and 04 on real Fast DDS: what the engine puts out reaches the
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
  explicit Exchange(std::size_t window = 1000)
      : engine(loopback.join("engine")),
        gateway(loopback.join("gateway-7")),
        other_gateway(loopback.join("gateway-8")),
        data_service(loopback.join("data-service")) {
    const std::array<Publisher::Market, 1> markets{
        Publisher::Market{.market_id = kMarket, .retransmit_window = window}};
    publisher = Publisher::create(*engine, markets, {&outputs}).value();
    const dds::ContentFilter mine = dds::gateway_filter(7);
    const dds::ContentFilter theirs = dds::gateway_filter(8);
    reports_7 = gateway->reader(dds::kExecutionReports, partition, &mine).value();
    reports_8 = other_gateway->reader(dds::kExecutionReports, partition, &theirs).value();
    all_reports = data_service->reader(dds::kExecutionReports, partition).value();
    market_data = data_service->reader(dds::kMarketData, partition).value();
    requests = gateway->writer(dds::kRetransmitRequests, partition.front()).value();
    replies = gateway->reader(dds::kRetransmitReplies, partition).value();
    // Both ends of every pair: a writer sends nothing to a reader it has not matched yet.
    if (!eventually([&] {
          const Publisher::Readers readers = publisher->readers(kMarket);
          return readers.reports == 3 && readers.market_data == 1 && readers.replies == 1 &&
                 reports_7.matched() == 1 && reports_8.matched() == 1 &&
                 all_reports.matched() == 1 && market_data.matched() == 1 &&
                 requests.matched() == 1 && replies.matched() == 1;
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
};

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

}  // namespace
}  // namespace dse::engine
