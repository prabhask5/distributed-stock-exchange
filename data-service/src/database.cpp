#include "dse/data/database.hpp"

#include <sqlite3.h>

#include <format>
#include <utility>

namespace dse::data {

namespace {

/// Where a connection keeps that its file has failed it: its statements know the connection.
constexpr const char* kFailed = "dse.failed";

/// After an error: whether it was the file's.
void mind_error(sqlite3* handle) {
  switch (sqlite3_errcode(handle)) {
    case SQLITE_FULL:
    case SQLITE_IOERR:
    case SQLITE_READONLY:
    case SQLITE_CANTOPEN:
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
    case SQLITE_NOMEM:
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
    case SQLITE_PROTOCOL:
      // Any address that is not null will do.
      sqlite3_set_clientdata(handle, kFailed, handle, nullptr);
      break;
    default:
      break;
  }
}

}  // namespace

std::expected<Database, std::string> Database::open(const std::filesystem::path& file,
                                                    Access access) {
  // A leader's commit is made here inside a savepoint, for which SQLite keeps the pages as they
  // were: in memory, up to this much, and beyond 64 KB in a file if it is not told so. That file
  // was half of what a copy wrote to its disk.
  static const int kept_in_memory =
      sqlite3_config(SQLITE_CONFIG_STMTJRNL_SPILL, 16 << 20);  // before the first database
  static_cast<void>(kept_in_memory);
  sqlite3* handle = nullptr;
  const int flags = (access == Access::read_write ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE
                                                  : SQLITE_OPEN_READONLY) |
                    SQLITE_OPEN_NOMUTEX;
  const int opened = sqlite3_open_v2(file.c_str(), &handle, flags, nullptr);
  Database database(handle);
  if (opened != SQLITE_OK) {
    return std::unexpected(std::format("cannot open {}: {}", file.string(),
                                       handle != nullptr ? sqlite3_errmsg(handle) : "no memory"));
  }
  // A reader waits for the writer's checkpoint rather than fail; a second writer is a mistake
  // that shows as `busy` after this long.
  sqlite3_busy_timeout(handle, 5000);
  const std::string_view settings =
      access == Access::read_write
          ? "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=ON;"
            "PRAGMA wal_autocheckpoint=16384;"
          : "PRAGMA query_only=ON; PRAGMA foreign_keys=ON;";
  if (auto set = database.execute(settings); !set) {
    return std::unexpected(std::format("cannot set up {}: {}", file.string(), set.error()));
  }
  return database;
}

Database::Database(Database&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}

Database& Database::operator=(Database&& other) noexcept {
  if (this != &other) {
    sqlite3_close_v2(handle_);
    handle_ = std::exchange(other.handle_, nullptr);
  }
  return *this;
}

Database::~Database() { sqlite3_close_v2(handle_); }

std::string Database::error() const { return sqlite3_errmsg(handle_); }

std::expected<void, std::string> Database::execute(std::string_view sql) {
  const std::string text(sql);
  char* message = nullptr;
  if (sqlite3_exec(handle_, text.c_str(), nullptr, nullptr, &message) != SQLITE_OK) {
    std::string what = message != nullptr ? message : error();
    sqlite3_free(message);
    mind_error(handle_);
    return std::unexpected(std::move(what));
  }
  return {};
}

std::expected<Statement, std::string> Database::prepare(std::string_view sql) {
  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v2(handle_, sql.data(), static_cast<int>(sql.size()), &statement, nullptr) !=
      SQLITE_OK) {
    return std::unexpected(std::format("{} in: {}", error(), sql));
  }
  return Statement(statement);
}

