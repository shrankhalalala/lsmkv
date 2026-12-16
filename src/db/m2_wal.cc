#include "db/m2_wal.h"

#include <utility>

#include "db/write_batch_internal.h"
#include "metadata/format.h"
#include "wal/log_reader.h"

namespace lsmkv::m2 {
namespace {

enum class TailPolicy { kStrict, kRepair };

Status Malformed(const std::string& basename, std::uint64_t offset,
                 WalRole role, const Status& reason) {
  auto message = basename + " at byte " + std::to_string(offset) + ": " +
                 reason.ToString();
  if (role == WalRole::kLegacy) {
    message +=
        ". See docs/m2-storage-spec.md#m1-adoption-and-operator-repair for the "
        "offline separate-copy procedure";
  }
  return Status::Corruption(message);
}

Status Scan(const RandomAccessFile& file, std::uint64_t from, std::uint64_t to,
            const std::string& basename, WalRole role, TailPolicy policy,
            SequenceNumber ceiling, MemTable& table, WalPlan& plan) {
  if (from == to) return Status::OK();
  wal::LogReader reader(file, from, to, kMaxLogicalRecordSize);
  for (;;) {
    wal::LogRecord record;
    auto status = reader.Next(record);
    std::uint64_t failure_offset = reader.position();
    if (reader.source_error() || (!status.ok() && !status.IsCorruption()))
      return status;
    if (status.ok()) {
      if (record.kind == wal::ReadKind::kEof) return Status::OK();
      if (record.kind == wal::ReadKind::kIncompleteTail) {
        status = Status::Corruption("incomplete WAL tail");
      } else {
        failure_offset = record.start_offset;
        DecodedBatch batch;
        status = DecodeWriteBatch(Slice(record.bytes), batch);
        if (status.ok() && batch.first_sequence() != plan.sequence + 1)
          status = Status::Corruption("noncontiguous WAL sequence");
        if (status.ok() && batch.last_sequence() > ceiling)
          status = Status::Corruption(
              "WAL batch crosses required sequence endpoint");
        if (status.ok()) {
          MemTable::PreparedBatch candidate;
          status = table.PrepareBatch(batch, candidate);
          if (!status.ok()) return status;
          table.PublishPreparedBatch(candidate);
          plan.batch_end = record.end_offset;
          plan.sequence = batch.last_sequence();
          continue;
        }
        if (!status.IsCorruption()) return status;
      }
    }
    auto fault = Malformed(basename, failure_offset, role, status);
    if (policy == TailPolicy::kStrict) return fault;
    plan.discarded = std::move(fault);
    return Status::OK();
  }
}

Status VerifyExtent(const RandomAccessFile& file, std::uint64_t wanted) {
  std::uint64_t current = 0;
  auto status = file.Size(current);
  if (status.ok() && current != wanted)
    return Status::IOError("WAL extent changed");
  return status;
}

}  // namespace

Status InspectWal(const RandomAccessFile& file, const std::string& basename,
                  const WalExpectation& expected, MemTable& table,
                  WalPlan& output) {
  WalPlan plan;
  plan.sequence = expected.seed;
  auto status = file.Size(plan.physical);
  if (!status.ok()) return status;
  if (plan.physical > metadata::kMaxOffset)
    return Status::Corruption("WAL extent out of range");
  const bool active = expected.role == WalRole::kActive ||
                      expected.role == WalRole::kBootstrapActive;
  if (active && expected.end > plan.physical)
    return Status::Corruption("active WAL shorter than durable endpoint");
  const auto first_end = active ? expected.end : plan.physical;
  const auto ceiling = active || expected.role == WalRole::kSealed
                           ? expected.durable
                           : kMaxSequenceNumber;
  status = Scan(file, 0, first_end, basename, expected.role,
                TailPolicy::kStrict, ceiling, table, plan);
  if (!status.ok()) return status;
  if (active &&
      (plan.batch_end != expected.end || plan.sequence != expected.durable))
    return Status::Corruption("active WAL durable byte/sequence mismatch");
  if (expected.role == WalRole::kSealed && plan.sequence != expected.durable)
    return Status::Corruption("sealed WAL sequence endpoint mismatch");
  if (expected.role == WalRole::kBootstrapActive) {
    // Only legal complete padding can follow a pending bootstrap fence.
    // Scan it strictly and reject even a single extra complete batch.
    status = Scan(file, expected.end, plan.physical, basename, expected.role,
                  TailPolicy::kStrict, expected.durable, table, plan);
  } else if (expected.role == WalRole::kActive) {
    const auto policy =
        expected.paranoid ? TailPolicy::kStrict : TailPolicy::kRepair;
    status = Scan(file, expected.end, plan.physical, basename, expected.role,
                  policy, kMaxSequenceNumber, table, plan);
  }
  if (!status.ok()) return status;
  status = VerifyExtent(file, plan.physical);
  if (status.ok()) output = std::move(plan);
  return status;
}

Status SyncRecoveredWal(WritableFile& inspected, const WalPlan& plan) {
  auto status = VerifyExtent(inspected, plan.physical);
  if (!status.ok()) return status;
  const bool repair = !plan.discarded.ok();
  if (repair) status = inspected.Truncate(plan.batch_end);
  if (status.ok()) status = inspected.Sync();
  if (status.ok())
    status = VerifyExtent(inspected, repair ? plan.batch_end : plan.physical);
  return status;
}

}  // namespace lsmkv::m2
