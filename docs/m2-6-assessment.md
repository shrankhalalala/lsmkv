# M2.6 independent assessment

## Baseline and scope

The starting worktree contained 19 intended, unstaged paths on `milestone/m2` at `68f14c04c04481681f3210a3197845c7649575eb`. The sole checkpoint chain through M2.0 and published M1 matched the brief. The local author was Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. The M0 tag object was `2e3745d09d64d7038473757caeb47ff0710f204f`, the M1 tag object was `19437f9daddca420229d8472183b68be0f25391b`, and the stash was `4e64da91b3105b0c1251c5de15639286061d4a80`. The M1 tag peeled to `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`.

The assessed public path is M1 through M2.7. The private `m2::RecoveredDB::OpenLive` path runs M2 recovery, explicit legacy adoption, and the live writer and flush worker. `RecoveredDB::Open` remains the private inspection path. The two paths share M2 recovery. The installed public API, accepted formats and phase gates match M2.5. The assessment includes local fault injection. The M2.7 durable namespace/byte persistence oracle and integrated M2 process termination are separate qualification work. Public activation requires M2.8 and separate owner authorization. [Accepted phase gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [M2R-04](m2-architecture-review.md#m2r-04--high--public-activation-before-the-full-persistence-path-is-qualified)

The exact assessed compiled input identity is `9458d8a4de3d513b5b87d22de7fe99b7c961b4728208e549cc6d120bc77a171e` across 105 files. This is SHA-256 over sorted per-file SHA-256 records with repository-relative paths for the root CMake files, `include`, `src`, `tests`, and `tools`. Each platform built an independent fresh scratch copy. The input diff and identity checks bracketed execution. The preceding implementation's pre-correction million-call runs are historical evidence and were excluded from this assessment's differential results.

## Independent reconstruction

1. **Open.** Native paths are made absolute while retaining the final component for no-follow validation. LOCK precedes authority inspection, required SST validation and byte-exact WAL replay. A present malformed CURRENT fails closed. Permitted active suffix repair uses the inspected append handle. After the selected dependencies and any interrupted root settle, Open publishes a fresh snapshot and cleans classified orphans. The live path transfers the validated handle at its retained physical extent and starts the worker before exposing the candidate.
2. **Write.** The writer mutex serializes admission, a checked sequence range from C, WAL framing, staged skip-list nodes, and authority changes. A failed preparation leaves C, D, W, metadata and the WAL unchanged. An empty batch advances none of them. After successful checked append, async writes link and publish C. Sync writes first establish and publish D/W, including any earlier complete async records on that WAL. The MemTable links are invisible through the earlier C until state publication.
3. **Rotate.** At the threshold and with no sealed role, the worker preallocates a replacement and prepares a Rotate edit. It syncs and closes the old WAL at the published sequence, creates and syncs the empty replacement and syncs its name, then settles the manifest edit and root pair. New writes enter the replacement only after settlement. The old MemTable freezes under writer serialization and is installed as the one sealed role.
4. **Build and install.** The worker pins the sealed arena. Sorted frozen traversal feeds the accepted builder. When Add reports full, its input record remains available for the next table. All output files are completed, synced and closed. Final naming checks the error/shutdown state under writer serialization. After all outputs are named, the worker syncs the directory, writes the complete manifest transaction and settles the root and guard. The installed Version changes only after settlement.
5. **Retire and stop.** Successful installation removes the sealed role from the new read view and allows unlink of the covered WAL followed by a directory sync. Readers own the old MemTable and Version pins. Returned failures before settlement preserve required dependencies and stop mutation. A post-settlement unlink or directory-sync failure leaves a recorded cleanup error and an optional orphan. Close requires caller quiescence, signals and joins outside the mutex, closes the active handle, releases pins and releases LOCK last.

The writer mutex orders append, numbering, metadata/final names, waiter predicates and shutdown. The state mutex covers capture and assignment of C with its source pins and has no filesystem calls, observer calls or waits. The lock order is writer then state. SST byte streaming and output file sync run outside both. The worker releases the state mutex before shared owners can be destroyed. A reader probes active, sealed, then candidate SSTs newest generation first, with one transient file handle at a time. In a split generation, sorted internal-key ranges give newest visible history first even when both output files contain the same user key. Tombstones terminate lookup. Storage failures preserve caller output and fail the read. [Private lifecycle source](../src/db/m2_db.cc) · [MemTable source](../src/memtable/memtable.cc) · [Guarded publisher](../src/metadata/publisher.cc)

## Findings and resolutions

### M2.6R-01 · MEDIUM · Empty-arena retry previously retained failed preparation allocations

The original implementation replaced the empty active MemTable only when retained arena bytes reached the configured threshold. A failed second-node allocation left the first staged record and arena pages allocated, with zero published entries. Below threshold, the next otherwise fitting batch reused that arena and inherited its accounting. A following tiny write could be stalled while the worker rotated and flushed a generation whose live records did not reach the threshold. This violated the approved empty-arena retry rule. The failed request itself appended no bytes and consumed no visible sequences.

I reproduced the defect by replacing only the final `MemoryUsage() != 0` predicate with the old `>= threshold_` predicate in an isolated translation unit, then linking it against the same Release test object and other library objects. The negative fixture observed active WAL 3 and F=2 after the tiny write. The final binary retained active WAL 1 and F=0. Its other preparation case uses a 256 KiB value, fails the second node, compares every file byte before retry, and confirms a healthy batch can overshoot and flush. The staged token releases its outstanding count, the replacement occurs before prepare and I/O, and a pinned old empty arena is released after its readers finish. No assessment production change was needed. [Admission code](../src/db/m2_db.cc#L597) · [Regression](../tests/integration/m2_db_test.cc#L1584)

### M2.6R-02 · MEDIUM · Later-output failure needed a persistent collective-publication regression

The handoff live large-value probe exercised two-file success. The worker publication fault suite injected errors in the first SSTable only. A regression publishing before later dependencies were complete could escape those combined cases. I added a bounded integration test using 280 versions of the same binary 60 KiB key, one-entry blocks and restart interval 1. The existing builder reaches the index limit and emits two files. The independent expectations include the original sequence count, a tombstone, per-source historical values and exact WAL filenames.

The success case requires both descriptors before WAL retirement. Fail-before on the second SSTable's file Sync and fail-after on its final rename each leave the first final file present and the selected manifest extent at the old, sealed inventory. Both live handles latch writes, keep WAL 1, and leave disk-selected authority with zero SSTs. Rooted reopen removes both staged or orphan output names, preserves required WAL 1 and reconstructs the original history. The test adds no production fault hook or format change. [Collective regression](../tests/integration/m2_db_test.cc#L1932)

## Acceptance matrix

| Requirement | Independent evidence |
| --- | --- |
| Corrected phase boundary and one-way adoption | Source inspection, empty and existing public M1 filesystem checks, private live adoption, separate public driver symbol census, and an executable built from the published tag that rejected the adopted fixture. |
| Native directory identity and LOCK | Two isolated directories with a cwd change after Open. Sync write, rotation, worker flush, disk read and retirement use the original path. The sibling directory stays byte-for-byte intact. Recovery and contender tests exercise no-follow rules, same-handle repair and both ownership orders. |
| Checked sequence, preparation, watermark and repeat writes | Negative and positive arena fixture, the shared max-range and fragmented recovery tests, paused linking, and independent logical differential checks. |
| Synced and async WAL contract | Exact header-only FIRST fixture, ordered append/Sync/root/guard trace, ordinary async without D/W change, later sync fence, false-success short and zero appends, and failures before and after durable publication. |
| Rotation, visibility and frozen ownership | Old-WAL sync/close before replacement admission, one sealed log per authority, paused worker, ordered frozen traversal, old read-view pins, and prolonged historical get stress. |
| Backpressure, liveness and shutdown | Filled replacement plus three blocked writers and a throwing worker fault, waiter wakeups, worker cancellation before final naming, close while uninstalled outputs exist, LOCK retained through join, older Version retained across flush. Application calls must quiesce before Close. |
| File bounds and collective SST publication | Native 270 MiB history over two files, full verification and all five reads at each phase, with bounded-memory index rollover fault regression. |
| Durable Flush, retirement and reopen | All descriptors covered by one committed manifest extent, guard settlement before retirement, delete and directory-sync failure cases, exact old WAL recovery, multi-output cleanup and non-reuse of observed numbers. |
| Read selection and validation integrity | Binary values and keys, tombstones and history across all three sources, missing and damaged dependencies, checked candidate blocks and separate full verification. |
| Public regression, platform, sanitizers and resource checks | Three platforms, ten runs of the complete suite, two Release seeds for each public and private execution path, native resource and file verification probes. |

## Synchronization traces and fault observations

```text
sync write   append checked WAL → WAL Sync → CURRENT.tmp write/Sync/Close
             → rename CURRENT → SyncDir → CURRENT.guard.tmp write/Sync/Close
             → rename guard → SyncDir → link nodes → set C → return
rotate       old WAL Sync/Close → create and Sync empty WAL → SyncDir
             → append checked Rotate and Sync/Close MANIFEST
             → CURRENT replacement and SyncDir → guard replacement and SyncDir
             → freeze and atomically assign WAL/MemTable roles
flush        build, Sync/Close and rename each SST → SyncDir
             → append FlushBegin + all FlushTable records + FlushCommit
             → MANIFEST Sync/Close → CURRENT replacement and SyncDir
             → guard replacement and SyncDir → install Version
             → delete sealed WAL → SyncDir
```

The live recording test observed three file syncs and two directory syncs on the synced-write path. Its async write performed the physical append without either category of sync and left D/W zero. That append ended at 32,761, leaving exactly a physical header's room at the block boundary. The next sync began with a header-only FIRST and crossed later blocks. The independent physical reader's exact batch end matched W, and D and C both reached 2 after the sync. Rotation requires five file syncs and three directory syncs. A two-output flush requires five file syncs and four directory syncs including retirement. Those latter counts follow from the required traced stages and are independent of file size.

The tests ran 30 synced-write outcomes across append, WAL sync, and each root/guard barrier, 90 outcomes across rotation, SST construction and flush publication, four retirement outcomes, two false-success append outcomes, and two second-output rollover faults. The writer and worker gates add controlled exceptions and blocked-writer interleavings. Cases preserve the installed view through a failed batch and assert available old data, stopped writes and required-file survival. The before/after distinction is implemented by the wrapper executing the backing operation only for after-effect injection, before returning an error or throwing. A complete uncertain batch may survive. Reopen independently validates the selected root and required prefix. An M2 handle with an uncertain publication performs no further authoritative metadata transition.

## Traceability to the accepted architecture findings

| Finding | Evidence in the independent review |
| --- | --- |
| M2R-01 | M2.4 bit-flip and stale-root checks rerun. Root and guard are checked independently before selecting dependencies; staged or inconsistent authority never permits cleanup. |
| M2R-02 | Exact E checked on append and replay. Partial or complete unpublished records are ignored on reopen, including second-output fault fixtures. |
| M2R-03 | Exact W and D confirmed with physical reader and pre-ack barriers. Fence truncation, invalid suffix and late-sync coverage rerun. |
| M2R-04 | Public call and symbol census, public namespace checks and published M1 refusal after explicitly private adoption. |
| M2R-05 | Strict bootstrap and legacy replay, LOCK-only failure, reject suspicious legacy bytes without repair, and inconclusive root failures preserve evidence. |
| M2R-06 | One worker, writer-before-state ordering, controlled waiter and pin tests, and close/join with LOCK still held. |
| M2R-07 | Format caps, checked offsets, lazy routing and full verification including same-key rollover. |
| M2R-08 | File and publication exhaustion checks, new empty-arena reproduction, one pending generation and measured resource use. |
| M2R-09 | Bloom remains deferred. |
| M2R-10 | Compaction remains deferred. Installed SSTables accumulate. |

## Traceability to all 26 crash scenarios

Numbering follows the approved matrix. The evidence here is from stage fault injection and existing input corruption/recovery tests plus actual **M1** process-crash tests. Integrated M2 process termination, persistent mixed-byte outcomes and both namespace durability outcomes remain M2.7. [Approved matrix](m2-architecture-review.md#crash-consistency-matrix)

| Row | Scenario | Applied evidence or boundary |
| ---: | --- | --- |
| 1 | Single-bit CURRENT damage | Existing root golden and exhaustive bit-flip tests. |
| 2 | Invalid CURRENT envelope | Existing checksum, length, reserved-field and unsupported-envelope rejection. |
| 3 | Older valid CURRENT with intact newer guard | Existing valid-old-root rejection with dependencies preserved. |
| 4 | Mismatch or impossible publication successor | Existing independently encoded mismatches and illegal advancement fixtures. |
| 5 | Coherent rollback of both roots | Outside independently detectable failure model. |
| 6 | Missing CURRENT | Exact legacy bootstrap accepted only with permitted namespace. Guard evidence blocks fallback. |
| 7 | Interrupted CURRENT replacement | Before/after rename and directory-sync failure for writes and worker edits. |
| 8 | CURRENT temp Sync failure | Failure on both sides of file Sync without successful settlement. |
| 9 | CURRENT directory Sync failure | Before/after modeled error preserves old live state and dependencies. |
| 10 | Guard publication failure | Create, append, Sync, close, rename and directory Sync covered. |
| 11 | MANIFEST shorter than E | Committed prefix fixture rejects earlier clean boundary and torn required extent. |
| 12 | Complete unpublished MANIFEST transaction | Successful append with later root fault, followed by reopen using selected E. |
| 13 | Partial or discontiguous unpublished bytes | Partial writes covered locally. Independently surviving regions are M2.7. |
| 14 | Corruption within committed MANIFEST | Existing CRC and structural edit tests. |
| 15 | WAL shorter than required W | Existing complete but earlier batch endpoint rejection. |
| 16 | Cut inside required batch or wrong D | Exact fragmented fence and existing protected-boundary rejection. |
| 17 | Damage to protected WAL bytes | Existing corrupted active/sealed and backing-I/O fixtures. |
| 18 | Valid async suffix or bad suffix past W | Async trace, false-success append and old strict/repair boundary fixtures. |
| 19 | Failed durable endpoint publication | Returned effects and exceptions across 30 end-to-end outcomes. |
| 20 | Interrupted rotation | Old seal barrier, empty new file, edit, guarded root and reopen outcomes. |
| 21 | Interrupted SST publication | First-output barrier matrix and second-output before/after fault regression. |
| 22 | Interrupted WAL retirement | Both delete and directory-sync outcomes on the settled generation. |
| 23 | Repeated interruptions during Open | Existing Open faults and repeated reopen. Repeated crash and power-model oracle are M2.7. |
| 24 | Interrupted legacy adoption | Existing bootstrap fault cases and independent published-M1/native fixture. |
| 25 | Suspicious legacy WAL tail | Legacy parser rejects before mutation. Offline repair remains operator controlled. |
| 26 | Exhausted ID or publication | Exact capacity checks and no append on exhausted synced publication. |

## Independent native rollover and resource evidence

The Release fixture stores five 54 MiB values for the binary key `8000776964652d686973746f7279`, totaling 283,115,520 logical value bytes. Value byte `j` for sequence `s` is `(j+49*(s-1)) % 251`. Each value's independent FNV-1a 64-bit content hash matched during the pre-build gate, after guarded flush installation and after reopen.

| Sequence | FNV-1a 64 |
| ---: | --- |
| 1 | `02603a9699f923d0` |
| 2 | `d414880e5aab4874` |
| 3 | `eaad7400974f9fdc` |
| 4 | `3beee290933a88c4` |
| 5 | `725a1a30e8f75ce8` |

| Native SST ID | Bytes | Sequences | Full CLI verification | SHA-256 |
| ---: | ---: | --- | --- | --- |
| 4 | 226,492,725 | 2–5 | Four checked blocks, four entries | `953fc9a838ccc3b416248ebf0c2e32c2d85237003f805d5e12e4cd7d8cda4a0a` |
| 5 | 56,623,236 | 1 | One checked block, one entry | `7f4cc3e136f3c1c8418809ea6d9914a3b0eb9ca7d90c3a82cdadd503d73ebb5e` |

The 2.90 s timed native probe used 511,475,712 peak RSS bytes. Writes took 417.18 ms total, worker build through retirement took 341.37 ms, and reopen took 14.77 ms. The five pre-flush, post-flush, and reopened reads plus hash passes took 418.82, 472.53, and 468.90 ms, respectively. A descriptor census counted 3 before Open, 5 with LOCK and the active WAL, 5 after every read phase, and 3 after Close. Independent native verification used a private isolated fixture and the real filesystem. RSS is a workload observation. The active arena, one sealed arena, reader-retained pins, builder buffers and transient table handles contribute separately. L0 files and metadata keep growing without compaction.

Two additional native Release probes used 8 KiB values with a 1 MiB write buffer. The 120 sync calls averaged 15.240 ms and ended at D=120, W=986,260. The 2,000 async calls averaged 0.399 ms. At sampling, 14 generations were installed through sequence 1,764 and the replacement root recorded D=1,890, W=0 after sealing. The probes used different workloads and report local call latency.

## Native TSan timeout review

Only the two private 10,000-call differential tests changed from 120 to 240 seconds. The workload sizes, thresholds, seeds, assertions and 45-second controlled concurrency deadlines stayed fixed. The handoff records two timed-out cases under competing workloads and controlled retry times of 116.36 and 118.85 seconds. The separate native test with the 240-second bound previously took 127.57 and 141.34 seconds with concurrent work. The contemporaneous process sample recorded about 100% CPU, and the on-disk root had advanced through flushes and the final sequence. The independent macOS TSan tests completed in 130.29 and 119.32 seconds. Those observations support sanitizer and filesystem overhead. In this assessment the TSan presets waited for their platform's Release differentials to exit before running. Six race, pin, backpressure and shutdown cases also passed ten consecutive controlled Release repetitions each. These results exercise liveness and resource ownership separately from simply increasing a timeout.

## Commands and execution identity

The local `build/m26-assessment/` directory holds the run scripts, per-platform stdout, independent probes and the negative arena fixture. The CMake runner uses a fresh scratch tree with independent Debug, Release, ASan+UBSan and TSan build directories. It checks full copy equality and source identity before and after running. The x86-64 container lacks Python, so its runner computes the same digest with `find`, `sort` and `sha256sum`. The first x86-64 launch stopped at that missing dependency before compiling or testing. The shell variant used the cached dependencies and completed the same checks.

```bash
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
python3 build/m26-assessment/source-id.py "$PWD"
bash build/m26-assessment/run.sh "$PWD" release debug asan-ubsan tsan
docker exec lsmkv-m16-arm64 bash /source/build/m26-assessment/run.sh /source release debug asan-ubsan tsan
docker exec lsmkv-m16-amd64 bash /source/build/m26-assessment/run-bash-sha.sh /source release debug
```

Each copy used Apple Clang 21.0.0 on macOS ARM64 or GCC 13.3 on Ubuntu 24.04.5 LTS. Ubuntu ARM64 sanitizer builds used Clang 18.1.3. Ubuntu x86-64 was emulated. The per-preset steps were as follows.

```bash
cmake --preset "$preset" -DLSMKV_ENABLE_CRASH_TESTS=ON \
  "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$root/build/debug/_deps/googletest-src"
# Release also uses "-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$root/build/release/_deps/googlebenchmark-src".
cmake --build --preset "$preset"
ctest --preset "$preset" -j1
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed"
  build/release/tests/lsmkv_m2_differential "$seed" 1000000
done
nm -C build/release/tests/lsmkv_differential | grep 'm2::RecoveredDB'
```

The last command returned no matches on all three targets. The public driver and its independent generator were preserved. The activation regression compares the directory inventories across public creation and reopen before explicitly selecting private adoption. The independently generated published-M1 fixture contained only LOCK and WAL1. Its original 131,218-byte WAL prefix was preserved byte-for-byte through adoption and a new private synced write. That prefix had SHA-256 `1b0f7c1a3f5ada599dce31e363f53e7f744e269741d4f4832f954bfa069305ee`. The native archive command builds the released engine separately and checks it against a database subsequently adopted by the final assessment library.

```bash
bash build/m26-assessment/run-native-oracles.sh "$PWD" "$native_scratch"
# The script archives the m1 tag, links a published-M1 fixture binary, runs
# native adoption and the five-value rollover, then runs sst_dump and SHA-256.
ctest --test-dir "$native_scratch/build/release" -j1 --repeat until-fail:10 \
  -R 'BatchWatermarkHides|BlockedWritersWake|CloseJoinsBefore|ReadersPinOlderDisk|ConcurrentReadersCheck|WorkerDoesNotPublish'
build/m26-assessment/without-arena-fix \
  --gtest_filter=M2LifecycleTest.PreparationExhaustionLeavesWalUntouchedAndWorkerUsable
"$native_scratch/build/release/tests/lsmkv_unit_tests" \
  --gtest_filter=M2LifecycleTest.PreparationExhaustionLeavesWalUntouchedAndWorkerUsable
git diff --check
git diff --exit-code HEAD -- src/db/db_impl.cc include/lsmkv/db.h include/lsmkv/options.h \
  PROJECT_A_LSM_KV_SPEC.md docs/m2-storage-spec.md docs/m2-architecture-review.md docs/file_formats.md
```

The negative executable used `xcrun clang++ -std=c++17 -O2 -Iinclude -Isrc -c` on the single substituted translation unit and linked it before the final static archive, with the final fixture object and GoogleTest archives unchanged. The anticipated negative result is stored in `arena-negative.log`; the corresponding final executable passed the same assertion.

## Independent platform matrix

The independent final-source matrix passed 2,510 CTest executions with zero failures, skips, compiler warnings or sanitizer findings. Each configuration ran 251 cases, including the 17 opt-in public M1 process-crash cases, 24 accepted M2.5 integration cases, and 20 private M2.6 lifecycle and differential cases. The M2.6 cases include the new collective-rollover test. The 170 actual process-crash executions remain M1 evidence. The 126 returned-effect scenarios from the handoff fault suites and the two later-output failures are local M2 evidence, supplemented by the controlled worker and writer failure tests. The native Release repeat additionally passed 60 controlled concurrency and shutdown executions.

| Platform | Preset | Passes | CTest seconds |
| --- | --- | ---: | ---: |
| macOS ARM64 | Release | 251 | 14.25 |
| macOS ARM64 | Debug | 251 | 50.91 |
| macOS ARM64 | ASan+UBSan | 251 | 161.09 |
| macOS ARM64 | TSan | 251 | 345.75 |
| Ubuntu ARM64 | Release | 251 | 4.96 |
| Ubuntu ARM64 | Debug | 251 | 31.58 |
| Ubuntu ARM64 | ASan+UBSan | 251 | 120.30 |
| Ubuntu ARM64 | TSan | 251 | 170.13 |
| Ubuntu x86-64 (emulated) | Release | 251 | 21.34 |
| Ubuntu x86-64 (emulated) | Debug | 251 | 80.67 |

## Independent private M2 differential runs

All six private runs below are fresh final-source Release executions using seeds 1103 and 84589. The private driver reuses the independent M1 reference map and fixed generator, checks each generated read and changed key, compares the visible sequence after every call, and reads all known keys after each reopen. The generator covers Put, Delete, Get, mixed WriteBatch, repeated updates, binary and empty values, and tombstones. Each path uses actual rotation and flush with an 8 MiB threshold in the long runs. Read-source hits include tombstones. Every listed authoritative SST was fully verified against its persisted descriptor. The 10,000-call workloads use a 96 KiB threshold. Wait counts record condition waits and can include repeated waits by a writer.

| Platform | Seed | Calls | Reopens | Rotations / flushes / SSTs | Active / sealed / SST hits | Total reads | Waits | SST / WAL bytes | Peak RSS bytes | Seconds |
| --- | ---: | ---: | ---: | --- | --- | ---: | ---: | --- | ---: | ---: |
| macOS ARM64 | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1542261 / 3097 / 253308 | 1831862 | 14 | 32202435 / 131807 | 19202048 | 151.63 |
| macOS ARM64 | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1539031 / 3304 / 254897 | 1830386 | 14 | 32206623 / 88523 | 19349504 | 159.67 |
| Ubuntu ARM64 | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1546697 / 4080 / 247889 | 1831862 | 15 | 31545002 / 1055986 | 24649728 | 144.68 |
| Ubuntu ARM64 | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1543592 / 3787 / 249853 | 1830386 | 11 | 31560189 / 1000367 | 24764416 | 107.33 |
| Ubuntu x86-64 (emulated) | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1546697 / 3890 / 248079 | 1831862 | 13 | 31545002 / 1055986 | 29130752 | 186.10 |
| Ubuntu x86-64 (emulated) | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1543592 / 4078 / 249562 | 1830386 | 9 | 31560189 / 1000367 | 29425664 | 134.80 |

| Platform | Seed | Sync / async calls | Mean sync / async call ms | Mean read ms | Total flush / Open ms |
| --- | ---: | --- | --- | ---: | --- |
| macOS ARM64 | 1103 | 80 / 659326 | 14.928 / 0.014 | 0.076 | 914.357 / 205.639 |
| macOS ARM64 | 84589 | 80 / 660208 | 14.994 / 0.016 | 0.080 | 1007.49 / 241.886 |
| Ubuntu ARM64 | 1103 | 80 / 659326 | 12.821 / 0.015 | 0.071 | 1183.04 / 279.367 |
| Ubuntu ARM64 | 84589 | 80 / 660208 | 6.602 / 0.010 | 0.053 | 670.419 / 180.461 |
| Ubuntu x86-64 (emulated) | 1103 | 80 / 659326 | 10.559 / 0.017 | 0.093 | 1333.95 / 365.374 |
| Ubuntu x86-64 (emulated) | 84589 | 80 / 660208 | 4.374 / 0.008 | 0.069 | 692.86 / 206.512 |

Across the 20 private 10,000-call runs, every seed reopened five times and verified persisted SSTables. The table groups the observed ranges from the two seeds per configuration. Exact per-seed readings and workload durations are in the platform logs.

| Platform | Preset | Rotations / flushes / SSTs | Active hits | Sealed hits | SST hits | Peak RSS bytes |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| macOS ARM64 | Release | 23 / 23 / 23 | 14314–14406 | 109–117 | 11237–11291 | 3784704 |
| macOS ARM64 | Debug | 23 / 23 / 23 | 14314–14406 | 76–78 | 11278–11322 | 3391488–3473408 |
| macOS ARM64 | ASan+UBSan | 23 / 23 / 23 | 14314–14406 | 64–79 | 11290–11321 | 82919424–99024896 |
| macOS ARM64 | TSan | 23 / 23 / 23 | 14314–14406 | 55–57 | 11297–11345 | 57835520–58785792 |
| Ubuntu ARM64 | Release | 23 / 23 / 23 | 14420–14554 | 199–221 | 11027–11053 | 4317184–4333568 |
| Ubuntu ARM64 | Debug | 23 / 23 / 23 | 14420–14554 | 85–113 | 11135–11167 | 4423680–4685824 |
| Ubuntu ARM64 | ASan+UBSan | 23 / 23 / 23 | 14420–14554 | 61–87 | 11161–11191 | 448172032–451641344 |
| Ubuntu ARM64 | TSan | 23 / 23 / 23 | 14420–14554 | 43–45 | 11205–11207 | 44867584–48001024 |
| Ubuntu x86-64 (emulated) | Release | 23 / 23 / 23 | 14420–14554 | 408–471 | 10777–10844 | 13070336–13074432 |
| Ubuntu x86-64 (emulated) | Debug | 23 / 23 / 23 | 14420–14554 | 95–104 | 11148–11153 | 13053952–13058048 |

## Independent public M1 Release differential runs

The baseline executable connects to public M1 only. Each run executed one million generated API calls and five reopens, with the established all-async workload.

| Platform | Seed | Calls | Reopens | Peak RSS bytes | Seconds |
| --- | ---: | ---: | ---: | ---: | ---: |
| macOS ARM64 | 1103 | 1000000 | 5 | 233619456 | 13.5441 |
| macOS ARM64 | 84589 | 1000000 | 5 | 233619456 | 15.2627 |
| Ubuntu ARM64 | 1103 | 1000000 | 5 | 243126272 | 27.0046 |
| Ubuntu ARM64 | 84589 | 1000000 | 5 | 242900992 | 17.1614 |
| Ubuntu x86-64 (emulated) | 1103 | 1000000 | 5 | 247078912 | 39.6939 |
| Ubuntu x86-64 (emulated) | 84589 | 1000000 | 5 | 247181312 | 15.7947 |

## Checkpoint scope and remaining limits

The original implementation paths and this assessment form the following 20-file scope. Assessment changes are confined to the new collective-publication regression, this report, and the development log. Comparing the complete production inputs against the prior implementation snapshot showed byte-for-byte equality.

| Area | Paths |
| --- | --- |
| Engineering records | `docs/architecture.md`, `docs/benchmarks.md`, `docs/design.md`, `docs/m2-6-assessment.md`, `docs/m2-6-implementation.md`, `docs/progress.md` |
| Private lifecycle and Env contract | `include/lsmkv/env.h` (comment only), `src/db/m2_db.cc`, `src/db/m2_db.h` |
| Frozen MemTable and WAL/manifest publication | `src/memtable/memtable.cc`, `src/memtable/memtable.h`, `src/metadata/publisher.cc`, `src/metadata/publisher.h`, `src/wal/log_writer.cc`, `src/wal/log_writer.h` |
| Verification | `tests/CMakeLists.txt`, `tests/fuzz/m2_differential_test.cc`, `tests/integration/m2_db_test.cc`, `tests/unit/log_writer_test.cc`, `tests/unit/memtable_test.cc` |

Ordinary SSTable checking remains narrower than whole-file verification. Required dependency damage fails closed. The verified filesystem-barrier ordering assumes the accepted storage contract. Physical power-loss durability remains unverified, and coherent rollback of both root records and their dependencies remains outside the independently detectable failure model. Uncompacted L0 growth increases disk and lookup costs without a global bound. Slow readers can retain old arenas and metadata, and application calls must quiesce before Close. M2.7 owns integrated process termination and the full 26-row durable filesystem oracle for this private lifecycle. M2.8 owns final qualification and the public activation gate. [Approved storage contract](m2-storage-spec.md)

## Verdict

**ACCEPTED.** Every mandatory M2.6 criterion passed. The failed-preparation defect is resolved and independently reproduced on the earlier predicate. The collective-publication coverage gap is closed. There are no unresolved critical or high-severity findings. All six private and six public million-call workloads used the assessed source identity shown above. The 20-file checkpoint is authorized locally under this review. Public M2 activation and M2.7 work remain subject to separate authorization.
