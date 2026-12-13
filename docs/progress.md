# Development progress

## M0 · Project initialization

Set up the repository layout, CMake/Ninja presets, dependencies, a smoke test, and macOS/Linux CI definitions. See [design decisions](design.md) for the specification review.

### macOS verification

Apple M2 (arm64), macOS 27.2.1, Apple Clang 21.0.0, CMake 4.3.3, Ninja 1.13.2. All four presets configured, built, and passed the one CTest case, `BuildSmokeTest.CompilesWithCpp17`. Release also built `libbenchmark.a` and `libbenchmark_main.a`. No benchmark workload was run.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
for preset in debug release asan-ubsan tsan; do
  cmake --preset "$preset" && cmake --build --preset "$preset" && ctest --preset "$preset"
  result=$?
  printf '%s exit status: %s\n' "$preset" "$result"
  if [ "$result" -ne 0 ]; then exit "$result"; fi
done
```

The PATH entry was for a temporary Ninja download. Use any installed Ninja on PATH to reproduce the builds.

### Linux verification

Ubuntu 24.04 on Linux aarch64 in Docker Desktop, with CMake 3.28.3 and Ninja 1.11.1. GCC 13.3.0 built Debug and Release. Clang 18.1.3 built ASan/UBSan and TSan. All four configure/build/test runs succeeded with one CTest case passing in each. Release also built both Google Benchmark libraries.

```sh
docker pull ubuntu:24.04
docker run --rm --memory 2g --cpus 2 --mount "type=bind,src=$PWD,dst=/source,readonly" ubuntu:24.04 bash -ec '
  apt-get update -qq
  DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates cmake ninja-build g++ clang-18 libclang-rt-18-dev > /tmp/lsmkv-apt.log 2>&1 || { tail -60 /tmp/lsmkv-apt.log; exit 1; }
  mkdir /tmp/lsmkv
  cd /tmp/lsmkv
  cp -R /source/{CMakeLists.txt,CMakePresets.json,include,tests} .
  uname -sm
  cmake --version
  ninja --version
  g++ --version | head -1
  clang++-18 --version | head -1
  for preset in debug release asan-ubsan tsan; do
    if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
      export CC=clang-18 CXX=clang++-18
    fi
    cmake --preset "$preset"
    cmake --build --preset "$preset"
    ctest --preset "$preset"
  done
