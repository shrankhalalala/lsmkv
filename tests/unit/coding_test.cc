#include "util/coding.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <string>

namespace lsmkv::coding {
namespace {

template <typename UInt>
void ExpectRejected(bool (*consume)(Slice&, UInt&) noexcept, Slice input) {
  const Slice original = input;
  UInt value = 42;
  EXPECT_FALSE(consume(input, value));
  EXPECT_EQ(input.data(), original.data());
  EXPECT_EQ(input.size(), original.size());
  EXPECT_EQ(value, 42U);
}

template <typename UInt>
void CheckVarintBoundaries(void (*put)(std::string&, UInt),
                           bool (*consume)(Slice&, UInt&) noexcept) {
  for (unsigned shift = 7; shift < std::numeric_limits<UInt>::digits;
       shift += 7) {
    SCOPED_TRACE(shift);
    const auto boundary = static_cast<UInt>(UInt{1} << shift);
    const auto preceding_bytes = shift / 7;
    std::string preceding;
    put(preceding, static_cast<UInt>(boundary - 1));
    // The largest value using this many bytes has all payload bits set.
    EXPECT_EQ(preceding, std::string(preceding_bytes - 1, '\xff') + '\x7f');
    Slice cursor(preceding);
    UInt actual = 0;
    ASSERT_TRUE(consume(cursor, actual));
    EXPECT_EQ(actual, boundary - 1);
    EXPECT_TRUE(cursor.empty());

    std::string encoded;
    put(encoded, boundary);
    const std::string expected = std::string(preceding_bytes, '\x80') + '\x01';
    EXPECT_EQ(encoded, expected);
    for (std::size_t length = 0; length < encoded.size(); ++length) {
      ExpectRejected(consume, Slice(encoded.data(), length));
    }
    encoded += '!';
    cursor = Slice(encoded);
    ASSERT_TRUE(consume(cursor, actual));
    EXPECT_EQ(actual, boundary);
    EXPECT_EQ(cursor, Slice("!"));
  }

  const auto max = std::numeric_limits<UInt>::max();
  std::string encoded;
  put(encoded, max);
  Slice cursor(encoded);
  UInt actual = 0;
  ASSERT_TRUE(consume(cursor, actual));
  EXPECT_EQ(actual, max);
  EXPECT_TRUE(cursor.empty());
}

TEST(CodingTest, FixedWordsHaveExactLittleEndianByteRepresentations) {
  std::string bytes("!");
  PutFixed32(bytes, 0x12345678U);
  PutFixed64(bytes, 0x0123456789abcdefULL);
  const std::string expected(
      "\x21\x78\x56\x34\x12\xef\xcd\xab\x89\x67\x45\x23\x01", 13);
  EXPECT_EQ(bytes, expected);

  Slice cursor(bytes.data() + 1, bytes.size() - 1);
  std::uint32_t first = 0;
  std::uint64_t second = 0;
  ASSERT_TRUE(ConsumeFixed32(cursor, first));
  EXPECT_EQ(first, 0x12345678U);
  ASSERT_TRUE(ConsumeFixed64(cursor, second));
  EXPECT_EQ(second, 0x0123456789abcdefULL);
  EXPECT_TRUE(cursor.empty());
}

TEST(CodingTest, FixedWordsRoundTripZeroAndMaximum) {
  std::string bytes;
  PutFixed32(bytes, 0U);
  PutFixed64(bytes, 0U);
  PutFixed32(bytes, std::numeric_limits<std::uint32_t>::max());
  PutFixed64(bytes, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(bytes, std::string(12, '\0') + std::string(12, '\xff'));
  Slice input(bytes);
  for (const bool maximum : {false, true}) {
    std::uint32_t short_value = 1;
    std::uint64_t long_value = 1;
    ASSERT_TRUE(ConsumeFixed32(input, short_value));
    ASSERT_TRUE(ConsumeFixed64(input, long_value));
    EXPECT_EQ(short_value,
              maximum ? std::numeric_limits<std::uint32_t>::max() : 0U);
    EXPECT_EQ(long_value,
              maximum ? std::numeric_limits<std::uint64_t>::max() : 0U);
  }
  EXPECT_TRUE(input.empty());
}

TEST(CodingTest, RejectsEveryShortFixedWidthInputWithoutChangingArguments) {
  const std::array<char, 8> zeroes{};
  for (std::size_t length = 0; length < 4; ++length) {
    ExpectRejected(ConsumeFixed32, Slice(zeroes.data(), length));
  }
  for (std::size_t length = 0; length < 8; ++length) {
    ExpectRejected(ConsumeFixed64, Slice(zeroes.data(), length));
  }
}

TEST(CodingTest, VarintsMatchKnownBytesForBothWidths) {
  struct Known {
    std::uint32_t value;
    Slice encoding;
  };
  const std::array examples{
      Known{0, Slice("\0", 1)}, Known{127, Slice("\x7f")},
      Known{128, Slice("\x80\x01")}, Known{300, Slice("\xac\x02")},
      Known{0xffffffffU, Slice("\xff\xff\xff\xff\x0f", 5)}};
  for (const auto& [value, encoding] : examples) {
    SCOPED_TRACE(value);
    std::string short_bytes;
    std::string long_bytes;
    PutVarint32(short_bytes, value);
    PutVarint64(long_bytes, value);
    EXPECT_EQ(Slice(short_bytes), encoding);
    EXPECT_EQ(Slice(long_bytes), encoding);
    Slice cursor = encoding;
    std::uint32_t short_value = 1;
    std::uint64_t long_value = 1;
    ASSERT_TRUE(ConsumeVarint32(cursor, short_value));
    EXPECT_TRUE(cursor.empty());
    cursor = encoding;
    ASSERT_TRUE(ConsumeVarint64(cursor, long_value));
    EXPECT_TRUE(cursor.empty());
    EXPECT_EQ(short_value, value);
    EXPECT_EQ(long_value, value);
  }

  std::string max64;
  PutVarint64(max64, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(max64, std::string(9, '\xff') + '\x01');
}

TEST(CodingTest, VarintsCoverEveryWidthTransition) {
  CheckVarintBoundaries(PutVarint32, ConsumeVarint32);
  CheckVarintBoundaries(PutVarint64, ConsumeVarint64);
}

TEST(CodingTest, RejectsOverflowingAndOverlongVarintsTransactionally) {
  ExpectRejected(ConsumeVarint32, Slice("\xff\xff\xff\xff\x10"));
  ExpectRejected(ConsumeVarint32, Slice("\x80\x80\x80\x80\x80\x01"));
  ExpectRejected(ConsumeVarint64,
                 Slice("\xff\xff\xff\xff\xff\xff\xff\xff\xff\x02"));
  ExpectRejected(ConsumeVarint64,
                 Slice("\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80\x01"));
}

TEST(CodingTest, RejectsTruncatedAndNoncanonicalVarintsTransactionally) {
  for (const Slice invalid :
       {Slice(), Slice("\x80"), Slice("\x80\0", 2), Slice("\x81\0", 2),
        Slice("\x81\x80\0", 3), Slice("\x80\x80\x80\x80\0", 5),
        Slice("\x80\x80\x80\x80\x80\x80\x80\x80\x80\0", 10)}) {
    ExpectRejected(ConsumeVarint32, invalid);
    ExpectRejected(ConsumeVarint64, invalid);
  }
}

TEST(CodingTest, LengthPrefixesAreBoundedAndBorrowBinaryBytes) {
  std::string bytes;
  ASSERT_TRUE(PutLengthPrefixedSlice(bytes, Slice(), 0));
  ASSERT_TRUE(PutLengthPrefixedSlice(bytes, Slice("a\0\xff", 3), 3));
  bytes += '!';
  EXPECT_EQ(bytes, std::string("\0\x03\x61\0\xff!", 6));

  Slice input(bytes);
  Slice value("sentinel");
  ASSERT_TRUE(ConsumeLengthPrefixedSlice(input, 0, value));
  EXPECT_TRUE(value.empty());
  ASSERT_TRUE(ConsumeLengthPrefixedSlice(input, 3, value));
  EXPECT_EQ(value, Slice("a\0\xff", 3));
  EXPECT_EQ(value.data(), bytes.data() + 2);
  EXPECT_EQ(input, Slice("!"));
}

TEST(CodingTest, InvalidLengthPrefixesLeaveInputsAndOutputsUnchanged) {
  const Slice sentinel("sentinel");
  const std::array bad{Slice(),
                       Slice("\x80"),
                       Slice("\x80\0", 2),
                       Slice("\x06"
                             "abc"),
                       Slice("\x04"
                             "abcd"),
                       Slice("\xff\xff\xff\xff\x0f"),
                       Slice("\xff\xff\xff\xff\x10")};
  for (const Slice original : bad) {
    Slice input = original;
    Slice value = sentinel;
    EXPECT_FALSE(ConsumeLengthPrefixedSlice(input, 3, value));
    EXPECT_EQ(input.data(), original.data());
    EXPECT_EQ(input.size(), original.size());
    EXPECT_EQ(value.data(), sentinel.data());
    EXPECT_EQ(value.size(), sentinel.size());
  }
  Slice aliased(
      "\x01"
      "a");
  EXPECT_FALSE(ConsumeLengthPrefixedSlice(aliased, 1, aliased));
  EXPECT_EQ(aliased, Slice("\x01"
                           "a"));

  std::string output = "prefix";
  EXPECT_FALSE(PutLengthPrefixedSlice(output, Slice("four"), 3));
  EXPECT_EQ(output, "prefix");
}

TEST(CodingTest, SeededRandomRoundTrips) {
  constexpr std::uint64_t kSeed = 0x4c534d4b56ULL;
  std::mt19937_64 random(kSeed);
  for (unsigned i = 0; i < 4096; ++i) {
    SCOPED_TRACE(i);
    const auto first = static_cast<std::uint32_t>(random() >> (i % 64));
    const auto second = random() >> (i % 64);
    std::string bytes;
    PutFixed32(bytes, first);
    PutFixed64(bytes, second);
    PutVarint32(bytes, first);
    PutVarint64(bytes, second);

    Slice input(bytes);
    std::uint32_t fixed32 = 0;
    std::uint64_t fixed64 = 0;
    std::uint32_t varint32 = 0;
    std::uint64_t varint64 = 0;
    ASSERT_TRUE(ConsumeFixed32(input, fixed32));
    ASSERT_TRUE(ConsumeFixed64(input, fixed64));
    ASSERT_TRUE(ConsumeVarint32(input, varint32));
    ASSERT_TRUE(ConsumeVarint64(input, varint64));
    EXPECT_EQ(fixed32, first);
    EXPECT_EQ(fixed64, second);
    EXPECT_EQ(varint32, first);
    EXPECT_EQ(varint64, second);
    EXPECT_TRUE(input.empty());
  }
}

TEST(CodingTest, SeededLengthPrefixedSlicesCrossOneByteLengthBoundary) {
  std::mt19937_64 random(0x4c454e475448ULL);
  for (std::size_t size = 0; size <= 256; ++size) {
    SCOPED_TRACE(size);
    std::string payload(size, '\0');
    for (char& byte : payload) {
      // Write the byte representation regardless of whether char is signed.
      reinterpret_cast<unsigned char&>(byte) =
          static_cast<unsigned char>(random());
    }
    std::string encoded;
    ASSERT_TRUE(PutLengthPrefixedSlice(encoded, Slice(payload), 256));
    EXPECT_EQ(encoded.size(), size + (size < 128 ? 1U : 2U));
    Slice input(encoded);
    Slice decoded;
    ASSERT_TRUE(ConsumeLengthPrefixedSlice(input, 256, decoded));
    EXPECT_EQ(decoded, Slice(payload));
    EXPECT_TRUE(input.empty());
  }
}

}  // namespace
}  // namespace lsmkv::coding
