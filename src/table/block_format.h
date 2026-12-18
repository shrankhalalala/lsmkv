#ifndef LSMKV_TABLE_BLOCK_FORMAT_H_
#define LSMKV_TABLE_BLOCK_FORMAT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "db/internal_key.h"
#include "lsmkv/slice.h"
#include "lsmkv/status.h"

namespace lsmkv::table {

inline constexpr std::size_t kMaxDataBlockSize = 65U << 20;
inline constexpr std::size_t kMaxIndexBlockSize = 16U << 20;
inline constexpr std::size_t kMaxDataValueSize = 64U << 20;
inline constexpr std::size_t kMaxBlockKeySize =
    kMaxUserKeySize + kInternalKeyTrailerSize;
inline constexpr std::uint32_t kMaxRestartInterval = 65535;
inline constexpr std::size_t kRestartWordSize = 4;
inline constexpr std::size_t kBlockTrailerSize = 5;

struct BlockHandle {
  std::uint64_t offset;
  std::uint64_t size;
};

// A zero size is reserved for the (0,0) absent handle. The caller decides
// whether absence is legal and checks real handles against the file geometry.
// Both functions preserve their outputs on failure.
[[nodiscard]] Status EncodeBlockHandle(BlockHandle handle, std::string& output);
[[nodiscard]] Status ConsumeBlockHandle(Slice& input, BlockHandle& output);

using BlockTrailer = std::array<char, kBlockTrailerSize>;

// These codecs operate on separate spans. File layout and positioned reads
// belong to the caller. The encoder emits only raw (compression type 0).
BlockTrailer MakeBlockTrailer(Slice payload) noexcept;
[[nodiscard]] Status VerifyBlockTrailer(Slice payload, Slice trailer);

}  // namespace lsmkv::table

#endif  // LSMKV_TABLE_BLOCK_FORMAT_H_
