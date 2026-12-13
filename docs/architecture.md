# Architecture

This diagram shows the target design from [the specification](../PROJECT_A_LSM_KV_SPEC.md). The static library provides the foundational utilities, a block arena, validated internal keys, a concurrent skip list, and a versioned MemTable. The remaining M1 work will add the in-memory read path and WAL recovery.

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

The arena provides raw storage, stable addresses, and bulk reclamation for MemTable records and skip-list nodes. Placement new starts typed object lifetimes.

An internal key orders a user key's versions newest first. To search at sequence S, form a boundary with that sequence and the highest legal type, seek to the first entry at or after it, then check the selected user key and type. An older value must remain hidden when the first matching entry is a tombstone. Checked parsing must precede comparator use for untrusted bytes. Sequence reservation computes a range without making it visible. The future writer will publish a committed sequence only after preparing, logging, and inserting the complete batch.

## M1.3 read and write paths

The serialized MemTable writer copies a bounded encoded record into arena storage. A skip-list node points at the full record and the validated internal-key bytes inside it. The writer publishes the new node at level zero after initialization, then links its upper levels. Readers traverse acquire-loaded pointers and borrow values while the table is alive.

Get accepts a read sequence from the caller and ignores newer versions even if they are already physically present. A returned value or tombstone ends the planned multi-source search. A miss allows the caller to search an older source. A future DB supplies the table pin and committed watermark. Table sealing, batch publication, and WAL-backed recovery belong to later phases.
