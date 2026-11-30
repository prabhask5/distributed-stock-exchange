# One libFuzzer executable per target; scripts/ci.sh fuzz runs each from its committed corpus in
# tests/fuzz/corpus/<target>/.
foreach(target http_request config_toml)
  add_executable(fuzz_${target} ${target}_fuzz.cpp)
  target_link_libraries(fuzz_${target} PRIVATE dse_common dse_warnings)
  target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
endforeach()
