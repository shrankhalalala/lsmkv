#ifndef LSMKV_TABLE_TABLE_FORMAT_H_
#define LSMKV_TABLE_TABLE_FORMAT_H_

#include "table/block_format.h"

namespace lsmkv::table {

inline constexpr std::size_t kTableFooterSize = 48;
inline constexpr std::size_t kMaxTableSize = 256U << 20;
inline constexpr std::size_t kMaxBlockTarget = 4U << 20;
inline constexpr std::size_t kMinBlockPayload = 19;

struct TableProperties {
  std::uint64_t file_size = 0;
  std::uint64_t entries = 0;
  std::uint64_t data_blocks = 0;
  std::string smallest;
  std::string largest;
  SequenceNumber min_sequence = 0;
  SequenceNumber max_sequence = 0;
};

struct TableFooter {
  BlockHandle index;
  BlockHandle filter;
};

[[nodiscard]] Status EncodeTableFooter(BlockHandle index, std::string& output);
[[nodiscard]] Status DecodeTableFooter(Slice bytes, TableFooter& output);

// Checks the complete payload and trailer before taking offsets or allocating.
bool BlockExtentFits(BlockHandle handle, std::uint64_t limit,
                     std::uint64_t max_payload) noexcept;

}  // namespace lsmkv::table

#endif  // LSMKV_TABLE_TABLE_FORMAT_H_
