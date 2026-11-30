# The matching core (spec 04): books and the rules of spec 05, free of messaging and of the clock.
add_library(dse_engine STATIC src/bitmap.cpp src/crc32c.cpp src/idle.cpp src/journal.cpp
                              src/snapshot.cpp)
target_include_directories(dse_engine PUBLIC include)
target_link_libraries(dse_engine PRIVATE dse_warnings)
# Spec 04: in a debug build a market checks its invariants after every input.
target_compile_definitions(dse_engine PUBLIC $<$<CONFIG:Debug>:DSE_CHECK_INVARIANTS>)

add_executable(dse-matching-engine src/main.cpp)
target_link_libraries(dse-matching-engine PRIVATE dse_common dse_engine dse_warnings)
