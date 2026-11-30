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

TEST(Config, DefaultsMatchTheSharedTableOfSpec02) {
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
                                                           {"DSE_DDS_TRANSPORT", "pigeon"}});
  ASSERT_FALSE(loaded.has_value());
  EXPECT_THAT(
      loaded.error(),
      ElementsAre("DSE_DATA_DIR: 'relative/path' is not an absolute path",
                  "DSE_DDS_INTERFACES: '' is not an interface name or IPv4 address (a "
                  "comma-separated list, or 'auto')",
                  "DSE_DDS_MAX_MESSAGE: '100' is not a datagram size (576 to 65500 bytes)",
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
