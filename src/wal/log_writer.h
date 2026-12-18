#ifndef LSMKV_WAL_LOG_WRITER_H_
#define LSMKV_WAL_LOG_WRITER_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "lsmkv/env.h"
#include "wal/log_format.h"

namespace lsmkv::wal {

class LogRecovery;

// Predict the physical boundary of a complete logical record.
Status RecordEnd(std::uint64_t start, std::size_t bytes, std::uint64_t& output);

// A serialized writer over an exclusively owned append handle. A failed
// append or sync poisons the writer, even if some of its bytes reached disk.
class LogWriter {
 public:
  LogWriter(const LogWriter&) = delete;
  LogWriter& operator=(const LogWriter&) = delete;

  static Status Create(std::unique_ptr<WritableFile> file,
                       std::unique_ptr<LogWriter>& output);
  // Validate an existing generic WAL completely before appending. A torn
  // tail requires validated logical-batch recovery, never a raw append.
  static Status OpenExisting(std::unique_ptr<WritableFile> file,
                             std::unique_ptr<LogWriter>& output);

  Status Append(Slice record);
  Status PredictEnd(std::size_t bytes, std::uint64_t& output) const;
  Status AppendChecked(Slice record, std::uint64_t expected_end);
  Status Sync();
  Status Close();
  bool failed() const noexcept { return failed_; }
  // Caller has validated the complete logical prefix and owns serialization.
  // Refuses any physical suffix or shorter handle.
  static Status AtValidatedOffset(std::unique_ptr<WritableFile> file,
                                  std::uint64_t expected_size,
                                  std::unique_ptr<LogWriter>& output);

 private:
  friend class LogRecovery;
  LogWriter(std::unique_ptr<WritableFile> file, std::uint64_t extent);
  Status Emit(RecordType type, Slice payload);

  std::unique_ptr<WritableFile> file_;
  std::uint64_t extent_;
  bool failed_ = false;
};

}  // namespace lsmkv::wal

#endif  // LSMKV_WAL_LOG_WRITER_H_