'
```

GitHub-hosted CI and Linux x86-64 remain unverified. The workflow targets GitHub's Ubuntu 24.04 x64 and macOS 15 ARM64 runner labels.

### Additional checks

```sh
cmake --list-presets=all
cmake --preset debug -B build/no-tests -DBUILD_TESTING=OFF
cmake --build build/no-tests
ctest --preset debug -R BuildSmokeTest
ninja -C build/asan-ubsan -t commands lsmkv_smoke_test
ninja -C build/tsan -t commands lsmkv_smoke_test
cmake --preset tsan -B build/invalid-sanitizers -DLSMKV_ENABLE_ASAN=ON
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror tests/unit/smoke_test.cc
/private/tmp/lsmkv-m0-deps/bin/actionlint .github/workflows/ci.yml
cmp /Users/shrankhalasingh/Downloads/PROJECT_A_LSM_KV_SPEC.md PROJECT_A_LSM_KV_SPEC.md
git check-ignore build/debug/CMakeCache.txt
```

The tests-disabled build configured and built with no compiled targets. The Ninja command listing showed the expected compile and link flags for each sanitizer preset. CMake rejected ASan combined with TSan as expected. Formatting, actionlint 1.7.11, exact file comparison, and the build ignore rule all passed.

The initial sandbox could not resolve the download host and Ninja was absent from PATH. The successful macOS run used network access for CMake's pinned downloads and Ninja from a temporary directory. The separate offline Release configure also succeeded with the two unpacked archives passed as source overrides.

```sh
tar -xzf /private/tmp/lsmkv-m0-deps/googletest-1.17.0.tar.gz -C /private/tmp/lsmkv-m0-deps
tar -xzf /private/tmp/lsmkv-m0-deps/benchmark-1.9.4.tar.gz -C /private/tmp/lsmkv-m0-deps
PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH" cmake --preset release -B build/offline-release \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/private/tmp/lsmkv-m0-deps/googletest-1.17.0 \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/private/tmp/lsmkv-m0-deps/benchmark-1.9.4
```

## M1.0 · Architectural contracts

Documented the sequence range, pre-MANIFEST WAL lifecycle, writer publication protocol, error outcomes, durability tiers, workload sizes, and API ownership. The owner reviewed M1.0 and M1.1 and approved three contracts.

- **macOS strong sync.** Return an appropriate error when `F_FULLFSYNC` and the required namespace barriers cannot establish strong durability. Weaker synchronization alone cannot satisfy the strong request. Filesystem-specific validation remains future work.
- **Batch limits.** Enforce 128 MiB per encoded logical batch and 1,048,576 operations per batch, with the existing 64 KiB key and 64 MiB value limits. The future group-commit target limits aggregation and permits any single otherwise valid batch.
- **Conservative WAL recovery.** Normal mode repairs structurally incomplete EOF tails. Both modes reject complete checksum-invalid records, interior corruption, and ambiguous corruption. Paranoid mode also rejects incomplete tails.

These are approved contracts for later implementation. The original specification is preserved. See the [numbered design decisions](design.md#m10-architectural-contracts) and [binary formats](file_formats.md).

## M1.1 · Foundational utilities

Implemented Slice, Status, fixed-width and canonical bounded varint coding, length-prefixed byte views, and CRC32C. Tests cover binary data, buffer lifetimes, copy/move behavior, preserved decoder arguments on failure, known byte sequences, length boundaries, seeded round trips, alignment, CRC extension/masking, concurrent calls, and hardware parity. The M0 smoke test is included in the 28-case suite. See the [technical learning guide](m1-foundations-guide.md).

`lsmkv::lsmkv` now names a static library. Public headers live under `include/lsmkv`. Coding and CRC headers remain internal under `src/util`. The library and combined unit-test executable opt into the existing warning and sanitizer target. The dependency pins, presets, and CI workflow are the M0 versions.

### Build and test results

All rows configured and built successfully. Failed and skipped counts are zero in every row.

| Platform | Preset | Compiler | Passed | Failed | Skipped | Result |
| --- | --- | --- | ---: | ---: | ---: | --- |
| macOS 27.2.1 ARM64, native M2 | Debug | Apple Clang 21.0.0 | 28 | 0 | 0 | Pass |
| macOS 27.2.1 ARM64, native M2 | Release | Apple Clang 21.0.0 | 28 | 0 | 0 | Pass |
| macOS 27.2.1 ARM64, native M2 | ASan/UBSan | Apple Clang 21.0.0 | 28 | 0 | 0 | Pass |
| macOS 27.2.1 ARM64, native M2 | TSan | Apple Clang 21.0.0 | 28 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | Debug | GCC 13.3.0 | 28 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | Release | GCC 13.3.0 | 28 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | ASan/UBSan | Clang 18.1.3 | 28 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | TSan | Clang 18.1.3 | 28 | 0 | 0 | Pass |
| Ubuntu 24.04 x86-64, Docker emulation | Debug | GCC 13.3.0 | 28 | 0 | 0 | Pass |

No ASan, UBSan, or TSan findings were reported by the required suites. Verified the macOS Ninja compile commands and executable link commands for both sanitizer presets. The four macOS CTest runs took 0.51, 0.40, 1.12, and 1.63 seconds in table order. The Ubuntu ARM64 CTest runs took 0.04, 0.02, 0.13, and 0.14 seconds in table order. A separate macOS Debug invocation of the unit test executable took 0.01 seconds and reported 2,801,664 bytes maximum RSS. These are test measurements for this phase.

### CRC32C verification

| Platform and path | Compiled | Feature available at runtime | Executed | Compared with software |
| --- | --- | --- | --- | --- |
| macOS ARM64 CRC instructions | Yes | Yes, reported by macOS | Yes | Passed |
| Ubuntu ARM64 CRC instructions | Yes | Yes, Linux HWCAP_CRC32 | Yes | Passed |
| Ubuntu x86-64 SSE4.2 | Yes | Yes, advertised to the emulated guest | Yes, emulated environment | Passed |

The portable table was exercised directly and compared to known vectors and a separate bitwise reference. Disassembly confirmed ARM `crc32cx`/`crc32cb` and x86 `crc32` instructions in the corresponding libraries. Native x86-64 execution, 32-bit x86 execution, x86-64 sanitizer configurations, big-endian behavior, and runtime dispatch on a machine with checksum instructions absent remain unverified. The hardware tests directly call the runtime-eligible function and report when a backend is unavailable. GitHub-hosted CI has yet to run against these changes.

### Commands executed

M0 Git checkpoint resolved to commit `06d507a` on `milestone/m1`. The worktree started clean.

```sh
git status --short --branch
git branch --show-current
git log -12 --oneline --decorate
git remote -v
git merge-base --is-ancestor m0 HEAD
git rev-parse HEAD 'm0^{commit}'
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
```

Native macOS with Apple Clang 21.0.0, CMake 4.3.3, and Ninja 1.13.2. Ran the Debug triplet incrementally after Slice/Status, coding, and CRC32C integration, then ran the complete matrix.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
set -e
for preset in debug release asan-ubsan tsan; do
  cmake --preset "$preset"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --output-on-failure > "build/$preset/m11-ctest.log" 2>&1 || { cat "build/$preset/m11-ctest.log"; exit 1; }
  tail -4 "build/$preset/m11-ctest.log"
done
ctest --preset debug -V -R HardwareMatchesSoftwareWhenRuntimeSupported
ninja -C build/asan-ubsan -t commands lsmkv_unit_tests
ninja -C build/tsan -t commands lsmkv_unit_tests
/usr/bin/time -l build/debug/tests/lsmkv_unit_tests > build/debug/m11-unit-time.log 2>&1
```

