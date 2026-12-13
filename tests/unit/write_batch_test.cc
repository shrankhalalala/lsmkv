#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "db/write_batch_internal.h"
#include "util/coding.h"

namespace lsmkv {
namespace {

TEST(WriteBatchTest, OwnershipOrderingCopyMoveAndKnownBytes) {
  WriteBatch batch;
  std::string key("a\0\x80", 3);
  std::string value("b\xff", 2);
  batch.Put(Slice(key), Slice(value));
  batch.Delete(Slice(key));
  batch.Put(Slice(key), Slice());
  const auto original_key = key;
  const auto original_value = value;
  key = "changed";
  value.clear();
  WriteBatch copied(batch);
  WriteBatch moved(std::move(copied));
  WriteBatch assigned;
  assigned = moved;
  batch.Clear();
  EXPECT_EQ(WriteBatchAccess::Count(batch), 0U);
  EXPECT_EQ(WriteBatchAccess::Count(copied), 0U);
  const WriteBatch& src = assigned;
  std::string encoded;
  ASSERT_TRUE(WriteBatchAccess::Encode(src, 7, encoded).ok());
  std::string expected("\x07\0\0\0\0\0\0\0\x03\0\0\0", 12);
  expected.append(
      "\x01\x03"
      "a\0\x80\x02"
      "b\xff",
      8);
  expected.append(
      "\0\x03"
      "a\0\x80",
      5);
  expected.append(
      "\x01\x03"
      "a\0\x80\0",
      6);
  EXPECT_EQ(encoded, expected);
  DecodedBatch decoded;
  ASSERT_TRUE(DecodeWriteBatch(Slice(encoded), decoded).ok());
  EXPECT_EQ(decoded.first_sequence(), 7U);
  EXPECT_EQ(decoded.last_sequence(), 9U);
  auto cursor = decoded.Operations();
  BatchOperation op{};
  bool first = true;
  for (const auto type : {ValueType::kTypeValue, ValueType::kTypeDeletion,
                          ValueType::kTypeValue}) {
    ASSERT_TRUE(cursor.Next(op));
    EXPECT_EQ(op.type, type);
    EXPECT_EQ(op.key, Slice(original_key));
    EXPECT_EQ(op.value, first ? Slice(original_value) : Slice());
    first = false;
  }
  EXPECT_FALSE(cursor.Next(op));
  WriteBatch reassigned;
  reassigned = std::move(assigned);
  EXPECT_EQ(WriteBatchAccess::Count(assigned), 0U);
  EXPECT_EQ(WriteBatchAccess::Count(reassigned), 3U);
}

TEST(WriteBatchTest, EmptyAndStickyInvalidBatchHaveNoWalPayload) {
  WriteBatch batch;
  std::string bytes("old");
  EXPECT_TRUE(WriteBatchAccess::Validate(batch).ok());
  EXPECT_TRUE(WriteBatchAccess::Encode(batch, 1, bytes).IsInvalidArgument());
  batch.Put(Slice(), Slice());
  const std::string too_big(kMaxUserKeySize + 1, 'x');
  batch.Delete(Slice(too_big));
  batch.Delete(Slice());
  WriteBatch copied(batch);
  EXPECT_TRUE(WriteBatchAccess::Validate(copied).IsInvalidArgument());
  EXPECT_TRUE(WriteBatchAccess::Encode(batch, 1, bytes).IsInvalidArgument());
  EXPECT_EQ(bytes, "old");
  batch.Clear();
  batch.Delete(Slice());
  ASSERT_TRUE(WriteBatchAccess::Encode(batch, kMaxSequenceNumber, bytes).ok());
  DecodedBatch decoded;
  ASSERT_TRUE(DecodeWriteBatch(Slice(bytes), decoded).ok());
  EXPECT_EQ(decoded.last_sequence(), kMaxSequenceNumber);
  batch.Put(Slice(), Slice());
  EXPECT_TRUE(WriteBatchAccess::Encode(batch, kMaxSequenceNumber, bytes)
                  .IsResourceExhausted());
  EXPECT_TRUE(WriteBatchAccess::Encode(batch, 0, bytes).IsInvalidArgument());
}

TEST(WriteBatchTest, BoundsUseCheckedArithmetic) {
  constexpr auto value = ValueType::kTypeValue;
  constexpr auto deletion = ValueType::kTypeDeletion;
  std::size_t size = 0;
  const auto budget = kMaxLogicalRecordSize - kBatchHeaderSize;
  EXPECT_TRUE(MeasureBatchAppend(deletion, 0, 0, kMaxBatchOperations - 1,
                                 budget - 2, size));
  EXPECT_EQ(size, 2U);
  EXPECT_FALSE(
      MeasureBatchAppend(deletion, 0, 0, kMaxBatchOperations, 0, size));
  EXPECT_FALSE(MeasureBatchAppend(deletion, 0, 0, 0, budget - 1, size));
  EXPECT_FALSE(MeasureBatchAppend(
      value, 0, 0, 0, std::numeric_limits<std::size_t>::max(), size));
  EXPECT_FALSE(MeasureBatchAppend(
      value, std::numeric_limits<std::size_t>::max(), 0, 0, 0, size));
  EXPECT_FALSE(
      MeasureBatchAppend(value, 0, kMaxWriteValueSize + 1U, 0, 0, size));
  EXPECT_FALSE(MeasureBatchAppend(deletion, 0, 1, 0, 0, size));
  EXPECT_FALSE(MeasureBatchAppend(static_cast<ValueType>(2), 0, 0, 0, 0, size));
  EXPECT_EQ(size, 2U);
}

TEST(WriteBatchTest, AcceptsMaximumKeyAndValue) {
  const std::string key(kMaxUserKeySize, '\xff');
  const std::string value(kMaxWriteValueSize, 'x');
  WriteBatch batch;
  batch.Put(Slice(key), Slice(value));
  std::string encoded;
  ASSERT_TRUE(WriteBatchAccess::Encode(batch, 1, encoded).ok());
  DecodedBatch decoded;
  ASSERT_TRUE(DecodeWriteBatch(Slice(encoded), decoded).ok());
  auto cursor = decoded.Operations();
  BatchOperation op{};
  ASSERT_TRUE(cursor.Next(op));
  EXPECT_EQ(op.key, Slice(key));
  EXPECT_EQ(op.value, Slice(value));
  batch.Put(Slice(),
            Slice(value));  // Two maximum values plus framing exceed 128 MiB.
  EXPECT_TRUE(WriteBatchAccess::Validate(batch).IsInvalidArgument());
}

TEST(WriteBatchTest, MalformedInputNeverReplacesValidatedOutput) {
  WriteBatch batch;
  batch.Put(Slice("key"), Slice("value"));
  std::string encoded;
  ASSERT_TRUE(WriteBatchAccess::Encode(batch, 9, encoded).ok());
  DecodedBatch output;
  ASSERT_TRUE(DecodeWriteBatch(Slice(encoded), output).ok());
  const auto reject = [&](Slice bad) {
    EXPECT_TRUE(DecodeWriteBatch(bad, output).IsCorruption());
    EXPECT_EQ(output.first_sequence(), 9U);
    EXPECT_EQ(output.count(), 1U);
  };
  for (std::size_t size = 0; size < encoded.size(); ++size) {
    reject(Slice(encoded.data(), size));
  }
  auto bad = encoded + 'x';
  reject(Slice(bad));
  for (std::size_t position : {0U, 8U, 12U}) {
    bad = encoded;
    bad[position] = position == 0 ? '\0' : '\x02';
    reject(Slice(bad));
  }
  bad = encoded;
  bad[13] = '\x83';
  bad.insert(14, 1, '\0');
  reject(Slice(bad));
  bad.clear();
  coding::PutFixed64(bad, kMaxSequenceNumber);
  coding::PutFixed32(bad, 2);
  bad.append("\0\0\0\0", 4);
  reject(Slice(bad));
  bad.clear();
  coding::PutFixed64(bad, 1);
  coding::PutFixed32(bad, kMaxBatchOperations + 1);
  reject(Slice(bad));
}

TEST(WriteBatchTest, SeededBinaryOperationsRoundTripInOriginalOrder) {
  struct Expected {
    bool put;
    std::string key;
    std::string value;
  };
  constexpr unsigned kSeed = 20261214;
  std::mt19937 random(kSeed);
  const auto bytes = [&] {
    std::string result(random() % 75, '\0');
    for (char& byte : result) {
      reinterpret_cast<unsigned char&>(byte) =
          static_cast<unsigned char>(random());
    }
    return result;
  };
  for (int run = 0; run < 50; ++run) {
    SCOPED_TRACE(::testing::Message() << "seed " << kSeed << " batch " << run);
    WriteBatch batch;
    std::vector<Expected> expected;
    for (int i = 0; i < 20; ++i) {
      const bool put = random() % 2 == 0;
      expected.push_back({put, bytes(), put ? bytes() : std::string()});
      const auto& op = expected.back();
      if (put) {
        batch.Put(Slice(op.key), Slice(op.value));
      } else {
        batch.Delete(Slice(op.key));
      }
    }
    std::string encoded;
    ASSERT_TRUE(WriteBatchAccess::Encode(batch, 51, encoded).ok());
    DecodedBatch decoded;
    ASSERT_TRUE(DecodeWriteBatch(Slice(encoded), decoded).ok());
    auto cursor = decoded.Operations();
    for (const auto& expected_op : expected) {
      BatchOperation op{};
      ASSERT_TRUE(cursor.Next(op));
      EXPECT_EQ(op.type, expected_op.put ? ValueType::kTypeValue
                                         : ValueType::kTypeDeletion);
      EXPECT_EQ(op.key, Slice(expected_op.key));
      EXPECT_EQ(op.value, Slice(expected_op.value));
    }
  }
}

}  // namespace
}  // namespace lsmkv
