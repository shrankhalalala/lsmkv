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

## M1.4 · WriteBatch, Env, and standalone WAL

Implemented on `milestone/m1` starting at `e689e2a1277a980950fde50f5bc72507fe86adbe`. The starting worktree was clean. M0 tag resolves to `935d85a4b5739389bc5e3bee7255b5e99b2a1a3d`. M1.0/M1.1 (`6857703`) and M1.2 (`a321287`) are ancestors of M1.3. The original specification matches M0. This phase integrates the six implementation files into `lsmkv::lsmkv` and adds a CTest-discovered test suite extension plus an instrumented subprocess lock probe. The existing presets, warning settings, dependency pins, and CI workflow were retained.

### Full test matrix

| Platform | Preset | Compiler | Passed | Failed | Skipped | CTest wall time |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | Apple Clang 21.0.0 | 95 | 0 | 0 | 4.01 s |
| Native macOS ARM64 | Release | Apple Clang 21.0.0 | 95 | 0 | 0 | 1.53 s |
| Native macOS ARM64 | ASan/UBSan | Apple Clang 21.0.0 | 95 | 0 | 0 | 9.90 s |
| Native macOS ARM64 | TSan | Apple Clang 21.0.0 | 95 | 0 | 0 | 28.26 s |
| Ubuntu 24.04 ARM64 container | Debug | GCC 13.3.0 | 95 | 0 | 0 | 1.95 s |
| Ubuntu 24.04 ARM64 container | Release | GCC 13.3.0 | 95 | 0 | 0 | 0.43 s |
| Ubuntu 24.04 ARM64 container | ASan/UBSan | Clang 18.1.3 | 95 | 0 | 0 | 5.53 s |
| Ubuntu 24.04 ARM64 container | TSan | Clang 18.1.3 | 95 | 0 | 0 | 11.11 s |
| Emulated Ubuntu 24.04 x86-64 container | Debug | GCC 13.3.0 | 95 | 0 | 0 | 8.54 s |

95 distinct tests, including 33 new cases, and 855 successful full-suite executions. No sanitizer findings were reported. Ninja compile command inspection confirmed the sanitizer flags on the library, test executable, and lock probe. Clang static analysis reported zero diagnostics across the six new implementation files. Formatting, workflow lint, and Git whitespace checks passed. Native tools were CMake 4.3.3, Ninja 1.13.2, clang-format 22.1.6, and actionlint 1.7.11. Ubuntu used CMake 3.28.3 and Ninja 1.11.1. Compared Linux input CMake and C++ files against the working tree byte for byte.

### Fault injection, resource use, and limitations

The POSIX I/O tests checked short reads and writes, `EINTR`, zero-progress writes, EOF, and error propagation. Real temporary files covered namespace operations and lock contention across independent opens and processes. The WAL wrapper injected a failure before writing, after an arbitrary prefix, on header and payload writes, and during read, size validation, truncate, sync, and close. A truncate followed by a failed sync produced no writer, including on a clean rescan with another failed sync. The file open tests covered exclusive creation conflicts and missing append targets. Truncation tests cut a small multi-record WAL at every byte and a fragmented WAL at block boundaries plus 64 seeded draws. The seeds were `20261214` for logical batch content, `20261215` for fragmented-log cuts, and `0x4d313457` for varying binary batch contents and offsets. Known byte fixtures independently tested the format and CRC.

Native Debug measurements used macOS `/usr/bin/time -l` with one test per process. These timings are test runtimes and include fixture work.

| Case | Wall time | Peak RSS |
| --- | ---: | ---: |
| Exact 128 MiB physical WAL round trip and one-byte-over-limit rejection | 1.88 s | 405,602,304 bytes (386.8 MiB) |
| Reject oversized continuation before reading its payload | 0.37 s | 271,990,784 bytes (259.4 MiB) |
| Maximum key and value and cumulative-limit rejection | 0.07 s | 204,996,608 bytes (195.5 MiB) |

The writer streams from caller memory. The reader requests bounded geometric growth for one assembled record and uses a 32 KiB block buffer. Old and new string allocations can overlap during growth. Allocator rounding and the test process contribute to RSS beyond logical payload size. The max WAL fixture frees its input before decoding. Batch encoding holds the owned body and serialized output. Batch decoding and replay iteration allocate no per-operation storage. Files of unbounded total length are streamed one record at a time. M1 DB memory limits are separate from the size cap on one encoded batch.

The native macOS test printed `file sync: OK; directory sync: OK` for its temporary filesystem. Device-level persistence, real power cuts, behavior on other macOS filesystems, network-filesystem lock semantics, native x86-64, x86-64 sanitizer configurations, and forced allocator failure remain unverified. The in-memory Env and injected truncations exercise logical behavior only. Linux runs used containers on the Mac. M1.4 has no hosted CI result while the changes are uncommitted. The specification and previously approved policy remain the reference. This implementation records choices for deferred mutator errors, generic zero-length records, and sync on every recovery reopen. None changes the approved format or policy.

### Commands executed

Native builds and tests used the preset loop below. Logs remain under `build/<preset>/m14-ctest.log`.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
for preset in debug release asan-ubsan tsan; do
  cmake --preset "$preset"
  cmake --build --preset "$preset"
  ctest --preset "$preset" -j1 --output-on-failure > "build/$preset/m14-ctest.log" 2>&1
done
ctest --preset debug -V -R EnvTest.PosixSyncReportsPlatformSupportAndErrors
for test in LogWriterTest.MaximumLogicalRecordOnDisk LogReaderTest.OversizedLogicalRecordHeaderIsCorruptionBeforePayloadRead; do
  /usr/bin/time -l build/debug/tests/lsmkv_unit_tests --gtest_filter="$test"
done
/usr/bin/time -l build/debug/tests/lsmkv_unit_tests --gtest_filter=WriteBatchTest.AcceptsMaximumKeyAndValue
```

The Linux build ran through `docker exec lsmkv-m14-arm64 bash -ec` and `docker exec lsmkv-m14-amd64 bash -ec` with the workspace mounted read-only at `/source`. The source was copied to `/tmp/lsmkv` in each container. Ubuntu 24.04 containers used `g++`, `cmake`, `ninja-build`, and `ca-certificates`; ARM64 also installed `clang-18` and `libclang-rt-18-dev`. The emulated x86-64 loop contained only `debug`. Logs were copied to `build/debug/m14-ubuntu-<arch>-<preset>.log` before the two disposable containers were removed.

```bash
mkdir -p /tmp/lsmkv
cd /tmp/lsmkv
cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
for preset in debug release asan-ubsan tsan; do
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src)
  fi
  if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  cmake --preset "$preset" "${args[@]}"
  cmake --build --preset "$preset"
  ctest --preset "$preset" -j1 --output-on-failure > "build/$preset/m14-ctest.log" 2>&1
