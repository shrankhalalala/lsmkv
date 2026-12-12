#include "util/coding.h"

#include <array>
#include <cstddef>
#include <limits>

namespace lsmkv::coding {
namespace {

constexpr unsigned kVarintPayloadBits = 7;
constexpr unsigned kContinuation = 0x80;
constexpr unsigned kPayloadMask = kContinuation - 1;

template <typename UInt>
void PutFixed(std::string& output, UInt value) {
  std::array<unsigned char, sizeof(UInt)> bytes{};
  for (auto& byte : bytes) {
    byte = static_cast<unsigned char>(value & 0xffU);
    value >>= 8;
  }
  output.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

template <typename UInt>
bool ConsumeFixed(Slice& input, UInt& value) noexcept {
  if (input.size() < sizeof(UInt)) {
    return false;
  }
  UInt decoded = 0;
  for (std::size_t i = 0; i < sizeof(UInt); ++i) {
    decoded |= static_cast<UInt>(input[i]) << (8 * i);
  }
  input.remove_prefix(sizeof(UInt));
  value = decoded;
  return true;
}

template <typename UInt>
using VarintBytes =
    std::array<unsigned char,
               (std::numeric_limits<UInt>::digits + kVarintPayloadBits - 1) /
                   kVarintPayloadBits>;

template <typename UInt>
std::size_t EncodeVarint(UInt value, VarintBytes<UInt>& bytes) noexcept {
  std::size_t size = 0;
  while (value >= kContinuation) {
    bytes[size++] =
        static_cast<unsigned char>((value & kPayloadMask) | kContinuation);
    value >>= kVarintPayloadBits;
  }
  bytes[size++] = static_cast<unsigned char>(value);
  return size;
}

template <typename UInt>
void PutVarint(std::string& output, UInt value) {
  VarintBytes<UInt> bytes;
  const auto size = EncodeVarint(value, bytes);
  output.append(reinterpret_cast<const char*>(bytes.data()), size);
}

template <typename UInt>
bool ConsumeVarint(Slice& input, UInt& value) noexcept {
  constexpr unsigned kDigits = std::numeric_limits<UInt>::digits;
  UInt decoded = 0;
  for (unsigned shift = 0; shift < kDigits; shift += kVarintPayloadBits) {
    const std::size_t index = shift / kVarintPayloadBits;
    if (index >= input.size()) {
      return false;
    }

    const unsigned byte = input[index];
    const auto payload = static_cast<UInt>(byte & kPayloadMask);
    if (payload > (std::numeric_limits<UInt>::max() >> shift)) {
      return false;
    }
    decoded |= payload << shift;
    if (byte < kContinuation) {
      if (shift != 0 && payload == 0) {
        return false;  // A shorter encoding represents the same value.
      }
      input.remove_prefix(index + 1);
      value = decoded;
      return true;
    }
  }
  return false;
}

}  // namespace

void PutFixed32(std::string& output, std::uint32_t value) {
  PutFixed(output, value);
}
void PutFixed64(std::string& output, std::uint64_t value) {
  PutFixed(output, value);
}
void PutVarint32(std::string& output, std::uint32_t value) {
  PutVarint(output, value);
}
void PutVarint64(std::string& output, std::uint64_t value) {
  PutVarint(output, value);
}

bool ConsumeFixed32(Slice& input, std::uint32_t& value) noexcept {
  return ConsumeFixed(input, value);
}

bool ConsumeFixed64(Slice& input, std::uint64_t& value) noexcept {
  return ConsumeFixed(input, value);
}

bool ConsumeVarint32(Slice& input, std::uint32_t& value) noexcept {
  return ConsumeVarint(input, value);
}

bool ConsumeVarint64(Slice& input, std::uint64_t& value) noexcept {
  return ConsumeVarint(input, value);
}

bool PutLengthPrefixedSlice(std::string& output, Slice value,
                            std::uint32_t max_size) {
  if (value.size() > max_size) {
    return false;
  }
  VarintBytes<std::uint32_t> prefix;
  const auto prefix_size =
      EncodeVarint(static_cast<std::uint32_t>(value.size()), prefix);
  const auto available = output.max_size() - output.size();
  if (prefix_size > available || value.size() > available - prefix_size) {
    return false;
  }
  output.reserve(output.size() + prefix_size + value.size());
  output.append(reinterpret_cast<const char*>(prefix.data()), prefix_size);
  if (!value.empty()) {
    output.append(value.data(), value.size());
  }
  return true;
}

bool ConsumeLengthPrefixedSlice(Slice& input, std::uint32_t max_size,
                                Slice& value) noexcept {
  Slice remaining = input;
  std::uint32_t size;
  if (&input == &value || !ConsumeVarint32(remaining, size) ||
      size > max_size || size > remaining.size()) {
    return false;
  }
  value = Slice(remaining.data(), size);
  remaining.remove_prefix(size);
  input = remaining;
  return true;
}

}  // namespace lsmkv::coding
