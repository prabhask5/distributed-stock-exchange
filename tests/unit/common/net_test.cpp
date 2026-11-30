#include <gtest/gtest.h>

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

}  // namespace
}  // namespace dse
