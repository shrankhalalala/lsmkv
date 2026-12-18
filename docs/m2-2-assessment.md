# M2.2 · Independent SSTable assessment

**Verdict — ACCEPTED.** All mandatory M2.2 criteria passed. Both findings were resolved, with no critical or high-severity implementation findings open. The accepted validation boundary remains explicit. The local checkpoint is authorized. M2.3 awaits separate authorization.

## Baseline

The implementation was reviewed against M2.1 checkpoint `854ff4e0465784c50df7e06f646de33be08cbb00` on `milestone/m2`, following M2.0 `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d` and published M1 `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. Verified the configured author Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>, and preserved M0/M1 tag objects and the existing stash. Inspected the complete working-tree delta including new files, both format contracts, the M2.0 and M2.1 assessments, architecture and progress notes, table and block sources, relevant Env implementations, and the existing and new block/table tests. The M1 API path, public headers, original project specification, accepted M2.0 specification and M2.1 assessment match their checkpoint bytes.

The implementation report records the prior 1,730 test executions and construction/read probes. The results in this assessment are a fresh execution matrix on the reviewed code. [Accepted M2.2 gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [Wire specification](file_formats.md#sstable-v1-layout) · [Implementation handoff](progress.md#m22--standalone-sstable-construction-and-reading)

## Findings and resolutions

| ID and severity | Location and invariant | Reproduction, cause and consequence | Correction and regression | Status |
| --- | --- | --- | --- | --- |
| M2.2R-01 · MEDIUM | [ReadBlock](../src/table/table.cc#L23) and [cursor cleanup](../src/table/table.cc#L159). Cursor buffer cost should reflect the currently needed block, with bounded reuse for normal blocks. | Read a 5 MiB entry, advance to a tiny block, and repeat. The same destination remained in use in all three before-fix iterations. Shrinking the string's size retained its allocation, so a cursor could hold about 64 MiB after a single maximum entry even while positioned at a tiny entry, on a miss, or in terminal error. Growth could geometrically overallocate oversized reads. | Allocate replacement storage when returning to a normal block and allocate directly for growth into oversized blocks. Release oversized storage on an unpositioned result and release the buffer on terminal failure. The [transition regression](../tests/unit/table_test.cc#L674) compares read destinations while checking returned contents across repeated transitions. | Resolved |
| M2.2R-02 · LOW | [TableCursor::Seek](../src/table/table.cc#L233). A failed positioning call must not expose an undocumented previous result. | Position on a real key, then seek with an unassigned InternalKey. Seek returned InvalidArgument before clearing its position. The before-fix test observed Valid still true and the old key and value still accessible. | Invalidate position on an invalid target while leaving caller input errors retryable. Sticky I/O or corruption errors retain priority. The [recovery test](../tests/unit/table_test.cc#L696) checks InvalidArgument, invalid position, and successful reseek. | Resolved |

Both regressions failed when compiled against the incoming Debug static library and passed against the corrected library. The diagnostic fixtures exercise private table interfaces. The fixes are internal and preserve the on-disk format and M1 public behavior.

## Acceptance criteria

| Criterion | Independent evidence | Result and remaining boundary |
| --- | --- | --- |
| Standalone streaming writer and exact SSTable format | Independent bitwise CRC32C and field check reproduced the published 98-byte table. The data block and trailer occupy 24 bytes, the index and trailer 26, and the footer 48. Verified fixed-width little-endian fields, canonical varints, exact CRC coverage, filter sentinel, zero padding, version, magic and raw compression tag. Literal and separately encoded multiblock fixtures pass in both directions. | Pass. No SSTable or data-block wire changes. |
| Builder bounds, ordering and rollover | Reviewed projected sizes for both final separator and restart overhead before any candidate input is consumed. Verified the existing exact-target, exact 256 MiB file, index-cap rollover, max key and value, tombstone, sparse sequence, duplicate, out-of-order, empty and repeated-Finish cases. The counting writer exercises the exact file cap without retaining the table. Partial writes report errors and keep the builder terminal. | Pass. The caller owns the empty, exclusive writer, sync, close and partial-file cleanup. |
| Indexed lower bound across history, gaps and binary prefixes | Independent fixtures test exact separators, legal unshortened and shortened separators, history and tombstones spanning blocks, and adjacent absent keys. The expectation uses a separately sorted reference vector with the accepted internal-key comparator, independent of index navigation. The dense probe adds long common prefixes across many blocks. | Pass for valid files. A gap can require two reads. See the validation boundary below. |
| Whole-table traversal and Verify | Traversal checks both separator inequalities with the terminal exact-last-key rule. Contiguous geometry means a full walk visits every described block once. Repeated Verify on a valid fixture reads every block each time and reproduces counts. Truncated or malformed data, unsupported tags, bad CRCs, cross-block order failures, and later read errors remain errors. Failed Verify preserves output. The read-only fixture bytes were checked unchanged. | Pass. Verification streams one data buffer and bounded key state after the resident index. |
| Eager and lazy corruption boundaries | Open checks footer, index structure and CRC, handle count by traversal, exact data coverage, and disjoint extents. Independently checksummed duplicate, overlap, gap and prohibited-region handles fail Open. A loaded data block is checked for CRC, decoded structure and local separator agreement. Unread blocks remain deferred. | Pass under the accepted access contract. Full Verify is needed for global index-to-data agreement. |
| Filesystem faults and ownership | Real Env missing-file and reopen checks. Test doubles exercise failed size, zero and short reads, footer/index read failures, data read failures during traversal and Verify, zero and short writes, and partially written failures. Cursor pins the file after the original reader is released. Moving transfers its position and leaves the source invalid. Failed candidate Open destroys its handle. | Pass. A successful Append promises the full write under Env. Finish detects an extent mismatch even with a nonconforming short or zero-success wrapper. |
| Resource and bounds behavior | Payload sizes and extents are capped before allocation or conversion. Arithmetic uses remaining-length comparisons for file extents. Builder projections are sums of format-bounded components. Independent RSS probe, repeated large-to-small transitions and bounded metadata checks exercise allocation behavior. M2.1 dense-prefix fixes remain active. | Pass. Total process memory scales with concurrent cursors, writer capacity and caller-owned values. |
| Regression and seeded comparison | Three seeds form 36 tables with 3,456 traversed entries, 4,608 reference seeks and 432 single-bit mutations per configuration. Five focused review tests increase the M2.2 count from 14 to 19. See the independent platform matrix. | Pass. No public DB integration or M2.3 utility. |

## Deliberate validation boundary

A checksum-valid index can misroute a lazy seek if an unread block disagrees with its separator. The independent fixture places a `b@10` tombstone in block one and `d@2` in block two, but sets block one's separator to `a@1` and recomputes the index checksum. Open sees ordered separators and valid, contiguous handles. Lookup of `b` routes to block two, whose first and last keys satisfy its checked local bounds, and reports a miss. Verify visits block one, rejects its separator, and leaves both its result object and input file unchanged. Repeated Verify fails the same way. [Checksum-valid fixture](../tests/unit/table_test.cc#L711)

This is a limit of the specified lazy validation model. The accepted contract places global separator correspondence in Verify and uses CRC32C for accidental damage; it does not authenticate a table whose index and checksum were changed together. No stronger guarantee follows from successful Open. Making such a global check part of each lookup or of Open would change the accepted read and validation contract. The review preserves that contract and documents the risk, including a hidden tombstone. [Accepted validation split](m2-storage-spec.md#internal-apis-and-invariants)

## Indexed I/O and resource observations

The counting fixture uses independently reconstructed tables with long binary keys and separator gaps. Each framed data block is 159 bytes. Open reads the 48-byte footer and the framed index. The index payloads are 599 and 9,539 bytes, and table extents are 1,288 and 19,768 bytes. The [counting test](../tests/unit/table_test.cc#L795) verifies these relationships and records read counts through every category.

| Operation | Four data blocks | 64 data blocks |
| --- | ---: | ---: |
| Open | 2 reads / 652 bytes | 2 reads / 9,592 bytes |
| Exact hit, repeated hit, target before first key, or missing key routed directly to the next block | 1 read / 159 bytes per operation | 1 read / 159 bytes per operation |
| Target equal to shortened separator in a gap | 2 reads / 318 bytes | 2 reads / 318 bytes |
| Target after final separator | 0 reads | 0 reads |
| Complete traversal | 4 reads / 636 bytes | 64 reads / 10,176 bytes |
| Full Verify | 4 reads / 636 bytes per call | 64 reads / 10,176 bytes per call |

The separate two-block version fixture reads the older version's one data block after Open when the requested sequence precedes the newer deletion. A cursor may read a block twice across separate seeks. These measurements establish indexed routing for the tested workloads and do not imply every seek uses one data read.

The maximum-key and 64 MiB value round trip on native macOS measured 273,317,888 bytes peak RSS in Debug, 273,055,744 bytes in Release and 330,006,528 bytes under ASan+UBSan. The sanitizer process exceeded Release by about 54 MiB in this run. This difference includes allocator and instrumentation effects and is not an isolated estimate of sanitizer overhead. The caller's input, block builder payload, test file's growing owned string and reader buffer contribute at different points. The builder passes a view of the finalized payload to Env and uses no separate value buffer at the table layer. The test double stores its own copy, can grow geometrically, and is not a POSIX writer memory model. Reader payload and decoded block share one backing allocation, plus bounded key scratch. Verify retains counts and extrema instead of decoded entry lists. The transition regression checks three cycles of discarding an obsolete oversized buffer. File and index lifetimes follow shared reader ownership rather than table size alone.

A native Release POSIX probe used 8 KiB binary keys with 64 versions per key, 128-byte values, 32 KiB target blocks and 2,000 exact lookups. It checked all returned keys and full scan counts. Construction includes close and omits durability sync. This is a warm-cache sanity observation and does not measure storage throughput.

| Entries | File bytes | Blocks | Build ms | Open reads / bytes | Exact-seek reads / ms | Scan reads / ms | Peak RSS bytes |
| ---: | ---: | ---: | ---: | --- | --- | --- | ---: |
| 8,192 | 5,438,750 | 171 | 102.77 | 2 / 93,467 | 2,000 / 53.82 | 171 / 2.23 | 2,342,912 |
| 65,536 | 43,493,641 | 1,366 | 754.80 | 2 / 731,395 | 2,000 / 45.74 | 1,366 / 22.49 | 3,506,176 |

## Verification commands

Native macOS ARM64 27.2.1 used Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2. These commands ran with Ninja on PATH and the pinned dependencies already present. The incoming Debug archive was used for the two regression reproductions before rebuilding that preset.

```sh
xcrun clang++ -std=c++17 -O2 -Iinclude -Isrc -Ibuild/debug/_deps/googletest-src/googletest/include tests/unit/table_test.cc build/debug/liblsmkv.a build/debug/lib/libgtest_main.a build/debug/lib/libgtest.a -o build/debug/m22-before-repro
build/debug/m22-before-repro --gtest_filter='TableTest.OversizedReadBufferIsReplacedOnSmallBlockTransition:TableTest.InvalidSeekClearsPositionAndCanBeRetried' > build/debug/m22-before-repro.log 2>&1
for preset in debug release asan-ubsan tsan; do
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [ "$preset" = release ]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" "${args[@]}" > "build/$preset/m22-review-configure.log" 2>&1
  cmake --build --preset "$preset" > "build/$preset/m22-review-build.log" 2>&1
  ctest --preset "$preset" -j1 > "build/$preset/m22-review-ctest.log" 2>&1
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed" > "build/release/m22-review-million-$seed.log" 2>&1
done
for preset in debug release asan-ubsan; do
  python3 - "$preset" <<'PY'
