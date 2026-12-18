# Binary file formats

M1.1 implements the coding and checksum primitives below. M1.2 implements the internal-key format. M1.4 implements the batch and WAL formats below. M1.5 uses these formats in the public DB path. The [project specification](../PROJECT_A_LSM_KV_SPEC.md) remains the reference for higher-level formats.

## Implemented primitives

| Format | Bytes | Example |
| --- | --- | --- |
| Fixed32 | Four bytes, least significant first | `0x12345678 → 78 56 34 12` |
| Fixed64 | Eight bytes, least significant first | `0x0123456789ABCDEF → EF CD AB 89 67 45 23 01` |
| Varint32/64 | Seven low-order bits per byte, least significant group first. The high bit is 1 on every nonterminal byte. | `0 → 00`, `127 → 7F`, `128 → 80 01`, `300 → AC 02` |
| Length-prefixed bytes | Canonical Varint32 byte count followed by exactly that many bytes | `a\\0b → 03 61 00 62`; empty is `00` |

Varint32 has at most five bytes. The fifth payload is at most `0x0F`. Varint64 has at most ten bytes. The tenth payload is at most `0x01`. The final byte must clear the continuation bit. A multi-byte encoding with a zero terminal payload is noncanonical and is rejected. Decoders require the full field and leave both cursor and output unchanged on truncation, overflow, noncanonical encodings, or a length above the caller's limit. On success they consume that field and preserve trailing bytes. A decoded Slice borrows the original byte storage.

CRC32C uses the Castagnoli polynomial `0x1EDC6F41` (reflected `0x82F63B78`). Initialize the register to all ones with reflected input and XOR the state with all ones on return. An empty input has checksum zero. Incremental extension accepts an already finalized checksum. The stored checksum mask rotates the finalized value right by 15 and adds `0xA282EAD8` modulo 2³². Unmask subtracts that constant and rotates left by 15. The WAL reader decodes the stored checksum as fixed little-endian before comparing.

## Internal keys

An encoded key consists of zero to 65,536 user-key bytes followed by exactly eight little-endian bytes. The enclosing record carries the key length. In the trailer, byte zero is the type (0 for deletion, 1 for value), and bytes one through seven hold the sequence number, least significant byte first. Equivalently, encode `(sequence << 8) | type` using Fixed64.

| User key | Sequence | Type | Complete encoding |
| --- | --- | --- | --- |
| Empty | 1 | Deletion | `00 01 00 00 00 00 00 00` |
| `61 00 80` | `0x01020304050607` | Value | `61 00 80 01 07 06 05 04 03 02 01` |
| Empty | `0xFFFFFFFFFFFFFF` | Deletion | `00 FF FF FF FF FF FF FF` |

Stored sequences are 1 through `0xFFFFFFFFFFFFFF`. Reject buffers shorter than eight bytes, user keys above 64 KiB, unknown types, and stored sequence zero. Checked parsing preserves its output on error. Valid keys compare by ascending unsigned user bytes, then descending unsigned decoded trailer. Fixed64 little-endian bytes alone do not sort in numeric order.

A seek boundary uses type 1 and allows sequence zero. The boundary at zero sorts after all stored versions of the same user. Valid stored entries always have a nonzero sequence. A nonzero seek boundary is byte-compatible with a stored value key and is distinguished by how it is used.

## MemTable entries in RAM

The entry is `canonical varint32 internal_key_length | internal_key_bytes | canonical varint32 value_length | value_bytes`. A record contains exactly these fields. The stored key length includes the eight-byte trailer and is 8 through 65,544. Value length is 0 through 67,108,864. Deletions require zero value length, while an empty value on a put is valid. For key `61` at sequence 1 with value `78`, the record is `09 61 01 01 00 00 00 00 00 00 01 78`.

