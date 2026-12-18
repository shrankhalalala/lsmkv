# M2.4 independent assessment

## Baseline and reconstruction

The review started on `milestone/m2` with the 17 stated changes and HEAD at accepted M2.3 `77a88722e209556f37ccad7f9bc22b49059c372c`. Its ancestors include accepted M2.2 `c0e282670f0c12ce30f0aa2727e2a67b8ec8d2ef`, M2.1 `854ff4e0465784c50df7e06f646de33be08cbb00`, M2.0 `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d`, and published M1 `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. The local Git identity is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. Both milestone tag object IDs and the stash were checked. The earlier report contains 2,020 implementation test executions. The assessment matrix below is a separate execution of the reviewed source. [Accepted gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [Implementation handoff](m2-4-implementation.md)

The MANIFEST starts with one complete snapshot and then contains zero or more atomic edits. The immutable Version holds an ordered L0 inventory, flushed sequence F, active WAL A, optional sealed WAL B and its sequence T, and next-file floor N. The committed prefix of the selected MANIFEST is exactly [0,E), with E named by CURRENT. The checksummed guard provides independent freshness evidence. D and W name the durable sequence and byte endpoint of A. For W=0, D equals the Version seed, T when sealed and F otherwise. For W>0, D exceeds that seed and subsequent integrated recovery must validate the exact WAL batch and sequence ending at W. A tuple supplies bounds and identity. The WAL synchronization and acknowledged-write guarantees have separate prerequisites.

| Tag | Manifest record and fields | Semantics and rejection |
| ---: | --- | --- |
| 01 | SnapshotBegin. Magic LSMKVMAN, Fixed32 version, F/A/B/T/N/table count. | Opens the sole initial snapshot. Validate header roles, legal IDs, sequence bounds and an inventory count consistent with F. A checksummed recognized future initial version yields NotSupported. |
| 02 | SnapshotTable. File ID, size, generation first/last, entries, min/max sequence, smallest/largest internal key. | Adds one descriptor to the pending snapshot. Validate encoded keys, bounds and count. The snapshot validates ordered generations, increasing output IDs within generations, disjoint internal-key ranges, and unique live IDs across file types. |
| 03 | SnapshotEnd. Table count. | Completes a snapshot only when all counts agree and generation bands partition 1 through F. The summed entries equal each generation's width. |
| 04 | Rotate. Old active, new active, sealed-through sequence, next-file floor. | Requires no sealed WAL, old=A, new at or above the old floor, a raised floor above new, and F<T. Seals old, activates new, preserves F and installed tables. |
| 05 | FlushBegin. Sealed, active, flushed-through sequence, next-file floor, table count. | Requires exact B/A/T, positive table count bounded by the generation width, and increased N. Starts the pending flush. |
| 06 | FlushTable. Same descriptor fields as SnapshotTable. | Adds one pending output. Each ID belongs to the new allocation interval and the entire transaction describes one band [F+1,T]. |
| 07 | FlushCommit. Sealed, flushed-through sequence, table count. | Commits the complete matching generation, sets F=T, clears B/T, retains A and installs N. Prior Versions are untouched. |

Fields are unsigned Fixed64 little-endian except the tag, snapshot magic/version, and descriptor keys. Each key has a canonical Varint32 length and validated M1 encoded key bytes. The grammar has no optional record fields. Absence of a sealed WAL uses B=T=0. M1 physical fragmentation uses 32 KiB blocks, seven-byte headers, and masked CRC32C over fragment type and payload. A 256 KiB logical manifest cap applies before fragment assembly. Unknown tags, extra bytes, malformed fields, incorrect checksums, invalid committed extents and grammar violations are rejected. [Accepted file formats](file_formats.md#manifest-v1)

CURRENT and its guard are each 68 bytes. Their distinct eight-byte magics are followed by Fixed32 version and reserved zero, then Fixed64 P/M/E/A/D/W at offsets 16/24/32/40/48/56. Offset 64 holds masked CRC32C of bytes 0–63. Publication and file IDs have separate exhaustion bounds. E is positive, E and W fit the supported file-offset range, and D fits 56 bits. Identical settled tuples select the candidate. A one-ahead root must describe a valid fence, Rotate, Flush, or snapshot refresh. For same-manifest advancement, replay also validates the guard's committed boundary and fence. Missing CURRENT with either guard name, equal-publication disagreement, a stale root, a gap, or an illegal successor fail closed. The sole missing-final-guard case is exact publication-one bootstrap metadata and layout, pending later validation of WAL1. [Root envelopes](file_formats.md#current-and-currentguard-v1) · [Freshness rules](m2-storage-spec.md#root-publication-and-freshness)

## Findings and resolutions

| ID and severity | Location and violated invariant | Before-fix reproduction and consequence | Resolution and regression |
| --- | --- | --- | --- |
| M2.4R-01 · HIGH | [Publisher exception boundaries](../src/metadata/publisher.cc#L43). Any failure after a persistence attempt must latch before the same Publisher can mutate again. | A throwing Env escaped the original status-returning API. In particular, a throw after the CURRENT rename could leave a newer root, the prior guard, and a Publisher whose terminal status remained OK. Continued publication could reuse the in-flight publication ID. | Convert escaping I/O exceptions to Status while preserving the diagnostic when available. Latch exceptions after persistence starts and preserve the previous pin. A preflight exception stays retryable. [Exception regression](../tests/unit/metadata_test.cc#L928). **Resolved.** |
| M2.4R-02 · MEDIUM | [Staging cleanup and refresh capacity](../src/metadata/publisher.cc#L407). Required reopen capacity must be checked before mutating an existing rooted database. | A settled rooted directory with `CURRENT.tmp` and either exhausted P or an observed file ID at 2⁶⁴−2 allowed cleanup to delete staging evidence, even though refresh could not be published. | Require rooted cleanup on a reopened Publisher and apply the same publication and observed-file capacity preflight as pending settlement. Return ResourceExhausted with the directory and file bytes preserved. [Exhaustion regression](../tests/unit/metadata_test.cc#L902). **Resolved.** |
| M2.4R-03 · LOW | [Manifest replay](../src/metadata/version.cc#L265). The initial record alone declares the stream version. | A valid v1 snapshot followed by a correctly checksummed SnapshotBegin marked v2 returned NotSupported. Inside a declared v1 stream that framing is a forbidden interleaved snapshot and must be Corruption. | Classify a later version declaration as invalid interleaving while preserving NotSupported at record zero. [Version-position regression](../tests/unit/metadata_test.cc#L1039). **Resolved.** |

Focused tests reproduced all three findings against the incoming production sources before the corrections. The review added 46 Flush boundary cases and full refresh and pending-settlement trace assertions. The flush test probes the published pin both before and after each individual Env operation, including the underlying final guard directory sync before it returns to the Publisher. This verifies the success boundary directly. [Flush fault regression](../tests/unit/metadata_test.cc#L963)

## Acceptance criteria

| Gate | Evidence | Result |
| --- | --- | --- |
| Canonical typed names and allocation | Independent name/range checks cover all five numbered basename classes, width transitions, invalid digits and suffixes, checked exhaustion and reservation above both numbered stages and orphans. The refresh persists the raised floor. Publication and file-ID exhaustion preserve staging bytes. | Pass |
| Immutable prepared and historical Versions | Snapshot and edit candidate ownership is isolated through const shared pins. Rejected preparations preserve their output. Old pins survive successful Flush and uncertain publication. The recording test observes the same pin through the last Env barrier. | Pass |
| Seven logical records and shared framing | Independent fixed-width and varint golden fixtures compare encoding and decoding of all seven tags. The fixtures exercise truncation, trailing bytes, unknown tags, noncanonical key lengths, descriptor ranges, a fragmented maximum key and a record above the role cap. | Pass |
| Partial transactions and semantic replay | Exact sequence bands, file ordering, WAL roles and allocated intervals are validated. Tests reject duplicate/conflicting references, mismatching commit fields, illegal interleaving and incomplete required edits. The independent reference-state probe checks repeated edits and refreshes against separately accumulated file membership. | Pass |
| Committed extent and repeatability | All cuts preceding a representative committed Flush fail, including a prior legal boundary. Cuts ending E inside records or transaction bodies fail. A prefix probe exposes a larger physical size and asserts that each ReadAt stays within E. Fully framed edits, fragments and damage past E cannot influence the Version. | Pass |
| Root and guard bytes and freshness | Both published 68-byte golden records match independently computed CRCs and fields. All 1,088 single-bit changes are rejected. Cases cover reserved fields, size, future version, epoch/file wrap, lower valid root, same-P mismatch, impossible successor, missing root, and guard evidence. | Pass |
| Durable endpoint | Accepts the legal empty and populated metadata fences, checks active identity and sequence bounds, and enforces same-file monotonic advancement or rotation's reset to W=0 at T. Validation of actual WAL bytes and batch ends is deferred. | Pass |
| Publication and uncertainty | Actual Env traces require prepared data, manifest persistence when applicable, CURRENT file and directory barriers, then the corresponding guard barriers. Fault and exception tests cover latching, retry refusal, retained pins and alternative observed authority. | Pass |
| Filesystem and cleanup | Exclusive staging create, checked extent, file Sync, Close, rename and SyncDir are exercised. The publisher blocks cleanup after uncertain outcomes. Fixed temp cleanup occurs only on eligible recovery paths, with caller validation of dependencies. Real POSIX bootstrap and refresh exercise strong barriers. | Pass |
| Scope and regression | Public headers, DB implementation, WAL recovery path, SSTable reader, and CLI source match their accepted bytes. The private reader clamp leaves ordinary M1 WAL scanning at its existing limit. The full regression matrix and separate million-call workloads passed. | Pass |

## Exact publication traces and synchronization accounting

A rooted Publisher starts with read-only authority selection and a pending refresh requirement. The caller holds LOCK, serializes publication, validates dependencies and the replay plan, and establishes the referenced WAL/SST barriers. This review exercises standalone metadata only. Cleanup of numbered orphans and physical validation of WAL/SST contents remain later work.

Define a replacement for `X` as exclusive create `X.tmp` → append 68 bytes → Size check → file Sync → checked Close → same-directory rename over `X` → SyncDir(DB). The guard replacement starts only after CURRENT's directory sync returns success.

| Path | Actual trace after read-only preparation | File Sync | DB or parent SyncDir |
| --- | --- | ---: | ---: |
| Bootstrap with a new numbered manifest | SyncDir(parent) → exclusive manifest temp create → Size=0 → append SnapshotBegin and SnapshotEnd as separate physical header/payload writes → exact Size → manifest Sync → checked Close → rename into vacant final → SyncDir(DB) → replace CURRENT → replace guard. | 3 | 4 |
| Bootstrap reusing a surviving final manifest | Read-only exact 84-byte check and replay of the initial snapshot → SyncDir(parent) → SyncDir(DB) → replace CURRENT → replace guard. | 2 | 4 |
| Rooted refresh | Exclusive numbered manifest temp create → Size=0 → append full snapshot records → exact Size → manifest Sync → checked Close → rename into vacant final → SyncDir(DB) → replace CURRENT → replace guard. | 3 | 3 |
| Rotate | Open existing manifest for append → Size=E → append Rotate header/payload → exact Size → manifest Sync → checked Close → replace CURRENT → replace guard. | 3 | 2 |
| Flush with two descriptors | Open existing append handle → Size=E → eight header/payload appends for Begin, two Table records and Commit → exact Size → manifest Sync → checked Close → replace CURRENT → replace guard. Long descriptors use as many physical fragments as needed. | 3 | 2 |
| Advance a WAL fence | Replace CURRENT → replace guard. The caller's WAL synchronization precedes this path. | 2 | 2 |
| Settle a pending guard | Preflight P and N, SyncDir(DB) → SyncDir(parent) → unlink stale guard temp when present → replace guard. The observed root is not renamed. | 1 | 3 |

The final guard directory sync returning success is the publication boundary. Ownership then changes through a move of the prepared pin. A persistence error stops further operations in the attempt and latches the first status. The old pin stays usable in that Publisher. A separate inspection determines whether the old or new tuple is authoritative on disk. M2.6 owns the integrated synchronization path and ack boundary. M2.8 owns qualified end-to-end latency measurements.

## Applicable fault matrix

Each indexed operation in the following table ran twice, with a failure before the effect and after the completed effect. In both cases the published method returned IOError, no later mutation was issued, and owned write handles were released. The Publisher remained latched with its prior view. Generic rules in the next paragraph specify staging presence and the selected relationship for each operation/effect combination.

| Path | Operation indices exercised | Cases | Reopen and preservation |
| --- | --- | ---: | --- |
| WAL fence | 1–6 CURRENT create, append, Sync, Close, rename, SyncDir. 7–12 repeat on guard. | 24 | Manifest survives unchanged. The namespace is evaluated independently at CURRENT and guard renames. Cleanup and another fence on the failed Publisher return the original failure. |
| Rotate manifest prefix | 1 append-open, 2 physical header append, 3 payload append, 4 manifest Sync, 5 Close. | 10 | CURRENT and guard remain settled on the prior E. A partial or complete suffix has no authority. The original manifest prefix and prior WAL roles remain available. |
| Bootstrap before CURRENT | 1 parent SyncDir, 2 manifest temp create, 3–6 SnapshotBegin/End header/payload appends, 7 file Sync, 8 Close, 9 numbered rename, 10 DB SyncDir. | 20 | No CURRENT is published. Reopened metadata is unrooted. After validation a fresh attempt can remove the stale fixed/bootstrap temp or reuse the exact complete numbered final. |
| Resume pending guard | 1 DB SyncDir, 2 parent SyncDir, 3 stale guard temp unlink, 4–9 guard create, append, Sync, Close, rename, SyncDir. | 18 | CURRENT stays at the checked successor. Guard remains old before the rename effect and is settled afterward. A later validated reopen can finish settlement and refresh. |
| Flush, two descriptors | 1 append-open, 2–9 four header/payload pairs, 10 manifest Sync, 11 Close. 12–17 CURRENT operations. 18–23 guard operations. | 46 | The old E remains authoritative until CURRENT replacement. Then the new E describes the complete generation. Exact stage presence, dependency preservation, original pin lifetime and refusal to retry or clean up were asserted at every index/effect pair. |

For each replacement, the operation is considered applied only in the after-effect case or when it precedes the injected failure. Between temp create and rename, that temp can survive as empty or written. After its rename the final name is visible and the temp name is absent. A before-effect root rename leaves the old binding. After-effect CURRENT rename permits the checked pending successor with old guard. After-effect guard rename permits the settled new binding. For the two directory barriers, separate model checks restore the old respective name binding to exercise the other allowed persistence outcome. No failure before CURRENT rename can select an unpublished MANIFEST suffix. The model tests observe namespace effects in MemEnv and do not simulate physical device power loss.

The two nonconforming successful short/zero writes return IOError at the checked extent without publishing a root. The additional throwing-Env regression covers a read-only preflight failure and an after-effect CURRENT rename failure. The preflight stays healthy; the rename failure preserves the previous in-memory Version with a potentially newer durable root and blocks further mutation. Publication/exhaustion refusals preserve staging bytes without arming a persistence latch.

## Traceability to M2.0

The following covers all ten original findings. Standalone status refers to the corresponding metadata invariant. [Original findings](m2-architecture-review.md#finding-resolution-matrix)

| Finding | Standalone evidence | Deferred work |
| --- | --- | --- |
| M2R-01 | Both root mutation matrices and independently checksummed stale or inconsistent roots, with no fallback. | M2.7 integrated interruption and damage tests. |
| M2R-02 | Physical EOF cannot replace E. Valid and invalid tails are ignored, committed cuts or wrong transactions are rejected. | M2.7 combinations of unsynced byte survival. |
| M2R-03 | W/D serialization, active WAL identity, seed and successor constraints. | M2.5 exact WAL fence and replay, M2.6 sync/ack integration, M2.7 qualification. |
| M2R-04 | Scope diff preserves public M1 Open and exposes metadata only through private headers. | M2.8 public activation. |
| M2R-05 | Missing CURRENT with guard evidence fails closed. Exact bootstrap snapshot and namespace restrictions are tested. | M2.5 M1 inspection, adoption and cross-version locking, M2.7 retry qualification. |
| M2R-06 | Prepared Version isolation, old pins, serialization by caller, terminal publication behavior. | M2.6 concurrent writer/flush coordination and M2.7 interruption. |
| M2R-07 | Bounded manifest fragment assembly, exact reads and checked numbering. M2.1–M2.3 acceptance still covers block/restart and reader behavior. | M2.5 validation of referenced WAL and SST dependencies. |
| M2R-08 | File-ID and epoch capacity checks before recovery mutations, immutable prep and measured metadata scaling. | M2.5–M2.8 lifecycle and end-to-end resource tests. |
| M2R-09 | Format carries no activated filter path. | Bloom remains deferred. |
| M2R-10 | The v1 grammar has no compaction or delete-SST edit. | Compaction remains deferred. |

Rows below follow the accepted 26-scenario ordering. [Crash consistency matrix](m2-architecture-review.md#crash-consistency-matrix)

| # | Accepted scenario | M2.4 evidence | Remaining phase |
| ---: | --- | --- | --- |
| 1 | Single-bit CURRENT damage | Verified. Every bit of CURRENT and guard was flipped and rejected. | Repeat salient damage cases through integrated Open in M2.7. |
| 2 | Invalid checksum, size or envelope | Verified by exact sizes, CRC, magic/version, reserved fields and range tests. | M2.7 integrated coverage. |
| 3 | Stale CURRENT with newer surviving guard | Verified with an independently checksummed lower P. | M2.7 integrated coverage. |
| 4 | Equal-P disagreement, invalid successor, epoch gap | Verified with tuple mismatches, an unchanged byte endpoint, regressed fence, skipped P, wrong prior E and two edits after guard E. | M2.7 integrated coverage. |
| 5 | Coherently restored older root and guard | Outside the detectable failure model. A valid matching old pair can describe a genuinely old directory. | Independent external evidence only. |
| 6 | Missing CURRENT | Partial. Both final and staged guard evidence forbid bootstrap, and the exact initial metadata skeleton remains eligible for caller validation. | M2.5 full namespace and recovery checks, M2.7 interruption. |
| 7 | Interrupted CURRENT replacement | Partial. Failed-before/after rename and alternate binding at the directory barrier. | M2.7 process and persistence-oracle tests. |
| 8 | CURRENT temp Sync fails | Verified for standalone metadata. Both fault effects stop before rename and preserve staging evidence. | M2.7 integrated ack proof. |
| 9 | CURRENT directory Sync fails | Partial. Both legal modeled bindings, with no guard write or retry in that call. | M2.7 actual interruption and modeled durability. |
| 10 | Guard write, sync, rename or directory Sync fails | Partial. All guard operations, matching-guard reopen and alternate namespace binding. | M2.7 process and persistence-oracle coverage. |
| 11 | MANIFEST ends before E at clean or incomplete boundary | Verified across every cut of a representative committed prefix. | M2.7 through DB Open. |
| 12 | Complete unpublished MANIFEST records | Verified exact replay and no append to an abandoned suffix. | M2.5 integrated refresh, M2.7 process/persistence tests. |
| 13 | Partial or discontiguous unpublished records | Partial. Malformed and truncated suffixes, and a large claimed suffix with an assertion that it is never read. | M2.7 modeled mixed persistence. |
| 14 | Corruption within E | Verified by CRC, framing, role-cap and checksum-valid invalid transition cases. | M2.7 integrated coverage. |
| 15 | WAL truncated at an earlier valid boundary below W | Metadata fence represented. | M2.5 exact WAL replay, M2.7 damage tests. |
| 16 | Cut inside required WAL batch or wrong D | Metadata range/seed checks verified. | M2.5 exact physical batch boundary and sequence, M2.7 interruption. |
| 17 | Corruption below W or sealed T | Required metadata endpoints preserved. | M2.5 WAL contents validation and M2.7 damage testing. |
| 18 | Valid async batches or bad WAL suffix above W | Deferred. | M2.5 strict/normal active suffix recovery and M2.7 integration. |
| 19 | Failed durable endpoint publication | Partial. Fence-only trace and faults prove metadata latch and no early Version installation. | M2.6 write acknowledgement and M2.7 persistence qualification. |
| 20 | Interrupted WAL rotation | Partial. Checked Rotate metadata, attempted manifest appends and reopened WAL roles. | M2.6 WAL sealing, creation, admission and M2.7 recovery. |
| 21 | Interrupted SST publication | Partial. Complete Flush generation publication and each of its before/after fault windows. | M2.6 real SST output installation and M2.7 interruption across files. |
| 22 | Interrupted WAL retirement or cleanup SyncDir | Deferred. Staging tests preserve dependency files. | M2.6 retirement and M2.7 physical namespace/model tests. |
| 23 | Repeated interrupts during Open or suffix repair | Partial. Repeated pending-guard failure/reopen/refresh. | M2.5 WAL repair and M2.7 integrated interruption. |
| 24 | Interrupted M1 adoption | Partial. Exact initial bootstrap snapshot and metadata retry after every pre-CURRENT operation. | M2.5 WAL1 inspection/adoption and M2.7 cross-version recovery. |
| 25 | Suspicious legacy WAL tail | Deferred. | M2.5 strict inspection and offline repair direction, M2.7 evidence. |
| 26 | File ID or publication exhaustion | Verified at both boundaries. Failed rooted preflight preserves root and staging files. | M2.5 and M2.6 production admission and M2.7 testing. |

## Resource and filesystem evidence

An independent run used the final native Release library and generated snapshots with a 16-byte user key per descriptor, one dense generation and known totals. A separate reference-state driver generated 128 Rotate/Flush pairs per seed and refreshed every 16 pairs. Seeds 13019, 31337 and 78889 each completed 265 publications. Their independently accumulated inventories contained 602, 589 and 575 descriptors and matched reopened state at every checked boundary.

The resource driver ran five fresh processes per size and mode. A SHA-256 read before and after each run kept the byte checks explicit and warmed the filesystem cache. Wall times use `steady_clock` around the operation, after opening the file. Peak child RSS is the maximum across the five processes for the mode on macOS. Decode covers physical framing plus each logical record decoder. Replay adds the semantic state machine, inventory, validation of live IDs and final immutable pin. These modes measure separate runs; their timing difference is not an isolated estimate of semantic overhead.

| Descriptors | Logical records | Manifest bytes | Decode median [min,max] ms | Replay median [min,max] ms | Decode / replay peak RSS bytes |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1,024 | 1,026 | 116,841 | 0.20 [0.20,0.21] | 0.27 [0.26,0.28] | 1,851,392 / 2,293,760 |
| 16,384 | 16,386 | 1,868,246 | 3.02 [2.92,5.97] | 4.83 [4.04,5.19] | 1,851,392 / 7,372,800 |
| 65,536 | 65,538 | 7,472,729 | 13.43 [11.51,14.07] | 21.60 [19.55,27.73] | 1,982,464 / 23,789,568 |

| Descriptors in prior Version | Rotate prepare median [min,max] ms | Flush prepare median [min,max] ms | Peak RSS with old, rotated and flushed pins |
| ---: | ---: | ---: | ---: |
| 1,024 | 0.045 [0.044,0.047] | 0.056 [0.056,0.060] | 2,768,896 |
| 16,384 | 0.717 [0.706,0.797] | 0.926 [0.909,1.023] | 14,647,296 |
| 65,536 | 2.964 [2.859,3.413] | 4.557 [4.116,8.205] | 52,756,480 |

Decode reuses a physical block and one capped logical record. Replay grows its inventory with actual descriptors, collects only the pending generation, and moves the final vector into the immutable pin. It avoids a full inventory copy per record. Direct preparation copies the current inventory once per candidate. The earlier Versions retain their descriptor ownership. Vector growth, decoded-key allocations, and temporary ID validation contribute to peak memory. Counts come from actual records and an untrusted declared table count does not reserve inventory. The final measured 65,536-descriptor replay RSS was 22.7 MiB. These are local resource observations with a warm cache and no publication syncs in the timed operation.

POSIX opens required metadata read-only as regular files without following a final symlink, uses complete-write loops, and supports same-directory atomic replacement. The checker rejects short and zero-success injected writes by comparing the expected physical extent before syncing. The default Env maps file Sync to Linux fdatasync and directory SyncDir to fsync; on macOS it uses the established F_FULLFSYNC paths. The real POSIX test confirms these paths are usable on the assessed environments. The M2.4 POSIX change classifies a rejected symlink as invalid input in read-only Env opens so authoritative metadata can report a nonregular dependency as Corruption. A Release comparison with the M2.3 `sst_dump` verified status 1 and empty stdout on both builds for the same symlink. The diagnostic category changes from IOError to InvalidArgument with an explicit symlink reason. The CLI source, SSTable reader and public M1 writable WAL path match M2.3. New root latching relies on caller serialization and the default filesystem contracts, with no device-level durability qualification.

## Reproduction commands

Native macOS ARM64 used Apple Clang 21, CMake 4.3.3 and Ninja 1.13.2. Ubuntu 24.04.5 used GCC 13.3 for Debug and Release, Clang 18 for ARM64 sanitizers, CMake 3.28.3 and Ninja 1.11.1. The x86-64 Ubuntu image ran under emulation. Windows and native Linux x86-64 sanitizer testing were outside this matrix.

Run the script below as `bash -c '<script>' bash "$PWD" debug release asan-ubsan tsan` on macOS with Ninja on PATH. The corresponding commands were `docker exec lsmkv-m16-arm64 bash -c '<script>' bash /source debug release asan-ubsan tsan` and `docker exec lsmkv-m16-amd64 bash -c '<script>' bash /source debug release`. The source files in each copy were compared against the workspace before and after the run.

```bash
set -euo pipefail
root=$1
shift
workspace=$(mktemp -d "${TMPDIR:-/tmp}/lsmkv-m24-review.XXXXXX")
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
  test "$(grep -cE 'Test +#[0-9]+: MetadataTest.*Passed' "$dir/ctest.log")" -eq 19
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

