# M2.5 · Private adoption, recovery and integrated point reads

## Baseline and plan

M2.5 started on a clean `milestone/m2` at accepted M2.4 `b4216574e5a88a425f1daf4cab73a0273f55757d`. The published M1 commit is `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. Accepted M2.0–M2.3 are ancestors of HEAD. The repository-local author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. M0/M1 tag objects and the existing stash were recorded before implementation.

The implementation sequence was a private directory and lock gate, WAL inspection with distinct sealed and active roles, committed metadata recovery and guarded refresh, then ordered point reads and tests. `m2::RecoveredDB` is available through a private header. Public `DB::Open` still opens M1. The private handle exposes reads and a captured-sequence test entry point. It has no write API. Actual WAL rotation, write acknowledgement, flush scheduling, file retirement during a live handle, and background concurrency belong to M2.6. [M2.5 gate](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [Accepted M2.4 metadata](m2-4-assessment.md)

## Directory classification and adoption

| Observed state | Result |
| --- | --- |
| Missing or empty with creation disabled | NotFound before acquiring or creating LOCK. |
| Missing or empty with creation enabled | Bootstrap requires an initially empty listing, this acquisition creating LOCK, and a LOCK-only re-list under that ownership. A returned mkdir failure stops that attempt. A surviving empty directory can be opened on retry. |
| Populated directory without LOCK | Corruption before invoking the lock API. |
| Inherited LOCK-only | Corruption under either create flag. WAL1 is not invented. |
| LOCK and WAL1 without CURRENT | Legacy adoption is eligible only with the exact allowed bootstrap artifacts. Existing final bootstrap MANIFEST must contain exactly the initial snapshot. |
| CURRENT present | Rooted recovery uses M2.4 freshness, manifest selection, and exact committed extent. Other names do not select authority. |
| CURRENT absent with either guard name or other unrooted evidence | Corruption. Scratch names confer no authority. |
| Existing eligible database with `error_if_exists` | InvalidArgument before upgrade, repair or publication. |
| Unknown entries in rooted directory | Remain in place unless a name is an explicitly classified engine-owned canonical artifact. |

The private native listing refuses a symlink at the final directory component. Required regular files use the established no-follow Env opens. Ancestor paths use native traversal and the configured Env. A custom Env owns equivalent path and type semantics. The original M1 directory entry point retains its behavior. Both DB paths contend on the same persistent LOCK inode.

Adoption scans the original WAL1 through stable physical EOF. Only complete, correctly framed, checksummed and canonically decoded batches contiguous from sequence 1 are accepted. Complete legal framing padding at EOF is eligible. A suspicious structural tail, checksum error, invalid logical batch or discontinuity gives Corruption with `000001.log`, an offset where available, and the accepted offline repair reference. A read, resource, or extent error prevents adoption. Validation precedes namespace barriers and synchronization. The adopted Version uses F=0, A=1, N=3 and E at initial SnapshotEnd. The original WAL is synced as-is and retained. Successful root and separate guard settlement then expose the private handle. [Offline separate-copy repair procedure](m2-storage-spec.md#m1-adoption-and-operator-repair)

## Native recovery and failure boundaries

1. Read the selected CURRENT, guard and manifest through M2.4 under LOCK. Reserve a fresh manifest ID above both the persisted floor and every observed canonical numbered artifact. Check publication and file-ID capacity. Determine which obsolete names would be eligible for removal.
2. Validate each authoritative SSTable's type, exact size, footer, index and terminal separator. Full verification is required for paranoid Open or before eligible numbered WAL/SSTable cleanup. Validate all required sources before modifying any persistent database file.
3. Replay the sealed log through clean physical EOF from F to exactly T. Replay the active fence [0,W) from the Version seed and require exact batch end and sequence D. Finish building private MemTables before persistence. The active inspection and any repair share one append handle.
4. Above W, retain contiguous complete batches through the first bad logical record. Normal mode may truncate the invalid suffix at the last complete batch end. Paranoid mode rejects it. I/O, short required reads and apparent extent changes cannot authorize repair. Pending bootstrap allows only legal complete padding beyond its fence. It does not admit later batches while the first guard is unsettled.
5. After read-only validation, reestablish directory and parent barriers and settle a checked pending guard as applicable. Repair only the accepted suffix, sync even a clean active WAL, and verify the resulting extent. Publish a fresh numbered snapshot with the recovered W/D. Successful guard settlement is required before removal of obsolete numbered files.
6. Delete only classified unreferenced canonical names and eligible stages, after persisting the raised floor. Sync the directory after any cleanup attempt. Record cleanup errors internally for later reopen. The recovery plan, active and sealed pins, and settled Version become observable only at successful Open. A failed Open preserves the previous output object and can leave an allowed WAL truncation or newer durable root.

The role scanner uses bounded absolute WAL segments. A suffix starting within a physical block keeps the original block grid, including zero padding and the header-only FIRST case. The prefix is never satisfied by an otherwise valid earlier batch boundary. The decoder checks a whole WriteBatch and all sequence arithmetic before using MemTable prepared nodes. Active and sealed batches retain original sequence numbers and historical entries. C equals the last recovered active batch or the Version seed when the active WAL is empty. The private path can reconstruct the maximum sequence on seeded fixtures. Admission of subsequent writes is outside this milestone.

Every failed or abandoned publication preserves needed files. A later Open selects persistent authority again. Fixed staging cleanup uses the M2.4 capacity and validation gates. No referenced WAL or installed SSTable is retired by a live read handle. The existing M2.4 exception latch, guard validation and manifest replay behavior are preserved.

## Integrated reads and integrity boundary

The recovered read view is immutable for the life of the private handle. Readers consult active then sealed MemTables, then L0 from newest generation to oldest. Files within a generation are searched in ascending internal-key range order. The sequence-band invariants justify the first visible result. Candidate files use inclusive user ranges, a historical sequence bound, and the production SSTable lower-bound reader. A newer tombstone terminates the search. Empty values, missing keys and errors are distinct. Errors and misses preserve the caller's value.

The view owns const MemTable and Version pins, retaining historical internal records and borrowed slices until copied. Each lookup owns at most one transient SSTable reader and index at a time. Concurrent reads share only immutable state and independently opened SSTable handles. Destruction requires caller quiescence and releases LOCK after the pins. There is no M2.5 writer or background worker. The existing M1 prepared-batch implementation and public API remain intact.

Normal Open validates eager SSTable metadata and verifies data blocks reached by ordinary reads. A checksum-valid but internally inconsistent index can route a lazy lookup past a qualifying entry or tombstone. The integrated test deliberately reproduces that miss and verifies rejection in paranoid Open and before orphan data-file cleanup. Full Verify checks the entire block scan and exact descriptor values. The behavior follows the accepted integrity model and does not imply whole-file validation on normal Open. CRC32C does not authenticate a structurally consistent replacement. [Accepted boundary](m2-2-assessment.md#deliberate-validation-boundary) · [Cleanup policy](m2-storage-spec.md#corruption-cleanup-and-operating-bounds)

## Acceptance matrix

| M2.5 criterion | Evidence |
| --- | --- |
| Private activation and preservation of public M1 | The existing DB implementation and public headers remain byte-identical. The user-facing tests and differential engine still invoke M1. The private path has no writer. Native symbol inspection checks that the M1 differential binary does not link the M2.5 entry point. |
| Directory grammar, flags and locking | Fresh/absent/empty, LOCK-only, missing LOCK, bad root evidence, initial interrupted stages, nonregular paths, `error_if_exists` and both competing opener orders are exercised. |
| Strict adoption and physical preservation | Native fixture creation through the published M1 binary, plus permanent tests using public M1, cover empty, binary, repeated mutations, tombstones, 1 MiB values and multibatch history. The native compatibility probe compares input WAL hashes and confirms that the published M1 binary rejects the adopted directory. |
| Committed metadata and dependencies | The M2.4 publisher and reader are reused. Tests cover a root disagreement, invalid CURRENT, committed MANIFEST cuts, and checksummed complete plus partial records beyond E. Required WAL and SST files cannot be replaced by unreferenced records. |
| Exact sealed and active replay | Fixtures exercise two live WALs, two overlapping L0 generations, historical versions, binary records and sequence preservation. Sealed-cut or overlapping sequences and bad active fences are rejected. |
| Durable endpoints and suffix handling | A fragmented required batch, invalid endpoints inside partial fragments, a clean earlier batch ending below W, mismatched D, corruption below W and maximal sequence arithmetic are covered. Normal repair retains only a contiguous complete prefix on the inspected handle. Strict mode keeps malformed bytes intact. Backing read errors cannot authorize repair. |
| Eager versus full SST validation | Tests distinguish footer/index/extent checks, lazy accessed block corruption, missing references during lookup, and checksummed index misrouting. Paranoid and pre-cleanup verification fail closed and preserve evidence. |
| Read view and integrated reads | An independent record-history oracle exercises active, sealed and multiple L0 sources, split same-key histories, overlapping ranges, tombstones, binary keys/values, empty values, absent keys, captured sequences and concurrent independent readers. |
| Reconciliation and failure preservation | Stale files stay excluded from reads. A fresh root persists the raised file floor before cleanup. Both publication and file-ID exhaustion preserve files and staging evidence. Cleanup fault status is observable and subsequent Opens retry obsolete names. |
| Regression and phase boundary | The metadata suite, M1 process-crash suite, established million-call seeds, and private seeded read/reopen workloads exercise distinct paths. Full integrated crash and physical durability qualification are outside this gate. |

## Evidence and fault coverage

The suite adds 20 CTest cases, including six adoption cases, six recovery cases, four integrated-read cases and four fault cases. The fault cases execute 26 legacy before/after cases, 10 fresh initialization cases, 14 native before/after cases, and a backing read error injected into the active suffix. The 50 before/after cases count individual operation/effect scenarios. A successful operation in the after-effect case really executes through MemEnv before its error is returned. The model is not a physical power-loss simulator.

| Path | Tested effects |
| --- | --- |
| Adoption | WAL read, Sync and Close, namespace barrier, manifest temp create/write/Sync/rename, CURRENT temp write/rename, guard Sync/Close/rename. Errors release handles, preserve WAL bytes and expose no handle. A later reopen recovers the original logical records. |
| Initialization | mkdir, LOCK, WAL create/Sync, CURRENT rename. A returned mkdir error stops that attempt. An inherited LOCK-only outcome stays rejected, while valid recoverable skeletons reopen. |
| Native recovery | SST and sealed-WAL read failures, active truncation and Sync, CURRENT and guard replacement, orphan unlink. Failed prerequisites block mutation. Required WAL and last complete suffix end survive a failed repair. An unlink error after successful settlement is recorded and retried. |
| Output installation | An existing output pointer survives 12 invalid metadata/dependency cases. Uncertain publication returns before the candidate becomes visible. |
| Legacy malformed data | EOF-short data, checksum mismatch, sequence gap, and invalid tail preserve the whole directory. Byte- and type-specific rejection paths are deliberately distinct from native suffix repair. |

The private differential runs seeds 1103 and 84589 for 10,000 queries and five reopened handles each, with historical sequences chosen independently from the key stream. Each run compares results against the reference mutation history across the active WAL, sealed WAL and four SSTables. Reopens alternate strict and normal rules and refresh the authoritative manifest. This workload uses fixture-published metadata and private reads. Actual M2 writes and flush scheduling remain deferred. The separate 1M-call differential executable uses M1 with five reopens per seed on each Release platform.

## Traceability

| M2.0 finding | M2.5 disposition |
| --- | --- |
| M2R-01 | Root mismatch and missing evidence are fatal before cleanup. Inherited M2.4 stale-root and checksum tests remain active. |
| M2R-02 | Selected exact manifest extent controls recovered state even when later complete and partial records exist. |
| M2R-03 | Required W/D and sealed T are checked against actual complete batches and original absolute framing. Ack integration is M2.6. |
| M2R-04 | Public M1 remains the only public path. Activation is deferred to M2.8. |
| M2R-05 | Exact unrooted grammar, legacy byte preservation, inherited LOCK-only rejection and competing openers tested. |
| M2R-06 | Immutable pins and concurrent reads covered. Writer/worker coordination and waiter behavior remain M2.6. |
| M2R-07 | Required file types, exact SST descriptors, bounded WAL framing and read errors tested. |
| M2R-08 | Publication and file-ID capacity are checked before native repair. Arena and handle measurements are reported below. |
| M2R-09 | Existing absent-filter path is retained. Bloom remains deferred. |
| M2R-10 | Dense generation checks remain metadata-specific. Compaction is deferred. |

| Crash matrix rows | Verified in M2.5 | Deferred |
| --- | --- | --- |
| 1–4 | M2.4 bit/shape and freshness regressions remain active. Integrated invalid and mismatched roots preserve evidence. | M2.7 exhaustive integrated fault oracle. |
| 5 | Coherent rollback of both roots and dependencies remains outside the independently detectable model. | External evidence is required for suspected coherent rollback. |
| 6 | Fresh versus inherited LOCK, unrooted guard evidence, exact bootstrap eligibility. | M2.7 interrupted opens. |
| 7–10 | Adoption and native CURRENT/guard faults preserve dependencies and allow validated reopen. | M2.7 actual termination and durable namespace outcomes. |
| 11–14 | Short committed manifests fail. Unpublished complete and partial edits are excluded. Earlier metadata tests check fully corrupted committed bytes. | M2.7 mixed write survival. |
| 15 | Active WAL cut at a valid earlier boundary fails closed. | M2.7 integrated persistence model. |
| 16 | Fragment and byte/sequence fence disagreement fails without repair. | M2.7 repeated faults. |
| 17 | CRC/transitions below required fences and overlapping sealed sequences fail. | M2.7 expanded data-damage oracle. |
| 18 | Complete native suffix batches survive. Strict mode refuses tails, normal mode repairs only above W, and real backing errors prevent repair. | M2.7 unsynced mixed ranges and repeated Open interruption. |
| 19 | Refresh and root failure preserve the recovery boundary and no private handle is exposed early. | M2.6 synchronized batch acknowledgements and M2.7 fault qualification. |
| 20–21 | Fixtures recover already-published WAL roles and SST inventories. | M2.6 rotation and real flush publication, M2.7 interruption. |
| 22 | Open-time orphan unlink failures preserve selection and retry on later Open. | M2.6 live retirement and M2.7 durable cleanup cases. |
| 23 | Repairs are same-handle and retries see prior allowed outcomes. | M2.7 repeated process termination and persistence modeling. |
| 24 | Adoption retries preserve original M1 bytes. Valid pending bootstrap settles and refreshes. | M2.7 repeated interruption and process-level cross-version testing. |
| 25 | Suspicious legacy tails remain untouched and report the accepted offline separate-copy procedure. | M2.7 exhaustive cuts and damage qualification. |
| 26 | Both exhaustion cases preserve WAL and staging evidence. | M2.6 live admission and M2.7 integrated fault qualification. |

The range entries represent each row in the [26-scenario crash matrix](m2-architecture-review.md#crash-consistency-matrix). M2.7 covers integrated process termination and persistence modeling. M2.8 covers activation and production-path qualification. Physical power-loss durability remains unverified.

## Published M1 compatibility and native resource observations

The native compatibility probe built the published `m1` tree from the annotated tag, whose target is `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. That executable wrote and reopened three isolated legacy fixtures. Each included a repeated update, a tombstone, a binary key/value and 8,192 bulk records. The M2.5 Release binary observed the historical values, original sequence watermark 8,196 and matching WAL SHA-256. The actual M1 executable subsequently returned `NotSupported: MANIFEST-based database` on all three adopted directories. The probes and builds are in temporary or ignored scratch paths. The published tag and history were untouched.

