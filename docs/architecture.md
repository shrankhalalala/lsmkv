# Architecture

This diagram shows the target design from [the specification](../PROJECT_A_LSM_KV_SPEC.md). The static library provides the foundational utilities, a block arena, validated internal keys, a concurrent skip list, a versioned MemTable, WriteBatch, and standalone WAL recovery. M1.5 joins these components through the DB API. The first diagram includes later storage levels.

```mermaid
flowchart TD
    A[DB API] -->|Put, Delete, WriteBatch| W[Write queue]
    W --> L[Write-ahead log]
    W --> M[Active memtable]
    L -->|Replay on open| M
    M -->|Seal| I[Immutable memtable]
    I -->|Flush| Z[Level 0 SSTables]
    Z -->|Leveled compaction| D[Level 1 and deeper SSTables]
    A -->|Get or iterator| R[Read path]
    R --> M
    R --> I
    R --> Z
    R --> D
    V[MANIFEST and CURRENT] -->|Live file sets| Z
    V -->|Live file sets| D
```

The target read path resolves the newest version visible at the read sequence. Flush keeps all versions. Compaction will use the oldest live snapshot and level overlap checks to decide which versions and tombstones to drop. The M1 writer finishes the WAL append and any required sync before adding all MemTable entries and publishing one committed sequence. Readers capture that sequence with acquire semantics and rely on the DB handle retaining its one MemTable until all calls finish. A failed append or sync closes the write path until recovery.

M1 holds an exclusive database-directory lock and replays a single WAL before serving reads. Flush, MANIFEST, and snapshot support arrive in later phases. See the [design decisions](design.md) for recovery and durability contracts.

## M2.0 storage architecture

M2 adds L0 SSTables, one flush worker, pinned read views and a manifest with explicit WAL generations. Checksummed CURRENT selects an exact committed manifest prefix and records an exact synced active WAL batch endpoint. The separately synced `CURRENT.guard` detects rollback of CURRENT alone. Sync the data first, then publish CURRENT and settle its guard before a synced-write acknowledgement or WAL retirement. Recovery validates the selected extents and never derives authority from physical EOF, leftover temps or the largest numbered file. M1 adoption preserves a clean WAL and requires explicit offline repair of suspicious legacy bytes. M2.5 integrated private adoption, fenced WAL recovery and cross-source point reads with the M2.4 metadata publisher. M2.8 connects the complete lifecycle to the public DB surface. [M2 storage specification](m2-storage-spec.md) · [Independent reassessment](m2-architecture-review.md) · [M2.8 implementation](m2-8-implementation.md)

The implementation described below remains the published M1 baseline.

## M1.2 building blocks

The arena provides raw storage, stable addresses, and bulk reclamation for MemTable records and skip-list nodes. Placement new starts typed object lifetimes.

An internal key orders a user key's versions newest first. To search at sequence S, form a boundary with that sequence and the highest legal type, seek to the first entry at or after it, then check the selected user key and type. An older value must remain hidden when the first matching entry is a tombstone. Checked parsing must precede comparator use for untrusted bytes. Sequence reservation computes a range without making it visible. The DB writer publishes a committed sequence only after preparing, logging, and inserting the complete batch.

## M1.3 read and write paths

The serialized MemTable writer copies a bounded encoded record into arena storage. A skip-list node points at the full record and the validated internal-key bytes inside it. The writer publishes the new node at level zero after initialization, then links its upper levels. Readers traverse acquire-loaded pointers and borrow values while the table is alive.

Get accepts a read sequence from the caller and ignores newer versions even if they are already physically present. A returned value or tombstone ends the planned multi-source search. A miss allows the caller to search an older source. The DB owns its table for the full handle lifetime and supplies the committed watermark. Table sealing belongs to a later phase.

## M1.4 logging and recovery

`WriteBatch` owns an operation stream. Its internal encoder adds a caller-assigned first sequence and a count. The generic WAL writer uses `WritableFile` to append complete logical payloads as checksummed block fragments. The reader reassembles each payload. `InspectLog` validates the whole batch and the sequence progression before handing borrowed operations to an optional private recovery consumer.

`LogRecovery::Reopen` uses one append-capable handle for scan, optional truncation, sync, and continued writing. Recovery runs with exclusive database ownership. A read error, corrupt record, failed replay callback, or failed sync prevents writer publication. The DB discards private replay state on failure. It holds the same database lock through subsequent appends.

The filesystem layer supplies POSIX file operations and a deterministic in-memory Env. The DB establishes the namespace, owns the lock and the WAL, prepares all MemTable allocations, and publishes the committed sequence after the requested WAL work succeeds. See the [file formats](file_formats.md) and [learning guide](m1-writebatch-wal-guide.md).

## M1.5 database ownership and reads

