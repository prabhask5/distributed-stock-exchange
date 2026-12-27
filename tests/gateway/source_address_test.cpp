#include "dse/gateway/source_address.hpp"

#include <gtest/gtest.h>

// § Security: whose address counts when the exchange is behind reverse proxies.

namespace dse::gateway {
namespace {

TEST(SourceAddress, WithoutTrustedProxiesItIsTheConnections) {
  const SourceAddress nobody({});
  EXPECT_EQ(nobody.visitor("10.0.0.2", "203.0.113.7"), "10.0.0.2");
}

// The public instance: a tunnel's container, then the proxy, each with an address of the
// containers' networks that is another after every restart.
TEST(SourceAddress, IsTheFirstFromTheEndThatIsNoProxyOfOurs) {
  const SourceAddress ours({"10.0.0.0/8", "172.16.0.0/12", "fd00::/8"});
  EXPECT_EQ(ours.visitor("172.18.0.5", "203.0.113.7"), "203.0.113.7");
  EXPECT_EQ(ours.visitor("172.18.0.5", "203.0.113.7, 172.18.0.9"), "203.0.113.7");
  EXPECT_EQ(ours.visitor("fd00::2", "2001:db8::7,\t10.0.1.4 , 172.18.0.9"), "2001:db8::7");
  EXPECT_EQ(ours.visitor("::ffff:172.18.0.5", "203.0.113.7"), "203.0.113.7");
}

TEST(SourceAddress, WhatAVisitorWritesIntoTheHeaderIsNotBelieved) {
  const SourceAddress ours({"10.0.0.0/8"});
  EXPECT_EQ(ours.visitor("10.0.0.5", "198.51.100.1, 203.0.113.7"), "203.0.113.7");
  EXPECT_EQ(ours.visitor("10.0.0.5", "198.51.100.1, 10.9.9.9, 203.0.113.7, 10.0.0.3"),
            "203.0.113.7");
  EXPECT_EQ(ours.visitor("203.0.113.7", "198.51.100.1"), "203.0.113.7");
}

TEST(SourceAddress, WithNoVisitorInTheHeaderItIsTheLastThatWasSeen) {
  const SourceAddress ours({"10.0.0.0/8"});
  EXPECT_EQ(ours.visitor("10.0.0.5", ""), "10.0.0.5");
  EXPECT_EQ(ours.visitor("10.0.0.5", "10.0.7.1, 10.0.0.3"), "10.0.7.1");
  for (const char* text : {"unknown", ",", "203.0.113.7,", "203.0.113.0/24", "203.0.113.7:4711"}) {
    EXPECT_EQ(ours.visitor("10.0.0.5", text), "10.0.0.5") << text;
  }
}

TEST(SourceAddress, LimitsAreKeptByIpv4AddressAndByTheIpv6CustomersNetwork) {
  EXPECT_EQ(limit_key("203.0.113.7"), "203.0.113.7");
  EXPECT_EQ(limit_key("2001:db8:1:2:aaaa::1"), limit_key("2001:db8:1:2:bbbb::9"));
  EXPECT_NE(limit_key("2001:db8:1:2::1"), limit_key("2001:db8:1:3::1"));
  EXPECT_EQ(network_key("203.0.113.7"), network_key("203.0.113.250"));
  EXPECT_NE(network_key("203.0.113.7"), network_key("203.0.114.7"));
  EXPECT_EQ(network_key("2001:db8:1:2::1"), network_key("2001:db8:1:3::1"));
  EXPECT_NE(network_key("2001:db8:1::1"), network_key("2001:db8:2::1"));
  EXPECT_EQ(limit_key(""), "");
}

}  // namespace
}  // namespace dse::gateway
