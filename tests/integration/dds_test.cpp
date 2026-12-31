#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "dds_loopback.hpp"
#include "dse/common/metrics.hpp"
#include "dse/dds/bundle.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/report_rows.hpp"

// § Messaging on real Fast DDS over loopback: each test has its own discovery
// server, so it sees only the participants it made.

namespace dse::dds {
namespace {

using test::collect;
using test::DdsLoopback;
using test::eventually;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

wire::OrderRequest order(std::uint16_t market, std::uint64_t gateway, std::uint64_t seq) {
  wire::OrderNew body;
  body.account_id(1);
  body.client_order_id(seq);
  body.symbol("ACME");
  body.quantity(100);
  wire::OrderRequest request;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.market_id(market);
  request.gateway_id(gateway);
  request.gateway_seq(seq);
  request.body().new_order(body);
  return request;
}

wire::ExecutionReport report(std::uint64_t gateway, std::uint64_t stream_seq) {
  wire::ExecutionReport made;
  made.market_id(1);
  made.gateway_id(gateway);
  made.stream_seq(stream_seq);
  made.symbol("ACME");
  return made;
}

std::vector<std::uint64_t> gateway_seqs(const std::vector<wire::OrderRequest>& requests) {
  std::vector<std::uint64_t> seqs;
  seqs.reserve(requests.size());
  for (const wire::OrderRequest& request : requests) {
    seqs.push_back(request.gateway_seq());
  }
  return seqs;
}

TEST(Dds, OrdersReachOnlyTheEngineOfTheirMarket) {
  const DdsLoopback loopback;
  const auto gateway = loopback.join("gateway");
  const auto engine_a = loopback.join("engine-a");
  const auto engine_b = loopback.join("engine-b");

  auto to_market_1 = gateway->writer(kOrders, market_partition(1)).value();
  auto to_market_2 = gateway->writer(kOrders, market_partition(2)).value();
  const std::vector<std::string> owned_by_a{market_partition(1)};
  const std::vector<std::string> owned_by_b{market_partition(2), market_partition(3)};
  auto reader_a = engine_a->reader(kOrders, owned_by_a).value();
  auto reader_b = engine_b->reader(kOrders, owned_by_b).value();
  ASSERT_TRUE(eventually([&] { return to_market_1.matched() == 1 && to_market_2.matched() == 1; }));

  for (std::uint64_t seq = 1; seq <= 5; ++seq) {
    ASSERT_TRUE(to_market_1.write(order(1, 7, seq)));
  }
  for (std::uint64_t seq = 1; seq <= 3; ++seq) {
    ASSERT_TRUE(to_market_2.write(order(2, 7, seq)));
  }

  const auto at_a = collect(reader_a, 5);
  const auto at_b = collect(reader_b, 3);
  EXPECT_THAT(gateway_seqs(at_a), ElementsAre(1, 2, 3, 4, 5));
  EXPECT_THAT(gateway_seqs(at_b), ElementsAre(1, 2, 3));
  for (const wire::OrderRequest& request : at_a) {
    EXPECT_EQ(request.market_id(), 1);
  }
  ASSERT_TRUE(to_market_1.wait_for_acknowledgments(std::chrono::seconds(5)));
  ASSERT_TRUE(to_market_2.wait_for_acknowledgments(std::chrono::seconds(5)));
  EXPECT_EQ(reader_a.take([](const wire::OrderRequest&) {}), 0U);
  EXPECT_EQ(reader_b.take([](const wire::OrderRequest&) {}), 0U);
}

TEST(Dds, AGatewayReadsOnlyItsOwnExecutionReports) {
  const DdsLoopback loopback;
  const auto engine = loopback.join("engine");
  const auto gateway_1 = loopback.join("gateway-1");
  const auto gateway_2 = loopback.join("gateway-2");
  const auto data_service = loopback.join("data-service");

  const std::vector<std::string> market{market_partition(1)};
  auto writer = engine->writer(kExecutionReports, market.front()).value();
  const ContentFilter filter_1 = gateway_filter(1);
  const ContentFilter filter_2 = gateway_filter(2);
  auto reader_1 = gateway_1->reader(kExecutionReports, market, &filter_1).value();
  auto reader_2 = gateway_2->reader(kExecutionReports, market, &filter_2).value();
  auto reader_all = data_service->reader(kExecutionReports, market).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 3; }));

  // Gateway 1's reports are 1..4 of its stream, gateway 2's are 1..2 of its own.
  for (const auto& [gateway, seq] : std::vector<std::pair<std::uint64_t, std::uint64_t>>{
           {1, 1}, {2, 1}, {1, 2}, {1, 3}, {2, 2}, {1, 4}}) {
    ASSERT_TRUE(writer.write(report(gateway, seq)));
  }

  const auto stream = [](const std::vector<wire::ExecutionReport>& reports) {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
    pairs.reserve(reports.size());
    for (const wire::ExecutionReport& made : reports) {
      pairs.emplace_back(made.gateway_id(), made.stream_seq());
    }
    return pairs;
  };
  using Pair = std::pair<std::uint64_t, std::uint64_t>;
  EXPECT_THAT(stream(collect(reader_all, 6)),
              ElementsAre(Pair{1, 1}, Pair{2, 1}, Pair{1, 2}, Pair{1, 3}, Pair{2, 2}, Pair{1, 4}));
  EXPECT_THAT(stream(collect(reader_1, 4)),
              ElementsAre(Pair{1, 1}, Pair{1, 2}, Pair{1, 3}, Pair{1, 4}));
  EXPECT_THAT(stream(collect(reader_2, 2)), ElementsAre(Pair{2, 1}, Pair{2, 2}));
  ASSERT_TRUE(writer.wait_for_acknowledgments(std::chrono::seconds(5)));
  EXPECT_EQ(reader_1.take([](const wire::ExecutionReport&) {}), 0U);
  EXPECT_EQ(reader_2.take([](const wire::ExecutionReport&) {}), 0U);
}

