#include "wal/log_recovery.h"

#include <new>
#include <utility>

namespace lsmkv::wal {

Status InspectLog(const RandomAccessFile& file, RecoveryOptions options,
                  RecoveryReport& output, const BatchConsumer& consume) {
  LogReader reader(file);
  RecoveryReport report;
  try {
    for (;;) {
      LogRecord record;
      auto status = reader.Next(record);
      if (!status.ok()) return status;
      if (record.kind != ReadKind::kRecord) {
        if (record.kind == ReadKind::kIncompleteTail && options.paranoid) {
          return Status::Corruption("incomplete WAL tail in paranoid mode");
        }
        report.tail = record.kind;
        report.observed_size = reader.extent();
        std::uint64_t actual = 0;
        status = file.Size(actual);
        if (!status.ok()) return status;
        if (actual != report.observed_size) {
          return Status::IOError("WAL changed during inspection");
        }
        output = report;
        return Status::OK();
      }

      DecodedBatch batch;
      status = DecodeWriteBatch(Slice(record.bytes), batch);
      if (!status.ok()) return status;
      // last_sequence is bounded by the 56-bit batch decoder.
      if (batch.first_sequence() != report.last_sequence + 1) {
        return Status::Corruption("noncontiguous M1 WAL sequence");
      }
      if (consume) {
        status = consume(batch);
        if (!status.ok()) return status;
      }
      report.last_sequence = batch.last_sequence();
      report.last_validated_end = record.end_offset;
    }
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  }
}

Status LogRecovery::Reopen(std::unique_ptr<WritableFile> file,
                           RecoveryOptions options, RecoveryReport& report,
                           std::unique_ptr<LogWriter>& writer,
                           const BatchConsumer& consume) {
  if (!file) return Status::InvalidArgument();
  RecoveryReport inspected;
  auto status = InspectLog(*file, options, inspected, consume);
  if (!status.ok()) return status;

  auto append_offset = inspected.observed_size;
  if (inspected.needs_repair()) {
    append_offset = inspected.last_validated_end;
    status = file->Truncate(append_offset);
    if (!status.ok()) return status;
  }
  // A clean read can follow an earlier truncate whose sync failed. Confirm
  // the extent at the requested durability boundary on every recovery open.
  status = file->Sync();
  if (!status.ok()) return status;
  status = LogWriter::AtValidatedOffset(std::move(file), append_offset, writer);
  if (status.ok()) report = inspected;
  return status;
}

}  // namespace lsmkv::wal