done
```

```sh
for source in src/db/write_batch.cc src/util/env_mem.cc src/util/env_posix.cc src/wal/log_reader.cc src/wal/log_recovery.cc src/wal/log_writer.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc "$source" -o "build/debug/m14-$(basename "$source" .cc).plist"
done
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror $(git ls-files --others --exclude-standard include src tests | rg '\.(cc|h)$')
actionlint
git diff --check
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
git diff --exit-code e689e2a -- src/memtable CMakePresets.json .github/workflows
git branch --show-current
git rev-parse HEAD
```

### Defects found and fixed

The first POSIX build exposed a retry helper that assumed the error sentinel was an integer. `opendir` uses a null pointer, so the helper now accepts its call site's sentinel. The first focused WAL run found an off-by-one fixture. Its value length occupies three varint bytes, giving 18 bytes of logical overhead for that particular Put. The corrected fixture lands at the intended padding offset. The first build of the seeded WAL test tried to create a Slice from a temporary string. The existing deleted constructor caught it. A scoped owner now lasts through append. Review also caught a reopen path that could skip synchronization after a prior truncate succeeded and sync failed. Every recovery reopen now syncs the validated extent. The retry case is tested. The final matrix ran with these fixes.

### Proposed M1.5 order

1. Define DB ownership, directory initialization, durable namespace setup, and a persistent `LOCK`. Keep the lock while the DB holds `000001.log` and through close. Use exclusive create for a new WAL and validated reopen for an existing WAL.
2. Own a private MemTable during replay. Validate the full single WAL with contiguous sequences and publish DB handles only when replay and any repair succeed.
3. Under a single writer, validate the batch, fast-path zero operations, reserve a nonempty sequence range, encode the batch, and prepare all MemTable records and skip-list nodes.
4. Tie each prepared batch to one pinned MemTable and its arena. Validate all insertion constraints and duplicates against both the live table and prepared keys while holding writer serialization. Repeated user keys retain distinct sequences. Either release private allocations on abandonment or keep unreachable arena bytes bounded until teardown.
5. Append and perform required sync. Failures before WAL I/O discard the preparation and leave the committed watermark intact. Append or sync errors preserve the old watermark, close the write path, and require reopen to discover the actual result.
6. After the WAL succeeds, link prepared nodes with no allocation or fallible validation and release-store the last sequence. Readers acquire-load that watermark and pin the table. A crash after sync and before acknowledgement may leave a fully replayable batch.
7. Expose `Put`, `Delete`, `Write`, `Get`, and reopen through DB ownership. Test atomic visibility, deterministic preparation failures, sync failure, and successful recovery before any optimization.

M1.4 is ready for technical review. M1.5 implementation awaits authorization.

## M1.5 · Public database API, prepared writes, and recovery integration

Started on a clean `milestone/m1` at `8a78bb0ddd6f8a3a1a50554b59f612cf9adff913`, the committed M1.4 checkpoint. The approved M0 through M1.3 checkpoints are ancestors. The specification matches M0. The implementation adds the DB and options headers, owns one locked WAL and versioned MemTable, and runs all fallible MemTable preparation before WAL append. Private recovery validates the full M1 stream and restores the sequence before exposing a handle. Existing C++17, sanitizer, dependency, preset, and hosted workflow settings are preserved. The library now declares its CMake Threads dependency.

### Coverage and review

New integration tests exercise directory layouts, creation flags, ownership within and across processes, and ordinary reads and writes with binary and empty values. They cover repeated operations, tombstones, reopen cycles, damaged complete records, incomplete tails, and replay sequence gaps and overlaps. The prepared MemTable test covers the maximum 56-bit sequence, exact duplicate rejection, staged record ownership after the WAL buffer is destroyed, and unchanged arena capacity during publication.

Injected initialization failures cover mkdir, lock, WAL creation, file sync, and both namespace sync steps. Existing Open tests fail WAL open, read, preparation on the second complete batch, truncation, and required sync. A failed preparation leaves the torn tail untouched. A failed sync after successful truncation withholds the DB handle. Write tests inject failures in encoding, pointer bookkeeping, record memory, and node construction, including after earlier entries were prepared. The failure cases check the WAL, committed watermark, prior data, and retry behavior. A complete record left by a failed append or sync is recovered. A partial record follows the normal tail repair rule.

The atomic visibility test parks the writer before preparation, append, and sync, after each of three links, and before watermark publication. At all seven stops, lookups using the captured old sequence return the previous value and miss the new key. A test-only lookup at a future sequence confirms partial physical linkage. A new capture after publication sees the complete new state. The concurrent workload uses seed `0x1a5c37`, four writers, three readers, and 100 rounds per writer. It checks the observed WAL order against each writer's independent input stream, then reopens and checks the final values. Its sequence count is 2,003, including three setup operations.

During review, an empty pre-lock listing was found insufficient to authorize initialization when another opener had already created LOCK. The acquisition now reports exclusive inode creation, and a regression test forces that race. GCC flagged an ambiguous test macro under an unbraced if. Braces resolve the warning. Clang's analyzer could not prove the directory classification output was initialized on a Status success path. Both classifications now start explicitly unclassified. The final analyzer run has zero diagnostics.

### Final test matrix

| Platform | Preset | Compiler | Passed | Failed | Skipped | CTest wall time |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | Apple Clang 21.0.0 | 112 | 0 | 0 | 4.20 s |
| Native macOS ARM64 | Release | Apple Clang 21.0.0 | 112 | 0 | 0 | 1.93 s |
| Native macOS ARM64 | ASan/UBSan | Apple Clang 21.0.0 | 112 | 0 | 0 | 9.97 s |
| Native macOS ARM64 | TSan | Apple Clang 21.0.0 | 112 | 0 | 0 | 28.81 s |
| Ubuntu 24.04 ARM64 | Debug | GCC 13.3.0 | 112 | 0 | 0 | 1.65 s |
| Ubuntu 24.04 ARM64 | Release | GCC 13.3.0 | 112 | 0 | 0 | 0.61 s |
| Ubuntu 24.04 ARM64 | ASan/UBSan | Clang 18.1.3 | 112 | 0 | 0 | 6.64 s |
| Ubuntu 24.04 ARM64 | TSan | Clang 18.1.3 | 112 | 0 | 0 | 13.08 s |
| Emulated Ubuntu 24.04 x86-64 | Debug | GCC 13.3.0 | 112 | 0 | 0 | 9.47 s |

The final matrix produced 1,008 successful test executions, including 17 new cases per configuration. The two DB concurrency cases each passed 50 repetitions under TSan on each ARM64 platform, for 200 additional successful executions. The repetition groups took 17.57 s on macOS and 13.70 s on Ubuntu. No sanitizer findings were reported. Clang static analysis produced zero diagnostics across four modified implementation files. Formatting, workflow lint, and Git whitespace checks passed. Native macOS 27.2.1 used CMake 4.3.3 and Ninja 1.13.2. Ubuntu 24.04.5 used CMake 3.28.3 and Ninja 1.11.1.

| Native Debug isolated test | Wall time | Peak RSS |
| --- | ---: | ---: |
| Write, reopen, and verify 2,000 values of 2,048 bytes each | 0.05 s | 32,407,552 bytes (30.9 MiB) |
| Four writers, three readers, WAL reference check, and reopen | 0.03 s | 4,292,608 bytes (4.1 MiB) |

The measurements use `/usr/bin/time -l` and include setup and verification. Both workloads use MemEnv for deterministic tests. Neither timing measures disk write throughput. The POSIX subprocess lock test executed on all nine configurations. The separate public usage example created and reopened a real local database. Hosted CI for the uncommitted change, native x86-64, x86-64 sanitizers, other storage volumes, network locks, physical power-loss durability, and actual OS allocation exhaustion remain unverified. The M1.6 acceptance workload and process-crash harness await authorization.

### Verification commands

Native test runs used the following commands. The final rerun followed the directory-classification analyzer cleanup.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
for preset in debug release asan-ubsan tsan; do
  cmake --preset "$preset"
  cmake --build --preset "$preset"
  ctest --preset "$preset" -j1 --output-on-failure > "build/$preset/m15-ctest.log" 2>&1
done
ctest --preset tsan -j1 -R 'DBTest.(CapturedWatermark|ConcurrentWriters)' --repeat until-fail:50 --output-on-failure > build/tsan/m15-concurrent.log 2>&1
```

Linux used disposable Ubuntu 24.04 ARM64 and emulated x86-64 containers with two virtual CPUs and 2 GiB RAM each. The checkout was mounted read-only at `/source`. Both installed `ca-certificates cmake ninja-build g++`. ARM64 also installed `clang-18 libclang-rt-18-dev`. The ARM64 loop covered all four presets. The x86-64 loop covered Debug. The build inputs were copied into the containers and verified byte for byte against the workspace after the final runs.

```bash
# Inside docker exec lsmkv-m15-arm64 bash -ec, or lsmkv-m15-amd64 for Debug
mkdir -p /tmp/lsmkv
cd /tmp/lsmkv
cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
for preset in debug release asan-ubsan tsan; do
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src)
  fi
  if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  cmake --preset "$preset" "${args[@]}"
  cmake --build --preset "$preset"
  ctest --preset "$preset" -j1 --output-on-failure > "build/$preset/m15-ctest.log" 2>&1
done
# ARM64 only
ctest --preset tsan -j1 -R 'DBTest.(CapturedWatermark|ConcurrentWriters)' --repeat until-fail:50 --output-on-failure > build/tsan/m15-concurrent.log 2>&1
```

For the final Linux rerun, recopied `src/db/db_impl.cc` and ran the build, test, and ARM64 repetition commands against the same configured directories.

```sh
for source in src/db/db_impl.cc src/memtable/memtable.cc src/util/env_mem.cc src/util/env_posix.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc "$source" -o "build/debug/m15-$(basename "$source" .cc).plist"
done
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror $(git ls-files --modified --others --exclude-standard include src tests | rg '\.(cc|h)$')
actionlint
git status
git branch --show-current
git diff --check
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
git diff --exit-code HEAD -- CMakePresets.json .github/workflows src/wal
for test in DBTest.LargeBatchRetainsValuesAcrossReopen DBTest.ConcurrentWritersReadersAndRecoveryMatchExpectedOperations; do
  /usr/bin/time -l build/debug/tests/lsmkv_unit_tests --gtest_filter="$test"
done
xcrun clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude build/debug/m15-example.cc build/debug/liblsmkv.a -o build/debug/m15-example
sample=$(mktemp -d /tmp/lsmkv-m15-example.XXXXXX)
build/debug/m15-example "$sample/db"
build/debug/m15-example "$sample/db"
```

The example was extracted from the guide and printed `hello` on both the creation and reopen runs. The temporary database was removed afterward. Logs are under the native preset directories and the Linux copies under `build/debug`.

### Proposed M1.6 order

