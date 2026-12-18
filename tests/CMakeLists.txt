add_executable(lsmkv_unit_tests
  integration/db_test.cc
  integration/m2_db_test.cc
  integration/sst_dump_test.cc
  unit/arena_test.cc
  unit/block_test.cc
  unit/coding_test.cc
  unit/crc32c_test.cc
  unit/env_test.cc
  unit/internal_key_test.cc
  unit/log_reader_test.cc
  unit/log_recovery_test.cc
  unit/log_writer_test.cc
  unit/memtable_test.cc
  unit/metadata_test.cc
  unit/skiplist_test.cc
  unit/slice_test.cc
  unit/smoke_test.cc
  unit/status_test.cc
  unit/table_test.cc
  unit/temp_directory_test.cc
  unit/write_batch_test.cc
)
target_include_directories(lsmkv_unit_tests PRIVATE "${PROJECT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(lsmkv_unit_tests PRIVATE lsmkv::lsmkv lsmkv_build_options GTest::gtest_main Threads::Threads)
set_target_properties(lsmkv_unit_tests PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED YES
  CXX_EXTENSIONS NO
)

add_executable(lsmkv_lock_probe unit/lock_probe.cc)
target_link_libraries(lsmkv_lock_probe PRIVATE lsmkv::lsmkv lsmkv_build_options)
target_include_directories(lsmkv_lock_probe PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(lsmkv_lock_probe PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
add_dependencies(lsmkv_unit_tests lsmkv_lock_probe sst_dump)
target_compile_definitions(lsmkv_unit_tests PRIVATE
  LSMKV_LOCK_PROBE="$<TARGET_FILE:lsmkv_lock_probe>"
  LSMKV_SST_DUMP="$<TARGET_FILE:sst_dump>"
)

include(GoogleTest)
gtest_discover_tests(lsmkv_unit_tests DISCOVERY_MODE PRE_TEST
  TEST_FILTER "-DB*:SstDumpTest.*:M2LifecycleTest.*" PROPERTIES LABELS unit)
gtest_discover_tests(lsmkv_unit_tests DISCOVERY_MODE PRE_TEST
  TEST_FILTER "DB*" PROPERTIES LABELS integration)
gtest_discover_tests(lsmkv_unit_tests DISCOVERY_MODE PRE_TEST
  TEST_FILTER "SstDumpTest.*" PROPERTIES LABELS unit TIMEOUT 30)

gtest_discover_tests(lsmkv_unit_tests DISCOVERY_MODE PRE_TEST
  TEST_FILTER "M2LifecycleTest.*" PROPERTIES LABELS m2-lifecycle TIMEOUT 45)

add_executable(lsmkv_m2_differential fuzz/m2_differential_test.cc)
target_include_directories(lsmkv_m2_differential PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(lsmkv_m2_differential PRIVATE lsmkv::lsmkv lsmkv_build_options)
set_target_properties(lsmkv_m2_differential PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)

add_executable(lsmkv_differential fuzz/db_differential_test.cc)
target_include_directories(lsmkv_differential PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(lsmkv_differential PRIVATE lsmkv::lsmkv lsmkv_build_options)
set_target_properties(lsmkv_differential PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)

if(LSMKV_ENABLE_CRASH_TESTS)
  add_executable(lsmkv_crash_worker crash/crash_worker.cc)
  add_executable(lsmkv_crash_tests crash/crash_recovery_test.cc)
  foreach(target IN ITEMS lsmkv_crash_worker lsmkv_crash_tests)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(${target} PRIVATE lsmkv::lsmkv lsmkv_build_options)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
  endforeach()
  target_link_libraries(lsmkv_crash_tests PRIVATE GTest::gtest_main Threads::Threads)
  add_dependencies(lsmkv_crash_tests lsmkv_crash_worker)
  target_compile_definitions(lsmkv_crash_tests PRIVATE LSMKV_CRASH_WORKER="$<TARGET_FILE:lsmkv_crash_worker>")
  gtest_discover_tests(lsmkv_crash_tests DISCOVERY_MODE PRE_TEST
    PROPERTIES LABELS crash TIMEOUT 45)

  add_executable(lsmkv_m2_crash_worker crash/m2_crash_worker.cc)
  add_executable(lsmkv_m2_crash_tests crash/m2_crash_test.cc crash/m2_persistence_test.cc)
  foreach(target IN ITEMS lsmkv_m2_crash_worker lsmkv_m2_crash_tests)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(${target} PRIVATE lsmkv::lsmkv lsmkv_build_options Threads::Threads)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
  endforeach()
  target_link_libraries(lsmkv_m2_crash_tests PRIVATE GTest::gtest_main)
  add_dependencies(lsmkv_m2_crash_tests lsmkv_m2_crash_worker)
  target_compile_definitions(lsmkv_m2_crash_tests PRIVATE LSMKV_M2_CRASH_WORKER="$<TARGET_FILE:lsmkv_m2_crash_worker>")
  gtest_discover_tests(lsmkv_m2_crash_tests DISCOVERY_MODE PRE_TEST
    NO_PRETTY_VALUES TEST_FILTER "-M2PersistenceTest.*" PROPERTIES LABELS m2-process TIMEOUT 100)
  gtest_discover_tests(lsmkv_m2_crash_tests DISCOVERY_MODE PRE_TEST
    TEST_FILTER "M2PersistenceTest.*" PROPERTIES LABELS m2-model TIMEOUT 90)
endif()

add_executable(lsmkv_reference_model_tests fuzz/reference_model_test.cc)
target_link_libraries(lsmkv_reference_model_tests PRIVATE lsmkv_build_options GTest::gtest_main)
set_target_properties(lsmkv_reference_model_tests PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED YES
  CXX_EXTENSIONS NO
)
gtest_discover_tests(lsmkv_reference_model_tests DISCOVERY_MODE PRE_TEST
  PROPERTIES LABELS reference)

foreach(seed IN ITEMS 1103 84589)
  add_test(NAME Differential_tier10k_${seed}
    COMMAND lsmkv_differential --tier 10k --seed ${seed})
  set_tests_properties(Differential_tier10k_${seed} PROPERTIES LABELS fuzz TIMEOUT 60)
  add_test(NAME M2LifecycleDifferential_10k_${seed}
    COMMAND lsmkv_m2_differential ${seed} 10000)
  # Native TSan can spend over two minutes on the on-disk read and reopen
  # workload under contention. Keep the same operations and assertions.
  set_tests_properties(M2LifecycleDifferential_10k_${seed} PROPERTIES LABELS m2-lifecycle TIMEOUT 240)
  add_test(NAME M2PublicDifferential_10k_${seed}
    COMMAND lsmkv_m2_differential --public ${seed} 10000)
  set_tests_properties(M2PublicDifferential_10k_${seed} PROPERTIES LABELS integration TIMEOUT 240)
endforeach()
