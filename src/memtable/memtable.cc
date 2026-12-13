#include "memtable/memtable.h"

#include <cstring>
#include <new>
#include <stdexcept>

#include "util/coding.h"

namespace lsmkv {
namespace {

constexpr std::uint32_t kMaxInternalKeySize =
    static_cast<std::uint32_t>(kMaxUserKeySize + kInternalKeyTrailerSize);

bool ValidValue(ValueType type, Slice value) {
  return value.size() <= kMaxMemTableValueSize &&
         (type != ValueType::kTypeDeletion || value.empty());
}

}  // namespace

Status EncodeMemTableRecord(Slice internal_key, Slice value,
                            std::string& output) {
  ParsedInternalKey parsed;
  if (!ParseInternalKey(internal_key, parsed).ok() ||
      !ValidValue(parsed.type, value)) {
    return Status::InvalidArgument();
  }

  try {
    std::string encoded;
    if (!coding::PutLengthPrefixedSlice(encoded, internal_key,
                                        kMaxInternalKeySize) ||
        !coding::PutLengthPrefixedSlice(encoded, value,
                                        kMaxMemTableValueSize)) {
      return Status::ResourceExhausted();
    }
    output.swap(encoded);
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

Status DecodeMemTableRecord(Slice input, MemTableRecord& record) {
  MemTableRecord decoded;
  if (!coding::ConsumeLengthPrefixedSlice(input, kMaxInternalKeySize,
                                          decoded.internal_key) ||
      !coding::ConsumeLengthPrefixedSlice(input, kMaxMemTableValueSize,
                                          decoded.value) ||
      !input.empty() ||
      !ParseInternalKey(decoded.internal_key, decoded.key).ok() ||
      !ValidValue(decoded.key.type, decoded.value)) {
    return Status::Corruption();
  }
  record = decoded;
  return Status::OK();
}

Status MemTable::Add(SequenceNumber sequence, ValueType type, Slice user_key,
                     Slice value) {
  if (!ValidValue(type, value)) {
    return Status::InvalidArgument();
  }
  InternalKey key;
  Status status = key.Assign(user_key, sequence, type);
  if (!status.ok()) {
    return status;
  }
  if (entries_.Contains(key.Encode())) {
    return Status::InvalidArgument();
  }

  std::string encoded;
  status = EncodeMemTableRecord(key.Encode(), value, encoded);
  if (!status.ok()) {
    return status;
  }

  try {
    // Start the lifetime of a real char array for the bounded Slice view.
    // Non-allocating placement array new has no array overhead.
    auto* data = ::new (arena_.Allocate(encoded.size())) char[encoded.size()];
    std::memcpy(data, encoded.data(), encoded.size());
    const Slice stable(data, encoded.size());
    MemTableRecord record;
    status = DecodeMemTableRecord(stable, record);
    if (!status.ok()) {
      return status;
    }
    if (!entries_.Insert(record.internal_key, stable)) {
      return Status::InvalidArgument();
    }
  } catch (const std::bad_alloc&) {
    // Record storage may already be in the arena. No node was published.
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

Status MemTable::Get(Slice user_key, SequenceNumber read_sequence,
                     LookupResult& result) const& {
  InternalKey seek;
  Status status = seek.AssignForLookup(user_key, read_sequence);
  if (!status.ok()) {
    return status;
  }
  const auto* node = entries_.LowerBound(seek.Encode());
  if (!node || ExtractUserKey(node->key()) != user_key) {
    result = {};
    return Status::OK();
  }

  MemTableRecord record;
  status = DecodeMemTableRecord(node->record(), record);
  if (!status.ok()) {
    return status;
  }
  if (record.key.type == ValueType::kTypeDeletion) {
    result = {LookupKind::kTombstone, {}};
  } else {
    result = {LookupKind::kValue, record.value};
  }
  return Status::OK();
}

}  // namespace lsmkv
