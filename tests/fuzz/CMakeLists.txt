# One libFuzzer executable per target; scripts/ci.sh fuzz runs each from its committed corpus in
# tests/fuzz/corpus/<target>/.
foreach(target http_request config_toml wire_decode)
  add_executable(fuzz_${target} ${target}_fuzz.cpp)
  target_link_libraries(fuzz_${target} PRIVATE dse_common dse_idl dse_warnings)
  target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
endforeach()
target_link_libraries(fuzz_wire_decode PRIVATE dse_dds)