Decode from a bounded record Slice. Truncation, excess bytes, noncanonical or oversized lengths, invalid trailers, and nonempty deletion values return Corruption and preserve the output. The skip list compares a previously validated internal-key subspan and retains the bounded full record for value access. Node metadata and alignment gaps are outside the entry layout. This encoding is RAM-only. Arena-owned records and aligned skip-list nodes stay alive until table teardown. Each node holds the full record and its validated internal-key subspan, plus 12 atomic links outside the record encoding.

## M1 logical WriteBatch

| Offset | Field |
| --- | --- |
| 0–7 | First sequence, fixed64 little-endian |
| 8–11 | Positive operation count, fixed32 little-endian |
| 12 onward | Ordered operations until the declared count and payload are both exhausted |

Each operation has one type byte followed by the key as canonical Varint32 length and raw bytes. Type 0 (Delete) ends after the key. Type 1 (Put) adds canonical Varint32 value length and raw bytes. Empty keys and empty Put values are legal. Repeated keys retain their original operation order. The implicit sequence of operation i is first sequence plus i (zero-based). The first and last sequences must both lie in `[1, 0xFFFFFFFFFFFFFF]`.

Limits include 65,536 key bytes, 67,108,864 value bytes, 1,048,576 operations, and 134,217,728 logical bytes including the 12-byte header. An unassigned empty batch produces no WAL record. Put of key `61` with empty value at sequence 1 is `01 00 00 00 00 00 00 00 01 00 00 00 01 01 61 00`.

## M1 physical WAL

M1.5 uses `LOCK` and `000001.log`. The generic format uses 32,768-byte physical blocks. The last block may be short.

| Header offset | Size | Field |
| --- | ---: | --- |
| 0 | 4 | Masked CRC32C of type byte and payload, fixed32 little-endian |
| 4 | 2 | Fragment payload length, fixed16 little-endian |
| 6 | 1 | FULL = 1, FIRST = 2, MIDDLE = 3, LAST = 4 |

The payload follows the seven-byte header and fits in the current block. Zero to six trailing bytes are zero-filled when the writer needs the next block. A new nonempty record starting with exactly seven bytes free uses a zero-length FIRST there, then continues in the next block. An empty generic record uses FULL with length zero. Empty MIDDLE and LAST are invalid. Batch recovery also rejects the empty FULL payload because it has no batch header.

| At an empty block | Physical representation |
| --- | --- |
| 32,761 payload bytes | One FULL, fills the block |
| 32,762 payload bytes | FIRST with 32,761 bytes, LAST with 1 byte |
| 65,523 payload bytes | FIRST and MIDDLE with 32,761 bytes each, LAST with 1 byte |

For payload `61 00 FF` and FULL type, the complete fragment is `56 61 BE 59 03 00 01 61 00 FF`. An empty FULL has header `05 2B 28 43 00 00 01`. A header-only FIRST has header `64 51 D0 E9 00 00 02`.

Idle accepts FULL or FIRST. Collecting accepts MIDDLE or LAST. Only FULL and LAST complete a logical record. Scan results retain the logical start, end, and final physical-fragment offset. A checksummed fragment is still subject to placement, type, transition, and logical-size checks. A complete logical record is still subject to batch and sequence validation during replay.

