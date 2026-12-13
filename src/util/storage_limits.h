#ifndef LSMKV_UTIL_STORAGE_LIMITS_H_
#define LSMKV_UTIL_STORAGE_LIMITS_H_

#include <cstddef>

namespace lsmkv {
inline constexpr std::size_t kMaxLogicalRecordSize = 128U << 20;
}  // namespace lsmkv

#endif  // LSMKV_UTIL_STORAGE_LIMITS_H_
