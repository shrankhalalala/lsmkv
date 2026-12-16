#ifndef LSMKV_WAL_LOG_READER_H_
#define LSMKV_WAL_LOG_READER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "lsmkv/env.h"
#include "wal/log_format.h"

namespace lsmkv::wal {

enum class ReadKind { kRecord, kEof, kIncompleteTail };

struct LogRecord {
  ReadKind kind = ReadKind::kEof;
  std::string bytes;
  std::uint64_t start_offset = 0;
  std::uint64_t end_offset = 0;
  std::uint64_t last_fragment_offset = 0;
};

// Requires a stable file through the scan. Captures the file extent on the
// first call. On error, Next preserves output and the reader is terminal.
class LogReader {
 public:
  explicit LogReader(const RandomAccessFile& file) : file_(file) {}
  // Strict bounded prefix for metadata. Physical bytes past end are unread.
  LogReader(const RandomAccessFile& file, std::uint64_t end,
            std::size_t logical_limit)
      : file_(file), prefix_end_(end), logical_limit_(logical_limit) {}
  // WAL segment on the original physical block grid. A caller may start
  // at a previously validated complete logical record end.
  LogReader(const RandomAccessFile& file, std::uint64_t begin,
            std::uint64_t end, std::size_t logical_limit)
      : file_(file),
        prefix_end_(end),
        logical_limit_(logical_limit),
        offset_(begin),
        last_record_end_(begin) {}
  LogReader(const RandomAccessFile&&) = delete;

  Status Next(LogRecord& output);
  std::uint64_t extent() const noexcept { return extent_; }
  std::uint64_t last_record_end() const noexcept { return last_record_end_; }
  std::uint64_t position() const noexcept { return offset_; }
  bool source_error() const noexcept { return source_error_; }

 private:
  Status Read(LogRecord& output);
  Status LoadBlock();
  Status End(ReadKind kind, LogRecord& output);
  void Advance(std::size_t count) noexcept;

  const RandomAccessFile& file_;
  const std::uint64_t prefix_end_ = 0;
  const std::size_t logical_limit_ = kMaxLogicalRecordSize;
  std::array<char, kBlockSize> block_;
  std::size_t block_size_ = 0;
  std::size_t in_block_ = 0;
  std::uint64_t offset_ = 0;
  std::uint64_t extent_ = 0;
  std::uint64_t last_record_end_ = 0;
  ReadKind end_ = ReadKind::kRecord;
  bool opened_ = false;
  bool failed_ = false;
  bool source_error_ = false;
};

}  // namespace lsmkv::wal

#endif  // LSMKV_WAL_LOG_READER_H_
