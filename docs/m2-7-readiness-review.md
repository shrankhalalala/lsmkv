# M2.7 milestone readiness review

**READY FOR MILESTONE CLOSURE**

Both P2 findings are resolved. The corrected source passed 560 targeted test executions across six configurations. The original review classified the pre-remediation source as **ADDITIONAL VALIDATION REQUIRED**. Its findings and evidence are retained below.

## Baseline verification

The branch is `milestone/m2` at `8be1ca60f037719616ea11e15fa6cb91b4484fd4`. The index was clean at review start. History from the M1 tag through HEAD contains the M2.0 architecture checkpoint and M2.1–M2.6 commits in order. The progress record marks M2.6 accepted at the current checkpoint and M2.7 awaiting assessment. The M1 tag resolves to `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. [Progress](progress.md) · [Accepted phase gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance)

The pre-remediation digest over 112 files from `CMakeLists.txt`, `CMakePresets.json`, `include/`, `src/`, `tests/` and `tools/` was `28cd9762e9d447d882f89ca47a55cb5b4c53e6a61fc56267755fce19a9cba08d`. I independently recalculated it as SHA-256 of sorted, relative-path SHA-256 records. It matched all six retained source copies from the implementation and subsequent assessment runs. The digest identifies repository build inputs. The dependency checkouts, toolchains, legacy fixture and auxiliary probes have separate provenance.

## Changed-file inventory

The 11 paths present before the review match the implementation report.

| Path | State and purpose |
| --- | --- |
| `docs/progress.md` | Modified. Records the M2.7 handoff and reported results. |
| `docs/m2-7-implementation.md` | Untracked. Describes the harness, architecture coverage and qualification runs. |
| `tests/CMakeLists.txt` | Modified. Adds the opt-in private worker and two labeled suites. |
| `tests/crash/crash_recovery_test.cc` | Modified. Uses the shared child controller for the existing M1 cases. |
| `tests/crash/crash_child.h` | Untracked. Owns the subprocess, controller socket and temporary directory. |
| `tests/crash/m2_crash_test.cc` | Untracked. Drives deterministic process cuts and checks recovery. |
| `tests/crash/m2_crash_worker.cc` | Untracked. Runs private M2 with filesystem and lifecycle checkpoints. |
| `tests/crash/m2_fixture.h` | Untracked. Defines histories and reference-model checks. |
| `tests/crash/m2_observed_env.h` | Untracked. Wraps Env operations with before- and after-effect observations. |
| `tests/crash/m2_persistence.h` | Untracked. Models file bytes, extents and namespace durability. |
| `tests/crash/m2_persistence_test.cc` | Untracked. Runs modeled recovery and damage cases. |

## Original engineering review findings

1. **Required modeled coverage is missing for retirement with a tombstone.** Architecture row 22 calls for failing unlink and cleanup directory sync in both durable outcomes and reopening with a deleted value. The persistence cases for those operations write only `Batch(1)`, which consists of two puts, then verify sequence 2. The regular flush process cases use the same batch. The retained assessment probe independently reproduced both before- and after-unlink SIGKILL cases with a historical value and a current tombstone. Those process checks cover kernel-visible state. The matrix still needs the combined durable-image check that selects both surviving and lost WAL bindings and verifies the tombstone, its historical value and the companion mutation. [Architecture matrix](m2-architecture-review.md#crash-consistency-matrix) · [Modeled retirement cases](../tests/crash/m2_persistence_test.cc#L234) · [Fixture history](../tests/crash/m2_fixture.h#L20)
2. **An unreaped child can leave the real fixture unprotected.** `Child::Start` accepts a database outside its own temporary directory. On reap failure the destructor preserves its own directory. The fresh verifier and the repair/refresh children use another child's database, so the owning controller can still remove that database while the failed child may have it open. This follows from the ownership paths and was not fault-injected during review. Couple cleanup of the actual fixture to every child that uses it, and exercise the reap-error path without leaving an uncontrolled process. [Child cleanup](../tests/crash/crash_child.h#L31) · [Fresh verifier](../tests/crash/m2_crash_test.cc#L137) · [Shared recovery fixture](../tests/crash/m2_crash_test.cc#L275)
3. **The report overstates the durability model's multi-output coverage.** The wide SIGKILL cases exercise two SST outputs, and the accepted M2.6 later-output I/O failure test covers all-or-nothing installation. The reboot-image test expects at most one SST. Row 21 should identify the evidence from each fixture. Add a focused modeled multi-output image if the closure claim includes independently surviving output names or bytes across a collective install. [Wide process cuts](../tests/crash/m2_crash_test.cc#L129) · [Modeled flush outcomes](../tests/crash/m2_persistence_test.cc#L234) · [M2.6 assessment](m2-6-assessment.md)

The CMake integration keeps both private targets inside `BUILD_TESTING` and the existing crash opt-in. The target graph generated locally with the flag on includes the two M1 and two M2 crash targets. It omits all four with the flag off. The private targets declare C++17, depend on the worker executable where appropriate, and link the repository warning and sanitizer options privately. The separate CTest filters produce 189 process and eight model registrations per enabled configuration. [Test registration](../tests/CMakeLists.txt#L59)

The worker keeps the observer and control state alive through database destruction. The controller owns the spawned PID and socket, checks the exit status, and uses bounded receive and reap deadlines. Unique fixture paths and copies of the published legacy database isolate normal runs. The persistence journal protects its bookkeeping under a mutex. Its path-to-inode tracking is specialized to the exercised engine operations, with snapshots taken inside the observer or after the workload quiesces. The hard-coded operation occurrences are coupled to the engine's barrier order, so checkpoint failures need to retain their operation, filename, occurrence and side. The qualification matrix used serial CTest. The retained wide resource probe measures one worker and one verifier on native Release. It leaves peak RSS for concurrent wide sanitizer cases unmeasured. [Worker ownership](../tests/crash/m2_crash_worker.cc#L192) · [Persistence journal](../tests/crash/m2_persistence.h#L60) · [Implementation measurements](m2-7-implementation.md#native-resource-and-published-m1-observations)

## Evidence reconciliation

### Implementation runs

I checked the three final summaries in `build/m27-evidence/` against the native scratch workspace and the two Docker workspaces they identify. For each configuration I checked the raw configure, build, CTest and per-test logs, counted the 448 distinct passing cases and scanned for warning, sanitizer, skip and not-run markers. The checks found zero such markers. The retained source copies match the working tree. The timings below match the implementation report. [Implementation matrix](m2-7-implementation.md#final-platform-matrix)

| Platform | Presets | Passing executions | CTest seconds in preset order |
| --- | --- | ---: | --- |
| macOS ARM64 | Release, Debug, ASan+UBSan, TSan | 1,792 | 95.58, 184.80, 383.41, 609.32 |
| Ubuntu ARM64 | Release, Debug, ASan+UBSan, TSan | 1,792 | 57.18, 146.19, 343.66, 415.06 |
| Ubuntu x86-64, emulated | Release, Debug | 896 | 154.68, 353.06 |
| **Total** | **10 configurations** | **4,480** | |

Each configuration records 234 ordinary tests, 17 M1 process cases, 189 M2 process cases and eight M2 persistence-model cases. This reconciles to 2,340, 170, 1,890 and 80 passing executions respectively. The 1,910 private SIGKILL figure is derived from the passing process cases and their signal assertions. One repeat-recovery case performs three kills, making 191 per configuration. The summaries do not contain an independent signal audit for every invocation. The 210 modeled recovery outcomes per suite are internal assertions and contribute eight CTest cases.

The raw Release workload logs show both fixed seeds, `1103` and `84589`, on all three platforms for each of the two drivers. This reconciles to six public M1 and six private M2 runs of one million generated API calls each, with five reopens per run. The six private logs each record 26 rotations, 26 flushes and 26 authoritative tables. The driver calls full table verification and checks the descriptor before printing success. This supports 156 rotations, 156 flushes and 156 verified tables for the private million-call cohort. The 20 private 10,000-call runs belong to the CTest matrix. The generated tables in `results.md` match the report apart from a trailing blank line. SST contents from the historical workloads were verified by the driver during those runs. I checked the driver and records during this review. [Verification loop](../tests/fuzz/m2_differential_test.cc#L117) · [Workload results](m2-7-implementation.md#final-source-private-m2-differential-runs)

### Independent checks in this review

- I audited the separate summaries in `build/m27-assessment/` and the raw logs and source copies in their three referenced workspaces. They record a second ten-configuration matrix and a second twelve-run million-call cohort at the same digest. The assessment macOS Release `LastTest.log` now contains this review's 10-case CTest selection. Its original full `ctest.log` remains available, and the first run's macOS Release per-test log still contains all 448 passes. I did not rerun either full matrix or either million-call cohort.
- The digest-matched native Release executables passed all 17 M1 crash cases, all eight persistence-model cases, and both dedicated M2 recovery-process cases in targeted reruns. The published M1 fixture's WAL independently hashes to `c9de925ac02ccc12b2988cceec37259abd8241c44a49f913d08124fdcc1ed4ac`. The compatibility check preserved all 71,808 bytes and the retained published M1 binary returned `NotSupported: MANIFEST-based database` after adoption. I reused that published binary.
- The raw WAL/fence probe independently reproduced the three focused cuts, with D/W of 2/41 for the torn append and 6/71,808 for the guard and post-ack cuts. The retained assessment probe reproduced manifest-ID bit damage, repeated rejection of stale CURRENT with byte preservation, successful Open of a coherent old image, normal versus strict recovery from a checksummed WAL gap, and tombstone preservation across actual before/after-unlink kills. I reused the assessment probe executable. [Raw-fence expectations](m2-7-implementation.md#independent-raw-wal-and-root-checks)
- Native and emulated x86-64 Release `nm -C` checks on the public differential binaries found no `m2::RecoveredDB` symbols. The ARM64 runner records the equivalent check. The production archive intentionally contains private M2 objects for internal linkage. The public phase gate follows from the entry point and linked public executable checks. [Public entry point](../src/db/db_impl.cc#L196)

The full historical qualification is log-backed. This review directly exercised the focused items above. I did not perform physical power-loss testing, rerun the retained resource measurement, or run native x86-64 or x86-64 sanitizer jobs. The Docker raw logs were accessible through approved read-only commands. The emulated x86-64 container lacked Python, so I used its shell tools to audit the raw logs and digest.

## Documentation and scope verification

The specification, accepted M2 storage and architecture documents, format documentation, engine source, public headers, production build files, tools and CI definitions have no changes from HEAD. `DB::Open` still forwards to `DBImpl::OpenDB`, and the new M2 worker calls the private `RecoveredDB::OpenLive` path. Existing M1 test assertions and registrations are retained. The M1 diff extracts the controller, parameterizes the worker path and shares the bounded reap implementation. The 17 M1 cases pass in both retained matrices and in the targeted Release rerun. [M1 process cases](../tests/crash/crash_recovery_test.cc) · [Public entry point](../src/db/db_impl.cc#L196)

All 26 architecture rows have entries in the implementation report. This accurately describes the breadth of the mapping across inherited regressions, process kills, modeled persistence and explicit damage. The strength of the assertions differs by row, especially rows 21–22 described above. The prior row-1, row-3, row-5 and row-18 supplemental checks reproduced successfully. The coherent-rollback limit, narrower ordinary SST verification, absence of physical power-loss evidence and M2.8 activation boundary agree with the accepted design. [Implementation coverage map](m2-7-implementation.md#coverage-of-the-26-approved-crash-scenarios) · [Accepted crash matrix](m2-architecture-review.md#crash-consistency-matrix)

The platform commands, fixed seeds and digest are specific enough to audit the retained runs. A fresh checkout alone cannot reproduce the documented commands because the runners, probes, fixture, outputs and dependency checkouts live under ignored build directories or local scratch paths. The Linux recipe also presupposes existing named containers and staging. Archive the evidence and the scripts used to generate it in a durable location, or record their recoverable location and how to reconstruct the dependencies, fixture and container setup. Clarify that the 40 adoption cases use the published fixture when the runner sets `LSMKV_M2_LEGACY_FIXTURE`. Their post-adoption rejection assertion uses the current public M1 entry point. The separate compatibility probe tests rejection by the published executable. [Execution recipe](m2-7-implementation.md#execution-commands) · [Adoption assertion](../tests/crash/m2_crash_test.cc#L333)

### Commands used for the targeted checks

From the repository root, `native` below is the digest-matched macOS scratch directory named by the first line of `build/m27-assessment/native.log`. The two fresh CMake configurations passed with the crash flag off and on. Ninja target inspection confirmed the expected gate.

```sh
git status --porcelain=v1 -uall
git rev-parse HEAD
git diff --cached --stat
git diff --check
git diff --exit-code HEAD -- src include CMakeLists.txt CMakePresets.json \
  PROJECT_A_LSM_KV_SPEC.md docs/m2-storage-spec.md docs/m2-architecture-review.md docs/file_formats.md
