#ifndef LSMKV_TABLE_BLOCK_H_
#define LSMKV_TABLE_BLOCK_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "table/block_format.h"

namespace lsmkv::table {

class BlockCursor;

// A validated view of one data payload. The bytes must remain live and
// unchanged through this block and all cursors. Open preserves output on error.
class Block {
 public:
  [[nodiscard]] static Status Open(Slice payload, Block& output,
                                   InternalKeyComparator comparator = {});
  [[nodiscard]] static Status OpenIndex(Slice payload, Block& output);
  BlockCursor NewCursor() const noexcept;

 private:
  friend class BlockCursor;
  static Status OpenPayload(Slice payload, Block& output,
                            InternalKeyComparator comparator, bool index);
  std::uint32_t RestartOffset(std::uint32_t index) const noexcept;

  InternalKeyComparator comparator_;
  Slice entries_;
  Slice restarts_;
  std::uint32_t restart_count_ = 0;
};

// Cursors have independent scratch and borrow the same immutable payload.
// key() and value() require Valid(). Views expire when the cursor is
// repositioned, moved from, assigned, or destroyed. Moving a cursor
// transfers its position and leaves the source unpositioned on the same block.
class BlockCursor {
 public:
  BlockCursor(const BlockCursor&) = delete;
  BlockCursor& operator=(const BlockCursor&) = delete;
  BlockCursor(BlockCursor&& other) noexcept;
  BlockCursor& operator=(BlockCursor&& other) noexcept;

  [[nodiscard]] Status First();
  [[nodiscard]] Status Seek(const InternalKey& target);
  [[nodiscard]] Status Next();
  [[nodiscard]] Status Last();
  // Copies the preceding key, or clears output at the first entry.
  [[nodiscard]] Status PreviousKey(std::string& output) const;

  bool Valid() const noexcept { return valid_; }
  const Status& status() const noexcept { return status_; }
  Slice key() const noexcept;
  Slice value() const noexcept;

 private:
  friend class Block;
  explicit BlockCursor(Block block) noexcept : block_(block) {}
  Status Load(std::size_t offset, bool restart);
  Status Fail(Status status);

  Block block_;
  std::string key_;
  Slice value_;
  std::size_t offset_ = 0;
  std::size_t next_ = 0;
  std::size_t shared_ = 0;
  bool valid_ = false;
  Status status_;
};

}  // namespace lsmkv::table

#endif  // LSMKV_TABLE_BLOCK_H_
