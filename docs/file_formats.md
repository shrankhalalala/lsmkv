# Binary file formats

M1.1 implements the coding and checksum primitives below. M1.2 implements the internal-key format. The repository has no database files yet. The [project specification](../PROJECT_A_LSM_KV_SPEC.md) remains the reference for higher-level formats.

## Implemented primitives

| Format | Bytes | Example |
| --- | --- | --- |
| Fixed32 | Four bytes, least significant first | `0x12345678 → 78 56 34 12` |
| Fixed64 | Eight bytes, least significant first | `0x0123456789ABCDEF → EF CD AB 89 67 45 23 01` |
| Varint32/64 | Seven low-order bits per byte, least significant group first. The high bit is 1 on every nonterminal byte. | `0 → 00`, `127 → 7F`, `128 → 80 01`, `300 → AC 02` |
| Length-prefixed bytes | Canonical Varint32 byte count followed by exactly that many bytes | `a\\0b → 03 61 00 62`; empty is `00` |

Varint32 has at most five bytes. The fifth payload is at most `0x0F`. Varint64 has at most ten bytes. The tenth payload is at most `0x01`. The final byte must clear the continuation bit. A multi-byte encoding with a zero terminal payload is noncanonical and is rejected. Decoders require the full field and leave both cursor and output unchanged on truncation, overflow, noncanonical encodings, or a length above the caller's limit. On success they consume that field and preserve trailing bytes. A decoded Slice borrows the original byte storage.

CRC32C uses the Castagnoli polynomial `0x1EDC6F41` (reflected `0x82F63B78`). Initialize the register to all ones with reflected input and XOR the state with all ones on return. An empty input has checksum zero. Incremental extension accepts an already finalized checksum. The planned stored checksum mask rotates the finalized value right by 15 and adds `0xA282EAD8` modulo 2³². Unmask subtracts that constant and rotates left by 15. Record readers will decode the stored checksum as fixed little-endian before comparing.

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

Decode from a bounded record Slice. Truncation, excess bytes, noncanonical or oversized lengths, invalid trailers, and nonempty deletion values return Corruption and preserve the output. The skip list compares a previously validated internal-key subspan and retains the bounded full record for value access. Node metadata and alignment gaps are outside the entry layout. This encoding lives in RAM in M1.3.

## Planned M1 directory and WAL

M1 uses `LOCK` and `000001.log` until M2 adds CURRENT/MANIFEST. Each 32 KiB physical block contains fragments with a seven-byte header. Header offsets are 0–3 for masked CRC32C of type byte plus payload, 4–5 for the little-endian payload length, and 6 for type. The planned type values are 1 (FULL), 2 (FIRST), 3 (MIDDLE), and 4 (LAST). Fill any block remainder smaller than seven bytes with zeros. With exactly seven bytes left and a new nonempty record, emit a zero-payload FIRST to occupy the rest of the block and continue at the next block. Other zero-length physical fragments are invalid for this batch format. A fragment length cannot exceed the bytes available in its physical block.

A logical batch will begin with fixed64 first sequence at offset 0 and fixed32 positive entry count at offset 8. Entries begin at offset 12 and carry a type byte, a Varint32-length-prefixed binary key, and a Varint32-length-prefixed binary value for a put. Deletions use type 0 and put uses type 1. Planned limits are 128 MiB per logical batch, 1,048,576 entries, 64 KiB per key, and 64 MiB per value. Every record must decode exactly to its declared count and exhaust its payload. The complete batch must validate before replay mutates the recovery MemTable. The framing layer's empty-record test in §8 is separate from the DB batch contract, which requires a positive count.

Recovery tracks the end of the last validated logical record, including all its fragments. Normal mode can truncate an EOF-incomplete append to that offset and resume at the correct block position after repair. Paranoid mode reports the incomplete tail. Both modes reject complete damaged fragments, including checksum mismatches at EOF. See [the recovery decision](design.md#2-single-wal-recovery-before-manifest).

## Later format work

| Format | Phase | Details still to document with code |
| --- | --- | --- |
| SSTable | M2 | Blocks, restart arrays, handles, trailers, footer, and validation |
| MANIFEST and CURRENT | M2 | VersionEdit fields, legacy WAL migration, and publication ordering |
| Bloom filter block | M3 | Hash and probe derivation, filter serialization, and disabled-filter encoding |