import resource, subprocess, sys, time
p=sys.argv[1]
start=time.monotonic()
r=subprocess.run([f"build/{p}/tests/lsmkv_unit_tests","--gtest_filter=TableTest.LargestEntryRoundTrip"], capture_output=True,text=True,check=True)
assert "[  PASSED  ] 1 test." in r.stdout and not r.stderr
print(p, "rss_bytes",resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss,"elapsed_s",round(time.monotonic()-start,4))
PY
done
xcrun clang++ -std=c++17 -O2 -Iinclude -Isrc build/release/m22-review-dense.cc build/release/liblsmkv.a -o build/release/m22-review-dense
for n in 8192 65536; do
  python3 - "$n" <<'PY'
import resource, subprocess, sys, tempfile
from pathlib import Path
with tempfile.TemporaryDirectory(prefix="lsmkv-m22-review-") as path:
    subprocess.run(["build/release/m22-review-dense", sys.argv[1], str(Path(path)/"probe.sst")], check=True)
print("rss_bytes", resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
PY
done
clang-format --dry-run --Werror src/table/*.cc src/table/*.h tests/unit/table_test.cc
for source in src/table/block.cc src/table/block_builder.cc src/table/table.cc src/table/table_builder.cc src/table/table_format.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc "$source" -o "build/debug/m22-review-$(basename "$source" .cc).plist"
done
git diff --check
```

The dense probe source is in the ignored build directory. Ubuntu 24.04.5 used the two existing Docker Desktop containers, a read-only checkout mount, and byte-identical temporary source copies. Both used CMake 3.28.3, Ninja 1.11.1 and GCC 13.3.0. ARM64 sanitizer builds used Clang 18.1.3. Run the following inside `docker exec lsmkv-m16-arm64 bash -ec '<script>' bash debug release asan-ubsan tsan` or `docker exec lsmkv-m16-amd64 bash -ec '<script>' bash debug release`.

```bash
set -eu
workspace=$(mktemp -d /tmp/lsmkv-m22-review.XXXXXX)
cd "$workspace"
cp -R /source/CMakeLists.txt /source/CMakePresets.json /source/include /source/src /source/tests .
for input in CMakeLists.txt CMakePresets.json include src tests; do diff -qr "$input" "/source/$input"; done
for preset in "$@"; do
  unset CC CXX
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/source/build/debug/_deps/googletest-src)
  case "$preset" in
    release) args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/source/build/release/_deps/googlebenchmark-src) ;;
    asan-ubsan|tsan) export CC=clang-18 CXX=clang++-18 ;;
  esac
  mkdir -p "build/$preset"
  cmake --preset "$preset" "${args[@]}" > "build/$preset/review-configure.log" 2>&1
  cmake --build --preset "$preset" > "build/$preset/review-build.log" 2>&1
  ctest --preset "$preset" -j1 > "build/$preset/review-ctest.log" 2>&1
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed" > "build/release/review-million-$seed.log" 2>&1
done
for input in CMakeLists.txt CMakePresets.json include src tests; do diff -qr "$input" "/source/$input"; done
```

## Final independent matrix

Each configuration ran all 126 ordinary M1 cases, 17 opt-in M1 process-crash cases, 16 accepted M2.1 cases and 19 M2.2 cases. The final builds and test logs show zero compiler warnings and no sanitizer diagnostics. Clang static analysis reported zero diagnostics on the five checked translation units.

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 178 | 0 | 0 | 11.01 s |
| Native macOS ARM64 | Release | 178 | 0 | 0 | 4.44 s |
| Native macOS ARM64 | ASan + UBSan | 178 | 0 | 0 | 29.00 s |
| Native macOS ARM64 | TSan | 178 | 0 | 0 | 76.02 s |
| Ubuntu ARM64, Docker VM | Debug | 178 | 0 | 0 | 5.58 s |
| Ubuntu ARM64, Docker VM | Release | 178 | 0 | 0 | 1.60 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 178 | 0 | 0 | 19.97 s |
| Ubuntu ARM64, Docker VM | TSan | 178 | 0 | 0 | 41.58 s |
| Ubuntu x86-64, emulated in Docker VM | Debug | 178 | 0 | 0 | 21.62 s |
| Ubuntu x86-64, emulated in Docker VM | Release | 178 | 0 | 0 | 7.91 s |

All 1,780 test executions passed. Six additional Release differential runs of the M1 database API each passed one million calls and five reopens.

| Environment | Seed | Calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 17.6702 s | 233,504,768 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 15.8143 s | 233,340,928 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 16.7684 s | 243,331,072 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 13.6309 s | 243,081,216 |
| Ubuntu x86-64, emulated in Docker VM | 1103 | 1,000,000 | 5 | 14.8446 s | 247,324,672 |
| Ubuntu x86-64, emulated in Docker VM | 84589 | 1,000,000 | 5 | 14.7157 s | 247,070,720 |

### Scope and remaining limits

The checkpoint covers private table and block code, its tests and CMake registration, and milestone documentation. Table writes remain standalone. The M1 public API and storage path match the M2.1 parent. The repository has no new command-line utility, filter, compression codec, production cache, compaction, manifest, CURRENT, WAL retirement or database integration code. Native Linux x86-64 and emulated x86-64 sanitizer presets were outside the established matrix. Physical power loss and durability cost are outside these standalone tests. Full verification is available wherever global consistency must be established.