Focused pre-fix regression and post-fix commands, followed by the native supplemental probes. Probe sources and analyzer output live in local ignored scratch space.

```bash
ctest --preset debug -R 'MetadataTest.(PublicationAndObservedNumberExhaustionDoNotMutate|EnvExceptionsLatchOnlyAfterPersistenceBegins|SnapshotVersionIsOnlyRecognizedAtManifestStart)' -j1
ctest --preset debug -R '^MetadataTest\.' -j1
ctest --test-dir "$native_copy/build/debug" --show-only=json-v1
for mode in resources model; do
  xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
    "build/m24-review/$mode.cc" "$native_copy/build/release/liblsmkv.a" -o "build/m24-review/$mode"
done
build/m24-review/model
for n in 1024 16384 65536; do
  build/m24-review/resources generate "$work/$n.manifest" "$n"
  for mode in decode replay prepare; do
    python3 build/m24-review/measure.py build/m24-review/resources "$work/$n.manifest" "$n" "$mode"
  done
done
for src in src/metadata/*.cc src/wal/log_reader.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
    "$src" -o "build/m24-review/$(basename "$src" .cc).plist"
done
clang-format --dry-run --Werror src/metadata/*.cc src/metadata/*.h \
  src/wal/log_reader.{cc,h} src/wal/log_writer.h src/util/env_posix.cc tests/unit/metadata_test.cc
git diff --check
```

