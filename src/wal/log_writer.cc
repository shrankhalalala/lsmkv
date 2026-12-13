#include "wal/log_writer.h"

#include <algorithm>
#include <new>
#include <utility>

#include "wal/log_reader.h"

namespace lsmkv::wal {

LogWriter::LogWriter(std::unique_ptr<WritableFile> file,
                     std::size_t block_offset)
    : file_(std::move(file)), block_offset_(block_offset) {}

Status LogWriter::Create(std::unique_ptr<WritableFile> file,
                         std::unique_ptr<LogWriter>& output) {
  return AtValidatedOffset(std::move(file), 0, output);
}

Status LogWriter::OpenExisting(std::unique_ptr<WritableFile> file,
                               std::unique_ptr<LogWriter>& output) {
  if (!file) return Status::InvalidArgument();
  std::uint64_t extent;
  {
    LogReader reader(*file);
    for (;;) {
      LogRecord record;
      auto status = reader.Next(record);
      if (!status.ok()) return status;
      if (record.kind == ReadKind::kIncompleteTail) {
        return Status::Corruption("incomplete WAL tail");
      }
      if (record.kind == ReadKind::kEof) {
        extent = reader.extent();
        break;
      }
    }
  }
  return AtValidatedOffset(std::move(file), extent, output);
}

Status LogWriter::AtValidatedOffset(std::unique_ptr<WritableFile> file,
                                    std::uint64_t expected_size,
                                    std::unique_ptr<LogWriter>& output) {
  if (!file) return Status::InvalidArgument();
  std::uint64_t actual = 0;
  auto status = file->Size(actual);
  if (!status.ok()) return status;
  if (actual != expected_size)
    return Status::IOError("WAL extent differs from validated offset");
  try {
    output.reset(new LogWriter(std::move(file),
                               static_cast<std::size_t>(actual % kBlockSize)));
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

Status LogWriter::Emit(RecordType type, Slice payload) {
  const auto header = MakeHeader(type, payload);
  auto status = file_->Append(Slice(header.data(), header.size()));
  if (status.ok() && !payload.empty()) {
    status = file_->Append(payload);
  }
  if (!status.ok()) {
    failed_ = true;
    return status;
  }
  block_offset_ += kHeaderSize + payload.size();
  return Status::OK();
}

Status LogWriter::Append(Slice record) {
  if (!file_ || failed_) return Status::IOError("WAL writer unavailable");
  if (record.size() > kMaxLogicalRecordSize) return Status::InvalidArgument();
  bool beginning = true;
  do {
    const auto leftover = kBlockSize - block_offset_;
    if (leftover < kHeaderSize) {
      if (leftover != 0) {
        constexpr char padding[kHeaderSize - 1] = {};
        auto status = file_->Append(Slice(padding, leftover));
        if (!status.ok()) {
          failed_ = true;
          return status;
        }
      }
      block_offset_ = 0;
    }
    const auto bytes =
        std::min(record.size(), kBlockSize - block_offset_ - kHeaderSize);
    const bool ending = bytes == record.size();
    const auto type = beginning
                          ? (ending ? RecordType::kFull : RecordType::kFirst)
                          : (ending ? RecordType::kLast : RecordType::kMiddle);
    // At exactly seven bytes left, a nonempty new record starts with an
    // empty FIRST, and the next loop moves to the following block.
    auto status = Emit(type, Slice(record.data(), bytes));
    if (!status.ok()) return status;
    record.remove_prefix(bytes);
    beginning = false;
  } while (!record.empty());
  return Status::OK();
}

Status LogWriter::Sync() {
  if (!file_ || failed_) return Status::IOError("WAL writer unavailable");
  auto status = file_->Sync();
  if (!status.ok()) failed_ = true;
  return status;
}

Status LogWriter::Close() {
  if (!file_) return Status::OK();
  auto file = std::move(file_);
  auto status = file->Close();
  if (!status.ok()) failed_ = true;
  return status;
}

}  // namespace lsmkv::wal
