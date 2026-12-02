# What is behind every way into the gateway (spec 07): risk, rate limits, the words of a refusal.
add_library(dse_gateway STATIC src/reasons.cpp src/risk.cpp src/sessions.cpp)
target_include_directories(dse_gateway PUBLIC include)
target_link_libraries(
  dse_gateway
  PUBLIC dse_idl
  PRIVATE dse_warnings)

# The sessions on DDS: orders out, reports and the data service's answers in.
add_library(dse_gateway_io STATIC src/connection.cpp)
target_link_libraries(
  dse_gateway_io
  PUBLIC dse_gateway dse_dds
  PRIVATE dse_warnings)

add_executable(dse-fix-gateway src/main.cpp)
target_link_libraries(dse-fix-gateway PRIVATE dse_common dse_warnings)
