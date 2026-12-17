# M2.6 · Private write, rotation, and flush lifecycle

## Baseline and owner decision

Implementation started from clean `milestone/m2` at accepted M2.5 `68f14c04c04481681f3210a3197845c7649575eb`, descended from published M1 `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. The local author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. The original implementation brief required premature public activation. The conflict with M2R-04 was reported before source changes or test execution. The owner approved the full private lifecycle under the accepted gates. M2.7 qualifies the same lifecycle with integrated crash and fault tests. M2.8 owns final acceptance and separately authorized public activation. The accepted architecture, phase gates, and wire formats were preserved. [Phase gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [M2R-04](m2-architecture-review.md#m2r-04--high--public-activation-before-the-full-persistence-path-is-qualified)

## Implementation plan and entry points

1. Share M2.5 recovery across the private inspection and live entry points. Give the live handle the inspected active WAL, refreshed publisher, and recovered view. Start its worker before assigning Open's output.
2. Add frozen MemTable traversal and exact physical WAL endpoint calculation. Reuse the M1 batch validation, encoding, and prepared insertion contracts.
3. Prestage the fixed root records and the rotation candidate. Serialize writes and worker publications with the same writer mutex. Install one sequence watermark per batch.
4. Stream completed generations through the accepted table builder. Publish the SSTable namespace before the flush edit. Install the durable Version before deleting the covered log.
5. Exercise public M1 and private M2 separately. Verify rotation, flush, retained versions, guarded acknowledgement, backpressure, uncertainty and reopen.

Public `DB::Open` still calls `DBImpl::OpenDB` and enters the M1 layout and write path. The installed headers expose the same API. `m2::RecoveredDB::OpenLive` is declared in the private source tree. It selects M2 for an isolated path, including explicit legacy adoption when it encounters the exact M1 layout. `RecoveredDB::Open` also uses the shared recovery implementation and continues to provide an inspection-only handle to M2.5 fixtures. No alternate implementations of recovery, write, rotation, or flush are needed. A present invalid CURRENT fails closed. The public M1 path continues to reject adopted directories.

Native Open captures an absolute spelling before taking LOCK. Its final path component retains the accepted no-follow checks. All subsequent path-based reads, manifest appends, staging, renames, namespace barriers and retirement use that same base. WAL appends use the file handle validated under LOCK. Custom Env implementations own their path semantics and support concurrent operations on independent handles and the namespace. External replacement of the database directory or LOCK inode while it is held is outside the cooperating opener contract.

## State machines and durability

### Writes and read views

The writer validates the batch and waits if the nonempty active table has reached its arena threshold. A healthy empty batch returns immediately. A nonempty batch reserves a checked contiguous sequence range from C, encodes one logical WAL record, and predicts its physical end including each CRC header, short-tail padding and a header-only FIRST when seven bytes remain. For a synced write, the publisher prepares both root envelopes before append. The MemTable prepares the nodes before writing. Retained arena growth after failed preparation can trigger rotation of a nonempty table. An empty table with any retained arena allocation is replaced before another preparation.

A successful async write appends and verifies the WAL extent, then publishes C. D and W retain their previous values. A successful synced write follows this operation order.

```text
append complete batch to active WAL
verify new file extent equals the predicted logical batch end
sync WAL
create CURRENT.tmp, append, verify size, sync, checked close
rename CURRENT.tmp to CURRENT, sync database directory
create CURRENT.guard.tmp, append, verify size, sync, checked close
rename CURRENT.guard.tmp to CURRENT.guard, sync database directory
link all prepared MemTable nodes
assign new C and the settled root together under state mutex
return success
```

One WAL file sync, two root file syncs and two directory syncs protect a successful synced batch. Later sync, sealing or flush may protect earlier async writes. A failed or thrown persistence call leaves the previous read view installed, disables writes and dependent namespace publication, and wakes waiters. A caller may see an error for a whole batch that recovers from a valid WAL suffix or a settled fence. The existing M2.5 recovery rules decide which extents are authoritative. An acknowledged synced batch is protected by its settled fence, a sealed interval, or a later settled table generation under the accepted filesystem model.

Get copies C, active and sealed table pins, and the installed Version under the state mutex. Point lookups run outside that mutex, selecting the active MemTable, sealed MemTable, then candidate L0 files from newest generation to oldest. A matching tombstone stops lookup. Each candidate file is opened transiently. Found values are copied before releasing the borrowed view. Historical private reads filter every source by the requested sequence and the captured C.

### Rotation, flush and close

| State | Transition and durability boundary |
| --- | --- |
| Recovered or active | Reuse the same inspected append handle at its retained physical size, which can include legal complete padding beyond W. Recovered sealed work takes priority. |
| Rotation requested | With the writer mutex held, allocate the new MemTable and WAL ID and prepare Rotate, CURRENT and guard before sealing. Sync and close the old WAL through T=C. Exclusively create and sync the empty replacement WAL, then sync its directory. Append Rotate at the selected manifest extent and sync the manifest. Settle CURRENT and guard with A=new, D=T and W=0. Freeze the old table and atomically install the two roles. |
| One immutable pending | The worker pins the frozen table and streams every internal record in comparator order. It preserves every version, tombstone and original sequence. If the table builder reports full, finish that file and retry the unconsumed record in the next file. One active table can fill while the worker builds. Further writes wait. |
| Publishing outputs | Exclusively create each numbered temporary file, finish and check its full extent, sync and check Close. Check the final name is vacant. Under writer serialization, check health and stopping and rename. Once all outputs are ready, reacquire the writer mutex, check health and stopping, then sync the directory before appending the flush transaction. |
| Installing | Append and sync the complete flush transaction. Use the latest active-WAL D/W with its new manifest extent E. Settle both root records, then atomically install the Version and drop the sealed role. The frozen pin survives the assignment. Only after settlement delete the covered WAL and sync the directory. |
| Failed or closing | No further authoritative transitions follow a terminal failure. A cleanup failure after settlement is recorded and can be retried by a later Open. Once callers quiesce, Close signals stop, joins outside the writer mutex, closes the active log and releases pins and LOCK. A worker that has already entered settlement finishes the transition. An uninstalled generation remains recoverable from its WAL. |

The writer mutex orders reservations, WAL appends, state transitions, metadata writes and namespace publication. The worker streams SSTable bytes and syncs individual output files outside both DB mutexes. A pending stream can leave an orphan when a foreground writer fails, and the worker checks terminal state before publishing a final output name or the directory barrier. When needed, the lock order is writer mutex then state mutex. The state mutex protects capture and assignment only. Waits, Env calls, joining and observer calls run outside it. Notification and wait predicates use the writer mutex. The one sealed table bounds queued work. An individual batch may overshoot the arena threshold, a slow reader may pin retired state, and total process memory can exceed the arena threshold.

## Acceptance matrix

| Gate | Evidence |
| --- | --- |
| Public M1 boundary, private creation and explicit adoption | `PublicM1AndExplicitPrivateAdoption` checks the directory namespace and legacy WAL byte identity and asserts M1 rejection after adoption. The published M1 binary check is recorded below. |
| Sequence range, oversized batch, prepare-before-I/O, original history | Reuse of `ReserveSequenceRange`; existing range and invalid-input tests; `PreparationExhaustionLeavesWalUntouchedAndWorkerUsable`, `RepeatedFlushRetiresCoveredWalAndPreservesHistory`, frozen traversal test and independent model. |
| Atomic read watermark and retained views | `BatchWatermarkHidesPartiallyLinkedNodes`, `CapturedViewSurvivesRotationAndInstallation`, `ReadersPinOlderDiskVersionAcrossInstallation`, concurrent historical read stress, and sealed-source reads during waiter tests. |
| Exact WAL endpoint, durable acknowledgement, and exhausted publication | `ExactFenceAndBarrierOrder` compares the recorded operation trace, a physical reader's fragmented batch end and on-disk recovery. The WAL writer regression checks an empty generic record after each tail-padding width. `ExhaustedPublicationIsRejectedBeforeWalAppend` verifies unchanged bytes and that a subsequent async write is possible. |
| Live failure latch and whole-batch replay | 30 injected synced-write outcomes, two false-success short WAL appends, and the failed-worker and failed-writer interleavings. |
| Rotation, one pending generation, stall and wakeup | `BlockedWritersWakeOnUncertainWorkerFailure` holds flush construction, fills the replacement, observes three blocked writers, and checks their returned failures. The timed and deterministic tests exercise shutdown and successful installs. |
| SSTable output, descriptor order, tombstones and retirement | Repeated flush and full scans, independent differential inventories, 90 rotation/flush injection outcomes and four post-settlement cleanup outcomes. Recovery tests verify both the held and retired WAL states. |
| Close, reopen and directory identity | `CloseJoinsBeforeReleasingLockAndResumesSealedWal`, `NativeRelativePathAnchorsWorkerAndAllPublication`, `WorkerDoesNotPublishAfterALatchedWriteFailure` and both differential seeds. |
| Cross-platform regression and resources | See the commands, matrix, and private and public workload observations below. |

## Traceability to the ten M2.0 findings

| Finding | M2.6 disposition |
| --- | --- |
| M2R-01 · stale root selection | Reuses the accepted M2.4/M2.5 guarded selector. Live faults cover pre- and post-effect root and guard operations. |
| M2R-02 · committed manifest extent | Rotate and flush append at exact E. Failure after a complete manifest append cannot authorize the edit. Existing committed-prefix corruption tests run in the regression matrix. |
| M2R-03 · independently durable WAL endpoint | Synced append records the verified physical W and batch-end D before linking. Rotation checks the old WAL seal and the empty W for the replacement. |
| M2R-04 · premature public activation | Private `OpenLive` only, filesystem activation regressions and published M1 binary compatibility check. M2.8 owns activation. |
| M2R-05 · strict bootstrap classification | Shared M2.5 recovery and preserved LOCK acquisition and bootstrap tests. Failure leaves output unpublished. |
| M2R-06 · wakeups and pins | Single worker, checked wait predicates, notify-all on terminal transitions, version and arena pins, and joins outside lock. |
| M2R-07 · integrity boundaries | Accepted codecs, physical bounds and indexed routing. Independent scans verify generated tables; ordinary reads retain lazy validation. |
| M2R-08 · exhaustion and bounds | Publication capacity checked before synced append, reservations before file creation, arena overshoot handling, reported RSS and pending-work behavior. |
| M2R-09 · Bloom probe cycle | Deferred with Bloom implementation. |
| M2R-10 · compaction manifest semantics | Deferred with compaction. Installed SSTs are never deleted by the M2 worker. |

## Traceability to the 26 crash scenarios

Numbering follows the [approved crash matrix](m2-architecture-review.md#crash-consistency-matrix). Observed before/after faults run against MemEnv and model returned failures with or without side effects. Full power-model outcome enumeration and integrated M2 process termination belong to M2.7.

| Row | Scenario | Evidence in this handoff |
| ---: | --- | --- |
| 1 | Single-bit CURRENT corruption | M2.4 golden-root bit flips. |
| 2 | Invalid CURRENT checksum, size or envelope | M2.4/M2.5 invalid authority with byte preservation. |
| 3 | Older valid CURRENT with newer guard | Existing stale-root tests. |
| 4 | Same-publication mismatch, invalid successor or epoch gap | Existing independently encoded mismatch fixtures. |
| 5 | Coherent rollback of both records | Outside the independently detectable failure model. |
| 6 | Missing CURRENT | Existing exact-bootstrap and guard-evidence tests. |
| 7 | Interrupted CURRENT replacement | Live failed rename and directory sync on both sides of the operation; reopen. |
| 8 | CURRENT temporary-file Sync fails | Live failed Sync before and after effect on write, Rotate and Flush. |
| 9 | CURRENT directory Sync fails | Live failed directory Sync and no acknowledgement or premature retirement. |
| 10 | Guard publication failure | Live failed create, append, sync, close, rename and directory sync for each publication. |
| 11 | MANIFEST ends before E | Existing required-extent corruption fixtures. |
| 12 | Complete unpublished manifest records | Live failed metadata publication after manifest append, then reopen under selected E. |
| 13 | Partial unpublished append or discontiguous bytes beyond E | Live partial append plus existing suffix fixtures. Mixed persistent ranges remain M2.7. |
| 14 | Damage within committed manifest | Existing committed manifest parser and replay tests. |
| 15 | WAL shorter than W at a clean batch boundary | Existing active fence truncation fixtures. |
| 16 | WAL cut inside a required batch or wrong D | Existing fragmented fixture checks plus the live exact fragmented endpoint trace. |
| 17 | Corruption within durable WAL extent | Existing backing I/O and fenced corruption tests. |
| 18 | Async suffix beyond W | Live async trace, short-success append faults and M2.5 suffix repair and paranoid rejection tests. |
| 19 | Failed endpoint publication | 30 returned failure/exception outcomes and full-batch replay checks. |
| 20 | Interrupted rotation | Old WAL sync/close, replacement creation and sync, edit and both root stages, followed by reopen. |
| 21 | Interrupted SSTable publication | Output construction, file sync/close, rename, directory barrier, flush transaction and root/guard faults. |
| 22 | Interrupted WAL retirement | Delete and final directory sync errors on both sides of the operation. |
| 23 | Repeated crashes in Open or repair | Prior recovery fault tests and repeated successful live reopen. Repeated process termination remains M2.7. |
| 24 | Interrupted M1 adoption | Existing bootstrap injection plus explicit private adoption followed by live writes. |
| 25 | Suspicious legacy WAL tail | Existing strict absent-authority adoption and offline repair behavior. |
| 26 | ID or publication exhaustion | Existing numbering and recovery preflight tests plus synced-write byte preservation at maximum publication. |

## Remaining limits

Ordinary SSTable validation covers the footer, index and accessed checked blocks. Whole-file verification is available through the existing table verifier and `sst_dump`. Compaction, Bloom filters, block caching and public snapshots remain outside M2.6. Uncompacted L0 grows with each flush and can increase candidate-file I/O, reopen validation cost and disk usage. The worker does not impose a global memory, disk or shutdown latency bound. Physical power-loss durability is unverified. Coherent rollback of CURRENT and CURRENT.guard together is outside the independently detectable failure model.

## Reproduction

Native macOS ARM64 used Apple Clang 21.0.0, CMake 4.3.3, and Ninja 1.13.2. Both container architectures ran Ubuntu 24.04.5 LTS with GCC 13.3, CMake 3.28.3, and Ninja 1.11.1. The Ubuntu ARM64 sanitizer presets used Clang 18.1.3. x86-64 ran under emulation.

The platform runner copies `CMakeLists.txt`, `CMakePresets.json`, `include`, `src`, `tests` and `tools` into a fresh scratch tree and checks that each matches the candidate by recursive diff before and after the runs. It uses the checkout's existing GoogleTest source and existing Google Benchmark source for Release. Linux ARM64 sanitizer jobs use Clang 18. Each build log and each CTest transcript, including the underlying LastTest log, is checked for compiler warnings, sanitizer diagnostics and skipped tests. The executable name distinguishes private M2 from public M1.

```bash
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
bash build/m26-evidence/run-matrix.sh "$PWD" debug release asan-ubsan tsan
docker exec lsmkv-m16-arm64 bash /source/build/m26-evidence/run-matrix.sh /source debug release asan-ubsan tsan
docker exec lsmkv-m16-amd64 bash /source/build/m26-evidence/run-matrix.sh /source debug release
```

The runner uses the following commands in each copied source tree.

```bash
cmake --preset "$preset" -DLSMKV_ENABLE_CRASH_TESTS=ON \
  "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$root/build/debug/_deps/googletest-src"
