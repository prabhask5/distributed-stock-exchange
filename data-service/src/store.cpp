#include "dse/data/store.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <future>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <vector>

#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"

namespace dse::data {

namespace {

/// What became of a write that someone waits for.
struct Written {
  std::expected<void, std::string> how;
  /// The number of its commit; 0 when it changed nothing, or the database has no copies.
  std::int64_t seq = 0;
};

/// How often what was committed is moved from the log into the file.
constexpr std::chrono::milliseconds kMoveEvery{5'000};

/// The point a database is at.
std::expected<Point, std::string> point_of(Database& database) {
  auto row = database.prepare(
      "SELECT c.seq, COALESCE(t.term, 0), COALESCE(t.leader, 0) FROM copied c LEFT JOIN"
      " (SELECT term, leader FROM terms ORDER BY term DESC LIMIT 1) t ON 1");
  if (!row) {
    return std::unexpected(std::move(row.error()));
  }
  if (const auto found = row->step(); !found || !*found) {
    return std::unexpected(found ? "the database does not say how far it is" : found.error());
  }
  return Point{.term = row->integer(1), .leader = row->integer(2), .seq = row->integer(0)};
}

/// One queued write. `done`, when set, is told how it went once it is committed.
struct Queued {
  Store::Write work;
  std::size_t rows = 1;
  /// It must be in a transaction of its own.
  bool alone = false;
  std::shared_ptr<std::promise<Written>> done;
  /// Its commit is synced to the disk.
  bool for_good = false;
  /// The commit of a leader that this write makes here: it has a number already.
  std::shared_ptr<const std::vector<std::uint8_t>> patch;
};

}  // namespace

struct Store::State {
  explicit State(Database writer_connection) : writer(std::move(writer_connection)) {}

  std::filesystem::path file;
  StoreOptions options;
  Database writer;

  mutable std::mutex mutex;
  std::condition_variable work_arrived;
  std::deque<Queued> queue;
  std::size_t queued_rows = 0;
  bool stopping = false;
  Counters counters;

  std::mutex readers_mutex;
  std::condition_variable reader_free;
  std::vector<Database> readers;
  std::vector<Database*> free_readers;

  std::atomic<bool> broken{false};
  std::thread thread;

  /// Moves what was committed from the log into the file, with a connection of its own: that waits
  /// for the disk twice each time, and a writer that did it held up everyone who waited for it.
  std::optional<Database> mover;
  std::condition_variable_any no_more_moves;
  std::jthread moving;

  void move_commits(Database& with, const std::stop_token& enough) {
    std::mutex alone;
    std::unique_lock lock(alone);
    while (!no_more_moves.wait_for(lock, enough, kMoveEvery, [&] { return false; }) &&
           !enough.stop_requested()) {
      if (!broken) {
        with.checkpoint();
      }
    }
  }

  // --- copies ---
  mutable std::mutex commits_mutex;
  Point point;
  std::deque<Commit> commits;
  std::size_t commits_bytes = 0;
  std::function<bool(std::int64_t)> when_written;

  /// Keeps a commit for the copies, and lets the oldest go.
  void keep(std::shared_ptr<const std::vector<std::uint8_t>> patch) {
    commits_bytes += patch->size();
    commits.push_back({.seq = point.seq, .patch = std::move(patch)});
    while (commits_bytes > options.kept_commits && commits.size() > 1) {
      commits_bytes -= commits.front().patch->size();
      commits.pop_front();
    }
  }

  /// `work` in one transaction, which is numbered and kept for the copies when there may be any.
  /// The number is 0 when it changed nothing. `patch` when it is a leader's commit.
  template <class Work>
  Written write_down(Work work, const std::shared_ptr<const std::vector<std::uint8_t>>& patch) {
    if (options.kept_commits == 0) {
      return {.how = writer.transaction(std::move(work)), .seq = 0};
    }
    std::shared_ptr<const std::vector<std::uint8_t>> made = patch;
    Point now_at;
    const auto how = writer.transaction([&]() -> std::expected<void, std::string> {
      if (patch) {
        if (auto done = work(); !done) {
          return done;
        }
      } else {
        auto changes = Changes::since_now(writer);
        if (!changes) {
          return std::unexpected(std::move(changes.error()));
        }
        if (auto done = work(); !done || changes->none()) {
          return done;
        }
        if (auto counted = writer.execute("UPDATE copied SET seq = seq + 1"); !counted) {
          return counted;
        }
        auto told = changes->patch();
        if (!told) {
          return std::unexpected(std::move(told.error()));
        }
        made = std::make_shared<const std::vector<std::uint8_t>>(std::move(*told));
      }
      return point_of(writer).transform([&](const Point& at) { now_at = at; });
    });
    if (!how || !made) {
      return {.how = how, .seq = 0};
    }
    const std::scoped_lock lock(commits_mutex);
    point = now_at;
    keep(std::move(made));
    return {.how = {}, .seq = now_at.seq};
  }

