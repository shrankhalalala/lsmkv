# M2.4 · Version metadata and durable publication

## Baseline and scope

Implementation started on a clean `milestone/m2` at accepted M2.3 `77a88722e209556f37ccad7f9bc22b49059c372c`. Its ancestors are accepted M2.2 `c0e282670f0c12ce30f0aa2727e2a67b8ec8d2ef`, M2.1 `854ff4e0465784c50df7e06f646de33be08cbb00`, M2.0 `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d`, and published M1 `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. The local author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. M0/M1 tag objects and the existing stash were recorded at the start.

The implementation sequence was typed names and the wire codecs, immutable version construction and exact-prefix replay, then the Env publisher and recording/fault tests. Existing public DB entry points still use the M1 path. The implementation uses the accepted metadata and SSTable formats, public headers and CI workflow. [Accepted gate](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [Wire format](file_formats.md) · [M2.0 assessment](m2-architecture-review.md)

## Private interfaces and ownership

| Component | Contract |
| --- | --- |
| `metadata/format` | Classifies canonical typed basenames and maintains the checked allocation floor. Encodes each of the seven logical manifest records and the two exact 68-byte root envelopes using existing integer codecs and CRC32C. The guard uses a distinct magic. Decoders preserve their results on error. |
| `metadata/version` | Prepares validated immutable `VersionPin` values with WAL roles, sequence bounds, file floor, and ordered L0 inventory. Replay uses a private pending flush transaction and exposes a Version only after validating the complete committed prefix. Preparation preserves the previous pin across errors. |
| `metadata/publisher` | Inspects authority read-only and publishes snapshots, durable fences, Rotate edits and Flush transactions through Env. The caller supplies exclusive LOCK and writer serialization. It establishes file and directory barriers for metadata. The caller establishes referenced WAL/SST durability and validates WAL contents and all required dependencies before recovery settlement. The first persistence error is sticky. |
| Shared physical log framing | A bounded reader mode uses absolute offset zero, clamps reads to E, and enforces the 256 KiB manifest logical-record cap before assembly, including partial-header checks. M1 uses its existing unbounded-to-EOF mode with a 128 MiB logical cap. The manifest writer reuses the existing physical LogWriter and exact-size resume check. |

A snapshot publishes an ordered inventory. Replay checks generation coverage of 1 through F, exact per-band entry totals, increasing file IDs and disjoint internal-key bounds in each band, and unique live IDs across tables and WAL/manifest roles. Rotate requires a new ID at or above the floor and creates exactly one sealed role. Flush commits one dense generation from the sealed WAL and clears that role. V1 has no delete-SST edit. The publisher installs a complete, allocated candidate only after guard settlement. Existing pins continue to describe their previous view.

`FileNumbers` raises the persisted floor from every canonical numbered name, including staging and orphan files. A rooted Publisher requires a fresh manifest before live fences or edits; it rejects a replacement ID below the observed floor. The floor can reach the exhaustion sentinel without wrapping. The caller reserves before file creation and retains protection for observed names through settlement. There is no opportunistic orphan deletion.

## Authority and publication

CURRENT selects M and E and records P, A, D, W. The guard can establish a freshness lower bound. Identical valid records at P settle the publication. A one-ahead CURRENT must pass the settled tuple comparison and exactly the accepted synced-write, Flush, Rotate or Refresh transition. Same-manifest advancement also validates the guard's E as an actual transaction boundary and checks its fence. Publication 1 identifies the exact initial snapshot. A missing final guard permits only a bootstrap-pending candidate within the bootstrap namespace, still subject to caller validation of WAL1. A missing CURRENT with either guard name is corruption. Old single-file rollback, a same-P mismatch, and an epoch gap fail closed. Coherent rollback of CURRENT, its guard and dependencies remains outside the detectable failure model.

ReadAuthority requires the selected manifest to reach E. It reads no byte after E. A fully checksummed edit, partial fragment, garbage or hole after E has no publication authority. Replay requires E to end a complete snapshot or edit. An earlier complete transaction before a truncated E cannot become a fallback. A live append requires the selected manifest's exact physical E. Refresh writes a new numbered snapshot and leaves any abandoned suffix untouched.

| Operation | Required order after caller's dependency barriers | File Sync calls | Directory Sync calls |
| --- | --- | ---: | ---: |
| New bootstrap snapshot | SyncDir(DB/..), manifest temp write, Sync, checked Close, rename to vacant final, SyncDir(DB), then both root replacements | 3 | 4 |
| Rooted refresh | Manifest temp write, Sync, checked Close, rename to vacant final, SyncDir(DB), then both root replacements | 3 | 3 |
| Rotate or Flush metadata | Checked append at E, manifest Sync and checked Close, then both root replacements | 3 | 2 |
| Durable WAL fence | Both root replacements | 2 | 2 |
| Recover pending guard | SyncDir(DB), SyncDir(DB/..), discard a fixed stale guard temp if present, then replace guard | 1 | 3 |

Each root replacement exclusively creates the fixed temp, appends the complete 68 bytes, checks the written extent, Syncs, checks Close, renames and SyncDirs. CURRENT's directory barrier completes before the guard temp is created. The guard's directory barrier is the success boundary. Recording-Env tests check the operation order including the bootstrap parent barrier. When reusing an exact surviving initial final manifest, bootstrap validates its exact physical extent and reestablishes the namespace barriers. No recovered temp is renamed into authority.

A preflight rejection leaves the installed pin and durable state unchanged. Failed persistence latches the status and blocks further mutation through that Publisher, including temp cleanup. Its saved pin still describes the previous settled view. A subsequent read-only inspection may find the old tuple, a valid pending successor, or the new settled tuple, depending on what survived. Errors from write, Sync, Close, rename or SyncDir do not assert that the operation had no effect. A failed attempt leaves staging and dependency evidence intact. Failed operations and ordinary destruction release owned handles. POSIX classifies a rejected symlink in the read-only Env opener as invalid input so metadata can report required nonregular files as corruption. The M1 writable log-opening path is unchanged.

The durable endpoint representation checks W=0 with D at the version seed, or W>0 and D above it, plus tuple ranges and progression. The later integration must establish both WAL durability and the exact complete-batch recovery boundary before relying on W/D.

## Acceptance matrix

| M2.4 gate | Implementation and evidence |
| --- | --- |
| File naming, ordering and allocation | Canonical types, width, signed/leading-zero exclusions, shared namespace, staging names, high-water reservation and wrap rejection. Refresh reserves above an orphan SST staging name and persists the raised floor while preserving the orphan. |
| Exact manifest wire codec and snapshot | Independent fixed-width/varint fixture builder and bitwise CRC32C compare both codec directions for all seven tags. Published bootstrap E=84 independently derived. Logical fields and each truncation are tested. A large descriptor spans physical WAL blocks. |
| Illegal transitions, atomic replay and prepared Version | Valid snapshot → Rotate → Flush with disjoint same-key versions and authoritative WAL role change. Incorrect IDs, duplicate references, malformed boundaries, false sequence bounds, missing counts and a valid-CRC mismatched FlushCommit are rejected. Failed preparation and replay preserve the prior pin. |
| Manifest committed extent and memory bound | Tests exhaust cuts before a committed Flush, including a prior clean boundary, and separately vary E through physical and transaction interiors. A recording prefix file reports a much longer physical extent and confirms the read stays within E. Valid and damaged unpublished tails are ignored. A 256 KiB + 1 logical record fails the assembler limit. |
| CURRENT and guard encodings, freshness and exhaustion | Both published golden envelopes match independently encoded bytes. All 1,088 one-bit changes across the two envelopes fail. Size, reserved, unsupported version, maximal offsets and sequences, stale root with newer surviving guard, equal-P mismatch, P gap, impossible one-step successor, missing root with either guard name, and publication overflow are covered. |
| Durable endpoint representation | Range, seed, advance and unchanged cases are checked for the allowed successor transitions. A one-step root advancing only D, or lowering the fence, fails. Rotate preserves the old durable sequence and gives the replacement active log W=0. |
| Publication barriers and failure states | Recording Env covers failed create, append, sync, close, rename and directory sync before/after operation effects. Short/zero successful appends fail the checked-size contract. Positive tests cover real POSIX bootstrap and refresh with file and directory syncs. Uncertain calls preserve the last installed pin and reject further mutation. |
| Compatibility and phase boundaries | Shared framing is exercised by the unchanged M1 suite. Public DB, recovery, batch, memtable, SSTable and CLI code are intact. New versions and persistence entry points are private. |

## Fault model and phase mapping

The deterministic suite exercises 24 root-replacement cases, 10 manifest-append cases, 20 bootstrap-manifest and namespace cases, and 18 pending-guard settlement cases. Each set injects before and after the selected operation. Two nonconforming Env short/zero-success writes additionally exercise extent checks. Tests model alternate old directory bindings at the two root directory barriers. The results qualify the modeled metadata states. Physical power-loss behavior remains unverified.

| M2.0 finding or crash scenarios | M2.4 evidence and remaining phase |
| --- | --- |
| M2R-01, root bit flips, invalid envelope, stale root, mismatched or impossible successor, missing CURRENT, and coherent rollback | Exact root/guard checks and metadata fixtures exercise detected outcomes. Coherent pair rollback remains externally detectable only. M2.7 qualifies actual interruption and recovery. |
| M2R-02 and M2R-07, clean truncation before E, committed corruption, complete/torn unpublished bytes | Strict prefix replay, role cap, complete transaction validation, tail non-read and short-read propagation. M2.7 exercises mixed power-loss layouts. |
| CURRENT/guard replacements, failed durable endpoint publication and repeated recovery | Failed-before/after operations and alternate namespace bindings are exercised at metadata level. Reopening and matching guard settlement are exercised twice. Verification of acknowledged writes, WAL suffix repair and actual process interruption in the new DB path is deferred to M2.5–M2.7. |
| M2R-03, WAL earlier-boundary truncation, cut inside a batch, wrong D, bad bytes below W, valid or invalid suffix beyond W | Tuple and progression checks in M2.4. Exact WAL contents, fence, sealed WAL and suffix checks belong to M2.5. Ack, active-WAL admission and fault qualification belong to M2.6–M2.7. |
| Rotate, SST publication, retirement | Metadata changes and barriers after dependency preparation are covered. WAL/SST creation, actual flush, retirement and cleanup crash cases belong to M2.6–M2.7. |
| M2R-05, interrupted M1 adoption and suspicious legacy tails | Bootstrap metadata and namespace evidence are covered. Full layout classification, cross-version LOCK contention, WAL1 adoption or rejection and exact-byte preservation belong to M2.5–M2.7. |
| M2R-08, file and publication exhaustion | Checked allocation, stale reservation, refresh refusal and immutable old pin are covered. Database behavior on exhaustion belongs to M2.5–M2.7. |
| M2R-04, M2R-06, M2R-09 and M2R-10 | Public activation remains at M2.8. Writer/flush coordination remains at M2.6–M2.7. Bloom filters and compaction remain deferred. |

## Reference-state comparison

An additional native Release MemEnv probe maintained expected WAL roles, F, N, publication IDs and a separately accumulated inventory while publishing 128 Rotate/Flush pairs with periodic metadata reopens. It checked reconstructed state after each edit and refreshed every 16 generations. Seeds `4103`, `84589` and `238753` each completed 265 publications and reconstructed 570, 578 and 607 table descriptors, respectively. The probe models metadata only. Its dependency inputs stand in for the WAL and SST files managed in later phases.

## Resource sanity checks

An ignored native Release probe generated dense snapshots with 16-byte user keys, one record per descriptor, one generation, and monotonically reserved file IDs. It measured encode plus buffered write and Close, three warm-cache exact-prefix replays per size, and one million checked identifier reservations after each replay. Each workload used a fresh Python driver to measure child peak RSS and rehash the manifest after each replay. Encode/write timing ends at Close, before any durability barrier. The measured path covers standalone metadata only.

| Table descriptors | Physical manifest bytes | Encode/write | Replay median | Peak RSS bytes |
| ---: | ---: | ---: | ---: | ---: |
| 1,024 | 116,841 | 11.19 ms | 0.28 ms | 2,260,992 |
| 16,384 | 1,868,246 | 74.55 ms | 3.97 ms | 7,356,416 |
| 65,536 | 7,472,729 | 302.86 ms | 18.31 ms | 22,118,400 |

One million reservations took 2.35–3.35 ms in the nine runs. The maximum workload retained its full inventory and bounded framing scratch. Replay memory grows with actual descriptors and ID validation, without loading the entire file or reserving from untrusted counts. A prepared edit can retain an old Version and a candidate at the same time. Peak process memory includes the runtime and allocator. SHA-256 was unchanged in all nine replay runs.

## Reproduction commands

The native toolchain used Apple Clang 21, CMake 4.3.3 and Ninja 1.13.2. The Ubuntu 24.04.5 containers used GCC 13.3 for Debug and Release, Clang 18 for ARM64 sanitizers, CMake 3.28.3 and Ninja 1.11.1. Dependencies came from existing pinned checkouts. Run the following script as `bash -c '<script>' bash "$PWD" debug release asan-ubsan tsan` on macOS with Ninja on PATH. In the existing Linux environments use `docker exec lsmkv-m16-arm64 bash -c '<script>' bash /source debug release asan-ubsan tsan` and `docker exec lsmkv-m16-amd64 bash -c '<script>' bash /source debug release`.

```bash
set -euo pipefail
root=$1
shift
workspace=$(mktemp -d "${TMPDIR:-/tmp}/lsmkv-m24.XXXXXX")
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
  test "$(grep -cE 'Test +#[0-9]+: MetadataTest.*Passed' "$dir/ctest.log")" -eq 16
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

