#ifndef LSMKV_MEMTABLE_MEMTABLE_H_
#define LSMKV_MEMTABLE_MEMTABLE_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "db/internal_key.h"
#include "memtable/skiplist.h"
#include "util/arena.h"

namespace lsmkv {

inline constexpr std::uint32_t kMaxMemTableValueSize = 64U * 1024 * 1024;

// A complete bounded record and its validated fields. All views borrow input.
struct MemTableRecord {
  Slice internal_key;
  ParsedInternalKey key;
  Slice value;
};

// Both codecs preserve the output on failure. Encode replaces the output.
[[nodiscard]] Status EncodeMemTableRecord(Slice internal_key, Slice value,
                                          std::string& output);
[[nodiscard]] Status DecodeMemTableRecord(Slice input, MemTableRecord& record);

enum class LookupKind { kMissing, kValue, kTombstone };

struct LookupResult {
  LookupKind kind = LookupKind::kMissing;
  Slice value;
};

// Serialize Add and MemoryUsage externally. Get may run concurrently with
// Add. The caller supplies the read sequence and pins the table until all
// readers and returned views are finished.
class MemTable {
 public:
  explicit MemTable(std::uint32_t seed = SkipListHeightGenerator::kDefaultSeed)
      : entries_(arena_, InternalKeyComparator{}, seed) {}

  [[nodiscard]] Status Add(SequenceNumber sequence, ValueType type,
                           Slice user_key, Slice value);

  // OK reports one of the three outcomes. A value borrows the table. Errors
  // leave result unchanged. Temporary tables cannot return borrowed results.
  [[nodiscard]] Status Get(Slice user_key, SequenceNumber read_sequence,
                           LookupResult& result) const&;
  Status Get(Slice, SequenceNumber, LookupResult&) const&& = delete;

  std::size_t MemoryUsage() const noexcept { return arena_.MemoryUsage(); }

 private:
  Arena arena_;
  SkipList<InternalKeyComparator> entries_;
};

}  // namespace lsmkv

#endif  // LSMKV_MEMTABLE_MEMTABLE_H_
