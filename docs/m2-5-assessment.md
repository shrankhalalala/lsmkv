# M2.5 independent assessment

## Baseline and scope

The review started on `milestone/m2` at accepted M2.4 `b4216574e5a88a425f1daf4cab73a0273f55757d` with the 17 reported paths. Accepted M2.3 `77a88722e209556f37ccad7f9bc22b49059c372c`, M2.2 `c0e282670f0c12ce30f0aa2727e2a67b8ec8d2ef`, M2.1 `854ff4e0465784c50df7e06f646de33be08cbb00`, M2.0 `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d`, and published M1 `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d` are ancestors. The local author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. The milestone tag objects and stash were recorded at entry. The reported 2,250 implementation executions are separate from the fresh assessment runs below. [Accepted M2.5 gate](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [M2.5 implementation handoff](m2-5-implementation.md)

The audit inspected the complete source delta, private DB and WAL interfaces, physical and batch framing, original M1 Open/Write/Get, Env and LOCK handling, metadata replay and publisher functions, SSTable Open/Verify/lookup, and the internal-key, MemTable, Arena and SkipList ownership path. Public M1 enters through its original DB implementation and remains the only public persistence path. The private recovered handle exposes point reads, including the captured-sequence test entry point. M2 writers and flush coordination remain deferred.

## Independent recovery contract

| Step | Required behavior and actual boundary |
| --- | --- |
| Classify and lock | The initial empty/create gate precedes a potentially creating LOCK acquisition. A nonempty listing must name a regular LOCK. Re-list under the same persistent LOCK inode. Only an initially empty directory with a newly acquired LOCK-only listing initializes. Inherited LOCK-only, missing WAL1 or guard evidence without CURRENT fail closed. With CURRENT present, only the selected rooted layout can proceed. Respect `error_if_exists` before repair or adoption. |
| Legacy adoption | Require the exact allowed LOCK/WAL1 bootstrap namespace, including validation of an existing initial manifest if present. Read the original WAL to stable physical EOF. Accept complete, checksummed, canonical batches contiguous from 1 and legal complete block padding. A suspicious tail reports basename, byte offset and the offline separate-copy repair procedure. Sync original WAL1 without rewriting it. Then establish the required directory barriers, publish the initial manifest and settle CURRENT plus its guard. |
| Rooted selection and preflight | Root and guard independently validate. Only CURRENT selects the committed manifest prefix [0,E). A surviving newer guard, equal-P disagreement, invalid successor, guard evidence without CURRENT or missing dependency stops Open. Reserve a manifest ID above the observed canonical floor and check publication capacity before any repair or cleanup. |
| SSTable and WAL validation | Validate all selected SST files and eager descriptors. Paranoid recovery and any planned orphan numbered WAL/SST deletion require full verification beforehand. Replay sealed B from F through exact T and clean EOF. Replay the active prefix from the selected seed through exact W and D. Physical framing uses absolute WAL offsets in both phases. |
| Suffix | Accept the longest contiguous run of complete native batches above W. Normal mode can discard the first invalid tail at the last complete batch end, while strict mode rejects it. Source faults, extent instability or resource failures supply no repair authority. Pending bootstrap permits only legal complete padding after W. No legacy or sealed WAL is truncated. |
| Settlement | Reestablish directory/parent barriers. Settle any allowable pending guard before truncation. Repair on the inspected append handle, sync the active file even on a clean replay, check extent and Close. Publish a fresh snapshot with the recovered W/D and reserved file floor. Only after the final guard directory barrier may affected obsolete numbered names be removed. Sync the cleanup directory after a deletion attempt. |
| Read view | Install only complete immutable active/sealed MemTables and the settled Version. Read active, sealed, then L0 generations newest first. Within a generation, increasing internal-key bounds identify the first visible version. Tombstones terminate the search. Errors and absence preserve the caller value. |

The native path uses no-follow checks for the final directory component and required files. Custom Env implementations retain their own path semantics. Unknown noncanonical names survive reconciliation. Valid staging artifacts do not select a manifest or a WAL. Directory cleanup errors after settlement are retained in the private report; obsolete names can be retried at the next Open. A returned persistence failure leaves durable authority to subsequent inspection rather than an in-handle retry. [Directory grammar and wire invariants](file_formats.md#file-names-and-allocation) · [Recovery order](m2-storage-spec.md#open-and-recovery)

## Finding and remediation

| ID | Severity and location | Reproduction and consequence | Correction and status |
| --- | --- | --- | --- |
| M2.5R-01 | **HIGH** · native path capture in [private Open](../src/db/m2_db.cc#L305) and deferred [candidate reads](../src/db/m2_db.cc#L447). The locked directory must remain the backing namespace for the recovered view. | Two valid fixture databases at different relative roots have the same SST file number, size, internal-key bounds and sequence, with different checksummed values. Open the first as `db/.`, then switch the working directory to the second fixture's parent. The incoming build held the first LOCK and returned the second database's value `omega` instead of `alpha`. The stored path was relative and each lookup resolved it afresh. | Anchor native relative paths at Open with an absolute spelling, preserving the final component for no-follow validation. The corrected test returns `alpha` before and after the switch. Custom Env path semantics are preserved. [Regression](../tests/integration/m2_db_test.cc#L470). **Resolved.** |

The reproducer failed on the incoming production source and passed after the fix. This issue was independent of the accepted lazy-index limitation: both files were well-formed and independently valid. The review also added direct final guard-barrier faults, short backing reads, exact padding/header-only FIRST cases, standalone full verification of the misrouting fixture and generated reference histories. No accepted wire-format change or public API change was necessary.

## Acceptance evidence

| Gate | Independent evidence | Result |
| --- | --- | --- |
| Private activation and intact M1 | Public M1 DB, batch and recovery sources and public headers match the baseline. The M1 Release differential executable does not link the private recovered entry point. The private class has no write operations. | Pass |
| Directory, create flags and lock ordering | Tested fresh, missing, empty, exact legacy, invalid roots, unrooted guard evidence, inherited LOCK-only, required symlinks and both opener orders. Returned fresh creation failures leave outcomes that are classified on retry. | Pass |
| Exact adoption, original history and one-way compatibility | A fresh binary built from the published M1 tag wrote isolated fixtures. Independent physical/logical parsing established the entire legacy history and batch ends. Three private Opens per fixture checked every captured sequence and retained WAL bytes. The same M1 binary rejected the adopted fixtures. | Pass |
| Suspicious legacy rejection | Independently written partial, bad CRC, invalid logical count, discontinuity and trailing header fixtures all return actionable Corruption, preserve every file and release handles. Existing tests also cover end cuts from multibatch public M1. | Pass |
| Authoritative metadata and file membership | Root pair mismatch, unrooted evidence, committed cuts, complete and partial unpublished metadata, required-file deletion and stale WAL exclusion preserve authority boundaries. File-ID and publication exhaustion stop before repair or cleanup. | Pass |
| Multi-WAL replay, exact W/D and sequence identity | Sealed role requires exact T and clean EOF. Active role requires W/D and a whole batch boundary. Earlier complete record cuts and required CRC faults reject. Tests exercise a fragmented fence, physical padding, header-only FIRST immediately above W, wrong D, duplicate, gap and maximum sequence. | Pass |
| Same-handle repair and exceptions | The instrumented wrapper asserts a ReadAt on the very handle receiving Truncate. Returned backing errors and successful short reads deny repair. Faults in truncate, Sync or metadata publication allow reinspection only on a subsequent Open. Original outputs survive failures. | Pass |
| Eager and full SST integrity | Ordinary Open validates index, extent and terminal separator. Full Verify independently rejects the checksum-valid misrouting fixture. Paranoid and pre-cleanup Opens also reject it while preserving files. The ordinary path reproduces the accepted lazy miss. | Pass |
| Read visibility and ownership | Fixed and two independently seeded fixture histories exercise overlapping L0, active and sealed roles, split same-key versions, deletion masks, binary keys/values, empty values and validated candidates. GET propagates missing referenced-file and accessed corruption errors. Native path pinning and concurrent reads preserve the source view. | Pass |
| Settlement before cleanup | The injected before- and after-effect failure at the final guard directory Sync produces no numbered unlink, even when the new guard binding is visible. A successful trace and subsequent reopen verify removal only after settlement, preserve live WALs/SSTs and unrelated files, and sync the directory. | Pass |

## Historical reads and lifetime

The original differential runs seeds 1103 and 84589 with 10,000 queries and five Opens each against the same 15-record fixture. Its eight stored user keys include six versions of one key and seven historical records beyond the latest per-key cardinality. The fixture has three tombstones across L0, sealed WAL, and active WAL. Two live WALs and four SSTables in two overlapping generations contribute data. The fixed fixture has an extra contiguous native suffix. The reference loops over fixture mutations and selects the greatest sequence at or below the queried sequence. An absent mutation or selected tombstone expects NotFound with preserved output. It does not reuse production search order, comparator routing or SSTable read logic.

The review also runs seeds 23981 and 78157 with two generated 96-record histories. Each contains 18 distinct stored keys and 78 records beyond the one-per-key cardinality, with 14 and 19 tombstones respectively. Each has three persisted generations with four SSTables each and two WALs with 12 records each. Query choice is separately seeded, spans captures 0–96 and includes empty, binary, common-prefix and overlapping key sets. Four Opens per seed alternate ordinary and paranoid modes. There are 4,000 historical queries per seed, with per-record visibility checked by the independent reference. The supplemental workload adds 8,000 reads and eight Opens per configuration. The fixed and generated suites together exercise 280,000 private historical reads and 180 recovery opens across ten configurations. The CTest suite also exercises separate concurrent read workers.

The immutable recovered MemTables own their arenas. Whole validated batches build prepared nodes and link them within private candidate state, so no view borrows an ephemeral input record. LOCK outlives the pins. Each lookup opens at most one transient SSTable reader and copies a found value before releasing it. The POSIX test demonstrates stable namespace identity across a working-directory change. Caller quiescence is still required before destruction. The public M1 prepared-write contract and accepted table cursor and allocation fixes remain intact.

## Persistence trace and fault coverage

The adoption path validates the namespace and original WAL first. With a legacy directory, it syncs the observed database and parent namespace, syncs and checks Close on the original WAL handle, syncs the DB directory, then follows M2.4's initial snapshot publication. That publication syncs its parent dependency, writes the exclusive manifest temp, checks size, syncs and closes it, renames to the final numbered name, and syncs the DB directory. It replaces CURRENT and the guard independently. Each replacement creates its exclusive temp, writes the record, checks size, syncs, closes, renames, and syncs the containing directory. The initial pin is exposed only after the final guard directory Sync. Required files must remain stable while their owner holds LOCK.

The rooted path checks its full recovery and reconciliation plan first. It settles a checked pending guard if applicable, then performs same-handle WAL repair/Sync/Close and publishes a fresh snapshot. Evidence from the final-barrier trace includes the following mutating landmarks, in order. [Barrier trace test](../tests/integration/m2_db_test.cc#L1193)

1. Reestablish `SyncDir(db)` and `SyncDir(db/..)` after validation.
2. Truncate a permitted suffix, when present, then Sync and checked Close on the inspected active handle.
3. Write, sync, close and rename the fresh numbered snapshot, then `SyncDir(db)`.
4. Write, sync, close and rename CURRENT, then `SyncDir(db)`.
5. Write, sync, close and rename the guard, then `SyncDir(db)`.
6. Remove planned obsolete numbered files and sync the database directory after the unlink attempts.

| Set | Applicable operation and effect | Status, persistent result and next Open |
| --- | --- | --- |
| Initial inspection and corrupt prerequisites | Invalid namespace or root, missing selected file, bad committed extent, invalid fence, legacy corruption, SSTable descriptor or full-verification failure, short or failed read. | Typed errors preserve the prior output and required files. No publication or retirement is attempted. The original root still selects the same required prefix. |
| 26 adoption cases | Failure before/after legacy Read, Sync, Close, namespace barrier, manifest create/write/Sync/rename, CURRENT write/rename, guard Sync/Close/rename. | IOError and no returned candidate. Source WAL remains byte-identical. The failed metadata Publisher, where reached, is abandoned with M2.4's latch. A new inspection finds the same recoverable legacy history or a valid pending/settled root. |
| 10 fresh initialization cases | Failure before/after mkdir, LOCK, WAL create, WAL sync, and CURRENT rename. | IOError and no live handle. The remaining evidence determines retry. A preexisting LOCK-only outcome remains rejected, while an empty directory or exact valid bootstrap skeleton can recover. |
| 14 native cases | Failure before/after SSTable or sealed-WAL read, active truncate/Sync, CURRENT/guard rename, or orphan unlink. | A validation fault leaves all bytes intact. An allowed repair may already have removed only the invalid suffix. Uncertain publication returns no handle and halts cleanup. After completed settlement a cleanup error is reported within the recovered handle and the orphan's removal is retried on reopen. |
| Two final guard directory sync cases | Fail before or after the fourth DB SyncDir in the tested rooted trace. The new guard binding can be visible. | IOError and no returned handle. The entire attempt performs zero obsolete unlinks. Required WALs, SSTs, the prior manifest and orphan evidence remain available. A separate validated reopen settles a fresh root, then cleans the orphan. |
| Two suffix backing-read cases | Env reports corruption from backing I/O or returns a successful short count below the inspected range length. | No destructive repair or cleanup. The backed corruption Status is preserved and the short read is IOError. Candidate handles are released. |

There are 52 before/after operation/effect scenarios and two separately targeted backing-read cases per configuration in the M2.5 fault tests. The M2.4 suite adds its existing 118 publisher scenarios and 1,088 single-bit root/guard mutations per configuration. These are modeled effects using MemEnv. The opt-in process-crash suite exercises M1. Integrated process termination and durable-filesystem modeling remain M2.7.

## Traceability

| M2.0 finding | M2.5 disposition and later work |
| --- | --- |
| M2R-01 | Root and guard mismatches fail closed before any recovery mutation. Durable namespace fault qualification remains M2.7. |
| M2R-02 | Exact committed prefix controls replay, including when later complete or incomplete edits survive. Mixed physical write survival remains M2.7. |
| M2R-03 | W/D and T are proven against complete original batches. Write acknowledgements and live sync fences remain M2.6–M2.7. |
| M2R-04 | Public M1 still owns all production calls. M2.8 owns activation. |
| M2R-05 | Exact legacy grammar, byte preservation, both lock opener orders and LOCK-only rejection pass. Interrupted process adoption remains M2.7. |
| M2R-06 | Immutable recovered pins and concurrent point reads pass. Worker, writer coordination and wakeup remain M2.6. |
| M2R-07 | Required-file type, bounded framing, exact descriptors, non-NotFound I/O and full verification on specified paths pass. Accepted M2.1–M2.3 regressions continue to run. |
| M2R-08 | Exhaustion is checked before repair or cleanup. Native resource observations and FD cleanup are reported below. M2.6–M2.8 qualify the live path. |
| M2R-09 | Bloom remains a later feature. |
| M2R-10 | Existing dense flush-generation metadata invariants remain active. Compaction remains deferred. |

| Crash row | Status at the M2.5 boundary | Deferred |
| ---: | --- | --- |
| 1 | Bit corruption verification retained through M2.4 matrices. | M2.7 integrated oracle. |
| 2 | Invalid root envelopes fail before mutation. | M2.7 process-level variations. |
| 3 | Valid stale root behind its surviving guard is rejected by the existing publisher. | M2.7 integrated damage. |
| 4 | Equal-P mismatch and illegal successors reject. | M2.7 persistent effects. |
| 5 | Coherent rollback remains outside the independently detectable model. | External evidence. |
| 6 | Missing CURRENT with either guard name rejects. Exact unrooted bootstrap grammar is enforced. | M2.7 interrupted filesystem states. |
| 7 | Before/after CURRENT replacement handles old or pending authority on later recovery. | M2.7 termination and durable namespace. |
| 8 | CURRENT staging Sync faults retained in M2.4 and adoption tests. | M2.7 integrated acknowledgement proof. |
| 9 | Failed CURRENT directory barrier stops publication through checked M2.4 path. | M2.7 durable alternate bindings. |
| 10 | Guard failure windows, final directory barrier and no early cleanup tested. | M2.7 process and persistence oracle. |
| 11 | A committed extent longer than the actual manifest rejects. | M2.7 integrated damage. |
| 12 | Complete unpublished MANIFEST edits excluded. | M2.7 crashes around publication. |
| 13 | Incomplete unpublished bytes excluded and committed boundary bounded. | M2.7 noncontiguous persisted writes. |
| 14 | Committed corruption and invalid transitions reject. | M2.7 data-path qualification. |
| 15 | WAL short at an earlier valid batch end rejects. | M2.7 damage oracle. |
| 16 | Fragmented and wrong-D hard fence cases reject. | M2.7 mixed durability states. |
| 17 | CRC and sequence damage within required WAL ranges rejects before repair. | M2.7 qualification. |
| 18 | Legacy remains strict. Native normal suffix retains complete batches and repairs only from the proven end. Strict/read-error cases preserve bytes. | M2.7 discontiguous writes and retry interruptions. |
| 19 | Refresh publication failures preserve dependency evidence and expose no handle. | M2.6 live ack semantics and M2.7 fault qualification. |
| 20 | Reopen recognizes already-published active/sealed roles on fixtures. | M2.6 actual seal and rotation, M2.7 crash coverage. |
| 21 | Reads recover fixture-published SST generations and detect disallowed discrepancies. | M2.6 actual flush creation, M2.7 publication crashes. |
| 22 | Settled Open-time orphan cleanup is retryable. | M2.6 live retirement and M2.7 durability. |
| 23 | Repeated in-process Open after faults and permitted repair recovers the checked prefix. | M2.7 real repeat interruptions. |
| 24 | Publication effects preserve M1 bytes and pending bootstrap rules. | M2.7 repeated interruption and process contention. |
| 25 | Independently framed suspicious legacy tails preserve original bytes with actionable Corruption. | M2.7 exhaustive integrated cut points. |
| 26 | File and publication exhaustion reject before mutation. | M2.6 live admission and M2.7 combined faults. |

[Ten findings and 26 crash scenarios](m2-architecture-review.md#crash-consistency-matrix)

## Published M1 compatibility and resource observations

The assessment independently archived and built the annotated `m1` target `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. Its fixture generator produced an empty WAL and a three-batch, seven-record history with a fragmented 131,073-byte value, repeated updates and deletion, an empty key, an empty value and binary bytes. A separate Python decoder checked physical CRC32C, fragmentation, logical batch counts and sequence continuity before adoption. The observed complete batch ends were 131,142, 131,187 and 131,218 bytes. The history WAL SHA-256 was `1b0f7c1a3f5ada599dce31e363f53e7f744e269741d4f4832f954bfa069305ee`. Empty WAL SHA-256 was `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`. Each isolated fixture was opened three times with the M2.5 Release build, for 123 independent history observations and six opens. The output fence, sequence state and every original WAL byte agreed. The independently built original M1 executable rejected both adopted fixtures after each Open.

Separate local legacy fixtures used independently calculated frames and CRC32C to exercise incomplete payload, invalid checksum, incomplete logical batch, discontinuous initial sequence and an incomplete trailing header. All five rejected with an actionable byte offset and the operator-repair reference. Each directory and observed handle count was preserved.

The native Release resource probe used three warm-cache children per mode. Each adoption fixture contained 8,196 mutations and a 4,317,679-byte M1 WAL. The native fixture contained a table with 16,384 records and 8,723,544 bytes, plus two 2,196,229-byte WALs with 4,096 records each. Input hashing before the children warmed all live data and confirmed preservation afterward. The probe timed Open separately from a 2,400-read loop distributed across the three sources. It also separately timed metadata replay and eager table/index Open. The required pre-cleanup verification mode added a canonical orphan WAL at each repetition and checked its removal.

| Scenario | Open median [min,max] ms | Peak child RSS bytes | Read loop median ms |
| --- | ---: | ---: | ---: |
| Legacy adoption | 34.40 [31.90,37.20] | 8,273,920 | Historical compatibility probe |
| Native normal | 40.70 [30.48,43.71] | 8,568,832 | 159.82 |
| Native paranoid | 36.31 [35.12,40.48] | 8,437,760 | 145.30 |
| Native with required pre-cleanup verification | 35.74 [35.74,41.19] | 8,454,144 | 143.98 |

Replayed arenas retained 5,595,136 bytes per fixture. The normal-mode MANIFEST probe used 0.086 ms median for committed extents of 206–366 bytes. Eager index open took 0.188 ms median for a 46,043-byte payload. These timings include separate publication and read operations and cannot isolate verification cost from namespace barriers or runtime variation. The descriptor census checked the first 512 descriptors and found one additional LOCK FD after Open and after reads, returning to baseline after Close. Fault tests separately instrumented handles on unsuccessful Open. Resume reconstructs arenas proportional to the recovered WAL history, and concurrent table reads each own independent reader resources.

## Reproduction commands

The fresh matrix copied the reviewed sources before each platform run and compared the copies to the workspace after completion. Native macOS ARM64 used Apple Clang 21, CMake 4.3.3 and Ninja 1.13.2. Ubuntu 24.04.5 used GCC 13.3 and Clang 18 for sanitizers, CMake 3.28.3 and Ninja 1.11.1. Run the following with `bash -c '<script>' bash "$PWD" debug release asan-ubsan tsan`, `docker exec lsmkv-m16-arm64 bash -c '<script>' bash /source debug release asan-ubsan tsan` or `docker exec lsmkv-m16-amd64 bash -c '<script>' bash /source debug release`. Ninja is on PATH for native execution. Native Linux x86-64 and Windows were outside the matrix.

```bash
set -euo pipefail
root=$1
shift
workspace=$(mktemp -d "${TMPDIR:-/tmp}/lsmkv-m25-review.XXXXXX")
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
  test "$(grep -cE 'Test +#[0-9]+: M2(Adoption|Recovery|Read|Fault)Test.*Passed' "$dir/ctest.log")" -eq 24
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

The focused reproduction used `ctest --preset debug -R NativeRelativePathKeepsOriginalReadViewAfterChdir -j1` before and after the code correction, then `ctest --preset debug -R '^M2(Adoption|Recovery|Read|Fault)Test\.' -j1`. Supplemental files and output live in ignored local scratch space.

```bash
git rev-parse 'refs/tags/m1^{}'
git archive refs/tags/m1 | tar -xf - -C "$archived"
cmake -S "$archived" -B "$archived/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$archived/build"
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -I"$archived/include" \
  build/m25-review/m1_history.cc "$archived/build/liblsmkv.a" -o build/m25-review/published-m1
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
  build/m25-review/query.cc "$native_copy/build/release/liblsmkv.a" -o build/m25-review/query
python3 build/m25-review/check_legacy.py "$work"
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -I"$archived/include" \
  build/m25/m1_probe.cc "$archived/build/liblsmkv.a" -o build/m25-review/m1-bulk
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
  build/m25/probe.cc "$native_copy/build/release/liblsmkv.a" -o build/m25-review/resources
build/m25-review/resources generate "$work/native"
for i in 0 1 2; do build/m25-review/m1-bulk create "$work/legacy-$i" 8192; done
for mode in adopt native paranoid cleanup; do python3 build/m25-review/resources.py "$work" "$mode"; done
ctest --test-dir "$native_copy/build/debug" --show-only=json-v1
nm -C "$native_copy/build/release/tests/lsmkv_differential" | rg 'm2::RecoveredDB'
for source in src/db/m2_db.cc src/db/m2_wal.cc src/table/table.cc src/wal/log_reader.cc src/util/env_posix.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
    "$source" -o "build/m25-review/$(basename "$source" .cc).plist"
done
clang-format --dry-run --Werror src/db/m2_* src/table/table.{h,cc} \
  src/util/{env_internal.h,env_posix.cc} src/wal/log_reader.{h,cc} tests/integration/m2_db_test.cc
git diff --check
```

## Independent matrix

Each of the ten configurations passed all 229 tests. That totals 2,290 executions including 240 M2.5 cases and 170 opt-in M1 process-crash cases. Per configuration, the 24 M2.5 tests comprise six adoption, seven recovery, six integrated read and five fault cases. The final suites reported zero failures, skips, compiler warnings or sanitizer findings. The directed pre-fix relative-path reproduction failed as expected. The corrected focused suite, static analysis of five translation units, ClangFormat and whitespace checks passed.

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 229 | 0 | 0 | 12.19 s |
| Native macOS ARM64 | Release | 229 | 0 | 0 | 5.93 s |
| Native macOS ARM64 | ASan + UBSan | 229 | 0 | 0 | 27.57 s |
| Native macOS ARM64 | TSan | 229 | 0 | 0 | 82.56 s |
| Ubuntu ARM64, Docker VM | Debug | 229 | 0 | 0 | 4.90 s |
| Ubuntu ARM64, Docker VM | Release | 229 | 0 | 0 | 1.81 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 229 | 0 | 0 | 25.22 s |
| Ubuntu ARM64, Docker VM | TSan | 229 | 0 | 0 | 42.92 s |
| Ubuntu x86-64, emulated | Debug | 229 | 0 | 0 | 25.61 s |
| Ubuntu x86-64, emulated | Release | 229 | 0 | 0 | 11.57 s |

| Release private read/reopen path | Fixed-history 20,000 reads / 10 opens | Generated histories 8,000 reads / 8 opens |
| --- | ---: | ---: |
| Native macOS ARM64 | 0.04 s | 0.03 s |
| Ubuntu ARM64, Docker VM | 0.03 s | 0.02 s |
| Ubuntu x86-64, emulated | 0.09 s | 0.08 s |

| Release public M1 differential | Seed | API calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 13.3514 s | 234,192,896 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 12.1441 s | 233,717,760 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 17.5457 s | 243,085,312 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 14.8648 s | 242,880,512 |
| Ubuntu x86-64, emulated | 1103 | 1,000,000 | 5 | 13.6000 s | 247,459,840 |
| Ubuntu x86-64, emulated | 84589 | 1,000,000 | 5 | 12.6908 s | 247,205,888 |

## Verdict and checkpoint scope

**ACCEPTED.** Every mandatory M2.5 criterion passed. The HIGH read-source ownership finding is resolved, with no open critical or high-severity findings. The checkpoint contains the 17 implementation paths and this assessment. Review production changes are limited to the native path captured by the private recovered read handle. The binary formats, public API, accepted metadata implementation and M1 database path were preserved. [Implementation file list](m2-5-implementation.md#changed-files)

Physical power-loss durability remains unverified. Coherent rollback remains outside the independently detectable failure model. The ordinary lazy SSTable validation guarantee is narrower than full verification. The private handle remains read-only. Public M1 differential workloads qualify the existing M1 API. Production M2 write integration, rotation, flush and live retirement remain M2.6 responsibilities. M2.7 covers integrated crash qualification and M2.8 covers public activation. M2.6 requires separate authorization.
