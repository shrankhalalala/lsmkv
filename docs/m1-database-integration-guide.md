# M1.5 learning guide · Integrating the database

The M1 database combines an ordered, versioned in-memory table with a persistent write-ahead log. It runs inside the caller's process and exposes a small synchronous C++ API. The operating system supplies filesystem and lock primitives. M1 keeps the entire history in memory and replays one log. Later levels will add sorted files, flush, compaction, and managed versions. [Architecture diagrams](architecture.md) · [Design decisions](design.md#17-ownership-and-durable-initialization)

## 1. Open, initialize, and own the database

`DB::Open` calls `DBImpl::OpenDB`. That function checks the output pointer, path, and Env, constructs a unique candidate DB, and moves it to the caller only after initialization succeeds. `DBImpl` owns the lock, WAL writer, MemTable and arena, writer mutex, and atomic watermark. Member declaration order makes destruction close the WAL before releasing the lock. The caller finishes all operations before destroying the unique owner. The only public close path is destruction, so explicit sync errors are reported at the operation that requested durability.

`LocateDirectory` reads the namespace and can create a missing directory. `DBImpl::Open` acquires the persistent LOCK and reclassifies the directory. A preliminary empty listing cannot confer permission to initialize after a different process creates LOCK. The Env reports whether this particular lock acquisition created the inode. A new WAL uses exclusive creation, then syncs the WAL, directory and parent. Existing Open revalidates namespace durability and acquires a writer only through recovery. Adding a temporary initialization marker could help distinguish more interrupted states, with a new format and extra namespace ordering. The two-file layout instead fails closed when the directory is ambiguous. Tests cover creation flags, a competing lock creation, same-process duplicate opens, process contention, every initialization stage, and output preservation. [Public API](../include/lsmkv/db.h) · [Open implementation](../src/db/db_impl.cc) · [DB tests](../tests/integration/db_test.cc)

## 2. Recover into private state

The candidate's `LogRecovery::Reopen` receives a lambda that prepares and links each validated batch into the candidate's private table. The callback borrows the decoded WAL payload only for the duration of the call. The table copies each bounded record into its arena. Recovery can release one logical payload before reading the next. After the overall scan, recovery repairs a structurally incomplete tail in normal mode, syncs the file, and creates a writer at the verified append position. Open restores the last recovered sequence after those steps.

Applying a complete batch to private memory is safe even when a later record is corrupt. Publishing the DB pointer early would expose a partial history. Another implementation could stage the whole WAL in memory and then apply all records. Streaming keeps the extra decode memory bounded by one logical batch. A failure preparing the second batch preserves the file even when the final suffix would be repairable. The corruption and I/O tests exercise late rejection, paranoid recovery, repair, lock release, and a new append after recovery. [Recovery primitive](../src/wal/log_recovery.cc) · [Recovery integration tests](../tests/integration/db_test.cc)

## 3. Prepare before writing the WAL

`DBImpl::Write` acquires the writer mutex, checks the batch and write-disabled state, and fast-paths a healthy empty batch. `ReserveSequenceRange` uses checked arithmetic to assign an ordered sequence to each operation without changing the watermark. Write encodes a logical payload and validates its decoded representation before preparing the MemTable. A repeated user key receives a different internal key for each operation.

`MemTable::PrepareBatch` reserves a pointer vector, copies record bytes to the arena, validates duplicates against the current list, and calls `PrepareNode`. The node chooses a height and initializes the real atomic link array. Each node retains views into the arena. Destroying the original batch or encoded string leaves its data intact. Validating duplicates across this batch follows from its distinct sequences. Mutex ownership keeps this check valid until publication.

An allocating insertion after WAL success could leave a durable batch that the current process could not install. Staging trades a little extra pointer storage and pre-append work for a non-failing publication path. Abandoned records and nodes can remain unreachable inside the arena until table teardown. The tests inject failures in bookkeeping, an encoded-payload failure seam, record preparation, and node preparation after two successful operations in the same batch. They check the unchanged WAL, watermark, and visible keys, then reuse the DB for a successful write. [Write path](../src/db/db_impl.cc) · [MemTable preparation](../src/memtable/memtable.cc)

