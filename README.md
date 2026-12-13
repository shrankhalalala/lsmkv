# lsmkv

lsmkv is a C++17 project to build an embedded, persistent, ordered LSM-tree key-value storage engine. M1.0 documents the engine contracts, and M1.1 provides Slice, Status, bounded binary encoding, and CRC32C. M1.2 adds a block arena, versioned internal keys, and checked sequence reservation. M1.3 adds the concurrent skip list and versioned MemTable. M1.4 adds WriteBatch, the filesystem abstraction, and standalone WAL writing and recovery. M1.5 exposes `DB::Open`, `Put`, `Delete`, `Write`, and `Get` with a single WAL and a versioned in-memory table.

## Build and test

You need CMake 3.25 or newer, Ninja, and a C++17 toolchain (Apple Clang on macOS, GCC or Clang on Linux). On macOS, install the Xcode Command Line Tools if needed with `xcode-select --install` and install the build tools with `brew install cmake ninja`. On Ubuntu 24.04, install them with `sudo apt-get install cmake ninja-build g++`.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

The first configure for each preset downloads the enabled Google dependencies and checks their SHA-256 digests. For an offline configure, point CMake at trusted, locally unpacked copies of the pinned sources. Pass `-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest-1.17.0` and, when benchmarks are enabled, `-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=/absolute/path/to/benchmark-1.9.4`. CMake uses these sources directly, so verify their archives against the digests in [CMakeLists.txt](CMakeLists.txt) before unpacking.

| Preset | Configuration |
| --- | --- |
| `debug` | Debug with GoogleTest |
| `release` | Release with GoogleTest and Google Benchmark |
| `asan-ubsan` | Debug with AddressSanitizer and UndefinedBehaviorSanitizer |
| `tsan` | Debug with ThreadSanitizer |

Use the same three commands with the desired preset. Each preset has a separate directory under `build/`, and the build presets default to two parallel jobs. For custom configurations, set `CMAKE_BUILD_TYPE`, `BUILD_TESTING`, `LSMKV_BUILD_BENCHMARKS`, and the individual `LSMKV_ENABLE_ASAN`, `LSMKV_ENABLE_UBSAN`, and `LSMKV_ENABLE_TSAN` options as needed. ASan and TSan require separate builds. The Release preset builds Google Benchmark as a library. Workloads and the benchmark runner come in later milestones.

## Database usage

Use the `lsmkv::lsmkv` CMake target and include `lsmkv/db.h`. M1 stores `LOCK` and `000001.log` in a dedicated directory. The default creates the database when missing. Pass `WriteOptions{true}` to require strong WAL sync before a successful write returns. Each Get returns an owned string and observes one committed sequence.

M1 retains every version and tombstone in RAM and replays the complete WAL on open. SSTables, flush, log rotation, snapshots, iterators, and compaction are scheduled for later phases. [Compilable usage example](docs/m1-database-integration-guide.md#minimal-usage)

## Documentation

- [Project specification](PROJECT_A_LSM_KV_SPEC.md)
- [Architecture](docs/architecture.md), including the implemented M1 read, write, and recovery paths
- [Design decisions and specification review](docs/design.md)
- [Binary file formats](docs/file_formats.md)
- [Benchmark methodology and results](docs/benchmarks.md)
- [Development progress](docs/progress.md)
- [M1.1 technical learning guide](docs/m1-foundations-guide.md)
- [M1.2 arena and internal keys learning guide](docs/m1-arena-internal-keys-guide.md)
- [M1.3 skip list and MemTable learning guide](docs/m1-skiplist-memtable-guide.md)
- [M1.4 WriteBatch and WAL learning guide](docs/m1-writebatch-wal-guide.md)
- [M1.5 Database integration learning guide](docs/m1-database-integration-guide.md)