Ubuntu ARM64 reused the M0 Ubuntu 24.04 container setup with a read-only repository mount, two CPU slots, and 2 GiB memory. The compiled architecture was Linux aarch64. CMake 3.28.3 and Ninja 1.11.1 were installed in the container.

```sh
docker run -d --name lsmkv-m11-arm64 --memory 2g --cpus 2 --mount "type=bind,src=$PWD,dst=/source,readonly" ubuntu:24.04 sleep infinity
docker exec lsmkv-m11-arm64 bash -ec 'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates cmake ninja-build g++ clang-18 libclang-rt-18-dev > /tmp/lsmkv-apt.log 2>&1'
docker exec lsmkv-m11-arm64 bash -ec 'uname -sm; cmake --version; ninja --version; g++ --version | head -1; clang++-18 --version | head -1; grep -m1 "^Features" /proc/cpuinfo'
docker exec lsmkv-m11-arm64 bash -ec '
  mkdir -p /tmp/lsmkv
  cd /tmp/lsmkv
  cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
  for preset in debug release asan-ubsan tsan; do
    if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
      export CC=clang-18 CXX=clang++-18
    fi
    cmake --preset "$preset"
    cmake --build --preset "$preset"
    ctest --preset "$preset" --output-on-failure > "build/$preset/m11-ctest.log" 2>&1 || { cat "build/$preset/m11-ctest.log"; exit 1; }
    tail -4 "build/$preset/m11-ctest.log"
  done
  ctest --preset debug -V -R HardwareMatchesSoftwareWhenRuntimeSupported
'
```

The Docker amd64 image ran under emulation on the ARM64 host.

```sh
docker run -d --name lsmkv-m11-amd64 --platform linux/amd64 --memory 2g --cpus 2 --mount "type=bind,src=$PWD,dst=/source,readonly" ubuntu:24.04 sleep infinity
docker exec lsmkv-m11-amd64 bash -ec 'uname -sm; apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates cmake ninja-build g++ > /tmp/lsmkv-apt.log 2>&1'
docker exec lsmkv-m11-amd64 bash -ec '
  uname -sm
  g++ --version | head -1
  mkdir -p /tmp/lsmkv
  cd /tmp/lsmkv
  cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
  cmake --preset debug
  cmake --build --preset debug
  ctest --preset debug --output-on-failure
  ctest --preset debug -V -R HardwareMatchesSoftwareWhenRuntimeSupported
'
```

Formatting, the existing CI workflow, documentation links, and the Git diff were checked.

