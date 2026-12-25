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

std::expected<void, std::string> Database::sync_commits(bool synced) {
  return execute(synced ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL");
}

bool Database::failed_to_write() const noexcept {
  return sqlite3_get_clientdata(handle_, kFailed) != nullptr;
}

bool Database::in_transaction() const noexcept { return sqlite3_get_autocommit(handle_) == 0; }

std::int64_t Database::changes() const noexcept { return sqlite3_changes64(handle_); }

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
