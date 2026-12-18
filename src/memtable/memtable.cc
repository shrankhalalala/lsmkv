#include "memtable/memtable.h"

#include <cassert>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>

#include "db/write_batch_internal.h"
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

Status MemTable::PrepareNode(SequenceNumber sequence, ValueType type,
                             Slice user_key, Slice value, Node*& output,
                             FailPreparation fail, void* context,
                             std::size_t index) {
  if (fail && fail(context, PrepareStage::kRecord, index)) {
    return Status::ResourceExhausted();
  }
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
    if (fail && fail(context, PrepareStage::kNode, index)) {
      return Status::ResourceExhausted();
    }
    output = entries_.PrepareNode(record.internal_key, stable);
  } catch (const std::bad_alloc&) {
    // Record storage may already be in the arena. No node was published.
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

MemTable::PreparedBatch::~PreparedBatch() { Release(); }

MemTable::PreparedBatch::PreparedBatch(PreparedBatch&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)),
      nodes_(std::move(other.nodes_)) {}

MemTable::PreparedBatch& MemTable::PreparedBatch::operator=(
    PreparedBatch&& other) noexcept {
  if (this != &other) {
    Release();
    nodes_ = std::move(other.nodes_);
    owner_ = std::exchange(other.owner_, nullptr);
  }
  return *this;
}

void MemTable::PreparedBatch::Release() noexcept {
  if (owner_) --std::exchange(owner_, nullptr)->prepared_;
}

Status MemTable::Freeze() noexcept {
  if (frozen_ || prepared_ != 0) return Status::InvalidArgument();
  frozen_ = true;
  return Status::OK();
}

Status MemTable::Traverse(FrozenCursor& cursor) const& noexcept {
  if (!frozen_) return Status::InvalidArgument();
  cursor.node_ = entries_.First();
  return Status::OK();
}

Status MemTable::FrozenCursor::Next(MemTableRecord& record) {
  if (!node_) return Status::NotFound();
  const auto status = DecodeMemTableRecord(node_->record(), record);
  if (status.ok()) node_ = node_->Next();
  return status;
}

Status MemTable::Add(SequenceNumber sequence, ValueType type, Slice user_key,
                     Slice value) {
  if (frozen_) return Status::InvalidArgument();
  Node* node = nullptr;
  auto status =
      PrepareNode(sequence, type, user_key, value, node, nullptr, nullptr, 0);
  if (status.ok()) entries_.LinkPrepared(node);
  return status;
}

Status MemTable::PrepareBatch(const DecodedBatch& batch, PreparedBatch& output,
                              FailPreparation fail, void* context) {
  if (frozen_ || batch.count() == 0) return Status::InvalidArgument();
  PreparedBatch staged;
  staged.owner_ = this;
  ++prepared_;
  if (fail && fail(context, PrepareStage::kBookkeeping, 0)) {
    return Status::ResourceExhausted();
  }
  try {
    staged.nodes_.reserve(batch.count());
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return Status::ResourceExhausted();
  }
  auto cursor = batch.Operations();
  BatchOperation op{};
  for (std::uint32_t i = 0; i < batch.count(); ++i) {
    if (!cursor.Next(op)) return Status::Corruption();
    Node* node = nullptr;
    // Distinct sequences prevent duplicates among this batch's internal keys.
    auto status = PrepareNode(batch.first_sequence() + i, op.type, op.key,
                              op.value, node, fail, context, i);
    if (!status.ok()) return status;
    staged.nodes_.push_back(node);
  }
  output = std::move(staged);
  return Status::OK();
}

void MemTable::PublishPreparedBatch(PreparedBatch& batch,
                                    LinkedObserver observe,
                                    void* context) noexcept {
  assert(batch.owner_ == this && !frozen_);
  std::size_t linked = 0;
  for (auto* node : batch.nodes_) {
    entries_.LinkPrepared(node);
    if (observe) observe(context, ++linked);
  }
  batch.nodes_.clear();
  batch.Release();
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