```sh
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror include/lsmkv/{slice,status}.h src/util/{coding.h,coding.cc,crc32c.h,crc32c.cc,status.cc} tests/unit/{coding,crc32c,slice,smoke,status}_test.cc
/private/tmp/lsmkv-m0-deps/bin/actionlint .github/workflows/ci.yml
git diff --check
otool -tvV build/debug/liblsmkv.a | rg -m3 'crc32c[xb]'
docker exec lsmkv-m11-arm64 bash -ec 'objdump -d /tmp/lsmkv/build/debug/liblsmkv.a | grep -m3 -E "[[:space:]]crc32c[xb]"'
docker exec lsmkv-m11-amd64 bash -ec 'objdump -d /tmp/lsmkv/build/debug/liblsmkv.a | grep -m3 -Ei "[[:space:]]crc32[bwlq]?[[:space:]]"'
```

### Failures and limitations

No implementation test failures were observed during the incremental and final builds. The sandbox blocked the `kern.clockrate` lookup from macOS `time -l`; the test process passed and the resource-reporting command exited with a permissions error. Rerunning the same command with host access collected RSS successfully. Google Benchmark's optional configure probes can report unsupported compiler flags or platform features; the Release configurations and builds succeeded.

No WAL/DB behavior, filesystem sync semantics, storage failure injection, or DB-level fuzz harness exists in M1.1. The planned recovery guarantees and workload tiers remain unverified. No benchmark workloads were run and no benchmark numbers were produced.

### Final M1.1 scoped review

Found one lifetime gap. `Status::message()` could return a view into a temporary Status. The accessor now requires an lvalue, and `ToString()` remains available on temporaries for an owned result. Compile-time regression checks rejected the original API and passed after the fix for mutable and const lvalues and rvalues.

The review found no further defects within the documented preconditions. Slice and decoded fields borrow live, stable storage. The length-prefix encoder requires disjoint source and destination storage. Fixed-width and varint reads check bounds, varints check payload width before shifting, and each decoder updates the caller's cursor and output only after validation. CRC hardware word loads use bounded `memcpy`, and runtime feature checks guard the architecture-specific functions. The fallback on a CPU without hardware CRC remains unverified.

After the fix, all 28 tests passed in each native macOS ARM64 preset (Debug, Release, ASan/UBSan, and TSan), with zero failures or skips and no sanitizer diagnostics. The focused CRC test executed ARM64 CRC instructions and matched software. Clang's static analyzer reported no findings for Status, coding, or CRC32C. Formatting and the M0 specification comparison passed.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
for preset in debug release asan-ubsan tsan; do
  cmake --build --preset "$preset"
  ctest --preset "$preset" --output-on-failure
done
ctest --preset debug -V -R HardwareMatchesSoftwareWhenRuntimeSupported
for component in status coding crc32c; do
  xcrun clang++ --analyze -std=c++17 -Iinclude -Isrc "src/util/$component.cc" -o "build/debug/m11-review-$component.plist"
