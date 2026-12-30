find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)
find_package(unofficial-sodium CONFIG REQUIRED)

# The migrations as a source file, written again whenever one of them changes.
set(migrations_source "${CMAKE_CURRENT_BINARY_DIR}/migrations_generated.cpp")
file(GLOB migration_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/migrations/*.sql")
add_custom_command(
  OUTPUT "${migrations_source}"
  COMMAND
    "${CMAKE_COMMAND}" "-DDIRECTORY=${CMAKE_CURRENT_SOURCE_DIR}/migrations"
    "-DOUTPUT=${migrations_source}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_migrations.cmake"
  DEPENDS ${migration_files} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_migrations.cmake"
  COMMENT "Embedding the data service's migrations"
  VERBATIM)

add_library(
  dse_data STATIC
  src/accounts.cpp
  src/credentials.cpp
  src/database.cpp
  src/firms.cpp
  src/fortunes.cpp
  src/history.cpp
  src/index.cpp
  src/leaderboard.cpp
  src/leases.cpp
  src/ledger.cpp
  src/margin.cpp
  src/migrations.cpp
  src/realism.cpp
  src/retention.cpp
  src/seed.cpp
  src/store.cpp
  "${migrations_source}")
target_include_directories(dse_data PUBLIC include)
target_link_libraries(
  dse_data
  PUBLIC dse_common dse_schedule dse_world
  PRIVATE unofficial::sqlite3::sqlite3 tomlplusplus::tomlplusplus unofficial-sodium::sodium
          dse_warnings)

# The service around the storage: reference data on DDS, the answers to requests, the process.
add_library(
  dse_data_service STATIC
  src/copies.cpp
  src/firms_told.cpp
  src/night.cpp
  src/recorder.cpp
  src/world.cpp
  src/world_told.cpp
  src/reference.cpp
  src/rpc.cpp
  src/service.cpp)
target_link_libraries(
  dse_data_service
  PUBLIC dse_data dse_dds
  PRIVATE unofficial-sodium::sodium dse_warnings)

add_executable(dse-data-service src/main.cpp)
target_link_libraries(dse-data-service PRIVATE dse_data_service dse_warnings)
