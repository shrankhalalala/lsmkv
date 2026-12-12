# Project A: lsmkv — A Log-Structured Merge-Tree Key-Value Store

Language: C++17 | Build: CMake | Tests: GoogleTest | Benchmarks: Google Benchmark + custom db_bench | Platform: Linux (macOS best-effort)

## 1. Purpose

Build an embedded, persistent, ordered key-value storage engine from scratch, modelled on the architecture of LevelDB/RocksDB, without using either as a dependency. The goal is deep, demonstrable understanding of storage engine internals: write-ahead logging, memtables, immutable sorted files, compaction, crash recovery, and performance measurement.

This is a learning and portfolio project. Correctness and measurability take priority over feature count. Every claim made on the resume (throughput, latency, crash safety) must be backed by a reproducible test or benchmark in the repo.

## 2. Non-goals

- No SQL, no transactions across multiple keys beyond atomic write batches.
- No distributed replication (optional stretch only).
- No Windows support.
- No compression in v1 (stretch: Snappy/LZ4 block compression).
- No multi-process access. One process opens a DB directory, enforced by a lock file.

## 3. Public API (C++)

```cpp
namespace lsmkv {

struct Options {
  size_t write_buffer_size = 4 << 20;      // memtable flush threshold (bytes)
  size_t block_size = 4096;                // SSTable data block target size
  int block_restart_interval = 16;         // prefix-compression restart points
  int bloom_bits_per_key = 10;             // 0 disables bloom filters
  size_t block_cache_bytes = 8 << 20;      // LRU block cache capacity
  int level0_compaction_trigger = 4;       // number of L0 files that triggers compaction
  int level0_slowdown_trigger = 8;         // start throttling writes
  int level0_stop_trigger = 12;            // block writes until compaction catches up
  int max_levels = 7;
  size_t level1_max_bytes = 10 << 20;      // target size of L1; each deeper level is x10
  size_t target_file_size = 2 << 20;       // SSTable output size during compaction
  bool create_if_missing = true;
  bool error_if_exists = false;
  bool paranoid_checks = false;            // verify checksums on every read
  Env* env = Env::Default();               // filesystem abstraction (see section 8)
};

struct WriteOptions { bool sync = false; };  // fsync WAL before returning
struct ReadOptions  { const Snapshot* snapshot = nullptr; bool verify_checksums = false; bool fill_cache = true; };

class WriteBatch {                          // atomic multi-op write
 public:
  void Put(const Slice& key, const Slice& value);
  void Delete(const Slice& key);
  void Clear();
};

class DB {
 public:
  static Status Open(const Options&, const std::string& path, std::unique_ptr<DB>* db);
  Status Put(const WriteOptions&, const Slice& key, const Slice& value);
  Status Delete(const WriteOptions&, const Slice& key);
  Status Write(const WriteOptions&, WriteBatch* batch);
  Status Get(const ReadOptions&, const Slice& key, std::string* value);  // NotFound if absent
  std::unique_ptr<Iterator> NewIterator(const ReadOptions&);
  const Snapshot* GetSnapshot();
  void ReleaseSnapshot(const Snapshot*);
  bool GetProperty(const std::string& name, std::string* value);  // e.g. "lsmkv.num-files-at-level0", "lsmkv.stats"
  Status CompactRange(const Slice* begin, const Slice* end);       // manual compaction
};

class Iterator {   // ordered by user key (bytewise comparator)
 public:
  bool Valid() const; void SeekToFirst(); void SeekToLast(); void Seek(const Slice& target);
  void Next(); void Prev(); Slice key() const; Slice value() const; Status status() const;
};
}
```

Keys and values are arbitrary byte strings. Bytewise lexicographic ordering. Max key size 64 KiB, max value size 64 MiB (enforced, returns InvalidArgument).

## 4. Architecture overview

