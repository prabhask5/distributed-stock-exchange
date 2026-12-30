# What is behind every way into the gateway (§ Gateway): risk, rate limits, the words of a refusal,
# the books.
add_library(
  dse_gateway STATIC
  src/books.cpp
  src/margin_desk.cpp
  src/reasons.cpp
  src/relay.cpp
  src/risk.cpp
  src/sessions.cpp
  src/source_address.cpp)
target_include_directories(dse_gateway PUBLIC include)
target_link_libraries(
  dse_gateway
  PUBLIC dse_idl dse_common
  PRIVATE dse_warnings)

# The simulator (§ Simulator): the fair values and the bots, which know nothing of DDS or sessions:
# the gateway gives them its sessions, and a test the engine itself.
add_library(dse_gateway_sim STATIC src/sim/firms.cpp src/sim/minds.cpp src/sim/simulator.cpp
            src/sim/weather.cpp)
target_include_directories(dse_gateway_sim PUBLIC include)
target_link_libraries(dse_gateway_sim PRIVATE dse_warnings)

# The simulator in a gateway: the bots' accounts and sessions, and the books they see.
add_library(dse_gateway_bots STATIC src/sim/bots.cpp src/sim/stories.cpp)
target_include_directories(dse_gateway_bots PUBLIC include)
target_link_libraries(
  dse_gateway_bots
  PUBLIC dse_gateway dse_gateway_sim dse_idl
  PRIVATE dse_schedule dse_warnings)

# The sessions on DDS (orders out, reports and the data service's answers in), the clients' TCP
# connections, with TLS (OpenSSL) when the gateway is given a certificate, and the gateway's own
# requests to other servers (GitHub's, for sign-in).
find_package(OpenSSL REQUIRED)
add_library(dse_gateway_io STATIC src/connection.cpp src/fetch.cpp src/tcp.cpp)
target_link_libraries(
  dse_gateway_io
  PUBLIC dse_gateway dse_dds
  PRIVATE dse_warnings OpenSSL::SSL)

# FIX 4.4 at the gateway's edge (§ Gateway): QuickFIX's messages to and from the exchange's own. The
# dictionary is compiled in, so the gateway needs no file beside it.
find_package(quickfix CONFIG REQUIRED)
file(READ spec/FIX44.xml DSE_FIX_DICTIONARY)
set_property(
  DIRECTORY
  APPEND
  PROPERTY CMAKE_CONFIGURE_DEPENDS spec/FIX44.xml)
configure_file(src/fix_dictionary.cpp.in fix_dictionary.cpp @ONLY)
add_library(dse_gateway_fix STATIC src/fix_market_data.cpp src/fix_messages.cpp src/fix_server.cpp
                                   ${CMAKE_CURRENT_BINARY_DIR}/fix_dictionary.cpp)
target_link_libraries(
  dse_gateway_fix
  PUBLIC dse_gateway quickfix
  PRIVATE dse_warnings)

# The public API's messages (§ Web API): glaze structs, and nothing else of glaze's leaves them.
find_package(glaze CONFIG REQUIRED)
find_package(unofficial-sodium CONFIG REQUIRED)
add_library(
  dse_gateway_api STATIC
  src/api/firms.cpp
  src/api/floor.cpp
  src/api/history.cpp
  src/api/messages.cpp
  src/api/reference.cpp
  src/api/stream.cpp
  src/api/sweep.cpp
  src/api/web.cpp
  src/api/world.cpp
  src/api/schema/schema.cpp)
target_include_directories(dse_gateway_api PUBLIC include)
target_link_libraries(
  dse_gateway_api
  PUBLIC glaze::glaze dse_gateway dse_gateway_bots dse_gateway_io dse_common dse_schedule
  PRIVATE dse_warnings unofficial-sodium::sodium)

# The public HTTP listener (§ Web API): uWebSockets, which stays inside this library.
find_package(unofficial-uwebsockets CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
add_library(dse_gateway_http STATIC src/http/http.cpp)
target_include_directories(dse_gateway_http PUBLIC include)
target_link_libraries(
  dse_gateway_http
  PUBLIC dse_common
  PRIVATE dse_warnings unofficial::uwebsockets::uwebsockets unofficial::usockets::usockets
          ZLIB::ZLIB)

if(NOT DSE_FUZZ)
  add_executable(dse-fix-gateway src/main.cpp src/process.cpp)
  target_link_libraries(
    dse-fix-gateway
    PRIVATE dse_common
            dse_gateway_api
            dse_gateway_bots
            dse_gateway_fix
            dse_gateway_http
            dse_gateway_io
            dse_schedule
            dse_warnings)
endif()