# Add "-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$root/build/release/_deps/googlebenchmark-src" in Release.
cmake --build --preset "$preset"
ctest --preset "$preset" -j1
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed"
  build/release/tests/lsmkv_m2_differential "$seed" 1000000
done
```

The final recheck reused those configured scratch trees after updating only the two WAL boundary files. `run-wal-recheck.sh` compared every input against the final source, rebuilt and ran every preset again, and repeated the Release workloads. The empty physical-record case does not occur in nonempty DB batches, and the public and private DB paths skip WAL I/O for empty batches.

```bash
bash build/m26-evidence/run-wal-recheck.sh "$PWD" "$native_scratch" debug release asan-ubsan tsan
docker exec lsmkv-m16-arm64 bash /source/build/m26-evidence/run-wal-recheck.sh /source "$arm64_scratch" debug release asan-ubsan tsan
docker exec lsmkv-m16-amd64 bash /source/build/m26-evidence/run-wal-recheck.sh /source "$amd64_scratch" debug release
```

The native TSan differential exceeded the original 120-second CTest limit under load. The isolated runs passed at the original bound in 116.36 and 118.85 seconds. The two differential tests now allow 240 seconds. Their operations, assertions, source paths and seed counts are unchanged, and the individual lifecycle/concurrency tests keep their 45-second limit. The native rerun uses the final CMake input and the same TSan preset with Release workloads complete. Reconfiguring the nine completed configurations after this timeout-only change reported no Ninja build work.

```bash
# Rerun the two cases at the original bound to isolate the timeout.
(cd "$native_scratch" && ctest --preset tsan -j1 --rerun-failed -V)
# Reconfigure and run the complete native TSan suite with the final test bounds.
bash build/m26-evidence/run-native-tsan-final.sh "$PWD" "$native_scratch"
```

The final source recheck replaces only the empty-arena admission logic and extends its existing deterministic test to cover retained memory below the threshold. The runner compares the full candidate source, rebuilds, and reruns all ten configurations. The successful-path million-call workloads above preceded that last failed-preparation refinement.

```bash
bash build/m26-evidence/run-final-acceptance.sh "$PWD" "$native_scratch" debug release asan-ubsan tsan
docker exec lsmkv-m16-arm64 bash /source/build/m26-evidence/run-final-acceptance.sh /source "$arm64_scratch" debug release asan-ubsan tsan
docker exec lsmkv-m16-amd64 bash /source/build/m26-evidence/run-final-acceptance.sh /source "$amd64_scratch" debug release
```

Supplemental native verification used `bash build/m26-evidence/verify-oracles.sh`. This builds the tag's source directly from `git archive refs/tags/m1`, compiles the earlier published-M1 fixture driver against that archive, then uses the new private live entry point to adopt and append to that fixture. The published binary returned `NotSupported: MANIFEST-based database` after adoption. `nm -C build/release/tests/lsmkv_differential | rg 'm2::RecoveredDB'` produced no matches. The probe source and raw results are in local ignored `build/m26-evidence/`.

```bash
clang-format --dry-run --Werror include/lsmkv/env.h src/db/m2_db.{cc,h} \
  src/memtable/memtable.{cc,h} src/metadata/publisher.{cc,h} \
  src/wal/log_writer.{cc,h} tests/integration/m2_db_test.cc \
  tests/unit/memtable_test.cc tests/unit/log_writer_test.cc \
  tests/fuzz/m2_differential_test.cc
