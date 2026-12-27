# One libFuzzer executable per target; `standards run fuzz` runs each from its committed corpus in
# tests/fuzz/corpus/<target>/.
foreach(target http_request config_toml wire_decode)
  add_executable(fuzz_${target} ${target}_fuzz.cpp)
  target_link_libraries(fuzz_${target} PRIVATE dse_common dse_idl dse_warnings)
  target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
endforeach()
target_link_libraries(fuzz_wire_decode PRIVATE dse_dds)

# The FIX edge is built with the services; QuickFIX itself is not instrumented, so the fuzzer is
# guided by our reading of the messages and by the corpus.
add_executable(fuzz_fix_decode fix_decode_fuzz.cpp)
target_link_libraries(fuzz_fix_decode PRIVATE dse_gateway_fix dse_warnings)
target_link_options(fuzz_fix_decode PRIVATE -fsanitize=fuzzer)

# The web API's reading of what a client sends (§ Web API): its WebSocket messages, a session's whole
# conversation through the real sessions, and an HTTP request's members.
foreach(target api_message api_stream api_web)
  add_executable(fuzz_${target} ${target}_fuzz.cpp)
  target_link_libraries(fuzz_${target} PRIVATE dse_gateway_api dse_gateway_fix dse_warnings)
  target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
endforeach()
