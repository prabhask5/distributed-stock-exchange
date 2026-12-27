#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dse/engine/types.hpp"

namespace dse::engine {

/// One record of the journal: an input as the sequencer stamped it (§ Matching engine).
/// 128 bytes, written as they are; `crc` covers everything after itself.
struct JournalRecord {
  static constexpr std::uint16_t kMagic = 0xD5E1;

  std::uint32_t crc = 0;
  std::uint16_t magic = kMagic;
  std::uint16_t market_id = 0;
  /// Counts the journal's records from 1, across markets and segments.
  std::uint64_t journal_seq = 0;
  Input input;
  std::uint64_t reserved = 0;
};
static_assert(sizeof(JournalRecord) == 128);
static_assert(std::has_unique_object_representations_v<JournalRecord>);

enum class JournalSync : std::uint8_t {
  /// A commit is on disk (`fdatasync`) before it returns: what "acknowledged means journaled"
  /// needs.
  batch,
  /// A commit is handed to the operating system and no more: for benchmarks and previews.
  none,
};

struct JournalConfig {
  /// Holds the segment files; made if it is not there.
  std::filesystem::path directory;
  JournalSync sync = JournalSync::batch;
  /// Records per segment file: 256 MB of them. Tests use fewer.
  std::uint64_t segment_records = 2'097'152;
};

/// The engine's append-only journal (§ Matching engine): fixed-size records in
/// pre-allocated segment files, made durable a batch at a time.
///
/// One thread uses a journal. `append` only copies into the batch; `commit`
/// writes the batch with one `pwrite` per segment it touches and, with
/// `JournalSync::batch`, one `fdatasync`. Nothing here allocates after `open`
/// except when a new segment file is made.
class Journal {
 public:
  /// The most records one commit holds, and so the most a crash can tear.
  static constexpr std::size_t kMaxBatch = 4096;

  /// Opens the journal, reading what is there: `replay` is called for every
  /// record after `after_seq` (0 for all), in order. A torn end (the batch
  /// that was being written when the process died) is cut off; a damaged
  /// record with intact records well after it is an error that names the
  /// file and the offset, and so is a record missing between `after_seq`
  /// and the first one found.
  [[nodiscard]] static std::expected<std::unique_ptr<Journal>, std::string> open(
      const JournalConfig& config, std::uint64_t after_seq,
      const std::function<void(const JournalRecord&)>& replay);

  Journal(const Journal&) = delete;
  Journal& operator=(const Journal&) = delete;
  Journal(Journal&&) = delete;
  Journal& operator=(Journal&&) = delete;
  ~Journal();

  /// Adds a record to the batch and returns its `journal_seq`. The batch must
  /// not be full (`pending() < kMaxBatch`).
  std::uint64_t append(std::uint16_t market_id, const Input& input) noexcept;

  /// Writes the batch and makes it durable. On an error the batch is kept.
  [[nodiscard]] std::expected<void, std::string> commit();

  /// How many records wait for the next commit.
  [[nodiscard]] std::size_t pending() const noexcept { return pending_; }
  /// The last record appended, and the last one a commit has made durable.
  [[nodiscard]] std::uint64_t last_appended() const noexcept { return next_seq_ - 1; }
  [[nodiscard]] std::uint64_t last_durable() const noexcept { return next_seq_ - 1 - pending_; }

  /// Deletes the segment files that hold only records before `seq`: called
  /// once a snapshot makes them unnecessary.
  void discard_before(std::uint64_t seq);

 private:
  struct Segment {
    std::uint64_t first_seq = 0;
    std::filesystem::path path;
  };

  explicit Journal(JournalConfig config);

  [[nodiscard]] std::expected<void, std::string> read_existing(
      std::uint64_t after_seq, const std::function<void(const JournalRecord&)>& replay);
  /// Makes the segment that holds `seq` the open one, creating its file if needed.
  [[nodiscard]] std::expected<void, std::string> use_segment(std::uint64_t seq);
  [[nodiscard]] std::filesystem::path segment_path(std::uint64_t first_seq) const;
  [[nodiscard]] std::uint64_t segment_start(std::uint64_t seq) const noexcept {
    return ((seq - 1) / config_.segment_records * config_.segment_records) + 1;
  }

  JournalConfig config_;
  std::vector<Segment> segments_;
  int fd_ = -1;
  /// The first record of the open segment; 0 when none is open.
  std::uint64_t open_first_seq_ = 0;
  std::uint64_t next_seq_ = 1;
  std::size_t pending_ = 0;
  std::vector<JournalRecord> batch_;
};

}  // namespace dse::engine