done
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror include/lsmkv/status.h tests/unit/status_test.cc
git diff --check
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
```

The post-fix Debug build on emulated Ubuntu 24.04 x86-64 (GCC 13.3.0) also passed all 28 tests, with zero failures or skips. The focused SSE4.2 test executed and matched software. Inside the disposable Docker container, the configure command was `cmake --preset debug -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src`, using the pinned source already fetched on the host through the read-only mount. The build and CTest commands were the Debug invocations above.

## M1.2 · Arena, internal keys, and sequence reservation

Started from a clean `milestone/m1` worktree at corrected checkpoint `6857703`. The `m0` tag resolved to `935d85a` and is an ancestor of the starting commit. Checked the existing M0 and M1.0/M1.1 files, approved contracts, and lvalue-only `Status::message()` before editing. The earlier hashes recorded above describe the pre-attribution-correction history.

- Arena implements 4 KiB shared blocks, dedicated blocks for requests above 1024 bytes, checked accounting, aligned raw storage, and stable addresses.
- Internal keys implement the fixed little-endian trailer, checked stored-entry parsing, borrowed and owning APIs, and an allocation-free comparator. Synthetic lookup boundaries permit sequence zero. The sorted-collection tests demonstrate visibility, tombstones, and next-user-key rejection.
- Sequence reservation computes checked ranges without publishing a commit or owning mutable sequence state.
- CMake adds two private library sources and two unit-test sources to the existing targets. See [implementation decisions](design.md#m12-implementation-decisions), [binary formats](file_formats.md#internal-keys), and the [learning guide](m1-arena-internal-keys-guide.md).

### Test results

| Platform | Preset | Compiler | Passed | Failed | Skipped | Result |
| --- | --- | --- | ---: | ---: | ---: | --- |
| macOS ARM64, native M2 | Debug | Apple Clang 21.0.0 | 46 | 0 | 0 | Pass |
| macOS ARM64, native M2 | Release | Apple Clang 21.0.0 | 46 | 0 | 0 | Pass |
| macOS ARM64, native M2 | ASan/UBSan | Apple Clang 21.0.0 | 46 | 0 | 0 | Pass |
| macOS ARM64, native M2 | TSan | Apple Clang 21.0.0 | 46 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | Debug | GCC 13.3.0 | 46 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | Release | GCC 13.3.0 | 46 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | ASan/UBSan | Clang 18.1.3 | 46 | 0 | 0 | Pass |
| Ubuntu 24.04 ARM64, Docker VM | TSan | Clang 18.1.3 | 46 | 0 | 0 | Pass |
| Ubuntu 24.04 x86-64, emulated Docker | Debug | GCC 13.3.0 | 46 | 0 | 0 | Pass |

The required sanitizer runs reported no ASan, UBSan, or TSan findings. Both Linux environments used CMake 3.28.3 and Ninja 1.11.1. ARM64 CTest elapsed times for Debug, Release, ASan/UBSan, and TSan were 0.04, 0.06, 0.26, and 0.22 seconds. Emulated x86-64 Debug took 0.90 seconds. The focused CRC run exercised ARM64 instructions and emulated SSE4.2, with software parity in both environments.

### Commands and other checks

Native macOS used Apple Clang 21.0.0, CMake 4.3.3, and Ninja 1.13.2. Focused Debug runs passed 8 arena cases and then 10 internal-key and sequence cases. All 46 cases passed in each full macOS run. The measured CTest elapsed times for Debug, Release, ASan/UBSan, and TSan were 0.63, 0.44, 1.28, and 1.87 seconds.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:/opt/homebrew/bin:$PATH"
cmake --preset debug && cmake --build --preset debug && ctest --preset debug --output-on-failure -R '^ArenaTest\.'
cmake --preset debug && cmake --build --preset debug && ctest --preset debug --output-on-failure -R '^(InternalKey|SequenceReservation)Test\.'
for preset in debug release asan-ubsan tsan; do
  cmake --preset "$preset"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --output-on-failure > "build/$preset/m12-ctest.log" 2>&1 || { cat "build/$preset/m12-ctest.log"; exit 1; }
done
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror src/{db/internal_key,util/arena}.{h,cc} tests/unit/{arena,internal_key}_test.cc
/private/tmp/lsmkv-m0-deps/bin/actionlint .github/workflows/ci.yml
xcrun clang++ --analyze -std=c++17 -Iinclude -Isrc src/util/arena.cc -o build/debug/m12-arena.plist
xcrun clang++ --analyze -std=c++17 -Iinclude -Isrc src/db/internal_key.cc -o build/debug/m12-internal-key.plist
ninja -C build/asan-ubsan -t commands lsmkv_unit_tests
ninja -C build/tsan -t commands lsmkv_unit_tests
git diff --check
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
git diff --exit-code 6857703 -- include/lsmkv/status.h .github/workflows/ci.yml CMakePresets.json
```

Formatting and workflow lint passed. Clang's static analyzer reported zero diagnostics for both new implementation files. The Ninja command lists confirmed the sanitizer flags on both new implementations, both new tests, and the test link. Documentation paths resolved. The original specification and the M1.1 Status header matched their Git checkpoints.

Linux used the previous Ubuntu 24.04 Docker approach with explicit image platforms, a read-only repository mount, two CPUs, and 2 GiB memory per container. The daemon socket was initially absent. Starting Docker Desktop restored access. An initial readiness wait expired while apt was downloading packages, so the first build attempts ended with CMake and Ninja absent. The successful retries began only after installation completed. The containers reused the pinned Google dependency sources through the mount.

