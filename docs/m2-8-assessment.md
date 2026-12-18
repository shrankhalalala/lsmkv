# M2.8 independent engineering assessment

**ACCEPTED**

Public M2 meets the accepted storage contract and the M2.8 qualification gate. The reviewed source retains the historical M1 regressions and closes the final-source qualification obligation carried from M2.7. The assessment combines an audit of the ten retained configurations with fresh builds, public workloads and directed fault probes. Publication remains a separate owner action.

The test-header and workflow changes for publication CI have a separate source record. The evidence below belongs to the accepted M2.8 source. [Publication CI remediation](m2-publication-remediation.md)

## Verified baseline and source identity

The initial worktree on `milestone/m2` contained exactly the 24 M2.8 implementation paths listed in the handoff. HEAD was accepted M2.7 at `5ffff23c678f50605d0bf5ee02f121e73eefd79e`, with sole parent `8be1ca60f037719616ea11e15fa6cb91b4484fd4`. The index was empty. The established Git author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. The M0/M1 tags and stash were recorded before the review. [M2.7 closure](m2-7-assessment.md) · [M2.8 implementation](m2-8-implementation.md)

An independent SHA-256 calculation over 112 sorted relative-path file records produced `2e1e7839b640a7541f7a4164557f92ccb486f9eeedac06403e7a3203d5ecf65d`. It matched the working inputs, retained input snapshot, native and Ubuntu execution workspaces, and fresh assessment builds. The inputs comprise the two root CMake files and `include/`, `src/`, `tests/` and `tools/`. The documentation corrections below leave that digest unchanged.

## Public integration and compatibility

| Area | Assessment |
| --- | --- |
| Public activation and output ownership | `DB::Open` calls `RecoveredDB::OpenLive` and moves the candidate into the caller's output only after successful recovery and worker construction. There is no public fallback to M1. Historical tests explicitly construct the legacy path through `DBTestAccess::OpenM1`. Public signatures and layout are preserved. |
| Fresh and existing databases | Retained and fresh tests validate create flags, lock conflict, size options, failed-output preservation and rooted reopen. M1 adoption checks the exact layout and legacy stream before publishing M2 metadata. Suspicious legacy tails fail closed. Adopted WAL bytes are preserved through publication until a settled flush covers them. |
| Writes and reads | Put and Delete use the same WriteBatch path. The live coordinator reserves one sequence per mutation in a contiguous batch interval and advances the visible watermark once per batch after required I/O. Point reads pin the appropriate sources for one sequence and return binary and empty values faithfully. Tombstones mask older values. Tests preserve empty-batch success, historical versions, and output on absence or error. |
| Durability and errors | Async writes leave the durable fence alone. Synced success follows WAL sync, CURRENT publication and guard settlement. A returned failure can leave a complete uncertain record, with the previous read view retained and further writes latched until recovery. Source inspection and the public fault tests agree on status propagation. |
| Options and shutdown | An explicit checksum request is accepted because accessed table blocks already receive CRC checks. Snapshots remain unsupported and fill-cache hints remain advisory. The worker and its handles stay owned until DB destruction, which requires quiescent callers and joins the worker before releasing LOCK. A custom Env remains borrowed. |
| Consumers and historical M1 | Existing M1 integration, differential, cross-process lock and crash cases retain their old assertions. The public M2 integration, crash and differential cases call the public interface and use internal access to inspect history or settled inventory. The README example retains its public calls, and implementation evidence includes a production-only build of it. The standalone SST utility is unchanged. |

