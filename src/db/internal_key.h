#ifndef LSMKV_DB_INTERNAL_KEY_H_
#define LSMKV_DB_INTERNAL_KEY_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "lsmkv/slice.h"
#include "lsmkv/status.h"

namespace lsmkv {

using SequenceNumber = std::uint64_t;
inline constexpr SequenceNumber kMaxSequenceNumber =
    (SequenceNumber{1} << 56) - 1;
inline constexpr std::size_t kMaxUserKeySize = 64 * 1024;
inline constexpr std::size_t kInternalKeyTrailerSize = 8;

enum class ValueType : std::uint8_t { kTypeDeletion = 0, kTypeValue = 1 };

struct ParsedInternalKey {
  Slice user_key;  // Borrows the input's bytes.
  SequenceNumber sequence = 0;
  ValueType type = ValueType::kTypeDeletion;
};

struct SequenceRange {
  SequenceNumber first = 0;  // Zero denotes an empty reservation.
  SequenceNumber last = 0;   // An empty reservation retains last_committed.
};

// Computes a range without committing it. An invalid current sequence
// returns InvalidArgument. Exhaustion returns ResourceExhausted.
[[nodiscard]] Status ReserveSequenceRange(SequenceNumber last_committed,
                                          std::uint64_t count,
                                          SequenceRange& range);

// Stored entries require a nonzero sequence. Fallible operations preserve
// the output on error. A Slice input must reference a live byte range.
[[nodiscard]] Status PackSequenceAndType(SequenceNumber sequence,
                                         ValueType type, std::uint64_t& packed);
[[nodiscard]] Status AppendInternalKey(std::string& output, Slice user_key,
                                       SequenceNumber sequence, ValueType type);

// Check untrusted encoded entries here before passing them to the comparator.
// A synthetic lookup boundary at sequence zero fails stored-entry validation.
[[nodiscard]] Status ParseInternalKey(Slice encoded, ParsedInternalKey& parsed);

// Fast path for a previously validated stored key or constructed seek key.
// The returned view expires with the input's backing storage.
Slice ExtractUserKey(Slice encoded) noexcept;

class InternalKey {
 public:
  // A default-constructed key has no encoding. Assign before comparing it.
  [[nodiscard]] Status Assign(Slice user_key, SequenceNumber sequence,
                              ValueType type);
  // Uses the highest legal type and permits sequence zero.
  [[nodiscard]] Status AssignForLookup(Slice user_key, SequenceNumber sequence);

  // The view borrows from this key until it is changed, moved, or destroyed.
  Slice Encode() const& noexcept { return Slice(encoded_); }
  Slice Encode() const&& = delete;

 private:
  std::string encoded_;
};

class InternalKeyComparator {
 public:
  // Inputs must be validated stored keys or constructed lookup boundaries.
  // Returns the sign of user key ascending, packed trailer descending.
  int Compare(Slice left, Slice right) const noexcept;
  bool operator()(Slice left, Slice right) const noexcept {
    return Compare(left, right) < 0;
  }
};

}  // namespace lsmkv

#endif  // LSMKV_DB_INTERNAL_KEY_H_
