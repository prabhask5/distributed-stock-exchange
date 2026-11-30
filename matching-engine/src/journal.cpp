#include "dse/engine/journal.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <format>
#include <span>
#include <system_error>

#include "dse/engine/crc32c.hpp"

namespace dse::engine {

namespace {

constexpr std::string_view kPrefix = "journal-";
constexpr std::string_view kSuffix = ".seg";
constexpr std::size_t kRecord = sizeof(JournalRecord);

std::string error_text(std::string_view what, const std::filesystem::path& path) {
  return std::format("journal: {} {}: {}", what, path.string(),
                     std::generic_category().message(errno));
}

std::uint32_t checksum(const JournalRecord& record) noexcept {
  return crc32c(std::as_bytes(std::span(&record, 1)).subspan(sizeof record.crc));
}

bool valid(const JournalRecord& record, std::uint64_t expected_seq) noexcept {
  return record.magic == JournalRecord::kMagic && record.journal_seq == expected_seq &&
         record.crc == checksum(record);
}

/// Reads as much of `size` bytes at `offset` as the file has; returns how many.
std::size_t read_at(int fd, char* data, std::size_t size, off_t offset) noexcept {
  std::size_t done = 0;
  while (done < size) {
    const ssize_t got = pread(fd, data + done, size - done, offset + static_cast<off_t>(done));
    if (got < 0 && errno == EINTR) {
      continue;
    }
    if (got <= 0) {
      break;
    }
    done += static_cast<std::size_t>(got);
  }
  return done;
}

/// Reads one record at `offset`; false at or past the end of the file.
bool read_record(int fd, off_t offset, JournalRecord& record) noexcept {
  return read_at(fd, reinterpret_cast<char*>(&record), kRecord, offset) == kRecord;
}

/// The records of one segment file, read a block at a time: replay is bound
/// by the disk and the checksum, not by a system call per record.
class SegmentReader {
 public:
  SegmentReader(int fd, std::uint64_t first_seq) : fd_(fd), first_seq_(first_seq), block_(kBlock) {}

  /// The record `seq` of this segment, or null when the file ends before it.
  [[nodiscard]] const JournalRecord* record(std::uint64_t seq) noexcept {
    if (seq < block_seq_ || seq >= block_seq_ + held_) {
      block_seq_ = seq;
      held_ = read_at(fd_, reinterpret_cast<char*>(block_.data()), kBlock * kRecord,
                      static_cast<off_t>((seq - first_seq_) * kRecord)) /
              kRecord;
      if (held_ == 0) {
        return nullptr;
      }
    }
    return &block_[seq - block_seq_];
  }

 private:
  static constexpr std::size_t kBlock = 2048;

