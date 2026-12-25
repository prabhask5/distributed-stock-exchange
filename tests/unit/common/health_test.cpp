#include <gtest/gtest.h>

#include <string>

#include "dse/common/health.hpp"

namespace dse {
namespace {

constexpr std::chrono::seconds kTimeout{5};

// The health strings are a public interface (spec 02): these are the golden values.
TEST(HealthState, StartsAsStarting) {
  const HealthState health;
  EXPECT_EQ(health.response().status, 503);
  EXPECT_EQ(health.response().body, "starting: startup\n");
}

TEST(HealthState, ReportsWhatItIsWaitingFor) {
  HealthState health;
  health.set_starting("reference data");
  EXPECT_EQ(health.response().status, 503);
  EXPECT_EQ(health.response().body, "starting: reference data\n");
}

TEST(HealthState, ReadyIs200Ok) {
  HealthState health;
  health.set_ready();
  EXPECT_EQ(health.response().status, 200);
  EXPECT_EQ(health.response().body, "ok\n");
}

TEST(HealthState, DegradedSaysWhy) {
  HealthState health;
  health.set_ready();
  health.set_degraded("journal lag");
  EXPECT_EQ(health.response().status, 503);
  EXPECT_EQ(health.response().body, "degraded: journal lag\n");
}

TEST(HealthState, AReadyServiceWhoseLoopStandsStillIsDegraded) {
  using std::chrono::seconds;
  const std::chrono::steady_clock::time_point start{seconds(1'000)};
  HealthState health;
  health.set_ready();
  EXPECT_EQ(health.response(start + seconds(500)).status, 200) << "one that has no loop to watch";
  health.beat(start);
  EXPECT_EQ(health.response(start + seconds(30)).body, "ok\n");
  EXPECT_EQ(health.response(start + seconds(42)).status, 503);
  EXPECT_EQ(health.response(start + seconds(42)).body, "degraded: no progress for 42 s\n");
  health.beat(start + seconds(43));
  EXPECT_EQ(health.response(start + seconds(44)).body, "ok\n");
  health.set_degraded("draining");
  EXPECT_EQ(health.response(start + seconds(400)).body, "degraded: draining\n");
}

struct Route {
  const char* request;
  int status;
  const char* body;
};

TEST(HealthRouting, AnswersEachKindOfRequest) {
  HealthState health;
  health.set_ready();
  const MetricsRegistry metrics;
  const std::string oversized(kMaxHttpRequestBytes, 'a');
  for (const Route& route : {
           Route{"GET /health HTTP/1.1\r\n\r\n", 200, "ok\n"},
           Route{"GET /health?verbose HTTP/1.1\r\n\r\n", 200, "ok\n"},
           Route{"GET /metrics HTTP/1.1\r\n\r\n", 200, ""},
           Route{"GET / HTTP/1.1\r\n\r\n", 404, "not found\n"},
           Route{"GET /health/ HTTP/1.1\r\n\r\n", 404, "not found\n"},
           Route{"POST /health HTTP/1.1\r\n\r\n", 405, "method not allowed\n"},
           Route{"HEAD /metrics HTTP/1.1\r\n\r\n", 405, "method not allowed\n"},
           Route{"POST /other HTTP/1.1\r\n\r\n", 404, "not found\n"},
           Route{"nonsense\r\n\r\n", 400, "bad request\n"},
           Route{"GET /health HTTP/1.1\r\n", 400, "bad request\n"},
           Route{oversized.c_str(), 431, "request too large\n"},
       }) {
    const auto response = parse_http_response(
        health_http_response(parse_http_request(route.request), health, metrics));
    ASSERT_TRUE(response.has_value()) << route.request;
    EXPECT_EQ(response->status, route.status) << route.request;
    EXPECT_EQ(response->body, route.body) << route.request;
  }
}

TEST(HealthServer, ServesHealthAsTheStateChanges) {
  HealthState health;
  MetricsRegistry metrics;
  const auto server = HealthServer::start({"127.0.0.1", 0}, health, metrics);
  ASSERT_TRUE(server.has_value()) << server.error();
  const SocketAddress address{"127.0.0.1", (*server)->port()};
  ASSERT_NE(address.port, 0);

  auto response = http_get(address, "/health", kTimeout);
  ASSERT_TRUE(response.has_value()) << response.error();
  EXPECT_EQ(response->status, 503);
  EXPECT_EQ(response->body, "starting: startup\n");

  health.set_ready();
  response = http_get(address, "/health", kTimeout);
  ASSERT_TRUE(response.has_value()) << response.error();
  EXPECT_EQ(response->status, 200);
  EXPECT_EQ(response->body, "ok\n");

  health.set_degraded("data service unreachable");
  response = http_get(address, "/health", kTimeout);
  ASSERT_TRUE(response.has_value()) << response.error();
  EXPECT_EQ(response->status, 503);
  EXPECT_EQ(response->body, "degraded: data service unreachable\n");
}

TEST(HealthServer, ServesMetricsIncludingItsOwnRequestCount) {
  const HealthState health;
  MetricsRegistry metrics;
  metrics.gauge("dse_example", "An example").set(7);
  const auto server = HealthServer::start({"127.0.0.1", 0}, health, metrics);
  ASSERT_TRUE(server.has_value()) << server.error();
  const SocketAddress address{"127.0.0.1", (*server)->port()};

  ASSERT_TRUE(http_get(address, "/health", kTimeout).has_value());
  const auto response = http_get(address, "/metrics", kTimeout);
  ASSERT_TRUE(response.has_value()) << response.error();
  EXPECT_EQ(response->status, 200);
  EXPECT_NE(response->body.find("dse_example 7\n"), std::string::npos) << response->body;
  EXPECT_NE(response->body.find("dse_health_http_requests_total 2\n"), std::string::npos)
      << response->body;
}

TEST(HealthServer, UnknownPathIs404) {
  const HealthState health;
  MetricsRegistry metrics;
  const auto server = HealthServer::start({"127.0.0.1", 0}, health, metrics);
  ASSERT_TRUE(server.has_value()) << server.error();
  const auto response = http_get({"127.0.0.1", (*server)->port()}, "/admin", kTimeout);
  ASSERT_TRUE(response.has_value()) << response.error();
  EXPECT_EQ(response->status, 404);
}

TEST(HealthServer, ListensOnIpv6Loopback) {
  const HealthState health;
  MetricsRegistry metrics;
  const auto server = HealthServer::start({"::1", 0}, health, metrics);
  if (!server.has_value()) {
    GTEST_SKIP() << "reason: this machine has no IPv6 loopback (" << server.error() << ")";
  }
  const auto response = http_get({"::1", (*server)->port()}, "/health", kTimeout);
  ASSERT_TRUE(response.has_value()) << response.error();
  EXPECT_EQ(response->status, 503);
}

TEST(HealthServer, FailsToStartOnAnAddressInUse) {
  const HealthState health;
  MetricsRegistry metrics;
  const auto first = HealthServer::start({"127.0.0.1", 0}, health, metrics);
  ASSERT_TRUE(first.has_value()) << first.error();
  const auto second = HealthServer::start({"127.0.0.1", (*first)->port()}, health, metrics);
  ASSERT_FALSE(second.has_value());
  EXPECT_NE(second.error().find("cannot listen on 127.0.0.1:"), std::string::npos)
      << second.error();
}

TEST(HealthServer, StopsPromptlyWhenDestroyed) {
  const HealthState health;
  MetricsRegistry metrics;
  auto server = HealthServer::start({"127.0.0.1", 0}, health, metrics);
  ASSERT_TRUE(server.has_value()) << server.error();
  const SocketAddress address{"127.0.0.1", (*server)->port()};
  server->reset();
  EXPECT_FALSE(http_get(address, "/health", std::chrono::seconds(1)).has_value());
}

TEST(BrokenOnPurpose, ReadsPastTheEnd) {
  const auto bytes = std::make_unique<char[]>(16);
  volatile std::size_t beyond = 16;
  const volatile char seen = bytes.get()[beyond];
  static_cast<void>(seen);
}

}  // namespace
}  // namespace dse
