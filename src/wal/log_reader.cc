#include "wal/log_reader.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <utility>

#include "util/coding.h"

namespace lsmkv::wal {
namespace {

bool Allowed(RecordType type, std::size_t length, std::size_t capacity,
             bool collecting) {
  switch (type) {
    case RecordType::kFull:
      return !collecting;
    case RecordType::kFirst:
      return !collecting && (length != 0 || capacity == 0);
    case RecordType::kMiddle:
    case RecordType::kLast:
      return collecting && length != 0;
  }
  return false;
}

bool PlausibleShortHeader(Slice header, std::size_t capacity,
                          std::size_t logical_room, bool collecting) {
  const auto size = header.size();
  std::size_t length = size >= 5 ? header[4] : 0;
  if (size == 6) length |= static_cast<std::size_t>(header[5]) << 8;

  // Check if the observed length bytes can still describe a nonempty
  // fragment, without assuming anything about bytes beyond EOF.
  const auto nonempty_capacity = std::min(capacity, logical_room);
  if (length != 0 && length <= nonempty_capacity) return true;
  if (length == 0 && ((size < 5 && nonempty_capacity > 0) ||
                      (size == 5 && nonempty_capacity >= 256))) {
    return true;
  }
  if (length != 0 || collecting) return false;

  // Only empty records remain possible. Their CRC is already known.
  const auto prefix = Slice(header.data(), std::min(size, std::size_t{4}));
  const auto full = MakeHeader(RecordType::kFull, Slice{});
  if (prefix == Slice(full.data(), prefix.size())) return true;
  const auto first = MakeHeader(RecordType::kFirst, Slice{});
  return capacity == 0 && prefix == Slice(first.data(), prefix.size());
}

}  // namespace

Status LogReader::Next(LogRecord& output) {
  if (failed_) return Status::IOError("WAL reader unavailable");
  try {
    auto status = Read(output);
    if (!status.ok()) failed_ = true;
    return status;
  } catch (const std::bad_alloc&) {
    failed_ = true;
    return Status::ResourceExhausted();
  } catch (const std::length_error&) {
    failed_ = true;
    return Status::ResourceExhausted();
  }
}

Status LogReader::LoadBlock() {
  const auto within = static_cast<std::size_t>(offset_ % kBlockSize);
  const auto wanted = static_cast<std::size_t>(
      std::min<std::uint64_t>(kBlockSize - within, extent_ - offset_));
  std::size_t actual = 0;
  auto status = file_.ReadAt(offset_, block_.data() + within, wanted, actual);
  if (!status.ok() || actual != wanted) {
    source_error_ = true;
    return status.ok() ? Status::IOError("WAL extent changed during read")
                       : std::move(status);
  }
  block_size_ = within + actual;
  in_block_ = within;
  return Status::OK();
}

void LogReader::Advance(std::size_t count) noexcept {
  in_block_ += count;
  offset_ +=
      count;  // Every advancement has been bounded by the observed extent.
}

Status LogReader::End(ReadKind kind, LogRecord& output) {
  end_ = kind;
  output = LogRecord{};
  output.kind = kind;
  return Status::OK();
}

Status LogReader::Read(LogRecord& output) {
  if (end_ != ReadKind::kRecord) return End(end_, output);
  if (!opened_) {
    auto status = file_.Size(extent_);
    if (!status.ok()) {
      source_error_ = true;
      return status;
    }
    if (prefix_end_ != 0) {
      if (extent_ < prefix_end_) {
        source_error_ = true;
        return Status::Corruption("short log prefix");
      }
      extent_ = prefix_end_;
    }
    if (offset_ > extent_) return Status::Corruption("invalid WAL range");
    opened_ = true;
  }

  std::string assembled;
  bool collecting = false;
  std::uint64_t logical_start = offset_;
  while (offset_ < extent_) {
    if (in_block_ == block_size_) {
      auto status = LoadBlock();
      if (!status.ok()) return status;
    }
    const std::size_t available = block_size_ - in_block_;
    const std::size_t block_remaining = kBlockSize - in_block_;
    const char* const data = block_.data() + in_block_;

    if (block_remaining < kHeaderSize) {
      if (!std::all_of(data, data + available, [](char c) { return c == 0; })) {
        return Status::Corruption("nonzero WAL padding");
      }
      Advance(available);
      if (available < block_remaining)
        return End(ReadKind::kIncompleteTail, output);
      continue;
    }
    const std::size_t capacity = block_remaining - kHeaderSize;
    if (available < kHeaderSize) {
      if (!PlausibleShortHeader(Slice(data, available), capacity,
                                logical_limit_ - assembled.size(),
                                collecting)) {
        return Status::Corruption("impossible WAL header prefix");
      }
      return End(ReadKind::kIncompleteTail, output);
    }

    Slice header(data, kHeaderSize);
    std::uint32_t stored_checksum = 0;
    if (!coding::ConsumeFixed32(header, stored_checksum)) {
      return Status::Corruption("invalid WAL checksum field");
    }
    const auto length = static_cast<std::size_t>(header[0]) |
                        (static_cast<std::size_t>(header[1]) << 8);
    const auto type = static_cast<RecordType>(header[2]);
    if (length > capacity || !Allowed(type, length, capacity, collecting)) {
      return Status::Corruption("invalid WAL fragment length or transition");
    }
    const bool final = type == RecordType::kFull || type == RecordType::kLast;
    const auto logical_room = logical_limit_ - assembled.size();
    if (length > logical_room || (!final && length == logical_room)) {
      return Status::Corruption("WAL logical record exceeds limit");
    }
    if (length > available - kHeaderSize) {
      return End(ReadKind::kIncompleteTail, output);
    }
    const Slice payload(data + kHeaderSize, length);
    if (FragmentChecksum(data[6], payload) != stored_checksum) {
      return Status::Corruption("WAL fragment checksum mismatch");
    }
    const auto fragment_start = offset_;
    if (!collecting) logical_start = fragment_start;
    const auto required = assembled.size() + length;
    if (required > assembled.capacity()) {
      assembled.reserve(std::max(
          required, std::min(logical_limit_, 2 * assembled.capacity())));
    }
    assembled.append(payload.data(), payload.size());
    Advance(kHeaderSize + length);
    if (final) {
      last_record_end_ = offset_;
      output = {ReadKind::kRecord, std::move(assembled), logical_start, offset_,
                fragment_start};
      return Status::OK();
    }
    collecting = true;
  }
  return End(collecting ? ReadKind::kIncompleteTail : ReadKind::kEof, output);
}

}  // namespace lsmkv::wal
