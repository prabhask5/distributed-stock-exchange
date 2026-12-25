#include "dse/engine/snapshot.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <format>
#include <fstream>
#include <ranges>
#include <system_error>

#include "dse/engine/crc32c.hpp"

namespace dse::engine {

namespace {

constexpr std::string_view kPrefix = "snapshot-";
constexpr std::string_view kSuffix = ".snap";
constexpr std::uint32_t kMagic = 0x50534453;  // "SDSP"
constexpr std::uint32_t kVersion = 1;

struct Header {
  std::uint32_t magic = kMagic;
  std::uint32_t version = kVersion;
  std::uint64_t journal_seq = 0;
  std::uint64_t size = 0;
  std::uint32_t crc = 0;
  std::uint32_t reserved = 0;
};
static_assert(sizeof(Header) == 32);

std::filesystem::path path_of(const std::filesystem::path& directory, std::uint64_t journal_seq) {
  return directory / std::format("{}{:020}{}", kPrefix, journal_seq, kSuffix);
}

std::string failure(std::string_view what, const std::filesystem::path& path) {
  return std::format("snapshot: {} {}: {}", what, path.string(),
                     std::generic_category().message(errno));
}

bool write_all(int fd, const void* data, std::size_t size) noexcept {
  const char* bytes = static_cast<const char*>(data);
  while (size > 0) {
    const ssize_t put = write(fd, bytes, size);
    if (put < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    bytes += put;
    size -= static_cast<std::size_t>(put);
  }
  return true;
}

}  // namespace

std::vector<std::uint64_t> list_snapshots(const std::filesystem::path& directory) {
  std::vector<std::uint64_t> found;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
    const std::string name = entry.path().filename().string();
    if (!name.starts_with(kPrefix) || !name.ends_with(kSuffix)) {
      continue;
    }
    const std::string_view digits = std::string_view(name).substr(
        kPrefix.size(), name.size() - kPrefix.size() - kSuffix.size());
    std::uint64_t journal_seq = 0;
    const auto [end, parsed] =
        std::from_chars(digits.data(), digits.data() + digits.size(), journal_seq);
    if (parsed == std::errc{} && end == digits.data() + digits.size()) {
      found.push_back(journal_seq);
    }
  }
  std::ranges::sort(found);
  return found;
}

std::expected<void, std::string> write_snapshot(const std::filesystem::path& directory,
                                                std::uint64_t journal_seq,
                                                std::span<const std::byte> state) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    return std::unexpected(
        std::format("snapshot: cannot create {}: {}", directory.string(), error.message()));
  }
  const std::filesystem::path path = path_of(directory, journal_seq);
  const std::filesystem::path temporary = path.string() + ".tmp";
  const Header header{.journal_seq = journal_seq, .size = state.size(), .crc = crc32c(state)};

  const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    return std::unexpected(failure("cannot create", temporary));
  }
  const bool written = write_all(fd, &header, sizeof header) &&
                       write_all(fd, state.data(), state.size()) && fsync(fd) == 0;
  const int write_error = errno;
  close(fd);
  if (!written) {
    errno = write_error;
    const std::string message = failure("cannot write", temporary);
    std::filesystem::remove(temporary, error);
    return std::unexpected(message);
  }
  if (std::rename(temporary.c_str(), path.c_str()) != 0) {
    return std::unexpected(failure("cannot rename to", path));
  }
  const int directory_fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (directory_fd < 0 || fsync(directory_fd) != 0) {
    const std::string message = failure("cannot sync", directory);
    if (directory_fd >= 0) {
      close(directory_fd);
    }
    return std::unexpected(message);
  }
  close(directory_fd);

  // This one and the one before it stay: if this one turns out damaged, the
  // older one and the journal after it still lead to the same state.
  std::vector<std::uint64_t> all = list_snapshots(directory);
  std::erase_if(all, [&](std::uint64_t seq) { return seq >= journal_seq; });
  if (!all.empty()) {
    all.pop_back();
  }
  for (const std::uint64_t old : all) {
    std::filesystem::remove(path_of(directory, old), error);
  }
  return {};
}

namespace {

/// The snapshot of that record, if it is whole.
std::optional<Snapshot> read_snapshot(const std::filesystem::path& directory,
                                      std::uint64_t journal_seq) {
  const std::filesystem::path path = path_of(directory, journal_seq);
  std::ifstream file(path, std::ios::binary);
  Header header;
  if (!file.read(reinterpret_cast<char*>(&header), sizeof header) || header.magic != kMagic ||
      header.version != kVersion || header.journal_seq != journal_seq) {
    return std::nullopt;
  }
  std::error_code error;
  const auto file_size = std::filesystem::file_size(path, error);
  if (error || file_size != sizeof header + header.size) {
    return std::nullopt;
  }
  Snapshot snapshot{.journal_seq = header.journal_seq};
  snapshot.state.resize(header.size);
  if (!file.read(reinterpret_cast<char*>(snapshot.state.data()),
                 static_cast<std::streamsize>(header.size)) ||
      crc32c(snapshot.state) != header.crc) {
    return std::nullopt;
  }
  return snapshot;
}

}  // namespace

std::optional<Snapshot> read_newest_snapshot(const std::filesystem::path& directory) {
  const std::vector<std::uint64_t> all = list_snapshots(directory);
  for (const std::uint64_t seq : std::views::reverse(all)) {
    if (auto snapshot = read_snapshot(directory, seq)) {
      return snapshot;
    }
  }
  return std::nullopt;
}

std::optional<Snapshot> read_earlier_snapshot(const std::filesystem::path& directory) {
  auto newest = read_newest_snapshot(directory);
  if (!newest) {
    return std::nullopt;
  }
  const std::vector<std::uint64_t> all = list_snapshots(directory);
  for (const std::uint64_t seq : std::views::reverse(all)) {
    if (seq < newest->journal_seq) {
      if (auto earlier = read_snapshot(directory, seq)) {
        return earlier;
      }
    }
  }
  return newest;
}

}  // namespace dse::engine
