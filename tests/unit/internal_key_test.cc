#include "db/internal_key.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "util/coding.h"

namespace lsmkv {
namespace {

constexpr auto kValue = ValueType::kTypeValue;
constexpr auto kDeletion = ValueType::kTypeDeletion;

template <typename T, typename = void>
constexpr bool kCanEncode = false;
template <typename T>
constexpr bool
    kCanEncode<T, std::void_t<decltype(std::declval<T>().Encode())>> = true;
static_assert(kCanEncode<const InternalKey&>);
static_assert(!kCanEncode<InternalKey&&>);
static_assert(!kCanEncode<const InternalKey&&>);

TEST(InternalKeyTest, PacksAndSerializesKnownLittleEndianVectors) {
  std::uint64_t packed = 0;
  ASSERT_TRUE(PackSequenceAndType(0x01020304050607ULL, kValue, packed).ok());
  EXPECT_EQ(packed, 0x0102030405060701ULL);

  std::string output = "prefix";
  ASSERT_TRUE(AppendInternalKey(output, Slice("a\0\x80", 3),
                                0x01020304050607ULL, kValue)
                  .ok());
  EXPECT_EQ(output,
            std::string("prefixa\0\x80\x01\x07\x06\x05\x04\x03\x02\x01", 17));

  InternalKey last;
  ASSERT_TRUE(last.Assign(Slice(), kMaxSequenceNumber, kDeletion).ok());
  EXPECT_EQ(last.Encode(), Slice("\0\xff\xff\xff\xff\xff\xff\xff", 8));
  ASSERT_TRUE(PackSequenceAndType(kMaxSequenceNumber, kValue, packed).ok());
  EXPECT_EQ(packed, 0xffffffffffffff01ULL);
}

TEST(InternalKeyTest, RoundTripsEmptyTextBinaryAndMaximumSizeKeys) {
  const std::array keys{std::string(), std::string("apple"),
                        std::string("a\0\xff\x80", 4),
                        std::string(kMaxUserKeySize, '\xff')};
  for (const auto& key : keys) {
    for (const auto type : {kDeletion, kValue}) {
      InternalKey owned;
      ASSERT_TRUE(owned.Assign(Slice(key), kMaxSequenceNumber, type).ok());
      const auto encoded = owned.Encode();
      ParsedInternalKey parsed;
      ASSERT_TRUE(ParseInternalKey(encoded, parsed).ok());
      EXPECT_EQ(parsed.user_key, Slice(key));
      EXPECT_EQ(parsed.user_key.data(), encoded.data());
      EXPECT_EQ(ExtractUserKey(encoded).data(), encoded.data());
      EXPECT_EQ(ExtractUserKey(encoded), parsed.user_key);
      EXPECT_EQ(parsed.sequence, kMaxSequenceNumber);
      EXPECT_EQ(parsed.type, type);
    }
  }
}

TEST(InternalKeyTest, RejectsMalformedEncodingsAndPreservesParseOutput) {
  const Slice sentinel("unchanged");
  ParsedInternalKey parsed{sentinel, 9, kDeletion};
  const auto check = [&](Slice bytes) {
    EXPECT_TRUE(ParseInternalKey(bytes, parsed).IsCorruption());
    EXPECT_EQ(parsed.user_key.data(), sentinel.data());
    EXPECT_EQ(parsed.user_key, sentinel);
    EXPECT_EQ(parsed.sequence, 9U);
    EXPECT_EQ(parsed.type, kDeletion);
  };

  std::string short_key(kInternalKeyTrailerSize, '\0');
  for (std::size_t length = 0; length < kInternalKeyTrailerSize; ++length) {
    check(Slice(short_key.data(), length));
  }
  for (const std::uint64_t bad_trailer : {0ULL, 1ULL, 0x0102ULL, 0x01ffULL}) {
    std::string encoded("key");
    coding::PutFixed64(encoded, bad_trailer);
    check(Slice(encoded));
  }
  std::string oversized(kMaxUserKeySize + 1, 'x');
  coding::PutFixed64(oversized, 0x0101);
  check(Slice(oversized));
}

TEST(InternalKeyTest, InvalidEncodingArgumentsLeaveOutputsUnchanged) {
  const std::string oversized(kMaxUserKeySize + 1, 'x');
  const auto invalid_type = static_cast<ValueType>(255);
  constexpr auto kTooHigh = kMaxSequenceNumber + 1;
  std::uint64_t packed = 42;
  EXPECT_TRUE(PackSequenceAndType(0, kValue, packed).IsInvalidArgument());
  EXPECT_TRUE(
      PackSequenceAndType(kTooHigh, kValue, packed).IsInvalidArgument());
  EXPECT_TRUE(PackSequenceAndType(1, invalid_type, packed).IsInvalidArgument());
  EXPECT_EQ(packed, 42U);

  std::string output("prefix");
  EXPECT_TRUE(AppendInternalKey(output, Slice(oversized), 1, kValue)
                  .IsInvalidArgument());
  EXPECT_TRUE(
      AppendInternalKey(output, Slice("key"), 0, kValue).IsInvalidArgument());
  EXPECT_TRUE(AppendInternalKey(output, Slice("key"), kTooHigh, kValue)
                  .IsInvalidArgument());
  EXPECT_TRUE(AppendInternalKey(output, Slice("key"), 1, invalid_type)
                  .IsInvalidArgument());
  EXPECT_EQ(output, "prefix");

  InternalKey key;
  ASSERT_TRUE(key.Assign(Slice("original"), 23, kValue).ok());
  const auto before = key.Encode();
  EXPECT_TRUE(key.Assign(Slice("replace"), 0, kDeletion).IsInvalidArgument());
  EXPECT_TRUE(
      key.AssignForLookup(Slice("replace"), kTooHigh).IsInvalidArgument());
  EXPECT_TRUE(key.AssignForLookup(Slice(oversized), 0).IsInvalidArgument());
  EXPECT_EQ(key.Encode().data(), before.data());
  EXPECT_EQ(key.Encode(), before);
}

TEST(InternalKeyTest, EncodingSupportsAnInputBorrowedFromItsDestination) {
  std::string output(128, 'x');
  const std::string expected_user = output;
  ASSERT_TRUE(AppendInternalKey(output, Slice(output), 1, kValue).ok());
  EXPECT_EQ(output.substr(0, expected_user.size()), expected_user);
  ParsedInternalKey parsed;
  ASSERT_TRUE(ParseInternalKey(Slice(output.data() + expected_user.size(),
                                     output.size() - expected_user.size()),
                               parsed)
                  .ok());
  EXPECT_EQ(parsed.user_key, Slice(expected_user));

  InternalKey key;
  ASSERT_TRUE(key.Assign(Slice(expected_user), 1, kValue).ok());
  ASSERT_TRUE(key.AssignForLookup(ExtractUserKey(key.Encode()), 2).ok());
  ASSERT_TRUE(ParseInternalKey(key.Encode(), parsed).ok());
  EXPECT_EQ(parsed.user_key, Slice(expected_user));
  EXPECT_EQ(parsed.sequence, 2U);
}

TEST(InternalKeyTest, ComparesBinaryPrefixesSequencesAndTypesInOrder) {
  struct Word {
    Slice user;
    SequenceNumber sequence;
    ValueType type;
  };
  const std::array ordered{
      Word{Slice(), 7, kValue},
      Word{Slice("\0", 1), 7, kValue},
      Word{Slice("apple"), kMaxSequenceNumber, kValue},
      Word{Slice("apple"), 256, kValue},
      Word{Slice("apple"), 255, kValue},
      Word{Slice("apple"), 255, kDeletion},
      Word{Slice("apple"), 1, kValue},
      Word{Slice("apple\0", 6), 1, kValue},
      Word{Slice("banana"), 9, kDeletion},
      Word{Slice("banana"), 5, kValue},
      Word{Slice("\x7f"), 1, kValue},
      Word{Slice("\x80"), 1, kValue},
      Word{Slice("\xff"), 1, kValue},
  };

  std::array<InternalKey, ordered.size()> keys;
  for (std::size_t i = 0; i < keys.size(); ++i) {
    ASSERT_TRUE(
        keys[i]
            .Assign(ordered[i].user, ordered[i].sequence, ordered[i].type)
            .ok());
  }

  const InternalKeyComparator less;
  const InternalKey identical = keys[3];
  EXPECT_EQ(less.Compare(keys[3].Encode(), identical.Encode()), 0);
  for (std::size_t i = 0; i < keys.size(); ++i) {
    EXPECT_FALSE(less(keys[i].Encode(), keys[i].Encode()));
    for (std::size_t j = i + 1; j < keys.size(); ++j) {
      ASSERT_TRUE(less(keys[i].Encode(), keys[j].Encode()));
      ASSERT_FALSE(less(keys[j].Encode(), keys[i].Encode()));
      for (std::size_t k = j + 1; k < keys.size(); ++k) {
        EXPECT_TRUE(less(keys[i].Encode(), keys[k].Encode()));
      }
    }
  }
}

TEST(InternalKeyTest, LookupBoundariesSupportHistoricalSeeks) {
  struct Entry {
    InternalKey key;
    Slice value;
  };
  std::array<Entry, 4> entries;
  ASSERT_TRUE(entries[0].key.Assign(Slice("key"), 1, kValue).ok());
  entries[0].value = Slice("v1");
  ASSERT_TRUE(entries[1].key.Assign(Slice("key"), 2, kValue).ok());
  entries[1].value = Slice("v2");
  ASSERT_TRUE(entries[2].key.Assign(Slice("key"), 3, kDeletion).ok());
  ASSERT_TRUE(entries[3].key.Assign(Slice("next"), 1, kValue).ok());
  entries[3].value = Slice("different key");

  const InternalKeyComparator less;
  std::sort(entries.begin(), entries.end(),
            [&](const Entry& a, const Entry& b) {
              return less(a.key.Encode(), b.key.Encode());
            });

  struct Case {
    Slice user;
    SequenceNumber sequence;
    Slice expected;
    bool reaches_next_user;
  };
  const std::array cases{
      Case{Slice("key"), 0, {}, true},
      Case{Slice("key"), 1, Slice("v1"), false},
      Case{Slice("key"), 2, Slice("v2"), false},
      Case{Slice("key"), 3, {}, false},
      Case{Slice("key"), kMaxSequenceNumber, {}, false},
      Case{Slice("missing"), kMaxSequenceNumber, {}, true},
      Case{Slice("zzz"), kMaxSequenceNumber, {}, false},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.sequence);
    InternalKey seek;
    ASSERT_TRUE(seek.AssignForLookup(test.user, test.sequence).ok());
    ParsedInternalKey parsed_seek;
    if (test.sequence == 0) {
      EXPECT_EQ(seek.Encode(), Slice("key\x01\0\0\0\0\0\0\0", 11));
      EXPECT_TRUE(ParseInternalKey(seek.Encode(), parsed_seek).IsCorruption());
    } else {
      ASSERT_TRUE(ParseInternalKey(seek.Encode(), parsed_seek).ok());
      EXPECT_EQ(parsed_seek.type, kValue);
      EXPECT_EQ(parsed_seek.sequence, test.sequence);
    }

    const auto found =
        std::lower_bound(entries.begin(), entries.end(), seek.Encode(),
                         [&](const Entry& entry, Slice boundary) {
                           return less(entry.key.Encode(), boundary);
                         });
    Slice value;
    bool reached_next_user = false;
    if (found != entries.end()) {
      ParsedInternalKey candidate;
      ASSERT_TRUE(ParseInternalKey(found->key.Encode(), candidate).ok());
      reached_next_user = candidate.user_key != test.user;
      if (!reached_next_user && candidate.type == kValue) {
        value = found->value;
      }
    }
    EXPECT_EQ(reached_next_user, test.reaches_next_user);
    EXPECT_EQ(value, test.expected);
  }
}

TEST(InternalKeyTest, SeededOrderingMatchesAnIndependentFieldComparator) {
  struct Record {
    std::string user;
    SequenceNumber sequence;
    ValueType type;
    InternalKey encoded;
  };
  std::mt19937_64 random(0x4b45594f52444552ULL);
  const std::array users{
      std::string(),       std::string("apple"), std::string("apple\0", 6),
      std::string("\x7f"), std::string("\x80"),  std::string("\xff")};
  std::vector<Record> records;
  for (std::size_t i = 0; i < 600; ++i) {
    std::string user = users[static_cast<std::size_t>(random() % users.size())];
    if (i % 5 == 0) {
      auto suffix = static_cast<unsigned char>(random());
      user.append(reinterpret_cast<const char*>(&suffix), 1);
    }
    const SequenceNumber sequence =
        i % 3 == 0 ? 1 + random() % 5 : 1 + random() % kMaxSequenceNumber;
    const auto type = (random() & 1U) == 0 ? kDeletion : kValue;
    Record record{std::move(user), sequence, type, {}};
    ASSERT_TRUE(record.encoded.Assign(Slice(record.user), sequence, type).ok());
    records.push_back(std::move(record));
  }

  const auto by_unsigned_byte = [](char a, char b) {
    return static_cast<unsigned char>(a) < static_cast<unsigned char>(b);
  };
  std::vector<std::size_t> expected(records.size());
  std::iota(expected.begin(), expected.end(), std::size_t{0});
  auto actual = expected;
  std::stable_sort(
      expected.begin(), expected.end(), [&](std::size_t a, std::size_t b) {
        const auto& left = records[a];
        const auto& right = records[b];
        if (left.user != right.user) {
          return std::lexicographical_compare(
              left.user.begin(), left.user.end(), right.user.begin(),
              right.user.end(), by_unsigned_byte);
        }
        if (left.sequence != right.sequence) {
          return left.sequence > right.sequence;
        }
        return static_cast<std::uint8_t>(left.type) >
               static_cast<std::uint8_t>(right.type);
      });
  const InternalKeyComparator less;
  std::stable_sort(
      actual.begin(), actual.end(), [&](std::size_t a, std::size_t b) {
        return less(records[a].encoded.Encode(), records[b].encoded.Encode());
      });
  EXPECT_EQ(actual, expected);
}

TEST(SequenceReservationTest, CoversEmptyInitialSingleAndMultiOperationRanges) {
  SequenceRange range{99, 100};
  ASSERT_TRUE(ReserveSequenceRange(0, 0, range).ok());
  EXPECT_EQ(range.first, 0U);
  EXPECT_EQ(range.last, 0U);
  ASSERT_TRUE(ReserveSequenceRange(0, 1, range).ok());
  EXPECT_EQ(range.first, 1U);
  EXPECT_EQ(range.last, 1U);
  ASSERT_TRUE(ReserveSequenceRange(4, 10, range).ok());
  EXPECT_EQ(range.first, 5U);
  EXPECT_EQ(range.last, 14U);
  ASSERT_TRUE(ReserveSequenceRange(14, 0, range).ok());
  EXPECT_EQ(range.first, 0U);
  EXPECT_EQ(range.last, 14U);
}

TEST(SequenceReservationTest, ChecksExactExhaustionAndOverflowTransactionally) {
  SequenceRange range;
  ASSERT_TRUE(ReserveSequenceRange(0, kMaxSequenceNumber, range).ok());
  EXPECT_EQ(range.first, 1U);
  EXPECT_EQ(range.last, kMaxSequenceNumber);
  ASSERT_TRUE(ReserveSequenceRange(kMaxSequenceNumber - 2, 2, range).ok());
  EXPECT_EQ(range.first, kMaxSequenceNumber - 1);
  EXPECT_EQ(range.last, kMaxSequenceNumber);
  EXPECT_TRUE(
      ReserveSequenceRange(kMaxSequenceNumber, 1, range).IsResourceExhausted());
  EXPECT_TRUE(ReserveSequenceRange(kMaxSequenceNumber - 2, 3, range)
                  .IsResourceExhausted());
  EXPECT_TRUE(
      ReserveSequenceRange(1, std::numeric_limits<std::uint64_t>::max(), range)
          .IsResourceExhausted());
  EXPECT_TRUE(ReserveSequenceRange(kMaxSequenceNumber + 1, 0, range)
                  .IsInvalidArgument());
  EXPECT_TRUE(
      ReserveSequenceRange(std::numeric_limits<SequenceNumber>::max(), 1, range)
          .IsInvalidArgument());
  EXPECT_EQ(range.first, kMaxSequenceNumber - 1);
  EXPECT_EQ(range.last, kMaxSequenceNumber);
  ASSERT_TRUE(ReserveSequenceRange(kMaxSequenceNumber, 0, range).ok());
  EXPECT_EQ(range.first, 0U);
  EXPECT_EQ(range.last, kMaxSequenceNumber);
}

}  // namespace
}  // namespace lsmkv
