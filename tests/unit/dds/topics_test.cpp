#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <set>
#include <string_view>

#include "dse/dds/participant.hpp"
#include "dse/dds/topics.hpp"

namespace dse::dds {
namespace {

using ::testing::ElementsAre;

struct Row {
  std::string_view name;
  Reliability reader_reliability;
  Durability durability;
  std::int32_t history_depth;
  bool reader_keeps_all;
  bool keyed;
  Partitioning partitioning;
};

// The topic table of § Messaging. Names are a wire contract: a change here is a
// new major version of the topic.
constexpr std::array<Row, 34> kSpecTable{{
    {"dse.orders.v1", Reliability::reliable, Durability::volatile_, 8192, true, false,
     Partitioning::market},
    {"dse.exec.v1", Reliability::reliable, Durability::volatile_, 8192, false, false,
     Partitioning::market},
    {"dse.md.v1", Reliability::reliable, Durability::volatile_, 4096, false, false,
     Partitioning::market},
    {"dse.exec.bundle.v1", Reliability::reliable, Durability::volatile_, 256, false, false,
     Partitioning::market},
    {"dse.md.bundle.v1", Reliability::reliable, Durability::volatile_, 256, false, false,
     Partitioning::market},
    {"dse.orders.bundle.v1", Reliability::reliable, Durability::volatile_, 1024, true, false,
     Partitioning::market},
    {"dse.snapshot.v1", Reliability::best_effort, Durability::volatile_, 64, false, false,
     Partitioning::market},
    {"dse.retransmit.request.v1", Reliability::reliable, Durability::volatile_, 8192, true, false,
     Partitioning::market},
    {"dse.retransmit.reply.v1", Reliability::reliable, Durability::volatile_, 8192, false, false,
     Partitioning::market},
    {"dse.engine.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.node.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.ref.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.rpc.request.v1", Reliability::reliable, Durability::volatile_, 8192, true, false,
     Partitioning::shard},
    {"dse.rpc.reply.v1", Reliability::reliable, Durability::volatile_, 8192, true, false,
     Partitioning::shard},
    {"dse.account.v1", Reliability::reliable, Durability::volatile_, 8192, true, false,
     Partitioning::shard},
    {"dse.relay.v1", Reliability::reliable, Durability::volatile_, 8192, false, false,
     Partitioning::gateway},
    {"dse.copy.v1", Reliability::reliable, Durability::volatile_, 1024, false, false,
     Partitioning::shard},
    {"dse.times.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.firms.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.results.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.floor.v1", Reliability::reliable, Durability::transient_local, 2048, false, false,
     Partitioning::none},
    {"dse.news.ask.v1", Reliability::reliable, Durability::volatile_, 64, false, false,
     Partitioning::none},
    {"dse.news.v1", Reliability::reliable, Durability::transient_local, 128, false, false,
     Partitioning::none},
    {"dse.said.v1", Reliability::reliable, Durability::transient_local, 512, false, false,
     Partitioning::none},
    {"dse.company.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.race.v1", Reliability::reliable, Durability::transient_local, 128, false, false,
     Partitioning::none},
    {"dse.quoting.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.closed.v1", Reliability::reliable, Durability::transient_local, 1, false, false,
     Partitioning::none},
    {"dse.record.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.day.v1", Reliability::reliable, Durability::transient_local, 8, false, false,
     Partitioning::none},
    {"dse.pause.v1", Reliability::reliable, Durability::transient_local, 1, false, false,
     Partitioning::none},
    {"dse.fortune.v1", Reliability::reliable, Durability::transient_local, 1, false, true,
     Partitioning::none},
    {"dse.exchange.v1", Reliability::reliable, Durability::transient_local, 1, false, false,
     Partitioning::none},
    {"dse.margin.v1", Reliability::reliable, Durability::volatile_, 256, false, false,
     Partitioning::none},
}};

TEST(Topics, EveryTopicHasTheNameAndQosOfTheTable) {
  ASSERT_EQ(kAllTopics.size(), kSpecTable.size());
  for (std::size_t i = 0; i < kSpecTable.size(); ++i) {
    const TopicDescription& topic = *kAllTopics.at(i);
    const Row& row = kSpecTable.at(i);
    SCOPED_TRACE(row.name);
    EXPECT_EQ(topic.name, row.name);
    // Every writer is reliable; the periodic snapshot is what a reader may take best-effort.
    EXPECT_EQ(topic.reliability, Reliability::reliable);
    EXPECT_EQ(topic.reader_reliability, row.reader_reliability);
    EXPECT_EQ(topic.durability, row.durability);
    // No writer waits for a reader: each keeps so many samples and lets the oldest go.
    EXPECT_EQ(topic.history_depth, row.history_depth);
    EXPECT_EQ(topic.reader_keeps_all, row.reader_keeps_all);
    EXPECT_EQ(topic.keyed, row.keyed);
    EXPECT_EQ(topic.partitioning, row.partitioning);
  }
}

TEST(Topics, NamesAreUnique) {
  std::set<std::string_view> names;
  for (const TopicDescription* topic : kAllTopics) {
    EXPECT_TRUE(names.insert(topic->name).second) << topic->name;
  }
}

TEST(Topics, PartitionsAreNamedAfterTheMarketOrShard) {
  EXPECT_EQ(market_partition(0), "m0");
  EXPECT_EQ(market_partition(65535), "m65535");
  EXPECT_EQ(shard_partition(3), "s3");
}

TEST(Topics, AGatewayFiltersExecutionReportsOnItsId) {
  const ContentFilter filter = gateway_filter(18'446'744'073'709'551'615ULL);
  EXPECT_EQ(filter.expression, "gateway_id = %0");
  EXPECT_THAT(filter.parameters, ElementsAre("18446744073709551615"));
}

TEST(Resolve, ANumericAddressResolvesToItself) {
  EXPECT_THAT(resolve_host("127.0.0.1"), ElementsAre("127.0.0.1"));
  EXPECT_THAT(resolve_host("10.1.2.3"), ElementsAre("10.1.2.3"));
}

TEST(Resolve, ANameWithoutAnAddressResolvesToNothing) {
  // .invalid never resolves (RFC 6761).
  EXPECT_TRUE(resolve_host("no-such-host.invalid").empty());
}

TEST(Resolve, ASwarmServicesTasksArePreferredToItsVirtualAddress) {
  std::vector<std::string> asked;
  const Resolver swarm = [&asked](const std::string& host) -> std::vector<std::string> {
    asked.push_back(host);
    if (host == "tasks.discovery") {
      return {"10.0.1.7", "10.0.1.9"};
    }
    return host == "discovery" ? std::vector<std::string>{"10.0.1.2"} : std::vector<std::string>{};
  };
  EXPECT_THAT(resolve_discovery_host("discovery", swarm), ElementsAre("10.0.1.7", "10.0.1.9"));
  EXPECT_THAT(asked, ElementsAre("tasks.discovery"));
}

TEST(Resolve, ANameWithoutTasksResolvesAsItIs) {
  const Resolver plain = [](const std::string& host) -> std::vector<std::string> {
    return host == "discovery" ? std::vector<std::string>{"172.18.0.2"}
                               : std::vector<std::string>{};
  };
  EXPECT_THAT(resolve_discovery_host("discovery", plain), ElementsAre("172.18.0.2"));
  EXPECT_TRUE(resolve_discovery_host("elsewhere", plain).empty());
}

TEST(Resolve, ANumericAddressIsNotLookedUpAsAService) {
  std::vector<std::string> asked;
  const Resolver recording = [&asked](const std::string& host) -> std::vector<std::string> {
    asked.push_back(host);
    return {host};
  };
  EXPECT_THAT(resolve_discovery_host("10.0.1.2", recording), ElementsAre("10.0.1.2"));
  EXPECT_THAT(asked, ElementsAre("10.0.1.2"));
}

TEST(Resolve, LoopbackIsReachedFromLoopback) {
  EXPECT_EQ(local_address_towards("127.0.0.1"), "127.0.0.1");
}

TEST(Resolve, ANameIsNotAnAddressToRouteTo) {
  EXPECT_FALSE(local_address_towards("example.com").has_value());
}

TEST(Options, ComeFromTheSharedConfiguration) {
  const auto loaded =
      load_config(Component::data_service, {{"DSE_DOMAIN_ID", "9"},
                                            {"DSE_DISCOVERY", "discovery.example.com:11900"},
                                            {"DSE_DISCOVERY_SERVER", "10.0.0.1:11900"},
                                            {"DSE_NODE_NAME", "data-1"},
                                            {"DSE_DDS_INTERFACES", "eth1"},
                                            {"DSE_DDS_MAX_MESSAGE", "1200"},
                                            {"DSE_DDS_TRANSPORT", "tcp"}});
  ASSERT_TRUE(loaded.has_value());

  const ParticipantOptions participant = ParticipantOptions::from(loaded->config);
  EXPECT_EQ(participant.domain_id, 9U);
  EXPECT_THAT(participant.discovery, ElementsAre(SocketAddress{"discovery.example.com", 11900}));
  EXPECT_EQ(participant.name, "data-1");
  EXPECT_THAT(participant.interfaces, ElementsAre("eth1"));
  EXPECT_EQ(participant.max_message, 1200U);
  EXPECT_EQ(participant.transport, DdsTransport::tcp);
  EXPECT_EQ(participant.lease, std::chrono::seconds(5));

  const auto from_config = DiscoveryServerOptions::from(loaded->config);
  ASSERT_TRUE(from_config.has_value());
  const DiscoveryServerOptions server = from_config.value_or(DiscoveryServerOptions{});
  EXPECT_EQ(server.domain_id, 9U);
  EXPECT_EQ(server.listen, (SocketAddress{"10.0.0.1", 11900}));
  EXPECT_THAT(server.interfaces, ElementsAre("eth1"));
  EXPECT_EQ(server.max_message, 1200U);
  EXPECT_EQ(server.transport, DdsTransport::tcp);
}

TEST(Options, NoDiscoveryServerWhenItIsOff) {
  const auto loaded = load_config(Component::fix_gateway, {});
  ASSERT_TRUE(loaded.has_value());
  EXPECT_FALSE(DiscoveryServerOptions::from(loaded->config).has_value());
}

}  // namespace
}  // namespace dse::dds