1. Build a seeded differential reference model for Put, Get, Delete, ordered batches, and repeated reopen. Record each seed and failing operation index.
2. Run the separate million-operation workload within the machine's resource budget. Record runtime, peak RSS, WAL size, and replay time.
3. Add a dedicated subprocess harness with deterministic process-crash boundaries. Record acknowledged writes independently of the child.
4. Check recovery against a prefix of complete batch history, with every acknowledged synced write accounted for. Verify the conservative tail policy and retain reproducible failure traces.
5. Run the acceptance tests with supported sanitizers, record the evidence and limits, then stop for review before M2. Keep process termination, simulated power loss, and physical device behavior distinct.

## M1.6.1–M1.6.3 · Independent model and differential acceptance

Resumed from the restored worktree on `milestone/m1` at M1.5 `62c8deb940e0bfd485a46805349cacbfa5f14b4d`. Verified the earlier milestone ancestry, the unchanged original specification, and the preserved backup stash. Differential verification used the 71-file source manifest with SHA-256 `377290f173c27a4db29fabb45b2e8464ea792f6a55281e18d8e3880a6ff49ada`.

The independent map/set oracle remains unchanged. Six model tests check binary ordering and ownership, repeated-key batch order, empty values, deletion, and independent sequence accounting. The extracted seeded stream preserves the existing distributions. A fixed-seed test compares the first 4,096 generated operations at two limits. The driver now distinguishes generated API calls, individual mutations, added verification reads, write sync options, and reopen events. It retains workload context in diagnostics for unexpected exceptions, including failures before the database is created. Temporary directory cleanup has explicit ownership and reports errors without throwing.

Fresh verification passed all nine focused tests on each of the nine platform/preset configurations. The ordinary Debug unit and integration suite passed 112 cases on each of macOS ARM64, Ubuntu ARM64, and emulated Ubuntu x86-64. The unfinished crash targets were excluded. The test sources, worker, and DB observer hooks retain their starting hashes. Clang's analyzer reported zero diagnostics for the differential driver and model test translation units. Formatting, workflow lint, and Git whitespace checks passed.

The acceptance report records the fresh Release 100K and million-operation results, per-seed distributions, resource measurements, exact commands, and remaining requirements. The accompanying guide explains the oracle, reproducibility and measurement. Final M1 approval awaits separate review of process-crash acceptance. [Acceptance report](m1-acceptance-report.md) · [Reliability testing guide](m1-reliability-testing-guide.md)

## M1.6.4 · Reliability harness correction and ordinary verification

Preserved the restored M1.5-based worktree, original specification, approved differential evidence, and backup stash. Made draft process-crash registration opt-in with `LSMKV_ENABLE_CRASH_TESTS=OFF` by default. Corrected the draft's cleanup reporting, sync observations, ordering-sensitive expected fixture, and byte-preservation assertions. Documented the private observer contract and cleared the reported compiler warnings. Ordinary integration tests verify sync sequencing, rejected and repaired WAL bytes, and existing captured-watermark behavior. Independent tests cover fixture ownership and observable replay-order changes.

