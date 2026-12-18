# M2.3 independent assessment

## Baseline and scope

The review started on `milestone/m2` at the accepted M2.2 checkpoint `c0e282670f0c12ce30f0aa2727e2a67b8ec8d2ef`, following M2.1 `854ff4e0465784c50df7e06f646de33be08cbb00`, M2.0 `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d`, and published M1 `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. The configured author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. The seven declared paths accounted for the complete implementation delta, including unstaged and untracked files. This assessment adds this report and updates the operator guide, progress, executable tests and their CTest registration. The earlier report's 1,850 executions are implementation evidence. The matrix below uses fresh builds and test runs on the assessed source. [Accepted gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance) · [Implementation evidence](progress.md#m23--standalone-sstable-verification-utility)

## Findings and resolutions

| ID and severity | Location and invariant | Reproduction, cause and consequence | Correction and regression | Status |
| --- | --- | --- | --- | --- |
| M2.3R-01 · LOW | [Operator guide](sst-dump.md#verify-and-read-the-summary). The verification contract requires stable input throughout the scan. | An operator following the original command guide could run it against an actively rewritten file. The guide described read-only access and full traversal without stating that footer, index and block reads happen separately. The tool provides no consistent snapshot of a concurrently mutated file. | State the stable-input requirement in the operator guide. Verify repeated results and inode, mode, size, mtime, ctime and SHA-256 preservation on stable fixtures. Deliberately concurrent modification remains outside the contract. | Resolved |
| M2.3R-02 · LOW | [CLI summary tests](../tests/integration/sst_dump_test.cc#L397). Sequence extrema must come from all records, independently of the first and last keys. | The original maximum-size fixture put the maximum sequence at the last key. A summary using the last sequence as its maximum could still pass. The new four-block fixture places both sequence extrema on interior versions of the same user key. | Add one executable regression using manually encoded blocks and exact expected output, including an oldest sequence of 1, a maximum sequence of 72057594037927935, and tombstones at both table boundaries. | Resolved |
| M2.3R-03 · LOW | [CLI test registration](../tests/CMakeLists.txt#L45). A wedged child must fail within a focused test timeout. | The test helper waits in `waitpid` until the executable exits. A stalled child could occupy the test runner until CTest's outer default timeout. The original discovery inherited the general unit-test settings. | Apply a 30-second CTest timeout to the eight CLI cases through a dedicated discovery filter. Verify the generated test properties and an unduplicated inventory in the fresh matrix. | Resolved |

The production executable, reader and filesystem implementation required no correction.

## Acceptance criteria

| Criterion | Independent evidence | Result |
| --- | --- | --- |
| Approved syntax and predictable streams | Exact help, invalid syntax and missing/excess argument behavior. Includes empty path, unsupported options, a path with spaces and a dash-prefixed relative name accepted with `./`. Repeated runs produce identical output. | Pass |
| Shared production reader and full verification | [CLI call path](../tools/sst_dump.cc#L76) uses `Table::Open` and [full Verify](../src/table/table.cc#L293). Both statuses propagate before any summary is written. The CLI parses only the returned boundary keys through the existing internal-key API. | Pass |
| Accurate summary | Independently encoded 98-byte golden and 860-byte binary-history fixtures give exact values for every field. The multi-block fixture includes two interior versions of one key, both sequence extrema, boundary tombstones and empty values. The same-key order is descending sequence, and key bounds use full internal order. | Pass |
| Byte-safe key and path formatting | Tests cover a leading NUL, newline, carriage return, tab, backslash, quote, ESC, high-bit and non-UTF-8 bytes. A 64 KiB boundary key produces all 131,072 lowercase hex digits. The CLI emits no value bytes. Error paths escape all nonprintable or non-ASCII bytes and quote and backslash bytes. | Pass |
| Error and output completion status | Normal help and verification return 0, invalid usage returns 2, all exercised reader or stdout failures return 1. Closed pipes and Linux `/dev/full` exercise help and verification. A 128-byte file-size cap forces partial summary output followed by flush failure, with a normal status 1 and an error on stderr. Signal termination was rejected by the probes. | Pass |
| Valid, missing, truncated, corrupt and unknown-version fixtures | The golden and valid multi-block fixtures pass. Other fixtures reject missing or empty input, framing truncation, bad magic and CRCs, invalid extents, malformed tombstones, cross-block order, later-block damage, bad index correspondence including exact terminal separator, and independently checksummed unsupported version and compression. | Pass |
| Read-only and no DB mutation | The Env opens an existing regular file with `O_RDONLY`, `O_CLOEXEC`, `O_NOFOLLOW` and `O_NONBLOCK`. Probes preserved 22 directory entries, their stat snapshots and readable file hashes across success and failure, including stdout failures and synthetic LOCK, CURRENT, CURRENT.guard, manifest and WAL neighbors. Access times can change. | Pass |
| Filesystem errors and cleanup | Missing files, directories, FIFO, final-component symlinks and permission failures received diagnostics. The permission probe ran as a non-root user on macOS and Ubuntu ARM64. Linux injection at file-size retrieval and later `pread` propagated EIO and a short read. RAII closes the descriptor on failed Open, failed Verify and normal exit. | Pass |
| Bounded formatting and traversal | The CLI formats keys through a fixed 512-byte buffer. Verify holds the resident index and reuses one data buffer, plus bounded decoded-key and summary state. The probes below contrast substantially different table sizes at the same maximum block size and reproduce the oversized-block case. | Pass |
| Build and regression | The POSIX C++17 target links the shared library, uses existing warnings/sanitizers and locates the actual test executable via the CMake target path. Tests and both recorded differential seeds pass across the independent matrix. | Pass |
| Scope and compatibility | Comparison with M2.2 shows no changes to `src`, `include`, the format specification, existing test sources, CI workflows or the M1 database path. M2.3 adds the CLI, executable tests and supporting build and documentation. | Pass |

## Execution path and validation boundary

`sst_dump --verify FILE` opens one file using the production POSIX Env. Open checks the footer, index, and complete block geometry before the cursor reads data. Verify walks all described blocks and checks the CRC32C trailer, entry/restart framing, internal-key order, adjacent separator bounds, and terminal exact-last-key rule. On success it publishes counts and extrema. The boundary slices are read from the returned owned property strings during formatting. Explicit stdout flush determines completion, including the buffered write used by help and a small summary. Ignoring SIGPIPE is scoped to the CLI process.

A lazy lookup checks the blocks it reads. An internally inconsistent, checksum-valid index can hide a qualifying entry or tombstone from that lookup. The established M2.2 fixture demonstrates the miss, and this review verified that the CLI finds a checksum-valid separator inconsistency by scanning the data that lazy lookup can skip. The CRC detects accidental byte damage. It cannot authenticate a structurally valid, coherently recalculated replacement. Keep the SSTable stable for the duration of verification. [Accepted validation boundary](m2-2-assessment.md#deliberate-validation-boundary) · [Operator guide](sst-dump.md)

The golden table reconstructs as 19 payload bytes plus a 5-byte data trailer, 21 payload bytes plus a 5-byte index trailer, and a 48-byte footer. It reports one value with an empty key and empty value at sequence 1. The separately encoded 860-byte fixture has four blocks and four entries. Its two interior records share a user key, and the comparator orders sequence 72057594037927935 before sequence 1. The first and last keys are tombstones at sequences 11 and 7. The permanent interior-extrema regression uses a separate 229-byte fixture. Version 1 requires a nonempty table.

The tests use `posix_spawn` with explicit stdout and stderr actions, treat a signal as different from a normal exit, retry an interrupted `waitpid`, and remove temporary fixture and output directories through the shared RAII helper. Output logs live outside the fixture directory. At the CLI boundary, status details come from fixed reader messages and system error text. The user path is formatted separately as escaped bytes.

## Resource consumption

The Release probe used 192-byte same-key histories, descending sequences, a tombstone every 17 sequences and 640-byte binary values for other versions. One final 64 KiB key carries either a 64 MiB binary value or a 16-byte value. The accepted builder generated the inputs. Independent footer and index decoding computed the framed maximum data-block size and resident index payload size. Each workload was measured in a fresh native macOS Python driver that timed three individual CLI processes with a monotonic clock and used `getrusage(RUSAGE_CHILDREN).ru_maxrss` for the maximum child RSS. The driver read the fixture to hash it before execution and after each run. The timings therefore reflect warm-cache conditions plus process startup and captured output, and do not measure storage throughput. The harness is outside the checkpoint.

| Historical versions | File bytes | Data blocks | Largest framed block bytes | Index payload bytes | Stdout bytes | Peak RSS bytes | Wall times |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 4,096 | 69,938,474 | 773 | 67,174,429 | 87,776 | 131,715 | 69,632,000 | 0.0347, 0.0293, 0.0303 s |
| 8,192 | 5,527,701 | 1,544 | 65,578 | 110,484 | 131,715 | 2,605,056 | 0.0095, 0.0110, 0.0112 s |
| 98,304 | 64,885,792 | 18,506 | 65,578 | 609,778 | 131,719 | 3,112,960 | 0.0455, 0.0442, 0.0576 s |

All nine executions completed with full expected output length, counts, complete largest boundary key, empty stderr and unchanged input SHA-256. A roughly 12-fold file-size increase at the same maximum block size increased RSS by 507,904 bytes, alongside 499,294 more bytes of index payload. The similar-size file with a single large entry used about 66.4 MiB RSS. The code keeps the index, one working data block and a small number of key buffers. Bounded buffer replacement can temporarily retain both the old and replacement allocations. In particular, the accepted M2.2 transition test verifies replacement when moving from an oversized block back to a small one. Test-driver output capture is outside the CLI process and outside the reported child RSS. [M2.2 resource findings](m2-2-assessment.md#indexed-io-and-resource-observations)

## Reproduction commands

The native run used Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2. The existing Ubuntu 24.04.5 containers used CMake 3.28.3, Ninja 1.11.1, GCC 13.3.0 and Clang 18 for ARM64 sanitizers. FetchContent used the existing unpacked GoogleTest and Google Benchmark sources. The fresh copy was compared with its input before and after the test matrix.

Run the following script from the repository root with `bash -c '<script>' bash "$PWD" debug release asan-ubsan tsan` on macOS with Ninja on `PATH`. In the containers, use `docker exec lsmkv-m16-arm64 bash -c '<script>' bash /source debug release asan-ubsan tsan` and `docker exec lsmkv-m16-amd64 bash -c '<script>' bash /source debug release`.

```bash
set -euo pipefail
root=$1
shift
workspace=$(mktemp -d "${TMPDIR:-/tmp}/lsmkv-m23-review.XXXXXX")
cd "$workspace"
inputs=(CMakeLists.txt CMakePresets.json include src tests tools)
for input in "${inputs[@]}"; do
  cp -R "$root/$input" .
  diff -qr "$input" "$root/$input"