/// The node status of a later release: with fields more at its end.
class LaterNodeStatus : public wire::NodeStatusPubSubType {
 public:
  LaterNodeStatus() { max_serialized_type_size += kMore; }
  std::uint32_t calculate_serialized_size(
      const void* data, eprosima::fastdds::dds::DataRepresentationId_t representation) override {
    return wire::NodeStatusPubSubType::calculate_serialized_size(data, representation) + kMore;
  }
  bool serialize(const void* data, eprosima::fastdds::rtps::SerializedPayload_t& payload,
                 eprosima::fastdds::dds::DataRepresentationId_t representation) override {
    if (!wire::NodeStatusPubSubType::serialize(data, payload, representation)) {
      return false;
    }
    std::ranges::fill(std::span(payload.data, payload.max_size).subspan(payload.length, kMore),
                      std::uint8_t{7});
    payload.length += kMore;
    return true;
  }

 private:
  static constexpr std::uint32_t kMore = 2000;
};

TEST(Dds, AReaderTakesAMessageThatALaterReleaseHasMadeLonger) {
  const DdsLoopback loopback;
  const auto later = loopback.join("later");
  const auto here = loopback.join("here");
  auto writer = later->writer(Topic<LaterNodeStatus>{kNodeStatus.description}).value();
  auto reader = here->reader(kNodeStatus).value();
  wire::NodeStatus status;
  status.node_id(7);
  status.node_name("gateway-1");
  status.hears(9);
  ASSERT_TRUE(writer.write(status));
  const auto received = collect(reader, 1);
  ASSERT_EQ(received.size(), 1U);
  EXPECT_EQ(received.front().node_name(), "gateway-1");
  EXPECT_EQ(received.front().hears(), 9U);
}

TEST(Dds, ALateReaderGetsTheLastStatusOfEachEngine) {
  const DdsLoopback loopback;
  const auto engine_a = loopback.join("engine-a");
  const auto engine_b = loopback.join("engine-b");
  auto writer_a = engine_a->writer(kEngineStatus).value();
  auto writer_b = engine_b->writer(kEngineStatus).value();

  const auto status = [](std::uint64_t engine, wire::EngineHealth health) {
    wire::EngineStatus made;
    made.engine_id(engine);
    made.protocol_version(wire::PROTOCOL_VERSION);
    made.health(health);
    return made;
  };
  ASSERT_TRUE(writer_a.write(status(10, wire::EngineHealth::ENGINE_STARTING)));
  ASSERT_TRUE(writer_a.write(status(10, wire::EngineHealth::ENGINE_READY)));
  ASSERT_TRUE(writer_b.write(status(20, wire::EngineHealth::ENGINE_STARTING)));
  ASSERT_TRUE(writer_b.write(status(20, wire::EngineHealth::ENGINE_READY)));
  ASSERT_TRUE(writer_b.write(status(20, wire::EngineHealth::ENGINE_DEGRADED)));

  const auto gateway = loopback.join("gateway");
  auto reader = gateway->reader(kEngineStatus).value();
  auto received = collect(reader, 2);
  ASSERT_EQ(received.size(), 2U);
  std::ranges::sort(received, {}, [](const wire::EngineStatus& s) { return s.engine_id(); });
  EXPECT_EQ(received[0].engine_id(), 10U);
  EXPECT_EQ(received[0].health(), wire::EngineHealth::ENGINE_READY);
  EXPECT_EQ(received[1].engine_id(), 20U);
  EXPECT_EQ(received[1].health(), wire::EngineHealth::ENGINE_DEGRADED);
  EXPECT_TRUE(collect(reader, 1, std::chrono::milliseconds(300)).empty());
}

