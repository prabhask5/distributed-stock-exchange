#pragma once

#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "dse/common/config.hpp"
#include "dse/common/health.hpp"
#include "dse/common/metrics.hpp"

namespace dse {

/// What a component is given to start with: its configuration, and where it
/// says how it is doing.
struct ServiceContext {
  const Config& config;
  HealthState& health;
  MetricsRegistry& metrics;
};

/// A component's own part, running. Destroying it stops it.
class RunningService {
 public:
  RunningService() = default;
  RunningService(const RunningService&) = delete;
  RunningService& operator=(const RunningService&) = delete;
  RunningService(RunningService&&) = delete;
  RunningService& operator=(RunningService&&) = delete;
  virtual ~RunningService() = default;
};

/// Starts a component's own part, or says why it cannot. It is called with
/// health at `starting`; the component sets it ready when it is, at once or
/// later from a thread of its own.
using StartService =
    std::expected<std::unique_ptr<RunningService>, std::string> (*)(const ServiceContext&);

/// A command of a component's own, beside `healthcheck`, `config-doc` and
/// `version`: `run` is given the configuration and returns the exit status.
/// What it puts in `output` and `error` is written to standard output and
/// standard error, which only the shared entry point writes to.
struct ServiceCommand {
  std::string_view name;
  int (*run)(const Config&, std::string& output, std::string& error);
};

/// The entry point shared by the three binaries.
///
///   dse-<component>               run until SIGTERM or SIGINT
///   dse-<component> healthcheck   ask the running instance's /health; exit 0 when it is ready
///   dse-<component> config-doc    print docs/configuration.md
///   dse-<component> version       print the version
///
/// `start` is what the component adds to the shared skeleton; without one the
/// process is ready as soon as it listens.
///
/// Returns the process exit status: 0, 1 for a run-time failure, 2 for
/// invalid arguments or configuration.
[[nodiscard]] int run_service(Component component, int argc, const char* const* argv,
                              StartService start = nullptr,
                              std::span<const ServiceCommand> commands = {});

}  // namespace dse
