# M2.7 · Private crash and fault qualification

## Baseline and qualification plan

The clean starting checkpoint is `8be1ca60f037719616ea11e15fa6cb91b4484fd4` on `milestone/m2`. Public Open retains M1 through M2.7. M2.8 owns public activation. This phase exercises the private lifecycle under the existing storage contract. [Accepted gate](m2-storage-spec.md#implementation-dependency-graph-and-acceptance)

| Component and requirement | Existing evidence | New qualification and permitted outcome |
| --- | --- | --- |
| WAL append and sync fence | M2.5 exact fence replay and M2.6 returned errors | Stop workers at exact operations before or after effects. Compare the recovered ordered batch prefix and the bytes below W. Vary unsynced data and file extent in the model. |
| Rotation, frozen data and SST publication | M2.6 runtime, wakeup and collective rollover tests | Stop at dependency barriers, manifest edits and guard settlement. Check selected authority and history across rollover. |
| Root, guard and manifest | M2.4 decoding and returned-error tests | Vary pre-barrier namespace outcomes, stale roots, damage and unpublished tails. Require preservation of protected bytes and fail-closed behavior. |
| Retire, repair and refresh | M2.5 validated recovery and M2.6 cleanup | Interrupt recovery twice against one directory. Verify idempotence and required-file preservation. |
| M1 adoption and phase gate | Published M1 probe, shared LOCK and exact adoption validation | Interrupt private adoption; compare original bytes and history. Preserve the public-M1 path and regression streams. |
| Qualification | M2.6 ten configurations | Run opt-in process tests, a deterministic persistence model, regression tests and both Release differential paths. |

The [approved matrix](m2-architecture-review.md#crash-consistency-matrix) distinguishes process termination, returned errors, modeled persistence outcomes, accidental corruption and physical power loss.

## Process controller and logical oracle

The opt-in crash build reuses the M1 child controller. The private worker receives a named operation, file, occurrence and effect side. It reports readiness, acknowledged batch IDs and a Parked event. The controller confirms the selected event, sends SIGKILL and verifies the exit signal. Missing checkpoints and normal exits at a crash boundary fail. Receive and reap have deadlines. The controller preserves fixtures when it cannot reap the owned child safely. A new worker verifies logical recovery and must exit normally.

The write fixture has three two-operation batches, including a binary value, empty value, repeated key and tombstone. The controller derives the expected whole-batch prefix from the operation and its observed acknowledgements. The verifier checks all original sequences and every fixture key against the independent reference map. The controller also checks the selected WAL identifiers, flush frontier, descriptor count, required file sizes and LOCK. After recovery it confirms a settled root, unchanged authority inventory, the recovered durable sequence and allocation above all observed numbered files. Recovered-sealed work additionally resumes flushing and accepts the next contiguous batch.

There are 147 parameterized lifecycle cuts, 40 adoption cuts and two recovery cases. The repeated repair case kills three workers, for 191 confirmed SIGKILLs across 189 private CTest cases per complete run. M1 retains a distinct set of 17 public process-crash cases. Actual process tests assume an intact kernel and filesystem namespace. Modeled operation failures and the persistence-image variations below are counted separately.

### Stable process case identifiers

Indices refer to `Boundaries/M2ProcessTest.ReopensExactPrefixAndInventory/{mode}_{operation}_{index}`. The observer traces the mode, operation, basename, occurrence and effect side on failure. The final configuration uses the stable GoogleTest suffixes in CTest as well.

| IDs | Exact operation groups in enumeration order | Required outcome |
| --- | --- | --- |
| 0–7 | Prepared, three three-byte append prefixes, before/after first header append and WAL Sync | Recover a complete four- or six-sequence prefix, including every earlier acknowledged synced write. |
| 8–31 | CURRENT and guard create, append, file Sync, close and rename, then each directory barrier, all before and after | The selected valid root can be one publication ahead of its guard. WAL data is complete even if the batch has no acknowledgement. |
| 32–36 | Node linking, before C assignment, acknowledged sync, acknowledged async and async prefix tear | Recover whole batches, including acknowledged async on the surviving kernel. |
| 37–78 | Old WAL Sync and close, new WAL creation/Sync/name barrier, Rotate append/Sync/close, guarded root pair, atomically published rotation and sealed selection | Exact old or new WAL inventory. No writes to the replacement ahead of guarded rotation. |
| 79–101 | Temporary SST creation/append/Sync/close/rename, pre-install hook and namespace barrier, FlushBegin, descriptor, FlushCommit, MANIFEST Sync/close | Old authority retains its sealed WAL until complete durable publication. |
| 102–130 | Both replacement records and directory barriers, Version install, WAL unlink and cleanup directory Sync | One complete installed generation, with eligible orphan retirement only after settlement. |
| 131–146 | Earlier and later large SST append/Sync/rename, final guard rename and covered WAL retirement | All five 54 MiB historical values survive in the required WAL or collectively published SSTs. |
| Adoption 0–39 | WAL Sync; bootstrap manifest and both roots at append, Sync, close and rename; directory classification and LOCK; five DB directory barriers | Idempotent explicit adoption keeps the original WAL bytes and history. |
| `RepeatedRepairThenRefresh` | Torn append, repeated interruption after repair truncate and after refresh CURRENT rename, strict reopen and new append | Exact preserved prefix, idempotence, no partial batch and correct subsequent sequence. |
| `ResumesSealedGenerationAndAppendsOnReplacement` | Stop after an SST final name before any flush edit | Cleanup of orphan, higher file ID on resumed flush, guarded retirement and contiguous append to replacement. |

## Persistence model and fault accounting

The test-only journal wraps the real engine's Env calls using an in-memory backing Env. It records working bytes, protected bytes and unsynced ranges per inode, separately from live and durable namespace bindings. File Sync promotes bytes and extent alone. Directory Sync promotes the observed children and their bindings alone. Rename preserves the inode behind a complete name replacement. Close has no durability effect. On a cut the model can independently select old or new bindings per directory, old or live extent, and no, all, alternating, or the last pair of unsynced write ranges. Unselected bytes in a surviving extension read as zeros. The observer captures the image at the selected before- or after-effect boundary. A new Env materializes the image and the production recovery path validates it. The cases model the required legal outcomes at the chosen boundaries and fault classes, including outcomes unavailable from SIGKILL alone.

| Executable test | Cases and assertions |
| --- | --- |
| `DataExtentAndNamespaceAreIndependent` | Demonstrates file Sync without a durable name, directory Sync without latest bytes, atomic replacement and a mixed-range extension. |
| `FenceProtectsAcknowledgedPrefixAcrossUncertainEffects` | 17 selections × five reboot images. Throws after a guard effect and returns failures across WAL, root and guard operations. Checks exact live state and fence, write latch, protected bytes and recovered complete two-, four- or six-sequence prefix. |
| `FalseSuccessShortAndZeroWritesDoNotAdvanceTheFence` | Two lying success appends. Size checks detect the short extent, latch writes, preserve C and D/W, and recover only the required prior batch. |
| `ManifestExtentGatesCollectiveInstallAndRetirement` | 13 selected returned failures × five images and a second verification mode for the surviving commit range. Changes include old/new name binding, complete unpublished append, Commit surviving with zero earlier ranges, and durable or lost unlink. Checks actual Versions, required WAL presence, ready or terminal status and recovered history. |
| `RequiredDamageRejectsWithoutMutatingEvidence` | 13 damaged images in both modes. Verifies actual Corruption and unchanged directory inventory/bytes, including an eligible-looking orphan. The complete old root-and-data image demonstrates the coherent rollback limit. |
| `EveryCutInsideFragmentedFenceFailsBeforeReplay` | 71,767 extent checks from byte 41 through 71,807 reject before a backing read. Longer integrated fixture failures preserve the real file bytes. |
| `InterruptedRepairAndRefreshCanRebootTwice` | Before/after truncate at old and live extents; then four refresh interruptions with five image selections each. Checks exact protected bytes and strict reopen after repair. |
| `LegacyRootAndGuardBindingCanSurviveIndependently` | Two after-effect root replacements × five reboot images. Required original WAL bytes and every historical value survive private adoption. |
| Accepted live fault and metadata tests | 30 synced-write, 90 rotation/flush, four retire, two short/zero and two later-output outcomes from M2.6 rerun. M2.4 direct tests exercise the publisher latch and M2.5 tests preserve same-handle repair and validate required SSTs before cleanup. |

The model suite checks 210 recovery outcomes, counting normal and paranoid reopens separately when both are executed. The extent-loop probes and in-memory journal assertions are outside that count.

The successful sync trace is a checked WAL append, WAL Sync, CURRENT temp append/Sync/close/rename and directory Sync, then matching guard temp operations and directory Sync. Linking and C publication follow. Acknowledgement therefore follows three file syncs and two directory syncs. Rotation additionally checks the old seal and an empty, named replacement before publishing Rotate. A flush writes and syncs every output and syncs the namespace before publishing the MANIFEST edit. Guard settlement precedes installing the prepared Version and retiring the sealed WAL.

### Independent raw WAL and root checks

A separate native Release probe parses the wire records directly with fixed little-endian fields, an independent bitwise CRC32C, 32 KiB fragmentation, and the logical batch format. It compares exact mutation bytes, sequence ranges, the selected MANIFEST extent, root/guard checksums, physical batch ends and the controller's acknowledgements, then runs a fresh verifier.

| Confirmed SIGKILL | Physical batch ends | Selected D/W | Received acknowledgements | Recovered sequence |
| --- | --- | --- | ---: | ---: |
| After three payload bytes of the third batch | 41, 80; WAL extent 90 | 2 / 41 | 2 | 4 |
| After guard rename and before its final directory barrier | 41, 80, 71,808 | 6 / 71,808 | 2 | 6 |
| After synced acknowledgement | 41, 80, 71,808 | 6 / 71,808 | 3 | 6 |

All three selected MANIFEST 2 at E=84 and active WAL 1. The guard rename case observes the kernel-visible name, as required for process termination. The persistence model separately tests pre-barrier old-name survival.

## Coverage of the 26 approved crash scenarios

Identifiers below follow the [M2.0 crash consistency matrix](m2-architecture-review.md#crash-consistency-matrix). P denotes a confirmed process crash, M a modeled persistence/error outcome, and D explicit damage. The platform matrix records execution coverage. Counts are process test cases or modeled images, independent of assertion count.

| Row and required state | Executable evidence and variants | Observed on the completed native working-tree Debug and preliminary Release runs |
| --- | --- | --- |
| 1 · CURRENT single-bit damage | D `MetadataTest.RootGoldenBoundsAndEverySingleBit`, M integrated damage 0 | Checksummed envelope rejects. Required files and orphan evidence remain. |
| 2 · invalid envelope | D golden envelope and M damage 1/10 | Invalid CURRENT or guard rejects before any cleanup. |
| 3 · stale but valid CURRENT | D `RootFreshnessAndPendingSuccessors`, M damage 2 | Newer surviving guard rejects stale authority. |
| 4 · same publication mismatch or impossible successor | D freshness fixtures, M damage 9/12 | Valid one-step changes settle; impossible tuples reject. |
| 5 · coherent restoration of both roots and dependencies | M complete older image in `RequiredDamageRejectsWithoutMutatingEvidence` | The old state is indistinguishable from an authentic earlier checkpoint. This remains outside detectable failure. |
| 6 · missing CURRENT | M damage 3, D `FreshFlagsAndFailClosedDirectoryShapes`, P adoption | Guard prevents fallback. Exact permitted legacy skeleton can adopt. |
| 7 · interrupted CURRENT replacement | P 16–17, 28–29, 61–62 and 110–111; M old/new namespace | Both modeled valid bindings reopen, keeping the required inventory. |
| 8 · CURRENT temp Sync fails | P 12–13, M both Sync effects | Temp has no authority; required WAL prefix retained. |
| 9 · uncertain CURRENT directory Sync | P 28–29 and M both binding choices | The actual chosen root controls recovery and protected data survives. |
| 10 · guard publication failure | P 18–27, 30–31, 63–72 and 112–121; M faults; D `FailedGuardSettlementCanBeReopenedAgain` | Valid pending root settles without pre-barrier acknowledgement or unsafe retirement. |
| 11 · committed MANIFEST shorter than E | D `FramedSequenceAndCommittedExtent`, M damage 4 | Clean-short and torn committed extents reject without fallback. |
| 12 · whole unpublished MANIFEST transaction | P 98–101, M Flush MANIFEST Sync-after | Exact E excludes a fully persisted but unpublished edit. |
| 13 · discontiguous unpublished MANIFEST | P 92–97; M mixed ranges and commit-only tail in both verification modes; D `UnpublishedManifestTailAndOrphansAreExcluded` | Unselected bytes do not change E, history, or required WAL membership. |
| 14 · damage inside committed E | D metadata checks, M damage 5 | Checksum or invalid committed edit rejects without in-place repair. |
| 15 · WAL before W at a clean batch end | M damage 6 and D `RequiredDependenciesAndFencesFailWithoutMutation` | Earlier complete record cannot satisfy the durable fence. |
| 16 · within protected batch or wrong D | M all cut lengths, damage 7/11 and D fragmented fence fixtures | Reject at the byte/sequence fence, leaving exact original bytes. |
| 17 · protected WAL corruption | D required active/sealed inputs and M damage 8 | Required-byte corruption fails closed and leaves evidence. |
| 18 · complete or torn async suffix beyond W | P 35–36 and repeated repair; M extent/range choices; D `OnlyValidNativeSuffixPrefixIsRetained` | Retain the eligible contiguous whole prefix, trimming only the permitted tail. |
| 19 · failed synced endpoint | P 0–34, M 85 fence images and existing integrated return faults | No partial batch visible or recovered; acknowledged sync stays protected and writes latch on uncertainty. |
| 20 · interrupted rotation | P 37–78, M old/new WAL, manifest and root binding | Authority chooses exact old or replacement roles, with preserved historical sequence. |
| 21 · interrupted SST publication | P 79–126 and 131–144, M partial and complete edits, existing later-output faults | Required WAL or complete replacement generation selected. All versions and tombstones remain readable. |
| 22 · interrupted retirement | P 127–130 and 145–146; M old/new deleted binding | WAL may survive as an orphan or be removed following guarded publication; no data loss. |
| 23 · repeated crashes in Open or repair | P `RepeatedRepairThenRefresh`, M repair and refresh cases | Repeat interruption and recovery preserve original protected bytes, exact prefix and subsequent append. |
| 24 · interrupted M1 adoption | P 40 published-fixture cuts, M old and new bootstrap bindings | Original WAL and six sequences preserved. Published M1 refuses settled M2. |
| 25 · suspicious legacy suffix | D `LegacyTailsAreStrictAndPreserveAllBytes` | Rejected legacy WAL retained byte-for-byte for offline procedure. |
| 26 · file ID or publication exhaustion | D `ExhaustionPreservesRepairAndCleanupEvidence`, `ExhaustedPublicationIsRejectedBeforeWalAppend`, `PublicationAndObservedNumberExhaustionDoNotMutate` | Required operation returns ResourceExhausted without append, wrap or premature deletion. |

## Mapping to the architecture findings

| Finding | Evidence |
| --- | --- |
| M2R-01 stale-root authority | Rows 1–10, independent namespace choices and coherent-rollback reproduction. |
| M2R-02 committed extent | Rows 11–14, complete and discontiguous unpublished bytes. |
| M2R-03 exact WAL fence | Rows 15–19, all byte cuts inside the protected extent and independent complete-batch checks. |
| M2R-04 private activation | Private worker calls OpenLive. The public M1 runtime and binary are checked separately. |
| M2R-05 strict bootstrap | Rows 6 and 23–25, guarded adoption and fail-closed legacy tail. |
| M2R-06 wakeups and ownership | Existing blocked-writer, pinned-reader, worker-stop and joined-shutdown tests plus interrupted sealed recovery and append. |
| M2R-07 parser bounds and SST routing | Required corruption rejection and the real file-size rollover fixture with same-key lookups across both tables. |
| M2R-08 exhaustion and resource limits | Row 26, exact higher allocation floor after crash, one queued generation, accepted preparation regression and resource probe. |
| M2R-09 Bloom | Deferred under the accepted gate. |
| M2R-10 compaction | Deferred under the accepted gate. M2 has no installed-SST deletion or bounded L0 growth. |

## Native resource and published-M1 observations

The extra native Release probe stopped after the second final SST name before a Flush edit. It observed five acknowledgements and confirmed a SIGKILL. The 283,176,157-byte sealed WAL remained required. The two SSTs occupied 226,492,680 and 56,623,218 bytes, with 566,292,315 file bytes in the directory at the checkpoint. Time through reap was 1.961 s and peak worker RSS was 408,354,816 bytes. Fresh strict recovery checked all five original 54 MiB values in 0.479 s with 458,309,632 peak RSS bytes. The probe reaped both processes and removed its fixture. These are local workload measurements.

The published M1 tag was archived and built separately. Its fixture WAL SHA-256 was `c9de925ac02ccc12b2988cceec37259abd8241c44a49f913d08124fdcc1ed4ac`. All 71,808 original bytes survived private adoption. The published executable returned `NotSupported: MANIFEST-based database` after adoption.

## Execution commands

The resumed tree contained the private worker, 188 process tests and the shared process controller. The owner reported 439/439 Debug passes in 57.98 s on that tree. A subsequent native working-tree Debug run with the persistence suite and extra sealed-recovery case passed 448 tests in 69.14 s at two concurrent CTest jobs. That diagnostic run precedes the final source digest. GCC reported test-only dangling-else and shadow warnings on the first Linux attempt. The correction adds braces around GoogleTest macros, names the parameter formatter, and uses a distinct constructor parameter name. Stable CTest names also avoid displaying raw parameter storage. The final persistence test exercises the same independently surviving Commit in both verification modes. No workload or prior assertion was removed.

These commands use independently copied source trees and the local existing GoogleTest and Google Benchmark sources. The scripts and logs are in ignored local `build/m27-evidence/`. The content identity is SHA-256 over sorted per-file SHA-256 records with relative paths from CMakeLists.txt, CMakePresets.json, include, src, tests and tools. The runner checks the copy before and after execution. The compiled input digest for the final runs is `28cd9762e9d447d882f89ca47a55cb5b4c53e6a61fc56267755fce19a9cba08d` over 112 files.

```bash
export PATH="/private/tmp/lsmkv-m0-deps/bin:$PATH"
bash build/m27-evidence/prepare-legacy.sh
bash build/m27-evidence/run-final.sh "$PWD" release debug asan-ubsan tsan
docker exec -e M27_REUSE="$(sed -n '1s/^M2.7 workspace //p' build/m27-evidence/arm64.log)" \
  lsmkv-m16-arm64 bash /source/build/m27-evidence/run-final.sh /source release debug asan-ubsan tsan
docker exec -e M27_REUSE="$(sed -n '1s/^M2.7 workspace //p' build/m27-evidence/amd64.log)" \
  lsmkv-m16-amd64 bash /source/build/m27-evidence/run-final.sh /source release debug
```

Each preset used the following steps. Ubuntu ARM64 sanitizer configurations used Clang 18. macOS used Apple Clang 21 and Ubuntu ordinary builds used GCC 13.3. Emulated x86-64 ran Debug and Release. Native TSan waited for its platform's Release differentials to exit.

```bash
export LSMKV_M2_LEGACY_FIXTURE="$root/build/m27-evidence/legacy-db"
cmake --preset "$preset" -DLSMKV_ENABLE_CRASH_TESTS=ON \
  "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$root/build/debug/_deps/googletest-src"
# Release also takes "-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$root/build/release/_deps/googlebenchmark-src".
cmake --build --preset "$preset"
ctest --preset "$preset" -j1
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed"
  build/release/tests/lsmkv_m2_differential "$seed" 1000000
done
nm -C build/release/tests/lsmkv_differential | grep 'm2::RecoveredDB'
```

The archived utility used the public M1 API from the old tree. It wrote three synced batches with the same independently specified logical history as the process fixture. The adoption test copies the two M1 files into a new test directory per process cut. The published rejection check and resource probe commands were as follows.

```bash
git archive refs/tags/m1 | tar -xf - -C "$archive"
cmake -S "$archive" -B "$archive/out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$archive/out"
xcrun clang++ -std=c++17 -O2 -I"$archive/include" build/m27-evidence/legacy.cc \
  "$archive/out/liblsmkv.a" -o build/m27-evidence/published-m1
python3 build/m27-evidence/check-legacy.py "$PWD" "$PWD/build/debug/tests/lsmkv_m2_crash_worker"
python3 build/m27-evidence/measure.py "$native_scratch/build/release/tests/lsmkv_m2_crash_worker"
python3 build/m27-evidence/fence-oracle.py "$native_scratch/build/release/tests/lsmkv_m2_crash_worker"
git diff --check
git diff --exit-code HEAD -- src include docs/m2-storage-spec.md docs/m2-architecture-review.md docs/file_formats.md
```

## Findings and remediation

**M2.7T-01 · LOW · Test build diagnostics and unstable display names.** The first GCC qualification attempt on the resumed suite reported unbraced assertion macros and a shadowed GoogleTest formatter argument and scenario parameter. Those diagnostics stopped the initial Linux runner after Release CTest succeeded. CTest also rendered raw parameter object storage, making reported names unstable between discovery runs. Braces, a named formatter and a distinct constructor parameter remove the diagnostics. CTest now uses stable parameter IDs. The final runner checks every compiler log for warnings. The process test assertions and existing timeouts were preserved. [Process cases](../tests/crash/m2_crash_test.cc) · [Model cases](../tests/crash/m2_persistence_test.cc)

No production defect was reproduced that required changing the engine. The resumed suite lacked a filesystem persistence oracle for independent byte and name survival. The new journal and integrated model tests provide that coverage, including normal and paranoid recovery from an independently surviving Commit. [Test-only journal](../tests/crash/m2_persistence.h)

## Final platform matrix

All ten final-source configurations ran 448 tests each. The final matrix contains 4,480 passing executions, including 1,890 private process cases, 1,910 confirmed private SIGKILLs within those cases, 170 public M1 process cases, 80 persistence-model cases and 2,340 ordinary regression executions. There were zero final-matrix failures, skips, compiler warnings and sanitizer findings. The four supplementary native SIGKILLs from the resource and raw-fence probes are outside those counts.

| Platform | Preset | Passes | CTest seconds |
| --- | --- | ---: | ---: |
| macOS ARM64 | Release | 448 | 95.58 |
| macOS ARM64 | Debug | 448 | 184.80 |
| macOS ARM64 | ASan+UBSan | 448 | 383.41 |
| macOS ARM64 | TSan | 448 | 609.32 |
| Ubuntu ARM64 | Release | 448 | 57.18 |
| Ubuntu ARM64 | Debug | 448 | 146.19 |
| Ubuntu ARM64 | ASan+UBSan | 448 | 343.66 |
| Ubuntu ARM64 | TSan | 448 | 415.06 |
| Ubuntu x86-64 (emulated) | Release | 448 | 154.68 |
| Ubuntu x86-64 (emulated) | Debug | 448 | 353.06 |

## Final-source private M2 differential runs

All six private runs below are fresh final-source Release executions using seeds 1103 and 84589. The private driver reuses the independent M1 reference map and fixed generator, checks each generated read and changed key, compares the visible sequence after every call, and reads all known keys after each reopen. The generator covers Put, Delete, Get, mixed WriteBatch, repeated updates, binary and empty values, and tombstones. Each path uses actual rotation and flush with an 8 MiB threshold in the long runs. Read-source hits include tombstones. Every listed authoritative SST was fully verified against its persisted descriptor. The 10,000-call workloads use a 96 KiB threshold. Wait counts record condition waits and can include repeated waits by a writer.

| Platform | Seed | Calls | Reopens | Rotations / flushes / SSTs | Active / sealed / SST hits | Total reads | Waits | SST / WAL bytes | Peak RSS bytes | Seconds |
| --- | ---: | ---: | ---: | --- | --- | ---: | ---: | --- | ---: | ---: |
| macOS ARM64 | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1542261 / 3469 / 252936 | 1831862 | 22 | 32202435 / 131807 | 18989056 | 279.10 |
| macOS ARM64 | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1539031 / 3311 / 254890 | 1830386 | 16 | 32206623 / 88523 | 18939904 | 262.15 |
| Ubuntu ARM64 | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1546697 / 4068 / 247901 | 1831862 | 21 | 31545002 / 1055986 | 24584192 | 214.65 |
| Ubuntu ARM64 | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1543592 / 3957 / 249683 | 1830386 | 20 | 31560189 / 1000367 | 24649728 | 193.04 |
| Ubuntu x86-64 (emulated) | 1103 | 1000000 | 5 | 26 / 26 / 26 | 1546697 / 4056 / 247913 | 1831862 | 22 | 31545002 / 1055986 | 28901376 | 348.88 |
| Ubuntu x86-64 (emulated) | 84589 | 1000000 | 5 | 26 / 26 / 26 | 1543592 / 3808 / 249832 | 1830386 | 12 | 31560189 / 1000367 | 29167616 | 206.25 |

| Platform | Seed | Sync / async calls | Mean sync / async call ms | Mean read ms | Total flush / Open ms |
| --- | ---: | --- | --- | ---: | --- |
| macOS ARM64 | 1103 | 80 / 659326 | 42.466 / 0.059 | 0.126 | 2178.83 / 379.185 |
| macOS ARM64 | 84589 | 80 / 660208 | 29.188 / 0.046 | 0.123 | 2176.71 / 505.026 |
| Ubuntu ARM64 | 1103 | 80 / 659326 | 48.251 / 0.018 | 0.104 | 2094.31 / 541.039 |
| Ubuntu ARM64 | 84589 | 80 / 660208 | 23.105 / 0.015 | 0.096 | 1444.76 / 401.93 |
| Ubuntu x86-64 (emulated) | 1103 | 80 / 659326 | 36.702 / 0.027 | 0.174 | 3406.13 / 936.943 |
| Ubuntu x86-64 (emulated) | 84589 | 80 / 660208 | 8.083 / 0.014 | 0.105 | 1131.02 / 390.003 |

Across the 20 private 10,000-call runs, every seed reopened five times and verified persisted SSTables. The table groups the observed ranges from the two seeds per configuration. Exact per-seed readings and workload durations are in the platform logs.

| Platform | Preset | Rotations / flushes / SSTs | Active hits | Sealed hits | SST hits | Peak RSS bytes |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| macOS ARM64 | Release | 23 / 23 / 23 | 14314–14406 | 96–101 | 11258–11299 | 3080192–3293184 |
| macOS ARM64 | Debug | 23 / 23 / 23 | 14314–14406 | 61–86 | 11268–11339 | 3260416–3440640 |
| macOS ARM64 | ASan+UBSan | 23 / 23 / 23 | 14314–14406 | 62–65 | 11289–11338 | 116424704–179798016 |
| macOS ARM64 | TSan | 23 / 23 / 23 | 14314–14406 | 57–61 | 11293–11343 | 57966592–59244544 |
| Ubuntu ARM64 | Release | 23 / 23 / 23 | 14420–14554 | 308–338 | 10910–10944 | 5009408 |
| Ubuntu ARM64 | Debug | 23 / 23 / 23 | 14420–14554 | 195–198 | 11053–11054 | 5001216–5021696 |
| Ubuntu ARM64 | ASan+UBSan | 23 / 23 / 23 | 14420–14554 | 64–75 | 11173–11188 | 449429504–450355200 |
| Ubuntu ARM64 | TSan | 23 / 23 / 23 | 14420–14554 | 46–48 | 11202–11204 | 45613056–46006272 |
| Ubuntu x86-64 (emulated) | Release | 23 / 23 / 23 | 14420–14554 | 486–491 | 10757–10766 | 13897728 |
| Ubuntu x86-64 (emulated) | Debug | 23 / 23 / 23 | 14420–14554 | 79–98 | 11150–11173 | 13930496 |

## Final-source public M1 Release differential runs

The baseline executable connects to public M1 only. Each run executed one million generated API calls and five reopens, with the established all-async workload.

| Platform | Seed | Calls | Reopens | Peak RSS bytes | Seconds |
| --- | ---: | ---: | ---: | ---: | ---: |
| macOS ARM64 | 1103 | 1000000 | 5 | 233472000 | 24.9137 |
| macOS ARM64 | 84589 | 1000000 | 5 | 233062400 | 24.1442 |
| Ubuntu ARM64 | 1103 | 1000000 | 5 | 242991104 | 84.5484 |
| Ubuntu ARM64 | 84589 | 1000000 | 5 | 243044352 | 40.3974 |
| Ubuntu x86-64 (emulated) | 1103 | 1000000 | 5 | 247185408 | 89.683 |
| Ubuntu x86-64 (emulated) | 84589 | 1000000 | 5 | 247074816 | 36.6962 |

## Scope and limits

The new qualification stays in the test tree and engineering log. The changed paths are `tests/CMakeLists.txt`, `tests/crash/crash_recovery_test.cc`, `tests/crash/crash_child.h`, `tests/crash/m2_crash_test.cc`, `tests/crash/m2_crash_worker.cc`, `tests/crash/m2_fixture.h`, `tests/crash/m2_observed_env.h`, `tests/crash/m2_persistence.h`, `tests/crash/m2_persistence_test.cc`, `docs/m2-7-implementation.md` and `docs/progress.md`.

Public Open remains on M1 and public M2 activation remains M2.8 work. Actual SIGKILL runs keep the kernel and its page cache; returned errors and modeled byte or namespace loss are separate evidence. Physical power-loss durability remains unverified. Coherent rollback of CURRENT, CURRENT.guard and their dependencies remains outside the independently detectable failure model. Ordinary SST checking remains narrower than full verification. There is no compaction or bounded L0 disk growth. Independent M2.7 assessment is the next milestone gate. Public activation requires separate M2.8 authorization.

## Handoff verdict

**READY FOR INDEPENDENT ASSESSMENT.** All ten final-source configurations and twelve million-call runs completed. The existing process harness was preserved and the additional model, independent raw oracle and resumed-sealed case close the implementation qualification gates. M0/M1 tags, the existing stash and the local author identity match the starting state. The 11 intended changes remain unstaged on `milestone/m2` at the accepted M2.6 checkpoint.
