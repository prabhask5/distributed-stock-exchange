#pragma once

#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "dse/data/database.hpp"

/// Schema migrations (§ Data service): `data-service/migrations/NNNN_name.sql`,
/// built into the binary, applied in order at start.
namespace dse::data {

struct Migration {
  /// The file's number: migrations are numbered from 1 without gaps.
  int version = 0;
  std::string_view name;
  /// The oldest schema whose binary still works on a database that has this
  /// migration: the file's `-- runs-with: N` line, or the version before it.
  int runs_with = 0;
  std::string_view sql;
};

/// The migrations this binary was built with, in order.
[[nodiscard]] std::span<const Migration> built_in_migrations() noexcept;

/// The schema version of the database: the number of its last migration, 0
/// for a database without any.
[[nodiscard]] std::expected<int, std::string> schema_version(Database& database);

/// Brings the database to the last of `migrations`: those it does not have
/// are applied in order, all in one transaction, and recorded in
/// `schema_version` with the time `now` (Unix seconds). Returns how many
/// were applied.
///
/// A database that is ahead of `migrations` (the service was rolled back) is
/// left as it is if every migration it has beyond them says it runs with
/// this binary's schema; otherwise that is an error and nothing is changed.
[[nodiscard]] std::expected<int, std::string> migrate(Database& database,
                                                      std::span<const Migration> migrations,
                                                      std::int64_t now);

}  // namespace dse::data
