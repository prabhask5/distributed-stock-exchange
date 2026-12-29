cmake_minimum_required(VERSION 3.28)

# Inside the toolchain image (deploy/toolchain.Dockerfile) the dependencies of vcpkg.json are
# already installed; anywhere else vcpkg installs them from the manifest at configure time.
if(DEFINED ENV{DSE_VCPKG_INSTALLED_DIR})
  cmake_host_system_information(RESULT dse_host_arch QUERY OS_PLATFORM)
  if(dse_host_arch STREQUAL "x86_64")
    set(dse_triplet x64-linux-release)
  else()
    set(dse_triplet arm64-linux-release)
  endif()
  set(VCPKG_INSTALLED_DIR
      "$ENV{DSE_VCPKG_INSTALLED_DIR}"
      CACHE PATH "")
  set(VCPKG_MANIFEST_INSTALL
      OFF
      CACHE BOOL "")
  set(VCPKG_TARGET_TRIPLET
      "${dse_triplet}"
      CACHE STRING "")
  set(VCPKG_HOST_TRIPLET
      "${dse_triplet}"
      CACHE STRING "")
endif()

project(
  distributed-stock-exchange
  VERSION 1.0.0
  LANGUAGES CXX)

# What the programs say they are. The build of a release's images is told (VERSION in each
# Dockerfile); any other is built from source, after the version above.
set(DSE_VERSION
    ""
    CACHE STRING "The release this is a build of; empty for a build from source")

set(DSE_SANITIZER
    ""
    CACHE STRING "Sanitizers to build with, as for -fsanitize= (asan and tsan presets)")
option(DSE_FUZZ "Build the fuzz targets with libFuzzer instead of the services and tests" OFF)
# Profile-guided optimization (§ Performance): `generate` builds code that counts what it runs; the
# path of merged counts (`scripts/pgo.sh` makes them) builds code laid out by them.
set(DSE_PGO
    ""
    CACHE STRING "Profile-guided optimization: empty for none, 'generate', or a .profdata to use")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR "Build with clang (the toolchain image has the pinned version)")
endif()

add_compile_options(-fno-omit-frame-pointer)
add_link_options(-fuse-ld=lld)
if(DSE_FUZZ)
  add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=fuzzer-no-link,address,undefined)
elseif(DSE_SANITIZER)
  add_compile_options(-fsanitize=${DSE_SANITIZER} -fno-sanitize-recover=all)
  add_link_options(-fsanitize=${DSE_SANITIZER})
endif()
if(DSE_PGO STREQUAL "generate")
  add_compile_options(-fprofile-instr-generate)
  add_link_options(-fprofile-instr-generate)
elseif(DSE_PGO)
  # Code the profile does not cover, or covers as it was before a change, is built as without one:
  # that is not an error.
  add_compile_options(-fprofile-instr-use=${DSE_PGO} -Wno-profile-instr-unprofiled
                      -Wno-profile-instr-out-of-date -Wno-profile-instr-missing)
endif()

# The project warning set; every target of this repository links it.
add_library(dse_warnings INTERFACE)
target_compile_options(
  dse_warnings
  INTERFACE -Wall
            -Wextra
            -Werror
            -Wpedantic
            -Wshadow
            -Wconversion
            -Wsign-conversion
            -Wold-style-cast
            -Wnon-virtual-dtor
            -Woverloaded-virtual
            -Wnull-dereference
            -Wdouble-promotion
            -Wformat=2
            -Wimplicit-fallthrough
            -Wcast-align
            -Wmissing-prototypes
            -Wzero-as-null-pointer-constant
            -Wundef
            -Wextra-semi
            -Wunreachable-code
            -Wthread-safety
            -Wno-missing-designated-field-initializers)

add_subdirectory(idl)
add_subdirectory(common)
if(NOT DSE_FUZZ)
  add_subdirectory(matching-engine)
  add_subdirectory(data-service)
  add_subdirectory(deploy/all-in-one)
endif()
# In a fuzz build only the gateway's libraries: what reads a client's bytes is fuzzed.
add_subdirectory(fix-gateway)

enable_testing()
add_subdirectory(tests)
