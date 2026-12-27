# The matching core (§ Matching engine): books and the rules of § Market rules, free of messaging
# and of the clock.
add_library(
  dse_engine STATIC
  src/bands.cpp
  src/bitmap.cpp
  src/crc32c.cpp
  src/idle.cpp
  src/journal.cpp
  src/outputs.cpp
  src/snapshot.cpp
  src/view.cpp)
target_include_directories(dse_engine PUBLIC include)
target_link_libraries(
  dse_engine
  PUBLIC dse_schedule
  PRIVATE dse_warnings)
# The engine's ends on DDS: its inputs from the wire types, its outputs to them and out.
add_library(dse_engine_io STATIC src/publisher.cpp src/wire.cpp)
target_link_libraries(
  dse_engine_io
  PUBLIC dse_engine dse_dds
  PRIVATE dse_warnings)

# § Matching engine: in a debug build a market checks its invariants after every input.
target_compile_definitions(dse_engine PUBLIC $<$<CONFIG:Debug>:DSE_CHECK_INVARIANTS>)

# The engine as a process: the parts on their threads, between DDS at both ends.
add_library(dse_engine_process STATIC src/process.cpp)
target_link_libraries(
  dse_engine_process
  PUBLIC dse_engine_io dse_common
  PRIVATE dse_warnings)

add_executable(dse-matching-engine src/main.cpp)
target_link_libraries(dse-matching-engine PRIVATE dse_engine_process dse_warnings)