  int fd_;
  std::uint64_t first_seq_;
  std::vector<JournalRecord> block_;
  std::uint64_t block_seq_ = 0;
  std::size_t held_ = 0;
};

bool write_all(int fd, const char* data, std::size_t size, off_t offset) noexcept {
  std::size_t done = 0;
  while (done < size) {
    const ssize_t put = pwrite(fd, data + done, size - done, offset + static_cast<off_t>(done));
    if (put < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    done += static_cast<std::size_t>(put);
  }
  return true;
}

/// Makes a new file's existence durable: the directory entry is data too.
bool sync_directory(const std::filesystem::path& directory) noexcept {
  const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  const bool synced = fsync(fd) == 0;
  close(fd);
  return synced;
}

}  // namespace

Journal::Journal(JournalConfig config) : config_(std::move(config)), batch_(kMaxBatch) {}

Journal::~Journal() {
  if (fd_ >= 0) {
    close(fd_);
  }
}

std::filesystem::path Journal::segment_path(std::uint64_t first_seq) const {
  return config_.directory / std::format("{}{:020}{}", kPrefix, first_seq, kSuffix);
}

std::expected<std::unique_ptr<Journal>, std::string> Journal::open(
    const JournalConfig& config, std::uint64_t after_seq,
    const std::function<void(const JournalRecord&)>& replay) {
  if (config.segment_records < kMaxBatch) {
    return std::unexpected("journal: a segment holds at least one batch");
  }
  std::error_code error;
  std::filesystem::create_directories(config.directory, error);
  if (error) {
    return std::unexpected(
        std::format("journal: cannot create {}: {}", config.directory.string(), error.message()));
  }
  std::unique_ptr<Journal> journal(new Journal(config));
  for (const auto& entry : std::filesystem::directory_iterator(config.directory, error)) {
    const std::string name = entry.path().filename().string();
    if (!name.starts_with(kPrefix) || !name.ends_with(kSuffix)) {
      continue;
    }
    const std::string_view digits = std::string_view(name).substr(
        kPrefix.size(), name.size() - kPrefix.size() - kSuffix.size());
    std::uint64_t first_seq = 0;
    const auto [end, parsed] =
        std::from_chars(digits.data(), digits.data() + digits.size(), first_seq);
    if (parsed != std::errc{} || end != digits.data() + digits.size() ||
        first_seq != journal->segment_start(first_seq)) {
      return std::unexpected(
          std::format("journal: {} is not a segment of this journal", entry.path().string()));
    }
    journal->segments_.push_back({first_seq, entry.path()});
  }
  if (error) {
    return std::unexpected(
        std::format("journal: cannot list {}: {}", config.directory.string(), error.message()));
  }
  std::ranges::sort(journal->segments_, {}, &Segment::first_seq);

  if (auto read = journal->read_existing(after_seq, replay); !read) {
    return std::unexpected(std::move(read).error());
  }
  if (auto ready = journal->use_segment(journal->next_seq_); !ready) {
    return std::unexpected(std::move(ready).error());
  }
  return journal;
}

std::expected<void, std::string> Journal::read_existing(
    std::uint64_t after_seq, const std::function<void(const JournalRecord&)>& replay) {
  next_seq_ = after_seq + 1;
  // Segments wholly before the first record wanted are not read.
  std::size_t index = 0;
  while (index + 1 < segments_.size() && segments_[index + 1].first_seq <= next_seq_) {
    ++index;
  }
  if (segments_.empty()) {
    return {};
  }
  if (segments_[index].first_seq > next_seq_) {
    return std::unexpected(std::format("journal: record {} is missing: the oldest segment is {}",
                                       next_seq_, segments_[index].path.string()));
  }

  for (; index < segments_.size(); ++index) {
    const Segment& segment = segments_[index];
    if (segment.first_seq > next_seq_) {
      // The records between the end of what was read and this segment do not exist.
      break;
    }
    const int fd = ::open(segment.path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
      return std::unexpected(error_text("cannot open", segment.path));
    }
    const std::uint64_t segment_end = segment.first_seq + config_.segment_records;
    bool ended = false;
    SegmentReader reader(fd, segment.first_seq);
    while (next_seq_ < segment_end) {
      const auto offset = static_cast<off_t>((next_seq_ - segment.first_seq) * kRecord);
      if (const JournalRecord* const record = reader.record(next_seq_);
          record != nullptr && valid(*record, next_seq_)) {
        replay(*record);
        ++next_seq_;
        continue;
      }
      // Not a record. Either the journal ends here, in the batch that was
      // being written, or this record was durable once and has been damaged:
      // then the record a whole batch further on is intact.
      const std::uint64_t probe_seq = next_seq_ + kMaxBatch;
      JournalRecord probe;
      bool intact_beyond = false;
      if (probe_seq < segment_end) {
        intact_beyond =
            read_record(fd, static_cast<off_t>((probe_seq - segment.first_seq) * kRecord), probe) &&
            valid(probe, probe_seq);
      } else if (index + 1 < segments_.size() && segments_[index + 1].first_seq == segment_end) {
        const int next_fd = ::open(segments_[index + 1].path.c_str(), O_RDONLY | O_CLOEXEC);
        if (next_fd >= 0) {
          intact_beyond =
              read_record(next_fd, static_cast<off_t>((probe_seq - segment_end) * kRecord),
                          probe) &&
              valid(probe, probe_seq);
          close(next_fd);
        }
      }
      if (intact_beyond) {
        close(fd);
        return std::unexpected(std::format(
            "journal: {} is damaged at offset {} (record {}), with intact records after it",
            segment.path.string(), offset, next_seq_));
      }
      ended = true;
      break;
    }
    close(fd);
    if (ended) {
      break;
    }
  }

  // Whatever lies after the end is the remains of a batch that was never
  // acknowledged. It is wiped, so that it cannot be taken for records later:
  // the rest of a batch in this segment, and any segment after it.
  const std::uint64_t start = segment_start(next_seq_);
  for (std::size_t i = segments_.size(); i > 0; --i) {
    const Segment& later = segments_[i - 1];
    if (later.first_seq <= start) {
      continue;
    }
    if (later.first_seq >= next_seq_ + kMaxBatch) {
      // Further on than a torn batch reaches: records are missing in between.
      return std::unexpected(std::format("journal: the records end at {} but {} is there",
                                         next_seq_ - 1, later.path.string()));
    }
    std::filesystem::remove(later.path);
    segments_.erase(segments_.begin() + static_cast<std::ptrdiff_t>(i - 1));
  }
  if (!segments_.empty() && segments_.back().first_seq == start) {
    const Segment& segment = segments_.back();
    const int fd = ::open(segment.path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
      return std::unexpected(error_text("cannot open", segment.path));
    }
    const std::uint64_t wipe_end =
        std::min<std::uint64_t>(next_seq_ + kMaxBatch, start + config_.segment_records);
    const std::vector<char> zeros((wipe_end - next_seq_) * kRecord, 0);
    const bool wiped = write_all(fd, zeros.data(), zeros.size(),
                                 static_cast<off_t>((next_seq_ - start) * kRecord)) &&
                       fdatasync(fd) == 0;
    close(fd);
    if (!wiped) {
      return std::unexpected(error_text("cannot write", segment.path));
    }
  }
  return {};
}

std::expected<void, std::string> Journal::use_segment(std::uint64_t seq) {
  const std::uint64_t first_seq = segment_start(seq);
  if (first_seq == open_first_seq_) {
    return {};
  }
  if (fd_ >= 0) {
    close(fd_);
    fd_ = -1;
    open_first_seq_ = 0;
  }
  const std::filesystem::path path = segment_path(first_seq);
  const bool existed = std::ranges::contains(segments_, first_seq, &Segment::first_seq);
  const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  if (fd < 0) {
    return std::unexpected(error_text("cannot open", path));
  }
  if (!existed) {
    // The whole segment at once, so that a commit never has to grow the file.
    const int failed =
        posix_fallocate(fd, 0, static_cast<off_t>(config_.segment_records * kRecord));
    if (failed != 0 || fsync(fd) != 0 || !sync_directory(config_.directory)) {
      errno = failed != 0 ? failed : errno;
      const std::string message = error_text("cannot allocate", path);
      close(fd);
      std::filesystem::remove(path);
      return std::unexpected(message);
    }
    segments_.push_back({first_seq, path});
  }
  fd_ = fd;
  open_first_seq_ = first_seq;
  return {};
}

std::uint64_t Journal::append(std::uint16_t market_id, const Input& input) noexcept {
  JournalRecord& record = batch_[pending_++];
  record.magic = JournalRecord::kMagic;
  record.market_id = market_id;
  record.journal_seq = next_seq_++;
  record.input = input;
  record.reserved = 0;
  record.crc = checksum(record);
  return record.journal_seq;
}

std::expected<void, std::string> Journal::commit() {
  std::size_t written = 0;
  while (written < pending_) {
    const std::uint64_t seq = batch_[written].journal_seq;
    if (auto ready = use_segment(seq); !ready) {
      return ready;
    }
    const std::uint64_t room = open_first_seq_ + config_.segment_records - seq;
    const std::size_t count = std::min<std::uint64_t>(pending_ - written, room);
    if (!write_all(fd_, reinterpret_cast<const char*>(&batch_[written]), count * kRecord,
                   static_cast<off_t>((seq - open_first_seq_) * kRecord)) ||
        (config_.sync == JournalSync::batch && fdatasync(fd_) != 0)) {
      return std::unexpected(error_text("cannot write", segment_path(open_first_seq_)));
    }
    written += count;
  }
  pending_ = 0;
  return {};
}

void Journal::discard_before(std::uint64_t seq) {
  const std::uint64_t keep_from = segment_start(seq);
  for (std::size_t i = segments_.size(); i > 0; --i) {
    if (segments_[i - 1].first_seq < keep_from && segments_[i - 1].first_seq != open_first_seq_) {
      std::filesystem::remove(segments_[i - 1].path);
      segments_.erase(segments_.begin() + static_cast<std::ptrdiff_t>(i - 1));
    }
  }
}

}  // namespace dse::engine
