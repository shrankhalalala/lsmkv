#ifndef LSMKV_OPTIONS_H_
#define LSMKV_OPTIONS_H_

#include <cstddef>

#include "lsmkv/env.h"

namespace lsmkv {

class Snapshot;

struct Options {
  // These tuning fields are reserved for later milestones. M1 keeps all
  // versions in one MemTable and has no flush, SSTable, or block cache.
  std::size_t write_buffer_size = 4U << 20;
  std::size_t block_size = 4096;
  int block_restart_interval = 16;
  int bloom_bits_per_key = 10;
  std::size_t block_cache_bytes = 8U << 20;
  int level0_compaction_trigger = 4;
  int level0_slowdown_trigger = 8;
  int level0_stop_trigger = 12;
  int max_levels = 7;
  std::size_t level1_max_bytes = 10U << 20;
  std::size_t target_file_size = 2U << 20;

  bool create_if_missing = true;
  bool error_if_exists = false;
  // Reject even structurally incomplete EOF tails during replay.
  bool paranoid_checks = false;
  // Borrowed. Keep a custom Env live through DB destruction.
  Env* env = Env::Default();
};

struct WriteOptions {
  bool sync = false;
};

struct ReadOptions {
  const Snapshot* snapshot = nullptr;
  bool verify_checksums = false;
  bool fill_cache = true;  // Advisory. M1 has no block cache.
};

}  // namespace lsmkv

#endif  // LSMKV_OPTIONS_H_
