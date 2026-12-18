# lsmkv

lsmkv is a C++17 embedded key-value store. Applications link it as a library and open a local database directory. The project implements database internals from scratch to make ordering, durability, recovery, and their costs observable.

**The M2.8 implementation connects public `DB::Open` to the M2 engine.** It supports binary keys and values, ordered atomic write batches, concurrent readers, serialized writers, and one process owning a database directory at a time. M2 flushes frozen MemTables to immutable L0 SSTables with a single background worker.

```mermaid
flowchart LR
    W["Put / Delete / Write"] --> P["Validate and prepare under writer mutex"]
    P --> L["Append batch to WAL"]
    L --> C["Settle durable fence if sync is requested"]
    C --> A["Publish active MemTable and sequence"]
    A --> I["Rotate WAL and freeze MemTable at threshold"]
    I --> S["Flush SSTables and publish their manifest edit"]
    G["Get"] --> R["Capture sequence and source view"]
    R --> A & I & S
    O["Open under LOCK"] --> V["Validate root, guard and files, then replay required WALs"]
    V --> A
```

Writes reserve one sequence per mutation and publish the entire batch at once. Synced acknowledgements follow WAL sync and durable settlement of CURRENT and CURRENT.guard. Open validates the selected manifest extent and WAL fences before repair. Normal recovery may discard an invalid native WAL suffix beyond the protected fence. Paranoid recovery rejects that suffix and verifies all referenced SSTable data. An uncertain write failure disables further writes on the handle. Recovery may retain a complete batch from the failed call. [Architecture](docs/architecture.md) · [Binary formats](docs/file_formats.md)

Opening an exact M1 layout with a clean WAL performs a one-way upgrade. M2 preserves the WAL bytes and sequences during adoption. A suspicious legacy suffix is rejected without automatic repair. Keep a verified copy before upgrading a database you may need to open with M1. [Migration and offline repair](docs/m2-storage-spec.md#m1-adoption-and-operator-repair)

## Build and test

Use CMake 3.25+, Ninja, and a C++17 compiler. On macOS, install the Xcode Command Line Tools and run `brew install cmake ninja`. On Ubuntu 24.04, run `sudo apt-get install cmake ninja-build g++`.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Other presets are `release`, `asan-ubsan`, and `tsan`. On Ubuntu, use Clang 18 and its sanitizer runtime for sanitizer presets, as configured in CI. CMake verifies pinned GoogleTest and Google Benchmark archives. The Release preset builds the Google Benchmark library. For offline builds, use trusted unpacked copies via `FETCHCONTENT_SOURCE_DIR_GOOGLETEST` and, for Release, `FETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK`. [Build configuration](CMakeLists.txt)

Use `build/debug/sst_dump --verify FILE` to verify a standalone SSTable and view its summary. [SSTable verification guide](docs/sst-dump.md)

The ordinary build runs unit, integration, reference-model, and seeded differential tests, including the activated public API and historical M1 regressions. Set `LSMKV_ENABLE_CRASH_TESTS=ON` in a separate build to include the process and persistence-model suites. [Qualification commands](docs/m2-8-implementation.md#qualification-commands)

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

- M2 requires a positive `write_buffer_size`, a `block_size` between 1 byte and 4 MiB, and a `block_restart_interval` between 1 and 65535. Block settings apply to new SSTables. Snapshots remain unsupported. Gets always verify accessed table blocks, and cache hints are advisory.
- A custom Env must stay alive through DB destruction, support concurrent operations on separate handles and the namespace, and keep database paths anchored while the DB holds LOCK. Finish application calls before destroying the handle. Destruction joins the worker. Use `sync=true` for writes that require a durable acknowledgement.
- Ordinary Open can validate SSTable data lazily. Paranoid Open, Open with numbered data-file cleanup, and `sst_dump --verify` perform full table verification.
- Physical power-loss durability remains unverified. Coherent rollback of both root records and their dependencies requires external evidence. L0 disk growth is unbounded without compaction.
- The M2.8 qualification report records source identities and distinguishes public M2 workloads from historical M1. [M2.8 implementation and qualification](docs/m2-8-implementation.md)

## Documentation

- [M1 acceptance report](docs/m1-acceptance-report.md) · [Reliability testing guide](docs/m1-reliability-testing-guide.md)
- [Specification](PROJECT_A_LSM_KV_SPEC.md) · [Architecture](docs/architecture.md) · [Design decisions](docs/design.md) · [Binary formats](docs/file_formats.md)
- [Development progress and M2 plan](docs/progress.md) · [Benchmark methodology](docs/benchmarks.md)
- Learning guides for [foundations](docs/m1-foundations-guide.md), [arena and internal keys](docs/m1-arena-internal-keys-guide.md), [skip list and MemTable](docs/m1-skiplist-memtable-guide.md), [batches and WAL](docs/m1-writebatch-wal-guide.md), and [DB integration](docs/m1-database-integration-guide.md).