The focused native run used `ctest --preset debug -R '^MetadataTest\.' -j1`. The Release probe source is local in the ignored scratch directory. On macOS, a fresh Python process for each fixture invokes the replay command three times, checks SHA-256, and reports `getrusage(RUSAGE_CHILDREN).ru_maxrss`.

```bash
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
  build/m24-probe/probe.cc "$native_copy/build/release/liblsmkv.a" -o build/m24-probe/probe
for n in 1024 16384 65536; do
  build/m24-probe/probe prepare "$work/$n.manifest" "$n"
  build/m24-probe/probe replay "$work/$n.manifest" "$n"
done
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc \
  build/m24-probe/model.cc "$native_copy/build/release/liblsmkv.a" -o build/m24-probe/model
build/m24-probe/model
for source in src/metadata/*.cc src/wal/log_reader.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
    -Iinclude -Isrc "$source" -o "build/m24-probe/$(basename "$source" .cc).plist"
done
clang-format --dry-run --Werror src/metadata/*.cc src/metadata/*.h \
  src/wal/log_reader.{cc,h} src/wal/log_writer.h src/util/env_posix.cc tests/unit/metadata_test.cc
git diff --check
```

## Changed files

| Area | Paths |
| --- | --- |
| Metadata | `src/metadata/format.cc`, `src/metadata/format.h`, `src/metadata/version.cc`, `src/metadata/version.h`, `src/metadata/publisher.cc`, `src/metadata/publisher.h` |
| Shared framing and Env | `src/wal/log_reader.cc`, `src/wal/log_reader.h`, `src/wal/log_writer.h`, `src/util/env_posix.cc` |
| Build and tests | `CMakeLists.txt`, `tests/CMakeLists.txt`, `tests/unit/metadata_test.cc` |
| Documentation | `docs/architecture.md`, `docs/design.md`, `docs/progress.md`, `docs/m2-4-implementation.md` |

