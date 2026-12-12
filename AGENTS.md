# Repository Guidelines

## Scope and specification

Read [PROJECT_A_LSM_KV_SPEC.md](PROJECT_A_LSM_KV_SPEC.md) and [development progress](docs/progress.md) before editing. Work only on the milestone the user authorizes. Keep the specification intact. Record ambiguities, tradeoffs, and invariants in [design decisions](docs/design.md) and raise any change to the specification for approval. Update [binary file formats](docs/file_formats.md) alongside changes to an on-disk format. Keep engine code independent of LevelDB, RocksDB, LMDB, SQLite, and other storage engines. External benchmark baselines run as separate programs. Commit or push only when the user asks.

## Build, test, and development commands

Use C++17 and the target-based CMake/Ninja build. Run `cmake --preset debug`, `cmake --build --preset debug`, and `ctest --preset debug` from the repository root. To run only the infrastructure test, use `ctest --preset debug -R BuildSmokeTest`. For an optimized build with Google Benchmark enabled, substitute `release` for `debug`. Run the same sequence with `asan-ubsan` and `tsan` in separate build directories. Link project-owned compiled targets privately to `lsmkv_build_options` to apply warnings and instrumentation. Use `clang-format` with the checked-in Google style and C++17 settings.

## Implementation and testing

Keep public headers in `include/lsmkv` and implementation details in the corresponding `src` subsystem. Preserve bytewise key ordering and internal sequence ordering from the specification. Prefer explicit ownership and annotate the lifetime, synchronization, and persistence invariants where they are enforced.

Write GoogleTest coverage alongside each component. Put component tests in `tests/unit` and DB-facing, differential, and crash tests in their respective directories. Make randomized tests reproducible with recorded seeds. Keep tests and benchmarks within the M2 memory budget in the specification. Record the exact commands and actual outcomes in milestone reports. Record benchmark methodology and measured results in [benchmarks](docs/benchmarks.md).
