# Benchmarks

Milestone 0 integrates Google Benchmark in the Release build. Benchmark workloads and measured results are pending.

## Planned methodology

- Record CPU, memory, OS and kernel, filesystem, storage device, toolchain, build preset, git revision, and power state.
- Record key/value sizes, dataset size, seed, threads, cache settings, durability settings, warmup, and timed run length. On the fanless M2, record cooldown intervals and keep runs within the specification's approximate 1.5 GB RSS budget.
- Run dedicated baseline executables for LevelDB and RocksDB on the same host. Record their versions, invocation, and matching settings. Compare macOS `F_FULLFSYNC` and Linux `fdatasync` results with the effective sync behavior clearly labeled.
- Publish exact reproduction commands with throughput, latency percentiles, write amplification, and space amplification as applicable.

## Results

### M2.6 private lifecycle sanity probes

Native macOS ARM64 Release probes used isolated databases, 8 KiB values and a 1 MiB write buffer. The 120 synchronized writes averaged 19.145 ms per call and the 2,000 asynchronous writes averaged 0.478 ms per call. The measurements include foreground admission waits. They come from different workloads and concurrent test activity. A separate five-version rollover probe produced two verified SSTables and peaked at 455,360,512 bytes of RSS. The local observations are preliminary and provide no external-engine comparison. [Reproduction and workload results](m2-6-implementation.md#supplemental-native-observations)