## 4. Persist, link, and publish

`DBImpl::Write` arms its failure latch before calling the WAL. It appends the complete logical payload, then syncs for `WriteOptions{true}`. With sync disabled, bytes may remain dirty in the kernel page cache when success returns. With sync enabled, the file must reach the approved Linux or macOS synchronization boundary. Namespace sync was established during Open. An error can leave no bytes, a partial record, or a complete record. The live DB keeps its old watermark and disables writes. Reopen can recover a complete record from a failed call. An application that needs exactly-once retries must add an explicit operation identity or another appropriate protocol.

After WAL success, `PublishPreparedBatch` recomputes the current predecessors and links each prepared node. A previous node in the same batch might have changed the optimal predecessor. Search uses fixed stack storage, immutable keys, and atomic loads. Publication performs atomic stores and scalar updates, clears the pointer vector, then releases the committed watermark. The production path has no configured observers. The instrumented test path uses private noexcept hooks. The actual write linearization point is:

```cpp
committed_.store(range.last, std::memory_order_release);
```

Linking level zero makes a node physically reachable. The final committed store makes the whole batch logically visible and precedes the success response. A writer mutex alone would serialize updates but would not prevent a reader that skips that mutex from seeing half of a batch. Using a single version boundary avoids that problem. The WAL error tests exercise missing, torn, and complete uncertain records. The prepared-node test releases the encoded bytes before linking, verifies unchanged arena capacity during publication, and checks exact sequence boundaries. [Skip-list publication](../src/memtable/skiplist.h) · [MemTable tests](../tests/unit/memtable_test.cc)

## 5. Read at one committed sequence

`DB::Get` validates its output pointer and key size, rejects unsupported explicit read requests, and calls `GetAt` with one acquire-loaded sequence. `MemTable::Get` seeks the first internal key for that user at or below the captured sequence. Retaining historical entries lets a reader finish even when a writer has inserted newer nodes. The seek itself can allocate its constructed key before traversal. The public copy can also allocate, and output changes only after the value has been copied. A matching deletion returns `NotFound`, as does a miss. A present empty string remains a successful result.

The released watermark orders the complete preceding node publications with readers that observe it. Readers using the old value filter any new sequences, regardless of which links they can already traverse. A read can linearize at its watermark capture. Multiple Get calls can observe different captured sequences. Giving public callers a multi-key read view would require explicit snapshot lifetime support. The tests check overwrite order, binary bytes, deletion of a missing key, reinsertion, output preservation, and value ownership after update. [Read implementation](../src/db/db_impl.cc) · [Versioned seek](../src/memtable/memtable.cc)

## 6. Test the publication boundary

`CapturedWatermarkHidesEachPartialPublication` pauses the writer at preparation, before append and sync, after each link, and before the committed store. A reader thread queries an overwrite and an insertion using one captured old sequence at every stop. A separate test probe at a future sequence confirms that a physically reachable partial state already exists. A new capture after the release store sees the final tombstone and the new value. Checking the first and second public Gets independently would allow each to capture a different sequence and would not establish this property.

The concurrent workload releases readers and writers together, waits for readers to observe the run, and then replays the WAL. Its reference checks each writer's independent operation stream in the order observed on disk and checks the final shared values. The TSan repetitions exercise actual schedules. They do not establish correctness for every possible interleaving. Process-only crash tests, larger differential testing, and resource studies are M1.6 tasks. [Concurrent DB tests](../tests/integration/db_test.cc)

## Minimal usage