Normal recovery may remove only a structurally incomplete final suffix. It truncates to the end of the last complete, validated batch or zero when there is none. Complete zero padding at clean EOF may remain and contributes to the append offset. A partial zero-padding suffix is an incomplete tail. Paranoid mode rejects all incomplete tails. Both modes reject impossible headers, nonzero padding, invalid transitions, complete checksum failures, invalid logical batches, and discontinuous sequences. See the [recovery decision](design.md#2-single-wal-recovery-before-manifest).

## M1 database directory

```text
database_directory/
    LOCK
    000001.log
```

The persistent regular `LOCK` file names the inode used for advisory ownership. There is no encoded lock payload. The sole WAL contains every batch since sequence one. In the historical M1 engine, a verified empty directory can initialize when creation is enabled. A pre-existing LOCK-only directory, a log without LOCK, and unexpected entries fail closed. `CURRENT` and names beginning with `MANIFEST-` identify formats unsupported by M1. A failed creation can leave filesystem entries in place. A later open of the complete layout re-establishes namespace synchronization and validates the WAL before use. A failed reopen after successful tail truncation may leave the shorter WAL on disk. The next successful open validates and synchronizes its extent before accepting appends. Public M2 can adopt this layout only after strict inspection and preserves the original WAL bytes during adoption. [Migration rules](m2-storage-spec.md#m1-adoption-and-operator-repair)

## M2 formats

These are the [M2.0 storage contracts](m2-storage-spec.md). The implemented M1 encodings above also apply to M2 WALs. Fixed-width fields are unsigned and little-endian. Integers use the existing canonical codecs. There is no alignment padding except where specified. KiB and MiB use powers of two.

### File names and allocation

| Name | Meaning |
| --- | --- |
| `n.log` | WAL |
| `n.sst`, `n.sst.tmp` | SSTable and staging file |
| `MANIFEST-n`, `MANIFEST-n.tmp` | Manifest and staging file |
| `CURRENT`, `CURRENT.tmp` | Selected root and staging file |
| `CURRENT.guard`, `CURRENT.guard.tmp` | Last settled root tuple and staging file |
| `LOCK` | Persistent ownership inode |

Canonical n is an unsigned decimal ID in 1..2⁶⁴−2 padded to a minimum of six digits. No signs, whitespace or extra zeros beyond minimum width are allowed. WALs, SSTables and manifests share a monotonically increasing allocation space. The next-file floor N may be 2⁶⁴−1 to mark exhaustion. Reserve before creating a file. On Open, raise the floor above every observed canonical numbered name, including staging and orphan names, before allocating the replacement manifest or removing numbered names. Persist that raised floor before cleanup. An attempt whose name and reference both vanished can reuse its ID. Distinct live references must have distinct IDs across types. Check a final numbered name is absent before staging rename under LOCK. Only CURRENT and CURRENT.guard are atomically replaced at a fixed destination.

Without CURRENT, bootstrap recognizes LOCK and `000001.log`, with only `MANIFEST-000002.tmp`, `MANIFEST-000002` and `CURRENT.tmp` allowed as extra names. Either guard pathname without CURRENT is evidence forbidding bootstrap. A surviving final `MANIFEST-000002` must be exactly one complete initial snapshot with F=0, A=1, B=T=0, N=3, zero tables and no edits or trailing bytes. It can be reused after validation and namespace barriers. Temps never authorize publication. A staged bootstrap root uses publication 1, manifest ID 2, and active WAL ID 1. CURRENT without a final guard is valid only at publication 1 with that snapshot and initial namespace, plus an optional guard temp. WAL1 must match the entire fence to clean EOF, allowing complete framing padding after the last batch. The guards and root may never use a symlink or other nonregular file. [Bootstrap and repair procedure](m2-storage-spec.md#m1-adoption-and-operator-repair)

### CURRENT and CURRENT.guard v1

Both files are exactly **68 bytes**. The guard mirrors the field values of a settled CURRENT, with its own magic and CRC. It is a lower bound on the publication that recovery may accept and cannot itself select a manifest.

| Offset | Width | Field |
| ---: | ---: | --- |
| 0 | 8 | ASCII magic `LSMKVCUR` for CURRENT, `LSMKVGRD` for the guard |
| 8 | 4 | Fixed32 format version 1 |
| 12 | 4 | Fixed32 reserved zero |
| 16 | 8 | Fixed64 publication ID P, in 1..2⁶⁴−1 |
| 24 | 8 | Fixed64 manifest ID M, in 1..2⁶⁴−2 |
| 32 | 8 | Fixed64 committed manifest end E, nonzero |
| 40 | 8 | Fixed64 active WAL ID A, in 1..2⁶⁴−2 and distinct from M |
| 48 | 8 | Fixed64 durable sequence D, in 0..2⁵⁶−1 |
| 56 | 8 | Fixed64 durable active WAL end W, or zero when the fence covers no active batches |
| 64 | 4 | Fixed32 masked CRC32C of bytes 0–63 in wire order, including magic and reserved bytes |

E and W are absolute exclusive byte offsets from file start, including all physical headers and preceding padding. They must fit the backend file-offset range and be ≤2⁶³−1 in v1. Check actual extent before reading a prefix. For an initial empty active fence, W=0 and D is the active seed S (T if sealed WAL B is present, F otherwise). For W>0, D>S and the record ending at W must be the last complete, validated WriteBatch in the contiguous prefix, ending at D. Validate A against the manifest. Neither trailing padding nor a fragment boundary is a fence without a completed logical record ending there.

Read and validate exact size, magic, checksum, version, reserved bytes, ranges and cross-file invariants before using either tuple. A selected missing or nonregular file, bad checksum, extra bytes or invalid fields is Corruption. A checksummed, structurally recognizable unsupported version is NotSupported. Compare P against the guard under LOCK. Equal IDs require identical tuples. A root exactly one publication ahead may be completed during recovery after validating its dependencies and the successor rules in the storage specification. A lower, mismatched, or further-ahead root fails closed. Publication numbers increment by one without wrap, across manifest changes. Reuse of an attempted ID after recovery is allowed only if neither selected metadata record advanced. A valid older pair restored together is indistinguishable from a genuinely older directory in this model. [Root publication and freshness rules](m2-storage-spec.md#root-publication-and-freshness)

#### Golden root and guard

Empty bootstrap has P=1, M=2, E=84, A=1, D=0 and W=0. SnapshotBegin and SnapshotEnd occupy 68 and 16 physical bytes at offset zero and 68. The first record below is CURRENT and the second is its settled guard.

```text
4c 53 4d 4b 56 43 55 52 01 00 00 00 00 00 00 00
01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00
54 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
35 2d 76 b8
```

```text
4c 53 4d 4b 56 47 52 44 01 00 00 00 00 00 00 00
01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00
54 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
91 c3 68 44
```

### SSTable v1 layout

M2.2 implements standalone table construction and reading with the M2.1 data payload and trailer codecs. Open validates the footer, index checksum and all handle extents. Lookup and traversal verify the data blocks they load, including each loaded block's separator bounds. Full Verify reads every block. The table builder leaves file sync, close and partial-file cleanup with its caller.

```text
data block 0 + trailer | ... | data block N-1 + trailer
[filter block + trailer] | index block + trailer | footer (48 bytes)
```

At least one data block is required. Physical block extents are contiguous in the above order, starting at offset zero, with no overlap, gaps, empty data blocks or bytes after the footer. An SSTable including its footer is at most 256 MiB. Before accepting the next complete data block, plan its contribution using checked arithmetic: payload, trailer, index entry and restart overhead, final separator, index trailer, optional filter and footer. If that would exceed a file or index cap, finish the current nonempty table and pass the unconsumed block to the next file. Use a conservative bound with a full last key as separator until the following block is known. A full table outcome is distinct from a builder error. Never split a single stored entry. A target-size data block is finished before adding an entry that would exceed the target including restart metadata, except a single oversized entry occupies a block by itself. The maximum supported data payload is 65 MiB, covering a 64 MiB value and 65,544 byte internal key plus worst header and restart overhead. The maximum index or filter payload is 16 MiB each. Table sizes and offsets use `uint64_t`; reject extents outside the actual file or unrepresentable by the Env, platform `size_t`, or a required 32-bit block field. Compute all ranges with checked addition or subtraction before allocating and reading.

| Structure | Byte layout |
| --- | --- |
| Block handle | `offset:Varint64 size:Varint64`. Size is payload bytes before trailer. A real handle has positive size; offset zero is valid. |
| Trailer (5 bytes) | `compression:u8 crc:Fixed32`, where CRC is masked CRC32C of `payload \|\| compression-byte`. Compression 0 denotes raw payload. Other tags are unsupported after the checksum has been verified. |
| Footer bytes 0–31 | Canonical index handle followed by canonical filter handle then zeros up to byte 31. The absent filter has `offset=0 size=0`, encoded as two zero bytes. |
| Footer bytes 32–35 | Format version Fixed32, value 1. |
| Footer bytes 36–39 | Masked CRC32C Fixed32 of footer bytes 0–35 followed by bytes 40–47. |
| Footer bytes 40–47 | Exact ASCII magic `LSMKVSST` (hex `4c 53 4d 4b 56 53 53 54`). |

Footer validation precedes following its handles. An unknown version with valid magic and footer CRC is unsupported. The index is the last block and its trailer ends at the footer. The optional filter's trailer ends at the index offset. The final data trailer ends at the filter or index offset. An M2 writer emits the absent-filter sentinel. An M2 reader reports NotSupported for a present filter with otherwise valid geometry. M3 can add filter support on this wire format if it adopts the following representation.

#### Prefix-compressed data and index blocks

A payload is entries, then `restart_offsets[restart_count]:Fixed32[]`, then `restart_count:Fixed32`. An entry is

```text
shared:Varint32 | unshared:Varint32 | value_length:Varint32
key_suffix[unshared] | value[value_length]
```

Shared is the byte count copied from the previous complete encoded key. The writer uses the longest byte prefix at nonrestarts. At each restart it writes shared=0 and all key bytes. The first entry is a restart. Every configured interval entries starts a restart independently per block. The interval need not be stored. A reader accepts variable restart spacing. Reject any interval longer than 65,535 entries, including the last span through the end of entries. Validate both data and index blocks before using restart offsets for seek. Offsets are measured from the payload start, strictly increasing, with first offset zero, and point at entry starts with shared=0. A nonrestart may also have shared=0. Require a nonzero restart count, at least one entry, no restart past the entries region, and exact consumption up to that region's end. Check `restart_count * 4`, the shared prefix, reconstructed length and remaining-byte counts before arithmetic or copying. Keys must be valid nonzero-sequence internal keys and strictly increase by the M1 comparator. Data values have length ≤64 MiB; deletion values have length zero. Index values must decode as one exact handle, at most 20 bytes. Index keys use the same encoding and ordering as data keys. Their value bytes are handles even for an index key whose copied separator has deletion type.

One index entry maps each data block in physical order to its handle. Let L be a block's last internal key and R the next block's first internal key. The separator is ≥L and <R in internal-key order. If L and R have different user keys whose first differing bytes are at position i and `L[i] + 1 < R[i]` in unsigned arithmetic, construct a separator from L's user-key prefix before i, the incremented byte at i, and the trailer `(max_sequence, value-type)`. Otherwise use the exact last internal key. When one user key is a prefix of the other, or the user keys are equal, also use the exact last internal key. The last block always uses its exact last key. Index entries are strictly increasing. Full verification checks every separator against its adjacent data blocks, including exact terminal separator. The inequality permits different valid intermediate separators. Golden writer tests pin the shortening algorithm. Seek uses the restart keys for binary search and a local ordered walk.

#### Golden SSTable

One entry with empty user key, sequence 1, value type and an empty value produces 98 bytes. The three rows are consecutive byte ranges, at offsets 0, 24 and 50. The index value `00 13` points to the 19-byte data payload at offset zero.

```text
00 08 00 01 01 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 4e d0 00 e7
00 08 02 01 01 00 00 00 00 00 00 00 13 00 00 00 00 01 00 00 00 00 60 c9 2d 99
18 15 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 26 f4 91 fe 4c 53 4d 4b 56 53 53 54
```

#### Reserved per-file Bloom format (M3 proposal)

The optional block payload would be `version:u8=1 probes:u8 reserved:Fixed16=0 bit_count:Fixed32 distinct_key_count:Fixed64 bitmap[bit_count/8]`. Version controls the hashing and sizing rules. An M3 writer using v1 would take bits per key b in 1..44 (zero emits the absent handle); set probes to `max(1, floor(693147*b/1000000))` (up to 30). Deduplicate consecutive equal user keys across blocks, including deletions. Use `bit_count = round_up_to_8(max(64, distinct_key_count*b))` with checked arithmetic and the filter payload cap. If the filter would exceed the cap the writer omits it. Require a nonzero distinct count in a present filter, at least 64 bits, a byte-aligned bit count, zero reserved bits, legal probes and exact bitmap length.

Hash each raw user key using unsigned FNV-1a 64: start at 14695981039346656037; for each unsigned byte XOR then multiply by 1099511628211 modulo 2⁶⁴. Set start to low32(hash) modulo bit_count and step to `(high32(hash) | 1)` modulo bit_count. For probes i from 0 use `(start + i*step) % bit_count`, with wide checked arithmetic. Bit p is byte `p/8`, mask `1 << (p%8)`. A zero probe bit is definite absence only after verifying the filter's trailer CRC and all structural fields. A present malformed filter must propagate corruption. A future reader must never use an unknown filter as a negative. M2 emits no filter bytes.

### MANIFEST v1

Use the M1 32 KiB physical WAL framing, CRC mask, fragment handling and 128 MiB logical-record limit. Each logical record consists of an unsigned one-byte tag and the exact payload fields below. The framing supports a 128 MiB WAL cap. Supply a 256 KiB role-specific cap to the manifest fragment assembler and enforce it before allocation or copy, including when classifying partial headers. Enforce the existing 128 MiB cap for WAL streams. There is no record padding beyond the physical WAL rules. A logical record can span multiple physical fragments. The committed prefix starts with exactly one complete snapshot followed by zero or more complete edits. Physical bytes outside that prefix have no metadata authority.

Notation U64 is Fixed64; Key is canonical `Varint32 length || internal_key_bytes`, with length 8..65,544 and full validated M1 internal key. Table descriptors use the following field order:

```text
file_id:U64 | file_size:U64 | generation_first:U64 | generation_last:U64
entries:U64 | min_sequence:U64 | max_sequence:U64 | smallest:Key | largest:Key
```

Smallest and largest are inclusive in internal-key order. Both endpoint keys have sequences inside the descriptor's sequence bounds, which in turn lie inside the inclusive generation band. Entry count is positive and at most the band width. Comparator-equal extrema are legal exactly for a one-entry table. File size is positive and bounded by the SSTable limit. Full verification computes exact extrema and counts from data. Generations are in increasing sequence order in persisted metadata, and file descriptors within a generation follow increasing internal-key range (and increasing output ID). Successive descriptors in one generation have disjoint internal-key extents. The generation bands partition 1 through F (empty if F=0). Sum entry counts within each band with checked arithmetic and require equality to the band width. These checks do not prove global sequence uniqueness in arbitrary corrupted data; the builder preserves input mutations one-for-one, and recovery and verification reject detectable inconsistencies. IDs are unique among live objects, including the selected manifest and its WAL references.

| Tag (hex) | Name | Payload after tag |
| --- | --- | --- |
| 01 | SnapshotBegin | `magic[8]="LSMKVMAN" \| version:Fixed32=1 \| F:U64 \| A:U64 \| B:U64 \| T:U64 \| N:U64 \| table_count:U64` |
| 02 | SnapshotTable | One table descriptor |
| 03 | SnapshotEnd | `table_count:U64`, matching Begin and the number seen |
| 04 | Rotate | `old_active:U64 \| new_active:U64 \| sealed_through:U64 \| next_file:U64` |
| 05 | FlushBegin | `sealed_wal:U64 \| active_wal:U64 \| flushed_through:U64 \| next_file:U64 \| table_count:U64` |
| 06 | FlushTable | One table descriptor |
| 07 | FlushCommit | `sealed_wal:U64 \| flushed_through:U64 \| table_count:U64`, matching Begin and the count seen |

F is the flushed-through sequence, A is the active WAL, B is zero or the sealed WAL, T is zero when B is absent and the sealed endpoint otherwise, and N is the next-file floor. A is nonzero. When present, B < A and F < T. Sequence fields are at most 2⁵⁶−1 and sequences embedded in stored keys are nonzero. All live IDs are below N. An unknown SnapshotBegin version with the correct magic is unsupported. Unknown tags under the v1 schema, invalid mode transitions and trailing bytes are corruption. Read descriptor streams incrementally without preallocating based on an untrusted declared count.

Rotate requires no previously sealed WAL, old_active=A, new_active≥N, and F<sealed_through. The edit carries a new allocation floor greater than new_active. Apply B=old_active, A=new_active, T=sealed_through and N=next_file; F and inventory remain fixed. FlushBegin requires B present and identifiers matching B and A, flushed_through=T, a positive table_count and a strictly increased allocation floor. Each FlushTable is in generation [F+1,T] and has old N≤file_id<next_file. FlushCommit applies the complete pending generation and sets F=T, B=T=0, N=next_file, preserving A. Reject any interleaving, mismatched fields, extra descriptor or invalid complete record, including at EOF. Levels deeper than L0 and delete-file edits have no encoding in v1. Dense sequence coverage is an M2 manifest invariant. Standalone SST v1 supports sparse sequence sets and can be reused by compaction with a versioned metadata extension.

E comes only from checksummed CURRENT accepted by the guard check. A complete snapshot is mandatory before applying edits. Replay exactly bytes [0,E), requiring E to equal the physical end of SnapshotEnd, Rotate or FlushCommit, with every prior record complete and valid and no transaction open. A manifest shorter than E is Corruption, including a truncation at a previously valid transaction boundary. A complete invalid record or incomplete framing within [0,E) is Corruption. Never scan, interpret or compare bytes after E, in either recovery mode. They may contain complete but unpublished edits, fragments, garbage or holes. Open publishes a fresh numbered manifest snapshot with a new E and P, preserving old dependencies through the guard barrier. During a live handle append only at the last successfully published E and only with clean exact physical extent.

### M2 WAL use

The M1 physical and batch bytes are unchanged. A WAL append reports the checked absolute byte end of the completed logical record; a partial append does not produce a fence. The manifest names the exact active and optional sealed WALs. A sealed WAL must have clean framing through physical EOF and last sequence T, including all operations through T. Closed, fully synced WAL contents must never be edited. Validate the active prefix [0,W) using the absolute block alignment and D before considering any suffix. Record boundaries, type, CRC, canonical complete WriteBatch decode and sequence continuity are mandatory in that prefix. For an empty fenced prefix require W=0 and D=S.

Above W, retain the longest contiguous stream of valid complete batches starting at D+1. Never scan beyond the first bad logical record. With `paranoid_checks=true` fail on any malformed, checksum-failed, discontinuous or structurally incomplete suffix. Otherwise truncate the invalid remainder on the same validated stable append handle, to the end of the last complete batch or W. A real read error, apparent concurrent extent change, or resource failure always fails without suffix repair. Clean legal padding at physical EOF can remain; append follows the actual checked physical extent and W ends at a logical batch. Sync after replay/repair and verify extent. Refresh publishes a fence for the last complete batch now synced. A file shorter than W is always Corruption, even at a valid earlier batch boundary. Never read an unreferenced log as a recovery source. A legacy M1 WAL starts at sequence 1 and must pass the stricter adoption preflight before any publication.
