if(DSE_FUZZ)
  add_subdirectory(fuzz)
  return()
endif()

find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

# Unit tests: one executable per component, label `unit`.
add_executable(
  dse_unit_common
  unit/common/config_doc_test.cpp
  unit/common/config_test.cpp
  unit/common/cost_test.cpp
  unit/common/health_test.cpp
  unit/common/http_test.cpp
  unit/common/metrics_test.cpp
  unit/common/net_test.cpp
  unit/common/weather_test.cpp)
target_compile_definitions(dse_unit_common PRIVATE DSE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(dse_unit_common PRIVATE dse_common dse_world dse_warnings GTest::gmock
                                              GTest::gtest_main)
gtest_discover_tests(dse_unit_common PROPERTIES LABELS unit)

add_executable(dse_unit_idl unit/idl/roundtrip_test.cpp)
target_compile_definitions(dse_unit_idl PRIVATE DSE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(dse_unit_idl PRIVATE dse_idl dse_dds dse_warnings GTest::gtest
                                           GTest::gtest_main)
gtest_discover_tests(dse_unit_idl PROPERTIES LABELS unit)

add_executable(dse_unit_dds unit/dds/follower_test.cpp unit/dds/sequence_test.cpp
                            unit/dds/topics_test.cpp unit/dds/wire_test.cpp)
target_link_libraries(dse_unit_dds PRIVATE dse_dds dse_warnings GTest::gmock GTest::gtest_main)
gtest_discover_tests(dse_unit_dds PROPERTIES LABELS unit)

# Integration tests: real binaries started as processes, label `integration`. A private DDS domain
# on loopback (real Fast DDS) for the tests that need one.
add_library(dse_test_dds STATIC fakes/dds_loopback.cpp)
target_include_directories(dse_test_dds PUBLIC fakes)
target_link_libraries(
  dse_test_dds
  PUBLIC dse_dds
  PRIVATE dse_warnings)

add_executable(
  dse_integration
  integration/data_service_test.cpp
  integration/dds_test.cpp
  integration/engine_process_test.cpp
  integration/gateway_stream_test.cpp
  integration/gateway_test.cpp
  integration/process.cpp
  integration/publisher_test.cpp
  integration/recorder_test.cpp
  integration/rpc_property_test.cpp
  integration/service_test.cpp
  integration/sim_week_test.cpp
  recovery/data_service_kill_test.cpp
  recovery/dds_kill_test.cpp
  recovery/journal_kill_test.cpp)

# What the data service's recovery test records: an engine's publisher fed by a loop.
add_executable(dse-exec-feeder probe/exec_feeder.cpp)
target_link_libraries(dse-exec-feeder PRIVATE dse_engine_io dse_warnings)

# What the recovery test kills: a process that journals as fast as it can.
add_executable(dse-journal-writer probe/journal_writer.cpp)
target_include_directories(dse-journal-writer PRIVATE recovery)
target_link_libraries(dse-journal-writer PRIVATE dse_engine dse_warnings)
target_compile_definitions(
  dse_integration
  PRIVATE DSE_MATCHING_ENGINE_BINARY="$<TARGET_FILE:dse-matching-engine>"
          DSE_DATA_SERVICE_BINARY="$<TARGET_FILE:dse-data-service>"
          DSE_FIX_GATEWAY_BINARY="$<TARGET_FILE:dse-fix-gateway>"
          DSE_JOURNAL_WRITER_BINARY="$<TARGET_FILE:dse-journal-writer>"
          DSE_EXEC_FEEDER_BINARY="$<TARGET_FILE:dse-exec-feeder>"
          DSE_DDS_PROBE_BINARY="$<TARGET_FILE:dse-dds-probe>"
          DSE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_include_directories(dse_integration PRIVATE integration data)
if(DSE_SANITIZER)
  # Slower load where every process is several times slower.
  target_compile_definitions(dse_integration PRIVATE DSE_SANITIZED)
endif()
target_link_libraries(
  dse_integration
  PRIVATE dse_common
          dse_data_service
          dse_engine_process
          dse_gateway_sim
          dse_gateway_fix
          dse_gateway_io
          dse_test_dds
          dse_warnings
          GTest::gmock
          GTest::gtest_main)
add_dependencies(
  dse_integration
  dse-matching-engine
  dse-data-service
  dse-fix-gateway
  dse-journal-writer
  dse-exec-feeder
  dse-dds-probe)
gtest_discover_tests(
  dse_integration
  PROPERTIES LABELS integration
  TIMEOUT 600)

# Property tests, label `unit`: random cases against the real thing.
find_package(rapidcheck CONFIG REQUIRED)
add_executable(dse_property property/order_stream_test.cpp)
target_link_libraries(dse_property PRIVATE dse_test_dds dse_warnings rapidcheck GTest::gtest
                                           GTest::gtest_main)
# RapidCheck's headers use std::aligned_storage, which C++23 deprecates.
target_compile_options(dse_property PRIVATE -Wno-deprecated-declarations)
gtest_discover_tests(
  dse_property
  PROPERTIES LABELS unit
  TIMEOUT 300)

# The stand-in for the services on DDS that tests/deploy and tests/compat run as processes.
add_executable(dse-dds-probe probe/dds_probe.cpp)
target_link_libraries(dse-dds-probe PRIVATE dse_dds dse_warnings)

# What a FIX test client needs before it can log on: an account and a credential (tests/fix).
add_executable(dse-test-desk probe/test_desk.cpp)
target_link_libraries(dse-test-desk PRIVATE dse_dds dse_warnings)

# The matching engine against its rule tables and its reference model (§ Matching engine and §
# Market rules), label `unit`: tests/engine/rules/*.toml, random streams, and the engine's own data
# structures.
find_package(tomlplusplus CONFIG REQUIRED)
add_library(dse_test_engine STATIC engine/model/model.cpp engine/support/outputs.cpp)
target_include_directories(dse_test_engine PUBLIC engine/model engine/support)
target_link_libraries(
  dse_test_engine
  PUBLIC dse_engine
  PRIVATE dse_warnings)

add_executable(
  dse_engine_tests
  engine/differential_test.cpp
  engine/journal_test.cpp
  engine/market_test.cpp
  engine/replay/replay_test.cpp
  engine/rules_test.cpp
  engine/sequencer_test.cpp
  unit/engine/bands_test.cpp
  unit/engine/bitmap_test.cpp
  unit/engine/book_test.cpp
  unit/engine/outbox_test.cpp
  unit/engine/plumbing_test.cpp
  unit/engine/schedule_test.cpp
  unit/engine/view_test.cpp)
target_compile_definitions(dse_engine_tests PRIVATE DSE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if(DSE_SANITIZER)
  # Fewer random streams where each input costs ten times as much.
  target_compile_definitions(dse_engine_tests PRIVATE DSE_SANITIZED)
endif()
target_link_libraries(
  dse_engine_tests PRIVATE dse_test_engine dse_engine_io dse_warnings tomlplusplus::tomlplusplus
                           GTest::gmock GTest::gtest_main)
gtest_discover_tests(
  dse_engine_tests
  PROPERTIES LABELS unit
  TIMEOUT 600)

# The data service's storage (§ Data service), label `unit`: SQLite, migrations, the seed, the
# store.
add_executable(
  dse_data_tests
  data/accounts_test.cpp
  data/candles_test.cpp
  data/copies_test.cpp
  data/credentials_test.cpp
  data/database_test.cpp
  data/history_test.cpp
  data/firms_test.cpp
  data/fortunes_test.cpp
  data/leaderboard_test.cpp
  data/leases_test.cpp
  data/margin_test.cpp
  data/ledger_test.cpp
  data/migrations_test.cpp
  data/retention_test.cpp
  data/seed_test.cpp
  data/store_copy_test.cpp
  data/store_test.cpp
  data/night_test.cpp
  data/world_test.cpp)
target_compile_definitions(dse_data_tests PRIVATE DSE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(dse_data_tests PRIVATE dse_data_service dse_warnings GTest::gmock
                                             GTest::gtest_main)
gtest_discover_tests(
  dse_data_tests
  PROPERTIES LABELS unit
  TIMEOUT 300)

# The gateway's core (§ Gateway), label `unit`: risk, rate limits, the words of a refusal, FIX
# messages to and from the exchange's own, FIX sessions, TCP connections, the books.
find_package(OpenSSL REQUIRED)
add_executable(
  dse_gateway_tests
  gateway/ack_times_test.cpp
  gateway/api_firms_test.cpp
  gateway/api_messages_test.cpp
  gateway/api_reference_test.cpp
  gateway/api_stream_test.cpp
  gateway/api_sweep_test.cpp
  gateway/api_web_test.cpp
  gateway/api_world_test.cpp
  gateway/books_test.cpp
  gateway/bots_test.cpp
  gateway/fetch_test.cpp
  gateway/fix_market_data_test.cpp
  gateway/fix_messages_test.cpp
  gateway/fix_server_test.cpp
  gateway/http_test.cpp
  gateway/margin_desk_test.cpp
  gateway/rate_limit_test.cpp
  gateway/source_address_test.cpp
  gateway/crowd_test.cpp
  gateway/sim_test.cpp
  gateway/relay_test.cpp
  gateway/risk_test.cpp
  gateway/sessions_test.cpp
  gateway/takeover_test.cpp
  gateway/tcp_test.cpp)
target_link_libraries(
  dse_gateway_tests
  PRIVATE dse_gateway_api
          dse_gateway_bots
          dse_gateway_sim
          dse_gateway
          dse_gateway_fix
          dse_gateway_io
          dse_gateway_http
          dse_warnings
          GTest::gmock
          GTest::gtest_main
          OpenSSL::SSL)
target_compile_definitions(dse_gateway_tests PRIVATE DSE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(
  dse_gateway_tests
  PROPERTIES LABELS unit
  TIMEOUT 300)

# Benchmarks (§ Performance): tests/bench/run.sh runs them on the release build against
# budgets.toml. Not in a sanitizer build: the engine benchmark replaces operator new to count
# allocations, which is the sanitizers' to replace, and nothing is measured there anyway.
if(NOT DSE_SANITIZER)
  find_package(benchmark CONFIG REQUIRED)
  find_package(hdr_histogram CONFIG REQUIRED)
  add_executable(dse-bench-engine bench/engine_bench.cpp)
  target_link_libraries(dse-bench-engine PRIVATE dse_engine dse_warnings
                                                 hdr_histogram::hdr_histogram_static)
  add_executable(dse-bench-record bench/record_bench.cpp)
  target_link_libraries(dse-bench-record PRIVATE dse_data dse_warnings)
  # How much a day of the simulator is like a real one (§ Realism).
  add_executable(dse-realism bench/realism.cpp)
  target_include_directories(dse-realism PRIVATE integration)
  target_link_libraries(dse-realism PRIVATE dse_data dse_engine dse_gateway_bots dse_gateway_sim
                                            dse_warnings GTest::gtest)
  # Orders at a fixed rate through a running exchange (§ Performance): tests/bench/e2e_latency.sh.
  add_executable(dse-loadgen bench/loadgen.cpp)
  target_link_libraries(dse-loadgen PRIVATE dse_gateway_fix dse_gateway_io dse_warnings
                                            hdr_histogram::hdr_histogram_static)
  # Many WebSocket clients of one gateway (§ Performance): tests/bench/ws_fanout.sh.
  add_executable(dse-ws-fanout bench/ws_fanout.cpp)
  target_link_libraries(dse-ws-fanout PRIVATE dse_warnings)
  # What the wire encoding costs (§ Messaging, the choice of @appendable): informative.
  add_executable(dse-bench-wire bench/wire_bench.cpp)
  target_link_libraries(dse-bench-wire PRIVATE dse_idl dse_warnings benchmark::benchmark)
  add_executable(dse-bench-bitmap bench/bitmap_bench.cpp)
  target_link_libraries(dse-bench-bitmap PRIVATE dse_engine dse_warnings benchmark::benchmark)
endif()
