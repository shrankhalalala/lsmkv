#ifndef LSMKV_DB_WRITE_BATCH_INTERNAL_H_
#define LSMKV_DB_WRITE_BATCH_INTERNAL_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "db/internal_key.h"
#include "lsmkv/write_batch.h"
#include "util/storage_limits.h"

namespace lsmkv {

inline constexpr std::uint32_t kMaxBatchOperations = 1U << 20;
inline constexpr std::uint32_t kMaxWriteValueSize = 64U << 20;
inline constexpr std::size_t kBatchHeaderSize = 12;

// The body size excludes the fixed header. Output is unchanged on failure.
bool MeasureBatchAppend(ValueType type, std::size_t key_size,
                        std::size_t value_size, std::uint32_t count,
                        std::size_t body_size,
                        std::size_t& added_bytes) noexcept;

struct BatchOperation {
  ValueType type;
  Slice key;
  Slice value;
};

class BatchCursor {
 public:
  // Views borrow the original immutable input bytes.
  bool Next(BatchOperation& operation) noexcept;

 private:
  friend class DecodedBatch;
  explicit BatchCursor(Slice operations) : remaining_(operations) {}
  Slice remaining_;
};

class DecodedBatch {
 public:
  SequenceNumber first_sequence() const noexcept { return first_; }
  SequenceNumber last_sequence() const noexcept { return last_; }
  std::uint32_t count() const noexcept { return count_; }
  BatchCursor Operations() const noexcept { return BatchCursor(operations_); }

 private:
  friend Status DecodeWriteBatch(Slice, DecodedBatch&);
  Slice operations_;
  SequenceNumber first_ = 0;
  SequenceNumber last_ = 0;
  std::uint32_t count_ = 0;
};

struct WriteBatchAccess {
  static Status Validate(const WriteBatch& batch);
  static std::uint32_t Count(const WriteBatch& batch) noexcept;
  // Empty batches have no WAL representation. Validate and handle zero
  // operations before invoking Encode or requesting a sequence range.
  static Status Encode(const WriteBatch& batch, SequenceNumber first,
                       std::string& output);
};

// Validates the whole record before exposing a cursor. The decoded batch and
// its cursors borrow input's live immutable bytes. Errors preserve output.
Status DecodeWriteBatch(Slice input, DecodedBatch& output);

}  // namespace lsmkv

#endif  // LSMKV_DB_WRITE_BATCH_INTERNAL_H_
