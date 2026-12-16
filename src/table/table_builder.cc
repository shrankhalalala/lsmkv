#include "table/table_builder.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <utility>

namespace lsmkv::table {

TableBuilder::TableBuilder(WritableFile& file, TableOptions options)
    : file_(file),
      target_(options.block_size),
      data_(options.restart_interval),
      index_(options.restart_interval) {
  index_.index_ = true;
}

Status TableBuilder::Create(WritableFile& file, TableOptions options,
                            std::unique_ptr<TableBuilder>& output) try {
  if (options.block_size == 0 || options.block_size > kMaxBlockTarget ||
      options.restart_interval == 0 ||
      options.restart_interval > kMaxRestartInterval) {
    return Status::InvalidArgument();
  }
  std::uint64_t size = 0;
  auto status = file.Size(size);
  if (!status.ok()) return status;
  if (size != 0) return Status::InvalidArgument();
  output.reset(new TableBuilder(file, options));
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

namespace {

Status ChooseSeparator(Slice left, Slice right, InternalKey& storage,
                       Slice& result) {
  result = left;
  const auto a = ExtractUserKey(left);
  const auto b = ExtractUserKey(right);
  std::size_t i = 0;
  const auto common = std::min(a.size(), b.size());
  while (i < common && a[i] == b[i]) ++i;
  if (i == common || a[i] + 1 >= b[i]) return Status::OK();

  std::string shortened(a.data(), i + 1);
  shortened[i] = static_cast<char>(a[i] + 1);
  auto status = storage.Assign(Slice(shortened), kMaxSequenceNumber,
                               ValueType::kTypeValue);
  if (status.ok()) result = storage.Encode();
  return status;
}

}  // namespace

Status TableBuilder::Fail(Status status) {
  failure_ = std::move(status);
  return failure_;
}

Status TableBuilder::Add(Slice key, Slice value, TableAddResult& result) try {
  if (!failure_.ok()) return failure_;
  if (finished_) return Status::InvalidArgument();
  if (full_) {
    result = TableAddResult::kFull;
    return Status::OK();
  }
  ParsedInternalKey parsed;
  if (!ParseInternalKey(key, parsed).ok() || value.size() > kMaxDataValueSize ||
      (parsed.type == ValueType::kTypeDeletion && !value.empty()) ||
      (properties_.entries != 0 &&
       InternalKeyComparator{}.Compare(Slice(properties_.largest), key) >= 0)) {
    return Fail(Status::InvalidArgument());
  }

  auto data = data_.GetLayout();
  auto index = index_.GetLayout();
  const auto prior_size = data.Size();
  data_.Measure(data, key, value);
  const bool split = data_.GetLayout().bytes != 0 && data.Size() > target_;
  std::uint64_t next_offset = offset_;
  InternalKey shortened;
  Slice separator;
  std::string prior_handle;
  if (split) {
    auto status =
        ChooseSeparator(Slice(properties_.largest), key, shortened, separator);
    if (!status.ok()) return Fail(std::move(status));
    status = EncodeBlockHandle({offset_, prior_size}, prior_handle);
    if (!status.ok()) return Fail(std::move(status));
    index_.Measure(index, separator, Slice(prior_handle));
    next_offset += prior_size + kBlockTrailerSize;
    data = {};
    data_.Measure(data, key, value);
  }

  // Simulate both the previous separator and the full provisional final key
  // before appending anything. The accepted file can always Finish as-is.
  std::string final_handle;
  auto status = EncodeBlockHandle({next_offset, data.Size()}, final_handle);
  if (!status.ok()) return Fail(std::move(status));
  index_.Measure(index, key, Slice(final_handle));
  const auto end = next_offset + data.Size() + kBlockTrailerSize +
                   index.Size() + kBlockTrailerSize + kTableFooterSize;
  if (end > kMaxTableSize || index.Size() > kMaxIndexBlockSize) {
    full_ = true;
    result = TableAddResult::kFull;
    return Status::OK();
  }

  if (split) {
    status = FlushData(separator);
    if (!status.ok()) return Fail(std::move(status));
  }
  status = data_.Add(key, value);
  if (!status.ok()) return Fail(std::move(status));
  if (properties_.entries == 0) {
    properties_.smallest = key.ToString();
    properties_.min_sequence = parsed.sequence;
  }
  properties_.largest = key.ToString();
  properties_.min_sequence =
      std::min(properties_.min_sequence, parsed.sequence);
  properties_.max_sequence =
      std::max(properties_.max_sequence, parsed.sequence);
  ++properties_.entries;
  result = TableAddResult::kAdded;
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Fail(Status::ResourceExhausted());
} catch (const std::length_error&) {
  return Fail(Status::ResourceExhausted());
}

Status TableBuilder::AppendBlock(Slice payload) {
  auto status = file_.Append(payload);
  if (!status.ok()) return status;
  const auto trailer = MakeBlockTrailer(payload);
  status = file_.Append(Slice(trailer.data(), trailer.size()));
  if (status.ok()) offset_ += payload.size() + trailer.size();
  return status;
}

Status TableBuilder::FlushData(Slice separator) {
  std::string payload;
  auto status = data_.Finish(payload);
  if (!status.ok()) return status;
  std::string handle;
  status = EncodeBlockHandle({offset_, payload.size()}, handle);
  if (!status.ok()) return status;
  status = index_.Add(separator, Slice(handle));
  if (!status.ok()) return status;
  status = AppendBlock(Slice(payload));
  if (status.ok()) {
    data_.Reset();
    ++properties_.data_blocks;
  }
  return status;
}

Status TableBuilder::Finish(TableProperties& output) try {
  if (!failure_.ok()) return failure_;
  if (finished_) return Status::InvalidArgument();
  if (properties_.entries == 0) return Fail(Status::InvalidArgument());
  auto status = FlushData(Slice(properties_.largest));
  if (!status.ok()) return Fail(std::move(status));
  std::string index;
  status = index_.Finish(index);
  if (!status.ok()) return Fail(std::move(status));
  std::string footer;
  status = EncodeTableFooter({offset_, index.size()}, footer);
  if (!status.ok()) return Fail(std::move(status));
  status = AppendBlock(Slice(index));
  if (!status.ok()) return Fail(std::move(status));
  status = file_.Append(Slice(footer));
  if (!status.ok()) return Fail(std::move(status));

  std::uint64_t actual = 0;
  status = file_.Size(actual);
  if (!status.ok()) return Fail(std::move(status));
  if (actual != offset_ + footer.size()) {
    return Fail(Status::IOError("incomplete SSTable append"));
  }
  properties_.file_size = actual;
  output = std::move(properties_);
  finished_ = true;
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Fail(Status::ResourceExhausted());
} catch (const std::length_error&) {
  return Fail(Status::ResourceExhausted());
}

}  // namespace lsmkv::table