git diff --check
git diff --exit-code HEAD -- src/db/db_impl.cc include/lsmkv/db.h \
  include/lsmkv/options.h PROJECT_A_LSM_KV_SPEC.md docs/m2-storage-spec.md \
  docs/m2-architecture-review.md docs/file_formats.md
git rev-parse HEAD 'refs/tags/m1^{}'
git for-each-ref --format='%(refname) %(objectname)' refs/tags refs/stash
git config --local --get-regexp '^user\.'
git status --short
```

## Supplemental native observations

Five 54 MiB versions of one key created two SSTables in one generation. The files were 226,492,700 bytes (sequences 2–5) and 56,623,226 bytes (sequence 1). Every historical seek returned its original 54 MiB value after reopen. `sst_dump --verify` scanned both live outputs. Peak RSS was 455,360,512 bytes. This exercises live writer rollover and a same-user-key split independently of the standalone builder fixture.

| Separate native probe | API writes | Mean write call | When measured |
| --- | ---: | ---: | --- |
| All sync | 120 | 19.145 ms | 120 fenced writes, WAL endpoint 986,260 bytes. |
| All async | 2,000 | 0.478 ms | 14 settled SSTables at sampling, flushed through sequence 1,764. Old WAL seal protects through sequence 1,890, with W=0 in the replacement at that sample. |

Both probes used 8 KiB values and a 1 MiB write buffer. The sync probe measured 120 WAL syncs, 240 protocol-required root file syncs and 240 protocol-required root directory syncs across its acknowledged writes, excluding bootstrap. The exact per-batch sequence was separately checked with the Env recording test. The async probe's average includes any admission waits. Results are local sanity measurements with other programs active. These results describe call latency under the stated local workload.

## Final regression matrix

The final source passed 2,500 CTest executions. Each configuration ran 250 tests, including the 17 existing M1 process-crash cases, 24 existing M2.5 integration cases and 21 additions in M2.6. The additions comprise 17 lifecycle tests, two private 10,000-call differential tests, frozen traversal and checked WAL framing. Seven lifecycle cases specifically exercised controlled concurrency, pinning, notification or shutdown. The live tests covered 30 synced-write faults, 90 rotation/flush faults, four cleanup faults and two short or zero-success WAL appends, plus the worker and writer failure interleavings. The final passing matrix recorded zero failures, skips, compiler warnings and sanitizer findings. The preliminary native TSan runs timed out in the two private differential cases with the 120-second limit, while the other cases passed. The private differential CTest timeout was increased to 240 seconds with the operation streams, checks and per-lifecycle test timeouts preserved. Both native differential tests passed the isolated rerun, followed by the final full matrix with the longer test-only bound. Clang static analysis of the four changed implementation units, format checks and whitespace checks passed.

| Platform | Preset | Passes | CTest seconds |
| --- | --- | ---: | ---: |
| macOS ARM64 | Debug | 250 | 52.91 |
| macOS ARM64 | Release | 250 | 14.84 |
| macOS ARM64 | ASan+UBSan | 250 | 129.50 |
| macOS ARM64 | TSan | 250 | 305.29 |
| Ubuntu ARM64 | Debug | 250 | 27.85 |
| Ubuntu ARM64 | Release | 250 | 5.41 |
| Ubuntu ARM64 | ASan+UBSan | 250 | 95.50 |
| Ubuntu ARM64 | TSan | 250 | 143.14 |
| Ubuntu x86-64 (emulated) | Debug | 250 | 75.44 |
| Ubuntu x86-64 (emulated) | Release | 250 | 22.05 |

## Private M2 differential runs

The six million-call runs were captured before the final preparation-fault refinement. That refinement applies only to a previously empty MemTable after a failed preparation, a path the successful generated workloads do not take. The final ten-configuration matrix includes the extended failure test and both 10,000-call seeds. The separate private executable feeds the existing seeded operation generator into the independent M1 reference model. It verifies every generated read, each affected key after writes, the committed sequence after every call, and the known key universe after each reopen. Reads attributed to active, sealed or SST sources include tombstone hits. Writes classified as async include empty batches. The threshold is 96 KiB for 10,000 calls and 8 MiB for one million calls. Every final authoritative SST is scanned with the table verifier and checked against its Version descriptor. The workload samples elapsed time at the call boundary, including admission, file I/O and synchronization. Rotation, flush and wait counts are observed transitions, and wait counts can include more than one wait per writer.

| Platform | Seed | Calls | Reopens | Rotations / flushes / SSTs | Active / sealed / SST hits | Total reads | Waits | SST / WAL bytes | Peak RSS bytes | Seconds |
| --- | ---: | ---: | ---: | --- | --- | ---: | ---: | --- | ---: | ---: |
| macOS ARM64 | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1542261 / 3372 / 253033 | 1831862 | 21 | 32202435 / 131807 | 20709376 | 219.99 |
| macOS ARM64 | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1539031 / 3307 / 254894 | 1830386 | 14 | 32206623 / 88523 | 21004288 | 196.23 |
| Ubuntu ARM64 | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1546697 / 3565 / 248404 | 1831862 | 17 | 31545002 / 1055986 | 24543232 | 195.52 |
| Ubuntu ARM64 | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1543592 / 4045 / 249595 | 1830386 | 12 | 31560189 / 1000367 | 24870912 | 134.04 |
| Ubuntu x86-64 (emulated) | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1546697 / 3865 / 248104 | 1831862 | 12 | 31545002 / 1055986 | 29294592 | 215.18 |
| Ubuntu x86-64 (emulated) | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1543592 / 3843 / 249797 | 1830386 | 9 | 31560189 / 1000367 | 29556736 | 171.20 |

| Platform | Seed | Sync / async calls | Mean sync / async call ms | Mean read ms | Total flush / Open ms |
| --- | ---: | --- | --- | ---: | --- |
| macOS ARM64 | 1103 | 80 / 659326 | 15.995 / 0.019 | 0.111 | 1282.93 / 286.431 |
| macOS ARM64 | 84589 | 80 / 660208 | 13.600 / 0.017 | 0.099 | 1092.74 / 247.957 |
| Ubuntu ARM64 | 1103 | 80 / 659326 | 12.434 / 0.019 | 0.097 | 1720.79 / 388.116 |
| Ubuntu ARM64 | 84589 | 80 / 660208 | 7.483 / 0.012 | 0.067 | 877.328 / 293.812 |
| Ubuntu x86-64 (emulated) | 1103 | 80 / 659326 | 7.140 / 0.013 | 0.110 | 1100.83 / 369.637 |
| Ubuntu x86-64 (emulated) | 84589 | 80 / 660208 | 5.609 / 0.012 | 0.087 | 947.815 / 299.85 |

Across the 20 private 10,000-call runs, every seed reopened five times and verified persisted SSTables. The table groups the observed ranges from the two seeds per configuration. Exact per-seed readings and workload durations are in the platform logs.

| Platform | Preset | Rotations / flushes / SSTs | Active hits | Sealed hits | SST hits | Peak RSS bytes |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| macOS ARM64 | Debug | 23 / 23 / 23 | 14314–14406 | 78–85 | 11269–11322 | 3358720–3506176 |
| macOS ARM64 | Release | 23 / 23 / 23 | 14314–14406 | 78–104 | 11250–11322 | 3473408–3522560 |
| macOS ARM64 | ASan+UBSan | 23 / 23 / 23 | 14314–14406 | 65–71 | 11283–11335 | 249266176–354140160 |
| macOS ARM64 | TSan | 23 / 23 / 23 | 14314–14406 | 58–62 | 11292–11342 | 59326464–59375616 |
| Ubuntu ARM64 | Debug | 23 / 23 / 23 | 14420–14554 | 104–124 | 11124–11148 | 4554752 |
| Ubuntu ARM64 | Release | 23 / 23 / 23 | 14420–14554 | 187–428 | 10820–11065 | 4333568–4464640 |
| Ubuntu ARM64 | ASan+UBSan | 23 / 23 / 23 | 14420–14554 | 63–73 | 11175–11189 | 459161600–466972672 |
| Ubuntu ARM64 | TSan | 23 / 23 / 23 | 14420–14554 | 45–46 | 11202–11207 | 46682112–46960640 |
| Ubuntu x86-64 (emulated) | Debug | 23 / 23 / 23 | 14420–14554 | 57–98 | 11154–11191 | 13070336–13074432 |
| Ubuntu x86-64 (emulated) | Release | 23 / 23 / 23 | 14420–14554 | 440–512 | 10736–10812 | 13053952–13058048 |

## Public M1 Release differential runs

The baseline executable connects to public M1 only. Each run executed one million generated API calls and five reopens, with the established all-async workload.

| Platform | Seed | Calls | Reopens | Peak RSS bytes | Seconds |
| --- | ---: | ---: | ---: | ---: | ---: |
| macOS ARM64 | 1103 | 1000000 | 5 | 233816064 | 22.0006 |
| macOS ARM64 | 84589 | 1000000 | 5 | 233799680 | 16.334 |
| Ubuntu ARM64 | 1103 | 1000000 | 5 | 242888704 | 57.619 |
| Ubuntu ARM64 | 84589 | 1000000 | 5 | 243101696 | 18.7485 |
| Ubuntu x86-64 (emulated) | 1103 | 1000000 | 5 | 247197696 | 27.0015 |
| Ubuntu x86-64 (emulated) | 84589 | 1000000 | 5 | 247181312 | 23.3874 |

## Changed files

| Area | Paths |
| --- | --- |
| Private lifecycle and Env contract | `src/db/m2_db.h`, `src/db/m2_db.cc`, `include/lsmkv/env.h` (comment only) |
| Frozen traversal | `src/memtable/memtable.h`, `src/memtable/memtable.cc` |
| Exact framing and guarded publication | `src/wal/log_writer.h`, `src/wal/log_writer.cc`, `src/metadata/publisher.h`, `src/metadata/publisher.cc` |
| Tests | `tests/CMakeLists.txt`, `tests/integration/m2_db_test.cc`, `tests/unit/memtable_test.cc`, `tests/unit/log_writer_test.cc`, `tests/fuzz/m2_differential_test.cc` |
| Engineering record | `docs/m2-6-implementation.md`, `docs/architecture.md`, `docs/design.md`, `docs/progress.md`, `docs/benchmarks.md` |

## Handoff

**READY FOR INDEPENDENT ASSESSMENT.** The final changes are unstaged on `milestone/m2` at accepted M2.5. The M0 and M1 tags and the existing stash match the baseline. The accepted project specification, M2.0 phase gates, wire-format documents and public M1 implementation match the baseline exactly. M2.7 crash qualification and M2.8 public activation await their respective authorization.