Compile this example against the public headers and the `lsmkv::lsmkv` target. Pass a dedicated directory the process can create or reopen. The example's initial batch overwrites both sample keys on each invocation.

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
  auto checked = [](const lsmkv::Status& status) {
    if (status.ok()) return true;
    std::cerr << status.ToString() << '\n';
    return false;
  };
  std::unique_ptr<lsmkv::DB> db;
  if (!checked(lsmkv::DB::Open({}, argv[1], &db))) return 1;

  lsmkv::WriteBatch batch;
  batch.Put(lsmkv::Slice("greeting"), lsmkv::Slice("hello"));
  batch.Put(lsmkv::Slice("counter"), lsmkv::Slice("1"));
  if (!checked(db->Write({true}, &batch))) return 1;

  std::string value;
  if (!checked(db->Get({}, lsmkv::Slice("greeting"), &value))) return 1;
  std::cout << value << '\n';
  if (!checked(db->Delete({true}, lsmkv::Slice("counter")))) return 1;
}
```

## Interview questions and answers

1. **What makes this an embedded database?** The caller links a library and opens local files within its own process.
2. **Why use a private implementation?** Public types express supported behavior while synchronization, file layout, and MemTable types stay internal.
3. **What owns the WAL?** The DB owns a writer that owns its append handle. The database lock lives until after that handle closes.
4. **Why reopen the WAL in append mode?** The existing bytes contain prior updates and the next fragment must start after a validated offset.
5. **Why is directory sync necessary?** File sync persists the inode contents. Directory sync establishes that the name used to reopen those contents is durable.
6. **Why leave LOCK on disk after shutdown?** Participants must resolve the same name to the same inode. Unlinking can enable independent locks on two objects.
7. **Why recheck the directory while holding LOCK?** A cooperating process could change the namespace between listing it and obtaining ownership.
8. **How does an attempted open preserve its output?** It owns a separate candidate and assigns the output pointer only after complete initialization or recovery.
9. **Why keep recovery state private?** A later corrupt record or failure can invalidate the whole attempt after earlier complete batches have already replayed.
10. **Why does sequence zero have no stored entry?** It is the initial empty watermark and supplies a valid read boundary before any operation.
11. **How does sequence reservation avoid overflow?** It checks the requested count against the remaining representable range before addition.
12. **Can one batch modify the same key multiple times?** Yes. Each operation receives a distinct sequence and preserves its position in the batch.
13. **What resources are prepared before logging?** The WAL payload, pointer bookkeeping, arena record bytes, and constructed skip-list nodes with initialized atomics.
14. **How are duplicates checked within preparation?** Existing internal keys are searched. Distinct batch sequences establish uniqueness among newly prepared keys.
15. **Why can publication find predecessors again?** The serialized writer still owns the table mutation path, and allocation-free searches account for earlier links.
16. **What is the difference between an arena retaining storage and leaking it?** Detached allocations remain owned and are freed with the arena. Repeated failures can still increase its footprint.
17. **What is the write linearization point?** The release store of the batch's last committed sequence.
18. **What is the read linearization point?** Capturing the acquire-loaded committed sequence for that operation.
19. **What does the release/acquire pair establish?** A reader seeing the new watermark observes the completed preceding publications and their initialization.
20. **Why do nodes still use release/acquire links?** A reader with an old watermark can traverse past newly linked nodes and must safely inspect initialized bytes.
21. **Why does an empty value differ from a tombstone?** Presence is represented by the internal record type and lookup kind. A Put can legitimately store zero bytes.
22. **What does sync=false allow?** A successful write may still be in the OS page cache and vulnerable to OS crash or power loss.
23. **Can a failed Write appear after reopen?** Yes. A complete record may already exist when append or required sync reports an error.
24. **Why disable later writes after an uncertain error?** The file's actual logical sequence and append position must first be established by recovery.
25. **Why is durable logging insufficient for atomic visibility?** The live process links one node at a time and needs a shared watermark to publish them as one batch.
26. **How do deterministic allocation seams help?** They select a failing preparation stage without exhausting host RAM or replacing the test framework allocator.
27. **How is partial linkage tested?** Internal observers park the writer after each link while lookups use one captured committed sequence.
28. **How does deterministic I/O injection test uncertainty?** The wrapper can accept a precise prefix or a complete payload before reporting the selected failure.
29. **What restricts M1 database size?** Every version and tombstone stays in memory, and the WAL grows with the history. Memory and disk capacity bound usable size.
30. **What will M1.6 verify?** A seeded differential history, a measured million-operation run, and process-crash recovery invariants using a subprocess harness.