## Independent execution results

All ten configurations passed 205 cases each. The 2,050 executions include 190 metadata tests and 170 opt-in M1 process-crash tests. Each configuration executed 118 before/after publication-fault scenarios, two short/zero-progress cases, and all 1,088 single-bit root and guard mutations through the focused tests. These parameterized scenarios are included in the 19 metadata cases per configuration. There were zero final failures, skips, compiler warnings or sanitizer findings. Clang static analysis reported zero diagnostics in four inspected translation units. Formatting and whitespace checks passed.

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 205 | 0 | 0 | 11.20 s |
| Native macOS ARM64 | Release | 205 | 0 | 0 | 6.69 s |
| Native macOS ARM64 | ASan + UBSan | 205 | 0 | 0 | 30.81 s |
| Native macOS ARM64 | TSan | 205 | 0 | 0 | 75.83 s |
| Ubuntu ARM64, Docker VM | Debug | 205 | 0 | 0 | 4.35 s |
| Ubuntu ARM64, Docker VM | Release | 205 | 0 | 0 | 1.74 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 205 | 0 | 0 | 24.63 s |
| Ubuntu ARM64, Docker VM | TSan | 205 | 0 | 0 | 38.69 s |
| Ubuntu x86-64, emulated in Docker VM | Debug | 205 | 0 | 0 | 27.55 s |
| Ubuntu x86-64, emulated in Docker VM | Release | 205 | 0 | 0 | 9.58 s |