// Memory for a few key values is taken at the start (§ Messaging):
// what a crowd's results need beyond that is taken as they are written, each and again, and none is
// refused with a reader there that takes nothing meanwhile.
TEST(Dds, AKeyedTopicTakesManyMoreKeysThanItBeginsWithAndRefusesNone) {
  constexpr std::uint32_t kChunks = 128;  // 4,096 people
  const DdsLoopback loopback;
  const auto data_service = loopback.join("data-service");
  const auto gateway = loopback.join("gateway");
  auto writer = data_service->writer(kResults).value();
  auto slow = gateway->reader(kResults).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));
  constexpr std::int64_t kRounds = 5;
  for (std::int64_t round = 1; round <= kRounds; ++round) {
    for (std::uint32_t number = 0; number < kChunks; ++number) {
      wire::ResultChunk chunk;
      chunk.chunk(number);
      chunk.chunks(kChunks);
      chunk.computed_at(round);
      chunk.rows().resize(wire::RESULT_ROWS);
      ASSERT_TRUE(writer.write(chunk)) << round << ", " << number;
    }
  }
  const auto late = loopback.join("late");
  auto reader = late->reader(kResults).value();
  for (auto* const each : {&slow, &reader}) {
    std::vector<std::int64_t> last(kChunks);
    EXPECT_TRUE(eventually([&] {
      each->take(
          [&](const wire::ResultChunk& chunk) { last.at(chunk.chunk()) = chunk.computed_at(); });
      return std::ranges::all_of(last, [](std::int64_t round) { return round == kRounds; });
    }));
  }
}

TEST(Dds, AVolatileTopicGivesALateReaderNothingOfThePast) {
  const DdsLoopback loopback;
  const auto gateway = loopback.join("gateway");
  const auto engine = loopback.join("engine");
  const std::vector<std::string> market{market_partition(1)};
  auto writer = gateway->writer(kOrders, market.front()).value();
  ASSERT_TRUE(writer.write(order(1, 7, 1)));

  auto reader = engine->reader(kOrders, market).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));
  ASSERT_TRUE(writer.write(order(1, 7, 2)));
  EXPECT_THAT(gateway_seqs(collect(reader, 1)), ElementsAre(2));
  EXPECT_TRUE(collect(reader, 1, std::chrono::milliseconds(300)).empty());
}

// What a consumer that falls behind costs the engine (Fast DDS 3.6.3,
// ARCHITECTURE.md § Outside programs). A write is never refused: the engine's topics are
// keep-last. But once a matched reader is a whole history (8,192 samples)
// behind, every write is dearer, for every reader of the topic, and now and
// then one takes about the writer's blocking time of 100 ms. By how much
// dearer depends on the machine (nearly twice on the CI runner, seven to ten
// times in a virtual machine on a laptop, some twenty times under
// ThreadSanitizer), so the test holds the first and says what it measured
// of the rest.
TEST(Dds, AWriteIsNotRefusedBecauseOfAReaderThatIsAHistoryBehindButCostsMore) {
  constexpr std::uint64_t kReports = std::uint64_t{3} * kEngineOutputDepth;
  // The time of the last `kEngineOutputDepth` writes, with the reader taking or not.
  const auto last_third = [&](bool taking, std::uint64_t& refused,
                              std::chrono::nanoseconds& longest) {
    const DdsLoopback loopback;
    const auto engine = loopback.join("engine");
    const auto data_service = loopback.join("data-service");
    const std::vector<std::string> market{market_partition(1)};
    auto writer = engine->writer(kExecutionReports, market.front()).value();
    auto reader = data_service->reader(kExecutionReports, market).value();
    EXPECT_TRUE(eventually([&] { return writer.matched() == 1; }));
    auto from = std::chrono::steady_clock::now();
    for (std::uint64_t seq = 1; seq <= kReports; ++seq) {
      if (taking && seq % 50 == 0) {
        reader.take([](const wire::ExecutionReport&) {});
      }
      if (seq == kReports - kEngineOutputDepth) {
        from = std::chrono::steady_clock::now();
      }
      const auto before = std::chrono::steady_clock::now();
      refused += writer.write(report(7, seq)) ? 0 : 1;
      longest =
          std::max<std::chrono::nanoseconds>(longest, std::chrono::steady_clock::now() - before);
    }
    return std::chrono::steady_clock::now() - from;
  };
  std::uint64_t refused = 0;
  std::chrono::nanoseconds longest{0};
  const auto keeping_up = last_third(true, refused, longest);
  const auto behind = last_third(false, refused, longest);
  EXPECT_EQ(refused, 0U);
  // One blocking time, not one after another: a second of it would be something else.
  EXPECT_LT(longest, std::chrono::seconds(1));
  GTEST_LOG_(INFO) << "the longest write took "
                   << std::chrono::duration_cast<std::chrono::milliseconds>(longest).count()
                   << " ms; a history's worth of writes took "
                   << std::chrono::duration_cast<std::chrono::milliseconds>(keeping_up).count()
                   << " ms with a reader that keeps up and "
                   << std::chrono::duration_cast<std::chrono::milliseconds>(behind).count()
                   << " ms with one a history behind";
}

