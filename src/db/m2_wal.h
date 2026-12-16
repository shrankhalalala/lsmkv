#ifndef LSMKV_DB_M2_WAL_H_
#define LSMKV_DB_M2_WAL_H_

#include "lsmkv/env.h"
#include "memtable/memtable.h"

namespace lsmkv::m2 {

enum class WalRole { kLegacy, kSealed, kActive, kBootstrapActive };

struct WalExpectation {
  WalRole role;
  SequenceNumber seed;
  SequenceNumber durable;
  std::uint64_t end;
  bool paranoid = false;
};

struct WalPlan {
  std::uint64_t physical = 0;
  std::uint64_t batch_end = 0;
  SequenceNumber sequence = 0;
  // When present, discard [batch_end, physical) on the inspected handle.
  Status discarded;
};

Status InspectWal(const RandomAccessFile& file, const std::string& basename,
                  const WalExpectation& expected, MemTable& private_table,
                  WalPlan& output);
Status SyncRecoveredWal(WritableFile& inspected, const WalPlan& plan);

}  // namespace lsmkv::m2

#endif  // LSMKV_DB_M2_WAL_H_