```
            Put/Delete/WriteBatch
                    |
          [ Write queue / group commit ]
                    |
        +-----------+------------+
        |                        |
   WAL append              MemTable insert (skip list)
   (fsync optional)               |
                          (full) -> becomes Immutable MemTable
                                          |
                                background flush thread
                                          |
                                 Level-0 SSTable(s)  (may overlap)
                                          |
                               background compaction thread
                                          |
                  Level-1 ... Level-N SSTables (non-overlapping within a level)

   MANIFEST (log of VersionEdits) tracks which files belong to which level.
   Reads: MemTable -> Immutable MemTable -> L0 (newest first) -> L1..LN (binary search by file range)
```

### 4.1 Internal key format
Every entry is stored as an internal key: `user_key | (sequence_number << 8 | value_type)`, where `value_type` is `kTypeValue=1` or `kTypeDeletion=0`. Packed as user_key bytes followed by an 8-byte little-endian fixed64 trailer.

Internal key ordering: user_key ascending, then sequence number DESCENDING (newest version first). This makes "find the newest version visible at sequence S" a single seek.

Sequence numbers are a global monotonically increasing uint64 assigned per write operation (per batch entry), persisted via the WAL and restored on recovery. Snapshots are just a recorded sequence number; reads with a snapshot ignore entries with seq > snapshot seq.

### 4.2 MemTable
- Skip list keyed by internal key, max height 12, branching factor 4.
- Arena allocator (block size 4 KiB, larger allocations get dedicated blocks); entries are never freed individually. Memory is released when the memtable is dropped.
- Single writer, multiple concurrent readers without locks (publish nodes with release/acquire atomics on next pointers).
- Tracks approximate memory usage; when `>= write_buffer_size` it is sealed and a new memtable + new WAL file are created.
- Memtable entry encoding in the arena: `varint32 internal_key_len | internal_key | varint32 value_len | value`.

### 4.3 Write-Ahead Log (WAL)
- File name: `NNNNNN.log` (monotonic file numbers shared with SSTables).
- Format: sequence of 32 KiB blocks. Records never span block boundaries without fragmentation. Record header (7 bytes): `crc32c(4) | length(2) | type(1)`, with types FULL, FIRST, MIDDLE, LAST. A block with fewer than 7 bytes left is zero-padded.
- Payload of one logical record = serialized WriteBatch: `sequence(8) | count(4) | entries...` where each entry is `type(1) | varint32 klen | key | [varint32 vlen | value]`.
- CRC covers type + payload (masked CRC as in LevelDB to avoid CRC-of-CRC issues).
- `WriteOptions.sync=true` calls `fdatasync` before the write is acknowledged. When false, data is in the OS page cache only (documented durability tradeoff).
- Recovery: replay all logs with number >= the log number recorded in MANIFEST into a fresh memtable. A torn/corrupt tail record is treated as end of log (configurable: `paranoid_checks` makes it an error). Corruption in the middle of a log is reported.

### 4.4 Group commit
Writers enqueue onto a write queue. The front writer becomes the leader, merges queued batches (up to ~1 MiB) into one WAL record, does a single append (and single fsync if any writer requested sync), applies to the memtable, then wakes followers with the shared status. This is required: it is what makes `sync=true` throughput scale with concurrency, and it is a good benchmark story.

### 4.5 SSTable format
File name: `NNNNNN.sst`. Layout:

```
[data block 1][data block 2]...[data block N]
[filter block]          (bloom filter, one filter per 2 KiB of data offset, or one per file in v1)
[index block]
[footer: 48 bytes]
```

