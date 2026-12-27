#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dse::engine {

/// An engine's state as of a journal record (§ Matching engine): with it, recovery
/// replays only the records after `journal_seq`.
struct Snapshot {
  std::uint64_t journal_seq = 0;
  std::vector<std::byte> state;
};

/// Writes a snapshot file into `directory` so that it is either whole or not
/// there: to a temporary name, synced, renamed, and the directory synced.
/// Older snapshots are then deleted, all but the one before this.
[[nodiscard]] std::expected<void, std::string> write_snapshot(
    const std::filesystem::path& directory, std::uint64_t journal_seq,
    std::span<const std::byte> state);

/// The newest snapshot in `directory` that is whole (its checksum holds);
/// nothing when there is none.
[[nodiscard]] std::optional<Snapshot> read_newest_snapshot(const std::filesystem::path& directory);

/// The whole snapshot before the newest whole one, or that one if it is the only one.
[[nodiscard]] std::optional<Snapshot> read_earlier_snapshot(const std::filesystem::path& directory);

/// The `journal_seq` of every snapshot file in `directory`, oldest first.
[[nodiscard]] std::vector<std::uint64_t> list_snapshots(const std::filesystem::path& directory);

}  // namespace dse::engine
