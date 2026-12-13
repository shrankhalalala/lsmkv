#ifndef LSMKV_WRITE_BATCH_H_
#define LSMKV_WRITE_BATCH_H_

#include <cstdint>
#include <string>

#include "lsmkv/slice.h"

namespace lsmkv {

struct WriteBatchAccess;

// Owns an ordered copy of the operations. The void mutators latch the first
// validation or allocation failure. Internal validation then rejects the whole
// batch, including any earlier operations, until Clear. Synchronize mutation
// and access to the same batch externally.
class WriteBatch {
 public:
  WriteBatch() = default;
  WriteBatch(const WriteBatch&) = default;
  WriteBatch& operator=(const WriteBatch&) = default;
  WriteBatch(WriteBatch&& other) noexcept;
  WriteBatch& operator=(WriteBatch&& other) noexcept;

  void Put(const Slice& key, const Slice& value);
  void Delete(const Slice& key);
  void Clear() noexcept;

 private:
  friend struct WriteBatchAccess;
  enum class Error { kNone, kInvalid, kExhausted };
  void Add(bool put, Slice key, Slice value);

  std::string operations_;
  std::uint32_t count_ = 0;
  Error error_ = Error::kNone;
};

}  // namespace lsmkv

#endif  // LSMKV_WRITE_BATCH_H_
