# lsmkv

lsmkv is a C++17 embedded key-value store. Applications link it as a library and open a local database directory. The project implements database internals from scratch to make ordering, durability, recovery, and their costs observable.

**M1 provides persistent, WAL-backed storage with an ordered, versioned MemTable.** It supports binary keys and values, ordered atomic write batches, concurrent readers, serialized writers, and one process owning a database directory at a time.

```mermaid
flowchart LR
    W["Put / Delete / Write"] --> P["Validate and prepare under writer mutex"]
    P --> L["Append to WAL and sync if requested"]
    L --> M["Link prepared MemTable entries"]
    M --> C["Publish committed sequence"]
    G["Get"] --> R["Capture committed sequence"]
    C --> R
    R --> V["Read newest visible version"]
    O["Open under LOCK"] --> A["Validate and replay 000001.log"]
    A --> M
```

Writes reserve a sequence per mutation. The writer logs the whole batch before linking prepared entries and advances the committed sequence once. Each read captures one sequence. Open replays the single WAL into private state, and normal recovery can repair a structurally incomplete EOF tail. Both recovery modes reject complete corrupt records. A failed append or required sync disables writes until reopen, which can recover a complete record from the failed call. [Architecture](docs/architecture.md) · [Binary formats](docs/file_formats.md)

## Build and test

Use CMake 3.25+, Ninja, and a C++17 compiler. On macOS, install the Xcode Command Line Tools and run `brew install cmake ninja`. On Ubuntu 24.04, run `sudo apt-get install cmake ninja-build g++`.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Other presets are `release`, `asan-ubsan`, and `tsan`. On Ubuntu, use Clang 18 and its sanitizer runtime for sanitizer presets, as configured in CI. CMake verifies pinned GoogleTest and Google Benchmark archives. The Release preset builds the Google Benchmark library. For offline builds, use trusted unpacked copies via `FETCHCONTENT_SOURCE_DIR_GOOGLETEST` and, for Release, `FETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK`. [Build configuration](CMakeLists.txt)

Use `build/debug/sst_dump --verify FILE` to verify a standalone SSTable and view its summary. [SSTable verification guide](docs/sst-dump.md)

The ordinary build runs unit, integration, reference-model, and seeded differential tests. Process-crash testing uses a separate build with `LSMKV_ENABLE_CRASH_TESTS=ON`. Default builds and ordinary CI exclude it. [Reproduction commands](docs/m1-acceptance-report.md#m164--process-crash-runtime-verification)

## Public API example

Include `lsmkv/db.h` and link the `lsmkv::lsmkv` CMake target. Pass a fresh, dedicated database path. The scope releases the DB handle before reopening with creation disabled.

```cpp
#include <iostream>
#include <memory>
#include <string>

#include "lsmkv/db.h"

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: example DATABASE_DIRECTORY\n";
    return 2;
  }
  const auto check = [](const lsmkv::Status& status) {
    if (status.ok()) return true;
    std::cerr << status.ToString() << '\n';
    return false;
  };
  const lsmkv::WriteOptions durable{true};
  const lsmkv::Slice greeting("greeting");
  const lsmkv::Slice counter("counter");
  const lsmkv::Slice obsolete("obsolete");
  {
    lsmkv::Options create;
    create.error_if_exists = true;
    std::unique_ptr<lsmkv::DB> db;
    if (!check(lsmkv::DB::Open(create, argv[1], &db))) return 1;
    if (!check(db->Put(durable, obsolete, lsmkv::Slice("old")))) return 1;

    lsmkv::WriteBatch batch;
    batch.Put(greeting, lsmkv::Slice("hello"));
    batch.Put(counter, lsmkv::Slice("1"));
    if (!check(db->Write(durable, &batch))) return 1;
    if (!check(db->Delete(durable, obsolete))) return 1;

    std::string value;
    if (!check(db->Get({}, greeting, &value))) return 1;
    if (value != "hello") {
      std::cerr << "unexpected live greeting\n";
      return 1;
    }
  }

  lsmkv::Options reopen;
  reopen.create_if_missing = false;
  std::unique_ptr<lsmkv::DB> recovered;
  if (!check(lsmkv::DB::Open(reopen, argv[1], &recovered))) return 1;
  std::string greeting_value;
  std::string counter_value;
  if (!check(recovered->Get({}, greeting, &greeting_value))) return 1;
  if (!check(recovered->Get({}, counter, &counter_value))) return 1;
  std::string deleted_value = "unchanged";
  const auto deleted = recovered->Get({}, obsolete, &deleted_value);
  if (!deleted.IsNotFound()) {
    std::cerr << "expected NotFound, got " << deleted.ToString() << '\n';
    return 1;
  }
  if (greeting_value != "hello" || counter_value != "1" ||
      deleted_value != "unchanged") {
    std::cerr << "unexpected recovered state\n";
    return 1;
  }
  std::cout << "Recovered greeting=" << greeting_value
            << ", counter=" << counter_value << ", obsolete=NotFound\n";
}
```

## Verification and limits

- The acceptance matrix recorded **126 ordinary tests and 17 process-crash scenarios**, with **1,287 successful executions** across nine configurations and no reported sanitizer findings.
- Four Release runs passed one million generated operations each against an independent model. Generated writes used `sync=false`. These are correctness workloads.
- Process-crash tests verify recovery after terminating the database process. Physical power-loss durability remains unverified. A strong sync request returns an error if the required platform sync cannot be established.

M1 keeps every version and tombstone in RAM, grows one WAL, and scans that WAL on reopen. Memory and disk space constrain usable database size. The `write_buffer_size` option does not trigger a flush in M1. M2 adds persistent SSTables, flush, and file-set metadata. Later milestones add compaction, snapshots, iterators, Bloom filters, caches, and performance work.

## Documentation

- [M1 acceptance report](docs/m1-acceptance-report.md) · [Reliability testing guide](docs/m1-reliability-testing-guide.md)
- [Specification](PROJECT_A_LSM_KV_SPEC.md) · [Architecture](docs/architecture.md) · [Design decisions](docs/design.md) · [Binary formats](docs/file_formats.md)
- [Development progress and M2 plan](docs/progress.md) · [Benchmark methodology](docs/benchmarks.md)
- Learning guides for [foundations](docs/m1-foundations-guide.md), [arena and internal keys](docs/m1-arena-internal-keys-guide.md), [skip list and MemTable](docs/m1-skiplist-memtable-guide.md), [batches and WAL](docs/m1-writebatch-wal-guide.md), and [DB integration](docs/m1-database-integration-guide.md).
