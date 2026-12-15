#include "table/block_format.h"

#include <cstring>
#include <new>
#include <stdexcept>

#include "util/coding.h"
#include "util/crc32c.h"

namespace lsmkv::table {
namespace {

std::uint32_t BlockChecksum(Slice payload, char compression) noexcept {
  return crc32c::Mask(
      crc32c::Extend(crc32c::Value(payload), Slice(&compression, 1)));
}

}  // namespace

Status EncodeBlockHandle(BlockHandle handle, std::string& output) try {
  if (handle.size == 0 && handle.offset != 0) {
    return Status::InvalidArgument();
  }
  std::string encoded;
  coding::PutVarint64(encoded, handle.offset);
  coding::PutVarint64(encoded, handle.size);
  output.swap(encoded);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status ConsumeBlockHandle(Slice& input, BlockHandle& output) {
  auto remaining = input;
  BlockHandle handle{};
  if (!coding::ConsumeVarint64(remaining, handle.offset) ||
      !coding::ConsumeVarint64(remaining, handle.size) ||
      (handle.size == 0 && handle.offset != 0)) {
    return Status::Corruption();
  }
  input = remaining;
  output = handle;
  return Status::OK();
}

BlockTrailer MakeBlockTrailer(Slice payload) noexcept {
  constexpr char compression = 0;
  const auto checksum = BlockChecksum(payload, compression);
  const std::array<unsigned char, kBlockTrailerSize> fields{
      0, static_cast<unsigned char>(checksum),
      static_cast<unsigned char>(checksum >> 8),
      static_cast<unsigned char>(checksum >> 16),
      static_cast<unsigned char>(checksum >> 24)};
  BlockTrailer trailer;
  std::memcpy(trailer.data(), fields.data(), fields.size());
  return trailer;
}

Status VerifyBlockTrailer(Slice payload, Slice trailer) {
  if (trailer.size() != kBlockTrailerSize) return Status::Corruption();

  const char compression = trailer.data()[0];
  trailer.remove_prefix(1);
  std::uint32_t stored = 0;
  if (!coding::ConsumeFixed32(trailer, stored) ||
      stored != BlockChecksum(payload, compression)) {
    return Status::Corruption();
  }
  return compression == 0 ? Status::OK() : Status::NotSupported();
}

}  // namespace lsmkv::table
