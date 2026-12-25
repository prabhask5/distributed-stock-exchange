#include "dse/data/store.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"

namespace dse::data {

namespace {

/// One queued write. `done`, when set, is told how it went once it is committed.
struct Queued {
  Store::Write work;
  std::size_t rows = 1;
  /// It must be in a transaction of its own.
  bool alone = false;
  std::shared_ptr<std::promise<std::expected<void, std::string>>> done;
  /// Its commit is synced to the disk.
  bool for_good = false;
};

}  // namespace

struct Store::State {
  explicit State(Database writer_connection) : writer(std::move(writer_connection)) {}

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

  /// Commits `batch` as one transaction. If one of its writes fails, the
  /// batch is written again one by one, and only the failing ones are lost;
  /// unless it was the file that failed: then all of it is, and what follows.
  void commit(std::vector<Queued>& batch) {
    const auto began = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::vector<std::expected<void, std::string>> results(batch.size());
    // One that is for good is a batch of its own.
    const bool synced = !broken && batch.front().for_good && writer.sync_commits(true).has_value();
    const auto together = broken
                              ? std::expected<void, std::string>(std::unexpect, counters.last_error)
                              : writer.transaction([&]() -> std::expected<void, std::string> {
                                  for (Queued& queued : batch) {
                                    if (auto wrote = queued.work(writer); !wrote) {
                                      return wrote;
                                    }
                                  }
                                  return {};
                                });
    if (synced) {
      // Should it fail, the next commits are synced too: slower, and no less right.
      [[maybe_unused]] const auto unsynced = writer.sync_commits(false);
    }
    std::uint64_t failed = 0;
    std::string error;
    if (!together) {
      error = together.error();
      for (std::size_t i = 0; i < batch.size(); ++i) {
        const bool alone = batch.size() > 1 && !writer.failed_to_write();
        results[i] = alone ? writer.transaction([&] { return batch[i].work(writer); })
                           : std::expected<void, std::string>(std::unexpect, error);
        if (!results[i]) {
          error = results[i].error();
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
  // A database from before positions had a cost: worked out once, from what was traded.
  const auto lacking = positions_lack_costs(*writer);
  if (!lacking) {
    return std::unexpected(std::format("{}: {}", file.string(), lacking.error()));
  }
  if (*lacking) {
    if (auto costed = writer->transaction([&] { return cost_positions(*writer); }); !costed) {
      return std::unexpected(std::format("{}: {}", file.string(), costed.error()));
    }
  }
  auto state = std::make_unique<State>(std::move(*writer));
  state->options = options;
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
  state->thread = std::thread([raw = state.get()] { raw->run(); });
  return std::unique_ptr<Store>(new Store(std::move(state)));
}

Store::~Store() {
  {
    const std::scoped_lock lock(state_->mutex);
    state_->stopping = true;
  }
  state_->work_arrived.notify_all();
  state_->thread.join();
}

void Store::write(Write work, std::size_t rows) {
  {
    const std::scoped_lock lock(state_->mutex);
    state_->queue.push_back(
        {.work = std::move(work), .rows = rows, .alone = false, .done = {}, .for_good = false});
    state_->queued_rows += rows;
  }
  state_->work_arrived.notify_one();
}

std::expected<void, std::string> Store::write_now(Write work) {
  return write_alone(std::move(work), false);
}

std::expected<void, std::string> Store::write_for_good(Write work) {
  return write_alone(std::move(work), true);
}

std::expected<void, std::string> Store::write_alone(Write work, bool for_good) {
  auto done = std::make_shared<std::promise<std::expected<void, std::string>>>();
  auto result = done->get_future();
  {
    const std::scoped_lock lock(state_->mutex);
    state_->queue.push_back({.work = std::move(work),
                             .rows = 1,
                             .alone = true,
                             .done = std::move(done),
                             .for_good = for_good});
    state_->queued_rows += 1;
  }
  state_->work_arrived.notify_one();
  return result.get();
}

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
