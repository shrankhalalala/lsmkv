#include "table/block_builder.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>

#include "util/coding.h"

namespace lsmkv::table {

Status BlockBuilder::Add(Slice key, Slice value) try {
  ParsedInternalKey parsed;
  if (finished_ || restart_interval_ == 0 ||
      restart_interval_ > kMaxRestartInterval ||
      !ParseInternalKey(key, parsed).ok() || value.size() > kMaxDataValueSize ||
      (parsed.type == ValueType::kTypeDeletion && !value.empty()) ||
      (!entries_.empty() && comparator_.Compare(Slice(last_key_), key) >= 0)) {
    return Status::InvalidArgument();
  }

  const bool restart =
      entries_.empty() || entries_since_restart_ == restart_interval_;
  std::size_t shared = 0;
  if (!restart) {
    const auto common = std::min(key.size(), last_key_.size());
    while (shared < common && key.data()[shared] == last_key_[shared]) ++shared;
  }

  const auto unshared = key.size() - shared;
  std::string header;
  coding::PutVarint32(header, static_cast<std::uint32_t>(shared));
  coding::PutVarint32(header, static_cast<std::uint32_t>(unshared));
  coding::PutVarint32(header, static_cast<std::uint32_t>(value.size()));
  // Each addend is bounded above. Count the new entry and every final
  // restart word before reserving bytes or changing logical builder state.
  const auto entry_size = header.size() + unshared + value.size();
  const auto trailer_size =
      kRestartWordSize * (restarts_.size() + (restart ? 2 : 1));
  const auto room = kMaxDataBlockSize - entries_.size();
  if (trailer_size > room || entry_size > room - trailer_size) {
    return Status::ResourceExhausted();
  }

  last_key_.reserve(key.size());
  const auto offset = entries_.size();
  if (restart) restarts_.push_back(static_cast<std::uint32_t>(offset));
  try {
    entries_.resize(offset + entry_size);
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
  entries_since_restart_ = restart ? 1 : entries_since_restart_ + 1;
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
