add_executable(lsmkv_smoke_test unit/smoke_test.cc)
target_link_libraries(lsmkv_smoke_test PRIVATE lsmkv::lsmkv lsmkv_build_options GTest::gtest_main)
set_target_properties(lsmkv_smoke_test PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED YES
  CXX_EXTENSIONS NO
)

include(GoogleTest)
gtest_discover_tests(lsmkv_smoke_test DISCOVERY_MODE PRE_TEST)
