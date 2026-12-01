#pragma once

#include <atomic>
#include <filesystem>
#include <string>

#include <gtest/gtest.h>
#include <unistd.h>

/// What the data service's tests share: a directory of their own for
/// database files, removed when the test ends.
namespace dse::data::test {

class Scratch {
 public:
  Scratch() {
    static std::atomic<int> next{0};
    directory_ = std::filesystem::temp_directory_path() /
                 ("dse-data-" + std::to_string(::getpid()) + "-" + std::to_string(next++));
    std::filesystem::create_directories(directory_);
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  Scratch(Scratch&&) = delete;
  Scratch& operator=(Scratch&&) = delete;
  ~Scratch() {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }

  [[nodiscard]] std::filesystem::path file(const std::string& name = "dse.db") const {
    return directory_ / name;
  }
  [[nodiscard]] const std::filesystem::path& directory() const noexcept { return directory_; }

 private:
  std::filesystem::path directory_;
};

}  // namespace dse::data::test
