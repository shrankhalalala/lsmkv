#ifndef LSMKV_WAL_LOG_RECOVERY_H_
#define LSMKV_WAL_LOG_RECOVERY_H_

#include <cstdint>
#include <functional>
#include <memory>

#include "db/write_batch_internal.h"
#include "wal/log_reader.h"
#include "wal/log_writer.h"

namespace lsmkv::wal {

struct RecoveryReport {
  std::uint64_t observed_size = 0;
  std::uint64_t last_validated_end = 0;
  SequenceNumber last_sequence = 0;
  ReadKind tail = ReadKind::kEof;

  bool needs_repair() const noexcept {
    return tail == ReadKind::kIncompleteTail;
  }
};

struct RecoveryOptions {
  bool paranoid = false;
};

// Validated batches borrow the current record during this call. A later
// record can fail the scan. Consumers must stage only private recovery state.
using BatchConsumer = std::function<Status(const DecodedBatch&)>;

// The caller must keep the file stable and hold the appropriate exclusive
// database ownership throughout inspection, repair, and subsequent append.
Status InspectLog(const RandomAccessFile& file, RecoveryOptions options,
                  RecoveryReport& output, const BatchConsumer& consume = {});

class LogRecovery {
 public:
  // Scans, optionally truncates and syncs, then transfers the same open
  // file to a writer. It never accepts an earlier inspection report as
  // authorization to truncate. Failure preserves both outputs.
  static Status Reopen(std::unique_ptr<WritableFile> file,
                       RecoveryOptions options, RecoveryReport& report,
                       std::unique_ptr<LogWriter>& writer,
                       const BatchConsumer& consume = {});
};

}  // namespace lsmkv::wal

#endif  // LSMKV_WAL_LOG_RECOVERY_H_
