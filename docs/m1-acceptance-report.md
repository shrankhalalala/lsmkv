# M1 acceptance report

## Executive summary

M1 delivers an embedded, persistent, WAL-backed, memory-resident ordered key-value store. The §10 acceptance gates have evidence for ordinary tests, deterministic kill -9 recovery, and one million differential API calls without flush. The nine-configuration acceptance matrix covered 126 ordinary tests and 17 separate process-crash scenarios, for 1,287 successful executions. Four independent-model Release runs also completed one million calls each. The final documentation-only review freshly reran 504 ordinary executions on native macOS ARM64 and verified the exact README example. Those reruns, the cleanup audit, and the long workloads are separate from the matrix total.

M1 is ready for repository-owner approval. Hosted CI on the proposed commit and publication remain owner actions. Physical power loss and exceptional cleanup/runtime paths remain unverified. [Specification](../PROJECT_A_LSM_KV_SPEC.md#10-milestones-acceptance-criteria-per-milestone) · [Design contracts](design.md) · [Architecture](architecture.md)

## Supported scope and invariants

- **Public API.** `DB::Open`, `Put`, `Delete`, `Write`, and `Get`, with RAII teardown. `WriteBatch` owns ordered Put and Delete operations and can be reset with `Clear`. Get returns an owned value on success and preserves the output on a miss or error. Successful Open alone replaces its output handle. `ReadOptions` snapshot and explicit per-Get checksum requests return `NotSupported`. The engine checks WAL checksums during replay.
- **Components.** Slice, Status, fixed-width and canonical varint codecs, portable and dispatched CRC32C, aligned block arena, checked internal keys and sequence reservation, single-writer skip list, versioned MemTable, owned WriteBatch, POSIX and in-memory Env, WAL writer, reader and recovery, and DB integration.
- **Directory format.** `LOCK` establishes exclusive advisory ownership. `000001.log` is the sole persistent data file. The 32 KiB block format uses seven-byte headers with masked CRC32C over type and payload. Logical batches contain the first sequence, count, and ordered encoded entries. [Binary formats](file_formats.md)
- **Writes and reads.** One writer validates and reserves sequences, prepares all memory, appends and syncs when requested, then links prepared nodes without fallible work. It publishes one release-store watermark before acknowledging. A reader acquire-loads one watermark and copies the newest visible value. An unsuccessful append or required sync leaves the watermark unchanged and disables writes until reopen. A complete record from the uncertain call can replay.
- **Recovery.** Open validates the name set and holds LOCK while replaying into private state. Replay checks framing, CRC, batch validation and contiguous sequences. Normal mode can truncate only a structurally incomplete final suffix to the last validated logical boundary. Paranoid mode rejects incomplete tails, and both modes reject complete or ambiguous corruption. After an accepted scan, sync and extent validation precede handle publication.
- **Capacity and unsupported features.** The arena and single WAL retain every version and tombstone. Memory and disk space bound the database, and reopen scans the whole WAL. M2 adds SSTables, flush, metadata and log retirement. Compaction, group commit, Bloom filters, block caching, snapshots, public iterators, network access, stats and benchmark workloads belong to later work.

The original evidence sections below retain their chronological context. The [final matrix](#final-m1-requirement-traceability) records the current status for each requirement.

## Source identity

This section identifies the historical differential snapshot. The publication candidate and later evidence are distinguished in the final verification section.

The work began on `milestone/m1` at committed M1.5 `62c8deb940e0bfd485a46805349cacbfa5f14b4d`. The earlier milestone commits are ancestors and the specification matches M0. The restored worktree contained unstaged changes in `src/db/db_impl.{cc,h}`, `tests/CMakeLists.txt`, and `tests/integration/db_test.cc`. The untracked input files were `tests/crash/{crash_protocol.h,crash_recovery_test.cc,crash_worker.cc}` and `tests/fuzz/{db_differential_test.cc,reference_model.h,temp_directory.h}`. The backup stash was verified at `4e64da91b3105b0c1251c5de15639286061d4a80` and preserved.

The fresh runs use source snapshot SHA-256 `377290f173c27a4db29fabb45b2e8464ea792f6a55281e18d8e3880a6ff49ada`. This is the hash of the ordered 71-file SHA-256 manifest at `build/m16-diff/source.sha256`. The manifest includes root CMake inputs and tracked or untracked files under `include/`, `src/`, and `tests/`. Linux checked the copied inputs against the same manifest. The crash sources, DB observer hooks, and existing integration test file were also compared with their starting checksums.

| Source file | SHA-256 |
| --- | --- |
| `tests/CMakeLists.txt` | `3a1e5c75198bde7fab5c5cfc5827fefa4d20438eb6a1883a2f8d0335c3fc8070` |
| `tests/fuzz/db_differential_test.cc` | `d33a2b3889abf44b2594ebbf2688d76ad50ae9a84b14c7268ca9bb6cb202fab0` |
| `tests/fuzz/reference_model.h` | `c10c83f63292a0351b4f7e474f200ea7f502d90a72c39c8845084fca829d9bd2` |
| `tests/fuzz/reference_model_test.cc` | `7dfe21f41f2ea10ce1e8199c6b606d85a202b30e5a89d0cc28766d69ada85fa8` |
| `tests/fuzz/temp_directory.h` | `096851a3ce7cff8a1cb9e68e5b4c54cf39ff87fe1bd00a4ed5176a51a9f412ce` |
| `tests/fuzz/workload_stream.h` | `8d211d246d8d2451fdf6f6313b8aa46120d8d340ecdb49c205ca5ab66ec5c485` |

## Independent model and generated workload

`ReferenceModel` uses owning strings, a map of current values, a set of observed keys, and a standalone mutation count. Unsigned-byte ordering handles binary prefixes. A Delete removes a key from the map but retains it in the observed set and increments the count even if absent. A present empty value is an empty string in the map. Applying a batch walks the mutations in order, including repeated keys. The model has no engine headers or dependencies. Six model tests express independent expected state and sequence values. [Reference model](../tests/fuzz/reference_model.h) · [Model tests](../tests/fuzz/reference_model_test.cc)

`WorkloadStream` uses one explicitly seeded `std::mt19937_64` and bounded integer draws using modulo. The limit controls termination. The fixed-seed regression compares all operation categories, keys and payloads for 4,096 generated operations from two streams with different limits. The same seed does not fix OS scheduling, file latency, or the final verification schedule. The tier sets periodic reopen intervals of 2,500, 25,000, or 200,000 generated calls. The driver can skip a periodic reopen at the final index and run its final checks instead. Preserve the original tier and operation limit for a checkpoint-specific reproduction. [Generator](../tests/fuzz/workload_stream.h)

| Choice | Generator distribution |
| --- | --- |
| Top-level calls | 35% Put, 15% Delete, 34% Get, 15% nonempty WriteBatch, 1% empty WriteBatch |
| Nonempty batch | Three to seven mutations. Each mutation is 68% Put or 32% Delete. After the first, the next mutation has a 35% chance of explicitly reusing the first key. |
| Fresh key draw | 3% empty, 63% from 256 hot keys, 28% from 8,192 cold keys, 6% unique mutation keys or keys reserved for missing reads |
| Key size | Empty or 5–16 bytes. Nonempty keys encode a family, a four-byte ID, and high-bit padding. |
| Put value size | 12% empty, 80% 1–32 bytes, 8% 33–96 bytes. Every payload byte is independently drawn in the range 0–255. |
| Durability | All generated write calls use `sync=false`. Initialization and reopen still perform the production synchronization they require. |

One requested operation is one generated public API call. Batch entries count toward individual Put and Delete mutations, including Delete of a missing key. Empty batches count as non-sync Write calls with zero mutations. The driver counts generated Gets separately from verification Gets. Each added Get compares status and expected bytes or checks that the caller's sentinel survives `NotFound`. The output reports both durability settings, including empty Write calls, and counts reopens separately. Completion verifies the category totals, write-option totals, mutation totals and independent sequence watermark.

After each successful write, the driver applies the logical mutations to the model in order and checks affected keys. It checks the watermark after each generated operation, independently of the expected-value lookup. At checkpoints the DB is destroyed and reopened with creation disabled, the same model survives, and writes resume after verification. The driver checks every known key before and after the final reopen and probes a key from a separate never-mutated family. This verifies the known universe. Public iteration is outside M1, so an invented key outside that universe would go undetected. [Differential driver](../tests/fuzz/db_differential_test.cc)

The temporary directory owns the unique `mkdtemp` path. The DB is destroyed before the helper removes its directory. Copy and move are disabled, and cleanup reports failures without throwing. Abrupt controller termination can leave an owned test directory. A mismatch prints seed, tier, requested calls, operation and batch indexes, status, lengths and bounded hex, sequence values, last verified reopen, and the last eight generated operations. Setup and filesystem exceptions retain workload context. Under real heap exhaustion, allocating a diagnostic can itself fail.

## Historical evidence

The interrupted session retained logs for 131 passing cases on four native macOS configurations. Its native Release million-call runs recorded 1,249,949 mutations for seed `110306` and 1,250,995 for seed `84589`. Those runs predate the restored worktree. The fresh evidence below is tied to the recorded source manifest.

## Verification and reproduction commands

Native macOS used isolated binary directories so CTest discovery had no built crash executable. Each focused run selected six reference-model tests, the generator-prefix test, and the two 10K differential seeds. Debug also built the existing `lsmkv_unit_tests` target and selected the existing unit and integration labels.

```sh
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
for preset in release debug asan-ubsan tsan; do
  dir="build/m16-diff/$preset"
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" -B "$dir" "${args[@]}"
  cmake --build "$dir" -j2 --target lsmkv_reference_model_tests lsmkv_differential
  ctest --test-dir "$dir" -N -L '^(reference|fuzz)$'
  ctest --test-dir "$dir" -j1 -V --no-tests=error -L '^(reference|fuzz)$' --output-on-failure
done
cmake --build build/m16-diff/debug -j2 --target lsmkv_unit_tests
ctest --test-dir build/m16-diff/debug -j1 --no-tests=error -L '^(unit|integration)$' --output-on-failure
```

Ubuntu 24.04.5 containers ran on the Mac in Docker, with two virtual CPUs and 2 GiB RAM each. The ARM64 container ran all four presets. The emulated x86-64 container ran Debug. Both used CMake 3.28.3 and Ninja 1.11.1. The host checkout was mounted read-only at `/source`. The copied build inputs and dependency paths were used as follows.

```bash
# Run inside docker exec lsmkv-m16-diff-arm64 bash -ec.
# The x86-64 loop used only debug.
mkdir -p /tmp/lsmkv-diff
cd /tmp/lsmkv-diff
cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
sha256sum -c /source/build/m16-diff/source.sha256
for preset in release debug asan-ubsan tsan; do
  dir="build/$preset"
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src)
  fi
  if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  cmake --preset "$preset" "${args[@]}"
  cmake --build --preset "$preset" --target lsmkv_reference_model_tests lsmkv_differential
  ctest --test-dir "$dir" -N -L '^(reference|fuzz)$'
  ctest --test-dir "$dir" -j1 -V --no-tests=error -L '^(reference|fuzz)$' --output-on-failure
done
cmake --build --preset debug --target lsmkv_unit_tests
ctest --test-dir build/debug -j1 --no-tests=error -L '^(unit|integration)$' --output-on-failure
```

Run one substantial workload at a time. The native Release commands are below. For Linux ARM64 use the same arguments with `build/release/tests/lsmkv_differential` from `/tmp/lsmkv-diff`. The recorded elapsed time uses `steady_clock`, from just before initial Open through final verification, excluding cleanup. Final reopen time measures the last Open call, including its file synchronization and replay. Peak process RSS uses `getrusage(RUSAGE_SELF)`, normalized to bytes. WAL size comes from the filesystem after the final reopen. These are acceptance measurements without benchmark controls.

```sh
for tier in 100k 1m; do
  for seed in 110306 84589; do
    build/m16-diff/release/tests/lsmkv_differential --tier "$tier" --seed "$seed"
  done
done
build/m16-diff/release/tests/lsmkv_differential --tier 1m --seed 110306 --ops 123
```

The 10K tests accept direct invocation as well. Use the mismatch index for a shorter operation-prefix replay, or keep the complete original count to preserve checkpoint scheduling.

```sh
build/m16-diff/debug/tests/lsmkv_differential --tier 10k --seed 1103
```

Static analysis, formatting, fingerprint checks, and the diagnostic probe used these commands in the native workspace.

```sh
gtest="$PWD/build/debug/_deps/googletest-src/googletest/include"
for source in tests/fuzz/db_differential_test.cc tests/fuzz/reference_model_test.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
    -Iinclude -Isrc -isystem "$gtest" "$source" \
    -o "build/m16-diff/$(basename "$source" .cc).plist"
done
/opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror tests/fuzz/*.h tests/fuzz/*.cc
actionlint
shasum -a 256 build/m16-diff/source.sha256
shasum -a 256 -c build/m16-diff/source.sha256
shasum -a 256 -c build/m16-diff/protected-start.sha256
git diff --check
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
git rev-parse HEAD refs/stash
TMPDIR="$PWD/build/m16-diff/no-such-temp-directory" \
  build/m16-diff/debug/tests/lsmkv_differential --tier 10k --seed 1103 --ops 1
```

The last command intentionally used an absent directory and was expected to fail. Logs and the checked source manifest remain under `build/m16-diff/`.

## Fresh verification results

All tests below used the recorded source snapshot. The macOS tests ran on native Apple Silicon with macOS 27.2.1, CMake 4.3.3, Ninja 1.13.2, and APFS temporary directories. Ubuntu used the container's overlay filesystem. The 10K tests ran on all nine configurations, and measured counts, distributions, and WAL sizes agreed for each seed across those runs. This agreement describes the tested configurations.

### Focused tests

| Platform | Preset | Compiler | Passed | Failed | Skipped | CTest time |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| macOS ARM64 | debug | Apple Clang 21.0.0 | 9 | 0 | 0 | 2.22 sec |
| macOS ARM64 | release | Apple Clang 21.0.0 | 9 | 0 | 0 | 0.56 sec |
| macOS ARM64 | asan-ubsan | Apple Clang 21.0.0 | 9 | 0 | 0 | 5.64 sec |
| macOS ARM64 | tsan | Apple Clang 21.0.0 | 9 | 0 | 0 | 12.88 sec |
| Ubuntu ARM64 | debug | GCC 13.3.0 | 9 | 0 | 0 | 0.70 sec |
| Ubuntu ARM64 | release | GCC 13.3.0 | 9 | 0 | 0 | 0.17 sec |
| Ubuntu ARM64 | asan-ubsan | Clang 18.1.3 | 9 | 0 | 0 | 4.37 sec |
| Ubuntu ARM64 | tsan | Clang 18.1.3 | 9 | 0 | 0 | 5.95 sec |
| Emulated Ubuntu x86-64 | debug | GCC 13.3.0 | 9 | 0 | 0 | 1.90 sec |

Discovery listed exactly nine unique tests in each configuration. The total was 81 successful focused executions. No ASan, UBSan, or TSan diagnostics were reported. Ninja compilation commands showed the requested instrumentation on the driver, model tests, and DB library. The model-test link used GoogleTest and did not link the engine library.

### Existing Debug regressions

| Platform | Passed | Failed | Skipped | CTest time |
| --- | ---: | ---: | ---: | ---: |
| macOS ARM64 | 112 | 0 | 0 | 5.19 sec |
| Ubuntu ARM64 | 112 | 0 | 0 | 1.85 sec |
| Emulated Ubuntu x86-64 | 112 | 0 | 0 | 9.20 sec |

The 112 cases per run include the existing lock probe and integration recovery regressions. The unfinished crash worker and controller were excluded from build and execution.

### Generated API calls and durability options

The matched counts below apply to the verified platforms for each row. The 100K and 1M rows were run in Release on both ARM64 platforms.

| API calls | Seed | Put | Delete | Get | Nonempty Write | Empty Write | Sync writes | Non-sync writes | Reopens |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 10,000 | 1103 | 3,535 | 1,458 | 3,401 | 1,503 | 103 | 0 | 6,599 | 4 |
| 10,000 | 84589 | 3,485 | 1,476 | 3,398 | 1,549 | 92 | 0 | 6,602 | 4 |
| 100,000 | 84589 | 34,915 | 15,022 | 33,868 | 15,221 | 974 | 0 | 66,132 | 4 |
| 100,000 | 110306 | 35,086 | 15,141 | 33,752 | 15,066 | 955 | 0 | 66,248 | 4 |
| 1,000,000 | 84589 | 350,516 | 149,749 | 339,712 | 149,955 | 10,068 | 0 | 660,288 | 5 |
| 1,000,000 | 110306 | 350,478 | 150,444 | 339,314 | 149,701 | 10,063 | 0 | 660,686 | 5 |

| API calls | Seed | Put mutations | Delete mutations | Total mutations | Batch mutations | Added verification Gets | Known keys |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 10,000 | 1103 | 8,638 | 3,896 | 12,534 | 7,541 | 27,807 | 4,124 |
| 10,000 | 84589 | 8,758 | 3,890 | 12,648 | 7,687 | 28,048 | 4,177 |
| 100,000 | 84589 | 86,593 | 39,533 | 126,126 | 76,189 | 192,249 | 16,022 |
| 100,000 | 110306 | 86,551 | 39,283 | 125,834 | 75,607 | 191,191 | 15,839 |
| 1,000,000 | 84589 | 861,328 | 389,667 | 1,250,995 | 750,730 | 1,566,765 | 73,013 |
| 1,000,000 | 110306 | 859,673 | 390,276 | 1,249,949 | 749,027 | 1,565,184 | 72,869 |

### Observed key and value sizes

Value bands count Put mutations in the order 0, 1–32, and 33–96 bytes. Key bands count all mutations in the order 0, then each individual length from 5 through 16 bytes.

| API calls | Seed | Value bands | Key bands |
| ---: | ---: | --- | --- |
| 10,000 | 1103 | 1,034, 6,920, 684 | 419, 1,059, 973, 1,029, 1,010, 1,032, 994, 1,036, 1,001, 959, 979, 975, 1,068 |
| 10,000 | 84589 | 1,019, 7,017, 722 | 370, 971, 1,030, 1,048, 1,027, 1,032, 1,037, 1,060, 995, 974, 1,044, 1,024, 1,036 |
| 100,000 | 84589 | 10,321, 69,436, 6,836 | 3,809, 10,459, 10,455, 10,305, 10,467, 10,180, 10,134, 10,081, 9,945, 9,931, 10,315, 10,003, 10,042 |
| 100,000 | 110306 | 10,433, 69,216, 6,902 | 3,870, 10,431, 10,160, 10,258, 10,501, 10,241, 10,152, 10,062, 10,013, 10,002, 10,251, 9,795, 10,098 |
| 1,000,000 | 84589 | 103,323, 689,312, 68,693 | 37,385, 102,817, 103,222, 102,368, 103,535, 100,647, 100,493, 100,556, 100,185, 99,112, 99,911, 100,091, 100,673 |
| 1,000,000 | 110306 | 102,972, 687,702, 68,999 | 37,609, 102,774, 102,954, 102,937, 103,142, 100,155, 100,343, 100,258, 100,440, 99,215, 100,308, 100,101, 99,713 |

### Release workload measurements

| Platform | Compiler | Tier | Seed | API calls | Mutations | Elapsed (s) | Peak RSS (bytes) | WAL (bytes) | Final reopen (s) | Result |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| macOS ARM64 | Apple Clang 21.0.0 | 100k | 110306 | 100,000 | 125,834 | 0.797 | 27,164,672 (25.9 MiB) | 4,447,579 | 0.0840 | Pass |
| macOS ARM64 | Apple Clang 21.0.0 | 100k | 84589 | 100,000 | 126,126 | 0.794 | 27,099,136 (25.8 MiB) | 4,444,512 | 0.0836 | Pass |
| macOS ARM64 | Apple Clang 21.0.0 | 1m | 110306 | 1,000,000 | 1,249,949 | 9.572 | 233,504,768 (222.7 MiB) | 44,214,819 | 1.0918 | Pass |
| macOS ARM64 | Apple Clang 21.0.0 | 1m | 84589 | 1,000,000 | 1,250,995 | 9.770 | 233,832,448 (223.0 MiB) | 44,225,994 | 1.0739 | Pass |
| Ubuntu ARM64 | GCC 13.3.0 | 100k | 110306 | 100,000 | 125,834 | 0.673 | 29,196,288 (27.8 MiB) | 4,447,579 | 0.0959 | Pass |
| Ubuntu ARM64 | GCC 13.3.0 | 100k | 84589 | 100,000 | 126,126 | 0.631 | 29,327,360 (28.0 MiB) | 4,444,512 | 0.0929 | Pass |
| Ubuntu ARM64 | GCC 13.3.0 | 1m | 110306 | 1,000,000 | 1,249,949 | 9.507 | 242,884,608 (231.6 MiB) | 44,214,819 | 1.4851 | Pass |
| Ubuntu ARM64 | GCC 13.3.0 | 1m | 84589 | 1,000,000 | 1,250,995 | 13.006 | 242,982,912 (231.7 MiB) | 44,225,994 | 1.5416 | Pass |

All four million-call runs also exceeded one million individual mutations. Each verified its full known key universe both before and after the final reopen, with writes following each intermediate reopen. These are application-level checks of logical state and recovered sequence under normal reopen. The measured million-call peak stayed below 232 MiB. The long workloads ran sequentially. Linux and macOS elapsed times reflect different filesystems and environments.

### Diagnostics and corrections

The earlier driver counted generated Gets inside its verification count and printed a fixed sync count. The fresh driver tracks the categories separately and checks their totals. It also retains the seed and checkpoint context for exceptions outside ordinary DB statuses. A deliberate setup failure with an invalid temporary directory returned a nonzero exit and printed `seed=1103 tier=10000 requested_ops=1 op=0 kind=setup last_reopen=0`. The explicit `--ops 123` reproduction succeeded and identified tier `1m` with 123 calls and 115 mutations. Temporary-directory cleanup now has explicit ownership, direct headers, and nonthrowing diagnostics. The CMake trailing blank line was removed.

Clang Static Analyzer reported zero diagnostics across the two changed test translation units. Formatting, workflow lint, source fingerprints and Git whitespace checks passed. No correctness discrepancy appeared in the verified differential runs. Full-scale sanitizer workloads, hosted CI for these changes, physical power loss, and acceptance of the separately reviewed crash harness remain open or outside this scope.

## Requirement traceability

| M1 requirement | Implementation | Prior evidence | Fresh M1.6.1–3 evidence | Status |
| --- | --- | --- | --- | --- |
| Slice, Status, coding and CRC32C | Public utilities and `src/util/` | M1.1 unit tests | Ordinary Debug regression | Verified in scope |
| Arena, versioned internal keys, sequence bounds, SkipList and MemTable | `src/db/internal_key.*`, `src/util/arena.*`, `src/memtable/` | M1.2 and M1.3 tests | Ordinary Debug regression and differential watermark checks | Verified in scope |
| Ordered batches and public Put, Delete, Get and reopen | `src/db/`, public headers | M1.4 and M1.5 unit and integration tests | Independent model, short tests, real POSIX long trials | Verified in scope |
| Conservative WAL framing, recovery and lock/sync contracts | `src/wal/`, Env, DB Open | M1.4 and M1.5 recovery and fault tests | Ordinary Debug regression and clean reopen/append trials | Verified for exercised cases |
| One million operations without flush (§10) | POSIX differential driver | Earlier native Release logs | Current-source Release runs on native Apple ARM64 and Ubuntu ARM64 | See fresh matrix |
| Process kill recovery (§10) | Pending separate harness review | Prior interrupted-session logs | Excluded | Pending |
| Physical power loss and full M4 injection | Later fault-model work | Process results provide different evidence | Outside this phase | Deferred |
| SSTables, flush, MANIFEST and CURRENT | M2 and later | Outside M1 | Outside this phase | Deferred |
| Final project stress, coverage and comparative measurements (§§8–11) | Later milestones | M1 scoped evidence | Outside this phase | Deferred |

At the end of M1.6.3, process-crash execution and final review were still pending.

## M1.6.4 · Reliability harness corrections

This phase began with the approved differential work and draft process-crash sources restored on `milestone/m1`, at `62c8deb940e0bfd485a46805349cacbfa5f14b4d`. There were six modified tracked files and ten untracked files. The earlier ancestry, M0 specification comparison, backup stash at `4e64da91b3105b0c1251c5de15639286061d4a80`, and all 71 entries in the previous differential manifest were verified before editing. The scope included corrective source review and ordinary tests. Process-crash execution was pending at that point.

### Findings and corrections

| Prior finding | Severity | Correction | Verification and remaining limitation |
| --- | --- | --- | --- |
| Default build and CI scheduled the draft | High | `LSMKV_ENABLE_CRASH_TESTS` defaults to `OFF` and gates both executables and discovery. | Full default builds and unfiltered CTest discovery verify ordinary scope. The opt-in configuration remained off for the correction phase. |
| Cleanup errors were discarded | Medium | The draft controller owns its fixture. It checks reap, close and cleanup results and reports failures with the scenario. An unconfirmed reap retains its fixture. | Ordinary tests exercise fixture isolation, explicit idempotent cleanup, and retention. Actual child failure and timeout paths await dedicated runtime verification. |
| Acknowledgment recorded requested sync only | Medium | The worker reports observed sync invocation outcomes with its events. It accounts for initialization separately and resets evidence before each write. Successful acknowledgment still follows a successful public write. | Ordinary fault-injection testing checks initialization, no-sync and successful sync writes, failed sync before publication, and separate recovery sync. Draft event exchange awaits execution. |
| The acknowledged prefix could hide reorder | Medium | A shared overwritten key and an order-dependent deletion distinguish the first two batches. A synchronous binary marker survives later changes. | The independent reference test reverses the same two batches and observes unequal expected states at equal sequence counts. The draft recovery result awaits execution. |
| WAL preservation asserted file length only | Medium | Exact bounded snapshots check paranoid rejection, normal repair, and rejection of complete invalid records. | Ordinary integration tests verify the bytes, output handle and subsequent append. The draft process-crash scenarios await execution. |
| Warning and portability concerns | Low | Added braces around GoogleTest macros, renamed the shadowing parameter, and used direct standard-library includes. | Compiler-only checks cover Apple Clang, Ubuntu GCC and Ubuntu Clang. Runtime behavior on supported OS and filesystem combinations awaits process-crash verification. |

The controller continues to use only its direct child and its private database. Receives retain an eight-second deadline per event. An explicit kill/reap attempt waits up to three seconds and failure is surfaced. The destructor can retry reaping on a failure path; if confirmation remains unavailable it retains the owned fixture and reports the scenario and error. CTest's 45-second outer timeout can interrupt the controller before destructors run. An uninterruptible OS call or abrupt controller exit can leave test-owned files. The worker still exits its parked phase on channel disconnect. These recovery and cleanup paths require a separate authorized runtime review.

The draft ready event carries the initialization sync outcome. Later events distinguish zero calls, one successful call, one failed call, and multiple calls. The controller checks the expected outcome for each acknowledgment or checkpoint. The failure regression exercises unsuccessful underlying sync on a normal DB write and confirms that no committed watermark advances before reopen. A subsequent recovery can legitimately include the complete uncertain record. Data visible after reopen provides logical recovery evidence; it cannot establish device-level persistence.

The private observer contract now specifies quiescent installation and replacement, borrowed-context lifetime and synchronization, and synchronous, `noexcept`, non-reentrant callbacks under the writer mutex. Normal DB instances leave the observer unset. The existing captured-watermark regression exercises all linked entries becoming visible together. The write path and production recovery policy retain their previous behavior.

### Corrected source snapshot

The newly recorded 74-file manifest SHA-256 is `51d6c32f51af76bc251832e0148a3d34ca7fe36bbd745ff217225d4314650160`. The manifest and path-level SHA-256 delta are retained in `build/m164/source.sha256` and `build/m164/manifest-delta.tsv`. The only production source difference from the previous differential snapshot is the private observer contract comment in `src/db/db_impl.h`. The four approved million-operation runs remain associated with the previous snapshot. The corrected snapshot has fresh ordinary 10K differential runs. There was no production behavior change requiring a repeat of the approved million-operation workloads.

### Ordinary regression results

| Platform | Preset | Compiler | Discovered | Passed | Failed | Skipped | CTest time |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| macOS ARM64 | debug | Apple Clang 21.0.0 | 126 | 126 | 0 | 0 | 7.51 sec |
| macOS ARM64 | release | Apple Clang 21.0.0 | 126 | 126 | 0 | 0 | 2.19 sec |
| macOS ARM64 | asan-ubsan | Apple Clang 21.0.0 | 126 | 126 | 0 | 0 | 14.19 sec |
| macOS ARM64 | tsan | Apple Clang 21.0.0 | 126 | 126 | 0 | 0 | 41.35 sec |
| Ubuntu ARM64 | debug | GCC 13.3.0 | 126 | 126 | 0 | 0 | 2.93 sec |
| Ubuntu ARM64 | release | GCC 13.3.0 | 126 | 126 | 0 | 0 | 0.72 sec |
| Ubuntu ARM64 | asan-ubsan | Clang 18.1.3 | 126 | 126 | 0 | 0 | 12.35 sec |
| Ubuntu ARM64 | tsan | Clang 18.1.3 | 126 | 126 | 0 | 0 | 18.22 sec |
| Emulated Ubuntu x86-64 | debug | GCC 13.3.0 | 126 | 126 | 0 | 0 | 15.42 sec |

Every run discovered exactly 126 unique tests, comprising 98 unit, 18 integration, eight reference, and two seeded differential tests. Total successful executions were 1,134. No sanitizer findings or compiler warnings were reported in the ordinary builds. The draft controller and worker were absent from all nine Ninja target listings and CTest discoveries, and neither executable was linked or run. The opt-in option remained `OFF`. Native runs used macOS 27.2.1 with CMake 4.3.3 and Ninja 1.13.2. Linux ran in Ubuntu 24.04.5 Docker containers with CMake 3.28.3 and Ninja 1.11.1.

Apple Clang 21.0.0, GCC 13.3.0 and Clang 18.1.3 passed warning-as-error, syntax-only checks of the draft sources. Clang Static Analyzer reported zero diagnostics across the two draft and three ordinary test translation units checked. Formatting, workflow lint, and whitespace checks passed. Static checks supply build-quality evidence. The child event, timeout and process recovery paths have no new runtime evidence.

### Commands for the correction snapshot

Native verification used new binary directories and the existing verified dependency sources. The checks below show default registration without passing the crash option.

```bash
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
shasum -a 256 -c build/m164/source.sha256
for preset in debug release asan-ubsan tsan; do
  dir="build/m164/$preset"
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" -B "$dir" "${args[@]}"
  cmake --build "$dir" -j2
  grep -x 'LSMKV_ENABLE_CRASH_TESTS:BOOL=OFF' "$dir/CMakeCache.txt"
  ninja -C "$dir" -t targets all
  ctest --test-dir "$dir" -N
  ctest --test-dir "$dir" -j1 -V --no-tests=error --output-on-failure
done
```

Inside `docker exec lsmkv-m164-arm64 bash -ec`, the same unfiltered build, discovery and test loop used the following setup. Emulated x86-64 used the Debug preset only. The workspace was mounted read-only and the input copies were checked before and after running.

```bash
mkdir -p /tmp/lsmkv-m164
cd /tmp/lsmkv-m164
cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
sha256sum -c /source/build/m164/source.sha256
for preset in debug release asan-ubsan tsan; do
  dir="build/$preset"
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src)
  fi
  if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  cmake --preset "$preset" "${args[@]}"
  cmake --build "$dir" -j2
  grep -x 'LSMKV_ENABLE_CRASH_TESTS:BOOL=OFF' "$dir/CMakeCache.txt"
  ninja -C "$dir" -t targets all
  ctest --test-dir "$dir" -N
  ctest --test-dir "$dir" -j1 -V --no-tests=error --output-on-failure
done
sha256sum -c /source/build/m164/source.sha256
```

Draft syntax checks used the command below with `xcrun clang++` on macOS and with `g++` and `clang++-18` in Ubuntu ARM64. The Linux GoogleTest include path was under `/source`. The executable definition is an inert placeholder for source checks.

```bash
gtest="$PWD/build/debug/_deps/googletest-src/googletest/include"
for source in tests/crash/{crash_recovery_test,crash_worker}.cc; do
  xcrun clang++ -fsyntax-only -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror \
    -Iinclude -Isrc -isystem "$gtest" '-DLSMKV_CRASH_WORKER="syntax-check-only"' "$source"
done
for source in tests/{integration/db_test,unit/temp_directory_test,fuzz/reference_model_test,crash/crash_recovery_test,crash/crash_worker}.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
    -Iinclude -Isrc -isystem "$gtest" '-DLSMKV_CRASH_WORKER="analysis-only"' '-DLSMKV_LOCK_PROBE="analysis-only"' \
    "$source" -o "build/m164/$(basename "$source" .cc).plist"
done
git diff --check
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
git rev-parse HEAD refs/stash
```

### Updated traceability

| Requirement | Current evidence | Status |
| --- | --- | --- |
| Ordinary suite passes | Nine default build and test runs with 126 tests each | Verified on correction snapshot |
| One million differential operations | Four previously approved POSIX Release runs on native macOS ARM64 and Ubuntu ARM64 | Verified on previous differential snapshot |
| Process-crash recovery without partial batches | Corrected draft plus ordinary sync, replay-fixture and byte-preservation coverage | Pending separate process execution and acceptance review |
| Physical power-loss durability | Outside the process-crash model and the current phase | Unverified |

The correction phase kept the crash option off. The next section records the separately authorized opt-in execution and its limitations.

## M1.6.4 · Process-crash runtime verification

Fresh opt-in verification used the corrected 74-file manifest, SHA-256 `51d6c32f51af76bc251832e0148a3d34ca7fe36bbd745ff217225d4314650160`. All entries matched the working tree and both Linux source copies. The review verified `milestone/m1` at `62c8deb940e0bfd485a46805349cacbfa5f14b4d`, approved ancestry through M1.4, the unchanged M0 specification, and backup stash `4e64da91b3105b0c1251c5de15639286061d4a80`. This verification phase changed only this report and the progress record.

The six earlier correction items were reviewed on the current source. Default build isolation, observed sync, replay ordering and exact WAL comparisons have runtime evidence. The warning fixes built without compiler warnings across the matrix. The controller confirmed direct-child reaping in every scenario, and the positive cleanup audit verified fixture removal. The cleanup fault paths have source-review evidence only. No blocking source defect was identified on the tested platforms.

### Results

| Platform | Preset | Compiler | Passed / discovered | CTest time |
| --- | --- | --- | ---: | ---: |
| Native macOS ARM64 | debug | Apple Clang 21.0.0 | 17 / 17 | 0.85 s |
| Native macOS ARM64 | release | Apple Clang 21.0.0 | 17 / 17 | 0.93 s |
| Native macOS ARM64 | asan-ubsan | Apple Clang 21.0.0 | 17 / 17 | 1.09 s |
| Native macOS ARM64 | tsan | Apple Clang 21.0.0 | 17 / 17 | 1.80 s |
| Ubuntu ARM64, Docker | debug | GCC 13.3.0 | 17 / 17 | 0.14 s |
| Ubuntu ARM64, Docker | release | GCC 13.3.0 | 17 / 17 | 0.10 s |
| Ubuntu ARM64, Docker | asan-ubsan | Clang 18.1.3 | 17 / 17 | 0.28 s |
| Ubuntu ARM64, Docker | tsan | Clang 18.1.3 | 17 / 17 | 0.36 s |
| Emulated Ubuntu x86-64, Docker | debug | GCC 13.3.0 | 17 / 17 | 1.25 s |

All 153 matrix executions passed, with zero failures, skips, compiler warnings, or reported sanitizer findings. All nine runs produced identical per-scenario acknowledgment counts, sequence numbers, and repair decisions. A separate native Debug `AfterAck` cleanup audit passed in 0.05 s. The audit contributes one additional execution and leaves the distinct scenario count at 17.

The separately recorded 1,134 ordinary executions came from the same corrected source with the crash option off. Their target listings and unfiltered CTest discovery showed 126 ordinary tests per configuration and no crash targets or test cases. The unchanged GitHub Actions jobs use the same default configure and unfiltered test path. This review checked CI configuration locally. No new GitHub Actions run was part of this review. Earlier syntax-only checks and static analysis remain compile-time evidence. The four million-operation Release runs remain tied to the previous manifest `377290f173c27a4db29fabb45b2e8464ea792f6a55281e18d8e3880a6ff49ada`. The intervening production source change is a private observer contract comment, so this phase did not repeat those runs or transfer their evidence to the corrected snapshot.

### Observed recovery

| Controlled boundary | Cases per run | Recovered sequence | Sequence after append and strict reopen | Observed behavior |
| --- | ---: | ---: | ---: | --- |
| Preparation and before the first header write | 4 | 8 | 9 | The WAL remained equal to the acknowledged prefix. |
| Partial header, header only, partial payload, incomplete fragmented batch | 4 | 8 | 9 | Paranoid open rejected the tail and preserved all bytes. Normal open restored the exact prefix and exposed none of the in-flight mutations. |
| Complete unacknowledged record, including sync and publication boundaries | 7 | 12 | 13 | Recovery replayed all four in-flight mutations in order. Complete WAL bytes were preserved. |
| After acknowledgment | 1 | 12 | 13 | Recovery retained the additionally acknowledged synchronous batch. |
| Injected append failure after the complete record reached the file | 1 | 12 | 13 | The worker reported an error without acknowledgment, and recovery replayed the complete uncertain record. |

Each case recorded one successful synchronous acknowledgment and one acknowledgment with no sync invocation for the two baseline batches. `AfterAck` recorded a second successful synchronous acknowledgment. The controller validated the underlying WAL sync result at each checkpoint where it expected a sync, including successful calls at the post-sync boundaries. The ordinary regression separately checks a failed underlying sync and publication behavior. Process termination leaves the operating system and its caches alive. Successful sync evidence establishes the return outcome of the delegated operation under the tested environment. Physical power-loss durability, storage-device behavior and later fault-model testing remain unverified.

### Acceptance traceability

| Requirement | Evidence | Status |
| --- | --- | --- |
| 1. Acknowledged writes survive | Each case verified the two acknowledged batches through public reads, including a persistent binary marker. `AfterAck` verified the third. | Verified for process termination |
| 2. Incomplete logical batches remain invisible | All four torn cases checked the old value, the deletion target, and absence of new binary and empty-value entries. The independent sequence stayed at 8. | Verified for the tested boundaries |
| 3. Replay preserves logical order | The map oracle applied acknowledged messages in order. Shared overwrite and deletion outcomes depend on order. The ordinary model regression confirms reversing the two batches changes the expected state at an equal sequence. | Verified |
| 4. Committed sequence matches independent history | The controller compared the committed watermark to the oracle's mutation count before and after another write. The observed transitions were 8 to 9 or 12 to 13. | Verified |
| 5. Rejected recovery preserves WAL bytes | Paranoid rejection of each torn fixture preserved its entire byte snapshot and returned no handle. The ordinary complete-corruption regression separately checks rejection and byte preservation in both modes. | Verified for covered cases |
| 6. Repair preserves the validated prefix | Normal recovery reduced each torn WAL to the byte-for-byte baseline. The recovery assertions also checked expected DB contents. | Verified for covered cases |
| 7. Recovered DB accepts a subsequent write | Every scenario appended a valid synchronous write and verified expected contents and committed sequence on a second, paranoid reopen. | Verified |
| 8. Sync request and successful sync are distinct | The worker observed delegated WAL sync results. The parent separately checked initialization, no-call, successful sync, and acknowledgment events. The ordinary regression covers failed sync. | Verified under the test assumptions |
| 9. Resource ownership and cleanup errors | All cases confirmed their own worker's termination and reap. The extra test checked removal of the owned fixture. Error reporting and retention on unconfirmed reap were reviewed in source. | Successful cleanup verified. Forced reap, close, removal, timeout and channel-disconnect failures remain pending. |
| 10. Fixtures are isolated | Each test used a unique owned temporary directory and signaled only its directly spawned child. A sentinel beside the fixture was the sole remaining entry after the audit, with its original bytes. Linux mounted the checkout read-only. | Verified for tested runs |

The controller uses eight-second receive deadlines, a three-second reap attempt, and a 45-second CTest timeout. Abrupt test-controller exit can bypass cleanup. Physical-write checkpoints are tied to this fixture's expected WAL layout, with explicit extent assertions at the torn and completed fragmented boundaries. Emulated x86-64 Release and sanitizer presets were outside this matrix. The original specification's §10 lists ordinary unit tests, kill -9 recovery, and a million differential operations without flush. The report now provides evidence for each on its respective snapshot. The scoped recommendation is to accept the M1.6.4 process-crash evidence, with cleanup-error execution pending separately. Final M1 approval remained open after that verification phase.

### Reproduction commands

On native macOS ARM64, the opt-in builds used dedicated directories and cached dependency sources. Build and discovery output and verbose CTest logs are retained under those directories.

```bash
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
shasum -a 256 -c build/m164/source.sha256
for preset in debug release asan-ubsan tsan; do
  dir="build/m164-crash/$preset"
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" -B "$dir" -DLSMKV_ENABLE_CRASH_TESTS=ON "${args[@]}"
  cmake --build "$dir" -j2 --target lsmkv_crash_tests > "$dir/build.log" 2>&1
  ctest --test-dir "$dir" -N -L '^crash$' > "$dir/discovery.log"
  ctest --test-dir "$dir" -j1 -V -L '^crash$' --no-tests=error --output-on-failure > "$dir/ctest.log" 2>&1
done
```

Linux used disposable Ubuntu 24.04.5 Docker containers with two CPUs and 2 GiB RAM each. The checkout was mounted read-only at `/source`. Both installed `ca-certificates cmake ninja-build g++`. ARM64 also installed `clang-18 libclang-rt-18-dev`. The following commands ran inside `docker exec lsmkv-m164-run-arm64 bash -ec`. The emulated x86-64 container `lsmkv-m164-run-amd64` ran the same commands for Debug only. The per-preset logs were copied to `build/m164-crash/ubuntu-arm64` and `build/m164-crash/ubuntu-amd64` before removing those containers.

```bash
mkdir -p /tmp/lsmkv-m164-crash
cd /tmp/lsmkv-m164-crash
cp -R /source/{CMakeLists.txt,CMakePresets.json,include,src,tests} .
sha256sum -c /source/build/m164/source.sha256 > source-check.log
for preset in debug release asan-ubsan tsan; do
  dir="build/$preset"
  mkdir -p "$dir"
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src)
  fi
  if [[ "$preset" == asan-ubsan || "$preset" == tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  cmake --preset "$preset" -DLSMKV_ENABLE_CRASH_TESTS=ON "${args[@]}" > "$dir/configure.log" 2>&1
  cmake --build --preset "$preset" --target lsmkv_crash_tests > "$dir/build.log" 2>&1
  ctest --test-dir "$dir" -N -L '^crash$' > "$dir/discovery.log"
  ctest --test-dir "$dir" -j1 -V -L '^crash$' --no-tests=error --output-on-failure > "$dir/ctest.log" 2>&1
done
sha256sum -c /source/build/m164/source.sha256 > /dev/null
```

The additional native Debug cleanup audit set `TMPDIR` explicitly and checked both directory entries and sentinel contents. The audit log is `build/m164-crash/cleanup-audit.log`.

```bash
set -e
audit_dir=$(mktemp -d /tmp/lsmkv-m164-audit.XXXXXX)
trap 'rmdir "$audit_dir" 2>/dev/null || :' EXIT
printf 'unrelated sentinel\n' > "$audit_dir/sentinel"
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
TMPDIR="$audit_dir" ctest --test-dir build/m164-crash/debug -j1 -V -L '^crash$' -R 'AfterAck' --no-tests=error --output-on-failure > build/m164-crash/cleanup-audit.log 2>&1
test "$(ls -A "$audit_dir")" = sentinel
test "$(cat "$audit_dir/sentinel")" = 'unrelated sentinel'
printf '\nAudit confirmed that only the unchanged sentinel remained.\n' >> build/m164-crash/cleanup-audit.log
rm "$audit_dir/sentinel"
```

## M1.6.5 final verification and publication candidate

### Source correspondence

| Evidence | Source identity | Scope |
| --- | --- | --- |
| Million-operation Release acceptance | `377290f173c27a4db29fabb45b2e8464ea792f6a55281e18d8e3880a6ff49ada` | 71 inputs, before reliability corrections. Four passing runs used seeds 110306 and 84589 on both ARM64 platforms. Totals were 4,000,000 generated API calls, 5,001,888 mutations, 6,263,898 additional verification reads, and 20 reopens. All generated writes used `sync=false`. |
| Corrected ordinary acceptance | `51d6c32f51af76bc251832e0148a3d34ca7fe36bbd745ff217225d4314650160` | 74 inputs, 126 tests across nine configurations. Correction changes included opt-in gating, stronger crash assertions and fixture ownership, plus a private observer contract comment. |
| Process-crash acceptance | Same corrected 74-file manifest | 17 scenarios across nine opt-in configurations. The separate positive cleanup audit is additional evidence. |
| Final M1.6.5 publication candidate | Same corrected 74-file manifest | Identical code, tests and build inputs. M1.6.5 changed documentation only. Its full path-and-content inventory, including documentation and repository metadata, is recorded locally in `build/m165/publication.sha256`. |

The earlier differential and corrected source manifests are retained in `build/m16-diff/source.sha256` and `build/m164/source.sha256`. The file-level change record is `build/m164/manifest-delta.tsv`. The only production source difference between those manifests is the observer contract comment in `src/db/db_impl.h`. Relative to M1.5 HEAD, the candidate already had two private observer events after sync and after commitment. Public Open leaves the observer unset. No production change in this phase required new crash or million-operation executions.

### Fresh ordinary regression

Native macOS ARM64 used Apple Clang 21.0.0. Fresh build directories discovered exactly 126 tests each with the crash option defaulting to OFF, comprising 98 unit, 18 integration, eight reference, and two seeded differential tests. The crash targets and cases were absent from all four Ninja target listings and CTest discoveries.

| Preset | Passed / discovered | Failed | Skipped | CTest wall time |
| --- | ---: | ---: | ---: | ---: |
| Debug | 126 / 126 | 0 | 0 | 4.91 s |
| Release | 126 / 126 | 0 | 0 | 1.74 s |
| ASan+UBSan | 126 / 126 | 0 | 0 | 13.08 s |
| TSan | 126 / 126 | 0 | 0 | 38.04 s |

All 504 executions passed with no compiler warnings or reported sanitizer findings. Linux results in the earlier matrices remain associated with the identical build inputs. Hosted CI on the publication candidate, native x86-64, and emulated x86-64 Release and sanitizers were unexecuted in M1.6.5.

### Concurrent correctness and resolved defects

The ordinary suite checks release/acquire traversal, history-sensitive MemTable reads, and a reader pinned to the old watermark at seven writer checkpoints, including partial physical linkage. A concurrent workload checks four writers and three readers, compares each writer's operation stream with replay order, and verifies final values and sequence after reopen. The earlier M1.3 and M1.5 repetition evidence is separate from both acceptance totals. [M1.3 concurrency evidence](progress.md#concurrent-repetitions-and-resource-measurements) · [M1.5 integration evidence](progress.md#coverage-and-review)

Earlier reviews corrected directory initialization after a competing LOCK creation, closed a dangling diagnostic-view lifetime gap, kept low-memory failures before WAL writes, separated generated and verification read counts, isolated the crash suite from default CI, and strengthened crash assertions to check observed sync, order, and exact bytes. The correction sections give the associated regression evidence. M1.6.5 found no new mandatory acceptance blocker.

## Final M1 requirement traceability

**D** denotes the 71-file differential snapshot above. **R** denotes the corrected 74-file ordinary and process-crash snapshot. **F** denotes the final candidate with build inputs identical to R and the documentation changes described above. Decisions refer to numbered entries in [design.md](design.md). Test suites below are under [tests](../tests).

| Requirement or source | Implementation | Test or acceptance evidence | Snapshot | Verification status | Known limitations |
| --- | --- | --- | --- | --- | --- |
| §3 and §5, decision 6. Binary Slice ordering, borrowing, and copying | `include/lsmkv/slice.h` | `SliceTest`, binary DB operations | R, F | Implemented and verified | Borrowed bytes need stable live storage. |
| §5, decision 6. Status classes, owned diagnostics, and allocation-free exhaustion | `status.h`, `src/util/status.cc` | `StatusTest`, injected DB preparation failures | R, F | Implemented and verified | Utility APIs that allocate can throw under their documented contracts. |
| §5, decision 6. Little-endian fixed encoding and bounded canonical varint decoding preserve outputs on failure | `src/util/coding.*` | `CodingTest`, malformed batch and MemTable decoding | R, F | Implemented and verified | Decode views borrow input bytes. |
| §§5, 13, decision 7. Portable Castagnoli CRC, incremental updates, mask, guarded ARM64 and SSE4.2 dispatch | `src/util/crc32c.*` | `Crc32cTest`, known vectors and backend parity on reported platforms | R, F | Implemented and verified | x86-64 execution was emulated. CRC detects accidental corruption with a finite collision rate. |
| §4.1, decisions 1 and 9. Eight-byte trailers, binary ascending key and descending sequence/type order, seek boundaries | `src/db/internal_key.*` | `InternalKeyTest`, known bytes and independent comparator | R, F | Implemented and verified | Sequence 0 is reserved for empty state and seeks. |
| §§4.1, 4.3, decisions 1 and 16. One monotonic sequence per mutation, checked contiguous ranges through 2⁵⁶ − 1 | `internal_key.*`, `db_impl.cc`, `log_recovery.cc` | `SequenceReservationTest`, `LogRecoveryTest`, differential and crash watermark checks | D, R, F | Implemented and verified | Exhaustion rejects the write. Historical versions remain retained. |
| §§4.2, 5, decision 8. Arena blocks, dedicated large allocations, alignment, stable ownership and accounting | `src/util/arena.*` | `ArenaTest`, prepared MemTable ownership | R, F | Implemented and verified | Accounting tracks arena capacity. RSS includes more than arena blocks. |
| §§4.2, 5, decisions 10–11. Skip list with height 12, branching factor 4 and release/acquire links | `src/memtable/skiplist.h` | `SkipListTest`, concurrent traversal and ordering | R, F | Implemented and verified | Fixed 12-link array per node. Writer serialization and whole-table lifetime are required. |
| §§4.2, 4.7, decision 12. Bounded in-memory records and historical reads that distinguish value, tombstone, and miss | `src/memtable/memtable.*` | `MemTableTest`, version history, binary records, maximum value and malformed entries | R, F | Implemented and verified | No flush or individual reclamation in M1. |
| §§3, 4.3, decisions 3 and 13. Ordered, owning WriteBatch, latched failure, checked format and approved 64 KiB/64 MiB/128 MiB/1,048,576 limits | `write_batch.h`, `src/db/write_batch*`, `storage_limits.h` | `WriteBatchTest`, maximum key/value, arithmetic, decode failure, empty and repeated operations | R, F | Implemented and verified | Limits are ceilings under available memory. The future group-commit target is an aggregation target. |
| §§5–6, decision 14. POSIX and deterministic in-memory filesystem operations for M1, bounded I/O and handle ownership | `env.h`, `src/util/env_{posix,mem}.cc` | `EnvTest`, retry/error and lock tests, DB integration on both backends | R, F | Implemented and verified | MemEnv is in-memory. Network filesystems and asynchronous services are outside this evidence. |
| §4.3, decision 15. Checksummed WAL framing, fragmentation, exact block offsets, bounded reads/writes | `src/wal/log_{format.h,reader.cc,writer.cc}` | `LogWriterTest`, `LogReaderTest`, exact headers, fragments and checksum cases | R, F | Implemented and verified | Logical record assembly is bounded at 128 MiB. |
| §§4.3, 4.11, decisions 2 and 16. Replay only complete validated batches in sequence, classify clean/torn/corrupt tails | `src/wal/log_{reader,recovery}.cc`, DB Open | Byte-cut, fragmentation, invalid sequence and complete corruption tests, opt-in process cases | R, F | Implemented and verified | Physical tampering that resembles an incomplete structural EOF can be indistinguishable from an interrupted append. |
| §§4.3, 4.11, decisions 2 and 16. Normal repair preserves valid bytes, paranoid rejects incomplete tails, both reject complete corruption | `log_recovery.cc`, DB Open | `NormalRepairPreservesExactValidPrefix`, `RejectsCompleteCorruptionWithoutReturningPartialState`, process torn-tail checks | R, F | Implemented and verified | A later sync failure can leave successful truncation in place. |
| §§2–3, decisions 2, 14 and 17. Persistent LOCK inode, exact directory layout, exclusive ownership, fail-closed initialization | `db_impl.cc`, `env_posix.cc` | Creation flags, competing lock creation, same-process and cross-process conflicts, and initialization failure tests | R, F | Implemented and verified | Advisory protocol assumes cooperating participants and supported local filesystems. |
| §§3, 10, decisions 6 and 19. Open, Put, Delete, Write, Get, RAII and reopening with output, binary and error contracts | `include/lsmkv/db.h`, `options.h`, `db_impl.cc` | `DBTest`, `DBPosixTest`, README example, differential | D, R, F | Implemented and verified | Custom Env and inputs must outlive use. Finish public calls before destruction. |
| §§4.2, 4.7, decisions 3, 18 and 19. Serialized writer prepares all resources before I/O and publishes with one committed watermark | `DBImpl::Write`, `MemTable::PrepareBatch`, `PublishPreparedBatch` | Preparation failure and captured-watermark tests, concurrent writers/readers and recovery | R, F | Implemented and verified | Atomic visibility is per batch at a captured watermark. Separate Gets can capture different sequences. |
| §§4.3, 4.11, decisions 3, 15 and 19. Uncertain I/O disables writes and preserves visible state until validated reopen | `DBImpl::Write`, `LogWriter`, DB Open | `UncertainWritesPoisonAndMayReplayCompleteBatch`, observed-sync regression, `FailedComplete` | R, F | Implemented and verified | A failed call can replay as a whole batch. No automatic retry or deduplication. |
| §§4.3, 4.11, 13, decisions 4, 14 and 17. Strong platform sync and namespace ordering, no weak macOS fallback | `env_posix.cc`, DB Open and Write, `LogRecovery::Reopen` | `PosixSyncReportsPlatformSupportAndErrors`, init and sync failure tests, observed delegated sync in process cases | R, F | Implemented and verified | Verification covers syscall outcomes and fault paths on tested hosts, with no physical power-loss evidence. |
| §§4.11, 13. Physical power-loss durability under filesystem and device assumptions | Strong-sync path above | No physical power-loss experiment | R, F | Implemented but unverified | Process termination leaves OS caches running. M4 simulated persistence is a separate model. |
| §§8, 10, decision 5. Ordinary component and DB regression, including concurrency and corruption | CMake presets, `tests/unit`, `tests/integration` | 126 ordinary tests across nine configurations, 504 extra native reruns; concurrency and sanitizer evidence | R, F | Implemented and verified | Final scale and additional platforms remain separate. |
| §§8, 10, decision 5. Seeded differential acceptance with at least one million calls without flush | `tests/fuzz/`, independent map oracle | Four million-call Release trials, and separate ordinary 10K cases | D, R, F | Implemented and verified | Long runs used non-sync generated writes. No public iteration across unknown keys. |
| §§4.11, 8, 10, decision 20. Kill -9 recovery keeps acknowledged writes and whole ordered batches | `tests/crash/`, `tests/support/replay_fixture.h` | 17 scenarios, 153 executions, recovery and post-recovery append checks | R | Implemented and verified | Deterministic single-WAL process cases. No power-cut or broad fault-model evidence. |
| Decision 20. Isolated opt-in fixtures, worker ownership and cleanup/error reporting | CMake crash option, `tests/crash/`, `TempDirectory` | Default exclusion, child reaping, sentinel cleanup and ordinary owner tests | R, F | Implemented and partially verified | Forced cleanup errors and exceptional timeout/disconnect paths remain open for M4. |
| §§7, 12, M0 contracts. C++17 build, pinned dependencies without storage libraries, docs and local/CI presets | Root CMake, presets, CI, repository docs | Fresh default builds, format and workflow lint, repository inventory | F | Implemented and verified | Hosting the candidate requires a commit/push and checking its CI run. |
| §6 time and asynchronous scheduling services | M1 Env covers the synchronous file path | Future background work will need a clock/scheduler contract | F | Not implemented | §10 M1 does not use these services. |
| §§4.5–4.7, 4.9, 10 M2. SSTables, restart blocks, L0 reads, flush, manifests, VersionSet and SSTable tooling | No M1 implementations | Proposed M2 plan | F | Deferred by specification | Format and publication decisions precede implementation. |
| §§4.5–4.10, 4.12, 10 M3. Compaction, filters, caches, snapshots, iterators, stats and throttling | No M1 implementations | Later milestone acceptance | F | Deferred by specification | M2 provides the underlying ordered file and version machinery. |
| §§4.4, 5–6, 8–11, 10 M4. Group commit, fault environment, randomized persistence faults, benchmark histograms, coverage and benchmark campaign | Deterministic M1 test shims only | No full fault model, final 50M fuzz campaign, 10,000 crash points, coverage target or benchmarks | F | Deferred by specification | M1 timings are correctness-run resource measurements. |
| §5 shared hash, Logger and background execution utility | No standalone M1 implementations | Later filters, diagnostics and flush scheduling need their own contracts and tests | F | Not implemented | The M1 §10 component list does not require these standalone utilities. |
| §10 M5. Optional RESP, compression and parallel compaction | No M1 implementations | Optional later milestones | F | Deferred by specification | Embedded C++ API only. |

### Final verification commands

The final native regression started from new binary directories and used cached dependency sources. The exact test sets are recorded in `build/m165/<preset>/discovery.log` and actual outcomes in `ctest.log` beside each discovery file.

```bash
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
shasum -a 256 -c build/m164/source.sha256 > build/m165-source-check.log
for preset in debug release asan-ubsan tsan; do
  dir="build/m165/$preset"
  mkdir -p "$dir"
  args=(-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [[ "$preset" == release ]]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" -B "$dir" "${args[@]}" > "$dir/configure.log" 2>&1
  cmake --build "$dir" -j2 > "$dir/build.log" 2>&1
  grep -x 'LSMKV_ENABLE_CRASH_TESTS:BOOL=OFF' "$dir/CMakeCache.txt"
  ninja -C "$dir" -t targets all > "$dir/targets.log"
  ctest --test-dir "$dir" -N > "$dir/discovery.log"
  if rg 'ProcessCrashTest|lsmkv_crash_(worker|tests)' "$dir/targets.log" "$dir/discovery.log"; then exit 1; fi
  ctest --test-dir "$dir" -j1 --no-tests=error --output-on-failure > "$dir/ctest.log" 2>&1
done
git ls-files --cached --others --exclude-standard include src tests | sort -u | rg '\.(cc|h)$' | xargs /opt/homebrew/opt/llvm/bin/clang-format --dry-run --Werror
actionlint
git diff --check
git --no-optional-locks status --short --branch --untracked-files=all
git rev-parse HEAD 'm0^{commit}' refs/stash
git diff --exit-code m0 -- PROJECT_A_LSM_KV_SPEC.md
git diff --cached --exit-code
```

### Public API example verification

The native Debug library was linked with a C++ source file extracted verbatim from the README. Compilation used warnings as errors. The program exited zero and printed the following.

```text
Recovered greeting=hello, counter=1, obsolete=NotFound
```

The owned database contained only `000001.log` and `LOCK`. The temporary parent was removed on shell exit.

```bash
set -e
dir=build/m165/example
mkdir -p "$dir"
awk '/^## Public API example/ { section = 1 } section && /^\x60\x60\x60cpp$/ { code = 1; next } code && /^\x60\x60\x60$/ { exit } code { print }' README.md > "$dir/readme-example.cc"
test -s "$dir/readme-example.cc"
xcrun clang++ -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror -pthread -Iinclude "$dir/readme-example.cc" build/m165/debug/liblsmkv.a -o "$dir/readme-example"
example_dir=$(mktemp -d /tmp/lsmkv-m165-example.XXXXXX)
trap 'rm -rf "$example_dir"' EXIT
"$dir/readme-example" "$example_dir/db" > "$dir/output.log"
ls -A "$example_dir/db" > "$dir/directory.log"
```

### Repository hygiene

Compared the tracked diff and untracked candidate paths against the approved work. The proposed change consists of source, headers, tests, CMake and documentation. The candidate inventory contains no generated executables, dependencies, test databases, WALs, core files, or machine caches. A local scan of the candidate text found no common private-key or credential markers. The existing ignore file covers the build tree, CMake user presets, compilation databases at the root, profiling outputs and common local caches. The example and verification logs remain under ignored build directories. No files were staged.

```bash
git ls-files --modified --others --exclude-standard -z | xargs -0 file
git check-ignore build/m165/debug/liblsmkv.a build/m165/example/readme-example CMakeUserPresets.json .cache/file sample.profraw compile_commands.json
```

### Final acceptance checklist

- [x] §10 M1 components and single-WAL DB are implemented.
- [x] Ordinary tests pass with crash targets excluded by default.
- [x] The approved kill -9 evidence passes on the recorded opt-in matrix.
- [x] Four independent-model Release runs passed one million generated calls without flush.
- [x] The final README example compiled and verified recovered values and deletion.
- [x] Original specification, milestone ancestry, and backup stash are preserved.
- [ ] Repository owner reviews the final proposed change and approves publication.
- [ ] Hosted CI passes on the owner-published commit.

**Recommendation.** Approve M1 for publication from the verified candidate after owner review and hosted CI. Carry forced resource-error and exceptional controller paths to M4, preserve the physical power-loss evidence gap, and keep the documentation within the M1 storage scope.