| Release differential environment | Seed | API calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 13.4522 s | 233,750,528 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 10.7579 s | 233,734,144 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 14.0700 s | 243,335,168 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 14.2093 s | 242,954,240 |
| Ubuntu x86-64, emulated in Docker VM | 1103 | 1,000,000 | 5 | 13.1428 s | 247,447,552 |
| Ubuntu x86-64, emulated in Docker VM | 84589 | 1,000,000 | 5 | 14.7850 s | 247,197,696 |

## Verdict and checkpoint scope

**ACCEPTED.** Every M2.4 acceptance gate passed. Findings M2.4R-01, M2.4R-02 and M2.4R-03 are resolved, with no open critical or high-severity findings. The checkpoint covers the original 17 paths plus this assessment. Review corrections are limited to the private replay and publisher implementation and focused test coverage. The public headers, accepted binary formats, M1 DB entry points, SSTable reader and CLI source match the accepted baseline. [Implementation file list](m2-4-implementation.md#changed-files)

Physical power-loss durability remains unverified. Coherent rollback of both root records and their dependencies remains outside the independently detectable failure model. The retained in-memory Version after an uncertain return describes the previous published view; only recovery inspection can determine persistent authority. Standalone metadata acceptance does not establish integrated database recovery correctness. M2.5 requires separate authorization.
