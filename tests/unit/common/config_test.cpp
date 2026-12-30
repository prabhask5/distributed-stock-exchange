#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "dse/common/config.hpp"

namespace dse {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

TEST(Config, DefaultsMatchTheDocumentedTable) {
  const auto loaded = load_config(Component::matching_engine, {});
  ASSERT_TRUE(loaded.has_value());
  const Config& config = loaded->config;
  EXPECT_EQ(config.domain_id, 0U);
  EXPECT_THAT(config.discovery, ElementsAre(SocketAddress{"127.0.0.1", 11811}));
  EXPECT_FALSE(config.discovery_server.has_value());
  EXPECT_FALSE(config.node_name.empty());
  EXPECT_EQ(config.health_addr, (SocketAddress{"0.0.0.0", 8081}));
  EXPECT_EQ(config.log_level, LogLevel::info);
  EXPECT_EQ(config.data_dir, "/var/lib/dse");
  EXPECT_THAT(config.dds_interfaces, IsEmpty());
  EXPECT_EQ(config.dds_max_message, 1400U);
  EXPECT_EQ(config.dds_transport, DdsTransport::udp);
  EXPECT_THAT(loaded->warnings, IsEmpty());
}

TEST(Config, OnlyTheDataServiceRunsADiscoveryServerByDefault) {
  EXPECT_EQ(load_config(Component::data_service, {})->config.discovery_server,
            (SocketAddress{"0.0.0.0", 11811}));
  EXPECT_FALSE(load_config(Component::matching_engine, {})->config.discovery_server.has_value());
  EXPECT_FALSE(load_config(Component::fix_gateway, {})->config.discovery_server.has_value());
}

TEST(Config, TheDataServiceHasOptionsOfItsOwn) {
  const auto defaults = load_config(Component::data_service, {});
  ASSERT_TRUE(defaults.has_value());
  EXPECT_EQ(defaults->config.seed_dir, "/usr/share/dse/seed");
  EXPECT_FALSE(defaults->config.seed_reset);
  EXPECT_EQ(defaults->config.shard, 0U);
  EXPECT_EQ(defaults->config.guest_idle_days, 30U);
  EXPECT_EQ(defaults->config.retention_days, 365U);
  EXPECT_EQ(defaults->config.print_days, 1U);
  EXPECT_EQ(defaults->config.bot_history_hours, 1U);
  EXPECT_EQ(defaults->config.account_history, 10'000U);

  const auto set =
      load_config(Component::data_service,
                  {{"DSE_SEED", "reset"}, {"DSE_SEED_DIR", "/etc/dse/seed"}, {"DSE_SHARD", "3"}});
  ASSERT_TRUE(set.has_value());
  EXPECT_TRUE(set->config.seed_reset);
  EXPECT_EQ(set->config.seed_dir, "/etc/dse/seed");
  EXPECT_EQ(set->config.shard, 3U);

  const auto wrong =
      load_config(Component::data_service,
                  {{"DSE_SEED", "always"}, {"DSE_SEED_DIR", "seed"}, {"DSE_SHARD", "many"}});
  ASSERT_FALSE(wrong.has_value());
  EXPECT_THAT(wrong.error(), ElementsAre("DSE_SEED: 'always' is not one of auto, reset",
                                         "DSE_SEED_DIR: 'seed' is not an absolute path",
                                         "DSE_SHARD: 'many' is not a shard number (0 to 1023)"));
}

TEST(Config, TheMatchingEngineHasOptionsOfItsOwn) {
  const auto defaults = load_config(Component::matching_engine, {});
  ASSERT_TRUE(defaults.has_value());
  EXPECT_THAT(defaults->config.markets, IsEmpty());
  EXPECT_EQ(defaults->config.engine_threads, 1U);
  EXPECT_EQ(defaults->config.idle, "adaptive");
  EXPECT_THAT(defaults->config.cpu_affinity, IsEmpty());
  EXPECT_TRUE(defaults->config.journal_sync);
  EXPECT_EQ(defaults->config.journal_segment_records, 2'097'152U);
  EXPECT_EQ(defaults->config.max_orders, 4'000'000U);
  EXPECT_EQ(defaults->config.retransmit_window, 262'144U);
  EXPECT_EQ(defaults->config.snapshot_records, 5'000'000U);
  EXPECT_EQ(defaults->config.snapshot_interval_ms, 1000U);

  const auto set = load_config(Component::matching_engine, {{"DSE_MARKETS", "main, growth"},
                                                            {"DSE_ENGINE_THREADS", "2"},
                                                            {"DSE_IDLE", "spin"},
                                                            {"DSE_CPU_AFFINITY", "2,3, 5"},
                                                            {"DSE_JOURNAL_SYNC", "none"},
                                                            {"DSE_JOURNAL_SEGMENT_RECORDS", "4096"},
                                                            {"DSE_MAX_ORDERS", "50000"},
                                                            {"DSE_RETRANSMIT_WINDOW", "2000"},
                                                            {"DSE_SNAPSHOT_RECORDS", "100"},
                                                            {"DSE_SNAPSHOT_INTERVAL", "0"}});
  ASSERT_TRUE(set.has_value());
  EXPECT_THAT(set->config.markets, ElementsAre("main", "growth"));
  EXPECT_EQ(set->config.engine_threads, 2U);
  EXPECT_EQ(set->config.idle, "spin");
  EXPECT_THAT(set->config.cpu_affinity, ElementsAre(2U, 3U, 5U));
  EXPECT_FALSE(set->config.journal_sync);
  EXPECT_EQ(set->config.journal_segment_records, 4096U);
  EXPECT_EQ(set->config.max_orders, 50'000U);
  EXPECT_EQ(set->config.retransmit_window, 2000U);
  EXPECT_EQ(set->config.snapshot_records, 100U);
  EXPECT_EQ(set->config.snapshot_interval_ms, 0U);

  const auto wrong =
      load_config(Component::matching_engine, {{"DSE_MARKETS", "main,,growth"},
                                               {"DSE_ENGINE_THREADS", "0"},
                                               {"DSE_IDLE", "sleep"},
                                               {"DSE_CPU_AFFINITY", "2,x"},
                                               {"DSE_JOURNAL_SYNC", "always"},
                                               {"DSE_JOURNAL_SEGMENT_RECORDS", "100"},
                                               {"DSE_MAX_ORDERS", "10"},
                                               {"DSE_RETRANSMIT_WINDOW", "-1"},
                                               {"DSE_SNAPSHOT_RECORDS", "0"},
                                               {"DSE_SNAPSHOT_INTERVAL", "often"}});
  ASSERT_FALSE(wrong.has_value());
  EXPECT_THAT(
      wrong.error(),
      UnorderedElementsAre(
          "DSE_MARKETS: '' is not a market name (a comma-separated list, or 'all')",
          "DSE_ENGINE_THREADS: '0' is not a number of threads (1 to 64)",
          "DSE_IDLE: 'sleep' is not one of spin, adaptive, park",
          "DSE_CPU_AFFINITY: 'x' is not a processor number (0 to 1023) (a comma-separated list, "
          "or 'off')",
          "DSE_JOURNAL_SYNC: 'always' is not one of batch, none",
          "DSE_JOURNAL_SEGMENT_RECORDS: '100' is not a number of records (4096 to 16777216)",
          "DSE_MAX_ORDERS: '10' is not a number of orders (1000 to 100000000)",
          "DSE_RETRANSMIT_WINDOW: '-1' is not a number of messages (1000 to 100000000)",
          "DSE_SNAPSHOT_RECORDS: '0' is not a number of records (1 to 1000000000000)",
          "DSE_SNAPSHOT_INTERVAL: 'often' is not a number of milliseconds (0 to 3600000)"));
}

// § Simulator: the simulator is off unless asked for, with a seed of its own unless given one.
TEST(Config, TheSimulatorIsOffUnlessAskedForAndItsSeedAndRateAreNumbers) {
  const auto defaults = load_config(Component::fix_gateway, {});
  ASSERT_TRUE(defaults.has_value());
  EXPECT_FALSE(defaults->config.sim);
  EXPECT_EQ(defaults->config.sim_seed, 0U);
  EXPECT_EQ(defaults->config.sim_rate, 100U);
  const auto set = load_config(Component::fix_gateway,
                               {{"DSE_SIM", "on"}, {"DSE_SIM_SEED", "42"}, {"DSE_SIM_RATE", "5"}});
  ASSERT_TRUE(set.has_value());
  EXPECT_TRUE(set->config.sim);
  EXPECT_EQ(set->config.sim_seed, 42U);
  EXPECT_EQ(set->config.sim_rate, 5U);
  const auto wrong = load_config(
      Component::fix_gateway, {{"DSE_SIM", "yes"}, {"DSE_SIM_SEED", "0"}, {"DSE_SIM_RATE", "0"}});
  ASSERT_FALSE(wrong.has_value());
  EXPECT_THAT(
      wrong.error(),
      UnorderedElementsAre("DSE_SIM: 'yes' is not one of on, off",
                           HasSubstr("DSE_SIM_SEED: '0' is not a seed"),
                           HasSubstr("DSE_SIM_RATE: '0' is not a number of messages a second")));
}

TEST(Config, TrustedProxiesAreAddressesOrNetworksAndTheirHeaderIsAName) {
  const auto defaults = load_config(Component::fix_gateway, {});
  ASSERT_TRUE(defaults.has_value());
  EXPECT_TRUE(defaults->config.trusted_proxies.empty());
  EXPECT_EQ(defaults->config.address_header, "x-forwarded-for");
  const auto set = load_config(Component::fix_gateway,
                               {{"DSE_TRUSTED_PROXIES", "10.0.0.0/8, 192.0.2.7,fd00::/8"},
                                {"DSE_CLIENT_ADDRESS_HEADER", "CF-Connecting-IP"}});
  ASSERT_TRUE(set.has_value());
  EXPECT_THAT(set->config.trusted_proxies, ElementsAre("10.0.0.0/8", "192.0.2.7", "fd00::/8"));
  EXPECT_EQ(set->config.address_header, "cf-connecting-ip");
  const auto wrong = load_config(Component::fix_gateway, {{"DSE_TRUSTED_PROXIES", "traefik"},
                                                          {"DSE_CLIENT_ADDRESS_HEADER", "a b"}});
  ASSERT_FALSE(wrong.has_value());
  EXPECT_THAT(wrong.error(),
              UnorderedElementsAre(
                  HasSubstr("DSE_TRUSTED_PROXIES: 'traefik' is not an address or a network"),
                  "DSE_CLIENT_ADDRESS_HEADER: 'a b' is not the name of a header"));
}

// In the all-in-one image the three components share one environment: what
// is another component's is neither applied, nor checked, nor warned about.
TEST(Config, AnotherComponentsOptionIsPassedOverInSilence) {
  for (const Component component : {Component::matching_engine, Component::fix_gateway}) {
    const auto loaded = load_config(component, {{"DSE_SEED", "always"}, {"DSE_SHARD", "3"}});
    ASSERT_TRUE(loaded.has_value());
    EXPECT_THAT(loaded->warnings, IsEmpty());
    EXPECT_FALSE(loaded->config.seed_reset);
    EXPECT_EQ(loaded->config.shard, 0U);
    EXPECT_TRUE(loaded->config.seed_dir.empty());
  }
}

TEST(Config, ReadsEveryVariableFromTheEnvironment) {
  const auto loaded = load_config(Component::data_service,
                                  {{"DSE_DOMAIN_ID", "7"},
                                   {"DSE_DISCOVERY", "a.example.com:11811, b.example.com:11812"},
                                   {"DSE_DISCOVERY_SERVER", "off"},
                                   {"DSE_NODE_NAME", "engine-1"},
                                   {"DSE_HEALTH_ADDR", "127.0.0.1:9000"},
                                   {"DSE_LOG_LEVEL", "trace"},
                                   {"DSE_DATA_DIR", "/data"},
                                   {"DSE_DDS_INTERFACES", "eth0, 10.0.1.5"},
                                   {"DSE_DDS_MAX_MESSAGE", "9000"},
                                   {"DSE_DDS_SHARED_MEMORY", "on"},
                                   {"DSE_DDS_TRANSPORT", "tcp"}});
  ASSERT_TRUE(loaded.has_value());
  const Config& config = loaded->config;
  EXPECT_EQ(config.domain_id, 7U);
  EXPECT_THAT(config.discovery, ElementsAre(SocketAddress{"a.example.com", 11811},
                                            SocketAddress{"b.example.com", 11812}));
  EXPECT_FALSE(config.discovery_server.has_value());
  EXPECT_EQ(config.node_name, "engine-1");
  EXPECT_EQ(config.health_addr, (SocketAddress{"127.0.0.1", 9000}));
  EXPECT_EQ(config.log_level, LogLevel::trace);
  EXPECT_EQ(config.data_dir, "/data");
  EXPECT_THAT(config.dds_interfaces, ElementsAre("eth0", "10.0.1.5"));
  EXPECT_EQ(config.dds_max_message, 9000U);
  EXPECT_EQ(config.dds_transport, DdsTransport::tcp);
  EXPECT_TRUE(config.dds_shared_memory);
}

TEST(Config, ReportsEveryErrorAtOnce) {
  const auto loaded = load_config(Component::fix_gateway, {{"DSE_DOMAIN_ID", "233"},
                                                           {"DSE_DISCOVERY", "a:1,,b:2"},
                                                           {"DSE_DISCOVERY_SERVER", "on"},
                                                           {"DSE_NODE_NAME", "has space"},
                                                           {"DSE_HEALTH_ADDR", "nowhere"},
                                                           {"DSE_LOG_LEVEL", "loud"},
                                                           {"DSE_DATA_DIR", "relative/path"},
                                                           {"DSE_DDS_INTERFACES", "eth0,,lo"},
                                                           {"DSE_DDS_MAX_MESSAGE", "100"},
                                                           {"DSE_DDS_SHARED_MEMORY", "maybe"},
                                                           {"DSE_DDS_TRANSPORT", "pigeon"}});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_THAT(
      loaded.error(),
      ElementsAre("DSE_DATA_DIR: 'relative/path' is not an absolute path",
                  "DSE_DDS_INTERFACES: '' is not an interface name or IPv4 address (a "
                  "comma-separated list, or 'auto')",
                  "DSE_DDS_MAX_MESSAGE: '100' is not a datagram size (576 to 65500 bytes)",
                  "DSE_DDS_SHARED_MEMORY: 'maybe' is not one of on, off",
                  "DSE_DDS_TRANSPORT: 'pigeon' is not one of udp, tcp",
                  "DSE_DISCOVERY: '' is not host:port (missing port)",
                  "DSE_DISCOVERY_SERVER: 'on' is not host:port (missing port), and is not 'off'",
                  "DSE_DOMAIN_ID: '233' is not a DDS domain id (0 to 232)",
                  "DSE_HEALTH_ADDR: 'nowhere' is not host:port (missing port)",
                  "DSE_LOG_LEVEL: 'loud' is not one of trace, debug, info, warn, error",
                  "DSE_NODE_NAME: 'has space' is not a node name (1 to 63 letters, digits, '.', "
                  "'-' or '_')"));
}

TEST(Config, WarnsAboutUnknownDseVariablesAndIgnoresOtherVariables) {
  const auto loaded = load_config(Component::fix_gateway,
                                  {{"DSE_HEALTH_ADR", "127.0.0.1:1"}, {"PATH", "/usr/bin"}});
  ASSERT_TRUE(loaded.has_value());
  EXPECT_THAT(loaded->warnings, ElementsAre("DSE_HEALTH_ADR: unknown variable, ignored"));
}

TEST(Config, SaysNothingOfWhatIsTheDeploymentsInAnEnvironmentTheyShare) {
  const auto loaded = load_config(
      Component::data_service,
      {{"DSE_MODE", "gateway"}, {"DSE_VERSION", "1.2.0"}, {"DSE_OWNER", ""}, {"DSE_SIM", "on"}});
  ASSERT_TRUE(loaded.has_value());
  EXPECT_THAT(loaded->warnings, ElementsAre());
}

TEST(Config, FileOverridesDefaults) {
  const auto loaded = load_config(Component::matching_engine, {},
                                  "health_addr = \"127.0.0.1:9100\"\n"
                                  "log_level = \"debug\"\n"
                                  "domain_id = 12\n",
                                  "dse.toml");
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded->config.health_addr, (SocketAddress{"127.0.0.1", 9100}));
  EXPECT_EQ(loaded->config.log_level, LogLevel::debug);
  EXPECT_EQ(loaded->config.domain_id, 12U);
  EXPECT_EQ(loaded->config.data_dir, "/var/lib/dse");
}

TEST(Config, EnvironmentOverridesFile) {
  const auto loaded = load_config(Component::matching_engine, {{"DSE_LOG_LEVEL", "error"}},
                                  "log_level = \"debug\"\nnode_name = \"from-file\"\n", "dse.toml");
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded->config.log_level, LogLevel::error);
  EXPECT_EQ(loaded->config.node_name, "from-file");
}

TEST(Config, FileErrorsNameTheFileAndAreReportedWithEnvironmentErrors) {
  const auto loaded = load_config(Component::matching_engine, {{"DSE_DOMAIN_ID", "x"}},
                                  "log_level = \"loud\"\n"
                                  "helth_addr = \"127.0.0.1:1\"\n"
                                  "data_dir = true\n",
                                  "dse.toml");
  ASSERT_FALSE(loaded.has_value());
  EXPECT_THAT(loaded.error(), SizeIs(4));
  EXPECT_THAT(
      loaded.error(),
      Contains("dse.toml: log_level: 'loud' is not one of trace, debug, info, warn, error"));
  EXPECT_THAT(loaded.error(), Contains("dse.toml: unknown key 'helth_addr'"));
  EXPECT_THAT(loaded.error(), Contains("dse.toml: data_dir: must be a string or an integer"));
  EXPECT_THAT(loaded.error(), Contains("DSE_DOMAIN_ID: 'x' is not a DDS domain id (0 to 232)"));
}

// Found by the config_toml fuzz target: reading a float as an integer was undefined behaviour.
TEST(Config, FloatValueInFileIsATypeErrorEvenWhenOutOfIntegerRange) {
  const auto loaded = load_config(Component::matching_engine, {},
                                  "domain_id = 8.9e19\nhealth_addr = 1.5\n", "dse.toml");
  ASSERT_FALSE(loaded.has_value());
  EXPECT_THAT(loaded.error(), ElementsAre("dse.toml: domain_id: must be a string or an integer",
                                          "dse.toml: health_addr: must be a string or an integer"));
}

TEST(Config, MalformedFileIsOneErrorWithItsLine) {
  const auto loaded =
      load_config(Component::matching_engine, {}, "log_level = \"info\"\nnot toml\n", "dse.toml");
  ASSERT_FALSE(loaded.has_value());
  ASSERT_THAT(loaded.error(), SizeIs(1));
  EXPECT_THAT(loaded.error().front(), HasSubstr("dse.toml: line 2: "));
}

TEST(Config, MissingFileIsAnError) {
  const auto loaded =
      load_config(Component::matching_engine, {{"DSE_CONFIG", "/nonexistent/dse.toml"}});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_THAT(loaded.error(), ElementsAre("DSE_CONFIG: cannot read '/nonexistent/dse.toml'"));
}

TEST(Config, ComponentNamesAreTheBinarySuffixes) {
  EXPECT_EQ(component_name(Component::matching_engine), "matching-engine");
  EXPECT_EQ(component_name(Component::data_service), "data-service");
  EXPECT_EQ(component_name(Component::fix_gateway), "fix-gateway");
}

}  // namespace
}  // namespace dse
