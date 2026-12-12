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

## M1 · In-memory store and WAL

Awaiting authorization.

### Proposed implementation order

1. Resolve the M1 API, persisted formats, sequence, batch visibility, and recovery decisions in [design decisions](design.md).
2. Implement and test `Slice`, `Status`, fixed-width and varint coding, and portable CRC32C. Add architecture-specific CRC paths with vector parity tests.
3. Implement and test the arena, internal-key comparator, skip list, and memtable, including concurrent readers and ownership.
4. Implement WriteBatch encoding and validation, a minimal POSIX I/O boundary, and WAL writing and replay. Exercise fragmentation, truncation, and corruption cases with byte-level tests.
5. Wire an M1-only DB with directory ownership, Put/Get/Delete, batch visibility, acknowledgement rules, and reopen recovery.
6. Run the component suite, SIGKILL recovery test, and the specified 1M-operation differential workload without flush. Record commands and results before requesting the next milestone.