The corrected 74-file source manifest has SHA-256 `51d6c32f51af76bc251832e0148a3d34ca7fe36bbd745ff217225d4314650160`. The earlier million-operation evidence remains tied to its own manifest. The only production source change from that snapshot is a private contract comment. All nine default configurations discovered and passed 126 ordinary tests each, with zero failures or skips and no reported sanitizer findings. Both draft translation units passed compiler-only checks on Apple Clang, Ubuntu GCC, and Ubuntu Clang. Neither crash target was built or run. Process-crash acceptance and final M1 approval remain pending. [Correction record](m1-acceptance-report.md#m164--reliability-harness-corrections)

## M1.6.4 · Process-crash runtime verification

Fresh runs used the corrected 74-file source manifest `51d6c32f51af76bc251832e0148a3d34ca7fe36bbd745ff217225d4314650160`. All 17 existing scenarios passed in Debug, Release, ASan+UBSan, and TSan on macOS ARM64 and Ubuntu ARM64, and in Debug on emulated Ubuntu x86-64. Across 153 executions there were zero failures, skips, or reported sanitizer findings. A separate native Debug cleanup audit passed and verified fixture removal and preservation of an unrelated sentinel. Default builds and CI registration still exclude the opt-in suite. The approved million-operation evidence retains its earlier source identity.

The runs verified preservation of acknowledged writes, absence of partially applied batches, replay ordering, committed sequence, byte preservation on rejected open and repair, and successful append followed by strict reopen. Worker events confirmed actual WAL sync results independently of the request. Physical power-loss durability and runtime coverage of forced cleanup-error paths remain unverified. The process-crash evidence is ready for M1.6.4 technical review. Final M1 approval remains open. [Runtime results and traceability](m1-acceptance-report.md#m164--process-crash-runtime-verification)

## M1.6.5 · Final verification and publication preparation

| Phase | Delivered |
| --- | --- |
| M0 | C++17/CMake/Ninja project, pinned test dependencies, build/test presets, sanitizer CI and smoke test. |
| M1.0 | Checked sequence arithmetic, exclusive single-WAL recovery, prepare-before-I/O publication, ownership and strong-sync contracts. |
| M1.1 | Borrowed binary Slice, owned Status, bounded encodings and guarded CRC32C acceleration. |
| M1.2 | Aligned arena ownership, ordered internal keys and checked sequence reservation. |
| M1.3 | Single-writer skip list, immutable records and versioned MemTable reads with acquire/release publication. |
| M1.4 | Bounded owning WriteBatch, POSIX and memory Env, WAL encoding, validation and conservative repair. |
| M1.5 | Exclusive DB Open, RAII ownership, public point operations, staged atomic batches and one committed watermark. |
| M1.6 | Independent differential oracle, four million-call Release runs, corrected ordinary matrix and opt-in process-crash acceptance. |

The owner-approved strict macOS sync, logical batch limits and conservative tail recovery are reflected in the final architecture and format documentation. Earlier work corrected the competing lock-creation race, hardened decode and preparation failure paths, and strengthened the crash oracle with observed sync results and byte-level assertions. The final phase made documentation changes only. It verified the corrected 74-file build inputs and ran 504 ordinary executions in four fresh native macOS ARM64 builds. All passed without skips or reported sanitizer findings. The separate approved ordinary and process-crash matrices contain 1,287 passing executions across nine configurations. The final README example compiled and recovered both expected values and a deletion on a real local database. The million-operation runs remain attached to the previous 71-file snapshot and used non-sync generated writes.

The §10 M1 gates have evidence. Recommend repository-owner approval and publication after hosted CI on the proposed commit. Forced cleanup failures, exceptional timeout and disconnect, and full fault-model testing remain open for M4. Physical power-loss durability remains unverified. The worktree has no staged changes. Commit, push, merge, and tagging are owner steps. [Final M1 acceptance report](m1-acceptance-report.md)

### Proposed M1 publication checklist

1. Review the complete diff and the untracked source, tests, and documentation listed in the candidate manifest. Verify the 74-file input hash and final publication manifest. Keep local logs, build outputs, temporary database files, and the backup stash out of the commit.
2. Stage the reviewed files explicitly and run `git diff --cached --check`. Suggested commit message is `test: finalize M1 database reliability acceptance`.
3. Commit and push `milestone/m1` when approved. Review the published diff and confirm the eight ordinary GitHub Actions jobs pass on that commit.
4. Review the merge against `main` and confirm the original specification and M0 tag still match. Merge and tag `m1` only after owner approval. Verify the resulting commit, tag and CI status. Keep M2 on its own authorized branch and phase.

### Proposed M2 implementation order

This M1 handoff records the initial plan. The [accepted M2.0 phase gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) govern implementation.

The M2 acceptance gates are reopen persistence after flush, successful verification by `sst_dump`, and differential testing with Reopen. The following order follows §§4.5, 4.6, 4.7, 4.9, and 10. [M2 specification](../PROJECT_A_LSM_KV_SPEC.md#10-milestones-acceptance-criteria-per-milestone)

1. **Set the byte-format contracts and build the block layer.** Pin the restart-entry, restart-array, trailer checksum, compression type, separator, and BlockHandle encodings. Pin the 48-byte footer, magic, padding and absent-filter representation before writing files. M2 needs the table format and a filter-slot decision. Bloom work is scheduled for M3. Implement `BlockBuilder` and `Block` with bounded canonical decoding and seek support. Test exact bytes, round trips, restart seeks, malformed offsets, checksum failures, and truncated trailers.
2. **Build and verify standalone SSTables.** Implement `TableBuilder`, `Table`, indexed point reads and internal table traversal over sorted internal keys. Keep versions and tombstones. Validate file extents, non-overlapping regions and separator ordering. Implement `sst_dump` using the verified format reader. Test size boundaries, corruption, cross-block seeks, sorted inputs, and command exit status before the DB depends on table reads.
3. **Build metadata and durable file installation independently.** Define tagged `VersionEdit` entries and immutable Version ownership for live L0 files, file ranges, WAL number, next file number, and last sequence. Use the WAL framing for MANIFEST. Verify sync of new data files and directory entries before metadata can reference them. Publish a new MANIFEST before atomically installing CURRENT through a synced temporary file, rename, and directory sync. Test truncated edits, invalid metadata, missing referenced files, and each write, sync, and rename failure. Preserve previous viable roots until the replacement is durable.
4. **Introduce recovery and read integration.** Prefer CURRENT/MANIFEST for M2 and recognize only the exact M1 layout for migration. Preserve the legacy WAL and sequence while installing initial metadata, with file numbers advanced past referenced files. Replay required WALs with explicit sequence rules for covered and live records. Resolve reads across active MemTable, immutable MemTable and overlapping L0 newest-first while honoring the captured sequence and tombstones. Introduce lifetime pins for tables, Versions, and files before racing readers with installs. Test migration, repeated reopen, read precedence, tombstone retention, and failed metadata publication.
5. **Add flush, WAL rotation, and backpressure.** On threshold, arrange a durably named replacement WAL and active MemTable, freeze the old table, and let a single background worker write all frozen versions to L0. Define how old and new WALs are discoverable during rotation before acknowledging writes against the new log. Publish a durable VersionEdit for the output and replay boundary before releasing the immutable table or retiring its covered WAL. Protect readers that still pin prior state. Stall writers when a second table fills while one immutable table is pending. Test sync and write failures at every publication boundary, reopen across rotation, stalled writer wakeup, shutdown, and deferred deletion.
6. **Run M2 acceptance.** Verify database state after flush and reopen, use `sst_dump` to verify the persisted SSTables, and extend the independent differential stream to exercise flush and Reopen with data split across live and persisted sources. Include corruption, regression, sanitizer, and memory-budget evidence. Compaction and public snapshots remain later milestones.

M2 must evolve the M1 single-file namespace check, mandatory replay from sequence one, one-table lifetime, and never-retire-WAL assumptions. It should retain prepared non-failing publication, one captured read watermark, conservative corruption treatment, exclusive ownership, and the existing sync policy. The precise multi-WAL replay and CURRENT installation rules need design review before implementation.

## M2.0 · Architecture and specification

### Baseline verification

The clean local `main`, tracked `origin/main`, published `refs/heads/main`, and peeled `m1` all resolved to `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. The annotated `m1` tag object was `19437f9daddca420229d8472183b68be0f25391b` locally and on origin. Neither the local nor published refs had a `milestone/m2` branch before this work. Created local `milestone/m2` at verified `main`. The repository-local author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. The `m0` and `m1` refs and the backup stash at `4e64da91b3105b0c1251c5de15639286061d4a80` retain their starting IDs. All eight jobs for the published merge completed successfully on the macOS and Ubuntu workflow matrix. [Published M1 CI run](https://github.com/shrankhalalala/lsmkv/actions/runs/49145072035)

### Fresh regression results

Native macOS 27.2.1 ARM64, Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2. The ordinary suites each ran 98 unit, 18 integration, eight reference model and two seeded differential cases. The four local preset runs and the separate Debug process-crash suite had zero failures and skips, with no reported sanitizer findings. Hosted Linux results above were inspected separately.

| Suite | Passed | CTest wall time |
| --- | ---: | ---: |
| Debug | 126 | 6.08 s |
| Release | 126 | 2.74 s |
| ASan + UBSan | 126 | 15.31 s |
| TSan | 126 | 39.70 s |
| Debug opt-in process crash | 17 | 2.05 s |

Two direct Release differential runs each passed one million generated API calls and five reopens. All generated writes used `sync=false`. The driver reported these durations and process peak RSS while the two runs were executed concurrently. Values represent regression evidence, with no comparison between seeds or to earlier timings. An initial run of seed 1103 reached its full successful workload summary, but the macOS `/usr/bin/time -l` wrapper returned an error reading `kern.clockrate` inside the sandbox. The direct rerun exited successfully and supplies the figures below.

| Seed | API calls | Mutations | Final WAL bytes | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1103 | 1,000,000 | 1,252,409 | 44,232,621 | 11.2952 s | 233,947,136 |
| 84589 | 1,000,000 | 1,250,995 | 44,225,994 | 11.2446 s | 233,717,760 |

Commands used from the repository root follow. Ensure Ninja is on PATH. Clean rebuilds used the local CMake dependency source trees for the pinned GoogleTest and Google Benchmark inputs. CMake reported the benchmark source override as unused on non-Release configurations. Logs are under the corresponding ignored build directories.

```sh
git ls-remote origin refs/heads/main refs/heads/milestone/m2 refs/tags/m1 'refs/tags/m1^{}'
git rev-list --left-right --count main...origin/main
git switch -c milestone/m2 main
for preset in debug release asan-ubsan tsan; do
  out="build/$preset/m20-baseline"
  cmake --preset "$preset" --fresh -DLSMKV_ENABLE_CRASH_TESTS=OFF \
    -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src" \
    -DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src" \
    > "$out-configure.log" 2>&1 &&
  cmake --build --preset "$preset" --clean-first > "$out-build.log" 2>&1 &&
  ctest --preset "$preset" -j1 > "$out-ctest.log" 2>&1 || exit
done
cmake --preset debug -B build/m20-crash -DLSMKV_ENABLE_CRASH_TESTS=ON \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src" \
  > build/m20-crash-configure.log 2>&1
cmake --build build/m20-crash --parallel 2 > build/m20-crash-build.log 2>&1
ctest --test-dir build/m20-crash -L crash -j1 --output-on-failure > build/m20-crash-ctest.log 2>&1
build/release/tests/lsmkv_differential --tier 1m --seed 1103 > build/release/m20-baseline-million-1103-direct.log 2>&1
build/release/tests/lsmkv_differential --tier 1m --seed 84589 > build/release/m20-baseline-million-84589.log 2>&1
git diff --check
git diff --exit-code m1 -- PROJECT_A_LSM_KV_SPEC.md include src tests tools CMakeLists.txt CMakePresets.json .github/workflows
```

### Initial specification and review handoff

The M1 implementation supplies the comparator, checked sequence ranges, prepared atomic publication, generic WAL framing, three-way MemTable lookup and file barriers. M2 must add pinned state, seeded multi-WAL replay, durable file publication and manifest-aware namespace validation. The initial review covered the proposed SSTable and manifest encodings, flush and recovery states, crash matrix and phase gates. At that point, open decisions included M1 adoption without M1-reader downgrade after publication, the inherited LOCK-only failure policy, Bloom sequencing and the stated format bounds and verification policies. M2.1 awaits authorization. [Storage design](m2-storage-spec.md) · [Wire formats](file_formats.md#m2-formats) · [Design decisions](design.md#m20-decisions)

### Independent assessment

Verified the original logs, eight published CI jobs and repository refs against the M1 merge during the review. Traced metadata writeback, root selection, migration, read ordering, waiter progress and resource limits. The original verdict was **REJECTED** for the first publication protocol. The first review required checksummed root selection, an explicit committed manifest extent and a decision on the durable active-WAL boundary. The review records the candidate protocol and required crash matrix. Documentation corrections clarify bootstrap, format bounds, ownership and phase gating. M2.1 remained outside the review scope. [Independent M2.0 assessment](m2-architecture-review.md)

### Owner-authorized remediation and final reassessment

**ACCEPTED at the specification level.** The owner approved checksummed CURRENT, committed manifest extents, a durable active WAL endpoint, additional barriers, strict legacy adoption and fail-closed recovery of required data. The final protocol adds a checksummed settled guard to detect an older but checksum-valid CURRENT. An acknowledged synced batch follows WAL Sync, CURRENT replacement and directory sync, guard replacement and directory sync, and one in-memory watermark publication. A failed sync can have taken effect, so uncertainty stops mutation until Open. Legacy adoption performs no repair; the offline copy procedure handles suspicious WAL tails.

The reassessment closes all original critical and high findings at the specification level, records all ten finding dispositions, and attaches a detailed crash matrix and phase tests. The expected cost is four extra sync barriers and 136 logical metadata payload bytes per synced batch. This is operation accounting, with runtime and filesystem amplification reserved for measurement. Physical power loss and coherent rollback of both metadata files remain explicit model limitations.

Remediation verification includes standalone golden-record byte and CRC checks, rejection of 1,088 individual bit flips, and a finite check of 16 reachable publication/acknowledgement states. Also verified document links, whitespace, and source/ref equivalence against M1. M1 runtime evidence remains the earlier baseline. The owner accepted this specification and authorized closure with a local documentation checkpoint on `milestone/m2`. M2.1 awaits explicit owner authorization. [Final assessment](m2-architecture-review.md) · [Storage contracts](m2-storage-spec.md) · [Wire formats](file_formats.md#m2-formats)

## M2.1 · Data block codec and restart seeks

Started from clean `milestone/m2` at accepted M2.0 checkpoint `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d`. Verified the local author and the M0/M1 tags and backup stash. The implementation reuses M1's internal-key validator and comparator, canonical fixed and variable-width codecs, CRC32C, Slice and Status. The wire format and project specification are unchanged.

### Interfaces and scope

- `src/table/block_builder.{h,cc}` owns one data payload under construction. `Add` validates comparator order, value type, restart state, and the size of the eventual trailer before changing the entry stream. `Finish` consumes the builder and replaces the caller's output only on success.
- `src/table/block.{h,cc}` validates a borrowed immutable payload via `Block::Open`. `BlockCursor` supports First, Seek, Next, Valid and status. Seek binary-searches in-place restart keys, then walks to the lower bound. The cursor owns its reconstructed key and borrows its value. Normal EOF stays OK and invalidates the position. A failed Open preserves the previous output.
- `src/table/block_format.{h,cc}` handles canonical BlockHandle bytes and the standalone five-byte trailer. The trailer verifies masked CRC32C over payload then compression type before reporting an unsupported type. No table framing or index block implementation is part of this phase.
- `tests/unit/block_test.cc` adds 13 GoogleTest cases. The root and test CMake files register the sources and use the existing library/test instrumentation. Format and ownership notes are in [file formats](file_formats.md#sstable-v1-layout) and [design decisions](design.md#m21-block-ownership-and-validation).

### Acceptance matrix

| M2.1 criterion | Evidence |
| --- | --- |
| Golden bytes and independent decoding | Literal 19-byte minimum payload, binary history payload with two restarts, independently encoded 127/128 length transitions, long shared-prefix varint, handles, and exact five-byte CRC trailer. Golden blocks are checked against builder output and decoded independently. |
| Comparator order, binary values, versions and tombstones | Preserved min/max sequences, zero bytes, empty values and tombstones. Duplicate or out-of-order input, unsupported record types and nonempty tombstones are rejected. |
| Seek and traversal | The golden history tests cover exact and missing keys, before/after boundaries, repeated seeks, a real restart, variable restart spacing, long prefixes, deletion versions and a sequence-zero seek. Randomized lower bounds use a reference sorted vector and the M1 comparator. |
| Checked format and allocation limits | Exact 65 MiB block payload with a 64 MiB value and max internal key. Excess input is rejected. The decoder checks restart geometry, canonical integer encodings, framing, reconstructed key lengths, type and ordering. Tests include 30 malformed fixtures, all 19 strict prefix cuts of the minimum block, and an excessive 65,536-entry restart span both at EOF and before another restart. |
| Failure and status behavior | A failed Add leaves earlier entries buildable. Failed Finish, handle decode and Open preserve their outputs. The trailer distinguishes corrupt bytes from a checksummed unsupported codec. |
| Seeded comparison and mutation | Seeds 1103, 84589 and 0x67B2 cover 72 datasets across six restart intervals, 6,912 inserted and traversed entries, 9,216 reference seeks, and 768 mutation cases. The mutations include 384 payload bit flips tested against the original trailer and 384 truncations. Structurally valid changed payloads are traversed and checked. |

The block reader intentionally does not own or copy the payload. Callers must retain immutable bytes while any block or cursor uses them. Structural validity alone does not detect mutations that produce different legal data. The standalone trailer check covers that case when metadata supplies a checksum. M2.2 will own file placement, checking handles against file geometry and coupling CRC verification to reads. No benchmark or physical power-loss result is claimed.

### Verification results

Native macOS ARM64 27.2.1 with Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2. Each run included all 126 ordinary M1 cases, all 13 M2.1 cases and the 17 opt-in M1 process-crash cases. There were no skips, compiler warnings or sanitizer findings. Clang static analysis returned zero diagnostics in all three new translation units. Linux was not run.

| Preset | Passed | Failed | Skipped | CTest wall time |
| --- | ---: | ---: | ---: | ---: |
| Debug | 156 | 0 | 0 | 6.69 s |
| Release | 156 | 0 | 0 | 3.35 s |
| ASan + UBSan | 156 | 0 | 0 | 16.63 s |
| TSan | 156 | 0 | 0 | 45.54 s |

The Release M1 differential driver passed two one-million-call runs with five reopens each. Seed 1103 took 10.7002 s with 233,865,216 bytes peak RSS. Seed 84589 took 11.5365 s with 233,652,224 bytes peak RSS. Separate runs of the exact-cap block case used 262,520,832 bytes peak RSS under ASan+UBSan and 281,460,736 bytes under TSan, from macOS `RUSAGE_CHILDREN.ru_maxrss`. The differential driver measures the existing M1 API path. Neither timing measures M2 SSTable I/O.

The following commands ran from the repository root with Ninja on PATH and the pinned dependency source trees already available under `build/`.

```sh
for preset in debug release asan-ubsan tsan; do
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [ "$preset" = release ]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" "${args[@]}" > "build/$preset/m21-configure.log" 2>&1
  cmake --build --preset "$preset" > "build/$preset/m21-build.log" 2>&1
  ctest --preset "$preset" -j1 > "build/$preset/m21-ctest.log" 2>&1
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed" > "build/release/m21-million-$seed.log" 2>&1
done
for preset in asan-ubsan tsan; do
  python3 - "$preset" <<'PY'
import resource, subprocess, sys
preset = sys.argv[1]
subprocess.run([f"build/{preset}/tests/lsmkv_unit_tests", "--gtest_filter=DataBlockTest.MaximumKeyValueAndExactBlockCap"], check=True)
print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
PY
done
clang-format --dry-run --Werror src/table/block*.h src/table/block*.cc tests/unit/block_test.cc
for source in src/table/block.cc src/table/block_builder.cc src/table/block_format.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc "$source" -o "build/debug/m21-$(basename "$source" .cc).plist"
done
git diff --check
```

No wire or architectural deviations were identified. The phase implements standalone data blocks and codecs, with the M1 database path unchanged. **Implementation handoff verdict — READY FOR INDEPENDENT ASSESSMENT.** At handoff the changes were uncommitted on `milestone/m2`.

### Independent assessment and closure

**ACCEPTED.** The assessment reproduced and corrected a moved-cursor validity defect, repeated work over long compressed prefixes, and a GCC warning in the mutation test. Three targeted tests bring the M2.1 total to 16. The wire format and M1 behavior remain intact. All ten independent macOS and Linux configurations passed 159 tests each, including the complete opt-in process-crash suite, with zero failures, skips or sanitizer findings. The six additional Release differential runs passed one million calls and five reopens each. Emulated x86-64 sanitizer presets and native x86-64 were not exercised and are outside the M2.1 gate. [Findings, acceptance matrix, commands and exact results](m2-1-assessment.md)

The local checkpoint is authorized by the accepted assessment. M2.2 awaits explicit authorization.

## M2.2 · Standalone SSTable construction and reading

Started from clean `milestone/m2` at accepted M2.1 checkpoint `854ff4e0465784c50df7e06f646de33be08cbb00`, with the verified local author and unchanged M0/M1 tags and stash. The [M2.0 contract](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) and [accepted wire format](file_formats.md#sstable-v1-layout) remain authoritative.

`src/table/table_builder.{h,cc}` streams finalized data blocks to a borrowed exclusive append handle and finishes with a checked index and footer. Add distinguishes accepted input, capacity rollover with unconsumed input, and terminal error. Finish reports file size, entry count, block count, key and sequence bounds. The caller owns sync, close and cleanup, including partial files. `src/table/table.{h,cc}` owns a random-access handle and eagerly validates footer, index, checksum and file geometry. Its forward cursor pins the table, owns one stable data buffer and supports repeated lower-bound seeks. `InternalGet` distinguishes absence, a tombstone, and a value including an empty value within this one table. `Verify` reads every block and computes actual extrema and counts. The raw footer and extent helpers are in `src/table/table_format.{h,cc}`.

The M2.1 block codecs and builder now support the index role and nonmutating size projections while retaining the M2.1 cursor and dense-prefix fixes. `tests/unit/table_test.cc` adds 14 tests using literal golden bytes, an independent binary fixture encoder and CRC, Env and instrumented I/O doubles. The two CMake source lists register the implementation and tests. Design and format updates record ownership and validation scope. Database publication, the M1 API path and the project specification are unchanged.

### Acceptance matrix

| M2.2 gate | Evidence |
| --- | --- |
| Streaming standalone builder, exact wire bytes | Literal published 98-byte golden and independently framed multiblock golden both match writer and reader. Fixtures cover the filter sentinel, footer masking and magic, canonical handles and restart blocks. |
| Target size, oversized valid entry, file and index bounds | Exact normal target, just below it, max key and 64 MiB value, exact 256 MiB file, and 16 MiB index-cap rollover. The file-cap test counts writes without retaining the table. The pending entry is retried in a new table. Empty, duplicate, out-of-order and repeated finalization cases return errors. |
| Index boundaries and standalone ordering | Exact or shortened separators follow the accepted rule. Tests exercise a legal unshortened separator, the shortened-key gap, split history and tombstones, sparse sequence sets, binary keys, and min/max sequences. The reader preserves historical entries and returns ordered lower bounds. |
| Eager metadata and lazy block verification | Footer, magic, version, padding, trailers, handle decoding, numeric overflow, contiguity, extents and index order are checked. Open reads footer and index. A positioned seek in the three-block counting fixture reads one data block, and a seek after the final boundary reads none. Traversal and Verify surface later-block failures and cross-block ordering defects. |
| Error handling and ownership | The Env test reopens a table and keeps a cursor valid after the reader handle is released. A moved-from cursor is invalid. Test doubles inject size, append and read failures, including short reads and an incorrect successful short append. Finish detects the incomplete output extent. File sync and partial cleanup remain caller responsibilities. |
| Independent ordered reference and mutated files | Seeds 2203, 48271 and 0xBAD5. Across four block targets, 36 tables, 3,456 traversed entries, 4,608 reference seeks and 432 single-bit file changes per configuration. Invalid metadata and data are rejected at Open or Verify, depending on which bytes were touched. |

### Resource and read-cost observations

A native Release probe used the POSIX Env, 48-byte binary user keys with eight versions each, 128-byte values, default 4 KiB blocks, and an isolated temporary file per size. Construction includes Finish and close. Open and reads used a counting random-access handle. Each scan checked its entry count and 2,000 exact seeks checked the returned key. These are single local sanity observations with warm filesystem cache and no durability sync.

| Entries | File bytes | Data blocks | Build ms | Open reads / bytes | Exact-seek reads / ms | Scan reads / ms | Process peak RSS bytes |
| ---: | ---: | ---: | ---: | --- | --- | --- | ---: |
| 8,192 | 1,179,799 | 293 | 12.43 | 2 / 6,004 | 2,000 / 7.90 | 293 / 1.01 | 1,966,080 |
| 65,536 | 9,439,581 | 2,341 | 54.38 | 2 / 49,190 | 2,000 / 7.36 | 2,341 / 8.03 | 2,097,152 |

Open read only the footer and framed index, with index bytes growing alongside block count. Exact seeks loaded one data block each, and traversal loaded each block once. Memory depends on the index, active cursor buffers, output buffers and entry sizes. The isolated maximum-entry round trip used 382,255,104 bytes peak RSS under ASan+UBSan and 287,080,448 under TSan. The 256 MiB byte-counting rollover case used 204,652,544 bytes under Release. RSS is macOS `RUSAGE_CHILDREN.ru_maxrss`, measured in a fresh process for each case. The probe source and log are in the ignored `build/release/m22-probe.cc` and `build/release/m22-probe.log`.

### Verification commands

Native runs used macOS ARM64 27.2.1, Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2. Commands ran from the repository root with Ninja on PATH and the existing pinned dependency sources.

```sh
for preset in debug release asan-ubsan tsan; do
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [ "$preset" = release ]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" "${args[@]}" > "build/$preset/m22-configure.log" 2>&1
  cmake --build --preset "$preset" > "build/$preset/m22-build.log" 2>&1
  ctest --preset "$preset" -j1 > "build/$preset/m22-ctest.log" 2>&1
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed" > "build/release/m22-million-$seed.log" 2>&1
done
clang-format --dry-run --Werror src/table/*.cc src/table/*.h tests/unit/table_test.cc
for source in src/table/block.cc src/table/block_builder.cc src/table/table.cc src/table/table_builder.cc src/table/table_format.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc "$source" -o "build/debug/m22-$(basename "$source" .cc).plist"
done
xcrun clang++ -std=c++17 -O2 -Iinclude -Isrc build/release/m22-probe.cc build/release/liblsmkv.a -o build/release/m22-probe
for n in 8192 65536; do
  python3 - "$n" <<'PY'
import resource, subprocess, sys, tempfile
from pathlib import Path
with tempfile.TemporaryDirectory(prefix="lsmkv-m22-") as path:
    subprocess.run(["build/release/m22-probe", sys.argv[1], str(Path(path)/"probe.sst")], check=True)
print("rss_bytes", resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
PY
done
git diff --check
```

The Linux builds used existing Docker Desktop verification environments with read-only source mounts. Ubuntu 24.04.5 had CMake 3.28.3, Ninja 1.11.1, GCC 13.3.0 for ordinary builds and Clang 18.1.3 for ARM64 sanitizers. Run the script below with `docker exec lsmkv-m16-arm64 bash -ec '<script>' bash debug release asan-ubsan tsan` and `docker exec lsmkv-m16-amd64 bash -ec '<script>' bash debug release`.

```bash
set -eu
workspace=$(mktemp -d /tmp/lsmkv-m22.XXXXXX)
cd "$workspace"
cp -R /source/CMakeLists.txt /source/CMakePresets.json /source/include /source/src /source/tests .
for input in CMakeLists.txt CMakePresets.json include src tests; do diff -qr "$input" "/source/$input"; done
for preset in "$@"; do
  unset CC CXX
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  case "$preset" in
    release) args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src) ;;
    asan-ubsan|tsan) export CC=clang-18 CXX=clang++-18 ;;
  esac
  mkdir -p "build/$preset"
  cmake --preset "$preset" "${args[@]}" > "build/$preset/m22-configure.log" 2>&1
  cmake --build --preset "$preset" > "build/$preset/m22-build.log" 2>&1
  ctest --preset "$preset" -j1 > "build/$preset/m22-ctest.log" 2>&1
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed" > "build/release/m22-million-$seed.log" 2>&1
done
for input in CMakeLists.txt CMakePresets.json include src tests; do diff -qr "$input" "/source/$input"; done
```

### Regression results and handoff

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 173 | 0 | 0 | 7.57 s |
| Native macOS ARM64 | Release | 173 | 0 | 0 | 3.59 s |
| Native macOS ARM64 | ASan + UBSan | 173 | 0 | 0 | 23.37 s |
| Native macOS ARM64 | TSan | 173 | 0 | 0 | 62.78 s |
| Ubuntu ARM64, Docker VM | Debug | 173 | 0 | 0 | 4.40 s |
| Ubuntu ARM64, Docker VM | Release | 173 | 0 | 0 | 1.19 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 173 | 0 | 0 | 14.21 s |
| Ubuntu ARM64, Docker VM | TSan | 173 | 0 | 0 | 28.29 s |
| Ubuntu x86-64, emulated in Docker VM | Debug | 173 | 0 | 0 | 18.09 s |
| Ubuntu x86-64, emulated in Docker VM | Release | 173 | 0 | 0 | 7.02 s |

Each configuration ran 126 ordinary M1 tests, 17 opt-in M1 process-crash tests, 16 M2.1 tests and 14 M2.2 tests. All 1,730 executions passed with zero reported sanitizer findings or build warnings. Clang static analysis reported zero diagnostics in the five checked translation units. Native Linux x86-64 and emulated x86-64 sanitizer presets were not exercised.

| Release differential environment | Seed | API calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 11.8736 s | 233,799,680 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 14.2728 s | 233,439,232 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 12.0575 s | 243,331,072 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 11.3893 s | 243,081,216 |
| Ubuntu x86-64, emulated in Docker VM | 1103 | 1,000,000 | 5 | 12.8137 s | 247,320,576 |
| Ubuntu x86-64, emulated in Docker VM | 84589 | 1,000,000 | 5 | 12.2837 s | 247,205,888 |

No wire or architectural deviations were identified. Table Open intentionally leaves unread data blocks unverified. Use full Verify for whole-file validation. The accepted durability barriers for database publication are outside the standalone writer. **Implementation handoff verdict — READY FOR INDEPENDENT ASSESSMENT.** At handoff the changes were uncommitted on `milestone/m2`.


### Independent assessment and closure

**ACCEPTED.** Independent review fixed oversized cursor buffer retention and a stale position after seeking with an unassigned internal key. Five targeted tests bring M2.2 to 19 cases. Verified the published golden table, independently checksummed structural failures, the specified lazy validation boundary, repeated Verify, checked I/O and cross-block history. The wire format, M1 path and public API remain intact. All ten independent configurations passed 178 tests each, including the 17 opt-in process-crash cases, with zero failures, skips or sanitizer findings. Six Release differential runs each passed one million calls and five reopens. [Findings, acceptance matrix, I/O measurements and commands](m2-2-assessment.md)

The accepted assessment authorizes the local checkpoint. M2.3 awaits explicit authorization.

## M2.3 — Standalone SSTable verification utility

Implementation started from clean branch `milestone/m2` at the accepted M2.2 checkpoint `c0e282670f0c12ce30f0aa2727e2a67b8ec8d2ef`. Its ancestry includes M2.1 `854ff4e0465784c50df7e06f646de33be08cbb00`, M2.0 `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d`, and M1 `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. The repository-local author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>.

The root build adds a standalone C++17 `sst_dump` target linked to the existing library and build options. The command opens a single file through the production Env, calls `Table::Verify`, and emits the complete version 1 summary after verification. The table and its read descriptor are owned by the reader and released by RAII on success and error. The command reuses the accepted reader's resident index and per-block traversal, so the working set depends on the index and largest visited block. Key formatting uses a 512-byte stack buffer. There are no deviations from the accepted M2.3 gate. [Accepted gate](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [Operator guide](sst-dump.md)

### Acceptance evidence

| Gate | Evidence |
| --- | --- |
| Standalone, shared reader | `sst_dump --verify FILE` calls `Table::Open` and `Table::Verify`. The CLI relies on the existing format and public API. |
| Full verification before status 0 | The executable rejects a damaged later block and checksum-valid index inconsistencies. Shallow Open and indexed lookup intentionally validate only the structures they read. |
| Verified summary | The published 98-byte fixture checks the exact stdout. A separate two-block fixture checks multi-block summaries. Sequence extrema and boundary records retain historical versions and tombstones. |
| Binary safety | Lowercase `0x`-prefixed hexadecimal encodes the entire boundary key. Tests cover empty keys and values, control bytes, non-UTF-8, a 64 KiB key, and a 64 MiB binary value. The summary omits value bytes. Error paths escape control bytes, quotes and backslashes. |
| Streams and status | Help writes syntax to stdout. Usage errors return 2 with syntax on stderr. Missing, permission-denied, non-regular, truncated, corrupt and unsupported inputs return 1 with diagnostics and empty stdout. Closed output pipes return 1, and Linux `/dev/full` exercises write failure. |
| Corruption | Deterministic fixtures exercise framing, footer, CRCs, block extents, malformed records, cross-block order, wrong separators and a future format version. The published fixture is independent of the builder. |
| Read-only | Repeated success and failure tests compare file bytes and directory entries. The tool opens a read-only descriptor and has no DB handle or DB lock. Ordinary access-time updates are possible. |
| Resource and scope | The native large-file probe checks complete output and measures peak RSS. The seven subprocess tests and the regression matrix exercise the existing reader, M1 engine and process-crash suite. |

Version 1 requires a nonempty table. The zero-byte fixture is rejected as corruption. Verification expects a stable SSTable and cannot authenticate a structurally valid, checksummed replacement. The accepted table reader's lazy-lookup boundary is documented in the operator guide. The permission-denial assertion runs as a non-root user on macOS and is bypassed in the root-run Linux containers. Linux x86-64 runs use emulation, with sanitizer coverage provided by the ARM64 environments.

### Resource probe

The Release builder generated a 69,938,474-byte table with 773 data blocks and 4,097 records. It contains 4,096 versions of a 192-byte user key, including a tombstone every 17 sequences, and a record with a 64 KiB key and a 64 MiB binary value. A fresh Python process per preset timed `build/<preset>/sst_dump --verify "$fixture"` and measured the child's peak RSS with `resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss` on macOS. Each run emitted 131,715 bytes of stdout, preserved the input SHA-256, returned 0 and produced empty stderr. These timings are local observations.

| Native macOS ARM64 preset | Peak RSS bytes | Elapsed |
| --- | ---: | ---: |
| Debug | 69,451,776 | 0.133 s |
| Release | 69,517,312 | 0.043 s |
| ASan + UBSan | 95,436,800 | 0.641 s |

### Regression commands

The native matrix ran on macOS ARM64 with Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2. Ninja was on `PATH` and FetchContent used the existing dependency checkouts. The standalone-target build and focused executable suite used `cmake --build --preset debug --target sst_dump` and `ctest --preset debug -R '^SstDumpTest\\.' --output-on-failure`. The full native run used the following commands.

```bash
for preset in debug release asan-ubsan tsan; do
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$PWD/build/debug/_deps/googletest-src")
  if [ "$preset" = release ]; then
    args+=("-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" "${args[@]}"
  cmake --build --preset "$preset"
  ctest --preset "$preset" -j1
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed"
done
clang-format --dry-run --Werror tools/sst_dump.cc tests/integration/sst_dump_test.cc
xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc tools/sst_dump.cc -o build/debug/m23-sst-dump.plist
git diff --check
```

The Linux builds ran in existing Ubuntu 24.04.5 containers with CMake 3.28.3, Ninja 1.11.1 and a read-only `/source` mount. GCC 13.3.0 built the ordinary presets. Clang 18 built the ARM64 sanitizer presets. Run the following script with `docker exec lsmkv-m16-arm64 bash -ec '<script>' bash debug release asan-ubsan tsan` or `docker exec lsmkv-m16-amd64 bash -ec '<script>' bash debug release`.

```bash
set -eu
workspace=$(mktemp -d /tmp/lsmkv-m23.XXXXXX)
cd "$workspace"
cp -R /source/CMakeLists.txt /source/CMakePresets.json /source/include /source/src /source/tests /source/tools .
for input in CMakeLists.txt CMakePresets.json include src tests tools; do diff -qr "$input" "/source/$input"; done
for preset in "$@"; do
  unset CC CXX
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  case "$preset" in
    release) args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src) ;;
    asan-ubsan|tsan) export CC=clang-18 CXX=clang++-18 ;;
  esac
  cmake --preset "$preset" "${args[@]}"
  cmake --build --preset "$preset"
  ctest --preset "$preset" -j1
done
status=0
build/release/sst_dump --help >/dev/full 2>build/release/m23-full.log || status=$?
test "$status" -eq 1
grep -F 'failed to write standard output' build/release/m23-full.log
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed"
done
for input in CMakeLists.txt CMakePresets.json include src tests tools; do diff -qr "$input" "/source/$input"; done
```

### Regression results and handoff

| Environment | Debug | Release | ASan + UBSan | TSan |
| --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 7.60 s | 3.79 s | 26.25 s | 66.51 s |
| Ubuntu ARM64, Docker VM | 4.70 s | 1.22 s | 16.01 s | 36.59 s |
| Ubuntu x86-64, emulated in Docker VM | 21.52 s | 8.28 s | — | — |

Each reported CTest run passed 185 tests, including seven CLI tests, 17 opt-in process-crash tests, and the 10,000-call differential workloads with seeds 1103 and 84589. These fresh runs totaled 1,850 passes, with zero failures, skips, sanitizer findings or compiler warnings. ClangFormat, Clang static analysis and the whitespace check passed.

| Release differential environment | Seed | API calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 14.8227 s | 233,701,376 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 14.2388 s | 233,619,456 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 13.8933 s | 243,326,976 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 12.1876 s | 243,081,216 |
| Ubuntu x86-64, emulated in Docker VM | 1103 | 1,000,000 | 5 | 13.2308 s | 247,320,576 |
| Ubuntu x86-64, emulated in Docker VM | 84589 | 1,000,000 | 5 | 12.3148 s | 247,205,888 |

**Implementation handoff verdict — READY FOR INDEPENDENT ASSESSMENT.** Seven M2.3 files remain unstaged on `milestone/m2`. The accepted checkpoints, M0/M1 tags and stash were verified at their starting object IDs.

### Independent assessment and closure

**ACCEPTED.** The independent review documented the stable-file boundary, added exact executable coverage for interior sequence extrema across blocks, and bounded the CLI CTest cases to 30 seconds. The CLI and accepted production reader required no fixes. Ten fresh configurations passed 186 tests each, including eight CLI tests and 17 opt-in process-crash tests, with zero failures, skips, compiler warnings or sanitizer findings. Six additional Release differential runs each completed one million calls and five reopens. The assessment verified partial and failed stdout writes, permission denial under non-root users, filesystem error propagation and input preservation. The published wire format, public API and M1 database path are preserved. M2.4 awaits explicit authorization. [Independent assessment, exact commands and results](m2-3-assessment.md)

## M2.4 · Version metadata and durable publication

M2.4 started from clean `milestone/m2` at accepted M2.3 `77a88722e209556f37ccad7f9bc22b49059c372c`. The private metadata layer now implements canonical names, checked allocation floors, immutable Versions, all seven MANIFEST record types, committed-prefix replay, and the two checksummed 68-byte root envelopes. The publisher checks the exact append extent and installs the prepared Version only after both prescribed root replacement barriers. A failed publication latches its error and preserves the previous pin and on-disk evidence for recovery. A rooted reopen requires a fresh snapshot before admitting live edits.

Sixteen metadata tests cover manual golden fixtures, all 1,088 single-bit root/guard changes, committed and unpublished bytes, stale metadata, ID exhaustion, real POSIX metadata barriers and injected failures. The recording tests exercise 72 before/after failures and two short/zero-success write cases per configuration. The public DB path still uses M1. Durable WAL metadata is represented and checked, with WAL contents, adoption, flush orchestration, and integrated crash qualification scheduled for later phases. Coherent rollback of the root and guard remains outside the independently detectable failure model. [Interfaces, acceptance matrix, crash-scenario mapping and verification commands](m2-4-implementation.md)

**READY FOR INDEPENDENT ASSESSMENT.** The final ten-configuration matrix passed 202 tests per configuration, totaling 2,020 executed tests. There were zero failures, skips, compiler warnings or sanitizer findings. Six Release differential runs each completed one million calls and five reopens. M2.4 remains unstaged at the M2.3 checkpoint. [Final matrix and timings](m2-4-implementation.md#final-regression-matrix)

### Independent assessment and closure

**ACCEPTED.** The assessment closed one high, one medium, and one low finding. Env exceptions now latch after persistence starts, rooted staging cleanup checks refresh capacity, and replay classifies a second SnapshotBegin as invalid interleaving. Added 46 before/after Flush cases and exact operation traces. The independent matrix passed 205 tests per configuration across ten configurations, including 19 metadata and 17 opt-in process-crash cases, with zero failures, skips, compiler warnings or sanitizer findings. Six Release differential runs passed one million calls and five reopens each. The binary formats, public API and M1 DB path remain intact. M2.5 awaits explicit authorization. [Independent assessment, fault matrix and commands](m2-4-assessment.md)

## M2.5 · Private M1 adoption, multi-WAL recovery and integrated Get

M2.5 starts at accepted M2.4 `b4216574e5a88a425f1daf4cab73a0273f55757d`. The private recovered read handle classifies under the legacy LOCK, validates legacy WAL1 byte-for-byte, checks authoritative SSTables and the exact active WAL fence, and replays the sealed and active roles at original sequences. Native repair uses the inspected append handle. A fresh guarded snapshot persists the allocation floor before obsolete numbered cleanup. The read view pins immutable sources and opens at most one candidate SSTable at a time. Public Open remains M1, and the M2.5 private path has no write surface.

Coverage includes the published M1 compatibility binary, both lock acquisition orders, historical read parity, required file damage, the lazy and full SSTable verification split, and modeled failures around the recovery and publication boundaries. [Implementation, test coverage, and commands](m2-5-implementation.md)

**READY FOR INDEPENDENT ASSESSMENT.** The final matrix passed 225 tests per configuration across ten configurations, with zero failures, skips, compiler warnings or sanitizer findings. All six M1 Release million-call runs and the separate private read/reopen workloads passed. M2.5 remains unstaged at the M2.4 checkpoint. [Exact matrix and timings](m2-5-implementation.md#final-regression-matrix)

### Independent assessment and closure

**ACCEPTED.** The review reproduced and fixed one high-severity source-ownership defect. Native recovery now anchors transient SSTable reads to the absolute spelling captured at Open. A working-directory change can no longer redirect reads from the locked database. Added generated histories, clean padding and header-only FIRST fence cases, direct final-guard barrier faults and short backing-read assertions. Ten fresh configurations passed 229 tests each, including 24 M2.5 cases and 17 opt-in M1 process-crash cases. The fixed and generated private suites matched 280,000 historical reads across 180 Opens. All six public M1 million-call Release runs passed. Independent published-M1 fixtures retained their sequence and byte identity, and the original M1 binary rejected them after adoption. M2.6 awaits authorization. [Independent assessment, fault evidence and exact commands](m2-5-assessment.md)

## M2.6 · Private write, rotation and flush lifecycle

The original M2.6 brief asked for premature public activation. The conflict was identified before source changes or test execution. The owner approved preserving the accepted M2.0 phase gates without architecture or wire-format changes. Starting at accepted M2.5 `68f14c04c04481681f3210a3197845c7649575eb`, M2.6 implements the full private write and flush lifecycle. M2.7 remains responsible for integrated crash and fault qualification. M2.8 owns public activation and final milestone acceptance.

The live handle reuses M2.5 recovery, serializes writes and metadata publication, and freezes and flushes one sealed MemTable at a time. Sync acknowledgement follows the WAL, CURRENT and guard barriers. Readers pin one watermark and source inventory across transitions, and retirement follows guard settlement. [Implementation and verification](m2-6-implementation.md)

**READY FOR INDEPENDENT ASSESSMENT.** The final matrix passed 250 tests in each of ten configurations, including 17 M1 process-crash cases per configuration, with zero failures, skips, compiler warnings or sanitizer findings. Six private Release million-call runs each completed 26 rotations, 26 flushes, five reopens and verification of 26 SSTables. Six separate public M1 million-call runs passed. The private million-call runs preceded the final empty-arena failure-path refinement, which is covered by the complete final matrix. The changes remain unstaged at the accepted M2.5 checkpoint. [Verification matrix and commands](m2-6-implementation.md#final-regression-matrix)

### Independent assessment and closure

**ACCEPTED.** The review reproduced the earlier empty-arena preparation defect and confirmed the final correction. A new regression verifies that failure on a later rollover output preserves the sealed WAL and prevents partial SSTable authority. The independent final-source matrix passed 251 tests in each of ten configurations, including 170 total M1 process-crash executions. Six private and six public final-source million-call Release runs passed. The private runs each completed 26 rotations, 26 flushes, five reopens, and full verification of all 26 SSTables. The native probe verified the five 54 MiB versions across two files before flush, after flush and after reopen. Public Open remains on M1. M2.7 requires separate authorization. [Independent assessment and reproduction commands](m2-6-assessment.md)


## M2.7 · Private crash and fault qualification

Resumed from accepted M2.6 `8be1ca60f037719616ea11e15fa6cb91b4484fd4` and the verified 439-test Debug handoff. The existing process harness remains in place. This phase adds a persistence journal with separate byte, extent and namespace outcomes, verifies a rebooted sealed generation before admitting later writes, and checks the published M1 fixture independently. No engine source, public API, wire format or phase gate changed.

**READY FOR INDEPENDENT ASSESSMENT.** The pre-remediation source passed 448 tests in each of ten configurations, with zero failures, skips, compiler warnings or sanitizer findings. The matrix includes 1,890 private M2 process cases, 170 public M1 process cases and 80 persistence-model test executions. All twelve Release million-call workloads passed on that digest. Each private run completed 26 rotations, 26 flushes, five reopens and verification of all 26 SSTables. [Exact commands, crash matrix and results](m2-7-implementation.md#final-platform-matrix)

### Readiness remediation

**READY FOR MILESTONE CLOSURE.** Both P2 findings are resolved. The modeled WAL retirement regression verifies the old and updated values, tombstone and companion write with both durable WAL bindings. Crash controllers and verifiers now share the actual database fixture through reaping and preserve it if the child's exit status cannot be confirmed. The corrected test-only source passed 216 tests each in native Debug and Release and 32 each in native ASan+UBSan, native TSan, Ubuntu ARM64 Debug and emulated x86-64 Debug. The earlier matrix and million-call runs are retained under their original source digest. Production storage semantics, formats and the public M1 Open path remain unchanged. [Remediation and corrected-source evidence](m2-7-readiness-review.md#p2-remediation)

### Formal local closure

**ACCEPTED FOR LOCAL MILESTONE CLOSURE.** The owner accepts the original matrix and differential results on their recorded digest and the 560 targeted passes on the corrected digest. The complete original matrix was not independently repeated on the corrected source. Full final-source qualification remains mandatory before M2 publication. Physical power-loss durability remains unverified, native x86-64 execution remains unavailable, and coherent rollback remains outside the independently detectable failure model. Public Open remains on M1. [Closure assessment and qualification exception](m2-7-assessment.md)

## M2.8 · Public activation and final integrated qualification

Public `DB::Open` now uses live M2 in the working tree. The public API exercises fresh creation, strict M1 adoption, guarded writes, L0 flush and reopen. The historical M1 opener remains available to its existing test suites through internal test access. The approved storage formats remain intact.

**READY FOR INDEPENDENT ASSESSMENT.** M2.8 source digest `2e1e7839b640a7541f7a4164557f92ccb486f9eeedac06403e7a3203d5ecf65d` passed 4,570 tests across all ten requested configurations with zero reported failures, skips, compiler warnings or sanitizer findings. Six public M2, six private M2 and six historical M1 Release million-call runs passed. The M2 runs each completed 26 rotations, 26 flushes and five reopens. The driver and `sst_dump` verified all 312 emitted M2 tables. These results belong to M2.8. The two M2.7 digests retain their own earlier evidence. Independent assessment and publication authorization are pending. [Implementation and final-source qualification](m2-8-implementation.md)

### Independent assessment

**ACCEPTED.** The assessment reconciled the final-source matrix, Release trials and SST scans on the M2.8 digest. Fresh builds added 517 CTest passes across five configurations, two public Release million-call trials and 52 standalone SST scans. The published-M1 fixture retained all 71,808 original WAL bytes. Directed public probes verified worker-start failure, recovery after that failure, and error propagation for lazy SST validation. Both M2.7 corrections passed in fresh validation. The M2.7 qualification exception is discharged for this source. The owner authorized the local checkpoint. Publication requires separate authorization. [Independent assessment and reproduction commands](m2-8-assessment.md)

### Publication CI remediation

PR #2 exposed an undeclared standard-library dependency in the M2 integration tests on Ubuntu and a 15-minute job-limit cancellation on macOS TSan. The corrective checkpoint adds the required `<algorithm>` include and allows 40 minutes for macOS TSan only. The accepted M2.8 runs remain attributed to their original digest. The corrected candidate has its own targeted validation and requires all eight fresh pull-request CI jobs before merge review. [Publication remediation and source attribution](m2-publication-remediation.md)