A native Release probe measured wall time from before private Open to return, including metadata barriers, and ran three fresh processes per mode. Input SHA-256 was checked before and after each run, warming the file cache. Each native multi-WAL workload contained 16,384 table records, 4,096 sealed and 4,096 active records. The two WALs were 2,196,229 bytes each, the SSTable was 8,723,544 bytes, and the observed index payload was 46,043 bytes. A separate checked ReadAuthority and a single eager SSTable open measured manifest replay and index open before the timed integrated Open.

| Path | Open median [min,max] ms | Peak child RSS bytes | Recovered arenas | Lookup median |
| --- | ---: | ---: | ---: | ---: |
| Legacy adoption, 4,317,679-byte WAL | 30.75 [24.22, 41.19] | 8,667,136 | 5,595,136 bytes | Separate historical checks |
| Native normal, two WALs and one SST | 45.05 [27.71, 45.69] | 8,847,360 | 5,595,136 bytes | 278.13 ms for 2,400 reads |
| Native paranoid, same fixture | 55.12 [45.67, 67.37] | 8,552,448 | 5,595,136 bytes | 258.04 ms for 2,400 reads |

The normal-mode manifest probe measured 0.10 ms median and the standalone index open 0.20 ms median. The lookup passes distributed reads evenly over table, sealed and active data. All observed reader counts returned to the one extra descriptor for LOCK after Open and after the reads, and to baseline after Close. Fault fixtures confirmed read/write handle ownership unwinds on failed Open. Arena memory grows with recovered history. Peak RSS includes runtime, scratch and allocator costs. The filesystem's warm cache and concurrent regression load affect timing. This is a local recovery and point-read sanity check.

