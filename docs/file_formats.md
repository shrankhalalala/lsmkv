# Binary file formats

The [project specification](../PROJECT_A_LSM_KV_SPEC.md) describes the planned encodings. Milestone 0 has no persisted data. Update each section alongside its encoder, decoder, and compatibility tests.

| Format | Planned milestone | Details to pin down |
| --- | --- | --- |
| Internal keys and memtable entries | M1 | Trailer packing, ordering, sequence limits, and bytewise test vectors |
| WAL physical records and batch payloads | M1 | Header and type bytes, endianness, checksum coverage and masking, fragment boundaries, truncation and validation |
| SSTable | M2 | Blocks, restart arrays, handles, trailers, footer, and file validation |
| MANIFEST and CURRENT | M2 | VersionEdit field encoding, recovery validation, and publication ordering |
| Bloom filter block | M3 | Hash and probe derivation, filter serialization, and disabled-filter encoding |

For each format, record byte offsets, limits, a worked byte sequence, and how readers distinguish malformed input from valid end-of-file. Record the compatibility implications of any format change.
