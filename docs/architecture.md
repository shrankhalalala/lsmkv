# Architecture

This diagram shows the target design from [the specification](../PROJECT_A_LSM_KV_SPEC.md). The static library provides the foundational utilities, a block arena, and validated internal-key encoding, comparison, and sequence reservation. The remaining M1 work will add the in-memory read path and WAL recovery.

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

The target read path resolves the newest version visible at the read sequence. Flush keeps all versions. Compaction will use the oldest live snapshot and level overlap checks to decide which versions and tombstones to drop. The future M1 writer will finish the WAL append and any required sync before adding all MemTable entries and publishing one committed sequence. Readers capture that sequence with acquire semantics and keep the underlying memory pinned. A failed append or sync closes the write path until recovery.

M1 will hold an exclusive database-directory lock and replay a single WAL before serving reads. Flush, MANIFEST, and snapshot support arrive in later phases. See the [design decisions](design.md) for recovery and durability contracts.

## M1.2 building blocks

Future MemTable records and skip-list nodes will share arena storage. The serialized writer will allocate raw bytes, construct typed objects in C++17 with placement new, then publish links after initialization. Arena blocks stay at stable addresses. Reader pins and publication synchronization belong to the future MemTable and skip list.

An internal key orders a user key's versions newest first. To search at sequence S, form a boundary with that sequence and the highest legal type, seek to the first entry at or after it, then check the selected user key and type. An older value must remain hidden when the first matching entry is a tombstone. Checked parsing must precede comparator use for untrusted bytes. Sequence reservation computes a range without making it visible. The future writer will publish a committed sequence only after preparing, logging, and inserting the complete batch.