## Reproduction commands

From the repository root, the focused native suite ran as follows. The archived build and supplemental probe source were local scratch files.

```bash
cmake --preset debug -DLSMKV_ENABLE_CRASH_TESTS=ON \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src"
cmake --build --preset debug
ctest --preset debug -R '^M2(Adoption|Recovery|Read|Fault)Test\.' -j1
git archive refs/tags/m1 | tar -xf - -C "$archived"
cmake -S "$archived" -B "$archived/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$archived/build"
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -I"$archived/include" \
  build/m25/m1_probe.cc "$archived/build/liblsmkv.a" -o build/m25/published-m1
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
  build/m25/probe.cc "$native_copy/build/release/liblsmkv.a" -o build/m25/probe
build/m25/probe generate "$work/native"
for mode in adopt native paranoid; do python3 build/m25/measure.py "$work" "$mode"; done
ctest --test-dir "$native_copy/build/debug" --show-only=json-v1
nm -C "$native_copy/build/release/tests/lsmkv_differential" | rg 'm2::RecoveredDB'
for source in src/db/m2_db.cc src/db/m2_wal.cc src/table/table.cc src/wal/log_reader.cc src/util/env_posix.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
    "$source" -o "build/m25/$(basename "$source" .cc).plist"
done
clang-format --dry-run --Werror src/db/m2_* src/table/table.{h,cc} \
  src/util/{env_internal.h,env_posix.cc} src/wal/log_reader.{h,cc} tests/integration/m2_db_test.cc
git diff --check
```

