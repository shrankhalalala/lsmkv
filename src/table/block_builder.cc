#include "table/block_builder.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>

#include "util/coding.h"

namespace lsmkv::table {

namespace {

std::size_t VarintSize(std::size_t size) {
  std::size_t bytes = 1;
  while (size >= 128) {
    size >>= 7;
    ++bytes;
  }
  return bytes;
}

}  // namespace

BlockBuilder::Layout BlockBuilder::GetLayout() const {
  return {entries_.size(), restarts_.size(), entries_since_restart_,
          Slice(last_key_)};
}

std::size_t BlockBuilder::Measure(Layout& layout, Slice key,
                                  Slice value) const {
  const bool restart = layout.bytes == 0 || layout.span == restart_interval_;
  std::size_t shared = 0;
  if (!restart) {
    const auto common = std::min(key.size(), layout.last.size());
    while (shared < common && key[shared] == layout.last[shared]) ++shared;
  }
  const auto unshared = key.size() - shared;
  // Callers project at most two bounded entries on top of a bounded payload.
  layout.bytes += VarintSize(shared) + VarintSize(unshared) +
                  VarintSize(value.size()) + unshared + value.size();
  if (restart) ++layout.restarts;
  layout.span = restart ? 1 : layout.span + 1;
  layout.last = key;
  return shared;
}

void BlockBuilder::Reset() {
  entries_.clear();
  last_key_.clear();
  restarts_.clear();
  entries_since_restart_ = 0;
  finished_ = false;
}

Status BlockBuilder::Add(Slice key, Slice value) try {
  ParsedInternalKey parsed;
  if (finished_ || restart_interval_ == 0 ||
      restart_interval_ > kMaxRestartInterval ||
      !ParseInternalKey(key, parsed).ok() || value.size() > kMaxDataValueSize ||
      (!index_ && parsed.type == ValueType::kTypeDeletion && !value.empty()) ||
      (!entries_.empty() && comparator_.Compare(Slice(last_key_), key) >= 0)) {
    return Status::InvalidArgument();
  }

  if (index_) {
    Slice encoded = value;
    BlockHandle handle{};
    if (!ConsumeBlockHandle(encoded, handle).ok() || !encoded.empty() ||
        handle.size == 0) {
      return Status::InvalidArgument();
    }
  }
  auto layout = GetLayout();
  const auto shared = Measure(layout, key, value);
  const auto limit = index_ ? kMaxIndexBlockSize : kMaxDataBlockSize;
  if (layout.Size() > limit) return Status::ResourceExhausted();
  const bool restart = layout.restarts != restarts_.size();
  const auto unshared = key.size() - shared;
  std::string header;
  coding::PutVarint32(header, static_cast<std::uint32_t>(shared));
  coding::PutVarint32(header, static_cast<std::uint32_t>(unshared));
  coding::PutVarint32(header, static_cast<std::uint32_t>(value.size()));

  last_key_.reserve(key.size());
  const auto offset = entries_.size();
  if (restart) restarts_.push_back(static_cast<std::uint32_t>(offset));
  try {
    entries_.resize(layout.bytes);
  } catch (const std::bad_alloc&) {
    if (restart) restarts_.pop_back();
    return Status::ResourceExhausted();
  } catch (const std::length_error&) {
    if (restart) restarts_.pop_back();
    return Status::ResourceExhausted();
  }
  char* destination = entries_.data() + offset;
  std::memcpy(destination, header.data(), header.size());
  if (unshared != 0) {
    std::memcpy(destination + header.size(), key.data() + shared, unshared);
  }
  if (!value.empty()) {
    std::memcpy(destination + header.size() + unshared, value.data(),
                value.size());
  }
  last_key_.resize(key.size());
  std::memcpy(last_key_.data(), key.data(), key.size());
  entries_since_restart_ = layout.span;
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status BlockBuilder::Finish(std::string& output) try {
  if (finished_ || entries_.empty()) return Status::InvalidArgument();
  entries_.reserve(entries_.size() + kRestartWordSize * (restarts_.size() + 1));
  // The reserve covers the entire trailer. The puts no longer allocate.
  for (const auto offset : restarts_) coding::PutFixed32(entries_, offset);
  coding::PutFixed32(entries_, static_cast<std::uint32_t>(restarts_.size()));
  output = std::move(entries_);
  finished_ = true;
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

}  // namespace lsmkv::table
