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
if(DSE_VERSION STREQUAL "")
  set(dse_said_version "${PROJECT_VERSION}+source")
else()
  set(dse_said_version "${DSE_VERSION}")
endif()
target_compile_definitions(dse_common PRIVATE DSE_VERSION="${dse_said_version}")
target_link_libraries(
  dse_common
  PUBLIC quill::quill
  PRIVATE tomlplusplus::tomlplusplus dse_warnings)

# The trading day's schedule: shared by the engine, which runs by it, and the data service, which
# tells a trade's trading day by it. On its own, so that the matching core needs no more.
add_library(dse_schedule STATIC src/schedule.cpp)
target_include_directories(dse_schedule PUBLIC include)
target_link_libraries(dse_schedule PRIVATE dse_warnings)

# What the invented world is like on a trading day (§ Simulator, "The weather"; § News, "The central
# bank"): the same for whoever works it out.
add_library(dse_world STATIC src/weather.cpp)
target_include_directories(dse_world PUBLIC include)
target_link_libraries(dse_world PRIVATE dse_warnings)

# The exchange's use of Fast DDS (§ Messaging), apart so that what needs no messaging does not link
# it.
add_library(dse_dds STATIC src/dds/node.cpp src/dds/participant.cpp)
target_link_libraries(
  dse_dds
  PUBLIC dse_common dse_idl
  PRIVATE dse_warnings)
