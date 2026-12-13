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

The persistent regular `LOCK` file names the inode used for advisory ownership. There is no encoded lock payload. The sole WAL contains every batch since sequence one. A verified empty directory can initialize when creation is enabled. A pre-existing LOCK-only directory, a log without LOCK, and unexpected entries fail closed. `CURRENT` and names beginning with `MANIFEST-` identify an unsupported format. A failed creation can leave filesystem entries in place. A later open of the complete layout re-establishes namespace synchronization and validates the WAL before use. A failed reopen after successful tail truncation may leave the shorter WAL on disk. The next successful open validates and synchronizes its extent before accepting appends.

## Later format work

| Format | Phase | Details still to document with code |
| --- | --- | --- |
| SSTable | M2 | Blocks, restart arrays, handles, trailers, footer, and validation |
| MANIFEST and CURRENT | M2 | VersionEdit fields, legacy WAL migration, and publication ordering |
| Bloom filter block | M3 | Hash and probe derivation, filter serialization, and disabled-filter encoding |
