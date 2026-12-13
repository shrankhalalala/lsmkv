find_package(Threads REQUIRED)

add_executable(lsmkv_unit_tests
  unit/arena_test.cc
  unit/coding_test.cc
  unit/crc32c_test.cc
  unit/internal_key_test.cc
  unit/memtable_test.cc
  unit/skiplist_test.cc
  unit/slice_test.cc
  unit/smoke_test.cc
  unit/status_test.cc
)
target_include_directories(lsmkv_unit_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(lsmkv_unit_tests PRIVATE lsmkv::lsmkv lsmkv_build_options GTest::gtest_main Threads::Threads)
set_target_properties(lsmkv_unit_tests PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED YES
  CXX_EXTENSIONS NO
)

include(GoogleTest)
gtest_discover_tests(lsmkv_unit_tests DISCOVERY_MODE PRE_TEST)
