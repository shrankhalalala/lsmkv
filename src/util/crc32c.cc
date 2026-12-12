#include "util/crc32c.h"

#include <array>
#include <cstddef>
#include <cstring>

#if (defined(__GNUC__) || defined(__clang__)) &&    \
    (defined(__aarch64__) || defined(__arm64__)) && \
    (defined(__APPLE__) || defined(__linux__))
#define LSMKV_CRC32C_ARM64 1
#include <arm_acle.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#else
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif
#elif (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__x86_64__) || defined(__i386__)) &&  \
    (defined(__APPLE__) || defined(__linux__))
#define LSMKV_CRC32C_SSE42 1
#include <nmmintrin.h>
#endif

namespace lsmkv::crc32c {
namespace {

constexpr std::uint32_t kPolynomial = 0x82f63b78U;  // Reflected Castagnoli.
constexpr std::uint32_t kXorValue = 0xffffffffU;
constexpr std::uint32_t kMaskDelta = 0xa282ead8U;

constexpr std::array<std::uint32_t, 256> BuildTable() {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t byte = 0; byte < table.size(); ++byte) {
    std::uint32_t crc = byte;
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1U) != 0 ? kPolynomial : 0U);
    }
    table[byte] = crc;
  }
  return table;
}

constexpr auto kTable = BuildTable();

#if defined(LSMKV_CRC32C_ARM64)
bool ArmCrcAvailable() noexcept {
#if defined(__APPLE__)
  int supported = 0;
  std::size_t size = sizeof(supported);
  if (sysctlbyname("hw.optional.arm.FEAT_CRC32", &supported, &size, nullptr,
                   0) == 0) {
    return size == sizeof(supported) && supported != 0;
  }
  size = sizeof(supported);
  return sysctlbyname("hw.optional.armv8_crc32", &supported, &size, nullptr,
                      0) == 0 &&
         size == sizeof(supported) && supported != 0;
#else
  return (getauxval(AT_HWCAP) & HWCAP_CRC32) != 0;
#endif
}

__attribute__((target("+crc"))) std::uint32_t ExtendArm(std::uint32_t previous,
                                                        Slice bytes) noexcept {
  std::uint32_t crc = previous ^ kXorValue;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  while (bytes.size() >= sizeof(std::uint64_t)) {
    std::uint64_t word;
    // Copying a whole word works for unaligned byte ranges and avoids aliasing.
    std::memcpy(&word, bytes.data(), sizeof(word));
    crc = __crc32cd(crc, word);
    bytes.remove_prefix(sizeof(word));
  }
#endif
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    crc = __crc32cb(crc, bytes[i]);
  }
  return crc ^ kXorValue;
}
#endif

#if defined(LSMKV_CRC32C_SSE42)
__attribute__((target("sse4.2"))) std::uint32_t ExtendSse42(
    std::uint32_t previous, Slice bytes) noexcept {
  std::uint32_t crc = previous ^ kXorValue;
  while (bytes.size() >= sizeof(std::uint32_t)) {
    std::uint32_t word;
    std::memcpy(&word, bytes.data(), sizeof(word));
    crc = _mm_crc32_u32(crc, word);
    bytes.remove_prefix(sizeof(word));
  }
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    crc = _mm_crc32_u8(crc, bytes[i]);
  }
  return crc ^ kXorValue;
}
#endif

detail::ExtendFunction SelectBackend() noexcept {
  const auto hardware = detail::HardwareExtendIfAvailable();
  return hardware == nullptr ? detail::ExtendSoftware : hardware;
}

}  // namespace

namespace detail {

std::uint32_t ExtendSoftware(std::uint32_t previous, Slice bytes) noexcept {
  std::uint32_t crc = previous ^ kXorValue;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    crc = kTable[(crc ^ bytes[i]) & 0xffU] ^ (crc >> 8);
  }
  return crc ^ kXorValue;
}

Backend CompiledHardwareBackend() noexcept {
#if defined(LSMKV_CRC32C_ARM64)
  return Backend::kArm64;
#elif defined(LSMKV_CRC32C_SSE42)
  return Backend::kSse42;
#else
  return Backend::kNone;
#endif
}

ExtendFunction HardwareExtendIfAvailable() noexcept {
#if defined(LSMKV_CRC32C_ARM64)
  return ArmCrcAvailable() ? ExtendArm : nullptr;
#elif defined(LSMKV_CRC32C_SSE42)
  return __builtin_cpu_supports("sse4.2") ? ExtendSse42 : nullptr;
#else
  return nullptr;
#endif
}

}  // namespace detail

std::uint32_t Value(Slice bytes) noexcept { return Extend(0, bytes); }

std::uint32_t Extend(std::uint32_t previous, Slice bytes) noexcept {
  static const auto backend = SelectBackend();
  return backend(previous, bytes);
}

std::uint32_t Mask(std::uint32_t crc) noexcept {
  return ((crc >> 15) | (crc << 17)) + kMaskDelta;
}

std::uint32_t Unmask(std::uint32_t masked) noexcept {
  const auto rotated = masked - kMaskDelta;
  return (rotated >> 17) | (rotated << 15);
}

}  // namespace lsmkv::crc32c