The isolated adoption RSS pass ran `build/m25/published-m1 create "$work/$i" 8192` for three directories before starting the measurement driver, then `build/m25/probe adopt "$work/$i"` as separate children with WAL hash checks. `getrusage(RUSAGE_CHILDREN).ru_maxrss` measured only the adoption processes for the reported RSS. `build/m25/published-m1 reject "$work/$i" 0` verified compatibility afterward.

The matrix used the following script with `bash -c '<script>' bash "$PWD" debug release asan-ubsan tsan` on macOS. Linux invocations used `docker exec lsmkv-m16-arm64 bash -c '<script>' bash /source debug release asan-ubsan tsan` and `docker exec lsmkv-m16-amd64 bash -c '<script>' bash /source debug release`. The platforms used Apple Clang 21 on macOS and GCC 13.3 or Clang 18 on Ubuntu 24.04.5. CMake/Ninja were 4.3.3/1.13.2 on macOS and 3.28.3/1.11.1 on Linux.

```bash
set -euo pipefail
root=$1
shift
workspace=$(mktemp -d "${TMPDIR:-/tmp}/lsmkv-m25-pass.XXXXXX")
cd "$workspace"
inputs=(CMakeLists.txt CMakePresets.json include src tests tools)
for input in "${inputs[@]}"; do
  cp -R "$root/$input" .
  diff -qr "$input" "$root/$input"
done
for preset in "$@"; do
  unset CC CXX
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$root/build/debug/_deps/googletest-src")
  if [ "$preset" = release ]; then
    args+=("-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$root/build/release/_deps/googlebenchmark-src")
  fi
  if [ "$(uname -s)" = Linux ] && [[ "$preset" = asan-ubsan || "$preset" = tsan ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  dir="build/$preset"
  mkdir -p "$dir"
  cmake --preset "$preset" "${args[@]}" >"$dir/configure.log" 2>&1
  cmake --build --preset "$preset" >"$dir/build.log" 2>&1
  ctest --preset "$preset" -j1 >"$dir/ctest.log" 2>&1
  test "$(grep -cE 'Test +#[0-9]+: M2(Adoption|Recovery|Read|Fault)Test.*Passed' "$dir/ctest.log")" -eq 20
  if grep -Ei 'warning:|runtime error:|ERROR:.*Sanitizer|SUMMARY:.*Sanitizer|ThreadSanitizer:|\*\*\*Skipped|\*\*\*Not Run' \
      "$dir"/{build,ctest}.log "$dir/Testing/Temporary/LastTest.log"; then
    exit 1
  fi
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed" >"build/release/million-$seed.log" 2>&1
done
for input in "${inputs[@]}"; do diff -qr "$input" "$root/$input"; done
```