```mermaid
flowchart LR
    Client -->|Open, Put, Delete, Write, Get| DB
    DB -->|owns| Lock[Persistent LOCK handle]
    DB -->|owns| Wal[000001.log writer]
    DB -->|owns| Mem[Versioned MemTable and arena]
    DB -->|owns| Sequence[Atomic committed sequence]
    DB -->|serializes writes| Mutex[Writer mutex]
    Client -->|Get captures watermark| Sequence
    Sequence -->|Lookup at captured sequence| Mem
    Mem -->|Owned value or NotFound| Client
```

All public calls must finish before the owner destroys the DB. The WAL closes before the lock releases. There is no concurrent explicit close API. A Get acquire-loads the committed sequence once and walks immutable records without the writer mutex. The first visible tombstone or an absent key produces `NotFound`. Each successful Get returns value bytes copied into caller-owned storage.

### Write path

```mermaid
flowchart TD
    A[Take writer mutex] --> B[Validate batch and check write state]
    B --> C[Reserve contiguous sequences for nonempty batch]
    C --> D[Encode WAL batch and prepare every record and skip-list node]
    D --> E[Append WAL and optionally sync]
    E -->|Failure| F[Leave watermark unchanged and disable writes]
    E -->|Success| G[Link all prepared nodes]
    G --> H[Release-store final committed sequence]
    H --> I[Return success]
```

Preparation failures leave the writer usable. The WAL outcome can become uncertain as soon as I/O starts. Node linking uses arena-owned bytes and recomputes predecessors per node with allocation-free search. Publishing a node at level zero changes the physical list. The final release store changes logical visibility. A reader using the old watermark filters all newly linked nodes, even before the writer finishes.

### Open and recovery path

```mermaid
flowchart TD
    A[Inspect directory and acquire LOCK] --> B[Recheck namespace under ownership]
    B -->|Verified empty with newly created LOCK| C[Create exclusive WAL and sync file, directory and parent]
    B -->|Existing M1 directory| D[Sync namespace and open existing append handle]
    D --> E[Validate and replay batches into private table]
    E --> F[Optionally repair incomplete EOF suffix]
    F --> G[Sync and verify WAL extent]
    G --> H[Restore committed sequence]
    C --> I[Publish DB handle]
    H --> I
    E -->|Corruption or preparation failure| X[Discard private state and release LOCK]
```

Any failing step returns before publishing the handle. Successful complete batch decoding borrows bytes only during the recovery callback. Preparation copies them into the private table before return. Replaying an existing database costs a full WAL scan and retains all recovered versions. The WAL and arena grow until later milestones add managed persistence.

## Synchronization and failure boundaries

Open synchronizes the WAL and namespace on initialization. On existing databases it re-establishes the namespace barriers before replay, then synchronizes the verified WAL before publishing the handle. Linux uses `fdatasync` for WAL data and `fsync` for directories. macOS requires `F_FULLFSYNC` for the WAL and directories in the implemented strong-sync path. A filesystem that cannot provide the required barrier causes the operation to fail. See the approved policy and the narrower platform evidence. [Design decisions](design.md#4-durability-and-effective-sync)

`sync=true` requires successful WAL sync before a write returns OK. An append or required-sync error leaves the committed watermark unchanged and disables subsequent writes on that handle. Reads can continue at the last committed sequence. A complete record from a failed call may replay after reopen. A healthy empty batch consumes no sequence and performs no I/O.

Repair is limited to a structurally incomplete EOF suffix and uses the end of the last fully validated logical batch. Paranoid mode rejects incomplete tails. Both modes reject complete corruption and ambiguous framing. A read-only rejection preserves WAL bytes. Failures after successful truncation can leave the repaired length in place while withholding the DB handle. [File formats](file_formats.md#m1-physical-wal)

## M2.6 private write and flush lifecycle

The private live entry point hands the recovered WAL append handle and guarded metadata publisher to a single-writer coordinator. A write reserves an exact sequence range and prepares the MemTable nodes, verifies the append boundary, and settles both root records when sync is requested. A reader captures the visible sequence and its source pins together. The worker rotates a full active table, builds SSTables from one frozen generation and publishes the new Version before retiring the covered WAL.

Through M2.7, public `DB::Open` used M1 while the crash suites qualified private M2. [M2.6 implementation](m2-6-implementation.md) · [M2.7 assessment](m2-7-assessment.md)

## M2.8 public entry point

Public Open installs an owning handle only after M2 recovery and worker startup succeed. Public writes and reads use the same coordinator as the private lifecycle tests. The caller quiesces operations before destroying the DB or releasing a borrowed Env. Destruction joins the worker before releasing LOCK. Public Get captures one view, preserves its output on failure or absence and verifies accessed table blocks. [M2.8 implementation](m2-8-implementation.md)