```sh
docker desktop start --detach
docker run -d --name lsmkv-m12-arm64 --platform linux/arm64 --memory 2g --cpus 2 --mount "type=bind,src=$PWD,dst=/source,readonly" ubuntu:24.04 sleep infinity
docker run -d --name lsmkv-m12-amd64 --platform linux/amd64 --memory 2g --cpus 2 --mount "type=bind,src=$PWD,dst=/source,readonly" ubuntu:24.04 sleep infinity
docker exec lsmkv-m12-arm64 bash -ec 'uname -sm; apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates cmake ninja-build g++ clang-18 libclang-rt-18-dev > /tmp/lsmkv-apt.log 2>&1'
docker exec lsmkv-m12-amd64 bash -ec 'uname -sm; apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates cmake ninja-build g++ > /tmp/lsmkv-apt.log 2>&1'
```

After each toolchain was installed, the container ran the commands below, with `presets="debug release asan-ubsan tsan"` for ARM64 and `presets="debug"` for the emulated x86-64 run.

```bash
uname -sm
cmake --version | head -1
ninja --version
g++ --version | head -1
# On ARM64:
# clang++-18 --version | head -1
mkdir -p /tmp/lsmkv
cd /tmp/lsmkv
cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
for preset in $presets; do
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src)
  fi
  if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  cmake --preset "$preset" "${args[@]}"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --output-on-failure > "build/$preset/m12-ctest.log" 2>&1 || { cat "build/$preset/m12-ctest.log"; exit 1; }
done
ctest --preset debug -V -R HardwareMatchesSoftwareWhenRuntimeSupported
```

On Ubuntu ARM64, `ninja -C build/asan-ubsan -t commands lsmkv_unit_tests` and `ninja -C build/tsan -t commands lsmkv_unit_tests` also confirmed instrumentation for both new library objects, both new test objects, and the test link.

### Review and limitations

The review checked array ownership, allocation and accounting bounds, alignment and typed construction, view lifetimes, codec bounds and failure atomicity, and comparator laws. No implementation test failures were observed. Oversized and overflowing requests exercise deterministic arena failure paths. No live heap exhaustion or vector-allocator failure was injected. The implementation holds a fresh array under local RAII ownership until bookkeeping commits. Native x86-64 and x86-64 sanitizer runs remain unverified. Hardware without a CRC instruction set, extended alignment, and database-level publication and recovery are outside the verified cases. GitHub-hosted CI has yet to run against these changes. No benchmark workload ran. M1.2 introduced no new deviations from the original specification or the approved M1.0 decisions.

## M1.3 · Concurrent skip list and versioned MemTable

Started from a clean `milestone/m1` at `a321287e9781546cc99fdbc15a2d764d74f01131`. Git confirmed `6857703` and the `m0` tag at `935d85a` as ancestors. The original specification matches M0. Prior approved utilities and public headers were preserved, including the lvalue-only Status diagnostic accessor.

