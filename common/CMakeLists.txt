find_package(quill CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)

add_library(
  dse_common STATIC
  src/config.cpp
  src/health.cpp
  src/http.cpp
  src/log.cpp
  src/metrics.cpp
  src/net.cpp
  src/service.cpp)
target_include_directories(dse_common PUBLIC include)
target_compile_definitions(dse_common PRIVATE DSE_VERSION="${PROJECT_VERSION}")
target_link_libraries(
  dse_common
  PUBLIC quill::quill
  PRIVATE tomlplusplus::tomlplusplus dse_warnings)