No architectural or wire-format deviations were identified. M2.4 is private infrastructure; the accepted scope places integrated recovery in M2.5, rotation and flush in M2.6, and integrated crash qualification in M2.7.

## Final regression matrix

All ten configurations executed the final source. The 2,020 passes include 160 metadata and 170 opt-in M1 process-crash test executions. Each preset ran the 10,000-call differential cases for seeds 1103 and 84589. The final builds and tests recorded zero failures, skips, compiler warnings or sanitizer findings. The native Debug test inventory contained 202 distinct tests. ClangFormat, Clang static analysis of four translation units, and the whitespace check passed.

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 202 | 0 | 0 | 12.94 s |
| Native macOS ARM64 | Release | 202 | 0 | 0 | 6.18 s |
| Native macOS ARM64 | ASan + UBSan | 202 | 0 | 0 | 30.09 s |
| Native macOS ARM64 | TSan | 202 | 0 | 0 | 70.46 s |
| Ubuntu ARM64, Docker VM | Debug | 202 | 0 | 0 | 4.74 s |
| Ubuntu ARM64, Docker VM | Release | 202 | 0 | 0 | 1.63 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 202 | 0 | 0 | 19.90 s |
| Ubuntu ARM64, Docker VM | TSan | 202 | 0 | 0 | 34.93 s |
| Ubuntu x86-64, emulated in Docker VM | Debug | 202 | 0 | 0 | 25.56 s |
| Ubuntu x86-64, emulated in Docker VM | Release | 202 | 0 | 0 | 8.86 s |

The CTest counts include existing M1 process-crash tests. Metadata fault cases use MemEnv and a real POSIX success-path test. Emulated x86-64 was exercised in Debug and Release, with sanitizer runs on the ARM64 environments. Windows and physical power-loss qualification were outside this matrix.

| Release differential environment | Seed | API calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 13.2459 s | 233,553,920 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 12.9915 s | 233,586,688 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 14.2102 s | 243,322,880 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 14.4827 s | 243,195,904 |
| Ubuntu x86-64, emulated in Docker VM | 1103 | 1,000,000 | 5 | 12.8166 s | 247,398,400 |
| Ubuntu x86-64, emulated in Docker VM | 84589 | 1,000,000 | 5 | 12.1763 s | 247,197,696 |

**Implementation verdict — READY FOR INDEPENDENT ASSESSMENT.** The 17 intended files remain unstaged on `milestone/m2`, whose HEAD is the accepted M2.3 checkpoint. The M0/M1 tags and stash retain their starting object IDs. M2.5 awaits separate authorization.
