# SSTable verification with sst_dump

Use `sst_dump` to verify a standalone SSTable and inspect its verified summary. The tool opens one regular file read-only through the production Env and checks it with the shared table reader. File contents and directory entries are preserved. The filesystem can update access timestamps.

Keep the input file stable for the duration of verification. Use an immutable SSTable or a stable offline copy. A file being concurrently modified is outside the verification contract.

## Build and run

From the repository root, build the tool with the chosen CMake preset. The executable is at the root of that preset's build directory.

```sh
cmake --preset debug
cmake --build --preset debug --target sst_dump
build/debug/sst_dump --help
build/debug/sst_dump --verify "path with spaces/000007.sst"
```

The supported syntax is `sst_dump --verify FILE` and `sst_dump --help`. Prefix a relative filename beginning with a dash with `./`. The current reader supports the raw, unfiltered `LSMKVSST` version 1 format. Recognized but unsupported versions, compression tags and filters report an error.

## Verify and read the summary

The table reader's Open checks the footer, index and block extents. Indexed lookup checks the data blocks it visits. A checksum-valid but inconsistent index can direct a lazy lookup past a qualifying entry or tombstone. Full Verify reads every data block and checks its checksum, entry structure, ordering and correspondence with the index. `sst_dump --verify` uses that full pass before writing a summary. [Accepted validation boundary](m2-2-assessment.md#deliberate-validation-boundary)

Successful stdout is one `field=value` line per field. It reports `format`, `version`, `file_bytes`, `data_blocks`, `entries`, `min_sequence` and `max_sequence`, followed by the smallest and largest internal-key boundaries. Each boundary has a user key, sequence and type. Reports separate the user-key bytes from the sequence and record type. Counts include historical versions and tombstones. Output is limited to the verified summary and key bounds.

User keys use lowercase hexadecimal with a `0x` prefix. An empty user key is `0x`. Boundary keys are complete, including at the size limit. File paths in errors are quoted. Bytes outside printable ASCII, quotes and backslashes appear as two-digit `\xHH` escapes. This keeps control characters out of terminal output.

## Exit status

| Status | Meaning |
| ---: | --- |
| 0 | Verification finished and the complete summary was written, or the requested help was written. |
| 1 | Open, verification or output failed. Stderr gives the operation and available status. |
| 2 | Invalid usage. The syntax appears on stderr. |

A rejected table produces no summary. An output failure can leave partial stdout and returns status 1, including when a pipe closes. Use the exit status to determine completion. Error diagnostics name the stage and path. Exact block offsets are available only where the reader supplies them. CRC32C checks accidental byte damage. A coordinated, checksum-valid replacement that also satisfies the format's structural checks is outside that integrity guarantee. [Wire format](file_formats.md#sstable-v1-layout)