// A reader that nobody takes from any more neither stops its writer nor keeps anything from the
// others. It used to: a writer that kept all that was not acknowledged refused what came next, to
// everybody, once 8,192 samples waited for one reader that was gone. Closed, it costs nothing.
TEST(Dds, AReaderNobodyTakesFromHoldsNothingUp) {
  constexpr std::uint64_t kSamples = 20'000;  // more than a reader and a writer hold together
  for (const bool closed : {true, false}) {
    const DdsLoopback loopback;
    const auto data_service = loopback.join("data-service");
    const auto gateway = loopback.join("gateway");
    const auto engine = loopback.join("engine");
    const std::vector<std::string> shard{shard_partition(0)};
    auto writer = data_service->writer(kRpcReplies, shard.front()).value();
    auto taking = gateway->reader(kRpcReplies, shard).value();
    auto done = engine->reader(kRpcReplies, shard).value();
    ASSERT_TRUE(eventually([&] { return writer.matched() == 2; }));
    if (closed) {
      engine->close(done);
      ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));
    }

    std::uint64_t refused = 0;
    std::uint64_t taken = 0;
    std::uint64_t last = 0;
    std::uint64_t out_of_order = 0;
    const auto take = [&] {
      taken += taking.take([&](const wire::ServiceReply& reply) {
        out_of_order += reply.correlation_id() == last + 1 ? 0 : 1;
        last = reply.correlation_id();
      });
    };
    wire::ServiceReply reply;
    reply.protocol_version(wire::PROTOCOL_VERSION);
    reply.body().lease(wire::LeaseReply{});
    std::chrono::nanoseconds longest{0};
    const auto began = std::chrono::steady_clock::now();
    for (std::uint64_t id = 1; id <= kSamples; ++id) {
      reply.correlation_id(id);
      const auto before = std::chrono::steady_clock::now();
      refused += writer.write(reply) ? 0 : 1;
      longest =
          std::max<std::chrono::nanoseconds>(longest, std::chrono::steady_clock::now() - before);
      if (id % 50 == 0) {
        take();
      }
    }
    GTEST_LOG_(INFO) << (closed ? "closed" : "left open") << ": " << kSamples << " writes in "
                     << std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - began)
                            .count()
                     << " ms, the longest "
                     << std::chrono::duration_cast<std::chrono::milliseconds>(longest).count()
                     << " ms";
    EXPECT_EQ(refused, 0U);
    EXPECT_TRUE(eventually([&] {
      take();
      return taken == kSamples;
    })) << taken;
    EXPECT_EQ(out_of_order, 0U);
  }
}

