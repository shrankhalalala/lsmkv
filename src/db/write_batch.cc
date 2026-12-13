#include <algorithm>
#include <cassert>
#include <new>
#include <stdexcept>
#include <utility>

#include "db/write_batch_internal.h"
#include "util/coding.h"

namespace lsmkv {
namespace {

constexpr std::uint32_t kMaxKey = static_cast<std::uint32_t>(kMaxUserKeySize);
constexpr std::size_t kMaxBody = kMaxLogicalRecordSize - kBatchHeaderSize;

std::size_t VarintLength(std::size_t value) noexcept {
  std::size_t size = 1;
  while (value >= 128) {
    value >>= 7;
    ++size;
  }
  return size;
}

bool TakeOperation(Slice& input, BatchOperation& operation) noexcept {
  if (input.empty()) {
    return false;
  }
  const auto type = static_cast<ValueType>(input[0]);
  if (type != ValueType::kTypeValue && type != ValueType::kTypeDeletion) {
    return false;
  }
  Slice next = input;
  next.remove_prefix(1);
  BatchOperation candidate{type, {}, {}};
  if (!coding::ConsumeLengthPrefixedSlice(next, kMaxKey, candidate.key) ||
      (type == ValueType::kTypeValue &&
       !coding::ConsumeLengthPrefixedSlice(next, kMaxWriteValueSize,
                                           candidate.value))) {
    return false;
  }
  input = next;
  operation = candidate;
  return true;
}

Status BatchRange(SequenceNumber first, std::uint32_t count,
                  SequenceRange& range) {
  if (first == 0 || count == 0) {
    return Status::InvalidArgument();
  }
  return ReserveSequenceRange(first - 1, count, range);
}

}  // namespace

bool MeasureBatchAppend(ValueType type, std::size_t key_size,
                        std::size_t value_size, std::uint32_t count,
                        std::size_t body_size,
                        std::size_t& added_bytes) noexcept {
  if (count >= kMaxBatchOperations || body_size > kMaxBody ||
      key_size > kMaxKey || value_size > kMaxWriteValueSize ||
      (type != ValueType::kTypeValue &&
       (type != ValueType::kTypeDeletion || value_size != 0))) {
    return false;
  }
  // Each operand is bounded above before addition.
  auto size = 1 + VarintLength(key_size) + key_size;
  if (type == ValueType::kTypeValue) {
    size += VarintLength(value_size) + value_size;
  }
  if (size > kMaxBody - body_size) {
    return false;
  }
  added_bytes = size;
  return true;
}

WriteBatch::WriteBatch(WriteBatch&& other) noexcept
    : operations_(std::move(other.operations_)),
      count_(other.count_),
      error_(other.error_) {
  other.Clear();
}

WriteBatch& WriteBatch::operator=(WriteBatch&& other) noexcept {
  if (this != &other) {
    operations_ = std::move(other.operations_);
    count_ = other.count_;
    error_ = other.error_;
    other.Clear();
  }
  return *this;
}

void WriteBatch::Clear() noexcept {
  operations_.clear();
  count_ = 0;
  error_ = Error::kNone;
}

void WriteBatch::Put(const Slice& key, const Slice& value) {
  Add(true, key, value);
}

void WriteBatch::Delete(const Slice& key) { Add(false, key, Slice{}); }

void WriteBatch::Add(bool put, Slice key, Slice value) {
  if (error_ != Error::kNone) {
    return;
  }
  const auto type = put ? ValueType::kTypeValue : ValueType::kTypeDeletion;
  const auto old_size = operations_.size();
  std::size_t added = 0;
  if (!MeasureBatchAppend(type, key.size(), value.size(), count_, old_size,
                          added)) {
    error_ = Error::kInvalid;
    return;
  }
  try {
    // Grow geometrically even though the bounded field codec calls reserve.
    const auto required = old_size + added;
    if (required > operations_.capacity()) {
      operations_.reserve(
          std::max(required, std::min(kMaxBody, 2 * operations_.capacity())));
    }
    operations_.push_back(static_cast<char>(type));
    if (coding::PutLengthPrefixedSlice(operations_, key, kMaxKey) &&
        (!put || coding::PutLengthPrefixedSlice(operations_, value,
                                                kMaxWriteValueSize))) {
      assert(operations_.size() == old_size + added);
      ++count_;
      return;
    }
  } catch (const std::bad_alloc&) {
    // Roll back all bytes from this operation below.
  } catch (const std::length_error&) {
    // Roll back all bytes from this operation below.
  }
  operations_.resize(old_size);
  error_ = Error::kExhausted;
}

Status WriteBatchAccess::Validate(const WriteBatch& batch) {
  switch (batch.error_) {
    case WriteBatch::Error::kNone:
      return Status::OK();
    case WriteBatch::Error::kInvalid:
      return Status::InvalidArgument();
    case WriteBatch::Error::kExhausted:
      return Status::ResourceExhausted();
  }
  return Status::Corruption();
}

std::uint32_t WriteBatchAccess::Count(const WriteBatch& batch) noexcept {
  return batch.count_;
}

Status WriteBatchAccess::Encode(const WriteBatch& batch, SequenceNumber first,
                                std::string& output) {
  auto status = Validate(batch);
  if (!status.ok()) {
    return status;
  }
  SequenceRange range;
  status = BatchRange(first, batch.count_, range);
  if (!status.ok()) {
    return status;
  }
  try {
    std::string encoded;
    encoded.reserve(kBatchHeaderSize + batch.operations_.size());
    coding::PutFixed64(encoded, first);
    coding::PutFixed32(encoded, batch.count_);
    encoded.append(batch.operations_);
    output.swap(encoded);
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

bool BatchCursor::Next(BatchOperation& operation) noexcept {
  return TakeOperation(remaining_, operation);
}

Status DecodeWriteBatch(Slice input, DecodedBatch& output) {
  DecodedBatch decoded;
  SequenceRange range;
  if (input.size() > kMaxLogicalRecordSize ||
      !coding::ConsumeFixed64(input, decoded.first_) ||
      !coding::ConsumeFixed32(input, decoded.count_) ||
      decoded.count_ > kMaxBatchOperations ||
      decoded.count_ > input.size() / 2 ||
      !BatchRange(decoded.first_, decoded.count_, range).ok()) {
    return Status::Corruption();
  }
  decoded.last_ = range.last;
  decoded.operations_ = input;
  BatchOperation operation{};
  for (std::uint32_t i = 0; i < decoded.count_; ++i) {
    if (!TakeOperation(input, operation)) {
      return Status::Corruption();
    }
  }
  if (!input.empty()) {
    return Status::Corruption();
  }
  output = decoded;
  return Status::OK();
}

}  // namespace lsmkv
