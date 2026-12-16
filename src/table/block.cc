#include "table/block.h"

#include <algorithm>
#include <cassert>
#include <new>
#include <stdexcept>
#include <utility>

#include "util/coding.h"

namespace lsmkv::table {
namespace {

struct Entry {
  std::size_t shared;
  Slice suffix;
  Slice value;
  std::size_t size;
};

bool DecodeEntry(Slice input, std::size_t previous_key_size,
                 Entry& entry) noexcept {
  const auto original_size = input.size();
  std::uint32_t shared = 0;
  std::uint32_t unshared = 0;
  std::uint32_t value_size = 0;
  if (!coding::ConsumeVarint32(input, shared) ||
      !coding::ConsumeVarint32(input, unshared) ||
      !coding::ConsumeVarint32(input, value_size) ||
      shared > previous_key_size || unshared > kMaxBlockKeySize - shared ||
      value_size > kMaxDataValueSize || unshared > input.size() ||
      value_size > input.size() - unshared) {
    return false;
  }
  const Slice suffix(input.data(), unshared);
  input.remove_prefix(unshared);
  const Slice value(input.data(), value_size);
  input.remove_prefix(value_size);
  entry = {shared, suffix, value, original_size - input.size()};
  return true;
}

}  // namespace

Status Block::Open(Slice payload, Block& output,
                   InternalKeyComparator comparator) {
  return OpenPayload(payload, output, comparator, false);
}

Status Block::OpenIndex(Slice payload, Block& output) {
  return OpenPayload(payload, output, {}, true);
}

Status Block::OpenPayload(Slice payload, Block& output,
                          InternalKeyComparator comparator, bool index) try {
  if (payload.size() < 2 * kRestartWordSize ||
      payload.size() > (index ? kMaxIndexBlockSize : kMaxDataBlockSize)) {
    return Status::Corruption();
  }

  Block block;
  block.comparator_ = comparator;
  const auto count_offset = payload.size() - kRestartWordSize;
  Slice count_field(payload.data() + count_offset, kRestartWordSize);
  if (!coding::ConsumeFixed32(count_field, block.restart_count_) ||
      block.restart_count_ == 0 ||
      block.restart_count_ > count_offset / kRestartWordSize) {
    return Status::Corruption();
  }

  const auto restart_bytes = kRestartWordSize * block.restart_count_;
  const auto entries_size = count_offset - restart_bytes;
  block.entries_ = Slice(payload.data(), entries_size);
  block.restarts_ = Slice(payload.data() + entries_size, restart_bytes);
  if (entries_size == 0 || block.RestartOffset(0) != 0) {
    return Status::Corruption();
  }

  Slice remaining = block.entries_;
  std::string previous;
  std::string key;
  std::uint32_t restart_index = 0;
  std::uint32_t span = 0;
  std::size_t next_restart = 0;
  while (!remaining.empty()) {
    const auto offset = entries_size - remaining.size();
    if (offset > next_restart) return Status::Corruption();
    const bool at_restart = offset == next_restart;
    if (at_restart) {
      ++restart_index;
      span = 0;
      next_restart = entries_size;
      if (restart_index < block.restart_count_) {
        next_restart = block.RestartOffset(restart_index);
        if (next_restart <= offset || next_restart >= entries_size) {
          return Status::Corruption();
        }
      }
    }

    Entry entry{};
    if (++span > kMaxRestartInterval ||
        !DecodeEntry(remaining, at_restart ? 0 : previous.size(), entry)) {
      return Status::Corruption();
    }

    const auto key_size = entry.shared + entry.suffix.size();
    if (key_size < kInternalKeyTrailerSize) return Status::Corruption();

    // The comparator result is unchanged when both keys omit an identical
    // user-key prefix. Keep both trailers, even if the shared bytes include
    // part of a trailer. This avoids copying and comparing a long prefix for
    // every version of the same user key.
    std::size_t shared_user = 0;
    if (!previous.empty()) {
      shared_user =
          std::min({entry.shared, previous.size() - kInternalKeyTrailerSize,
                    key_size - kInternalKeyTrailerSize});
    }
    key.assign(previous.data() + shared_user, entry.shared - shared_user);
    key.append(entry.suffix.data(), entry.suffix.size());
    ParsedInternalKey parsed;
    if (!ParseInternalKey(Slice(key), parsed).ok() ||
        (!index && parsed.type == ValueType::kTypeDeletion &&
         !entry.value.empty())) {
      return Status::Corruption();
    }
    if (index) {
      BlockHandle handle{};
      if (!ConsumeBlockHandle(entry.value, handle).ok() ||
          !entry.value.empty() || handle.size == 0) {
        return Status::Corruption();
      }
    }
    if (!previous.empty() &&
        comparator.Compare(
            Slice(previous.data() + shared_user, previous.size() - shared_user),
            Slice(key)) >= 0) {
      return Status::Corruption();
    }
    previous.resize(entry.shared);
    previous.append(entry.suffix.data(), entry.suffix.size());
    remaining.remove_prefix(entry.size);
  }
  if (restart_index != block.restart_count_) return Status::Corruption();
  output = block;
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

std::uint32_t Block::RestartOffset(std::uint32_t index) const noexcept {
  assert(index < restart_count_);
  Slice field(restarts_.data() + kRestartWordSize * index, kRestartWordSize);
  std::uint32_t offset = 0;
  [[maybe_unused]] const bool decoded = coding::ConsumeFixed32(field, offset);
  assert(decoded);
  return offset;
}

BlockCursor Block::NewCursor() const noexcept { return BlockCursor(*this); }

BlockCursor::BlockCursor(BlockCursor&& other) noexcept
    : BlockCursor(other.block_) {
  *this = std::move(other);
}

BlockCursor& BlockCursor::operator=(BlockCursor&& other) noexcept {
  if (this != &other) {
    block_ = other.block_;
    key_ = std::move(other.key_);
    value_ = std::exchange(other.value_, Slice{});
    offset_ = std::exchange(other.offset_, 0);
    next_ = std::exchange(other.next_, 0);
    shared_ = std::exchange(other.shared_, 0);
    valid_ = std::exchange(other.valid_, false);
    status_ = std::move(other.status_);
  }
  return *this;
}

Slice BlockCursor::key() const noexcept {
  assert(Valid());
  return Slice(key_);
}

Slice BlockCursor::value() const noexcept {
  assert(Valid());
  return value_;
}

Status BlockCursor::Fail(Status status) {
  valid_ = false;
  status_ = std::move(status);
  return status_;
}

Status BlockCursor::Load(std::size_t offset, bool restart) try {
  valid_ = false;
  if (offset == block_.entries_.size()) return Status::OK();

  Entry entry{};
  const Slice remaining(block_.entries_.data() + offset,
                        block_.entries_.size() - offset);
  // Open validated this immutable span. Decode again to obtain borrowed
  // values and reconstruct just the cursor's current key.
  if (!DecodeEntry(remaining, restart ? 0 : key_.size(), entry)) {
    return Fail(Status::Corruption());
  }

  key_.resize(entry.shared);
  key_.append(entry.suffix.data(), entry.suffix.size());
  value_ = entry.value;
  shared_ = entry.shared;
  offset_ = offset;
  next_ = offset + entry.size;
  valid_ = true;
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Fail(Status::ResourceExhausted());
} catch (const std::length_error&) {
  return Fail(Status::ResourceExhausted());
}

Status BlockCursor::First() {
  if (!status_.ok()) return status_;
  return Load(0, true);
}

Status BlockCursor::Last() {
  if (!status_.ok()) return status_;
  if (block_.restart_count_ == 0) return Load(0, true);
  auto status = Load(block_.RestartOffset(block_.restart_count_ - 1), true);
  while (status.ok() && next_ < block_.entries_.size()) status = Next();
  return status;
}

Status BlockCursor::PreviousKey(std::string& output) const try {
  if (!Valid()) return Status::InvalidArgument();
  if (offset_ == 0) {
    output.clear();
    return Status::OK();
  }
  std::uint32_t lower = 0;
  auto upper = block_.restart_count_;
  while (lower + 1 < upper) {
    const auto middle = lower + (upper - lower) / 2;
    if (block_.RestartOffset(middle) < offset_) {
      lower = middle;
    } else {
      upper = middle;
    }
  }
  auto prior = block_.NewCursor();
  auto status = prior.Load(block_.RestartOffset(lower), true);
  while (status.ok() && prior.next_ < offset_) status = prior.Next();
  if (status.ok()) output = std::move(prior.key_);
  return status;
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status BlockCursor::Seek(const InternalKey& target) {
  if (!status_.ok()) return status_;
  const Slice boundary = target.Encode();
  if (boundary.empty()) return Status::InvalidArgument();

  // Use the last restart whose key is <= the target, or the first restart
  // when all keys are greater. Each restart key is stored in full.
  std::uint32_t lower = 0;
  auto upper = block_.restart_count_;
  while (lower < upper) {
    const auto middle = lower + (upper - lower) / 2;
    const auto offset = block_.RestartOffset(middle);
    Entry entry{};
    if (!DecodeEntry(Slice(block_.entries_.data() + offset,
                           block_.entries_.size() - offset),
                     0, entry)) {
      return Fail(Status::Corruption());
    }
    if (block_.comparator_.Compare(entry.suffix, boundary) <= 0) {
      lower = middle + 1;
    } else {
      upper = middle;
    }
  }

  auto status = Load(lower == 0 ? 0 : block_.RestartOffset(lower - 1), true);
  const auto target_user = ExtractUserKey(boundary);
  std::size_t equal = 0;
  while (status.ok() && Valid()) {
    auto current = key();
    auto wanted = boundary;
    const auto user = ExtractUserKey(current);
    const auto common = std::min(user.size(), target_user.size());
    // Prefix bytes shared with the preceding key still match the target.
    equal = std::min({equal, shared_, common});
    while (equal < common && user[equal] == target_user[equal]) ++equal;
    current.remove_prefix(equal);
    wanted.remove_prefix(equal);
    if (block_.comparator_.Compare(current, wanted) >= 0) break;
    status = Next();
  }
  return status;
}

Status BlockCursor::Next() {
  if (!status_.ok() || !Valid()) return status_;
  return Load(next_, false);
}

}  // namespace lsmkv::table