native=$(sed -n '1s/^M2.7 workspace //p' build/m27-assessment/native.log)
"$native/build/release/tests/lsmkv_crash_tests"
LSMKV_M2_LEGACY_FIXTURE="$PWD/build/m27-evidence/legacy-db" \
  ctest --test-dir "$native/build/release" -j1 --output-on-failure \
  -R '^(M2PersistenceTest\.|M2RecoveryProcessTest\.)'
python3 build/m27-evidence/check-legacy.py "$PWD" "$native/build/release/tests/lsmkv_m2_crash_worker"
python3 build/m27-evidence/fence-oracle.py "$native/build/release/tests/lsmkv_m2_crash_worker"
python3 build/m27-assessment/independent.py "$native/build/release/tests/lsmkv_m2_crash_worker" \
  "$PWD/build/m27-assessment/probe"
nm -C "$native/build/release/tests/lsmkv_differential"
python3 build/m27-evidence/results.py
```

## P2 remediation

| Finding | Disposition and correction |
| --- | --- |
| Missing modeled tombstone coverage during WAL retirement | **Resolved.** Added `RetiredWalCannotResurrectDeletedKey` alongside the existing matrix. Three synced batches establish two historical values, then a delete and a companion put in the same batch. The final batch triggers the flush. The test injects failure before and after WAL unlink and cleanup directory sync. The last durable and live namespace selections cover both surviving and lost WAL bindings at the uncertain cuts. Sixteen normal/paranoid reopens check the complete six-mutation history and the settled SST/active-WAL inventory. The original 13 fault cases and assertions remain in place. |
| A verifier or recovery child could leave the actual fixture unprotected on reap failure | **Resolved.** Every controller holds the fixture for the database it starts, including fresh verifiers and repair/refresh children. Only the last holder can clean up. A failed final reap preserves the shared fixture and reports its path. An `ECHILD` result preserves the fixture before invalidating the PID. `SharedFixtureSurvivesUnconfirmedReap` destroys the first controller while a worker is parked, then checks normal cleanup and fixture retention after simulated loss of the exit status. The test reaps the real child before injecting `ECHILD`. |

### Files changed for remediation

| Path | Change |
| --- | --- |
| `tests/crash/crash_child.h` | Share fixture ownership, bind launches to that fixture, and handle unconfirmed reap. |
| `tests/crash/crash_recovery_test.cc` | Use the fixture-bound launch for the existing M1 process tests. |
| `tests/crash/m2_crash_test.cc` | Share the fixture across M2 workers and verifiers, and add the cleanup regression. |
| `tests/crash/m2_persistence_test.cc` | Add the modeled retirement test for a deleted key. |
| `docs/m2-7-readiness-review.md` | Record disposition, scope, commands and evidence. |
| `docs/progress.md` | Record the remediation and its qualification boundary. |

### Corrected-source validation

The corrected digest is `d01f84d0c9929add34d1a218cc1845fdb16fc727e90b379e9fd2dbceab3450e6` over the same 112 paths. The file manifests differ at the four test paths listed above. The earlier 4,480 CTest executions and 12 million-call workloads belong to the pre-remediation digest. The 34 existing files under `build/m27-evidence/` and `build/m27-assessment/` matched their SHA-256 checksums after remediation. Fresh builds and per-test logs used `build/m27-remediation.zsWlnE/` and new Linux scratch directories.

| Platform | Preset and selection | Result | CTest seconds |
| --- | --- | ---: | ---: |
| macOS ARM64 | Debug, all crash and model labels | 216/216 | 45.13 |
| macOS ARM64 | Release, all crash and model labels | 216/216 | 35.30 |
| macOS ARM64 | ASan+UBSan, focused | 32/32 | 4.69 |
| macOS ARM64 | TSan, focused | 32/32 | 6.49 |
| Ubuntu ARM64 | Debug, focused | 32/32 | 0.79 |
| Ubuntu x86-64, emulated | Debug, focused | 32/32 | 3.55 |

The six configure, compiler and test log sets showed zero warnings, failures, skips or sanitizer findings in the runs listed. The full label selection includes all 17 M1 process tests, 189 existing private M2 process cases, the new controller failure-path test and nine model tests. The focused selection covers all 17 M1 and nine model tests, both dedicated M2 recovery cases, the new controller test and three named private process cuts. Those cuts exercise synced acknowledgement and the before/after WAL unlink boundaries.

Run from a digest-matched source copy. The native copy is `build/m27-remediation.zsWlnE/source`. The Linux copies at `/tmp/lsmkv-m27-remediation.TtuOIp` (ARM64) and `/tmp/lsmkv-m27-remediation.aYDwXW` (emulated x86-64) used `/source` as the repository root for cached dependencies and the legacy fixture. Native runs put `/private/tmp/lsmkv-m0-deps/bin` on `PATH`. All listed runs used serial CTest.

```sh
# repo is the absolute path to the original checkout or /source in Docker.
export LSMKV_M2_LEGACY_FIXTURE="$repo/build/m27-evidence/legacy-db"
args=(-DLSMKV_ENABLE_CRASH_TESTS=ON
      "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$repo/build/debug/_deps/googletest-src")