The private skip-list template uses arena-backed nodes with 12 initialized atomic links and a seeded geometric height. MemTable copies bounded records and keeps validated internal-key and record views. Its versioned lookup reports miss, value, or tombstone separately. See [implementation decisions](design.md#m13-implementation-decisions), [RAM record format](file_formats.md#memtable-entries-in-ram), and the [learning guide](m1-skiplist-memtable-guide.md).

### Full test matrix

| Platform | Preset | Compiler | Passed | Failed | Skipped | CTest elapsed |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| macOS ARM64, native M2 | Debug | Apple Clang 21.0.0 | 62 | 0 | 0 | 0.97 s |
| macOS ARM64, native M2 | Release | Apple Clang 21.0.0 | 62 | 0 | 0 | 0.60 s |
| macOS ARM64, native M2 | ASan/UBSan | Apple Clang 21.0.0 | 62 | 0 | 0 | 1.96 s |
| macOS ARM64, native M2 | TSan | Apple Clang 21.0.0 | 62 | 0 | 0 | 2.92 s |
| Ubuntu 24.04 ARM64, Docker VM | Debug | GCC 13.3.0 | 62 | 0 | 0 | 0.43 s |
| Ubuntu 24.04 ARM64, Docker VM | Release | GCC 13.3.0 | 62 | 0 | 0 | 0.09 s |
| Ubuntu 24.04 ARM64, Docker VM | ASan/UBSan | Clang 18.1.3 | 62 | 0 | 0 | 1.13 s |
| Ubuntu 24.04 ARM64, Docker VM | TSan | Clang 18.1.3 | 62 | 0 | 0 | 0.97 s |
| Ubuntu 24.04 x86-64, Docker emulation | Debug | GCC 13.3.0 | 62 | 0 | 0 | 1.91 s |

The 62 distinct tests include 46 baseline cases, 6 new skip-list cases, and 10 new MemTable cases. All 558 full-matrix executions passed. The focused macOS Debug builds passed six skip-list and ten MemTable tests. ASan, UBSan, and TSan reported no findings. Clang's static analyzer reported zero diagnostics for MemTable and an explicit instantiation of the entire skip-list template. The Ninja command lists confirmed instrumentation of the MemTable source, both test sources, and the test executable link.

### Concurrent repetitions and resource measurements

Each concurrent test uses one writer and four readers, explicit checkpoints, and scoped joins. Skip-list readers compare published keys and payloads, and check traversal order and growth in observed height. MemTable readers compare a test-only release/acquire watermark and historical reads against immutable precomputed histories.

| TSan repetition run | Skip-list test | MemTable test | Elapsed |
| --- | ---: | ---: | ---: |
| Native macOS ARM64 | 25 of 25 | 25 of 25 | 14.68 s |
| Ubuntu ARM64 | 25 of 25 | 25 of 25 | 11.24 s |

All 100 additional concurrent executions passed with no reported diagnostics. The skip-list writer inserts 1,024 records using seed `97723`. The MemTable writer inserts 1,536 operations over 13 keys using height seed `48313`. Both checkpoint every 32 operations. Other fixed seeds are `71233` for shuffled insertion, `80423` for distribution, `20261213` for the randomized MemTable history, and `99519` for that table's heights. The distribution test samples 8,192 heights and tests the cap with an explicit bit pattern.

The native node layout probe reported 128 bytes per node, 8-byte node alignment, and 8 bytes per atomic pointer. Native macOS Debug `time -l` measured 204,357,632 bytes maximum RSS and 0.06 s for the exact 64 MiB value and one-byte-over test. A separate invocation of both concurrent tests measured 3,637,248 bytes maximum RSS and 0.03 s. These are test measurements. No benchmark workload ran.

### Commands

Native macOS used Apple Clang 21.0.0, CMake 4.3.3, and Ninja 1.13.2. The four full-matrix commands repeat the established CMake presets.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:/opt/homebrew/bin:$PATH"
cmake --preset debug && cmake --build --preset debug && ctest --preset debug --output-on-failure -R '^SkipListTest\.'
cmake --preset debug && cmake --build --preset debug && ctest --preset debug --output-on-failure -R '^MemTableTest\.'
for preset in debug release asan-ubsan tsan; do
  cmake --preset "$preset"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --output-on-failure > "build/$preset/m13-ctest.log" 2>&1 || { cat "build/$preset/m13-ctest.log"; exit 1; }
done
ctest --preset tsan --output-on-failure -j 1 -R '^(SkipListTest.ConcurrentSearchAndTraversal|MemTableTest.ConcurrentWatermarkAndHistoricalReads)$' --repeat until-fail:25
/usr/bin/time -l build/debug/tests/lsmkv_unit_tests --gtest_filter=MemTableTest.AcceptsMaximumValueAndRejectsOneMoreByte
/usr/bin/time -l build/debug/tests/lsmkv_unit_tests --gtest_filter='SkipListTest.ConcurrentSearchAndTraversal:MemTableTest.ConcurrentWatermarkAndHistoricalReads'
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror src/memtable/{memtable.h,memtable.cc,skiplist.h} tests/unit/{memtable_test.cc,skiplist_test.cc,concurrent_readers.h}
actionlint .github/workflows/ci.yml
xcrun clang++ --analyze -std=c++17 -Iinclude -Isrc src/memtable/memtable.cc -o build/debug/m13-memtable.plist
xcrun clang++ --analyze -std=c++17 -Iinclude -Isrc -x c++ - -o build/debug/m13-skiplist.plist <<'CPP'
#include "db/internal_key.h"
#include "memtable/skiplist.h"
template class lsmkv::SkipList<lsmkv::InternalKeyComparator>;
CPP
ninja -C build/asan-ubsan -t commands lsmkv_unit_tests
ninja -C build/tsan -t commands lsmkv_unit_tests
git diff --check
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
git diff --exit-code a321287 -- include src/db src/util .github/workflows/ci.yml CMakePresets.json
```

Linux used CMake 3.28.3 and Ninja 1.11.1. Disposable Docker containers had two CPUs, 2 GiB, and a read-only repository mount. GCC built Debug and Release. ARM64 ASan/UBSan and TSan used Clang 18.1.3. Dependency source overrides reused pinned sources already fetched on macOS.

```sh
docker run -d --name lsmkv-m13-arm64 --platform linux/arm64 --memory 2g --cpus 2 --mount "type=bind,src=$PWD,dst=/source,readonly" ubuntu:24.04 sleep infinity
docker run -d --name lsmkv-m13-amd64 --platform linux/amd64 --memory 2g --cpus 2 --mount "type=bind,src=$PWD,dst=/source,readonly" ubuntu:24.04 sleep infinity
docker exec lsmkv-m13-arm64 bash -ec 'sed -i "s/^Components:.*/Components: main universe/" /etc/apt/sources.list.d/ubuntu.sources; apt-get update -qq; DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates cmake ninja-build g++ clang-18 libclang-rt-18-dev >/tmp/lsmkv-apt.log 2>&1'
docker exec lsmkv-m13-amd64 bash -ec 'sed -i "s/^Components:.*/Components: main universe/" /etc/apt/sources.list.d/ubuntu.sources; apt-get update -qq; DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates cmake ninja-build g++ >/tmp/lsmkv-apt.log 2>&1'
```

The following build loop ran inside each container, with all four presets on ARM64 and only Debug on emulated x86-64. The TSan repetition command shown above ran inside the ARM64 container as well.

```bash
uname -sm
cmake --version | head -1
ninja --version
g++ --version | head -1
mkdir -p /tmp/lsmkv
cd /tmp/lsmkv
cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
for preset in $presets; do
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src)
  fi
  if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  cmake --preset "$preset" "${args[@]}"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --output-on-failure > "build/$preset/m13-ctest.log" 2>&1 || { cat "build/$preset/m13-ctest.log"; exit 1; }