void Database::checkpoint() {
  // One that cannot be made now, or not of everything, is made next time.
  sqlite3_wal_checkpoint_v2(handle_, nullptr, SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
}

std::expected<void, std::string> Database::sync_commits(bool synced) {
  return execute(synced ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL");
}

bool Database::failed_to_write() const noexcept {
  return sqlite3_get_clientdata(handle_, kFailed) != nullptr;
}

bool Database::in_transaction() const noexcept { return sqlite3_get_autocommit(handle_) == 0; }

std::int64_t Database::changes() const noexcept { return sqlite3_changes64(handle_); }

std::expected<void, std::string> Database::apply(std::span<const std::uint8_t> patch) {
  // A row that is there already, is not there, or cannot be: the two databases were not the same.
  const auto refuse = [](void* what, int kind, sqlite3_changeset_iter* change) -> int {
    const char* table = nullptr;
    int columns = 0;
    int operation = 0;
    int indirect = 0;
    if (kind != SQLITE_CHANGESET_FOREIGN_KEY) {
      sqlite3changeset_op(change, &table, &columns, &operation, &indirect);
    }
    *static_cast<std::string*>(what) =
        std::format("a change of {} cannot be made here (conflict {}, operation {})",
                    table != nullptr ? table : "some table", kind, operation);
    return SQLITE_CHANGESET_ABORT;
  };
  std::string conflict;
  // SQLite takes the bytes as `void*` and only reads them.
  const int applied = sqlite3changeset_apply(
      handle_, static_cast<int>(patch.size()),
      const_cast<std::uint8_t*>(patch.data()),  // NOLINT(cppcoreguidelines-pro-type-const-cast)
      nullptr, refuse, &conflict);
  if (applied != SQLITE_OK) {
    mind_error(handle_);
    return std::unexpected(conflict.empty() ? error() : std::move(conflict));
  }
  return {};
}

std::expected<void, std::string> Database::write_copy(const std::filesystem::path& file) {
  auto into = prepare("VACUUM INTO ?");
  if (!into) {
    return std::unexpected(std::move(into.error()));
  }
  return into->bind(1, std::string_view(file.native())).run();
}

std::expected<Changes, std::string> Changes::since_now(Database& database) {
  sqlite3_session* handle = nullptr;
  if (sqlite3session_create(database.handle_, "main", &handle) != SQLITE_OK) {
    return std::unexpected(database.error());
  }
  Changes changes(handle);
  // Every table there is, and will be.
  if (sqlite3session_attach(handle, nullptr) != SQLITE_OK) {
    return std::unexpected(database.error());
  }
  return changes;
}

Changes::Changes(Changes&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}

Changes::~Changes() {
  if (handle_ != nullptr) {
    sqlite3session_delete(handle_);
  }
}

bool Changes::none() const noexcept { return sqlite3session_isempty(handle_) != 0; }

std::expected<std::vector<std::uint8_t>, std::string> Changes::patch() {
  int size = 0;
  void* bytes = nullptr;
  if (const int made = sqlite3session_patchset(handle_, &size, &bytes); made != SQLITE_OK) {
    return std::unexpected(std::format("the changes cannot be told: {}", sqlite3_errstr(made)));
  }
  const auto* const first = static_cast<const std::uint8_t*>(bytes);
  std::vector<std::uint8_t> patch(first, first + size);
  sqlite3_free(bytes);
  return patch;
}

Statement::Statement(Statement&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}

Statement& Statement::operator=(Statement&& other) noexcept {
  if (this != &other) {
    sqlite3_finalize(handle_);
    handle_ = std::exchange(other.handle_, nullptr);
  }
  return *this;
}

Statement::~Statement() { sqlite3_finalize(handle_); }

Statement& Statement::bind(int parameter, std::int64_t value) {
  sqlite3_bind_int64(handle_, parameter, value);
  return *this;
}

Statement& Statement::bind(int parameter, std::string_view text) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast): SQLite's own macro for "copy it"
  sqlite3_bind_text(handle_, parameter, text.data(), static_cast<int>(text.size()),
                    SQLITE_TRANSIENT);
  return *this;
}

Statement& Statement::bind_null(int parameter) {
  sqlite3_bind_null(handle_, parameter);
  return *this;
}

std::expected<bool, std::string> Statement::step() {
  const int result = sqlite3_step(handle_);
  if (result == SQLITE_ROW) {
    return true;
  }
  if (result == SQLITE_DONE) {
    return false;
  }
  std::string what = sqlite3_errmsg(sqlite3_db_handle(handle_));
  mind_error(sqlite3_db_handle(handle_));
  sqlite3_reset(handle_);
  return std::unexpected(std::move(what));
}

std::expected<void, std::string> Statement::run() {
  auto stepped = step();
  reset();
  if (!stepped) {
    return std::unexpected(std::move(stepped.error()));
  }
  return {};
}

void Statement::reset() noexcept {
  sqlite3_reset(handle_);
  sqlite3_clear_bindings(handle_);
}

std::int64_t Statement::integer(int column) const noexcept {
  return sqlite3_column_int64(handle_, column);
}

std::string Statement::text(int column) const {
  const unsigned char* const bytes = sqlite3_column_text(handle_, column);
  const int size = sqlite3_column_bytes(handle_, column);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): SQLite hands text as unsigned
  return bytes == nullptr
             ? std::string{}
             : std::string(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(size));
}

bool Statement::is_null(int column) const noexcept {
  return sqlite3_column_type(handle_, column) == SQLITE_NULL;
}

}  // namespace dse::data
