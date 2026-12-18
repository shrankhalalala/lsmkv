#ifndef LSMKV_MEMTABLE_MEMTABLE_H_
#define LSMKV_MEMTABLE_MEMTABLE_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "db/internal_key.h"
#include "memtable/skiplist.h"
#include "util/arena.h"

namespace lsmkv {

class DecodedBatch;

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

// Serialize mutation and MemoryUsage externally. Get may run concurrently
// with the single writer. The caller supplies the read sequence and pins the
// table until all readers and returned views are finished.
class MemTable {
 public:
  enum class PrepareStage { kBookkeeping, kRecord, kNode };
  using FailPreparation = bool (*)(void*, PrepareStage, std::size_t) noexcept;
  using LinkedObserver = void (*)(void*, std::size_t) noexcept;
  class PreparedBatch {
   public:
    PreparedBatch() = default;
    ~PreparedBatch();
    PreparedBatch(PreparedBatch&& other) noexcept;
    PreparedBatch& operator=(PreparedBatch&& other) noexcept;

   private:
    friend class MemTable;
    void Release() noexcept;
    MemTable* owner_ = nullptr;
    std::vector<SkipList<InternalKeyComparator>::Node*> nodes_;
  };

  // Keep this table alive and serialize writers from prepare through publish.
  // The staged nodes borrow exclusively from this table's arena.
  [[nodiscard]] Status PrepareBatch(const DecodedBatch& batch,
                                    PreparedBatch& output,
                                    FailPreparation fail = nullptr,
                                    void* context = nullptr);
  void PublishPreparedBatch(PreparedBatch& batch,
                            LinkedObserver observe = nullptr,
                            void* context = nullptr) noexcept;

  explicit MemTable(std::uint32_t seed = SkipListHeightGenerator::kDefaultSeed)
      : entries_(arena_, InternalKeyComparator{}, seed) {}

  [[nodiscard]] Status Add(SequenceNumber sequence, ValueType type,
                           Slice user_key, Slice value);

  // OK reports one of the three outcomes. A value borrows the table. Errors
  // leave result unchanged. Temporary tables cannot return borrowed results.
  [[nodiscard]] Status Get(Slice user_key, SequenceNumber read_sequence,
                           LookupResult& result) const&;
  Status Get(Slice, SequenceNumber, LookupResult&) const&& = delete;

  // Mutation and token lifetime are serialized by the caller. Once frozen,
  // only reads and stable forward traversal are allowed.
  [[nodiscard]] Status Freeze() noexcept;
  class FrozenCursor {
   public:
    [[nodiscard]] Status Next(MemTableRecord& record);
    bool Valid() const noexcept { return node_ != nullptr; }

   private:
    friend class MemTable;
    const SkipList<InternalKeyComparator>::Node* node_ = nullptr;
  };
  // Cursor and entry slices borrow the frozen table.
  [[nodiscard]] Status Traverse(FrozenCursor& cursor) const& noexcept;

  std::size_t MemoryUsage() const noexcept { return arena_.MemoryUsage(); }

 private:
  using Node = SkipList<InternalKeyComparator>::Node;
  Status PrepareNode(SequenceNumber sequence, ValueType type, Slice user_key,
                     Slice value, Node*& output, FailPreparation fail,
                     void* context, std::size_t index);

  bool frozen_ = false;
  std::size_t prepared_ = 0;
  Arena arena_;
  SkipList<InternalKeyComparator> entries_;
};

}  // namespace lsmkv

#endif  // LSMKV_MEMTABLE_MEMTABLE_H_
