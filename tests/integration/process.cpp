#include "process.hpp"

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace dse::test {

namespace {

std::string read_file(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

void redirect(const std::filesystem::path& path, int target_fd) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0 || ::dup2(fd, target_fd) < 0) {
    ::_exit(126);
  }
}

}  // namespace

std::filesystem::path make_temporary_directory() {
  std::string pattern = (std::filesystem::temp_directory_path() / "dse-test-XXXXXX").string();
  if (::mkdtemp(pattern.data()) == nullptr) {
    throw std::runtime_error("cannot create a temporary directory");
  }
  return pattern;
}

namespace {

pid_t spawn(const std::filesystem::path& binary, const std::vector<std::string>& arguments,
            const std::map<std::string, std::string>& environment,
            const std::filesystem::path& directory) {
  std::vector<std::string> argument_storage{binary.string()};
  argument_storage.insert(argument_storage.end(), arguments.begin(), arguments.end());
  std::vector<char*> argv;
  argv.reserve(argument_storage.size() + 1);
  for (std::string& argument : argument_storage) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);

  std::vector<std::string> environment_storage;
  environment_storage.reserve(environment.size());
  // What the sanitizers of this run were told goes with the child, which is built with them
  // too: without the suppressions a Fast DDS race the tests list (tests/tsan.supp) fails a
  // service that a test started, as it did `EngineProcess.OfTwoThatStartTogether…` now and
  // then, where the test itself would have passed.
  for (const char* const name : {"TSAN_OPTIONS", "ASAN_OPTIONS", "UBSAN_OPTIONS", "LSAN_OPTIONS"}) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before the child exists
    if (const char* const value = std::getenv(name);
        value != nullptr && !environment.contains(name)) {
      environment_storage.push_back(std::format("{}={}", name, value));
    }
  }
  for (const auto& [name, value] : environment) {
    environment_storage.push_back(std::format("{}={}", name, value));
  }
  std::vector<char*> envp;
  envp.reserve(environment_storage.size() + 1);
  for (std::string& entry : environment_storage) {
    envp.push_back(entry.data());
  }
  envp.push_back(nullptr);

  const std::filesystem::path out = directory / "out.txt";
  const std::filesystem::path err = directory / "err.txt";

  const pid_t pid = ::fork();
  if (pid < 0) {
    throw std::runtime_error("fork failed");
  }
  if (pid == 0) {
    redirect(out, STDOUT_FILENO);
    redirect(err, STDERR_FILENO);
    ::execve(argv.front(), argv.data(), envp.data());
    ::_exit(127);
  }
  return pid;
}

}  // namespace

Process::Process(const std::filesystem::path& binary, const std::vector<std::string>& arguments,
                 const std::map<std::string, std::string>& environment)
    : directory_(make_temporary_directory()),
      pid_(spawn(binary, arguments, environment, directory_)) {}

Process::~Process() {
  if (!exit_status_) {
    ::kill(pid_, SIGKILL);
    ::waitpid(pid_, nullptr, 0);
  }
  std::error_code ignored;
  std::filesystem::remove_all(directory_, ignored);
}

void Process::send_signal(int signal_number) const { ::kill(pid_, signal_number); }

std::optional<int> Process::wait_for_exit(std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!exit_status_) {
    int status = 0;
    if (::waitpid(pid_, &status, WNOHANG) == pid_) {
      exit_status_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
      break;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return exit_status_;
}

std::string Process::standard_output() const { return read_file(directory_ / "out.txt"); }

std::string Process::standard_error() const { return read_file(directory_ / "err.txt"); }

std::uint16_t free_port() {
  // Below the range the kernel hands out by itself (32768 and up on Linux):
  // the tests running beside this one get their ports from there all the
  // time, and one of them would now and then take a port between this
  // function finding it free and the service under test binding it. Each
  // test process starts at a place of its own in the range.
  constexpr int kFirst = 20'000;
  constexpr int kPorts = 10'000;
  static int next = static_cast<int>(::getpid()) * 37;
  for (int tries = 0; tries < kPorts; ++tries) {
    const auto port = static_cast<std::uint16_t>(kFirst + (next++ % kPorts));
    // Free for TCP and for UDP: a health listener takes the one, a discovery
    // server the other, and a test beside this one may hold either.
    bool is_free = true;
    for (const int type : {SOCK_STREAM, SOCK_DGRAM}) {
      const int fd = ::socket(AF_INET, type | SOCK_CLOEXEC, 0);
      if (fd < 0) {
        throw std::runtime_error("cannot find a free port");
      }
      // On every interface: a service may be told to listen on all of them.
      sockaddr_in address{};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_ANY);
      address.sin_port = htons(port);
      is_free =
          is_free && ::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0;
      ::close(fd);
    }
    if (is_free) {
      return port;
    }
  }
  throw std::runtime_error("cannot find a free port");
}

}  // namespace dse::test
