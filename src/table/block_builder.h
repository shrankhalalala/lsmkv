#ifndef LSMKV_TABLE_BLOCK_BUILDER_H_
#define LSMKV_TABLE_BLOCK_BUILDER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "table/block_format.h"

namespace lsmkv::table {

// Builds one nonempty data payload. Add consumes the views synchronously.
// Failed Add leaves the preceding entries usable. Finish replaces output
// and consumes the builder on success. A failed Finish preserves output.
class BlockBuilder {
 public:
  explicit BlockBuilder(std::uint32_t restart_interval = 16,
                        InternalKeyComparator comparator = {})
      : comparator_(comparator), restart_interval_(restart_interval) {}
  BlockBuilder(const BlockBuilder&) = delete;
  BlockBuilder& operator=(const BlockBuilder&) = delete;

  [[nodiscard]] Status Add(Slice key, Slice value);
  [[nodiscard]] Status Finish(std::string& output);

 private:
  friend class TableBuilder;
  struct Layout {
    std::size_t bytes;
    std::size_t restarts;
    std::uint32_t span;
    Slice last;
    std::size_t Size() const {
      return bytes + (restarts + 1) * kRestartWordSize;
    }
  };
  Layout GetLayout() const;
  std::size_t Measure(Layout& layout, Slice key, Slice value) const;
  void Reset();

  InternalKeyComparator comparator_;
  std::uint32_t restart_interval_;
  std::uint32_t entries_since_restart_ = 0;
  bool finished_ = false;
  bool index_ = false;
  std::string entries_;
  std::string last_key_;
  std::vector<std::uint32_t> restarts_;
};

}  // namespace lsmkv::table

#endif  // LSMKV_TABLE_BLOCK_BUILDER_H_
