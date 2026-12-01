#include "dse/data/migrations.hpp"

#include <format>

namespace dse::data {

namespace {

constexpr std::string_view kVersionTable =
    "CREATE TABLE IF NOT EXISTS schema_version ("
    " version INTEGER PRIMARY KEY,"
    " name TEXT NOT NULL,"
    " runs_with INTEGER NOT NULL,"
    " applied_at INTEGER NOT NULL)";

}  // namespace

std::expected<int, std::string> schema_version(Database& database) {
  auto exists = database.prepare(
      "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'schema_version'");
  if (!exists) {
    return std::unexpected(std::move(exists.error()));
  }
  auto found = exists->step();
  if (!found) {
    return std::unexpected(std::move(found.error()));
  }
  if (!*found) {
    return 0;
  }
  auto last = database.prepare("SELECT COALESCE(MAX(version), 0) FROM schema_version");
  if (!last) {
    return std::unexpected(std::move(last.error()));
  }
  if (auto row = last->step(); !row) {
    return std::unexpected(std::move(row.error()));
  }
  return static_cast<int>(last->integer(0));
}

std::expected<int, std::string> migrate(Database& database, std::span<const Migration> migrations,
                                        std::int64_t now) {
  const auto current = schema_version(database);
  if (!current) {
    return std::unexpected(current.error());
  }
  const int known = migrations.empty() ? 0 : migrations.back().version;
  if (*current > known) {
    // A newer service made this database. This binary may run on it only if
    // nothing that was added since needs a newer binary.
    auto needs = database.prepare("SELECT MAX(runs_with) FROM schema_version WHERE version > ?");
    if (!needs) {
      return std::unexpected(std::move(needs.error()));
    }
    needs->bind(1, std::int64_t{known});
    if (auto row = needs->step(); !row) {
      return std::unexpected(std::move(row.error()));
    }
    if (needs->integer(0) > known) {
      return std::unexpected(
          std::format("the database is at schema {} and needs a service that knows schema {}; "
                      "this one knows {}",
                      *current, needs->integer(0), known));
    }
    return 0;
  }

  int applied = 0;
  const auto done = database.transaction([&]() -> std::expected<void, std::string> {
    if (auto made = database.execute(kVersionTable); !made) {
      return made;
    }
    auto record = database.prepare(
        "INSERT INTO schema_version (version, name, runs_with, applied_at) VALUES (?, ?, ?, ?)");
    if (!record) {
      return std::unexpected(std::move(record.error()));
    }
    for (const Migration& migration : migrations) {
      if (migration.version <= *current) {
        continue;
      }
      if (migration.version != *current + applied + 1) {
        return std::unexpected(std::format("migration {} ({}) does not follow schema {}",
                                           migration.version, migration.name, *current + applied));
      }
      if (auto run = database.execute(migration.sql); !run) {
        return std::unexpected(
            std::format("migration {} ({}): {}", migration.version, migration.name, run.error()));
      }
      record->bind(1, std::int64_t{migration.version})
          .bind(2, migration.name)
          .bind(3, std::int64_t{migration.runs_with})
          .bind(4, now);
      if (auto recorded = record->run(); !recorded) {
        return recorded;
      }
      ++applied;
    }
    return {};
  });
  if (!done) {
    return std::unexpected(done.error());
  }
  return applied;
}

}  // namespace dse::data