// A page of 64 execution reports is about nine datagrams of DSE_DDS_MAX_MESSAGE.
TEST(Dds, AReplyLargerThanADatagramArrivesWhole) {
  const DdsLoopback loopback;
  dds::ParticipantOptions network_only = loopback.options("data-service");
  network_only.shared_memory = false;
  const auto data_service = DdsLoopback::join(network_only);
  network_only.name = "gateway";
  const auto gateway = DdsLoopback::join(network_only);

  const std::vector<std::string> shard{shard_partition(0)};
  auto writer = data_service->writer(kRpcReplies, shard.front()).value();
  auto reader = gateway->reader(kRpcReplies, shard).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));

  wire::OrderStatusPage page;
  for (std::uint64_t i = 1; i <= wire::RPC_PAGE_ROWS; ++i) {
    put_report(page.orders(), page.more(), report(1, i));
  }
  wire::ServiceReply reply;
  reply.protocol_version(wire::PROTOCOL_VERSION);
  reply.correlation_id(77);
  reply.body().order_status(page);
  wire::ServiceReplyPubSubType support;
  ASSERT_GT(support.calculate_serialized_size(
                &reply, eprosima::fastdds::dds::DataRepresentationId_t::XCDR_DATA_REPRESENTATION),
            8U * network_only.max_message);

  ASSERT_TRUE(writer.write(reply));
  const auto received = collect(reader, 1);
  ASSERT_EQ(received.size(), 1U);
  EXPECT_TRUE(received.front() == reply);
}

TEST(Dds, APartitionedTopicNeedsItsPartitionAndAnotherRefusesOne) {
  const DdsLoopback loopback;
  const auto participant = loopback.join("gateway");
  const std::vector<std::string> market{market_partition(1)};

  const auto writer = participant->writer(kOrders);
  ASSERT_FALSE(writer.has_value());
  EXPECT_EQ(writer.error(), "dse.orders.v1 needs the partition of a market");
  const auto reader = participant->reader(kRpcReplies);
  ASSERT_FALSE(reader.has_value());
  EXPECT_EQ(reader.error(), "dse.rpc.reply.v1 needs the partition of a shard");
  const auto status = participant->reader(kEngineStatus, market);
  ASSERT_FALSE(status.has_value());
  EXPECT_EQ(status.error(), "dse.engine.v1 is not partitioned");
}

// § Messaging, "Bundles". What cannot be read ends its bundle and not the reader.
TEST(Dds, ABundleHoldsMessagesInTheirOrderAndABrokenOneIsCounted) {
  const DdsLoopback loopback;
  const auto gateway = loopback.join("gateway");
  const auto engine = loopback.join("engine");
  const std::vector<std::string> market{market_partition(1)};
  auto writer = gateway->writer(kOrderBundles, market.front()).value();
  Bundler<wire::OrderRequestPubSubType> bundler;
  bundler.writes_to(writer);
  BundleReader<wire::OrderRequestPubSubType> reader{engine->reader(kOrderBundles, market).value()};
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1 && reader.reader().matched() == 1; }));
  std::vector<std::uint64_t> seqs;
  const auto read_until = [&](std::size_t count) {
    return eventually([&] {
      reader.take(
          [&](const wire::OrderRequest& request) { seqs.push_back(request.gateway_seq()); });
      return seqs.size() >= count;
    });
  };
  constexpr std::uint64_t kRequests = 500;  // more than fit in one
  for (std::uint64_t seq = 1; seq <= kRequests; ++seq) {
    ASSERT_EQ(bundler.add(order(1, 7, seq)), 0U);
  }
  ASSERT_EQ(bundler.flush(), 0U);
  ASSERT_TRUE(read_until(kRequests));
  std::vector<std::uint64_t> counted(kRequests);
  std::ranges::iota(counted, std::uint64_t{1});
  EXPECT_EQ(seqs, counted);
  EXPECT_EQ(reader.malformed(), 0U);

  for (const std::vector<std::uint8_t>& broken : std::vector<std::vector<std::uint8_t>>{
           {1, 0},                         // not even a length
           {0, 0, 0, 0},                   // nothing
           {200, 0, 0, 0, 1, 2, 3},        // less than it says
           {4, 0, 0, 0, 0xFF, 0xFF, 0, 0}  // no message
       }) {
    wire::Bundle bundle;
    bundle.market_id(1);
    bundle.messages(broken);
    ASSERT_TRUE(writer.write(bundle));
  }
  ASSERT_EQ(bundler.add(order(1, 7, kRequests + 1)), 0U);
  ASSERT_EQ(bundler.flush(), 0U);
  ASSERT_TRUE(read_until(kRequests + 1));
  EXPECT_EQ(seqs.back(), kRequests + 1);
  EXPECT_EQ(reader.malformed(), 4U);
}

TEST(Dds, AWriterRefusesAUnionWithoutABranch) {
  const DdsLoopback loopback;
  const auto gateway = loopback.join("gateway");
  auto writer = gateway->writer(kOrders, market_partition(1)).value();
  wire::OrderRequest request = order(1, 7, 1);
  request.body()._default();
  EXPECT_FALSE(writer.write(request));
}