  /// Commits `batch` as one transaction. If one of its writes fails, the
  /// batch is written again one by one, and only the failing ones are lost;
  /// unless it was the file that failed: then all of it is, and what follows.
  void commit(std::vector<Queued>& batch) {
    const auto began = std::chrono::steady_clock::now();
    std::vector<Written> results(batch.size());
    // One that is for good is a batch of its own.
    const bool synced = !broken && batch.front().for_good && writer.sync_commits(true).has_value();
    const Written together = broken ? Written{.how = std::unexpected(counters.last_error), .seq = 0}
                                    : write_down(
                                          [&]() -> std::expected<void, std::string> {
                                            for (Queued& queued : batch) {
                                              if (auto wrote = queued.work(writer); !wrote) {
                                                return wrote;
                                              }
                                            }
                                            return {};
                                          },
                                          batch.front().patch);
    if (synced) {
      // Should it fail, the next commits are synced too: slower, and no less right.
      [[maybe_unused]] const auto unsynced = writer.sync_commits(false);
    }
    std::uint64_t failed = 0;
    std::string error;
    if (together.how) {
      std::ranges::fill(results, together);
    } else {
      error = together.how.error();
      for (std::size_t i = 0; i < batch.size(); ++i) {
        const bool alone = batch.size() > 1 && !writer.failed_to_write();
        results[i] = alone ? write_down([&] { return batch[i].work(writer); }, batch[i].patch)
                           : Written{.how = std::unexpected(error), .seq = 0};
        if (!results[i].how) {
          error = results[i].how.error();
          ++failed;
        }
      }
    }
    if (writer.failed_to_write()) {
      broken = true;
    }
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - began);
    {
      const std::scoped_lock lock(mutex);
      ++counters.batches;
      counters.writes += batch.size() - failed;
      counters.failed_writes += failed;
      counters.longest = std::max(counters.longest, took);
      if (!error.empty()) {
        counters.last_error = std::move(error);
      }
    }
    for (std::size_t i = 0; i < batch.size(); ++i) {
      if (batch[i].done) {
        batch[i].done->set_value(std::move(results[i]));
      }
    }
  }