- **Data block**: prefix-compressed entries with restart points. Entry: `varint32 shared | varint32 non_shared | varint32 value_len | key_delta | value`. Every `block_restart_interval` entries, `shared=0` (restart point). Block trailer: array of fixed32 restart offsets + fixed32 restart count. Each block is followed by a 5-byte trailer: `compression_type(1) | masked_crc32c(4)`.
- **Index block**: same block format; one entry per data block, key = a short separator >= last key of that block and < first key of the next, value = BlockHandle (varint64 offset, varint64 size).
- **Filter block**: bloom filter over user keys (not internal keys). k = floor(bits_per_key * ln2) hash probes using double hashing from one 64-bit hash (e.g. xxHash64 or a custom murmur variant). Implement your own, do not use a library.
- **Footer**: handles for index block and filter block (padded), then 8-byte magic number.
- Writer: `TableBuilder` (Add keys in sorted order, Finish). Reader: `Table::Open`, two-level iterator (index iterator -> data block iterator), `InternalGet` using bloom filter first.
- Block cache: sharded (16 shards) LRU keyed by `(file_number, block_offset)`, capacity-bounded by bytes. Cache hit/miss counters exposed via properties.

### 4.5.1 Table cache
Open SSTable readers are kept in an LRU of up to N (default 500) open file handles + parsed index/filter blocks.

### 4.6 Versioning and MANIFEST
- A `Version` is an immutable snapshot of "which SSTables exist at which level" (with smallest/largest internal key per file). Reference counted so in-flight reads and iterators keep their version (and thus their files) alive.
- Changes are expressed as `VersionEdit`s: add file(level, number, size, smallest, largest), delete file(level, number), set log number, set next file number, set last sequence. Edits are appended to `MANIFEST-NNNNNN` using the WAL record format, then applied to produce a new current Version.
- `CURRENT` file contains the name of the live MANIFEST. Updated atomically: write `CURRENT.tmp`, fsync, rename, fsync directory.
- On open: read CURRENT -> replay MANIFEST to rebuild the latest Version -> replay WAL(s) -> write a fresh MANIFEST snapshot.
- Obsolete files (not referenced by any live Version, older than the current log) are deleted after each compaction/flush.

### 4.7 Read path
`Get(key)` at sequence S: check memtable, then immutable memtable, then the current Version: all L0 files whose range contains the key (newest to oldest), then for each level >= 1 binary search the single candidate file. Within a file, bloom filter check first, then index seek, then data block seek. The first entry found with user_key == key and seq <= S decides: kTypeValue returns the value, kTypeDeletion returns NotFound.

