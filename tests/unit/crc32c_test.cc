#include "util/crc32c.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <thread>

namespace lsmkv::crc32c {
namespace {

const char* BackendName(detail::Backend backend) {
  switch (backend) {
    case detail::Backend::kNone:
      return "none";
    case detail::Backend::kArm64:
      return "ARM64 CRC32C";
    case detail::Backend::kSse42:
      return "x86 SSE4.2";
  }
  return "unknown";
}

template <std::size_t Size>
void FillBytes(std::array<unsigned char, Size>& bytes,
               std::mt19937_64& random) {
  for (auto& byte : bytes) {
    byte = static_cast<unsigned char>(random());
  }
}

// A direct bit-at-a-time reference independent of the portable table.
std::uint32_t BitwiseCrc(std::uint32_t previous, Slice input) {
  std::uint32_t crc = ~previous;
  for (std::size_t i = 0; i < input.size(); ++i) {
    crc ^= input[i];
    for (unsigned bit = 0; bit < 8; ++bit) {
      const bool low_bit = (crc & 1U) != 0;
      crc >>= 1;
      if (low_bit) {
        crc ^= 0x82f63b78U;
      }
    }
  }
  return ~crc;
}

TEST(Crc32cTest, KnownCastagnoliVectors) {
  struct Known {
    Slice bytes;
    std::uint32_t crc;
  };
  const std::string zeroes(32, '\0');
  const std::string ones(32, '\xff');
  const std::array vectors{
      Known{Slice{}, 0},
      Known{Slice("123456789"), 0xe3069283U},
      Known{Slice("a\0b\x80\xff", 5), 0x6e6a4608U},
      Known{Slice(zeroes), 0x8a9136aaU},
      Known{Slice(ones), 0x62a8ab43U},
  };
  for (const auto& [bytes, crc] : vectors) {
    EXPECT_EQ(detail::ExtendSoftware(0, bytes), crc);
    EXPECT_EQ(Value(bytes), crc);
  }
}

TEST(Crc32cTest, IncrementalExtensionMatchesWholeInputAtEverySplit) {
  const char bytes[] =
      "prefix\0\x80\xff"
      "more bytes";
  const Slice whole(bytes, sizeof(bytes) - 1);
  const auto expected = Value(whole);
  for (std::size_t split = 0; split <= whole.size(); ++split) {
    SCOPED_TRACE(split);
    const Slice first(bytes, split);
    const Slice second(bytes + split, whole.size() - split);
    EXPECT_EQ(Extend(Value(first), second), expected);
    EXPECT_EQ(detail::ExtendSoftware(detail::ExtendSoftware(0, first), second),
              expected);
  }
  EXPECT_EQ(Extend(0x12345678U, Slice()), 0x12345678U);
}

TEST(Crc32cTest, MaskAndUnmaskAreInverseModulo32Bits) {
  EXPECT_EQ(Mask(0), 0xa282ead8U);
  EXPECT_EQ(Mask(1), 0xa284ead8U);
  EXPECT_EQ(Unmask(0xa282ead8U), 0U);
  EXPECT_EQ(Unmask(Mask(0xffffffffU)), 0xffffffffU);
  std::mt19937_64 random(0x6d61736bU);
  for (int i = 0; i < 4096; ++i) {
    const auto value = static_cast<std::uint32_t>(random());
    EXPECT_EQ(Unmask(Mask(value)), value);
    EXPECT_EQ(Mask(Unmask(value)), value);
  }
}

TEST(Crc32cTest, SoftwareMatchesBitwiseReferenceForAlignedAndUnalignedInputs) {
  alignas(8) std::array<unsigned char, 1024> bytes;
  std::mt19937_64 random(0x637263333263ULL);
  FillBytes(bytes, random);
  const auto* data = reinterpret_cast<const char*>(bytes.data());
  for (std::size_t offset = 0; offset < 8; ++offset) {
    for (std::size_t length = 0; length < 64; ++length) {
      const Slice input(data + offset, length);
      const auto previous = static_cast<std::uint32_t>(random());
      EXPECT_EQ(detail::ExtendSoftware(previous, input),
                BitwiseCrc(previous, input));
    }
  }
  EXPECT_EQ(Value(Slice(data, bytes.size())),
            BitwiseCrc(0, Slice(data, bytes.size())));
}

TEST(Crc32cTest, HardwareMatchesSoftwareWhenRuntimeSupported) {
  const auto compiled = detail::CompiledHardwareBackend();
  const auto hardware = detail::HardwareExtendIfAvailable();
  if (compiled == detail::Backend::kNone) {
    ASSERT_EQ(hardware, nullptr);
    GTEST_SKIP() << "No hardware backend compiled";
  }
  if (hardware == nullptr) {
    GTEST_SKIP() << BackendName(compiled)
                 << " compiled but unavailable at runtime";
  }

  EXPECT_EQ(hardware(0, Slice("123456789")), 0xe3069283U);
  EXPECT_EQ(hardware(0xfedcba98U, Slice()), 0xfedcba98U);
  alignas(8) std::array<unsigned char, 4096> bytes;
  std::mt19937_64 random(0x435243333243ULL);
  FillBytes(bytes, random);
  const auto* data = reinterpret_cast<const char*>(bytes.data());
  for (std::size_t offset = 0; offset < 8; ++offset) {
    for (std::size_t length = 0; length < 128; ++length) {
      const Slice input(data + offset, length);
      const auto previous = static_cast<std::uint32_t>(random());
      const auto software = detail::ExtendSoftware(previous, input);
      EXPECT_EQ(hardware(previous, input), software);
      EXPECT_EQ(Extend(previous, input), software);
    }
    const Slice from_offset(data + offset, bytes.size() - offset);
    EXPECT_EQ(hardware(0, from_offset), detail::ExtendSoftware(0, from_offset));
  }
  if (!::testing::Test::HasFailure()) {
    std::cout
        << BackendName(compiled)
        << " compiled, runtime available, executed, and matches software\n";
  }
}

TEST(Crc32cTest, ConcurrentCallsReturnTheSameChecksum) {
  constexpr std::size_t kWorkerCount = 4;
  std::array<std::uint32_t, kWorkerCount> results{};
  std::array<std::thread, kWorkerCount> workers;
  for (std::size_t i = 0; i < results.size(); ++i) {
    workers[i] =
        std::thread([&results, i] { results[i] = Value(Slice("123456789")); });
  }
  for (auto& worker : workers) {
    worker.join();
  }
  for (const auto result : results) {
    EXPECT_EQ(result, 0xe3069283U);
  }
}

}  // namespace
}  // namespace lsmkv::crc32c
