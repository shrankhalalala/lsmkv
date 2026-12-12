#ifndef LSMKV_UTIL_CRC32C_H_
#define LSMKV_UTIL_CRC32C_H_

#include <cstdint>

#include "lsmkv/slice.h"

namespace lsmkv::crc32c {

// Castagnoli CRC, initialized and finalized with an all-ones XOR. Extend takes
// a previously finalized checksum (zero for a fresh calculation).
std::uint32_t Value(Slice bytes) noexcept;
std::uint32_t Extend(std::uint32_t previous, Slice bytes) noexcept;

// WAL checksum transform. The arithmetic is modulo 2^32.
std::uint32_t Mask(std::uint32_t crc) noexcept;
std::uint32_t Unmask(std::uint32_t masked) noexcept;

namespace detail {

// Internal hooks for comparing backends in the unit tests.
enum class Backend { kNone, kArm64, kSse42 };
using ExtendFunction = std::uint32_t (*)(std::uint32_t, Slice) noexcept;

std::uint32_t ExtendSoftware(std::uint32_t previous, Slice bytes) noexcept;
Backend CompiledHardwareBackend() noexcept;
// Returns nullptr when there is no compiled and runtime-supported hardware
// path.
ExtendFunction HardwareExtendIfAvailable() noexcept;

}  // namespace detail

}  // namespace lsmkv::crc32c

#endif  // LSMKV_UTIL_CRC32C_H_
