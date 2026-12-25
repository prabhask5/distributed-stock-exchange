#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "dse/data/database.hpp"

/// The data service's database at work (spec 06): one thread writes, in
/// batched transactions; readers have connections of their own and never
/// wait for the writer.
namespace dse::data {

struct StoreOptions {
  /// A batch is committed when it has waited this long or holds this many rows.
  std::chrono::milliseconds batch_interval{50};
  std::size_t batch_rows = 10'000;
  /// Connections that `read` shares among its callers.
  std::size_t readers = 4;
  /// Stamps the migrations applied at start (Unix seconds).
  std::int64_t now = 0;
};

class Store {
 public:
  /// A piece of writing: it runs on the writer's thread inside a transaction.
  using Write = std::function<std::expected<void, std::string>(Database&)>;

  /// Opens (creating it if need be) the database `file`, brings its schema
  /// up to date with the built-in migrations, and starts the writer.
  [[nodiscard]] static std::expected<std::unique_ptr<Store>, std::string> open(
      const std::filesystem::path& file, const StoreOptions& options = {});

  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;
  Store(Store&&) = delete;
  Store& operator=(Store&&) = delete;
  /// Commits what is queued, then stops the writer.
  ~Store();

  /// Queues a write and returns at once. It is committed with the others of
  /// its batch, in the order queued, within the batch interval. `rows` is how
  /// much it counts towards the size of a batch.
  ///
  /// A write that returns an error is a mistake in the service, not in its
  /// input: its batch is rolled back and written again one write to a
  /// transaction, so that only the failing one is lost, and it is counted.
  ///
  /// A write that fails because the file cannot be written (`broken`) is no such mistake, and
  /// none after it is tried: what comes later must not be recorded over what is missing.
  void write(Write work, std::size_t rows = 1);

  /// Writes in a transaction of its own and returns when it is committed,
  /// with the write's error if it had one: for a change its user is waiting
  /// to see. Everything queued before it is committed first.
  [[nodiscard]] std::expected<void, std::string> write_now(Write work);

  /// The same, and it is on the disk when this returns, with everything committed before it: for
  /// what someone is told they have (an account, a key), which nobody else knows of. The engines'
  /// output needs no such care: they have it in their journals, and it is asked for again.
  [[nodiscard]] std::expected<void, std::string> write_for_good(Write work);

  /// Returns when everything queued before the call is committed.
  void flush();

  /// Runs `work` with one of the read connections, waiting for one to be
  /// free. All its statements see what was committed when the first of them began.
  template <class Work>
  auto read(Work work) {
    const Lease lease(*this);
    const Database::Snapshot as_of_one_moment(lease.database());
    return work(lease.database());
  }

  struct Counters {
    std::uint64_t batches = 0;
    std::uint64_t writes = 0;
    std::uint64_t failed_writes = 0;
    std::size_t queued = 0;
    /// What the last write that failed said.
    std::string last_error;
    /// The longest a batch has taken to write.
    std::chrono::milliseconds longest{0};
  };
  [[nodiscard]] Counters counters() const;

  /// Whether the file could not be written: a full disk, one that is gone, a damaged file.
  /// Nothing has been written from then on and nothing will be; opened again, the store goes
  /// on from what was committed.
  [[nodiscard]] bool broken() const noexcept;

 private:
  struct State;
  explicit Store(std::unique_ptr<State> state);

  /// A read connection, borrowed for the length of one `read`.
  class Lease {
   public:
    explicit Lease(Store& store);
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    Lease(Lease&&) = delete;
    Lease& operator=(Lease&&) = delete;
    ~Lease();
    [[nodiscard]] Database& database() const noexcept { return *database_; }

   private:
    Store* store_;
    Database* database_;
  };

  std::expected<void, std::string> write_alone(Write work, bool for_good);

  /// Waits for a read connection to be free and takes it.
  [[nodiscard]] Database* borrow_reader();

  std::unique_ptr<State> state_;
};

}  // namespace dse::data