TEST(Dds, AFilterThatDoesNotFitTheTypeIsAnError) {
  const DdsLoopback loopback;
  const auto participant = loopback.join("gateway");
  const std::vector<std::string> market{market_partition(1)};
  const ContentFilter filter{.expression = "no_such_field = %0", .parameters = {"1"}};
  const auto reader = participant->reader(kExecutionReports, market, &filter);
  ASSERT_FALSE(reader.has_value());
  EXPECT_THAT(reader.error(), HasSubstr("dse.exec.v1 cannot be filtered by 'no_such_field = %0'"));
}

TEST(Dds, DiscoveryAddressesMustBeIPv4) {
  ParticipantOptions options;
  options.discovery = {SocketAddress{"::1", 11811}};
  const auto participant = Participant::create(options);
  ASSERT_FALSE(participant.has_value());
  EXPECT_EQ(participant.error(), "dds: discovery server [::1]:11811 is not IPv4");
}

TEST(Dds, AParticipantStartedBeforeItsDiscoveryServerConnectsWhenItAppears) {
  DdsLoopback loopback;
  loopback.stop_server();

  MetricsRegistry metrics;
  ParticipantOptions options = loopback.options("engine");
  options.metrics = &metrics;
  const auto engine = DdsLoopback::join(options);
  const auto gateway = loopback.join("gateway");
  const std::vector<std::string> market{market_partition(1)};
  auto writer = gateway->writer(kOrders, market.front()).value();
  auto reader = engine->reader(kOrders, market).value();
  EXPECT_EQ(engine->discovery_servers(), 0U);
  EXPECT_EQ(engine->peers(), 0U);
  EXPECT_THAT(metrics.render(), HasSubstr("dse_dds_discovery_servers 0\n"));

  const auto server = loopback.start_server(loopback.server_address());
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));
  EXPECT_EQ(engine->discovery_servers(), 1U);
  EXPECT_EQ(engine->peers(), 1U);
  EXPECT_THAT(metrics.render(), HasSubstr("dse_dds_discovery_servers 1\n"));
  EXPECT_THAT(metrics.render(), HasSubstr("dse_dds_participants 1\n"));
  ASSERT_TRUE(writer.write(order(1, 7, 1)));
  EXPECT_THAT(gateway_seqs(collect(reader, 1)), ElementsAre(1));
}

// The discovery server's name starts without an address, gets one, and then
// moves to another, as when its container is replaced (§ Messaging).
TEST(Dds, FollowsADiscoveryServerWhoseNameChangesAddress) {
  DdsLoopback loopback;
  loopback.stop_server();
  const std::uint16_t port = loopback.server_address().port;
  std::atomic<const char*> address{nullptr};
  const Resolver resolver = [&address](const std::string& host) -> std::vector<std::string> {
    const char* const now = address.load();
    return host == "discovery.test" && now != nullptr ? std::vector<std::string>{now}
                                                      : std::vector<std::string>{};
  };

  ParticipantOptions options = loopback.options("engine");
  options.discovery = {SocketAddress{"discovery.test", port}};
  options.resolver = resolver;
  const auto engine = DdsLoopback::join(options);
  const std::vector<std::string> market{market_partition(1)};
  auto reader = engine->reader(kOrders, market).value();

  auto server = loopback.start_server({.host = "127.0.0.1", .port = port});
  address = "127.0.0.1";
  ASSERT_TRUE(eventually([&] { return engine->discovery_servers() == 1; }));

  server.reset();
  ASSERT_TRUE(eventually([&] { return engine->discovery_servers() == 0; }));
  server = loopback.start_server({.host = "127.0.0.2", .port = port});
  address = "127.0.0.2";
  ASSERT_TRUE(eventually([&] { return engine->discovery_servers() == 1; }));

  // A gateway that only knows the new address finds the engine through it.
  ParticipantOptions newcomer = loopback.options("gateway");
  newcomer.discovery = {SocketAddress{"127.0.0.2", port}};
  const auto gateway = DdsLoopback::join(newcomer);
  auto writer = gateway->writer(kOrders, market.front()).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));
  ASSERT_TRUE(writer.write(order(1, 7, 1)));
  EXPECT_THAT(gateway_seqs(collect(reader, 1)), ElementsAre(1));
}

