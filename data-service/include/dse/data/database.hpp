#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;
struct sqlite3_session;

/// SQLite as the data service uses it (§ Data service): one file in WAL mode,
/// errors as values, statements prepared once and reused.
namespace dse::data {

class Statement;

/// One connection to the database file.
class Database {
 public:
  enum class Access : std::uint8_t {
    /// The writer: creates the file if it is not there.
    read_write,
    /// A reader: sees what was committed when each of its statements began.
    read_only,
  };

  /// Opens `file` in WAL mode with `synchronous=NORMAL`: a commit survives
  /// the process being killed, and the file is never left inconsistent. A
  /// machine that loses its power can lose the last commits; see `sync_commits`.
  [[nodiscard]] static std::expected<Database, std::string> open(
      const std::filesystem::path& file, Access access = Access::read_write);

  Database(Database&&) noexcept;
  Database& operator=(Database&&) noexcept;
  Database(const Database&) = delete;
  Database& operator=(const Database&) = delete;
  ~Database();

  /// Runs SQL that returns nothing, one or more statements.
  [[nodiscard]] std::expected<void, std::string> execute(std::string_view sql);

  /// What is read while it is there is read as of one moment, whatever is committed meanwhile.
  class Snapshot {
   public:
    explicit Snapshot(Database& database)
        : database_(&database), begun_(database.execute("BEGIN").has_value()) {}
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;
    Snapshot(Snapshot&&) = delete;
    Snapshot& operator=(Snapshot&&) = delete;
    ~Snapshot() {
      if (begun_) {
        [[maybe_unused]] const auto ended = database_->execute("COMMIT");
      }
    }

   private:
    Database* database_;
    bool begun_;
  };

  /// A statement to bind, step and reset. It must not outlive the database.
  [[nodiscard]] std::expected<Statement, std::string> prepare(std::string_view sql);

  /// Runs `work` in a transaction: committed when it returns a value,
  /// rolled back when it returns an error, which is then returned. Inside a
  /// transaction that is already open, `work` is simply part of that one:
  /// whoever opened it commits it or rolls it back.
  template <class Work>
  [[nodiscard]] std::expected<void, std::string> transaction(Work work) {
    if (in_transaction()) {
      return work();
    }
    if (auto begun = execute("BEGIN IMMEDIATE"); !begun) {
      return begun;
    }
    std::expected<void, std::string> done = work();
    if (done) {
      done = execute("COMMIT");
    }
    if (!done) {
      // Whatever the rollback says, the first error is the one to report.
      [[maybe_unused]] const auto rolled_back = execute("ROLLBACK");
    }
    return done;
  }

  /// Whether a transaction is open on this connection.
  [[nodiscard]] bool in_transaction() const noexcept;

  /// Whether the commits from here on are on the disk, with all before them, before they return:
  /// they survive the machine losing its power. Not inside a transaction.
  [[nodiscard]] std::expected<void, std::string> sync_commits(bool synced);

  /// Moves what was committed from the log into the file, as far as nobody reads what was there
  /// before, without holding up a writer on another connection. The writer's own connection does
  /// it only once the log has 64 MB, for then its next commit can begin the log again.
  void checkpoint();

  /// Whether a statement of this connection has ever failed for the file's sake and not its own:
  /// the disk is full or gone, the file damaged, someone else's lock on it. What was to be
  /// written then was right, and is not there.
  [[nodiscard]] bool failed_to_write() const noexcept;

  /// How many rows the last insert, update or delete changed.
  [[nodiscard]] std::int64_t changes() const noexcept;

  /// Makes the changes that `Changes::patch` told of on a database that was the same before them.
  /// Inside a transaction. One that cannot be made says that it was not the same.
  [[nodiscard]] std::expected<void, std::string> apply(std::span<const std::uint8_t> patch);

  /// Writes the whole database as of one moment into a new file, whatever is written meanwhile.
  [[nodiscard]] std::expected<void, std::string> write_copy(const std::filesystem::path& file);

 private:
  friend class Changes;
  explicit Database(sqlite3* handle) noexcept : handle_(handle) {}
  [[nodiscard]] std::string error() const;

  sqlite3* handle_ = nullptr;
};

/// What is changed in a database for as long as it is there, row by row, whatever statements do it:
/// what a copy of the database needs to stay the same (§ Data service, "Copies"). Rows that end as
/// they began are no change.
class Changes {
 public:
  [[nodiscard]] static std::expected<Changes, std::string> since_now(Database& database);

  Changes(Changes&&) noexcept;
  Changes& operator=(Changes&&) = delete;
  Changes(const Changes&) = delete;
  Changes& operator=(const Changes&) = delete;
  ~Changes();

  [[nodiscard]] bool none() const noexcept;
  /// For `Database::apply`.
  [[nodiscard]] std::expected<std::vector<std::uint8_t>, std::string> patch();

 private:
  explicit Changes(sqlite3_session* handle) noexcept : handle_(handle) {}

  sqlite3_session* handle_ = nullptr;
};

/// A prepared statement. Parameters are numbered from 1 and columns from 0,
/// as SQLite numbers them.
class Statement {
 public:
  Statement(Statement&&) noexcept;
  Statement& operator=(Statement&&) noexcept;
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;
  ~Statement();

  Statement& bind(int parameter, std::int64_t value);
  /// The text is copied.
  Statement& bind(int parameter, std::string_view text);
  Statement& bind_null(int parameter);

  /// The next row: true when there is one to read, false when the statement is done.
  [[nodiscard]] std::expected<bool, std::string> step();

  /// Runs a statement that returns no rows, and makes it ready to bind again.
  [[nodiscard]] std::expected<void, std::string> run();

  /// Ready to bind and step again; the bindings are cleared.
  void reset() noexcept;

  [[nodiscard]] std::int64_t integer(int column) const noexcept;
  [[nodiscard]] std::string text(int column) const;
  [[nodiscard]] bool is_null(int column) const noexcept;

 private:
  friend class Database;
  explicit Statement(sqlite3_stmt* handle) noexcept : handle_(handle) {}

  sqlite3_stmt* handle_ = nullptr;
};

}  // namespace dse::data
