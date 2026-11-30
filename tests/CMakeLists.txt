if(DSE_FUZZ)
  add_subdirectory(fuzz)
  return()
endif()

find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

# Unit tests: one executable per component, label `unit`.
add_executable(
  dse_unit_common
  unit/common/config_doc_test.cpp unit/common/config_test.cpp unit/common/health_test.cpp
  unit/common/http_test.cpp unit/common/metrics_test.cpp unit/common/net_test.cpp)
target_compile_definitions(dse_unit_common PRIVATE DSE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(dse_unit_common PRIVATE dse_common dse_warnings GTest::gmock
                                              GTest::gtest_main)
gtest_discover_tests(dse_unit_common PROPERTIES LABELS unit)

# Tests of the repository's own scripts, also label `unit`.
add_test(NAME scripts.check_hygiene
         COMMAND ${PROJECT_SOURCE_DIR}/tests/scripts/check-hygiene-test.sh)
add_test(NAME scripts.check_tests_location
         COMMAND ${PROJECT_SOURCE_DIR}/tests/scripts/check-tests-location-test.sh)
add_test(NAME scripts.check_links COMMAND ${PROJECT_SOURCE_DIR}/tests/scripts/check-links-test.sh)
set_tests_properties(scripts.check_hygiene scripts.check_tests_location scripts.check_links
                     PROPERTIES LABELS unit)

# Integration tests: real binaries started as processes, label `integration`.
add_executable(dse_integration integration/process.cpp integration/service_test.cpp)
target_compile_definitions(
  dse_integration
  PRIVATE DSE_MATCHING_ENGINE_BINARY="$<TARGET_FILE:dse-matching-engine>"
          DSE_DATA_SERVICE_BINARY="$<TARGET_FILE:dse-data-service>"
          DSE_FIX_GATEWAY_BINARY="$<TARGET_FILE:dse-fix-gateway>")
target_link_libraries(dse_integration PRIVATE dse_common dse_warnings GTest::gmock
                                              GTest::gtest_main)
add_dependencies(dse_integration dse-matching-engine dse-data-service dse-fix-gateway)
gtest_discover_tests(dse_integration PROPERTIES LABELS integration)