done
```

### Review findings and limitations

No implementation test failures were observed. During implementation review, record storage was changed to explicitly construct a char array before copying bytes. Search retains the exact compared successor to avoid a reload race. The review checked object lifetime, alignment, bounds, immutable references, checked sequence and record sizes, initialization before release publication, and race-free test inputs and teardown. No underlying allocator failure was injected. Limits, malformed data, and duplicate rejection exercise deterministic failure paths. A real node allocation failure can leave an unlinked record until arena teardown. TSan results cover the schedules exercised and do not establish correctness for all possible schedules.

Native x86-64, x86-64 sanitizers, GitHub-hosted CI for M1.3, real allocation failures, and database-level sequence publication remain unverified. This phase adds no specification deviations or owner-approval decisions.

## M1.4 · Proposed next phase

Awaiting technical review and authorization.

1. Define WriteBatch ownership, validate operation counts and byte limits, reserve the sequence range, and implement bounded batch serialization and decoding.
2. Define the filesystem interface for checked writes, synchronization, and truncation. Preserve the approved macOS strong-sync policy and expose failure paths for tests.
3. Implement WAL physical records, 32 KiB block boundaries, fragment types, and masked CRC32C. Test checksums, boundaries, and short writes.
4. Reassemble complete logical records and validate batches before applying them. Test truncated headers, missing fragments, checksum corruption, and sequence validation.
5. Apply the approved normal and paranoid recovery rules. Repair only a structurally incomplete tail, truncate at the last valid boundary, sync the repair, and resume with the correct file offset.
