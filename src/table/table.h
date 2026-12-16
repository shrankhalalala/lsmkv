#ifndef LSMKV_TABLE_TABLE_H_
#define LSMKV_TABLE_TABLE_H_

#include <memory>
#include <optional>
#include <string>

#include "lsmkv/env.h"
#include "table/block.h"
#include "table/table_format.h"

namespace lsmkv::table {

enum class TableLookupKind { kMissing, kValue, kTombstone };

struct TableLookup {
  TableLookupKind kind = TableLookupKind::kMissing;
  std::string value;
};

class TableCursor;

// Open owns the read handle and eagerly checks the footer, index and file
// geometry. The backing file must remain immutable while the table is live.
class Table : public std::enable_shared_from_this<Table> {
 public:
  [[nodiscard]] static Status Open(Env& env, const std::string& path,
                                   std::shared_ptr<const Table>& output);
  [[nodiscard]] static Status Open(std::unique_ptr<RandomAccessFile> file,
                                   std::shared_ptr<const Table>& output);
  TableCursor NewCursor() const;
  [[nodiscard]] Status InternalGet(Slice user_key, SequenceNumber sequence,
                                   TableLookup& output) const;
  [[nodiscard]] Status Verify(TableProperties& output) const;
  // Eager descriptor checks use the index's terminal separator. Verify
  // independently checks every block and computes the actual properties.
  [[nodiscard]] Status CheckDescriptor(std::uint64_t size, Slice largest) const;

 private:
  friend class TableCursor;
  explicit Table(std::unique_ptr<RandomAccessFile> file);
  Status Initialize();
  Status ReadData(BlockHandle handle, std::string& storage, Block& data) const;

  std::unique_ptr<RandomAccessFile> file_;
  std::uint64_t file_size_ = 0;
  std::uint64_t data_end_ = 0;
  std::uint64_t data_blocks_ = 0;
  std::string index_bytes_;
  Block index_;
};

// Cursors pin the table and own one data buffer. Slices expire on cursor
// repositioning, movement or destruction. Moved-from cursors are invalid.
class TableCursor {
 public:
  TableCursor(const TableCursor&) = delete;
  TableCursor& operator=(const TableCursor&) = delete;
  TableCursor(TableCursor&&) noexcept = default;
  TableCursor& operator=(TableCursor&&) noexcept = default;

  [[nodiscard]] Status First();
  [[nodiscard]] Status Seek(const InternalKey& target);
  [[nodiscard]] Status Next();
  bool Valid() const noexcept;
  const Status& status() const noexcept { return status_; }
  Slice key() const noexcept;
  Slice value() const noexcept;

 private:
  friend class Table;
  explicit TableCursor(std::shared_ptr<const Table> table);
  Status Load(Slice preceding_separator, const InternalKey* target);
  Status AdvanceBlock(const InternalKey* target);
  void ClearPosition();
  Status Fail(Status status);

  std::shared_ptr<const Table> table_;
  BlockCursor index_;
  // The string object must stay at a fixed address even when the cursor moves.
  std::unique_ptr<std::string> data_bytes_;
  std::optional<BlockCursor> data_;
  Status status_;
};

}  // namespace lsmkv::table
#endif  // LSMKV_TABLE_TABLE_H_