// What it is looking for changes address twice, and each time the server announces itself again
// with nothing new in it. Whoever comes after that must still hear of the server's own writers
// and readers (§ Messaging; the library's patch `announced-again.patch`).
TEST(Dds, ANewcomerLearnsWhatAServerWritesHoweverOftenItAnnouncedItself) {
  DdsLoopback loopback;
  loopback.stop_server();
  const std::uint16_t port = loopback.server_address().port;
  std::atomic<const char*> address{"127.0.0.3"};
  std::atomic<int> asked{0};
  const SocketAddress here{"127.0.0.1", test::free_udp_port()};
  ParticipantOptions options = loopback.options("data-service-1");
  options.serve = here;
  options.discovery = {SocketAddress{"other.test", port}};
  options.resolver = [&](const std::string&) {
    ++asked;
    return std::vector<std::string>{address.load()};
  };
  const auto server = DdsLoopback::join(options);
  const std::vector<std::string> market{market_partition(1)};
  auto writer = server->writer(kOrders, market.front()).value();
  for (const char* const next : {"127.0.0.4", "127.0.0.5"}) {
    address = next;
    const int before = asked;
    ASSERT_TRUE(eventually([&] { return asked >= before + 2; }));
  }

  ParticipantOptions newcomer = loopback.options("data-service-2");
  newcomer.serve = SocketAddress{"127.0.0.2", port};
  newcomer.discovery = {here};
  const auto second = DdsLoopback::join(newcomer);
  auto reader = second->reader(kOrders, market).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));
  ASSERT_TRUE(eventually([&] { return reader.matched() == 1; }));
  ASSERT_TRUE(writer.write(order(1, 7, 1)));
  EXPECT_THAT(gateway_seqs(collect(reader, 1)), ElementsAre(1));
}

TEST(Dds, PeersThatAlreadyMatchedKeepTalkingWithoutTheDiscoveryServer) {
  DdsLoopback loopback;
  const auto gateway = loopback.join("gateway");
  const auto engine = loopback.join("engine");
  const std::vector<std::string> market{market_partition(1)};
  auto writer = gateway->writer(kOrders, market.front()).value();
  auto reader = engine->reader(kOrders, market).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }));

  loopback.stop_server();
  ASSERT_TRUE(eventually([&] { return gateway->discovery_servers() == 0; }));
  EXPECT_EQ(writer.matched(), 1);
  ASSERT_TRUE(writer.write(order(1, 7, 1)));
  EXPECT_THAT(gateway_seqs(collect(reader, 1)), ElementsAre(1));
}

// § Messaging, "Several discovery servers": each copy of the data service hosts one, and everybody
// knows them all.
TEST(Dds, TheOthersGoOnFindingEachOtherWhenOneOfTheDiscoveryServersIsGone) {
  DdsLoopback loopback;
  loopback.stop_server();
  const SocketAddress first_address = loopback.server_address();
  const SocketAddress second_address{"127.0.0.1", test::free_udp_port()};
  const auto options = [&](const char* name) {
    ParticipantOptions made = loopback.options(name);
    made.discovery = {first_address, second_address};
    return made;
  };
  const auto copy = [&](const char* name, const SocketAddress& address) {
    ParticipantOptions made = options(name);
    made.serve = address;
    return DdsLoopback::join(made);
  };
  const std::vector<std::string> market{market_partition(1)};
  auto first = copy("data-service-1", first_address);
  const auto second = copy("data-service-2", second_address);
  const auto engine = DdsLoopback::join(options("engine"));
  auto from_engine = engine->writer(kExecutionReports, market.front()).value();
  auto at_first = first->reader(kExecutionReports, market).value();
  auto at_second = second->reader(kExecutionReports, market).value();
  ASSERT_TRUE(eventually([&] { return from_engine.matched() == 2; }));
  // The copies hear each other.
  auto between = first->writer(kOrders, market.front()).value();
  auto there = second->reader(kOrders, market).value();
  ASSERT_TRUE(eventually([&] { return between.matched() == 1; }));

  first.reset();
  ASSERT_TRUE(eventually([&] { return from_engine.matched() == 1; }));
  // Someone who comes now finds everybody through the server that is left.
  const auto gateway = DdsLoopback::join(options("gateway"));
  const std::vector<std::string> own{market.front()};
  auto at_gateway = gateway->reader(kExecutionReports, own).value();
  ASSERT_TRUE(eventually([&] { return from_engine.matched() == 2; }));
  ASSERT_TRUE(from_engine.write(report(7, 1)));
  EXPECT_EQ(collect(at_gateway, 1).size(), 1U);
  EXPECT_EQ(collect(at_second, 1).size(), 1U);

  // And the first is one of them again when it is back.
  first = copy("data-service-1", first_address);
  auto again = first->reader(kExecutionReports, market).value();
  ASSERT_TRUE(eventually([&] { return from_engine.matched() == 3; }));
  ASSERT_TRUE(from_engine.write(report(7, 2)));
  EXPECT_EQ(collect(again, 1).size(), 1U);
}

