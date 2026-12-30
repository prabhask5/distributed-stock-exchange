#pragma once

#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "dse/common/config.hpp"
#include "dse/common/health.hpp"
#include "dse/common/metrics.hpp"

namespace dse {

/// Why a component could not start, or cannot go on, and the exit status
/// that goes with it: 1 for a failure at run time, 2 when its configuration
/// cannot be right (an engine told to own a market that another engine owns).
struct ServiceFailure {
  // NOLINTNEXTLINE(google-explicit-constructor): most failures are just their reason
  ServiceFailure(std::string reason, int status = 1)
      : message(std::move(reason)), exit_status(status) {}

  std::string message;
  int exit_status;
};

/// How a component that is already running ends its process: for what goes
/// wrong after `start` has returned, on a thread of the component's own.
class ServiceStop {
 public:
  /// Stops the process as a signal would; it exits with the failure's status
  /// after saying why. The first failure counts.
  void fail(ServiceFailure failure);

  /// Stops the component and starts the program again in the same process: for what is only read
  /// at the start and has changed. Nothing failed, and whoever runs the process notices nothing.
  void again(std::string reason);

  /// The failure the process is stopping for, if it is.
  [[nodiscard]] std::optional<ServiceFailure> failure() const;
  /// Why it is to start again, if it is.
  [[nodiscard]] std::optional<std::string> again() const;

 private:
  mutable std::mutex mutex_;
  std::optional<ServiceFailure> failure_;
  std::optional<std::string> again_;
};

/// What a component is given to start with: its configuration, where it
/// says how it is doing, and how it ends the process if it must.
struct ServiceContext {
  const Config& config;
  HealthState& health;
  MetricsRegistry& metrics;
  ServiceStop& stop;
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
    std::expected<std::unique_ptr<RunningService>, ServiceFailure> (*)(const ServiceContext&);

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
