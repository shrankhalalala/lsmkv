# M2.1 · Independent data block assessment

**Verdict — ACCEPTED.** Every mandatory M2.1 gate passed in independent verification. All three findings were resolved with targeted changes and regression coverage. The phase is eligible for its local checkpoint. M2.2 awaits separate authorization.

## Baseline and scope

Reviewed the complete uncommitted M2.1 diff, including untracked sources and tests, against accepted checkpoint `0fc929be8d25ecac0e4edab2afc6e34a100a8b1d` on `milestone/m2`. Its parent and the peeled published `m1` tag both resolve to `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d`. The local author is Shrankhala Singh <167643210+shrankhalalala@users.noreply.github.com>. M0 and M1 tag objects and the existing stash retain their original IDs. The accepted architecture, original project specification, public headers, existing M1 production sources, and M1 test bodies match the checkpoint. Build changes only register the new production and test sources.

Audited the accepted [M2.1 gates](m2-storage-spec.md#implementation-dependency-graph-and-acceptance), [payload and trailer formats](file_formats.md#sstable-v1-layout), [architecture findings](m2-architecture-review.md), and [implementation evidence](progress.md#m21--data-block-codec-and-restart-seeks). Read the builder, reader, cursor and format codecs, the 13 incoming tests, and the M1 internal-key, integer, CRC32C, Slice and Status utilities. Checked the incoming CTest logs and identified them as prior evidence. The executions below are a new review matrix. Standalone handle and trailer codecs are part of M2.1. File geometry, index blocks and SSTable framing remain M2.2 work.

## Findings and corrections

### M2.1R-01 · MEDIUM · Moved cursor reported a stale position

- **Location and invariant.** [BlockCursor interface](../src/table/block.h#L30) and [move implementation](../src/table/block.cc#L148). Valid means the cursor owns a complete reconstructed key and names its corresponding value.
- **Reproduction and consequence.** Open a binary history block, advance, then move-construct another cursor. Move-assign it again. Both moved-from cursors still reported Valid before the fix, even when their key strings had been moved away. Reading the source could return an empty or mismatched key, and Next could reject an otherwise valid compressed entry.
- **Root cause and correction.** Implicit member moves preserved the source's scalar position and borrowed value. Explicit moves transfer the position and clear the source's position while leaving it associated with the same immutable block. Cursors are move-only. Previously returned views expire on movement, assignment or destruction.
- **Regression and disposition.** [Moved-cursor test](../tests/unit/block_test.cc#L418) reproduced both failures before remediation. It now verifies destination key and value, unpositioned sources, source repositioning and independence from the lifetime of the Block wrapper when the payload remains live. **Resolved.**

### M2.1R-02 · MEDIUM · Long compressed histories amplified validation and seek work

- **Location and invariant.** [Payload validation](../src/table/block.cc#L98) and [restart interval scan](../src/table/block.cc#L240). Valid maximum-size keys and restart spans must be supported without repeating work proportional to a reconstructed user key for each tiny suffix.
- **Reproduction and consequence.** The independent 1,834,994-byte test block contains 131,070 versions of one 65,536-byte binary user key in two full restart intervals. Before remediation Open copied and compared the repeated prefix for each entry, and Seek compared it on each local step. One validation walked about 8 GiB of repeated user-key prefix in addition to any seeks. Full-size blocks could amplify a small amount of persisted data into much more CPU and memory traffic.
- **Root cause and correction.** Open reconstructed into alternating full-key buffers. It now retains the previous key, validates and compares suffixes after omitting a prefix known to be equal, and updates the key in place. Both comparator operands retain their entire internal-key trailer. Seek tracks how much of the target user prefix has been proved equal and retains only what the next entry actually shares. The original M1 comparator still decides order. Binary search compares full restart keys, whose complete bytes are already in the payload. No format or limit change was required.
- **Regressions and disposition.** [Dense history](../tests/unit/block_test.cc#L463) checks seven lower-bound queries around restart, sequence and tombstone boundaries against an independent descending sequence vector. [Shared-prefix boundary fixture](../tests/unit/block_test.cc#L447) checks a raw shared prefix extending into the preceding key's trailer. The same dense test took 769 ms before remediation and 29 ms afterward in individual native Release runs. These are reproduction timings and impose no test threshold. **Resolved.**

### M2.1R-03 · LOW · Unbraced test assertion triggered a GCC diagnostic

- **Location and invariant.** [Mutation test](../tests/unit/block_test.cc#L598). The tombstone assertion must remain scoped to tombstones and compile clearly under the repository warning flags.
- **Reproduction and consequence.** Both Linux Debug builds passed before remediation but GCC reported `-Wdangling-else` when expanding `EXPECT_TRUE` under an unbraced condition. The macro introduces a conditional and makes the surrounding control flow ambiguous to the compiler.
- **Correction and regression.** Brace the tombstone branch. Rebuild both GCC configurations and run the same mutation assertions. **Resolved.**

No critical or high-severity findings were found. Confirmed fixes stay in M2.1 and preserve its accepted wire representation.

## Acceptance matrix

| Accepted requirement | Implementation evidence | Independent verification | Result and limitation |
| --- | --- | --- | --- |
| Bounded BlockBuilder and Block with valid restart-based data payloads | [Add and Finish](../src/table/block_builder.cc), [Open and entry decode](../src/table/block.cc) | Traced integer checks and output preservation. Exact 65 MiB payload, max key and 64 MiB value, excess cap, and empty/repeated Finish ran in the final matrix. | Pass. Empty payloads are invalid, and the builder is single-use. |
| Independently derived golden bytes and canonical endian encodings | Fixed32 restart offsets and count, canonical Varint32 entry header, longest-prefix writer using the existing coding library | Separate bitwise Python CRC and byte parser verified the 19-byte minimum, four-entry binary history with restart 26, and raw and unsupported trailer CRCs. C++ fixtures cover 127/128 and the long shared varint. | Pass. M2.1 emits raw data payloads. |
| Binary keys and values, dense same-user history, empty values and tombstones | M1 ParseInternalKey and comparator before accepting entries, tombstone payload validation | Golden binary fixtures, min/max sequence tests, duplicate/out-of-order rejection, and independently encoded dense stress block. | Pass. Versions and deletes remain distinct. |
| Lower-bound seek and ordered traversal against a sorted reference | Last restart ≤ target followed by monotonic traversal, including the first entry of the next interval when needed | Repeated golden seeks, variable spacing, targets around restart and version boundaries, and 9,216 vector-oracle queries. The new dense fixture adds seven queries and the mixed user/trailer fixture adds two. | Pass. Lookup scratch belongs to the cursor. |
| Malformed offsets, counts, excessive gaps, arithmetic, noncanonical or truncated fields | Validate the count before multiplying, use bounded differences, require restart positions at exact entry starts, validate every reconstructed key and full consumption before constructing cursors | Thirty explicit malformed fixtures, all 19 prefix cuts of the minimum block, invalid 65,536-entry spans both inside and at EOF, and 768 bounded mutations. | Pass. A structurally valid alternate payload can pass Open. An attached checksum distinguishes corrupted bytes. |
| Standalone handle and trailer codecs, corruption and unsupported fields | [Handle and trailer code](../src/table/block_format.cc) | Independent golden CRCs, checksum/type order, malformed and truncated encodings, absent sentinel, UINT64_MAX field round trips, and unchanged outputs on decode failure. | Pass. A caller checks file extents before following a decoded handle. |
| Error and ownership boundaries | Status distinctions, atomic output replacement on success and explicit cursor move lifecycle | Invalid input leaves earlier builder entries usable. Failed Open leaves its old block usable. Tests exercise rejected handle inputs, cursor moves and cursor survival past wrapper destruction. Address/undefined and thread sanitizer gates apply. | Pass. Callers retain immutable backing storage, and no result extends that lifetime. |

The seeded suite uses 1103, 84589 and 0x67B2. It executes 72 datasets with 96 entries and 128 seeks each, across six restart intervals. That is 6,912 inserted and independently traversed entries and 9,216 reference seeks per full configuration. The separate mutation suite runs 384 deterministic single-bit flips against the original trailer and 384 truncations, and checks the contents and strict order of structurally valid mutated payloads. Three focused tests were added to the 13 incoming cases. The builders, readers and cursor tests remain private to the storage layer.

## Verification commands

Native runs used macOS ARM64 27.2.1, Apple Clang 21.0.0, CMake 4.3.3 and Ninja 1.13.2. From the repository root, with pinned dependencies available in the previous build directories and Ninja on PATH:

```sh
for preset in debug release asan-ubsan tsan; do
  args=(-DLSMKV_ENABLE_CRASH_TESTS=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="$PWD/build/debug/_deps/googletest-src")
  if [ "$preset" = release ]; then
    args+=(-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="$PWD/build/release/_deps/googlebenchmark-src")
  fi
  cmake --preset "$preset" "${args[@]}" > "build/$preset/m21-final-configure.log" 2>&1
  cmake --build --preset "$preset" > "build/$preset/m21-final-build.log" 2>&1
  ctest --preset "$preset" -j1 > "build/$preset/m21-final-ctest.log" 2>&1
done
for seed in 1103 84589; do
  build/release/tests/lsmkv_differential --tier 1m --seed "$seed" > "build/release/m21-final-million-$seed.log" 2>&1
done
clang-format --dry-run --Werror src/table/block*.h src/table/block*.cc tests/unit/block_test.cc
for source in src/table/block.cc src/table/block_builder.cc src/table/block_format.cc; do
  xcrun clang++ --analyze -std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Iinclude -Isrc "$source" -o "build/debug/m21-review-$(basename "$source" .cc).plist"
done
git diff --check
```

The Linux runs used the existing `lsmkv-m16-arm64` and `lsmkv-m16-amd64` Docker Desktop containers with read-only `/source`, two CPUs and 2 GiB RAM each. Both are Ubuntu 24.04.5 with CMake 3.28.3, Ninja 1.11.1 and GCC 13.3.0. ARM64 sanitizers use Ubuntu Clang 18.1.3. x86-64 is emulated. Each container used a new isolated source copy. After the GCC warning fix, only the changed test source was recopied. Build inputs were compared to the read-only source before and after the runs.

Run the following in `docker exec lsmkv-m16-arm64 bash -ec '<script>' bash debug release asan-ubsan tsan` or `docker exec lsmkv-m16-amd64 bash -ec '<script>' bash debug release`. The fresh copy uses the first four lines. For the final rerun, reuse that directory and copy `/source/tests/unit/block_test.cc` to `tests/unit/block_test.cc` before the initial comparison.

```bash
set -eu
workspace=$(mktemp -d /tmp/lsmkv-m21-review.XXXXXX)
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

## Final independent results

Each final configuration executed 159 cases, comprising 126 ordinary M1 tests, 17 opt-in M1 process-crash tests and 16 M2.1 tests. All 1,590 executions passed, with zero failures, skips, or reported sanitizer findings. Final builds emitted no warnings. A static analyzer run reported zero diagnostics across the three M2.1 production translation units.

| Environment | Preset | Passed | Failed | Skipped | CTest wall time |
| --- | --- | ---: | ---: | ---: | ---: |
| Native macOS ARM64 | Debug | 159 | 0 | 0 | 7.06 s |
| Native macOS ARM64 | Release | 159 | 0 | 0 | 2.20 s |
| Native macOS ARM64 | ASan + UBSan | 159 | 0 | 0 | 19.75 s |
| Native macOS ARM64 | TSan | 159 | 0 | 0 | 46.78 s |
| Ubuntu ARM64, Docker VM | Debug | 159 | 0 | 0 | 2.98 s |
| Ubuntu ARM64, Docker VM | Release | 159 | 0 | 0 | 0.79 s |
| Ubuntu ARM64, Docker VM | ASan + UBSan | 159 | 0 | 0 | 12.37 s |
| Ubuntu ARM64, Docker VM | TSan | 159 | 0 | 0 | 25.32 s |
| Ubuntu x86-64, emulated in Docker VM | Debug | 159 | 0 | 0 | 15.13 s |
| Ubuntu x86-64, emulated in Docker VM | Release | 159 | 0 | 0 | 7.19 s |

Six additional Release differential runs, one per seed per environment, each passed 1,000,000 generated M1 API calls and five reopens.

| Environment | Seed | Elapsed | Peak RSS bytes |
| --- | ---: | ---: | ---: |
| Native macOS ARM64 | 1103 | 10.2571 s | 233,996,288 |
| Native macOS ARM64 | 84589 | 10.3764 s | 233,734,144 |
| Ubuntu ARM64, Docker VM | 1103 | 13.2462 s | 243,331,072 |
| Ubuntu ARM64, Docker VM | 84589 | 11.4381 s | 243,073,024 |
| Ubuntu x86-64, emulated in Docker VM | 1103 | 15.0447 s | 247,320,576 |
| Ubuntu x86-64, emulated in Docker VM | 84589 | 13.6797 s | 247,066,624 |

Separate macOS high-water checks ran the exact-cap test under ASan+UBSan and TSan, with 262,291,456 and 281,640,960 bytes peak RSS respectively. They use `resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss` immediately after running `build/$preset/tests/lsmkv_unit_tests --gtest_filter=DataBlockTest.MaximumKeyValueAndExactBlockCap` from a fresh Python process for each preset. This confirms the case stays within the project's test budget. Native Linux x86-64 and emulated x86-64 sanitizer presets were not exercised. The established x86-64 container has GCC and lacks the Clang 18 setup used for ARM64 sanitizer qualification. Neither is an M2.1 acceptance gate. Supported release qualification remains assigned to M2.8.

## Checkpoint scope

The checkpoint covers the six private block/codec source and header files, one new unit-test file, two CMake source-list additions, design and wire-format notes, the progress entry, and this assessment. The accepted M2.0 wire rules and API remain intact. The accepted block path remains standalone, with file placement, index geometry and table I/O assigned to M2.2. Existing publication and physical power-loss limitations remain part of the M2.0 specification.
