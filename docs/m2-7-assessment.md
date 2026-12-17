# M2.7 assessment and local closure

**ACCEPTED FOR LOCAL MILESTONE CLOSURE · 2026-12-17**

The owner approved closure of M2.7 on `milestone/m2` with a qualification exception. The accepted parent is M2.6 at `8be1ca60f037719616ea11e15fa6cb91b4484fd4`. The readiness review classified the corrected source as **READY FOR MILESTONE CLOSURE** and resolved both P2 findings. The local checkpoint uses the established repository identity, Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. [Readiness review](m2-7-readiness-review.md) · [Accepted phase gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance)

## Qualification evidence

| Repository build inputs | Recorded evidence |
| --- | --- |
| Original M2.7 source, `28cd9762e9d447d882f89ca47a55cb5b4c53e6a61fc56267755fce19a9cba08d` | 4,480 passing CTest executions across ten configurations. Twelve Release runs of one million differential API calls each, split evenly between public M1 and private M2. The private runs record 156 rotations, 156 completed flushes and 156 fully verified SSTables. |
| Corrected M2.7 source, `d01f84d0c9929add34d1a218cc1845fdb16fc727e90b379e9fd2dbceab3450e6` | 560 passing CTest executions across six configurations. Native macOS ARM64 Debug and Release passed 216 cases each. Native ASan+UBSan, native TSan, Ubuntu ARM64 Debug and emulated Ubuntu x86-64 Debug passed 32 each. The selected runs recorded zero failures, skips, compiler warnings or sanitizer findings. |

Both digests cover SHA-256 records for the same 112 relative build-input paths. The manifests differ at four test paths. At closure, the working inputs matched the corrected manifest, the original summaries reconciled with the reported counts, and the corrected logs contained both new regression tests in all six configurations. The local checksum check matched all 34 recorded historical evidence files. No test workload was repeated for closure. [Original commands and results](m2-7-implementation.md#execution-commands) · [Corrected commands and results](m2-7-readiness-review.md#corrected-source-validation)

The original implementation and assessment evidence remains in the local `build/m27-evidence/` and `build/m27-assessment/` directories. The corrected logs and both source manifests remain in `build/m27-remediation.zsWlnE/`. These ignored directories are retained locally. The implementation report and readiness review are included in the checkpoint.

## P2 dispositions

- **Modeled WAL retirement with a tombstone · resolved.** `RetiredWalCannotResurrectDeletedKey` injects failures before and after unlink and the cleanup directory sync. Normal and paranoid recovery check both surviving and lost retired-WAL bindings, including the historical values, the deleted key's absence, and the companion write from the delete batch. The original retirement matrix remains in place. [Persistence regression](../tests/crash/m2_persistence_test.cc#L307)
- **Shared fixture cleanup on unconfirmed reap · resolved.** The controller and the controllers for verifier and recovery subprocesses share ownership of the database fixture they use. The last owner removes it after confirmed cleanup. Unconfirmed reaping preserves the actual fixture, and `ECHILD` invalidates the PID. The regression exercises both cleanup outcomes with a real child and injects status loss only after that child is reaped. [Fixture ownership](../tests/crash/crash_child.h) · [Ownership regression](../tests/crash/m2_crash_test.cc#L203)

## Scope and checkpoint inventory

The checkpoint contains only these 13 paths. The staged whitespace check and the repository's C++ formatting check passed. Production source, the public API, format documentation and the accepted architecture and specification match the M2.6 parent. Public `DB::Open` still follows the M1 path through `DBImpl::OpenDB`. The opt-in process worker exercises private `RecoveredDB::OpenLive`. The M1 process cases remain registered and passed in each of the selected corrected-source runs. [Public Open](../src/db/db_impl.cc#L196) · [Opt-in CMake targets](../tests/CMakeLists.txt#L59)

| Change | Paths |
| --- | --- |
| Modified | `docs/progress.md`, `tests/CMakeLists.txt`, `tests/crash/crash_recovery_test.cc` |
| Added reports | `docs/m2-7-assessment.md`, `docs/m2-7-implementation.md`, `docs/m2-7-readiness-review.md` |
| Added tests and harness | `tests/crash/crash_child.h`, `tests/crash/m2_crash_test.cc`, `tests/crash/m2_crash_worker.cc`, `tests/crash/m2_fixture.h`, `tests/crash/m2_observed_env.h`, `tests/crash/m2_persistence.h`, `tests/crash/m2_persistence_test.cc` |

## Owner-approved exception and publication obligations

- The complete original ten-configuration qualification matrix and million-call differential workloads were not independently repeated on the corrected source. The owner accepts the original evidence on its own digest together with the six corrected-source regression runs for this local checkpoint.
- Full final-source qualification remains mandatory before M2 publication, including the supported build and sanitizer matrix, the fixed-seed differential workload with forced flushes and repeated reopens, and full verification of emitted SSTables under the accepted M2.8 gate. Public activation requires separate authorization. [Publication gate](m2-storage-spec.md#implementation-dependency-graph-and-acceptance)
- Physical power-loss durability remains unverified. Process termination retains the kernel and page cache. The test oracle supplies modeled persistence outcomes under the accepted barrier contract.
- Native x86-64 execution remains unavailable. The available Ubuntu x86-64 results are from emulation.
- Coherent rollback of CURRENT, CURRENT.guard and their dependencies remains outside the independently detectable failure model. [Recovery limits](m2-architecture-review.md#crash-consistency-matrix)