done
for preset in "$@"; do
  unset CC CXX
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$root/build/debug/_deps/googletest-src")
  if [[ "$preset" = release ]]; then
    args+=("-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$root/build/release/_deps/googlebenchmark-src")
  fi
  if [[ $(uname -s) = Linux && ( "$preset" = asan-ubsan || "$preset" = tsan ) ]]; then
    export CC=clang-18 CXX=clang++-18
  fi
  dir="build/$preset"
  mkdir -p "$dir"
  cmake --preset "$preset" "${args[@]}" >"$dir/configure.log" 2>&1
  cmake --build --preset "$preset" >"$dir/build.log" 2>&1
  ctest --preset "$preset" -j1 >"$dir/ctest.log" 2>&1
  test "$(grep -cE 'Test +#[0-9]+: SstDumpTest.*Passed' "$dir/ctest.log")" -eq 8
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

Other checks used the fresh native or Linux Release paths. The untracked scripts in the ignored review scratch directory implement the fixtures, injection and measurements described above. `check.py` reconstructs the golden from the format with a bitwise CRC32C and compares it against the published bytes. Its ARM64 Linux run additionally interposes a failed second `fstat`, a data `pread` with EIO, and a one-byte data `pread` followed by EOF. Only the test process receives the interposition library. The emulated x86-64 image lacks Python, so a Bash probe wrote the published 98 bytes via `printf '%b'` and checked status 1 and exact stderr for both `sst_dump --help >/dev/full` and `sst_dump --verify "$file" >/dev/full`. The permanent reader coverage also exercises short and failed I/O via the Env interface. [Reader fault tests](../tests/unit/table_test.cc#L746)

```bash
ctest --test-dir "$native_copy/build/debug" --show-only=json-v1
python3 build/m23-review/check.py "$native_copy/build/release/sst_dump"
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc \
  build/m23-review/probe.cc "$native_copy/build/release/liblsmkv.a" -o build/m23-review/probe
for n in 4096 8192 98304; do
  build/m23-review/probe "$work/$n.sst" "$n"
  python3 build/m23-review/measure.py "$work/$n.sst" "$native_copy/build/release/sst_dump" "$n"
done
# In Ubuntu ARM64, with the scratch directory readable by nobody.
cc -shared -fPIC -O2 -Wall -Wextra build/m23-review/fault.c -ldl -o "$probe/fault.so"
python3 "$probe/check.py" "$probe/sst_dump" "$probe/fault.so"
runuser -u nobody -- python3 "$probe/check.py" "$probe/sst_dump" "$probe/fault.so"
# Native source and repository checks.
xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
  -Iinclude -Isrc tools/sst_dump.cc -o build/m23-review/sst_dump.plist
clang-format --dry-run --Werror tools/sst_dump.cc tests/integration/sst_dump_test.cc
git diff --check
```

## Independent results

Each configuration passed 186 tests, including eight executable tests, 17 opt-in process-crash tests and two 10,000-call differential cases. The fresh matrix totals 1,860 passes, including 80 CLI and 170 process-crash executions, with zero failures, skips, compiler warnings or sanitizer findings. Clang static analysis reported no diagnostics in the CLI. Formatting and whitespace checks passed.

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 186 | 0 | 0 | 9.92 s |
| Native macOS ARM64 | Release | 186 | 0 | 0 | 5.76 s |
| Native macOS ARM64 | ASan + UBSan | 186 | 0 | 0 | 26.65 s |
| Native macOS ARM64 | TSan | 186 | 0 | 0 | 67.45 s |
| Ubuntu ARM64, Docker VM | Debug | 186 | 0 | 0 | 3.66 s |
| Ubuntu ARM64, Docker VM | Release | 186 | 0 | 0 | 2.55 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 186 | 0 | 0 | 17.40 s |
| Ubuntu ARM64, Docker VM | TSan | 186 | 0 | 0 | 33.44 s |
| Ubuntu x86-64, emulated in Docker VM | Debug | 186 | 0 | 0 | 21.09 s |
| Ubuntu x86-64, emulated in Docker VM | Release | 186 | 0 | 0 | 8.26 s |

| Release differential environment | Seed | API calls | Reopens | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 1,000,000 | 5 | 12.7587 s | 233,865,216 |
| Native macOS ARM64 | 84589 | 1,000,000 | 5 | 11.7503 s | 233,701,376 |
| Ubuntu ARM64, Docker VM | 1103 | 1,000,000 | 5 | 14.8137 s | 243,351,552 |
| Ubuntu ARM64, Docker VM | 84589 | 1,000,000 | 5 | 14.7297 s | 242,880,512 |
| Ubuntu x86-64, emulated in Docker VM | 1103 | 1,000,000 | 5 | 13.0333 s | 247,320,576 |
| Ubuntu x86-64, emulated in Docker VM | 84589 | 1,000,000 | 5 | 12.2858 s | 247,201,792 |

The POSIX configurations above are the assessed platforms. Linux x86-64 timing includes emulation overhead. Native Linux x86-64, x86-64 sanitizer presets, and Windows were outside this execution matrix. The root-run CTest matrix on Linux bypasses the mode-based permission assertion. The separate Ubuntu ARM64 run as `nobody` exercised it, together with native macOS. The diagnostic remains a version 1 verifier and summary utility. Stable input, the accepted lazy validation boundary, and CRC's lack of authentication remain material limits.

## Verdict and checkpoint scope

**ACCEPTED.** Every mandatory M2.3 gate passed. No critical or high findings were identified. The three low findings are resolved. The exact checkpoint scope is `CMakeLists.txt`, `README.md`, `docs/m2-3-assessment.md`, `docs/progress.md`, `docs/sst-dump.md`, `tests/CMakeLists.txt`, `tests/integration/sst_dump_test.cc`, and `tools/sst_dump.cc`. The accepted reader, wire format and public API are byte-for-byte unchanged. The utility contains no database publication, adoption, WAL management, MemTable flushing, multi-table reads, compaction, Bloom filters, cache, codecs or repair. M2.4 requires explicit authorization.
