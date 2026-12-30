#include "dse/common/service.hpp"

#include <unistd.h>
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dse/common/health.hpp"
#include "dse/common/http.hpp"
#include "dse/common/log.hpp"
#include "dse/common/metrics.hpp"

// The one place that writes to the standard streams directly: command output
// and configuration errors, which must be readable without the logger.

namespace dse {

namespace {

constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;
constexpr std::chrono::seconds kHealthcheckTimeout{2};

void write_out(std::string_view text) { std::fwrite(text.data(), 1, text.size(), stdout); }

void write_error(std::string_view text) { std::fwrite(text.data(), 1, text.size(), stderr); }

int healthcheck(const Config& config) {
  const auto response = http_get(loopback_for(config.health_addr), "/health", kHealthcheckTimeout);
  if (!response) {
    write_error(std::format("{}\n", response.error()));
    return kExitFailure;
  }
  write_out(response->body);
  return response->status == 200 ? kExitOk : kExitFailure;
}

}  // namespace

void ServiceStop::fail(ServiceFailure failure) {
  {
    const std::scoped_lock lock(mutex_);
    if (failure_ || again_) {
      return;
    }
    failure_ = std::move(failure);
  }
  // The main thread waits for a signal: this is the one it stops for.
  ::kill(::getpid(), SIGTERM);
}

void ServiceStop::again(std::string reason) {
  {
    const std::scoped_lock lock(mutex_);
    if (failure_ || again_) {
      return;
    }
    again_ = std::move(reason);
  }
  ::kill(::getpid(), SIGTERM);
}

std::optional<ServiceFailure> ServiceStop::failure() const {
  const std::scoped_lock lock(mutex_);
  return failure_;
}

std::optional<std::string> ServiceStop::again() const {
  const std::scoped_lock lock(mutex_);
  return again_;
}

namespace {

/// The status of a component that is to start again: no process ends with it.
constexpr int kAgain = -1;

int serve(Component component, const LoadedConfig& loaded, StartService start) {
  const Config& config = loaded.config;

  // Signals are blocked before any thread starts, so every thread inherits the
  // mask and the main thread alone receives them, synchronously, in sigwait.
  sigset_t signals;
  sigemptyset(&signals);
  sigaddset(&signals, SIGTERM);
  sigaddset(&signals, SIGINT);
  pthread_sigmask(SIG_BLOCK, &signals, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  log::start(component_name(component), config.log_level);
  quill::Logger* const logger = log::logger();
  for (const std::string& warning : loaded.warnings) {
    LOG_WARNING(logger, "configuration: {}", warning);
  }

  HealthState health;
  MetricsRegistry metrics;
  metrics
      .gauge("dse_build_info", "The component and version of this process",
             {{"component", std::string(component_name(component))}, {"version", DSE_VERSION}})
      .set(1);
  metrics.gauge("dse_start_time_seconds", "When this process started, in Unix time")
      .set(std::time(nullptr));

  auto server = HealthServer::start(config.health_addr, health, metrics);
  if (!server) {
    LOG_ERROR(logger, "{}", server.error());
    log::stop();
    write_error(std::format("dse-{}: {}\n", component_name(component), server.error()));
    return kExitFailure;
  }
  LOG_INFO(logger, "dse-{} {} node {} serving health and metrics on port {}",
           component_name(component), DSE_VERSION, config.node_name, (*server)->port());

  ServiceStop stop;
  std::unique_ptr<RunningService> running;
  if (start == nullptr) {
    health.set_ready();
    LOG_INFO(logger, "ready");
  } else {
    auto started =
        start(ServiceContext{.config = config, .health = health, .metrics = metrics, .stop = stop});
    if (!started) {
      LOG_ERROR(logger, "{}", started.error().message);
      server->reset();
      log::stop();
      write_error(std::format("dse-{}: {}\n", component_name(component), started.error().message));
      return started.error().exit_status;
    }
    running = std::move(*started);
  }

  int signal_number = 0;
  sigwait(&signals, &signal_number);
  const std::optional<ServiceFailure> failure = stop.failure();
  const std::optional<std::string> again = stop.again();
  if (failure) {
    LOG_ERROR(logger, "{}", failure->message);
  } else if (again) {
    LOG_INFO(logger, "starting again: {}", *again);
  } else {
    LOG_INFO(logger, "received signal {}, stopping", signal_number);
  }

  running.reset();
  server->reset();
  if (failure) {
    log::stop();
    write_error(std::format("dse-{}: {}\n", component_name(component), failure->message));
    return failure->exit_status;
  }
  log::stop();
  return again ? kAgain : kExitOk;
}

}  // namespace

int run_service(Component component, int argc, const char* const* argv, StartService start,
                std::span<const ServiceCommand> commands) {
  const std::span arguments(argv, static_cast<std::size_t>(argc));
  const std::string_view command = arguments.size() > 1 ? arguments[1] : std::string_view{};
  const std::string name = std::format("dse-{}", component_name(component));
  const auto own = std::ranges::find(commands, command, &ServiceCommand::name);

  if (arguments.size() > 2 ||
      (!command.empty() && command != "healthcheck" && command != "config-doc" &&
       command != "version" && own == commands.end())) {
    std::string usage = std::format("usage: {} [healthcheck | config-doc | version", name);
    for (const ServiceCommand& extra : commands) {
      usage += std::format(" | {}", extra.name);
    }
    write_error(usage + "]\n");
    return kExitUsage;
  }
  if (command == "version") {
    write_out(std::format("{} {}\n", name, DSE_VERSION));
    return kExitOk;
  }
  if (command == "config-doc") {
    write_out(configuration_document());
    return kExitOk;
  }

  const auto loaded = load_config(component, process_environment());
  if (!loaded) {
    write_error(std::format("{}: invalid configuration:\n", name));
    for (const std::string& error : loaded.error()) {
      write_error(std::format("  {}\n", error));
    }
    return kExitUsage;
  }
  if (command == "healthcheck") {
    return healthcheck(loaded->config);
  }
  if (own != commands.end()) {
    std::string output;
    std::string error;
    const int status = own->run(loaded->config, output, error);
    write_out(output);
    if (!error.empty()) {
      write_error(std::format("{}: {}\n", name, error));
    }
    return status;
  }
  const int status = serve(component, *loaded, start);
  if (status != kAgain) {
    return status;
  }
  // The same process, from the beginning, with the arguments and the environment it had. A signal
  // to stop that comes meanwhile is held back, and answered when it listens for one again.
  std::vector<std::string> words(arguments.begin(), arguments.end());
  std::vector<char*> own_words;
  own_words.reserve(words.size() + 1);
  for (std::string& word : words) {
    own_words.push_back(word.data());
  }
  own_words.push_back(nullptr);
  ::execv("/proc/self/exe", own_words.data());
  write_error(std::format("{}: cannot start again\n", name));
  return kExitFailure;
}

}  // namespace dse
