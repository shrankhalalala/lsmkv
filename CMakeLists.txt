cmake_minimum_required(VERSION 3.25)
project(lsmkv LANGUAGES CXX)

include(CTest)
include(FetchContent)
find_package(Threads REQUIRED)

option(LSMKV_ENABLE_CRASH_TESTS "Build and register opt-in process-crash tests" OFF)
option(LSMKV_BUILD_BENCHMARKS "Build Google Benchmark support" OFF)
option(LSMKV_ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(LSMKV_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(LSMKV_ENABLE_TSAN "Enable ThreadSanitizer" OFF)

if(LSMKV_ENABLE_TSAN AND LSMKV_ENABLE_ASAN)
  message(FATAL_ERROR "AddressSanitizer and ThreadSanitizer require separate builds.")
endif()

if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(lsmkv STATIC
  src/db/db_impl.cc
  src/db/internal_key.cc
  src/db/m2_db.cc
  src/db/m2_wal.cc
  src/db/write_batch.cc
  src/memtable/memtable.cc
  src/metadata/format.cc
  src/metadata/publisher.cc
  src/metadata/version.cc
  src/table/block.cc
  src/table/block_builder.cc
  src/table/block_format.cc
  src/table/table.cc
  src/table/table_builder.cc
  src/table/table_format.cc
  src/util/arena.cc
  src/util/coding.cc
  src/util/crc32c.cc
  src/util/env_mem.cc
  src/util/env_posix.cc
  src/util/status.cc
  src/wal/log_reader.cc
  src/wal/log_recovery.cc
  src/wal/log_writer.cc
)
set_target_properties(lsmkv PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED YES
  CXX_EXTENSIONS NO
)
add_library(lsmkv::lsmkv ALIAS lsmkv)
target_compile_features(lsmkv PUBLIC cxx_std_17)
target_include_directories(lsmkv
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

# Link privately from project-owned compiled targets to keep these flags local.
add_library(lsmkv_build_options INTERFACE)
target_compile_options(lsmkv_build_options INTERFACE
  "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Wshadow;-Wconversion>"
)

set(lsmkv_sanitizers)
if(LSMKV_ENABLE_ASAN)
  list(APPEND lsmkv_sanitizers address)
endif()
if(LSMKV_ENABLE_UBSAN)
  list(APPEND lsmkv_sanitizers undefined)
  target_compile_options(lsmkv_build_options INTERFACE -fno-sanitize-recover=undefined)
endif()
if(LSMKV_ENABLE_TSAN)
  list(APPEND lsmkv_sanitizers thread)
endif()

if(lsmkv_sanitizers)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(AppleClang|Clang|GNU)$")
    message(FATAL_ERROR "The requested sanitizers require Apple Clang, Clang or GCC.")
  endif()

  list(JOIN lsmkv_sanitizers "," lsmkv_sanitizer_list)
  set(lsmkv_sanitize_flag "-fsanitize=${lsmkv_sanitizer_list}")
  target_compile_options(lsmkv_build_options INTERFACE
    "${lsmkv_sanitize_flag}" -fno-omit-frame-pointer
  )
  target_link_options(lsmkv_build_options INTERFACE "${lsmkv_sanitize_flag}")
endif()

target_link_libraries(lsmkv PRIVATE lsmkv_build_options Threads::Threads)

add_executable(sst_dump tools/sst_dump.cc)
target_include_directories(sst_dump PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(sst_dump PRIVATE lsmkv::lsmkv lsmkv_build_options)
set_target_properties(sst_dump PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED YES
  CXX_EXTENSIONS NO
)

if(BUILD_TESTING)
  set(BUILD_GMOCK OFF)
  set(INSTALL_GTEST OFF)
  FetchContent_Declare(googletest
    URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.17.0
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    SYSTEM
  )
  FetchContent_MakeAvailable(googletest)
  add_subdirectory(tests)
endif()

if(LSMKV_BUILD_BENCHMARKS)
  set(BENCHMARK_ENABLE_TESTING OFF)
  set(BENCHMARK_ENABLE_INSTALL OFF)
  set(BENCHMARK_ENABLE_WERROR OFF)
  FetchContent_Declare(googlebenchmark
    URL https://codeload.github.com/google/benchmark/tar.gz/refs/tags/v1.9.4
    URL_HASH SHA256=b334658edd35efcf06a99d9be21e4e93e092bd5f95074c1673d5c8705d95c104
    SYSTEM
  )
  FetchContent_MakeAvailable(googlebenchmark)
endif()
