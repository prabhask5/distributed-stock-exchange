# Writes ${OUTPUT}: the migration files of ${DIRECTORY} as a C++ array, in the order of their
# numbers. Run at build time whenever a migration changes.
file(GLOB files "${DIRECTORY}/*.sql")
list(SORT files)
set(entries "")
set(expected 1)
foreach(file IN LISTS files)
  get_filename_component(stem "${file}" NAME_WE)
  if(NOT stem MATCHES "^([0-9][0-9][0-9][0-9])_([a-z0-9_]+)$")
    message(FATAL_ERROR "${file}: a migration is named NNNN_name.sql")
  endif()
  math(EXPR version "${CMAKE_MATCH_1}" OUTPUT_FORMAT DECIMAL)
  set(name "${CMAKE_MATCH_2}")
  if(NOT version EQUAL expected)
    message(
      FATAL_ERROR "${file}: migrations are numbered from 1 without gaps (expected ${expected})")
  endif()
  math(EXPR expected "${expected} + 1")
  file(READ "${file}" sql)
  math(EXPR runs_with "${version} - 1")
  if(sql MATCHES "(^|\n)-- runs-with: ([0-9]+)")
    set(runs_with "${CMAKE_MATCH_2}")
  endif()
  if(sql MATCHES "\\)dse_sql\"")
    message(FATAL_ERROR "${file}: contains the delimiter the generated file uses")
  endif()
  string(
    APPEND
    entries
    "    {.version = ${version}, .name = \"${name}\", .runs_with = ${runs_with}, .sql = R\"dse_sql(${sql})dse_sql\"},\n"
  )
endforeach()
file(
  WRITE "${OUTPUT}.new"
  "// Generated from data-service/migrations by embed_migrations.cmake.\n"
  "#include <array>\n\n#include \"dse/data/migrations.hpp\"\n\n"
  "namespace dse::data {\n\nnamespace {\n\n"
  "constexpr auto kMigrations = std::to_array<Migration>({\n${entries}});\n\n"
  "}  // namespace\n\n"
  "std::span<const Migration> built_in_migrations() noexcept { return kMigrations; }\n\n"
  "}  // namespace dse::data\n")
file(COPY_FILE "${OUTPUT}.new" "${OUTPUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUTPUT}.new")