## Changed files and scope

| Area | Paths |
| --- | --- |
| Private recovery/read integration | `src/db/m2_db.cc`, `src/db/m2_db.h`, `src/db/m2_wal.cc`, `src/db/m2_wal.h` |
| Shared internal primitives | `src/util/env_internal.h`, `src/util/env_posix.cc`, `src/wal/log_reader.cc`, `src/wal/log_reader.h`, `src/table/table.cc`, `src/table/table.h` |
| Build and verification | `CMakeLists.txt`, `tests/CMakeLists.txt`, `tests/integration/m2_db_test.cc` |
| Documentation | `docs/architecture.md`, `docs/design.md`, `docs/progress.md`, `docs/m2-5-implementation.md` |

The accepted public headers, metadata implementation, file encodings, M1 DB source and CI configuration remain intact. No architectural deviations were identified. M2.6 owns writes, real rotation, flush scheduling and live retirement. M2.7 owns integrated crash qualification. M2.8 owns public activation and end-to-end performance verification. The implementation preserves the coherent-rollback limitation, and authority is re-inspected after any uncertain publication.

## Final regression matrix

Every listed final configuration ran 225 tests, including 20 M2.5 cases and 17 opt-in M1 process-crash cases. The 2,250 passes include 200 M2.5 executions and 170 process-crash executions. Each run also exercised all accepted M2.4 root mutation and fault fixtures. The final matrix recorded zero failures, skips, compiler warnings or sanitizer findings. Preliminary verification exposed a test-only GCC dangling-else warning, which was corrected before the final runs. Formatting, whitespace, and Clang static analysis of five translation units passed.

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 225 | 0 | 0 | 19.67 s |
| Native macOS ARM64 | Release | 225 | 0 | 0 | 8.92 s |
| Native macOS ARM64 | ASan + UBSan | 225 | 0 | 0 | 44.97 s |
| Native macOS ARM64 | TSan | 225 | 0 | 0 | 91.48 s |
| Ubuntu ARM64, Docker VM | Debug | 225 | 0 | 0 | 8.14 s |
| Ubuntu ARM64, Docker VM | Release | 225 | 0 | 0 | 3.84 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 225 | 0 | 0 | 28.07 s |
| Ubuntu ARM64, Docker VM | TSan | 225 | 0 | 0 | 40.44 s |
| Ubuntu x86-64, emulated | Debug | 225 | 0 | 0 | 30.03 s |
| Ubuntu x86-64, emulated | Release | 225 | 0 | 0 | 10.22 s |

| Release M1 differential environment | Seed | API calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 12.6523 s | 233,897,984 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 13.2076 s | 233,488,384 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 14.3918 s | 243,331,072 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 12.1423 s | 243,081,216 |
| Ubuntu x86-64, emulated | 1103 | 1,000,000 | 5 | 13.4254 s | 247,455,744 |
| Ubuntu x86-64, emulated | 84589 | 1,000,000 | 5 | 12.7266 s | 247,205,888 |

The separate private Release test ran both seeds, 20,000 historical queries and 10 recovery opens per configuration. Its CTest times were 0.06 s on macOS ARM64, 0.04 s on Ubuntu ARM64, and 0.08 s on emulated Ubuntu x86-64. The private workload qualifies read/reopen semantics, while the 1M-call runs exercise the existing M1 API. Sanitizer runs cover ARM64; x86-64 runs are emulated. Windows and device power-loss tests were outside this matrix.

**Implementation handoff verdict — READY FOR INDEPENDENT ASSESSMENT.** The 17 intended paths remain unstaged on `milestone/m2` at accepted M2.4. M0/M1 tags and the existing stash match their starting IDs. M2.6 awaits explicit authorization.