The accepted format codecs, metadata publisher, loaded-block verifier, WAL recovery and worker implementation match the M2.7 parent. Changes to the M2 coordinator header are comments. The public dispatch and tests add no new on-disk bytes, worker roles or public operations. [Public dispatch](../src/db/db_impl.cc#L199) · [Recovery and worker](../src/db/m2_db.cc) · [Accepted integration audit](m2-storage-spec.md#integration-audit) · [File formats](file_formats.md)

I rebuilt the tagged M1 engine and the pre-activation M2.7 library from separate Git archives. The newly linked public-only pre-activation probe had no `m2::RecoveredDB` symbols. Its M2.8 counterpart resolved `RecoveredDB::OpenLive`. The rebuilt M1 executable created the expected fixture with SHA-256 `c9de925ac02ccc12b2988cceec37259abd8241c44a49f913d08124fdcc1ed4ac`. Public checksum-enabled reads verified its current history through adoption and another Open. Both byte comparisons preserved all 71,808 original WAL bytes. The rebuilt M1 reader then returned `NotSupported: MANIFEST-based database`.

## Architecture gates and M2.7 obligation

| Gate | Assessment evidence |
| --- | --- |
| M2.1–M2.3 | Block and SST bounds, malformed records, restart geometry, rollover and standalone verification remain covered. Fresh tool tests on macOS and both Ubuntu configurations passed. The fresh public workloads independently produced and verified SSTables. |
| M2.4 | Root freshness, exact committed E, guard settlement and exhaustion tests remain in the matrix. Public Open enters the same publisher. Retirement still follows installation of a settled authority, preserving required files on ambiguous publication. |
| M2.5 | Strict legacy admission, exact active W/D and sealed T checks, same-handle native suffix repair, reference validation and cross-source visibility remain covered. Public adoption preserved the published fixture byte-for-byte. Public normal and paranoid reads were checked against a damaged SST payload. |
| M2.6 | Prepared batch publication, reader pins, one frozen generation, writer wakeup, cleanup and shutdown remain exercised. Fresh sanitizer selections reran the pin, wakeup and join cases. The added worker-start fault probe reached the public failure path after root publication and proved that retry can reopen and write. |
| M2.7 | The full crash and persistence suites ran on the M2.8 digest across the ten configurations. Both remediation regressions passed in those logs and in every fresh assessment CTest selection. The no-resurrection case still checks both durable WAL bindings and normal/paranoid recovery. The shared-fixture case still exercises preservation on unconfirmed reap. |
| M2.8 | All ten required builds, mixed-sync public/private and historical M1 Release trials, five reopens per trial, active/persisted placement, standalone verification, and pre-activation link inspection are supported. Public strict recovery was also exercised following actual SIGKILL and an injected worker-start error. |

The original M2.7 digest `28cd9762e9d447d882f89ca47a55cb5b4c53e6a61fc56267755fce19a9cba08d` retains its 4,480 passes and 12 million generated calls. The corrected M2.7 digest `d01f84d0c9929add34d1a218cc1845fdb16fc727e90b379e9fd2dbceab3450e6` retains its 560 targeted passes. The M2.8 evidence satisfies the outstanding final-source publication qualification requirement. The local M2.7 exception does not carry forward. [Phase requirements](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [Architecture findings](m2-architecture-review.md#finding-resolution-matrix) · [M2.7 exception](m2-7-assessment.md#owner-approved-exception-and-publication-obligations)

## Audited qualification evidence

The audit parsed raw CTest and per-test records, compiler and configure logs, workload output, standalone SST summaries and source manifests. It identified the same 457 passing case names in each configuration, including 17 historical M1 crash cases, 191 M2 process/controller cases and nine M2 model cases. Build settings confirm sanitizer instrumentation for the relevant presets. Raw records show zero failures, skips, compiler warnings or sanitizer findings.

| Platform | Presets | Passes per preset | CTest seconds in preset order |
| --- | --- | ---: | --- |
| macOS ARM64 | Release, Debug, ASan+UBSan, TSan | 457 | 65.60, 161.69, 380.14, 767.20 |
| Ubuntu ARM64 | Release, Debug, ASan+UBSan, TSan | 457 | 43.20, 104.86, 314.73, 445.98 |
| Emulated Ubuntu x86-64 | Release, Debug | 457 | 92.08, 278.17 |
| Total | 10 configurations | **4,570** | |

The audit reconciled **18 distinct million-call Release trials**, with seeds 1103 and 84589 on each platform and each of the public M2, private M2 and historical M1 paths. Every M2 trial recorded five reopens, 26 rotations, 26 completed flushes and 26 tables. The separate SST logs contain 156 public and 156 private `sst_dump` reports, with their file sizes matching the workload totals. None of these audited executions are included in the fresh assessment totals.

The native runner's array expansion failed while preparing the first private workload. Bash aborted before launching that command. The original log contains the completed native Release, Debug and ASan+UBSan results and both public million-call runs. The resume used the same source manifest and existing Release build for the two private and two historical M1 trials, then completed native TSan. All six native trial results occur once across the two logs. [Implementation matrix and workload figures](m2-8-implementation.md#final-source-qualification-matrix)

## Fresh independent validation

Fresh native Debug ran the entire opt-in suite. Native sanitizer selections ran the four public integration cases, public SIGKILL/reopen, the two M2.7 corrections and three controlled lifecycle tests. Both Ubuntu Debug selections added the two public 10,000-call seeds and eight standalone SST tool cases. All builds used the reviewed digest and isolated workspaces. Diagnostic scans of configuration, build and test logs found no failures, skips, compiler warnings or sanitizer findings.

| Platform and selection | Passed | CTest seconds |
| --- | ---: | ---: |
| macOS ARM64 Debug, full | 457 | 134.14 |
| macOS ARM64 ASan+UBSan, focused | 10 | 3.68 |
| macOS ARM64 TSan, focused | 10 | 4.50 |
| Ubuntu ARM64 Debug, focused | 20 | 22.11 |
| Emulated Ubuntu x86-64 Debug, focused | 20 | 44.75 |
| Total | **517** | |

Fresh native Release reproduced both public million-call seeds. Each trial completed five reopens, 26 rotations, 26 completed flushes and 26 independently scanned SSTables. Source-verification assertions covered all emitted table sizes. These are two new million-call results and 52 new scans.

| Seed | Peak RSS bytes | SST / WAL bytes | Mean read µs | Mean sync / async write ms | Six Open calls ms | Wall seconds |
| --- | ---: | --- | ---: | --- | ---: | ---: |
| 1103 | 19,447,808 | 32,202,435 / 131,807 | 66.54 | 20.033 / 0.016 | 351.383 | 136.144 |
| 84589 | 21,004,288 | 32,206,623 / 88,523 | 58.22 | 15.223 / 0.013 | 212.852 | 117.821 |

In the public worker-start probe, a controlled `pthread_create` EAGAIN caused `DB::Open` to return IOError after the initial manifest and both root records existed. The previous output handle remained readable, the failed candidate released its lock, and a subsequent strict public Open accepted a synced write and recovered it after another reopen. In the lazy-validation probe, a single altered SST data byte was accepted by ordinary Open's metadata validation. Both checksum settings returned Corruption on the affected public Get without changing its output. Paranoid public Open detected the damage and withheld the handle.

### Commands and evidence locations

The implementation data are retained under `build/m28-evidence.ZcaUvS/`. The audit and fresh runs are under `build/m28-assessment.zX9jN1/`. The latter contains source manifests, native build/CTest logs, copied Ubuntu raw logs, the independent audit, probe sources and outputs. From the repository root, set `repo="$PWD"` and `A="$repo/build/m28-assessment.zX9jN1"`. The native builds ran from `"$A/source"` with `/private/tmp/lsmkv-m0-deps/bin` on PATH. These are the reproducible commands.

```sh
python3 "$A/audit.py" "$repo" "$A"
export LSMKV_M2_LEGACY_FIXTURE="$repo/build/m27-evidence/legacy-db"
cd "$A/source"
for p in debug asan-ubsan tsan; do
  cmake --preset "$p" -DLSMKV_ENABLE_CRASH_TESTS=ON \
    "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$repo/build/debug/_deps/googletest-src"
  cmake --build --preset "$p"
done
ctest --preset debug -j1
focus='^(DBPublicM2Test[.]|M2PublicProcessTest[.]|CrashChildTest[.]|M2PersistenceTest[.]RetiredWalCannotResurrectDeletedKey$|M2LifecycleTest[.](BlockedWritersWakeOnUncertainWorkerFailure|CloseJoinsBeforeReleasingLockAndResumesSealedWal|CapturedViewSurvivesRotationAndInstallation)$)'
ctest --preset asan-ubsan -j1 -R "$focus"
ctest --preset tsan -j1 -R "$focus"
cmake --preset release -DLSMKV_ENABLE_CRASH_TESTS=ON \
  "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$repo/build/debug/_deps/googletest-src" \
  "-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$repo/build/release/_deps/googlebenchmark-src"
cmake --build --preset release --target lsmkv_m2_differential sst_dump
for seed in 1103 84589; do
  build/release/tests/lsmkv_m2_differential --public "$seed" 1000000 "$A/native-public-$seed"
  for table in "$A/native-public-$seed"/*.sst; do build/release/sst_dump --verify "$table"; done
done
cd "$repo"
bash "$A/public-check.sh" "$repo" "$A"
docker exec lsmkv-m16-arm64 bash /source/build/m28-assessment.zX9jN1/linux-check.sh \
  /source /source/build/m28-assessment.zX9jN1 /tmp/lsmkv-m28-final.Xlkxdf
docker exec lsmkv-m16-amd64 bash /source/build/m28-assessment.zX9jN1/linux-check.sh \
  /source /source/build/m28-assessment.zX9jN1 /tmp/lsmkv-m28-final.sMOM4n
for probe in lazy-public stall-probe; do
  xcrun clang++ -std=c++17 -O2 -pthread -I"$A/source/include" -I"$A/source/src" \
    "$A/$probe.cc" "$A/source/build/release/liblsmkv.a" -o "$A/$probe"
  scratch=$(mktemp -d "$A/$probe.XXXXXX")
  "$A/$probe" "$scratch/db"
done
```

The million-call drivers require fresh DB paths on repetition. The copied Linux scripts use new temporary workspaces. Fresh sanitizer qualification targeted macOS. The Linux sanitizer suites and the remaining full matrices and long trials were audited from their retained M2.8 executions.

## Performance and resource assessment

The six retained public Release trials peaked at 19,087,360–29,380,608 bytes RSS, with 31,545,002–32,206,623 SST bytes, 88,523–1,055,986 WAL bytes and 26 installed tables per trial. Mean reads were 69.00–119.16 µs. Mean synced writes were 13.178–45.231 ms and mean async writes 0.014–0.040 ms. Wall time ranged from 140.503 to 239.063 seconds. The six Open calls, including creation, took 280.265–544.070 ms per trial. A separate native warm-reopen sample in the implementation evidence measured 19.895–34.938 ms per call. The test workloads were well below the approximate 1.5 GiB process RSS budget.

The independent stall experiment ran 240 async writes of 8 KiB values at a 64 KiB write threshold against the same coordinator using private hooks. Twenty-nine writes encountered admission waits. The window from first wait notification to prepared batch had a 43.809 ms median and a 19.684–60.780 ms range. It includes scheduling and preparation. The median end-to-end async latency was 43.900 ms for the waited writes and 0.025 ms for the other 211. At observation, 28 SSTables covered sequence 224. A strict public Open took 24.860 ms and verified sampled values. The probe peaked at 2,588,672 bytes RSS.

The stall probe shows why the mean async latency of the representative workload can hide queueing at rotation and flush boundaries. The large sync/async gap also reflects guarded file and directory barriers for the 80 synced operations in each M2 trial. Historical M1 shares the generator but uses all-async writes, one WAL and a resident version history. M2 adds SST lookups without a production cache. Private and public M2 share the engine, but hook overhead and concurrent test activity differ. Those measurements support bounds for these workloads and explain the trade-offs. They provide no controlled throughput or production latency comparison. [Benchmark notes](benchmarks.md#m28-public-lifecycle-qualification)

## Findings and remediation

| Severity and location | Affected requirement and evidence | Correction and validation | Disposition |
| --- | --- | --- | --- |
| Low · [README public options](../README.md#verification-and-limits) | The handoff summarized enabled knobs but left their accepted bounds and the stronger custom Env lifetime/concurrency contract to the specification and header notes. This matters to consumers upgrading from M1. | Added the actual size bounds, custom Env anchoring and lifetime, caller quiescence and sync acknowledgement guidance. Cross-checked the accepted contract, input checks and public option tests. | Resolved in documentation. No compiled-input change. |
| Low · [Differential timing and wait counters](../tests/fuzz/m2_differential_test.cc#L175) | The workload reports whole-call write means and the private path counts waits. Counts alone leave the accepted stall-latency observation unmeasured. | Added the independent same-engine admission timing experiment above with separate admitted/waited samples and a public recovery check. | Resolved in assessment evidence. No production instrumentation or new digest. |
| Qualification follow-up · [Worker creation](../src/db/m2_db.cc#L429) | The adopted public path must preserve the caller's output and release resources if worker creation fails after root settlement. Normal success and shutdown tests do not force thread creation failure. | Forced EAGAIN at the native thread boundary, checked both root files and the retained prior handle, then verified strict public retry, write and reopen. | Verified. No source correction required. |

No unresolved correctness finding or unapproved contract or format change was identified. No production or test source changed during assessment, so the ten-configuration results and workload evidence remain applicable to the reviewed digest.

## Remaining limitations and publication blockers

- Physical power-loss durability remains unverified. Process termination and the durable-image oracle exercise their respective recovery models.
- Native x86-64 execution remains unavailable. The required x86-64 runs used emulation.
- Coherent rollback of CURRENT, CURRENT.guard and their dependencies remains outside the independently detectable model.
- Ordinary SSTable validation may be lazy. Affected block reads verify their CRC, and paranoid Open or a validated data-file cleanup path verifies referenced table data.
- L0 growth and worst-case point-read amplification remain unbounded without compaction. The model uses single-output durable installation cases and separately exercises two-output installation in process and returned-error tests.

There is no remaining M2.8 engineering qualification blocker. Publication requires a separate owner authorization. A change to compiled inputs for publication must be qualified on that publication source.

## Changed-file inventory

The owner authorized a local checkpoint of the 24 implementation paths and this assessment directly in chat. The assessment changes only README, the progress entry and this report.

| Area | Paths |
| --- | --- |
| Public wrapper and options | `include/lsmkv/db.h`, `include/lsmkv/options.h`, `src/db/db_impl.cc`, `src/db/db_impl.h`, `src/db/m2_db.h` |
| Test registration and historical regressions | `tests/CMakeLists.txt`, `tests/unit/lock_probe.cc`, `tests/integration/db_test.cc`, `tests/fuzz/db_differential_test.cc`, `tests/crash/crash_recovery_test.cc`, `tests/crash/crash_worker.cc` |
| Public and private M2 test paths | `tests/integration/m2_db_test.cc`, `tests/fuzz/m2_differential_test.cc`, `tests/crash/m2_crash_test.cc`, `tests/crash/m2_crash_worker.cc`, `tests/crash/m2_fixture.h`, `tests/crash/m2_persistence_test.cc` |
| Documentation | `README.md`, `docs/architecture.md`, `docs/benchmarks.md`, `docs/design.md`, `docs/file_formats.md`, `docs/m2-8-implementation.md`, `docs/m2-8-assessment.md`, `docs/progress.md` |
