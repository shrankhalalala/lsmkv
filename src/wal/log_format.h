#ifndef LSMKV_WAL_LOG_FORMAT_H_
#define LSMKV_WAL_LOG_FORMAT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "lsmkv/slice.h"
#include "util/crc32c.h"
#include "util/storage_limits.h"

namespace lsmkv::wal {

inline constexpr std::size_t kBlockSize = 32 * 1024;
inline constexpr std::size_t kHeaderSize = 7;
enum class RecordType : std::uint8_t { kFull = 1, kFirst, kMiddle, kLast };

inline std::uint32_t FragmentChecksum(char type, Slice payload) noexcept {
  return crc32c::Mask(crc32c::Extend(crc32c::Value(Slice(&type, 1)), payload));
}

inline std::array<char, kHeaderSize> MakeHeader(RecordType type,
                                                Slice payload) noexcept {
  const auto checksum = FragmentChecksum(static_cast<char>(type), payload);
  const auto length = payload.size();  // A fragment fits in a 32 KiB block.
  const std::array<unsigned char, kHeaderSize> fields{
      static_cast<unsigned char>(checksum),
      static_cast<unsigned char>(checksum >> 8),
      static_cast<unsigned char>(checksum >> 16),
      static_cast<unsigned char>(checksum >> 24),
      static_cast<unsigned char>(length),
      static_cast<unsigned char>(length >> 8),
      static_cast<unsigned char>(type)};
  std::array<char, kHeaderSize> serialized;
  std::memcpy(serialized.data(), fields.data(), fields.size());
  return serialized;
}

}  // namespace lsmkv::wal

#endif  // LSMKV_WAL_LOG_FORMAT_H_
