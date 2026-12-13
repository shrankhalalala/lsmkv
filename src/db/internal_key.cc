#include "db/internal_key.h"

#include <cassert>
#include <new>
#include <stdexcept>

#include "util/coding.h"

namespace lsmkv {
namespace {

constexpr unsigned kTypeBits = 8;
constexpr std::uint64_t kTypeMask = (std::uint64_t{1} << kTypeBits) - 1;

bool ValidType(ValueType type) noexcept {
  return type == ValueType::kTypeDeletion || type == ValueType::kTypeValue;
}

bool ValidEncodedSize(Slice encoded) noexcept {
  return encoded.size() >= kInternalKeyTrailerSize &&
         encoded.size() - kInternalKeyTrailerSize <= kMaxUserKeySize;
}

std::uint64_t PackValidated(SequenceNumber sequence, ValueType type) noexcept {
  return (sequence << kTypeBits) | static_cast<std::uint8_t>(type);
}

std::uint64_t ReadTrailer(Slice encoded) noexcept {
  assert(ValidEncodedSize(encoded));
  Slice trailer(encoded.data() + (encoded.size() - kInternalKeyTrailerSize),
                kInternalKeyTrailerSize);
  std::uint64_t packed = 0;
  [[maybe_unused]] const bool decoded = coding::ConsumeFixed64(trailer, packed);
  assert(decoded);
  return packed;
}

Status AppendPackedKey(std::string& output, Slice user_key,
                       std::uint64_t packed) {
  if (user_key.size() > kMaxUserKeySize) {
    return Status::InvalidArgument();
  }

  const auto encoded_size = user_key.size() + kInternalKeyTrailerSize;
  if (encoded_size > output.max_size() - output.size()) {
    return Status::ResourceExhausted();
  }

  // Stage the whole encoding before changing output, including when user_key
  // borrows its bytes from output. An empty destination takes the buffer.
  try {
    std::string encoded;
    encoded.reserve(encoded_size);
    if (!user_key.empty()) {
      encoded.append(user_key.data(), user_key.size());
    }
    coding::PutFixed64(encoded, packed);
    if (output.empty()) {
      output.swap(encoded);
    } else {
      output.append(encoded);
    }
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

}  // namespace

Status ReserveSequenceRange(SequenceNumber last_committed, std::uint64_t count,
                            SequenceRange& range) {
  if (last_committed > kMaxSequenceNumber) {
    return Status::InvalidArgument();
  }
  if (count > kMaxSequenceNumber - last_committed) {
    return Status::ResourceExhausted();
  }

  range = {count == 0 ? 0 : last_committed + 1, last_committed + count};
  return Status::OK();
}

Status PackSequenceAndType(SequenceNumber sequence, ValueType type,
                           std::uint64_t& packed) {
  if (sequence == 0 || sequence > kMaxSequenceNumber || !ValidType(type)) {
    return Status::InvalidArgument();
  }
  packed = PackValidated(sequence, type);
  return Status::OK();
}

Status AppendInternalKey(std::string& output, Slice user_key,
                         SequenceNumber sequence, ValueType type) {
  std::uint64_t packed = 0;
  Status status = PackSequenceAndType(sequence, type, packed);
  if (!status.ok()) {
    return status;
  }
  return AppendPackedKey(output, user_key, packed);
}

Status ParseInternalKey(Slice encoded, ParsedInternalKey& parsed) {
  if (!ValidEncodedSize(encoded)) {
    return Status::Corruption();
  }
  const auto packed = ReadTrailer(encoded);
  const auto sequence = packed >> kTypeBits;
  const auto type = static_cast<ValueType>(packed & kTypeMask);
  if (sequence == 0 || !ValidType(type)) {
    return Status::Corruption();
  }

  parsed = {ExtractUserKey(encoded), sequence, type};
  return Status::OK();
}

Slice ExtractUserKey(Slice encoded) noexcept {
  assert(ValidEncodedSize(encoded));
  return Slice(encoded.data(), encoded.size() - kInternalKeyTrailerSize);
}

Status InternalKey::Assign(Slice user_key, SequenceNumber sequence,
                           ValueType type) {
  std::string replacement;
  Status status = AppendInternalKey(replacement, user_key, sequence, type);
  if (status.ok()) {
    encoded_.swap(replacement);
  }
  return status;
}

Status InternalKey::AssignForLookup(Slice user_key, SequenceNumber sequence) {
  if (sequence > kMaxSequenceNumber) {
    return Status::InvalidArgument();
  }
  std::string replacement;
  Status status = AppendPackedKey(
      replacement, user_key, PackValidated(sequence, ValueType::kTypeValue));
  if (status.ok()) {
    encoded_.swap(replacement);
  }
  return status;
}

int InternalKeyComparator::Compare(Slice left, Slice right) const noexcept {
  const int by_user = ExtractUserKey(left).compare(ExtractUserKey(right));
  if (by_user != 0) {
    return by_user;
  }
  const auto left_trailer = ReadTrailer(left);
  const auto right_trailer = ReadTrailer(right);
  if (left_trailer == right_trailer) {
    return 0;
  }
  return left_trailer > right_trailer ? -1 : 1;
}

}  // namespace lsmkv