if [ "$preset" = release ]; then
  args+=("-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$repo/build/release/_deps/googlebenchmark-src")
fi
cmake --preset "$preset" "${args[@]}"
cmake --build --preset "$preset" --target lsmkv_crash_tests lsmkv_m2_crash_tests
ctest --preset "$preset" -j1 -L '^(crash|m2-process|m2-model)$'
ctest --preset "$preset" -j1 -R '^(SingleWal/ProcessCrashTest[.]|CrashChildTest[.]|M2PersistenceTest[.]|M2RecoveryProcessTest[.]|Bootstrap/M2AdoptionProcessTest[.].*/adopt_lock_2[89]$|Boundaries/M2ProcessTest[.].*/(write_ack_34|flush_unlink_12[78])$)'
```

The focused command's adoption-name alternative matched no cases because CTest uses numeric adoption suffixes. The full label selection includes all 40 published-fixture adoption cases. The new share-ownership test itself parks a worker holding the legacy adoption lock.

## Outstanding acceptance requirements after remediation

The two P2 findings have no remaining test requirement. Carry the unchanged-engine qualification forward with its original digest and retain the evidence directories with the acceptance record. Row 21 combines single-output durable-image tests with the two-output SIGKILL and later-output returned-error tests. The review makes no claim of independently modeled mixed persistence across two SST output files. The full ten-configuration matrix, million-call runs and Linux sanitizer tests were carried forward from the earlier digest. The available environment provided emulated x86-64 and modeled power loss. Native x86-64 and physical power-loss testing were unavailable.

## Recommended next action

Review the corrected-source results alongside the retained qualification evidence before recording M2.7 acceptance. The production engine, public M1 entry point, storage formats, staging and Git history remain intact.