TEST(Dds, TcpCarriesDiscoveryAndTraffic) {
  const DdsLoopback loopback(DdsTransport::tcp);
  ParticipantOptions network_only = loopback.options("gateway");
  network_only.shared_memory = false;
  const auto gateway = DdsLoopback::join(network_only);
  network_only.name = "engine";
  const auto engine = DdsLoopback::join(network_only);

  const std::vector<std::string> market{market_partition(1)};
  auto writer = gateway->writer(kOrders, market.front()).value();
  auto reader = engine->reader(kOrders, market).value();
  ASSERT_TRUE(eventually([&] { return writer.matched() == 1; }))
      << gateway->discovery_servers() << gateway->peers() << engine->discovery_servers()
      << engine->peers();
  for (std::uint64_t seq = 1; seq <= 3; ++seq) {
    ASSERT_TRUE(writer.write(order(1, 7, seq)));
  }
  EXPECT_THAT(gateway_seqs(collect(reader, 3)), ElementsAre(1, 2, 3));
}

/// What a write of an execution report costs its writer, in microseconds, with `gateways`
/// readers that each filter for their own reports and one that reads them all.
double microseconds_a_report(int gateways, bool our_filter) {
  const DdsLoopback loopback;
  const auto engine = loopback.join("engine");
  const std::vector<std::string> partition{market_partition(1)};
  auto writer = engine->writer(kExecutionReports, partition.front()).value();
  std::vector<std::unique_ptr<Participant>> others;
  std::vector<Reader<wire::ExecutionReport>> readers;
  for (int i = 0; i <= gateways; ++i) {
    others.push_back(loopback.join("reader-" + std::to_string(i)));
    if (i < gateways) {
      ContentFilter mine = gateway_filter(std::uint64_t{100} + static_cast<std::uint64_t>(i));
      if (!our_filter) {
        mine.filter_class.clear();
      }
      readers.push_back(others.back()->reader(kExecutionReports, partition, &mine).value());
    } else {
      readers.push_back(others.back()->reader(kExecutionReports, partition).value());
    }
  }
  EXPECT_TRUE(eventually([&] {
    return std::ranges::all_of(readers, [](const auto& reader) { return reader.matched() == 1; });
  }));
  wire::ExecutionReport report;
  report.market_id(1);
  report.gateway_id(100);
  report.symbol("QUILO");
  constexpr int kWrites = 4000;
  std::size_t taken_by_another = 0;
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < kWrites; ++i) {
    report.stream_seq(static_cast<std::uint64_t>(i) + 1);
    EXPECT_TRUE(writer.write(report));
    if (i % 64 == 0) {
      for (std::size_t reader = 0; reader < readers.size(); ++reader) {
        const std::size_t taken = readers[reader].take([](const wire::ExecutionReport&) {});
        taken_by_another += reader != 0 && reader + 1 != readers.size() ? taken : 0;
      }
    }
  }
  const auto took = std::chrono::steady_clock::now() - start;
  EXPECT_EQ(taken_by_another, 0U) << "a gateway was given another gateway's reports";
  return std::chrono::duration<double, std::micro>(took).count() / kWrites;
}

// Fast DDS 3.6.3's own filter (DDS SQL) evaluates `gateway_id = %0` through the type's
// run-time description: measured in a release build, a write of an execution report costs
// its writer 27 us with one plain reader, 120 us with one filtered reader, 244 us with two
// and a plain one, 455 us with four. That held the engine's publisher to some four thousand
// reports a second. Our filter class reads the field where it is in the encoded report: 28 us
// with two filtered readers and a plain one.
//
// What the test holds is that each gateway is given its own reports and no other's, with
// either filter. What the two cost it only says: under ThreadSanitizer on the CI runner both
// came to 4 us a write, so no ratio between them is a fact about every build.
TEST(Dds, AGatewayIsGivenOnlyItsOwnReportsAndWhatItsFilterCostsIsSaid) {
  const double plain = microseconds_a_report(0, true);
  const double ours = microseconds_a_report(2, true);
  const double sql = microseconds_a_report(2, false);
  GTEST_LOG_(INFO) << "a write with a plain reader " << plain << " us; with two gateways' "
                   << "filters besides " << ours << " us; with Fast DDS's own filter " << sql
                   << " us";
}

}  // namespace
}  // namespace dse::dds
