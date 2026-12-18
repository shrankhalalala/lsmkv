#include "table/table.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <new>
#include <stdexcept>
#include <utility>

namespace lsmkv::table {
namespace {

constexpr std::size_t kNormalReadBuffer = kMaxBlockTarget + kBlockTrailerSize;

Status ReadExact(const RandomAccessFile& file, std::uint64_t offset,
                 char* destination, std::size_t size) {
  std::size_t read = 0;
  auto status = file.ReadAt(offset, destination, size, read);
  if (!status.ok()) return status;
  return read == size ? Status::OK() : Status::Corruption("short SSTable read");
}

Status ReadBlock(const RandomAccessFile& file, BlockHandle handle,
                 std::string& bytes, Slice& payload) {
  // All callers validate the handle against the bounded file geometry first.
  const auto size = static_cast<std::size_t>(handle.size);
  const auto required = size + kBlockTrailerSize;
  // Keep normal-block reuse. Replace an oversized allocation when returning
  // to a normal block, and avoid geometric growth for oversized blocks.
  const auto capacity = bytes.capacity();
  if ((required <= kNormalReadBuffer && bytes.size() > kNormalReadBuffer) ||
      (required > kNormalReadBuffer && required > capacity)) {
    std::string replacement(required, '\0');
    bytes.swap(replacement);
  } else {
    bytes.resize(required);
  }
  auto status = ReadExact(file, handle.offset, bytes.data(), bytes.size());
  if (!status.ok()) return status;
  payload = Slice(bytes.data(), size);
  return VerifyBlockTrailer(payload,
                            Slice(bytes.data() + size, kBlockTrailerSize));
}

}  // namespace

Table::Table(std::unique_ptr<RandomAccessFile> file) : file_(std::move(file)) {}

Status Table::Open(Env& env, const std::string& path,
                   std::shared_ptr<const Table>& output) try {
  std::unique_ptr<RandomAccessFile> file;
  auto status = env.NewRandomAccessFile(path, file);
  if (!status.ok()) return status;
  return Open(std::move(file), output);
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status Table::Open(std::unique_ptr<RandomAccessFile> file,
                   std::shared_ptr<const Table>& output) try {
  if (!file) return Status::InvalidArgument();
  auto table = std::shared_ptr<Table>(new Table(std::move(file)));
  auto status = table->Initialize();
  if (status.ok()) output = std::move(table);
  return status;
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status Table::Initialize() {
  auto status = file_->Size(file_size_);
  if (!status.ok()) return status;
  if (file_size_ < kTableFooterSize || file_size_ > kMaxTableSize) {
    return Status::Corruption();
  }
  const auto footer_offset = file_size_ - kTableFooterSize;
  std::array<char, kTableFooterSize> bytes{};
  status = ReadExact(*file_, footer_offset, bytes.data(), bytes.size());
  if (!status.ok()) return status;
  TableFooter footer{};
  status = DecodeTableFooter(Slice(bytes.data(), bytes.size()), footer);
  if (!status.ok()) return status;
  if (!BlockExtentFits(footer.index, footer_offset, kMaxIndexBlockSize) ||
      footer.index.offset + footer.index.size + kBlockTrailerSize !=
          footer_offset) {
    return Status::Corruption();
  }

  data_end_ = footer.index.offset;
  if (footer.filter.size != 0) {
    if (!BlockExtentFits(footer.filter, data_end_, kMaxIndexBlockSize) ||
        footer.filter.offset + footer.filter.size + kBlockTrailerSize !=
            data_end_) {
      return Status::Corruption();
    }
    data_end_ = footer.filter.offset;
  }
  Slice payload;
  status = ReadBlock(*file_, footer.index, index_bytes_, payload);
  if (!status.ok()) return status;
  status = Block::OpenIndex(payload, index_);
  if (!status.ok()) return status;

  auto cursor = index_.NewCursor();
  status = cursor.First();
  std::uint64_t end = 0;
  while (status.ok() && cursor.Valid()) {
    auto value = cursor.value();
    BlockHandle handle{};
    status = ConsumeBlockHandle(value, handle);
    if (!status.ok() || !value.empty() || handle.offset != end ||
        handle.size < kMinBlockPayload ||
        !BlockExtentFits(handle, data_end_, kMaxDataBlockSize)) {
      return Status::Corruption();
    }
    end += handle.size + kBlockTrailerSize;
    ++data_blocks_;
    status = cursor.Next();
  }
  if (!status.ok()) return status;
  if (end != data_end_) return Status::Corruption();
  return footer.filter.size != 0 ? Status::NotSupported() : Status::OK();
}

Status Table::ReadData(BlockHandle handle, std::string& buffer,
                       Block& output) const {
  if (!BlockExtentFits(handle, data_end_, kMaxDataBlockSize)) {
    return Status::Corruption();
  }
  Slice payload;
  auto status = ReadBlock(*file_, handle, buffer, payload);
  if (!status.ok()) return status;
  return Block::Open(payload, output);
}

TableCursor Table::NewCursor() const { return TableCursor(shared_from_this()); }

TableCursor::TableCursor(std::shared_ptr<const Table> table)
    : table_(std::move(table)), index_(table_->index_.NewCursor()) {}

bool TableCursor::Valid() const noexcept {
  return table_ && status_.ok() && data_ && data_->Valid();
}

Slice TableCursor::key() const noexcept {
  assert(Valid());
  return data_->key();
}

Slice TableCursor::value() const noexcept {
  assert(Valid());
  return data_->value();
}

void TableCursor::ClearPosition() {
  data_.reset();
  if (data_bytes_ && data_bytes_->size() > kNormalReadBuffer) {
    data_bytes_.reset();
  }
}

Status TableCursor::Fail(Status status) {
  data_.reset();
  data_bytes_.reset();
  status_ = std::move(status);
  return status_;
}

Status TableCursor::Load(Slice preceding_separator,
                         const InternalKey* target) try {
  if (!index_.Valid()) {
    ClearPosition();
    return Status::OK();
  }
  data_.reset();

  auto value = index_.value();
  BlockHandle handle{};
  auto status = ConsumeBlockHandle(value, handle);
  if (!status.ok()) return Fail(std::move(status));
  if (!data_bytes_) data_bytes_ = std::make_unique<std::string>();
  Block block;
  status = table_->ReadData(handle, *data_bytes_, block);
  if (!status.ok()) return Fail(std::move(status));
  data_.emplace(block.NewCursor());

  const auto comparator = InternalKeyComparator{};
  if (!preceding_separator.empty()) {
    status = data_->First();
    if (!status.ok()) return Fail(std::move(status));
    if (comparator.Compare(preceding_separator, data_->key()) >= 0) {
      return Fail(Status::Corruption());
    }
  }
  status = data_->Last();
  if (!status.ok()) return Fail(std::move(status));
  const auto comparison = comparator.Compare(data_->key(), index_.key());
  const bool terminal =
      handle.offset + handle.size + kBlockTrailerSize == table_->data_end_;
  if (comparison > 0 || (terminal && comparison != 0)) {
    return Fail(Status::Corruption());
  }
  status = target ? data_->Seek(*target) : data_->First();
  return status.ok() ? status : Fail(std::move(status));
} catch (const std::bad_alloc&) {
  return Fail(Status::ResourceExhausted());
} catch (const std::length_error&) {
  return Fail(Status::ResourceExhausted());
}

Status TableCursor::AdvanceBlock(const InternalKey* target) try {
  const auto previous = index_.key().ToString();
  auto status = index_.Next();
  if (!status.ok()) return Fail(std::move(status));
  return Load(Slice(previous), target);
} catch (const std::bad_alloc&) {
  return Fail(Status::ResourceExhausted());
} catch (const std::length_error&) {
  return Fail(Status::ResourceExhausted());
}

Status TableCursor::First() {
  if (!table_) return Status::InvalidArgument();
  if (!status_.ok()) return status_;
  auto status = index_.First();
  return status.ok() ? Load({}, nullptr) : Fail(std::move(status));
}

Status TableCursor::Seek(const InternalKey& target) {
  if (!table_) return Status::InvalidArgument();
  if (!status_.ok()) return status_;
  if (target.Encode().empty()) {
    ClearPosition();
    return Status::InvalidArgument();
  }
  auto status = index_.Seek(target);
  if (!status.ok()) return Fail(std::move(status));
  if (!index_.Valid()) {
    ClearPosition();
    return Status::OK();
  }
  std::string previous;
  status = index_.PreviousKey(previous);
  if (!status.ok()) return Fail(std::move(status));
  status = Load(Slice(previous), &target);
  if (!status.ok() || Valid()) return status;
  // A shortened separator may fall in the gap between adjacent blocks.
  // The next block starts after this separator and therefore after target.
  return AdvanceBlock(nullptr);
}

Status TableCursor::Next() {
  if (!table_) return Status::InvalidArgument();
  if (!Valid()) return status_;
  auto status = data_->Next();
  if (!status.ok()) return Fail(std::move(status));
  return Valid() ? Status::OK() : AdvanceBlock(nullptr);
}

Status Table::InternalGet(Slice user_key, SequenceNumber sequence,
                          TableLookup& output) const try {
  InternalKey target;
  auto status = target.AssignForLookup(user_key, sequence);
  if (!status.ok()) return status;
  auto cursor = NewCursor();
  status = cursor.Seek(target);
  if (!status.ok()) return status;
  TableLookup result;
  if (cursor.Valid()) {
    ParsedInternalKey parsed;
    status = ParseInternalKey(cursor.key(), parsed);
    if (!status.ok()) return status;
    if (parsed.user_key == user_key && parsed.sequence <= sequence) {
      if (parsed.type == ValueType::kTypeDeletion) {
        result.kind = TableLookupKind::kTombstone;
      } else {
        result = {TableLookupKind::kValue, cursor.value().ToString()};
      }
    }
  }
  output = std::move(result);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status Table::Verify(TableProperties& output) const try {
  TableProperties result;
  result.file_size = file_size_;
  result.data_blocks = data_blocks_;
  result.min_sequence = kMaxSequenceNumber;
  auto cursor = NewCursor();
  auto status = cursor.First();
  while (status.ok() && cursor.Valid()) {
    ParsedInternalKey parsed;
    status = ParseInternalKey(cursor.key(), parsed);
    if (!status.ok()) return status;
    if (result.entries == 0) result.smallest = cursor.key().ToString();
    result.min_sequence = std::min(result.min_sequence, parsed.sequence);
    result.max_sequence = std::max(result.max_sequence, parsed.sequence);
    ++result.entries;
    status = cursor.Next();
  }
  if (!status.ok()) return status;
  auto last = index_.NewCursor();
  status = last.Last();
  if (!status.ok()) return status;
  // The full traversal checked that the final separator is the final key.
  result.largest = last.key().ToString();
  output = std::move(result);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status Table::CheckDescriptor(std::uint64_t size, Slice largest) const {
  if (file_size_ != size) return Status::Corruption("SSTable size mismatch");
  auto last = index_.NewCursor();
  auto status = last.Last();
  if (!status.ok()) return status;
  if (!last.Valid() || last.key() != largest)
    return Status::Corruption("SSTable terminal separator mismatch");
  return Status::OK();
}

}  // namespace lsmkv::table
