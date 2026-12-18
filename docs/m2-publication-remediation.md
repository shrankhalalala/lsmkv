# M2 publication CI remediation

The original candidate was `5e2d50253ada0a7142268d0025a1b4dea5403a98` on `milestone/m2`. PR #2 targeted `main` at `526b2a37e760e01f078e0d271ef21a4fdc0d0b0d` and contained the nine accepted M2 checkpoints and 81 changed files. [PR #2](https://github.com/shrankhalalala/lsmkv/pull/2)

## Original CI findings and corrections

- **Ubuntu 24.04 ASan+UBSan and TSan.** Clang 18.1.3 with x86-64 libstdc++ 14 stopped before CTest. Both PR logs report missing `std::sort`, `std::count_if`, `std::find_if`, `std::count` and the appropriate `std::find` overload. The remaining errors were template diagnostics from the compiler's suggested `__count_if` path. The test translation unit now explicitly includes `<algorithm>`. A syntax-only build and include trace of the original file with the local Apple Clang 21 SDK confirmed that libc++ reaches `<algorithm>` transitively through `m2_db.h` and the `condition_variable` include chain on that toolchain. [Original PR run 50226819644](https://github.com/shrankhalalala/lsmkv/actions/runs/50226819644) · [ASan+UBSan log](https://github.com/shrankhalalala/lsmkv/actions/runs/50226819644/job/154907208764) · [TSan log](https://github.com/shrankhalalala/lsmkv/actions/runs/50226819644/job/154907208730)
- **macOS 15 TSan.** The PR job showed 20m 01s elapsed, but GitHub's check annotation identifies the configured **15-minute job limit** as the cancellation cause. Configure and build finished in about 5 and 26 seconds. CTest was still active. The supplied screenshot showed 238 of 240 tests completed, including the two seed `1103` M2 differential tests at about 148 seconds each. The final two seed `84589` tests had started. The canceled job's raw log endpoint returned 404. The supplemental run passed all 240 tests in 400.73 seconds, with both M2 differential modes and seeds taking 148.80–159.93 seconds each. Earlier native ARM64 qualification passed the 457-test opt-in TSan suite in 767.20 seconds. The evidence establishes a job-level expiry and supplies no individual CTest timeout or sanitizer diagnosis for the canceled job. [PR macOS TSan job](https://github.com/shrankhalalala/lsmkv/actions/runs/50226819644/job/154907208774) · [GitHub check annotations](https://api.github.com/repos/shrankhalalala/lsmkv/check-runs/154907208774/annotations) · [Original push run 50226730574](https://github.com/shrankhalalala/lsmkv/actions/runs/50226730574) · [Push macOS TSan job](https://github.com/shrankhalalala/lsmkv/actions/runs/50226730574/job/154906917601)

Both original branch-push Ubuntu sanitizer jobs recorded the same ten errors as their PR counterparts. The local Ubuntu ARM64 include trace also reproduced successful syntax checking of the original source. Clang 18 selected libstdc++ 13 headers, where GoogleTest brought in `bits/stl_algo.h` through `<functional>`. [Original push ASan+UBSan log](https://github.com/shrankhalalala/lsmkv/actions/runs/50226730574/job/154906917718) · [Original push TSan log](https://github.com/shrankhalalala/lsmkv/actions/runs/50226730574/job/154906917582)

The workflow raises only macOS 15 TSan from 15 to 40 minutes. The successful push job took 7m 16s and the PR job exhausted its 15-minute execution budget. The new limit allows for that observed variation. GitHub also reported possible macOS ARM64 queue delays, which does not explain the execution-time variance by itself. The seven other jobs retain their 15-minute limits. The CTest presets still run two tests in parallel. The public and private M2 differential tests retain their 240-second individual limits, both seeds, and 10,000 calls each. The timeout edit leaves sanitizer options, build commands, and test registration intact. [GitHub Actions context reference](https://docs.github.com/en/actions/reference/workflows-and-actions/contexts#context-availability)

## Changes and source attribution

| File | Change |
| --- | --- |
| `tests/integration/m2_db_test.cc` | Adds the direct standard-library include. |
| `.github/workflows/ci.yml` | Changes the job limit for the macOS TSan matrix entry. |
| `docs/m2-publication-remediation.md` | Records diagnosis, targeted validation, and the publication gate. |
| `docs/progress.md` | Records the publication corrective checkpoint. |
| `docs/m2-8-assessment.md` | Links to this record while preserving the historical assessment. |

| Compiled inputs | SHA-256 of the sorted file manifest |
| --- | --- |
| Accepted M2.8 | `2e1e7839b640a7541f7a4164557f92ccb486f9eeedac06403e7a3203d5ecf65d` |
| Publication correction | `a63dbc178635d9961fe3a1ae2d94e4e5d87dffa1d198cef5699e9edc37824b5f` |

The established manifest covers 112 paths in the two root CMake files and `include/`, `src/`, `tests/`, and `tools/`. The only changed manifest record is `tests/integration/m2_db_test.cc`. Production compiled inputs, public API, storage formats, durability guarantees, assertions, and test workloads are unchanged.

The 4,570 implementation test passes across ten configurations, 18 million calls, and 312 SSTable verifications belong to the accepted M2.8 digest. Its independent assessment added 517 CTest passes, two public million-call trials, and 52 SSTable verifications on that same digest. The M2.7 exception remains discharged by that accepted evidence. [M2.8 implementation](m2-8-implementation.md) · [M2.8 assessment](m2-8-assessment.md)

## Targeted validation and publication gate

The corrected manifest was verified in isolated native and Ubuntu ARM64 workspaces. These builds use the default CI presets, with opt-in process-crash tests off. Native ARM64 used Apple Clang 21.0.0, CMake 4.3.3, and Ninja 1.13.2. The Ubuntu 24.04 ARM64 Docker guest used Clang 18.1.3, CMake 3.28.3, and Ninja 1.11.1. The local x86-64 guest is emulated and lacks the matching Clang/Ninja toolchain.

Run these commands from the isolated source copy. `repo` is the original checkout holding the cached dependencies. Ubuntu used `repo=/source` inside the guest and the indicated Clang environment for both sanitizer presets.

```sh
# Native ARM64
for preset in debug release asan-ubsan; do
  cmake --preset "$preset" \
    "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$repo/build/debug/_deps/googletest-src" \
    "-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=$repo/build/release/_deps/googlebenchmark-src"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --show-only=json-v1
  ctest --preset "$preset"
done
cmake --preset tsan \
  "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$repo/build/debug/_deps/googletest-src"
cmake --build --preset tsan
ctest --preset tsan --show-only=json-v1
ctest --preset tsan

# Ubuntu ARM64
export CC=clang-18 CXX=clang++-18
for preset in asan-ubsan tsan; do
  cmake --preset "$preset" \
    "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=$repo/build/debug/_deps/googletest-src"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --show-only=json-v1
  ctest --preset "$preset"
done
```

The first native ASan+UBSan run passed 238 tests and timed out on the final two differential tests during a recorded clamshell sleep interval. Native sanitizer validation resumed under `/usr/bin/caffeinate -i` without changing any test or timeout. The original timeout log and host sleep timestamps were retained. CMake reported an unused benchmark-cache override for native Debug and ASan+UBSan. That warning comes from the local configure command, while those presets leave benchmarks off.

| Platform and preset | Build seconds | Passing CTest cases | CTest seconds |
| --- | ---: | ---: | ---: |
| macOS ARM64 Debug | 12.69 | 240 | 40.62 |
| macOS ARM64 Release | 28.35 | 240 | 13.97 |
| macOS ARM64 ASan+UBSan, awake retry | 19.92 | 240 | 104.67 |
| macOS ARM64 TSan | 13.46 | 240 | 278.95 |
| Ubuntu ARM64 ASan+UBSan | 24.28 | 240 | 84.87 |
| Ubuntu ARM64 TSan | 21.32 | 240 | 139.41 |

The six completed runs passed 1,440 tests with zero skips, compiler warnings, or sanitizer findings in the build and test logs. The four native TSan M2 differential cases took 118.28–119.48 seconds each. Ubuntu TSan's outer timer also includes a host suspend interval. The table uses the CTest-reported interval for every suite.

Validation logs and the new manifest are under `build/m2-publication-remediation.RcO0sf/` in the local checkout. All six CTest registration inventories match and include both M2 differential modes for seeds `1103` and `84589`. The workflow passed a local YAML parse and a structural comparison against the original, with the sanitizer job-limit expression as the only difference.

The header and workflow edits preserve engine and test semantics. Requalification is scoped to targeted local runs and all eight jobs on the corrected PR head. The extended qualification matrix and million-call workloads remain attributed to the original digest. The corrected PR checks must finish successfully before merge review. The supplemental push run is recorded separately. Merge and publication require separate authorization, and publication requires green post-merge CI on the exact merge commit.

Physical power-loss durability remains unverified. Native x86-64 is unavailable locally. GitHub's Ubuntu jobs provide native x86-64 coverage. Coherent rollback remains outside the detectable failure model. Ordinary SSTable validation can be lazy, L0 growth is unbounded without compaction, and M1-to-M2 adoption is one-way. M3 and later features remain deferred.
