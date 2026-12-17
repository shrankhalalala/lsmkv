#include "wal/log_writer.h"

#include <algorithm>
#include <new>
#include <utility>

#include "util/posix_io.h"
#include "wal/log_reader.h"

namespace lsmkv::wal {

Status RecordEnd(std::uint64_t start, std::size_t bytes,
                 std::uint64_t& output) {
  if (bytes > kMaxLogicalRecordSize) return Status::InvalidArgument();
  auto end = start;
  for (;;) {
    const auto room = kBlockSize - static_cast<std::size_t>(end % kBlockSize);
    const auto fragment =
        room < kHeaderSize ? 0 : std::min(bytes, room - kHeaderSize);
    const auto step = room < kHeaderSize ? room : kHeaderSize + fragment;
    if (end > posix::kMaxOffset || step > posix::kMaxOffset - end)
      return Status::ResourceExhausted();
    end += step;
    bytes -= fragment;
    if (room >= kHeaderSize && bytes == 0) break;
  }
  output = end;
  return Status::OK();
}

LogWriter::LogWriter(std::unique_ptr<WritableFile> file, std::uint64_t extent)
    : file_(std::move(file)), extent_(extent) {}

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
    output.reset(new LogWriter(std::move(file), actual));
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
  extent_ += kHeaderSize + payload.size();
  return Status::OK();
}

Status LogWriter::Append(Slice record) {
  if (!file_ || failed_) return Status::IOError("WAL writer unavailable");
  std::uint64_t end = 0;
  auto predicted = PredictEnd(record.size(), end);
  if (!predicted.ok()) return predicted;
  bool beginning = true;
  do {
    const auto leftover =
        kBlockSize - static_cast<std::size_t>(extent_ % kBlockSize);
    if (leftover < kHeaderSize) {
      if (leftover != 0) {
        constexpr char padding[kHeaderSize - 1] = {};
        auto status = file_->Append(Slice(padding, leftover));
        if (!status.ok()) {
          failed_ = true;
          return status;
        }
      }
      extent_ += leftover;
    }
    const auto bytes =
        std::min(record.size(),
                 kBlockSize - static_cast<std::size_t>(extent_ % kBlockSize) -
                     kHeaderSize);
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

Status LogWriter::PredictEnd(std::size_t bytes, std::uint64_t& output) const {
  return RecordEnd(extent_, bytes, output);
}

Status LogWriter::AppendChecked(Slice record, std::uint64_t expected_end) {
  auto status = Append(record);
  if (!status.ok()) return status;
  std::uint64_t actual = 0;
  status = file_->Size(actual);
  if (status.ok() && (actual != expected_end || extent_ != expected_end))
    status = Status::IOError("WAL append endpoint mismatch");
  if (!status.ok()) failed_ = true;
  return status;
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