### 4.8 Iterators
- `MergingIterator` over: memtable, immutable memtable, every L0 file, one `LevelIterator` per deeper level (lazy concatenating iterator over a level's files).
- `DBIterator` wraps the merging iterator: skips entries with seq > snapshot, collapses multiple versions of a user key into the newest visible one, hides tombstones. Supports forward and reverse iteration (reverse can be implemented by saving the key/value and scanning backward, as LevelDB does).
- Iterators pin a Version and memtables with reference counts.

### 4.9 Flush
When the active memtable is full: freeze it as `imm`, create a new memtable and a new WAL, signal the background thread. The background thread writes `imm` out as an L0 SSTable (merging versions is NOT done at flush; keep all versions), logs a VersionEdit (add file, set log number = new WAL), then drops `imm` and deletes the old WAL. Writers stall if a second memtable fills while `imm` still exists.

### 4.10 Compaction (leveled)
- **Triggers**: L0 file count >= `level0_compaction_trigger`; or level L >= 1 total bytes exceeds `level1_max_bytes * 10^(L-1)`. Choose the level with the highest score (size / target) and score >= 1.
- **Selection**: For L0: take all overlapping L0 files plus all overlapping L1 files. For L>=1: pick one file (round-robin via a per-level compaction pointer), plus overlapping files in L+1.
- **Merge**: merge inputs with a MergingIterator. For each user key keep the newest version; drop older versions not needed by any live snapshot (i.e., if an entry is shadowed by a newer entry whose seq <= oldest live snapshot seq). Drop a tombstone only if no deeper level could contain the key (`IsBaseLevelForKey`).
- **Output**: split into files of `target_file_size`; also split when output overlaps too much with grandparent level (>10x target file size) to bound future compaction cost.
- **Install**: write VersionEdit (delete inputs, add outputs), apply, delete obsolete files.
- **Trivial move**: if a single input file has no overlap in the next level, just re-label its level without rewriting.
- **Write throttling**: sleep 1 ms per write when L0 files >= slowdown trigger; block when >= stop trigger. Expose "stall micros" as a stat.
- One background thread for flush+compaction in v1 (flush has priority). Stretch: separate threads and parallel non-overlapping compactions.

### 4.11 Recovery and crash safety guarantees
- Acknowledged `sync=true` writes survive process crash and power loss (assuming the disk honours fsync).
- Acknowledged `sync=false` writes survive process crash (kill -9) but may be lost on power loss/OS crash.
- A torn WAL tail never corrupts the DB; the DB opens at the last fully-written record.
- A crash at any point during flush, compaction, or MANIFEST update leaves a DB that opens to a consistent state (either before or after the operation, never half).
- Orphaned files from a crashed compaction are garbage collected on next open.

### 4.12 Statistics
Per-level stats table (files, size MB, bytes read/written by compaction, time), total write amplification (= bytes written to disk / bytes written by user), read amplification estimate, bloom filter useful/total, block cache hit rate, write stall time, WAL syncs, group commit batch size histogram. Exposed via `GetProperty("lsmkv.stats")` in a readable table.

## 5. Utilities to implement yourself
Slice, Status, varint/fixed encoding, crc32c (software table + SSE4.2 hardware path with runtime detection), hash function, Bloom filter, Arena, SkipList, LRU cache (sharded), Env abstraction, Logger, Histogram (for latency percentiles), thread pool (single background thread is enough initially).

Third-party allowed: GoogleTest, Google Benchmark, a CLI parsing lib, fmt (optional). Not allowed: LevelDB, RocksDB, LMDB, SQLite, or any embedded KV.

## 6. Env abstraction and fault injection (key differentiator)

Define `Env` as an interface wrapping all filesystem ops: NewWritableFile, NewRandomAccessFile, NewSequentialFile, RenameFile, DeleteFile, GetChildren, LockFile, SyncDir, NowMicros, Schedule.

Provide implementations:
1. `PosixEnv` (real).
2. `MemEnv` (in-memory files, fast tests).
3. `FaultInjectionEnv`: wraps another Env and can, on command or at a random seeded point:
   - fail writes/syncs with IOError,
   - "crash": drop all data that was written but not yet fsynced for every file (simulating power loss), including un-synced file creations/renames in directories not synced,
   - truncate the last write to a random byte offset (torn write),
   - flip a random bit in a file (bit rot) to test checksum detection.

Crash tests then run: random workload -> inject crash at random operation -> reopen -> verify against a model.

## 7. Repository layout

```
lsmkv/
  CMakeLists.txt
  README.md                    # architecture diagram, benchmark tables, how to run everything
  docs/
    design.md                  # the design decisions and tradeoffs, written as you go
    file_formats.md            # byte-level WAL / SSTable / MANIFEST specs
    benchmarks.md              # methodology + results + hardware
  include/lsmkv/               # public headers: db.h options.h slice.h status.h iterator.h write_batch.h env.h
  src/
    util/                      # arena, bloom, cache, coding, crc32c, hash, histogram, env_posix, env_mem, env_fault
    memtable/                  # skiplist, memtable
    wal/                       # log_writer, log_reader
    table/                     # block_builder, block, table_builder, table, filter, two_level_iterator, merging_iterator
    db/                        # db_impl, version_set, version_edit, compaction, db_iter, write_batch, table_cache, filename
  tools/
    lsmkv_cli.cc               # interactive shell: put/get/del/scan/stats/compact
    sst_dump.cc                # print an SSTable's contents and verify checksums
    wal_dump.cc
    db_bench.cc                # benchmark driver
  server/                      # optional: RESP-compatible TCP server (stretch)
  tests/
    unit/                      # one test file per component
    integration/               # db_test.cc, recovery_test.cc, compaction_test.cc, snapshot_test.cc
    fuzz/                      # differential_fuzz.cc (see section 8)
    crash/                     # crash_test.cc using FaultInjectionEnv
  scripts/
    run_benchmarks.sh          # runs lsmkv and a pinned RocksDB/LevelDB build side by side, outputs CSV
    plot.py                    # charts from the CSV
```

## 8. Testing strategy

1. **Unit tests** for every util and format component: varint round trips, CRC known vectors, bloom filter false-positive rate within 2x of theoretical at 10 bits/key, skip list ordering and concurrent read/write, block builder/reader round trip including restart-point seeks, WAL fragmentation across block boundaries (records of size 0, 1, 32K-7, 32K, 100K), TableBuilder/Table round trip.
2. **DB integration tests**: put/get/delete, overwrite, batch atomicity, iterators forward/backward/seek, snapshots isolation, reopen persistence, large values, empty key and empty value, many small keys, forced compaction correctness, deletion across levels.
3. **Differential fuzzing**: a harness generates random operation sequences (Put, Delete, Get, Scan, Snapshot read, Reopen, ManualCompact, Flush) from a seed, applies them to both lsmkv and a `std::map` model (with snapshot copies), and asserts identical results. Run for millions of operations in CI with several seeds; failing seeds are printed so they are replayable.
4. **Crash/recovery tests** using FaultInjectionEnv as in section 6. Invariants after reopen: every write acknowledged with sync=true is present; DB state equals the model state at some prefix of the operation history (no reordering, no partial batches).
5. **Corruption tests**: flip bits in SSTables/WAL/MANIFEST and assert the DB reports Corruption (with paranoid_checks) or still returns correct data for unaffected keys; never returns wrong data silently.
6. **Sanitizers**: CI builds and runs the whole suite under ASan, UBSan, and TSan (the memtable and group commit must be TSan-clean).
7. **Coverage**: report line coverage with gcov/lcov, target >85% of src/.

## 9. Benchmarks (the numbers that go on the resume)

`db_bench` workloads (names mirror LevelDB's so results are comparable): `fillseq`, `fillrandom`, `fillsync` (sync=true), `overwrite`, `readrandom`, `readseq`, `readmissing` (bloom filter effect), `seekrandom`, `deleterandom`, `readwhilewriting`, `compact`.

Parameters: 1M-10M keys, 16-byte keys, 100-byte values, 1/4/8 threads for concurrent workloads.

Report for each: ops/sec, MB/s, p50/p95/p99/p99.9 latency (histogram), plus write amplification and space amplification.

Experiments to run and write up:
- lsmkv vs LevelDB vs RocksDB (default options) on the same machine, same workloads.
- Bloom filters on vs off on `readmissing` and `readrandom`.
- Block cache size sweep (0, 1, 8, 64 MB) vs random read throughput.
- Group commit: `fillsync` throughput at 1, 2, 4, 8, 16 threads (should scale roughly linearly until the disk saturates).
- Write amplification vs level size multiplier (4, 8, 10, 16).
- Write stall behaviour under sustained overload (latency spikes graph).
- Recovery time vs WAL size.

State hardware, kernel, filesystem, and whether the disk is NVMe/SSD/HDD. Never claim parity with RocksDB; claim measured percentages honestly.

## 10. Milestones (acceptance criteria per milestone)

**M1 (week 1): in-memory + WAL.** Slice/Status/coding/crc32c/Arena/SkipList/MemTable/WAL writer+reader/WriteBatch; DB with only memtable + WAL; `Put/Get/Delete` and recovery from WAL. Done when: unit tests pass, kill -9 recovery test passes, differential fuzz (no flush) passes 1M ops.

**M2 (week 2): SSTables.** BlockBuilder/Block, TableBuilder/Table, flush memtable to L0, read path across memtable + L0 files, `sst_dump` tool, MANIFEST/VersionSet with CURRENT (single-level is fine here). Done when: data persists across reopen after flush, sst_dump verifies files, fuzz with Reopen op passes.

**M3 (week 3): compaction and bloom.** Bloom filters, block cache, table cache, leveled compaction with tombstone dropping, snapshots and merging iterator, background thread, write throttling, obsolete file GC. Done when: fuzz with all ops (including snapshots and manual compaction) passes; L1+ files non-overlapping invariant asserted in tests; stats table prints.

**M4 (week 4): hardening + benchmarks.** Group commit, FaultInjectionEnv and crash tests, corruption tests, sanitizers in CI, `db_bench`, comparison scripts, docs/benchmarks.md with real numbers.

**M5 (week 5, stretch):** RESP server (GET/SET/DEL/SCAN subset so `redis-benchmark` works), Snappy/LZ4 compression, parallel compaction, prefix bloom, or backward iteration optimizations. README polish, architecture diagram, "lessons learned / bugs found by the fuzzer" section.

## 11. Definition of done

- All tests green under ASan/UBSan/TSan; fuzz run of at least 50M operations across seeds with zero divergence.
- Crash test of at least 10,000 random crash points with zero invariant violations.
- Benchmark doc with reproducible scripts and a comparison table.
- README with a one-page architecture diagram, byte-level format docs, and a one-command build + test + benchmark.
- A written "design decisions" doc explaining at least 5 tradeoffs you made and what you'd change (e.g., why leveled over tiered compaction, why a single compaction thread, why not mmap reads).

## 12. Instructions for the coding agent (Codex)

- Work milestone by milestone; do not start a milestone until the previous one's acceptance criteria pass.
- Write tests alongside every component, never after.
- Keep every on-disk format documented in `docs/file_formats.md` as it is implemented; the doc and the code must agree.
- Do not introduce third-party storage libraries. Do not simplify the internal key ordering or sequence number design; snapshots and compaction correctness depend on it.
- When a design choice has tradeoffs, add a short entry in `docs/design.md` rather than silently choosing.
- Prefer clear, boring code over clever code; comment invariants (especially in version_set, compaction, and lock-free memtable code).
- After each milestone, print a summary of what passes, what is untested, and known limitations.

## 13. Platform notes: MacBook Air M2, 8GB (primary dev machine)

- **Toolchain:** Apple clang, CMake, GoogleTest, Google Benchmark via Homebrew. ASan/UBSan/TSan are supported on Apple Silicon; run them regularly.
- **Durability on macOS:** plain `fsync`/`fdatasync` does NOT guarantee data reaches stable storage on macOS. In `PosixEnv`, implement sync as `fcntl(fd, F_FULLFSYNC)` on `__APPLE__`, falling back to `fsync` if it fails. Do the same for directory syncs. Document this in `docs/design.md` and in benchmark notes, since `fillsync` numbers are far lower with F_FULLFSYNC than with plain fsync.
- **CRC32C:** on `__aarch64__` use the ARM CRC32C instructions (`__crc32cb/h/w/d` from `<arm_acle.h>`) with runtime or compile-time detection. Keep the portable software table as the fallback, and keep the SSE4.2 path guarded for x86.
- **Memory:** defaults (4 MB memtable, 8 MB block cache) are fine. Never let tests or benchmarks use more than about 1.5 GB RSS.
- **Benchmark scale:** use 1-2M keys by default (not 10M). Run each workload for a short fixed duration, sleep between runs to avoid thermal throttling (the Air is fanless), and record the machine, macOS version, and whether it was plugged in.
- **Baselines:** `brew install leveldb rocksdb` for comparison builds. Note in `docs/benchmarks.md` that macOS fsync semantics differ from Linux.
- **Optional:** run the final published benchmark once on a Linux machine (cloud VM or other laptop) and report both sets of numbers.
- **Crash tests:** rely on `FaultInjectionEnv` and `kill -9`. Real power-loss testing is not possible, which is another reason the simulated environment matters.
