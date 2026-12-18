# M2.8 public activation and integrated qualification

## Verified baseline

Implementation began from a clean `milestone/m2` at `5ffff23c678f50605d0bf5ee02f121e73eefd79e`. Its sole parent is accepted M2.6 at `8be1ca60f037719616ea11e15fa6cb91b4484fd4`. M2.0–M2.7 were accepted at that point. Public Open used M1 and M2 was reachable through private integration. [M2.7 closure](m2-7-assessment.md) · [Accepted storage contract](m2-storage-spec.md)

The original M2.7 digest `28cd9762e9d447d882f89ca47a55cb5b4c53e6a61fc56267755fce19a9cba08d` records 4,480 CTest passes and twelve million-call Release runs. The corrected M2.7 digest `d01f84d0c9929add34d1a218cc1845fdb16fc727e90b379e9fd2dbceab3450e6` records 560 targeted passes. The local exception applied to M2.7. M2.8 uses its own source identity and execution records. [Original M2.7 matrix](m2-7-implementation.md#final-platform-matrix) · [Corrected M2.7 evidence](m2-7-readiness-review.md#corrected-source-validation)

## Implementation and public API decisions

- `DB::Open` owns the existing M2 live coordinator inside the existing DB PImpl. It publishes the candidate only after recovery and worker startup succeed. It handles fresh creation, clean M1 adoption and rooted M2 recovery through the same entry point.
- `Put` and `Delete` still construct a WriteBatch. `Write` delegates to the coordinator, which preserves contiguous per-mutation sequences, one visibility watermark, guarded sync acknowledgement and first-failure write latching. No persisted bytes or publication rules changed.
- Public Get validates its output and key size, then captures one M2 view. It preserves the output on absence or failure. It accepts `verify_checksums` because accessed blocks already receive CRC checks. Snapshots remain unsupported and `fill_cache` is advisory.
- The accepted write threshold, block target and restart interval now take effect through public Open. Open validates these values and the create/existence flags. The supplied Env is borrowed through destruction. Callers quiesce operations before destruction, which joins the single worker before releasing LOCK.
- The internal `DBTestAccess::OpenM1` entry point keeps historical layout, WAL, locking, fault and process tests on their original implementation. The existing public interface offers M2 only. The public differential path exercises actual public Open, Put, Delete, Write, Get and destruction. Internal test access reads sequences and settled inventory for comparison. The private differential keeps its existing lifecycle and read-source instrumentation. [Integration audit](m2-storage-spec.md#integration-audit) · [Design decisions](design.md#m28-public-activation)

## Compatibility and regression evidence

The public integration tests cover invalid size options, output preservation, create/existence flags, and lock ownership. The adoption/flush test checks the exact original WAL bytes before flush, a persisted binary key, an empty value, an active tombstone masking the older SST value, historical sequence lookup, and paranoid reopen. The failure-path tests verify byte preservation after rejection of a suspicious legacy tail and error latching with a readable committed view after uncertain sync. A public process worker receives all three write acknowledgements before SIGKILL. Public Open then verifies the full original history and can append and reopen again.

A public-only native Release probe linked the current library and adopted a freshly generated fixture from the retained binary built at the published M1 tag. It checked the binary and empty values, tombstone, and fragmented value using public checksum-enabled Get. The original 71,808 WAL bytes matched before and after adoption, with SHA-256 `c9de925ac02ccc12b2988cceec37259abd8241c44a49f913d08124fdcc1ed4ac`. The published binary subsequently returned `NotSupported: MANIFEST-based database`. A public-only probe linked to the M2.7 corrected Release library had no `RecoveredDB` symbols under `nm -C`. The M2.8 counterpart resolved `RecoveredDB::OpenLive`. The README example compiled against the M2.8 Release library, created both root files and recovered the expected values and tombstone.

Coverage from M2.1–M2.7 remains active, including block and table bounds, the standalone SST tool, exact root/guard and WAL fences, overlapping read sources, guarded retirement, contention and resource exhaustion, and the deterministic crash and persistence tests. The M2.7 tombstone-retirement and shared-fixture reap regressions remain registered. The public placement test proves readable data on both sides of the flush frontier, while the private workload counts active, sealed and table lookup hits. [Public integration cases](../tests/integration/m2_db_test.cc) · [Process cases](../tests/crash/m2_crash_test.cc) · [Accepted crash matrix](m2-architecture-review.md#crash-consistency-matrix)

## Qualification commands

The final compiled-source identity is `2e1e7839b640a7541f7a4164557f92ccb486f9eeedac06403e7a3203d5ecf65d`. It is SHA-256 over 112 sorted, relative-path SHA-256 records for `CMakeLists.txt`, `CMakePresets.json`, `include/`, `src/`, `tests/`, and `tools/`. The runner compares the records of each source copy to the original manifest. Exact inputs, raw logs, runner scripts, auxiliary probe sources and results are retained under ignored `build/m28-evidence.ZcaUvS/`. Dependencies use the existing pinned GoogleTest and Google Benchmark source copies.

From the repository root, the original runs used the following commands with `E="$PWD/build/m28-evidence.ZcaUvS"`. `run-final-original.sh` preserves the exact original runner. `run-final.sh` contains the shell compatibility correction described below.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
bash "$E/run-final-original.sh" "$PWD" "$E" release debug asan-ubsan tsan
docker exec lsmkv-m16-arm64 bash /source/build/m28-evidence.ZcaUvS/run-final-original.sh \
  /source /source/build/m28-evidence.ZcaUvS release debug asan-ubsan tsan
docker exec lsmkv-m16-amd64 bash /source/build/m28-evidence.ZcaUvS/run-final-original.sh \
  /source /source/build/m28-evidence.ZcaUvS release debug
bash "$E/resume-native.sh" "$PWD" "$E"
bash "$E/check-adoption.sh" "$PWD" "$E"
```

Each preset used the equivalent of the sequence below in its copied source tree. Release also passes `-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$repo/build/release/_deps/googlebenchmark-src"`. Linux ASan+UBSan and TSan set `CC=clang-18 CXX=clang++-18`. The runner uses the published fixture from `build/m27-evidence/legacy-db` for the adoption cuts. The Release workload uses fresh DB paths and seeds `1103` and `84589`.

```sh
export LSMKV_M2_LEGACY_FIXTURE="$repo/build/m27-evidence/legacy-db"
cmake --preset "$preset" -DLSMKV_ENABLE_CRASH_TESTS=ON \
  "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$repo/build/debug/_deps/googletest-src"
cmake --build --preset "$preset"
ctest --preset "$preset" -j1
build/release/tests/lsmkv_m2_differential --public "$seed" 1000000 "$public_db"
build/release/tests/lsmkv_m2_differential "$seed" 1000000 "$private_db"
build/release/tests/lsmkv_differential --tier 1m --seed "$seed"
for file in "$public_db"/*.sst "$private_db"/*.sst; do
  build/release/sst_dump --verify "$file"
done
```

The supplemental native probe was built with `xcrun clang++ -std=c++17 -O2 -pthread -I"$native/include" "$E/public-reopen.cc" "$native/build/release/liblsmkv.a" -o "$E/public-reopen"`. It ran as `"$E/public-reopen" "$E/reopen-$seed/db"` after copying the completed native public DB for each seed. The copy allowed the probe to refresh metadata independently of the qualification fixture.

The README example also passed against a production-only Release build. The build and example used `cmake -S "$E/inputs" -B "$E/production-smoke" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF`, `cmake --build "$E/production-smoke" --parallel 1` and `xcrun clang++ -std=c++17 -O2 -pthread -I"$E/inputs/include" "$E/readme-example.cc" "$E/production-smoke/liblsmkv.a" -o "$E/production-example"`. The executable ran with a fresh DB path.

## Final-source qualification matrix

| Platform | Preset | Compiler | Passed | CTest seconds |
| --- | --- | --- | ---: | ---: |
| macOS ARM64 | Release | AppleClang 21.0.0.21000401 | 457 | 65.60 |
| macOS ARM64 | Debug | AppleClang 21.0.0.21000401 | 457 | 161.69 |
| macOS ARM64 | ASan+UBSan | AppleClang 21.0.0.21000401 | 457 | 380.14 |
| macOS ARM64 | TSan | AppleClang 21.0.0.21000401 | 457 | 767.20 |
| Ubuntu ARM64 | Release | GNU 13.3.0 | 457 | 43.20 |
| Ubuntu ARM64 | Debug | GNU 13.3.0 | 457 | 104.86 |
| Ubuntu ARM64 | ASan+UBSan | Clang 18.1.3 | 457 | 314.73 |
| Ubuntu ARM64 | TSan | Clang 18.1.3 | 457 | 445.98 |
| Ubuntu x86-64 (emulated) | Release | GNU 13.3.0 | 457 | 92.08 |
| Ubuntu x86-64 (emulated) | Debug | GNU 13.3.0 | 457 | 278.17 |

The ten configurations passed **4,570 test executions**. Each ran 17 historical M1 process cases, 191 M2-labeled process and controller cases, nine persistence-model cases and 240 ordinary test cases. The raw configure, build, CTest and per-test logs showed zero warnings, failures, skips, not-run cases or sanitizer findings. The 448-name original M2.7 suite is retained, with the historical-opener test renamed to match its role. Both M2.7 remediation tests and seven M2.8 cases are present. The public and private 10,000-call drivers each ran two seeds per configuration, with five reopens and 23 rotations, flushes and verified SSTables per run.

## Final-source Release differential and resource results

Each platform completed two one-million-call trials per driver. Public and private M2 used the established generator and 8 MiB write threshold, with 80 sync writes per trial. Each reopened five times, rotated and flushed 26 times, and installed 26 SSTables. The driver fully verified each table against its descriptor. The standalone `sst_dump --verify` also scanned all 156 public and 156 private tables. The historical M1 workload retained its all-async write policy. The three drivers total 18 million generated API calls. Verification lookups are extra.

The public measurements use an ordinary public handle with lifecycle hooks disabled. Read and write means divide measured API time by the recorded call count for that category. Open time is the sum of six successful calls, including the initial creation and five reopens. Table and WAL bytes are logical file lengths at the final observation. Peak RSS is per process. The macOS 27.2.1 workspace used APFS. Both Ubuntu 24.04.5 guests used overlay storage with LinuxKit 7.0.14. The run order allowed concurrent local builds and tests, so durations are qualification observations rather than comparative benchmarks.

### Public M2

| Platform | Seed | Peak RSS bytes | SST / WAL bytes | Mean read µs | Mean sync / async write ms | Total Open ms | Wall seconds |
| --- | ---: | ---: | --- | ---: | --- | ---: | ---: |
| macOS ARM64 | 1103 | 19087360 | 32202435 / 131807 | 86.59 | 23.457 / 0.040 | 287.075 | 189.16 |
| macOS ARM64 | 84589 | 19218432 | 32206623 / 88523 | 86.12 | 26.256 / 0.015 | 340.298 | 172.18 |
| Ubuntu ARM64 | 1103 | 24539136 | 31545002 / 1055986 | 70.08 | 22.877 / 0.014 | 299.511 | 143.54 |
| Ubuntu ARM64 | 84589 | 24866816 | 31560189 / 1000367 | 69.00 | 23.104 / 0.014 | 280.265 | 140.50 |
| Ubuntu x86-64 (emulated) | 1103 | 29130752 | 31545002 / 1055986 | 119.16 | 45.231 / 0.018 | 544.07 | 239.06 |
| Ubuntu x86-64 (emulated) | 84589 | 29380608 | 31560189 / 1000367 | 89.54 | 13.178 / 0.015 | 362.723 | 179.33 |

### Private M2

| Platform | Seed | Active / sealed / table hits | Peak RSS bytes | SST / WAL bytes | Total Open ms | Wall seconds |
| --- | ---: | --- | ---: | --- | ---: | ---: |
| macOS ARM64 | 1103 | 1542261 / 3369 / 253036 | 21118976 | 32202435 / 131807 | 210.296 | 127.65 |
| macOS ARM64 | 84589 | 1539031 / 3413 / 254788 | 21151744 | 32206623 / 88523 | 196.726 | 125.00 |
| Ubuntu ARM64 | 1103 | 1546697 / 4195 / 247774 | 24702976 | 31545002 / 1055986 | 238.031 | 123.36 |
| Ubuntu ARM64 | 84589 | 1543592 / 3960 / 249680 | 24801280 | 31560189 / 1000367 | 208.723 | 114.35 |
| Ubuntu x86-64 (emulated) | 1103 | 1546697 / 4071 / 247898 | 29380608 | 31545002 / 1055986 | 281.841 | 146.23 |
| Ubuntu x86-64 (emulated) | 84589 | 1543592 / 4142 / 249498 | 29642752 | 31560189 / 1000367 | 206.816 | 138.06 |

### Historical M1

| Platform | Seed | Peak RSS bytes | WAL bytes | Final reopen seconds | Wall seconds |
| --- | ---: | ---: | ---: | ---: | ---: |
| macOS ARM64 | 1103 | 233947136 | 44232621 | 1.21418 | 10.6562 |
| macOS ARM64 | 84589 | 233766912 | 44225994 | 1.15816 | 10.8272 |
| Ubuntu ARM64 | 1103 | 243453952 | 44232621 | 2.28605 | 13.7648 |
| Ubuntu ARM64 | 84589 | 243195904 | 44225994 | 2.07815 | 13.1676 |
| Ubuntu x86-64 (emulated) | 1103 | 247508992 | 44232621 | 3.54741 | 17.4983 |
| Ubuntu x86-64 (emulated) | 84589 | 247246848 | 44225994 | 2.37983 | 14.5756 |

M1 retains all versions in one MemTable and replays one WAL. M2 uses guarded sync fences, flushes, and checks transient SSTable reads. M1 wall and RSS figures identify the historical regressions and their resource envelope. They do not establish a controlled speedup or slowdown.

### Native public reopen sample

A separate native Release probe opened copies of the two completed public DBs five times each. Seed 1103 occupied 32,336,914 logical bytes including metadata and opened in 34.938, 31.827, 20.449, 24.755, and 24.041 ms. Seed 84589 occupied 32,297,802 bytes and opened in 30.643, 21.393, 22.261, 24.634, and 19.895 ms. The probes used a warm filesystem, the same write threshold, and no application reads. The exact command and the samples are in the local evidence bundle.

## Changed-file inventory

| Area | Paths |
| --- | --- |
| Public API comments and implementation | `include/lsmkv/db.h`, `include/lsmkv/options.h`, `src/db/db_impl.cc`, `src/db/db_impl.h`, `src/db/m2_db.h` |
| CMake and historical M1 regressions | `tests/CMakeLists.txt`, `tests/unit/lock_probe.cc`, `tests/integration/db_test.cc`, `tests/fuzz/db_differential_test.cc`, `tests/crash/crash_recovery_test.cc`, `tests/crash/crash_worker.cc` |
| M2 process, integration and differential tests | `tests/integration/m2_db_test.cc`, `tests/fuzz/m2_differential_test.cc`, `tests/crash/m2_crash_test.cc`, `tests/crash/m2_crash_worker.cc`, `tests/crash/m2_fixture.h`, `tests/crash/m2_persistence_test.cc` |
| Documentation | `README.md`, `docs/architecture.md`, `docs/benchmarks.md`, `docs/design.md`, `docs/file_formats.md`, `docs/m2-8-implementation.md`, `docs/progress.md` |

## Findings and remediation

Public activation exposed a test-routing distinction. Several unchanged historical fixtures assumed public Open created exactly LOCK and one WAL, rejected checksum-enabled Get, and refused MANIFEST layouts. These assertions now use the explicit internal historical opener, including the old differential executable and cross-process lock probe. Public M2 tests exercise the new contract. The M1 tag, M2.7 reports, metadata and SSTable formats, and standalone SST reader are intact.

The macOS system Bash stopped the first runner at the private Release workload because `set -u` rejects the empty mode array on that shell. The native Release, Debug and ASan+UBSan suites and both public million-call workloads had completed. The resume runner uses the same binaries and source manifest, runs native TSan, and completes the missing private and historical M1 Release workloads. The corrected general runner always starts argument construction with the executable. The standalone compatibility probe also needed explicit construction of `Slice` from string literals. Both are tooling fixes outside compiled repository inputs.

## Remaining limits and acceptance

Physical power-loss durability remains unverified. The real process tests retain the kernel and its page cache. The filesystem oracle models loss within the accepted barrier contract. Coherent rollback of CURRENT, CURRENT.guard and their dependencies remains outside the independently detectable failure model. Native x86-64 remains unavailable. The x86-64 runs are emulated.

Ordinary SSTable validation can remain lazy. Paranoid Open, Open with classified numbered-data cleanup, and `sst_dump --verify` check full table data. The durable-image installation tests cover one output. The process and later-output returned-error fixtures also exercise two-output installation. L0 disk growth and point-read amplification are unbounded without compaction. The resource results describe local qualification under concurrent test activity. Host power state was not sampled. These results provide no production latency or external-engine claim.

**READY FOR INDEPENDENT ASSESSMENT.** All ten requested final-source configurations, the Release differential trials, and standalone SST verification completed. The native x86-64 and physical power-loss limitations remain. Independent assessment and publication authorization still apply. The implementation and documentation remain uncommitted on `milestone/m2`.
