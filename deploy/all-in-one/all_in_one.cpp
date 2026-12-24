// dse-all-in-one (spec 12): the whole exchange in one container. It starts the data service,
// the matching engine and the gateway as an exchange of their own (a DDS domain chosen at
// random, a discovery server on loopback, nothing on any other interface) and is gone when
// any of them is. This is what a preview deployment runs, and what `docker run` of the
// gateway's image gives, with the simulator on (`DSE_SIM=off` to have none). With
// `DSE_MODE=gateway` it is the gateway and nothing else.
//
//   dse-all-in-one [<data service> <matching engine> <gateway>]
//
// The three programs are looked for beside this one unless their paths are given.

#include <netinet/in.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

extern char** environ;  // NOLINT(readability-redundant-declaration): POSIX leaves it to us

namespace {

constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;
/// How long the services are given to stop before they are killed. The gateway drains for
/// up to eight seconds (spec 12).
constexpr std::chrono::seconds kPatience{15};

using Environment = std::map<std::string, std::string, std::less<>>;

void say(std::string_view text) {
  const std::string line = std::format("dse-all-in-one: {}\n", text);
  [[maybe_unused]] const ssize_t written = ::write(STDERR_FILENO, line.data(), line.size());
}

[[nodiscard]] Environment environment() {
  Environment variables;
  for (char** entry = environ; *entry != nullptr; ++entry) {  // NOLINT(*-pointer-arithmetic)
    const std::string_view text{*entry};
    if (const auto equals = text.find('='); equals != std::string_view::npos) {
      variables.emplace(text.substr(0, equals), text.substr(equals + 1));
    }
  }
  return variables;
}

/// A port on loopback that nothing has now, for TCP and for UDP.
[[nodiscard]] std::optional<std::uint16_t> free_port() {
  for (int attempt = 0; attempt < 64; ++attempt) {
    const int tcp = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int udp = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address;
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own casts
    const bool found =
        tcp >= 0 && udp >= 0 &&
        ::bind(tcp, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0 &&
        ::getsockname(tcp, reinterpret_cast<sockaddr*>(&address), &length) == 0 &&
        ::bind(udp, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0;
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    ::close(tcp);
    ::close(udp);
    if (found) {
      return ntohs(address.sin_port);
    }
  }
  return std::nullopt;
}

/// An environment as `execve` and `posix_spawn` take it.
class Entries {
 public:
  explicit Entries(const Environment& variables) {
    entries_.reserve(variables.size());
    pointers_.reserve(variables.size() + 1);
    for (const auto& [name, value] : variables) {
      entries_.push_back(std::format("{}={}", name, value));
    }
    for (std::string& entry : entries_) {
      pointers_.push_back(entry.data());
    }
    pointers_.push_back(nullptr);
  }
  [[nodiscard]] char** data() noexcept { return pointers_.data(); }

 private:
  std::vector<std::string> entries_;
  std::vector<char*> pointers_;
};

/// What the system says of an error number.
[[nodiscard]] std::string error_text(int error) {
  return std::error_code(error, std::generic_category()).message();
}

struct Service {
  std::string name;
  std::string path;
  Environment variables;
  pid_t pid = -1;
};

[[nodiscard]] bool start(Service& service) {
  Entries envp(service.variables);
  std::array<char*, 2> argv{service.path.data(), nullptr};
  // The services take their signals as they come: nothing of this program's mask is theirs.
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  sigset_t none;
  sigemptyset(&none);
  posix_spawnattr_setsigmask(&attributes, &none);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK);
  const int error = ::posix_spawn(&service.pid, service.path.c_str(), nullptr, &attributes,
                                  argv.data(), envp.data());
  posix_spawnattr_destroy(&attributes);
  if (error != 0) {
    service.pid = -1;
    say(std::format("cannot start {}: {}", service.path, error_text(error)));
    return false;
  }
  return true;
}

/// How a service ended, in words, and whether that was a clean stop.
[[nodiscard]] std::pair<std::string, bool> ending(int status) {
  if (WIFSIGNALED(status)) {
    return {std::format("signal {}", WTERMSIG(status)), false};
  }
  return {std::format("status {}", WEXITSTATUS(status)), WEXITSTATUS(status) == 0};
}

/// Runs the three until one ends or this process is told to stop; then stops the rest.
[[nodiscard]] int supervise(std::span<Service> services) {
  sigset_t watched;
  sigemptyset(&watched);
  for (const int signal : {SIGTERM, SIGINT, SIGCHLD}) {
    sigaddset(&watched, signal);
  }
  pthread_sigmask(SIG_BLOCK, &watched, nullptr);

  bool failed = false;
  for (Service& service : services) {
    if (!start(service)) {
      failed = true;
      break;
    }
  }

  const auto running = [&] {
    return std::ranges::count_if(services, [](const Service& s) { return s.pid > 0; });
  };
  /// Takes note of every service that has ended. True when one had not been asked to.
  const auto reap = [&](bool asked) {
    bool surprise = false;
    for (Service& service : services) {
      int status = 0;
      if (service.pid > 0 && ::waitpid(service.pid, &status, WNOHANG) == service.pid) {
        service.pid = -1;
        const auto [words, clean] = ending(status);
        if (!asked || !clean) {
          say(std::format("{} ended ({})", service.name, words));
        }
        surprise = surprise || !asked;
        failed = failed || !clean || !asked;
      }
    }
    return surprise;
  };

  while (!failed) {
    int signal = 0;
    sigwait(&watched, &signal);
    if (signal != SIGCHLD) {
      say(std::format("received signal {}, stopping", signal));
      break;
    }
    reap(false);
  }

  for (const Service& service : services) {
    if (service.pid > 0) {
      ::kill(service.pid, SIGTERM);
    }
  }
  const auto deadline = std::chrono::steady_clock::now() + kPatience;
  while (running() > 0 && std::chrono::steady_clock::now() < deadline) {
    reap(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  for (Service& service : services) {
    if (service.pid > 0) {
      say(std::format("{} did not stop in {} s and is killed", service.name, kPatience.count()));
      ::kill(service.pid, SIGKILL);
      ::waitpid(service.pid, nullptr, 0);
      service.pid = -1;
      failed = true;
    }
  }
  return failed ? kExitFailure : 0;
}

int run(std::span<char*> arguments) {
  if (arguments.size() != 1 && arguments.size() != 4) {
    say("usage: dse-all-in-one [<data service> <matching engine> <gateway>]");
    return kExitUsage;
  }
  std::array<std::string, 3> paths;
  if (arguments.size() == 4) {
    paths = {arguments[1], arguments[2], arguments[3]};
  } else {
    std::error_code error;
    const std::filesystem::path beside =
        std::filesystem::read_symlink("/proc/self/exe", error).parent_path();
    paths = {(beside / "dse-data-service").string(), (beside / "dse-matching-engine").string(),
             (beside / "dse-fix-gateway").string()};
  }

  Environment base = environment();
  const std::string mode = base.contains("DSE_MODE") ? base.at("DSE_MODE") : "all-in-one";
  // The services do not know the variable, and would say so.
  base.erase("DSE_MODE");
  if (mode == "gateway") {
    // The gateway itself, in this process: its signals and its exit status are its own.
    Entries envp(base);
    std::array<char*, 2> argv{paths[2].data(), nullptr};
    ::execve(paths[2].c_str(), argv.data(), envp.data());
    say(std::format("cannot start {}: {}", paths[2], error_text(errno)));
    return kExitFailure;
  }
  if (mode != "all-in-one") {
    say(std::format("DSE_MODE: '{}' is not one of all-in-one, gateway", mode));
    return kExitUsage;
  }

  // An exchange of its own: whatever else is on this host or network, in this domain or
  // another, these three find one another and nobody else.
  const auto discovery = free_port();
  const auto data_health = free_port();
  const auto engine_health = free_port();
  if (!discovery || !data_health || !engine_health) {
    say("no free port on loopback");
    return kExitFailure;
  }
  constexpr int kDomains = 200;
  const std::string domain =
      std::to_string(1 + (std::random_device{}() % static_cast<unsigned>(kDomains)));
  const std::string server = std::format("127.0.0.1:{}", *discovery);
  const std::string state =
      base.contains("DSE_DATA_DIR") ? base.at("DSE_DATA_DIR") : "/var/lib/dse";
  const std::string node = base.contains("DSE_NODE_NAME") ? base.at("DSE_NODE_NAME") : "all-in-one";
  base.insert_or_assign("DSE_DOMAIN_ID", domain);
  base.insert_or_assign("DSE_DISCOVERY", server);
  base.insert_or_assign("DSE_DDS_INTERFACES", "127.0.0.1");
  base.insert_or_assign("DSE_DISCOVERY_SERVER", "off");
  // The three end together, so none is left writing to what a killed one had (spec 03).
  base.insert_or_assign("DSE_DDS_SHARED_MEMORY", "on");

  std::array<Service, 3> services{
      Service{.name = "dse-data-service", .path = paths[0], .variables = base},
      Service{.name = "dse-matching-engine", .path = paths[1], .variables = base},
      Service{.name = "dse-fix-gateway", .path = paths[2], .variables = base},
  };
  // The gateway's health is the container's: it is ready when the other two are there. Theirs
  // are on loopback, on ports of their own.
  services[0].variables.insert_or_assign("DSE_DISCOVERY_SERVER", server);
  services[0].variables.insert_or_assign("DSE_HEALTH_ADDR",
                                         std::format("127.0.0.1:{}", *data_health));
  services[0].variables.insert_or_assign("DSE_DATA_DIR", state + "/data-service");
  services[0].variables.insert_or_assign("DSE_NODE_NAME", node + "-data-service");
  services[1].variables.insert_or_assign("DSE_HEALTH_ADDR",
                                         std::format("127.0.0.1:{}", *engine_health));
  services[1].variables.insert_or_assign("DSE_DATA_DIR", state + "/matching-engine");
  services[1].variables.insert_or_assign("DSE_NODE_NAME", node + "-matching-engine");
  services[2].variables.insert_or_assign("DSE_NODE_NAME", node + "-fix-gateway");
  // A whole exchange in one place has its market made (spec 10), unless it is told not to.
  services[2].variables.try_emplace("DSE_SIM", "on");

  say(std::format("domain {}, discovery on {}", domain, server));
  return supervise(services);
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(std::span<char*>(argv, static_cast<std::size_t>(argc)));
  } catch (const std::exception& error) {
    // Out of memory, or a path that cannot be read: nothing was started that is not stopped.
    const std::string_view what{error.what()};
    [[maybe_unused]] const ssize_t written = ::write(STDERR_FILENO, what.data(), what.size());
    return kExitFailure;
  }
}
