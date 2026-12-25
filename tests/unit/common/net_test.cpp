#include <gtest/gtest.h>

#include <map>
#include <string>
#include <string_view>

#include "dse/common/net.hpp"

namespace dse {
namespace {

TEST(SocketAddress, ParsesHostAndPort) {
  EXPECT_EQ(parse_socket_address("0.0.0.0:8081"), (SocketAddress{"0.0.0.0", 8081}));
  EXPECT_EQ(parse_socket_address("data-service.example.com:11811"),
            (SocketAddress{"data-service.example.com", 11811}));
  EXPECT_EQ(parse_socket_address("localhost:0"), (SocketAddress{"localhost", 0}));
}

TEST(SocketAddress, ParsesBracketedIpv6) {
  EXPECT_EQ(parse_socket_address("[::1]:8081"), (SocketAddress{"::1", 8081}));
  EXPECT_EQ(parse_socket_address("[::]:65535"), (SocketAddress{"::", 65535}));
}

TEST(SocketAddress, RejectsMalformedText) {
  for (const char* text :
       {"", "localhost", ":8081", "host:", "host:port", "host:65536", "host:-1", "host:80 ",
        "ho st:80", "[::1]", "[::1]8081", "[]:80", "[::g]:80", "::1:80x"}) {
    const auto parsed = parse_socket_address(text);
    ASSERT_FALSE(parsed.has_value()) << text;
    EXPECT_NE(parsed.error().find("is not host:port"), std::string::npos) << parsed.error();
  }
}

TEST(SocketAddress, FormatsBackToConfigurationText) {
  EXPECT_EQ(to_string(SocketAddress{"127.0.0.1", 8081}), "127.0.0.1:8081");
  EXPECT_EQ(to_string(SocketAddress{"::1", 8081}), "[::1]:8081");
}

TEST(SocketAddress, LoopbackReplacesOnlyWildcards) {
  EXPECT_EQ(loopback_for({"0.0.0.0", 8081}), (SocketAddress{"127.0.0.1", 8081}));
  EXPECT_EQ(loopback_for({"::", 8081}), (SocketAddress{"::1", 8081}));
  EXPECT_EQ(loopback_for({"10.0.0.5", 8081}), (SocketAddress{"10.0.0.5", 8081}));
}

/// What `text` names, which the test knows to be an address or a network.
Network network(std::string_view text) {
  const auto parsed = Network::parse(text);
  return parsed ? *parsed : Network{};
}

TEST(Network, ReadsAddressesAndNetworksAndWritesThemTheShortWay) {
  const std::map<std::string, std::string> texts{
      {"10.0.0.2", "10.0.0.2"},           {"10.1.2.3/8", "10.0.0.0/8"},
      {"0.0.0.0/0", "0.0.0.0/0"},         {"192.168.1.255/31", "192.168.1.254/31"},
      {"192.168.1.7/32", "192.168.1.7"},  {"2001:DB8:0:0::1", "2001:db8::1"},
      {"fd12:3456::1/8", "fd00::/8"},     {"::ffff:10.0.0.2", "10.0.0.2"},
      {"2001:db8::1/128", "2001:db8::1"}, {"::/0", "::/0"},
  };
  for (const auto& [text, wanted] : texts) {
    EXPECT_TRUE(Network::parse(text).has_value()) << text;
    EXPECT_EQ(network(text).text(), wanted) << text;
  }
  for (const char* text :
       {"", "proxy", "10.0.0", "10.0.0.256", "10.0.0.0/33", "10.0.0.0/", "/8", "10.0.0.0/8 ",
        "10.0.0.0/-1", "::/129", "2001:db8::g", "[::1]", " ::1"}) {
    EXPECT_FALSE(Network::parse(text).has_value()) << text;
  }
}

TEST(Network, HoldsWhatBeginsWithItsBits) {
  EXPECT_TRUE(network("10.0.0.0/8").holds(network("10.255.0.1")));
  EXPECT_FALSE(network("10.0.0.0/8").holds(network("11.0.0.1")));
  EXPECT_TRUE(network("172.16.0.0/12").holds(network("172.31.255.255")));
  EXPECT_FALSE(network("172.16.0.0/12").holds(network("172.32.0.0")));
  EXPECT_TRUE(network("10.0.0.2").holds(network("::ffff:10.0.0.2")));
  EXPECT_FALSE(network("10.0.0.2").holds(network("10.0.0.0/8")));
  EXPECT_TRUE(network("fd00::/8").holds(network("fdff::1")));
  EXPECT_FALSE(network("fd00::/8").holds(network("10.0.0.2")));
  EXPECT_FALSE(network("0.0.0.0/0").holds(network("2001:db8::1")));
}

TEST(Network, AnAddressIsWithinItsNetworks) {
  EXPECT_EQ(network("203.0.113.7").within(24, 64).text(), "203.0.113.0/24");
  EXPECT_EQ(network("2001:db8:1:2:3:4:5:6").within(24, 64).text(), "2001:db8:1:2::/64");
  EXPECT_EQ(network("203.0.113.7").within(32, 64).text(), "203.0.113.7");
}

}  // namespace
}  // namespace dse
