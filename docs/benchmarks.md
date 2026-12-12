# Benchmarks

Milestone 0 integrates Google Benchmark in the Release build. Benchmark workloads and measured results are pending.

## Planned methodology

- Record CPU, memory, OS and kernel, filesystem, storage device, toolchain, build preset, git revision, and power state.
- Record key/value sizes, dataset size, seed, threads, cache settings, durability settings, warmup, and timed run length. On the fanless M2, record cooldown intervals and keep runs within the specification's approximate 1.5 GB RSS budget.
- Run dedicated baseline executables for LevelDB and RocksDB on the same host. Record their versions, invocation, and matching settings. Compare macOS `F_FULLFSYNC` and Linux `fdatasync` results with the effective sync behavior clearly labeled.
- Publish exact reproduction commands with throughput, latency percentiles, write amplification, and space amplification as applicable.

## Results

No benchmark results have been collected.
