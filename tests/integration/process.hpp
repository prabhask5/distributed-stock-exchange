#pragma once

#include <sys/types.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dse::test {

/// A child process started from a real binary, with only the environment it
/// is given and its output captured. Killed when the object goes away.
class Process {
 public:
  Process(const std::filesystem::path& binary, const std::vector<std::string>& arguments,
          const std::map<std::string, std::string>& environment);
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;
  Process(Process&&) = delete;
  Process& operator=(Process&&) = delete;
  ~Process();

  void send_signal(int signal_number) const;

  /// The exit status once the process has exited, or nothing after `timeout`.
  /// A process ended by a signal reports 128 + the signal number.
  [[nodiscard]] std::optional<int> wait_for_exit(std::chrono::milliseconds timeout);

  [[nodiscard]] std::string standard_output() const;
  [[nodiscard]] std::string standard_error() const;

 private:
  std::filesystem::path directory_;
  pid_t pid_ = -1;
  std::optional<int> exit_status_;
};

/// A port that was free on every interface a moment ago, for TCP and for
/// UDP, from a range the kernel does not hand out by itself.
[[nodiscard]] std::uint16_t free_port();

/// A new empty directory under the system temporary directory.
[[nodiscard]] std::filesystem::path make_temporary_directory();

}  // namespace dse::test