  void run() {
    std::vector<Queued> batch;
    std::unique_lock lock(mutex);
    while (true) {
      work_arrived.wait(lock, [this] { return stopping || !queue.empty(); });
      if (queue.empty()) {
        return;  // stopping, and nothing left to write
      }
      // A batch waits for more to come, unless it is full, someone waits for
      // its commit, or the store is closing.
      const auto deadline = std::chrono::steady_clock::now() + options.batch_interval;
      work_arrived.wait_until(lock, deadline, [this] {
        return stopping || queued_rows >= options.batch_rows ||
               std::ranges::any_of(queue,
                                   [](const Queued& queued) { return queued.done != nullptr; });
      });
      batch.clear();
      std::size_t rows = 0;
      while (!queue.empty() && rows < options.batch_rows) {
        // A write that must be alone ends the batch before it and is a batch itself.
        if (queue.front().alone && !batch.empty()) {
          break;
        }
        rows += queue.front().rows;
        const bool alone = queue.front().alone;
        batch.push_back(std::move(queue.front()));
        queue.pop_front();
        if (alone) {
          break;
        }
      }
      queued_rows -= std::min(queued_rows, rows);
      lock.unlock();
      commit(batch);
      lock.lock();
    }
  }
};

Store::Store(std::unique_ptr<State> state) : state_(std::move(state)) {}

std::expected<std::unique_ptr<Store>, std::string> Store::open(const std::filesystem::path& file,
                                                               const StoreOptions& options) {
  auto writer = Database::open(file, Database::Access::read_write);
  if (!writer) {
    return std::unexpected(std::move(writer.error()));
  }
  if (auto migrated = migrate(*writer, built_in_migrations(), options.now); !migrated) {
    return std::unexpected(std::format("{}: {}", file.string(), migrated.error()));
  }
  auto state = std::make_unique<State>(std::move(*writer));
  state->file = file;
  state->options = options;
  const auto point = point_of(state->writer);
  if (!point) {
    return std::unexpected(std::format("{}: {}", file.string(), point.error()));
  }
  state->point = *point;
  state->options.batch_rows = std::max<std::size_t>(options.batch_rows, 1);
  const std::size_t readers = std::max<std::size_t>(options.readers, 1);
  state->readers.reserve(readers);
  for (std::size_t i = 0; i < readers; ++i) {
    auto reader = Database::open(file, Database::Access::read_only);
    if (!reader) {
      return std::unexpected(std::move(reader.error()));
    }
    state->readers.push_back(std::move(*reader));
  }
  for (Database& reader : state->readers) {
    state->free_readers.push_back(&reader);
  }
  auto mover = Database::open(file, Database::Access::read_write);
  if (!mover) {
    return std::unexpected(std::move(mover.error()));
  }
  Database& moves = state->mover.emplace(std::move(*mover));
  state->thread = std::thread([raw = state.get()] { raw->run(); });
  state->moving = std::jthread([raw = state.get(), &moves](const std::stop_token& enough) {
    raw->move_commits(moves, enough);
  });
  return std::unique_ptr<Store>(new Store(std::move(state)));
}

Store::~Store() {
  {
    const std::scoped_lock lock(state_->mutex);
    state_->stopping = true;
  }
  state_->work_arrived.notify_all();
  state_->moving.request_stop();
  state_->moving.join();
  state_->mover.reset();  // the writer's connection is the last, which leaves no log behind
  state_->thread.join();
}

void Store::write(Write work, std::size_t rows) {
  {
    const std::scoped_lock lock(state_->mutex);
    state_->queue.push_back({.work = std::move(work),
                             .rows = rows,
                             .alone = false,
                             .done = {},
                             .for_good = false,
                             .patch = {}});
    state_->queued_rows += rows;
  }
  state_->work_arrived.notify_one();
}

std::expected<void, std::string> Store::write_now(Write work) {
  return write_alone(std::move(work), false, {});
}

std::expected<void, std::string> Store::write_for_good(Write work) {
  return write_alone(std::move(work), true, {});
}

std::expected<void, std::string> Store::write_alone(
    Write work, bool for_good, std::shared_ptr<const std::vector<std::uint8_t>> patch) {
  const bool made_here = patch == nullptr;
  auto done = std::make_shared<std::promise<Written>>();
  auto result = done->get_future();
  {
    const std::scoped_lock lock(state_->mutex);
    state_->queue.push_back({.work = std::move(work),
                             .rows = 1,
                             .alone = true,
                             .done = std::move(done),
                             .for_good = for_good,
                             .patch = std::move(patch)});
    state_->queued_rows += 1;
  }
  state_->work_arrived.notify_one();
  const Written written = result.get();
  if (made_here && written.seq != 0 && state_->when_written && !state_->when_written(written.seq)) {
    return std::unexpected("another copy of the database leads");
  }
  return written.how;
}

const std::filesystem::path& Store::file() const noexcept { return state_->file; }

Point Store::point() const {
  const std::scoped_lock lock(state_->commits_mutex);
  return state_->point;
}

std::expected<void, std::string> changed_beside_copies(Database& database, std::int64_t now) {
  if (auto counted =
          database.execute("UPDATE copied SET seq = seq + 1 WHERE EXISTS (SELECT 1 FROM terms)");
      !counted) {
    return counted;
  }
  auto began = database.prepare(
      "INSERT INTO terms (term, leader, began, at) SELECT term + 1, leader, (SELECT seq FROM"
      " copied), ?1 FROM terms ORDER BY term DESC LIMIT 1");
  return began ? began->bind(1, now).run() : std::unexpected(std::move(began.error()));
}

std::expected<void, std::string> Store::begin_term(std::int64_t leader, std::int64_t now,
                                                   std::int64_t heard_of) {
  const auto begun = write_for_good([&](Database& database) -> std::expected<void, std::string> {
    if (state_->options.kept_commits == 0) {
      // What is written from here on is not numbered: no copy has this commit, and one that comes
      // later is told so by its number.
      if (auto counted = database.execute("UPDATE copied SET seq = seq + 1"); !counted) {
        return counted;
      }
    }
    auto began = database.prepare(
        "INSERT INTO terms (term, leader, began, at) SELECT MAX(COALESCE((SELECT MAX(term) FROM"
        " terms), 0), ?4) + 1, ?1, (SELECT seq FROM copied) + ?2, ?3");
    if (!began) {
      return std::unexpected(std::move(began.error()));
    }
    return began->bind(1, leader)
        .bind(2, std::int64_t{state_->options.kept_commits == 0 ? 0 : 1})
        .bind(3, now)
        .bind(4, heard_of)
        .run();
  });
  if (begun && state_->options.kept_commits == 0) {
    if (const auto at = read([](Database& database) { return point_of(database); }); at) {
      const std::scoped_lock lock(state_->commits_mutex);
      state_->point = *at;
    }
  }
  return begun;
}

bool Store::has_been(const Point& point) {
  const Point here = this->point();
  if (point.term <= 0 || point.seq > here.seq) {
    return false;
  }
  return read([&](Database& database) {
    auto row = database.prepare(
        "SELECT leader, (SELECT began FROM terms WHERE term > ?1 ORDER BY term LIMIT 1)"
        " FROM terms WHERE term = ?1");
    if (!row) {
      return false;
    }
    if (const auto found = row->bind(1, point.term).step(); !found || !*found) {
      return false;
    }
    return row->integer(0) == point.leader && (row->is_null(1) || point.seq < row->integer(1));
  });
}

std::expected<void, std::string> Store::make(const Commit& commit) {
  return write_alone(
      [patch = commit.patch,
       seq = commit.seq](Database& database) -> std::expected<void, std::string> {
        if (auto made = database.apply(*patch); !made) {
          return made;
        }
        const auto at = point_of(database);
        if (!at) {
          return std::unexpected(at.error());
        }
        if (at->seq != seq) {
          return std::unexpected(std::format("commit {} made it {}", seq, at->seq));
        }
        return {};
      },
      false, commit.patch);
}

std::vector<Commit> Store::commits_after(std::int64_t seq, std::size_t bytes,
                                         std::size_t most) const {
  const std::scoped_lock lock(state_->commits_mutex);
  std::vector<Commit> after;
  if (state_->commits.empty() || state_->commits.front().seq > seq + 1) {
    return after;
  }
  std::size_t taken = 0;
  for (auto at = state_->commits.begin() + (seq + 1 - state_->commits.front().seq);
       at < state_->commits.end() && taken < bytes && after.size() < most; ++at) {
    taken += at->patch->size();
    after.push_back(*at);
  }
  return after;
}

bool Store::keeps_after(std::int64_t seq) const {
  const std::scoped_lock lock(state_->commits_mutex);
  return seq == state_->point.seq ||
         (!state_->commits.empty() && state_->commits.front().seq <= seq + 1);
}

void Store::when_written(std::function<bool(std::int64_t seq)> then) {
  state_->when_written = std::move(then);
}

int Store::schema() noexcept { return built_in_migrations().back().version; }

bool Store::broken() const noexcept { return state_->broken; }

void Store::flush() {
  // A write of nothing, alone: when it is committed, so is all that was before it.
  [[maybe_unused]] const auto committed =
      write_now([](Database&) -> std::expected<void, std::string> { return {}; });
}

Store::Counters Store::counters() const {
  const std::scoped_lock lock(state_->mutex);
  Counters counters = state_->counters;
  counters.queued = state_->queue.size();
  return counters;
}

Database* Store::borrow_reader() {
  std::unique_lock lock(state_->readers_mutex);
  state_->reader_free.wait(lock, [this] { return !state_->free_readers.empty(); });
  Database* const reader = state_->free_readers.back();
  state_->free_readers.pop_back();
  return reader;
}

Store::Lease::Lease(Store& store) : store_(&store), database_(store.borrow_reader()) {}

Store::Lease::~Lease() {
  {
    const std::scoped_lock lock(store_->state_->readers_mutex);
    store_->state_->free_readers.push_back(database_);
  }
  store_->state_->reader_free.notify_one();
}

}  // namespace dse::data
