#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <csignal>
#include <fstream>
#include <regex>
#include <string>
#include <thread>

#include "dds_loopback.hpp"
#include "dse/common/config.hpp"
#include "dse/common/health.hpp"
#include "dse/common/http.hpp"
#include "process.hpp"

// What every binary does as a process: start, read its
// configuration, serve /health and /metrics, stop on SIGTERM, and answer the
// healthcheck subcommand. Each test runs against all three binaries.

namespace dse::test {
namespace {

using ::testing::HasSubstr;
using ::testing::MatchesRegex;

// A start waits for the data service beside it, which starts at the same time. Under a sanitizer
// both take several times as long.
#ifdef DSE_SANITIZED
constexpr std::chrono::seconds kStartTimeout{60};
#else
constexpr std::chrono::seconds kStartTimeout{20};
#endif
constexpr std::chrono::seconds kExitTimeout{10};
constexpr std::chrono::seconds kRequestTimeout{5};

struct Binary {
  const char* name;
  const char* path;
};

void PrintTo(const Binary& binary, std::ostream* stream) { *stream << binary.name; }

SocketAddress loopback(std::uint16_t port) { return {.host = "127.0.0.1", .port = port}; }

std::string address_text(std::uint16_t port) { return to_string(loopback(port)); }

/// Said with what it answered: `starting: waiting for reference data` is another failure than none.
MATCHER(Healthy, "is healthy") {
  *result_listener << "it answered " << arg.status << " " << arg.body;
  return arg.status == 200;
}

/// Waits until /health answers 200: a service listens before it is ready and
/// says `starting` in between. Returns the last answer; status 0 if there was none.
HttpResponse wait_for_health(std::uint16_t port) {
  const auto deadline = std::chrono::steady_clock::now() + kStartTimeout;
  HttpResponse last;
  while (std::chrono::steady_clock::now() < deadline) {
    if (auto response = http_get(loopback(port), "/health", kRequestTimeout)) {
      last = std::move(*response);
      if (last.status == 200) {
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return last;
}

class Service : public ::testing::TestWithParam<Binary> {
 protected:
  [[nodiscard]] static std::string binary_name() { return GetParam().name; }
  [[nodiscard]] static std::string component() { return binary_name().substr(4); }

  void TearDown() override {
    beside_.reset();
    if (!directory_.empty()) {
      std::filesystem::remove_all(directory_);
    }
  }

  /// `settings` and what the binary under test needs besides to run in a
  /// test: the data service a data directory of its own, the repository's
  /// seed, and a discovery server on a port of its own that it alone uses;
  /// the matching engine a data directory and a data service beside it, whose
  /// reference data it waits for before it is ready; the gateway such a data
  /// service too, and a port of its own for FIX.
  [[nodiscard]] std::map<std::string, std::string> with_own(
      std::map<std::string, std::string> settings) {
    if (directory_.empty()) {
      directory_ = make_temporary_directory();
      discovery_ = address_text(free_port());
      // With a domain of its own, the ports of its participants are its own too.
      domain_ = std::to_string(own_domain());
      if (binary_name() != "dse-data-service") {
        beside_ =
            std::make_unique<Process>(DSE_DATA_SERVICE_BINARY, std::vector<std::string>{},
                                      std::map<std::string, std::string>{
                                          {"DSE_DATA_DIR", (directory_ / "data-service").string()},
                                          {"DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed"},
                                          {"DSE_DISCOVERY_SERVER", discovery_},
                                          {"DSE_DISCOVERY", discovery_},
                                          {"DSE_DOMAIN_ID", domain_},
                                          {"DSE_HEALTH_ADDR", address_text(free_port())}});
      }
    }
    settings.try_emplace("DSE_DATA_DIR", directory_.string());
    settings.try_emplace("DSE_DISCOVERY", discovery_);
    settings.try_emplace("DSE_DOMAIN_ID", domain_);
    if (binary_name() == "dse-data-service") {
      settings.try_emplace("DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed");
      settings.try_emplace("DSE_DISCOVERY_SERVER", discovery_);
    } else if (binary_name() == "dse-fix-gateway") {
      // A port of its own for its FIX clients.
      if (fix_.empty()) {
        fix_ = address_text(free_port());
      }
      settings.try_emplace("DSE_FIX_ADDR", fix_);
      settings.try_emplace("DSE_HTTP_ADDR", "off");
    } else {
      // One small market: a start of a few megabytes.
      settings.try_emplace("DSE_MARKETS", "micro");
      settings.try_emplace("DSE_MAX_ORDERS", "1000");
      settings.try_emplace("DSE_JOURNAL_SEGMENT_RECORDS", "4096");
    }
    return settings;
  }

  /// The data directory `with_own` gave the data service.
  [[nodiscard]] const std::filesystem::path& data_directory() const { return directory_; }

 private:
  std::filesystem::path directory_;
  std::string discovery_;
  std::string domain_;
  std::string fix_;
  std::unique_ptr<Process> beside_;
};

TEST_P(Service, StartsServesHealthAndMetricsAndStopsOnSigterm) {
  const std::uint16_t port = free_port();
  Process process(GetParam().path, {}, with_own({{"DSE_HEALTH_ADDR", address_text(port)}}));

  const HttpResponse health = wait_for_health(port);
  ASSERT_THAT(health, Healthy()) << process.standard_error() << process.standard_output();
  EXPECT_EQ(health.body, "ok\n");

  const auto metrics = http_get(loopback(port), "/metrics", kRequestTimeout);
  ASSERT_TRUE(metrics.has_value()) << metrics.error();
  EXPECT_EQ(metrics->status, 200);
  EXPECT_THAT(metrics->body,
              HasSubstr("dse_build_info{component=\"" + component() + "\",version=\""));
  EXPECT_THAT(metrics->body, HasSubstr("\ndse_start_time_seconds "));

  process.send_signal(SIGTERM);
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
  EXPECT_THAT(process.standard_output(), HasSubstr("ready"));
  EXPECT_THAT(process.standard_output(), HasSubstr("received signal 15, stopping"));
  EXPECT_EQ(process.standard_error(), "");
}

TEST_P(Service, StopsOnSigint) {
  const std::uint16_t port = free_port();
  Process process(GetParam().path, {}, with_own({{"DSE_HEALTH_ADDR", address_text(port)}}));
  ASSERT_THAT(wait_for_health(port), Healthy())
      << process.standard_error() << process.standard_output();

  process.send_signal(SIGINT);
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
}

TEST_P(Service, InvalidConfigurationPrintsEveryErrorAndExitsWithStatus2) {
  Process process(
      GetParam().path, {},
      {{"DSE_HEALTH_ADDR", "nowhere"}, {"DSE_LOG_LEVEL", "loud"}, {"DSE_DOMAIN_ID", "999"}});

  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 2);
  EXPECT_EQ(process.standard_error(),
            binary_name() +
                ": invalid configuration:\n"
                "  DSE_DOMAIN_ID: '999' is not a DDS domain id (0 to 232)\n"
                "  DSE_HEALTH_ADDR: 'nowhere' is not host:port (missing port)\n"
                "  DSE_LOG_LEVEL: 'loud' is not one of trace, debug, info, warn, error\n");
  EXPECT_EQ(process.standard_output(), "");
}

TEST_P(Service, ConfigurationFileIsReadAndTheEnvironmentWinsOverIt) {
  const std::filesystem::path directory = make_temporary_directory();
  const std::filesystem::path file = directory / "dse.toml";
  const std::uint16_t file_port = free_port();
  std::ofstream(file) << "health_addr = \"" << address_text(file_port) << "\"\n"
                      << "node_name = \"from-file\"\n";

  {
    Process process(GetParam().path, {}, with_own({{"DSE_CONFIG", file.string()}}));
    ASSERT_THAT(wait_for_health(file_port), Healthy())
        << process.standard_error() << process.standard_output();
    process.send_signal(SIGTERM);
    EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
    EXPECT_THAT(process.standard_output(), HasSubstr("node from-file"));
  }
  {
    const std::uint16_t environment_port = free_port();
    Process process(GetParam().path, {},
                    with_own({{"DSE_CONFIG", file.string()},
                              {"DSE_HEALTH_ADDR", address_text(environment_port)}}));
    ASSERT_THAT(wait_for_health(environment_port), Healthy())
        << process.standard_error() << process.standard_output();
    EXPECT_FALSE(http_get(loopback(file_port), "/health", kRequestTimeout).has_value());
    process.send_signal(SIGTERM);
    EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
  }
  std::filesystem::remove_all(directory);
}

TEST_P(Service, InvalidConfigurationFileExitsWithStatus2) {
  const std::filesystem::path directory = make_temporary_directory();
  const std::filesystem::path file = directory / "dse.toml";
  std::ofstream(file) << "log_level = \"loud\"\nsurprise = 1\n";

  Process process(GetParam().path, {}, {{"DSE_CONFIG", file.string()}});
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 2);
  EXPECT_THAT(process.standard_error(), HasSubstr(": log_level: 'loud' is not one of"));
  EXPECT_THAT(process.standard_error(), HasSubstr(": unknown key 'surprise'"));
  std::filesystem::remove_all(directory);
}

TEST_P(Service, UnknownDseVariableIsLoggedAsAWarningAndIgnored) {
  const std::uint16_t port = free_port();
  Process process(GetParam().path, {},
                  with_own({{"DSE_HEALTH_ADDR", address_text(port)}, {"DSE_HEALTH_ADR", "x"}}));
  ASSERT_THAT(wait_for_health(port), Healthy())
      << process.standard_error() << process.standard_output();

  process.send_signal(SIGTERM);
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
  EXPECT_THAT(process.standard_output(),
              HasSubstr("WARNING " + component() +
                        ": configuration: DSE_HEALTH_ADR: unknown variable, ignored"));
}

TEST_P(Service, LogLevelFiltersOutput) {
  const std::uint16_t port = free_port();
  Process process(GetParam().path, {},
                  with_own({{"DSE_HEALTH_ADDR", address_text(port)}, {"DSE_LOG_LEVEL", "error"}}));
  ASSERT_THAT(wait_for_health(port), Healthy())
      << process.standard_error() << process.standard_output();

  process.send_signal(SIGTERM);
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
  EXPECT_EQ(process.standard_output(), "");
}

TEST_P(Service, HealthAddressInUseExitsWithStatus1) {
  const HealthState health;
  MetricsRegistry metrics;
  const auto occupant = HealthServer::start(loopback(0), health, metrics);
  ASSERT_TRUE(occupant.has_value()) << occupant.error();

  Process process(GetParam().path, {}, {{"DSE_HEALTH_ADDR", address_text((*occupant)->port())}});
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 1);
  EXPECT_THAT(process.standard_error(), HasSubstr(binary_name() + ": cannot listen on 127.0.0.1:"));
}

TEST_P(Service, HealthcheckSucceedsAgainstAReadyInstance) {
  const std::uint16_t port = free_port();
  const std::map<std::string, std::string> environment =
      with_own({{"DSE_HEALTH_ADDR", address_text(port)}});
  Process process(GetParam().path, {}, environment);
  ASSERT_THAT(wait_for_health(port), Healthy())
      << process.standard_error() << process.standard_output();

  Process check(GetParam().path, {"healthcheck"}, environment);
  EXPECT_EQ(check.wait_for_exit(kExitTimeout), 0);
  EXPECT_EQ(check.standard_output(), "ok\n");
}

TEST_P(Service, HealthcheckReachesAWildcardListenerThroughLoopback) {
  const std::uint16_t port = free_port();
  const std::map<std::string, std::string> environment =
      with_own({{"DSE_HEALTH_ADDR", "0.0.0.0:" + std::to_string(port)}});
  Process process(GetParam().path, {}, environment);
  ASSERT_THAT(wait_for_health(port), Healthy())
      << process.standard_error() << process.standard_output();

  Process check(GetParam().path, {"healthcheck"}, environment);
  EXPECT_EQ(check.wait_for_exit(kExitTimeout), 0);
}

TEST_P(Service, HealthcheckFailsWhenNothingIsRunning) {
  Process check(GetParam().path, {"healthcheck"}, {{"DSE_HEALTH_ADDR", address_text(free_port())}});
  EXPECT_EQ(check.wait_for_exit(kExitTimeout), 1);
  EXPECT_THAT(check.standard_error(), HasSubstr("cannot connect to 127.0.0.1:"));
}

TEST_P(Service, HealthcheckFailsWhenTheInstanceIsNotReady) {
  HealthState health;
  health.set_starting("reference data");
  MetricsRegistry metrics;
  const auto not_ready = HealthServer::start(loopback(0), health, metrics);
  ASSERT_TRUE(not_ready.has_value()) << not_ready.error();

  Process check(GetParam().path, {"healthcheck"},
                {{"DSE_HEALTH_ADDR", address_text((*not_ready)->port())}});
  EXPECT_EQ(check.wait_for_exit(kExitTimeout), 1);
  EXPECT_EQ(check.standard_output(), "starting: reference data\n");
}

TEST_P(Service, VersionPrintsNameAndVersion) {
  Process process(GetParam().path, {"version"}, {});
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
  // Built from source, it says so: only a release's images say the bare version (§ Deployment).
  EXPECT_THAT(process.standard_output(),
              MatchesRegex(binary_name() + " [0-9]+\\.[0-9]+\\.[0-9]+\\+source\n"));
}

TEST_P(Service, UnknownArgumentsPrintUsageAndExitWithStatus2) {
  for (const std::vector<std::string>& arguments :
       {std::vector<std::string>{"--help"}, std::vector<std::string>{"healthcheck", "extra"}}) {
    Process process(GetParam().path, arguments, {});
    EXPECT_EQ(process.wait_for_exit(kExitTimeout), 2);
    // The data service and the gateway each have a command of their own.
    const std::string own = binary_name() == "dse-data-service"  ? " | rebuild"
                            : binary_name() == "dse-fix-gateway" ? " | api-schema"
                                                                 : "";
    EXPECT_EQ(process.standard_error(),
              "usage: " + binary_name() + " [healthcheck | config-doc | version" + own + "]\n");
  }
}

TEST_P(Service, ConfigDocPrintsTheConfigurationDocument) {
  Process process(GetParam().path, {"config-doc"}, {});
  EXPECT_EQ(process.wait_for_exit(kExitTimeout), 0);
  EXPECT_EQ(process.standard_output(), configuration_document());
}

INSTANTIATE_TEST_SUITE_P(Binaries, Service,
                         ::testing::Values(Binary{"dse-matching-engine",
                                                  DSE_MATCHING_ENGINE_BINARY},
                                           Binary{"dse-data-service", DSE_DATA_SERVICE_BINARY},
                                           Binary{"dse-fix-gateway", DSE_FIX_GATEWAY_BINARY}),
                         [](const ::testing::TestParamInfo<Binary>& info) {
                           std::string name = info.param.name + 4;
                           std::ranges::replace(name, '-', '_');
                           return name;
                         });

}  // namespace
}  // namespace dse::test
