#include "table/block.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "table/block_builder.h"

namespace lsmkv::table {
namespace {

// The fixtures use literal hex and an independent little-endian byte emitter.
std::string Hex(const char* bytes) {
  std::istringstream input(bytes);
  std::string result;
  unsigned byte;
  while (input >> std::hex >> byte) result.push_back(static_cast<char>(byte));
  return result;
}

void AppendLittleEndian(std::string& bytes, std::uint64_t value, int width) {
  for (int index = 0; index < width; ++index) {
    bytes.push_back(static_cast<char>(value & 0xff));
    value >>= 8;
  }
}

std::string WithRestarts(std::string entries,
                         std::initializer_list<std::uint32_t> offsets) {
  for (const auto offset : offsets) AppendLittleEndian(entries, offset, 4);
  AppendLittleEndian(entries, offsets.size(), 4);
  return entries;
}

std::string MinimumBlock() {
  return Hex("00 08 00 01 01 00 00 00 00 00 00 00 00 00 00 01 00 00 00");
}

std::string HistoryBlock() {
  return Hex(
      "00 0a 02 61 00 01 00 01 00 00 00 00 00 ff 00 "
      "02 08 00 00 01 00 00 00 00 00 00 "
      "00 0a 00 61 01 01 ff ff ff ff ff ff ff "
      "00 09 01 62 01 01 00 00 00 00 00 00 78 "
      "00 00 00 00 1a 00 00 00 02 00 00 00");
}

struct ReferenceEntry {
  InternalKey key;
  std::string value;
};

ReferenceEntry Record(Slice user, SequenceNumber sequence, ValueType type,
                      std::string value = {}) {
  InternalKey key;
  EXPECT_TRUE(key.Assign(user, sequence, type).ok());
  return {std::move(key), std::move(value)};
}

std::vector<ReferenceEntry> History() {
  return {Record(Slice("a\0", 2), 256, ValueType::kTypeValue, Hex("ff 00")),
          Record(Slice("a\0", 2), 1, ValueType::kTypeDeletion),
          Record(Slice("a\1", 2), kMaxSequenceNumber, ValueType::kTypeValue),
          Record(Slice("b"), 1, ValueType::kTypeValue, "x")};
}

void ExpectTraversal(const Block& block,
                     const std::vector<ReferenceEntry>& expected) {
  auto cursor = block.NewCursor();
  ASSERT_TRUE(cursor.First().ok());
  for (const auto& entry : expected) {
    ASSERT_TRUE(cursor.Valid());
    EXPECT_EQ(cursor.key(), entry.key.Encode());
    EXPECT_EQ(cursor.value(), Slice(entry.value));
    ASSERT_TRUE(cursor.Next().ok());
  }
  EXPECT_FALSE(cursor.Valid());
  EXPECT_TRUE(cursor.status().ok());
  EXPECT_TRUE(cursor.Next().ok());
  EXPECT_FALSE(cursor.Valid());
}

void ExpectSeek(BlockCursor& cursor, const InternalKey& target,
                const std::vector<ReferenceEntry>& expected) {
  const auto iterator = std::lower_bound(
      expected.begin(), expected.end(), target.Encode(),
      [](const ReferenceEntry& entry, Slice boundary) {
        return InternalKeyComparator{}(entry.key.Encode(), boundary);
      });
  ASSERT_TRUE(cursor.Seek(target).ok());
  ASSERT_EQ(cursor.Valid(), iterator != expected.end());
  if (cursor.Valid()) {
    EXPECT_EQ(cursor.key(), iterator->key.Encode());
    EXPECT_EQ(cursor.value(), Slice(iterator->value));
  }
  EXPECT_TRUE(cursor.status().ok());
}

TEST(BlockFormatTest, CanonicalHandlesAndOutputPreservation) {
  const auto byte_pairs = Hex("7f 80 01 00 00");
  std::string encoded = "sentinel";
  ASSERT_TRUE(EncodeBlockHandle({127, 128}, encoded).ok());
  EXPECT_EQ(encoded, Hex("7f 80 01"));
  Slice remaining(byte_pairs);
  BlockHandle handle{};
  ASSERT_TRUE(ConsumeBlockHandle(remaining, handle).ok());
  EXPECT_EQ(handle.offset, 127U);
  EXPECT_EQ(handle.size, 128U);
  ASSERT_TRUE(ConsumeBlockHandle(remaining, handle).ok());
  EXPECT_EQ(handle.offset, 0U);
  EXPECT_EQ(handle.size, 0U);
  EXPECT_TRUE(remaining.empty());
  ASSERT_TRUE(EncodeBlockHandle(handle, encoded).ok());
  EXPECT_EQ(encoded, Hex("00 00"));
  EXPECT_TRUE(EncodeBlockHandle({1, 0}, encoded).IsInvalidArgument());
  EXPECT_EQ(encoded, Hex("00 00"));

  ASSERT_TRUE(EncodeBlockHandle({UINT64_MAX, UINT64_MAX}, encoded).ok());
  const auto limit = Hex("ff ff ff ff ff ff ff ff ff 01");
  EXPECT_EQ(encoded, limit + limit);
  remaining = Slice(encoded);
  ASSERT_TRUE(ConsumeBlockHandle(remaining, handle).ok());
  EXPECT_EQ(handle.offset, UINT64_MAX);
  EXPECT_EQ(handle.size, UINT64_MAX);
  for (const char* bytes : {"", "00", "80 00 01", "01 00", "00 80",
                            "ff ff ff ff ff ff ff ff ff 02 01"}) {
    SCOPED_TRACE(bytes);
    const auto malformed = Hex(bytes);
    remaining = Slice(malformed);
    EXPECT_TRUE(ConsumeBlockHandle(remaining, handle).IsCorruption());
    EXPECT_EQ(remaining, Slice(malformed));
    EXPECT_EQ(handle.offset, UINT64_MAX);
    EXPECT_EQ(handle.size, UINT64_MAX);
  }
}

TEST(BlockFormatTest, GoldenTrailerCoversPayloadThenCompression) {
  auto payload = MinimumBlock();
  const auto golden = Hex("00 4e d0 00 e7");
  const auto made = MakeBlockTrailer(Slice(payload));
  EXPECT_EQ(Slice(made.data(), made.size()), Slice(golden));
  EXPECT_TRUE(VerifyBlockTrailer(Slice(payload), Slice(golden)).ok());
  for (std::size_t size = 0; size < golden.size(); ++size) {
    EXPECT_TRUE(VerifyBlockTrailer(Slice(payload), Slice(golden.data(), size))
                    .IsCorruption());
  }
  const auto too_long = golden + 'x';
  EXPECT_TRUE(
      VerifyBlockTrailer(Slice(payload), Slice(too_long)).IsCorruption());
  // CRC of the literal golden payload followed by byte 1 (independent vector).
  const auto unsupported = Hex("01 79 ec fc e4");
  EXPECT_TRUE(
      VerifyBlockTrailer(Slice(payload), Slice(unsupported)).IsNotSupported());
  auto wrong = golden;
  wrong[0] = 1;
  EXPECT_TRUE(VerifyBlockTrailer(Slice(payload), Slice(wrong)).IsCorruption());
  payload[3] ^= 1;
  EXPECT_TRUE(VerifyBlockTrailer(Slice(payload), Slice(golden)).IsCorruption());
}

TEST(DataBlockTest, MinimumGoldenAndOneShotFinish) {
  const auto expected = MinimumBlock();
  const auto entry = Record({}, 1, ValueType::kTypeValue);
  BlockBuilder builder;
  std::string result = "sentinel";
  EXPECT_TRUE(builder.Finish(result).IsInvalidArgument());
  EXPECT_EQ(result, "sentinel");
  ASSERT_TRUE(builder.Add(entry.key.Encode(), {}).ok());
  ASSERT_TRUE(builder.Finish(result).ok());
  EXPECT_EQ(result, expected);
  EXPECT_TRUE(builder.Finish(result).IsInvalidArgument());
  EXPECT_TRUE(builder.Add(entry.key.Encode(), {}).IsInvalidArgument());
  EXPECT_EQ(result, expected);

  Block block;
  ASSERT_TRUE(Block::Open(Slice(expected), block).ok());
  ExpectTraversal(block, {entry});
}

TEST(DataBlockTest, BinaryGoldenWithPrefixesVersionsTombstoneAndRestarts) {
  const auto expected = HistoryBlock();
  const auto entries = History();
  BlockBuilder builder(2);
  for (const auto& entry : entries) {
    ASSERT_TRUE(builder.Add(entry.key.Encode(), Slice(entry.value)).ok());
  }
  std::string result;
  ASSERT_TRUE(builder.Finish(result).ok());
  EXPECT_EQ(result, expected);
  Block block;
  ASSERT_TRUE(Block::Open(Slice(expected), block).ok());
  ExpectTraversal(block, entries);
}

TEST(DataBlockTest, GoldenVarintBoundariesIncludingLongSharedPrefix) {
  for (std::size_t length : {127U, 128U}) {
    const std::string user(length - 8, 'k');
    const std::string value(length, '\xff');
    const auto entry = Record(Slice(user), 1, ValueType::kTypeValue, value);
    const auto header = length == 127 ? Hex("00 7f 7f") : Hex("00 80 01 80 01");
    const auto golden = WithRestarts(
        header + user + Hex("01 01 00 00 00 00 00 00") + value, {0});
    BlockBuilder builder;
    ASSERT_TRUE(builder.Add(entry.key.Encode(), Slice(value)).ok());
    std::string result;
    ASSERT_TRUE(builder.Finish(result).ok());
    EXPECT_EQ(result, golden);
    Block block;
    ASSERT_TRUE(Block::Open(Slice(golden), block).ok());
    ExpectTraversal(block, {entry});
  }

  const std::string user(128, 'k');
  const std::vector<ReferenceEntry> entries{
      Record(Slice(user), 2, ValueType::kTypeValue),
      Record(Slice(user), 1, ValueType::kTypeValue)};
  const auto golden =
      WithRestarts(Hex("00 88 01 00") + user + Hex("01 02 00 00 00 00 00 00") +
                       Hex("81 01 07 00 01 00 00 00 00 00 00"),
                   {0});
  BlockBuilder builder;
  for (const auto& entry : entries) {
    ASSERT_TRUE(builder.Add(entry.key.Encode(), {}).ok());
  }
  std::string result;
  ASSERT_TRUE(builder.Finish(result).ok());
  EXPECT_EQ(result, golden);
  Block block;
  ASSERT_TRUE(Block::Open(Slice(golden), block).ok());
  ExpectTraversal(block, entries);
  auto cursor = block.NewCursor();
  ExpectSeek(cursor, entries.back().key, entries);
  ExpectSeek(cursor, entries.front().key, entries);
}

TEST(DataBlockTest, LowerBoundsAndRepeatedSeeksOnGolden) {
  const auto bytes = HistoryBlock();
  const auto expected = History();
  Block block;
  ASSERT_TRUE(Block::Open(Slice(bytes), block).ok());
  auto cursor = block.NewCursor();
  for (const auto& entry : expected) ExpectSeek(cursor, entry.key, expected);
  for (const auto& query :
       {Record(Slice("c"), 1, ValueType::kTypeValue),
        Record({}, 1, ValueType::kTypeValue),
        Record(Slice("a\0", 2), 55, ValueType::kTypeValue),
        Record(Slice("a\0", 2), 1, ValueType::kTypeValue),
        Record(Slice("a\2", 2), 1, ValueType::kTypeValue)}) {
    ExpectSeek(cursor, query.key, expected);
  }
  InternalKey zero;
  ASSERT_TRUE(zero.AssignForLookup(Slice("a\0", 2), 0).ok());
  ExpectSeek(cursor, zero, expected);
  ASSERT_TRUE(cursor.First().ok());
  EXPECT_TRUE(cursor.Seek(InternalKey{}).IsInvalidArgument());
  ASSERT_TRUE(cursor.Valid());
  EXPECT_EQ(cursor.key(), expected.front().key.Encode());
}

TEST(DataBlockTest, AcceptsVariableRestartsAndUnlistedSharedZero) {
  const auto regular = HistoryBlock();
  const auto bytes = WithRestarts(regular.substr(0, 52), {0, 39});
  Block block;
  ASSERT_TRUE(Block::Open(Slice(bytes), block).ok());
  const auto expected = History();
  ExpectTraversal(block, expected);
  auto cursor = block.NewCursor();
  ExpectSeek(cursor, expected[2].key, expected);
  ExpectSeek(cursor, expected[3].key, expected);
}

TEST(DataBlockTest, RejectsInvalidBuilderInputWithoutLosingPrecedingEntry) {
  const auto entries = History();
  BlockBuilder builder;
  ASSERT_TRUE(
      builder.Add(entries[0].key.Encode(), Slice(entries[0].value)).ok());
  EXPECT_TRUE(builder.Add(entries[0].key.Encode(), {}).IsInvalidArgument());
  const auto newer = Record(Slice("a\0", 2), 257, ValueType::kTypeValue);
  EXPECT_TRUE(builder.Add(newer.key.Encode(), {}).IsInvalidArgument());
  EXPECT_TRUE(
      builder.Add(entries[1].key.Encode(), Slice("x")).IsInvalidArgument());
  EXPECT_TRUE(builder.Add(Slice("short"), {}).IsInvalidArgument());
  const auto unknown = Hex("02 01 00 00 00 00 00 00");
  const auto zero = Hex("01 00 00 00 00 00 00 00");
  EXPECT_TRUE(builder.Add(Slice(unknown), {}).IsInvalidArgument());
  EXPECT_TRUE(builder.Add(Slice(zero), {}).IsInvalidArgument());
  std::string oversize_user(kMaxUserKeySize + 1, 'x');
  oversize_user += unknown;
  EXPECT_TRUE(builder.Add(Slice(oversize_user), {}).IsInvalidArgument());
  ASSERT_TRUE(builder.Add(entries[1].key.Encode(), {}).ok());
  std::string bytes;
  ASSERT_TRUE(builder.Finish(bytes).ok());
  Block block;
  ASSERT_TRUE(Block::Open(Slice(bytes), block).ok());
  ExpectTraversal(block, {entries[0], entries[1]});
  for (const auto interval : {0U, 65536U}) {
    BlockBuilder invalid(interval);
    EXPECT_TRUE(invalid.Add(entries[0].key.Encode(), {}).IsInvalidArgument());
  }
}

TEST(DataBlockTest, MaximumKeyValueAndExactBlockCap) {
  const std::string user(kMaxUserKeySize, 'a');
  const auto first =
      Record(Slice(user), kMaxSequenceNumber, ValueType::kTypeValue);
  const auto second = Record(Slice("b"), 1, ValueType::kTypeValue);
  const auto third = Record(Slice("c"), 1, ValueType::kTypeValue);
  std::string value(kMaxDataValueSize + 1, 'v');
  BlockBuilder builder(1);
  EXPECT_TRUE(
      builder.Add(first.key.Encode(), Slice(value)).IsInvalidArgument());
  value.pop_back();
  ASSERT_TRUE(builder.Add(first.key.Encode(), Slice(value)).ok());
  // Eight header bytes, the max key and value, five more header bytes,
  // another nine-byte key, and three fixed32 words leave this exact value size.
  const auto last_value_size =
      kMaxDataBlockSize -
      (8 + kMaxBlockKeySize + kMaxDataValueSize + 5 + 9 + 12);
  ASSERT_TRUE(
      builder.Add(second.key.Encode(), Slice(value.data(), last_value_size))
          .ok());
  EXPECT_TRUE(builder.Add(third.key.Encode(), {}).IsResourceExhausted());
  std::string bytes;
  ASSERT_TRUE(builder.Finish(bytes).ok());
  ASSERT_EQ(bytes.size(), kMaxDataBlockSize);
  {
    Block block;
    ASSERT_TRUE(Block::Open(Slice(bytes), block).ok());
    auto cursor = block.NewCursor();
    ASSERT_TRUE(cursor.First().ok());
    ASSERT_TRUE(cursor.Valid());
    EXPECT_EQ(cursor.key(), first.key.Encode());
    EXPECT_EQ(cursor.value(), Slice(value));
    ASSERT_TRUE(cursor.Next().ok());
    ASSERT_TRUE(cursor.Valid());
    EXPECT_EQ(cursor.key(), second.key.Encode());
    EXPECT_EQ(cursor.value().size(), last_value_size);
    ASSERT_TRUE(cursor.Next().ok());
    EXPECT_FALSE(cursor.Valid());
  }
  bytes.push_back(0);
  Block block;
  EXPECT_TRUE(Block::Open(Slice(bytes), block).IsCorruption());
}

TEST(DataBlockTest, RejectsMalformedFieldsAndPreservesPreviouslyOpenedBlock) {
  const auto good = MinimumBlock();
  Block block;
  ASSERT_TRUE(Block::Open(Slice(good), block).ok());
  const auto entries = good.substr(0, 11);
  const std::vector<std::string> cases{
      {},
      Hex("00 00 00 00"),
      entries + Hex("00 00 00 00"),
      entries + Hex("00 00 00 00 ff ff ff ff"),
      WithRestarts("", {0}),
      WithRestarts(entries, {1}),
      WithRestarts(entries, {0, 4}),
      WithRestarts(entries, {0, 11}),
      WithRestarts(entries, {0, UINT32_MAX}),
      WithRestarts(entries + entries + entries, {0, 22, 11}),
      WithRestarts(entries + entries, {0, 0}),
      WithRestarts(Hex("80"), {0}),
      WithRestarts(Hex("00 80 00 00"), {0}),
      WithRestarts(Hex("ff ff ff ff 10 00 00"), {0}),
      WithRestarts(Hex("80 80 80 80 80 00"), {0}),
      WithRestarts(Hex("00 89 80 04 00"), {0}),     // Internal key max + 1.
      WithRestarts(Hex("00 08 81 80 80 20"), {0}),  // Value max + 1.
      WithRestarts(Hex("00 ff ff ff ff 0f ff ff ff ff 0f"), {0}),
      WithRestarts(Hex("01 07 00 01 00 00 00 00 00 00"), {0}),
      WithRestarts(entries + Hex("09 00 00"), {0}),
      WithRestarts(entries + Hex("01 07 00 02 00 00 00 00 00 00"), {0, 11}),
      WithRestarts(Hex("00 07 00 01 01 00 00 00 00 00"), {0}),
      WithRestarts(Hex("00 08 00 02 01 00 00 00 00 00 00"), {0}),
      WithRestarts(Hex("00 08 00 01 00 00 00 00 00 00 00"), {0}),
      WithRestarts(Hex("00 08 01 00 01 00 00 00 00 00 00 78"), {0}),
      WithRestarts(entries + entries, {0}),
      WithRestarts(entries + Hex("00 08 00 01 02 00 00 00 00 00 00"), {0}),
      WithRestarts(entries + Hex("ff"), {0}),
      WithRestarts(entries.substr(0, 10), {0}),
      WithRestarts(Hex("00 08 01 01 01 00 00 00 00 00 00"), {0}),
  };
  for (std::size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_TRUE(Block::Open(Slice(cases[i]), block).IsCorruption());
  }
  for (std::size_t size = 0; size < good.size(); ++size) {
    SCOPED_TRACE(size);
    EXPECT_TRUE(Block::Open(Slice(good.data(), size), block).IsCorruption());
  }
  ExpectTraversal(block, {Record({}, 1, ValueType::kTypeValue)});
}

TEST(DataBlockTest, EnforcesRestartGapIncludingFinalSpan) {
  std::string entries;
  for (std::uint32_t seq = 65536; seq > 0; --seq) {
    entries.append("\0\10\0", 3);
    AppendLittleEndian(entries, (std::uint64_t{seq} << 8) | 1, 8);
  }
  const auto valid_max = WithRestarts(entries.substr(0, 65535 * 11), {0});
  const auto invalid_tail = WithRestarts(entries, {0});
  auto one_more = entries;
  one_more.append("\0\11\0a", 4);
  AppendLittleEndian(one_more, (std::uint64_t{1} << 8) | 1, 8);
  const auto invalid_middle = WithRestarts(one_more, {0, 65536 * 11});
  Block block;
  ASSERT_TRUE(Block::Open(Slice(valid_max), block).ok());
  EXPECT_TRUE(Block::Open(Slice(invalid_tail), block).IsCorruption());
  EXPECT_TRUE(Block::Open(Slice(invalid_middle), block).IsCorruption());
}

TEST(DataBlockTest, MovedCursorKeepsPositionAndSourceCanReposition) {
  const auto payload = HistoryBlock();
  const auto expected = History();
  auto source = [&] {
    Block block;
    EXPECT_TRUE(Block::Open(Slice(payload), block).ok());
    return block.NewCursor();
  }();
  ASSERT_TRUE(source.First().ok());
  ASSERT_TRUE(source.Next().ok());
  auto moved = std::move(source);
  EXPECT_FALSE(source.Valid());
  ASSERT_TRUE(moved.Valid());
  EXPECT_EQ(moved.key(), expected[1].key.Encode());
  EXPECT_EQ(moved.value(), Slice(expected[1].value));
  ASSERT_TRUE(source.First().ok());
  ASSERT_TRUE(source.Valid());
  EXPECT_EQ(source.key(), expected[0].key.Encode());

  source = std::move(moved);
  EXPECT_FALSE(moved.Valid());
  ASSERT_TRUE(source.Valid());
  EXPECT_EQ(source.key(), expected[1].key.Encode());
  EXPECT_EQ(source.value(), Slice(expected[1].value));
  ASSERT_TRUE(source.Next().ok());
  EXPECT_EQ(source.key(), expected[2].key.Encode());
  ExpectSeek(moved, expected[3].key, expected);
}

TEST(DataBlockTest, SharedRawPrefixCanCrossThePreviousUserKeyBoundary) {
  // The second user key includes the first key's value-type byte.
  const auto payload = WithRestarts(Hex("00 09 00 61 01 ff 01 00 00 00 00 00 "
                                        "02 08 00 00 01 00 00 00 00 00 00"),
                                    {0});
  const std::vector<ReferenceEntry> expected{
      Record(Slice("a"), 511, ValueType::kTypeValue),
      Record(Slice("a\1", 2), 1, ValueType::kTypeDeletion)};
  Block block;
  ASSERT_TRUE(Block::Open(Slice(payload), block).ok());
  ExpectTraversal(block, expected);
  auto cursor = block.NewCursor();
  ExpectSeek(cursor, expected[1].key, expected);
  ExpectSeek(cursor, expected[0].key, expected);
}

TEST(DataBlockTest, DenseMaximumKeysAcrossTwoFullRestartIntervals) {
  constexpr SequenceNumber span = 65535;
  const std::string user(65536, '\0');
  std::string entries;
  std::uint32_t second_restart = 0;
  std::vector<SequenceNumber> sequences;
  for (SequenceNumber seq = 2 * span; seq != 0; --seq) {
    if (seq == span)
      second_restart = static_cast<std::uint32_t>(entries.size());
    if (seq == 2 * span || seq == span) {
      // Canonical varints for (0, 65544, 0).
      entries.append("\x00\x88\x80\x04\x00", 5);
      entries.append(user);
    } else {
      // Canonical varints for (65536, 8, 0).
      entries.append("\x80\x80\x04\x08\x00", 5);
    }
    const auto sequence = seq == 2 * span ? kMaxSequenceNumber : seq;
    AppendLittleEndian(entries, (sequence << 8) | (sequence % 5 != 0), 8);
    sequences.push_back(sequence);
  }
  const auto payload = WithRestarts(std::move(entries), {0, second_restart});
  ASSERT_EQ(payload.size(), 1834994U);
  Block block;
  ASSERT_TRUE(Block::Open(Slice(payload), block).ok());
  auto cursor = block.NewCursor();
  for (const SequenceNumber query :
       {SequenceNumber{1}, span + 1, span, span - 1, kMaxSequenceNumber,
        kMaxSequenceNumber - 1, SequenceNumber{0}}) {
    SCOPED_TRACE(query);
    InternalKey target;
    ASSERT_TRUE(target.AssignForLookup(Slice(user), query).ok());
    const auto expected = std::lower_bound(sequences.begin(), sequences.end(),
                                           query, std::greater<>{});
    ASSERT_TRUE(cursor.Seek(target).ok());
    ASSERT_EQ(cursor.Valid(), expected != sequences.end());
    if (cursor.Valid()) {
      ParsedInternalKey found;
      ASSERT_TRUE(ParseInternalKey(cursor.key(), found).ok());
      EXPECT_EQ(found.sequence, *expected);
      EXPECT_EQ(found.user_key, Slice(user));
      EXPECT_EQ(found.type, *expected % 5 == 0 ? ValueType::kTypeDeletion
                                               : ValueType::kTypeValue);
      EXPECT_TRUE(cursor.value().empty());
    }
  }
}

TEST(DataBlockTest, DeterministicSortedReference) {
  constexpr std::uint32_t seeds[]{1103, 84589, 0x67B2};
  constexpr std::uint32_t intervals[]{1, 2, 7, 16, 64, 65535};
  for (const auto seed : seeds) {
    std::mt19937 rng(seed);
    for (std::size_t dataset = 0; dataset < 24; ++dataset) {
      SCOPED_TRACE(::testing::Message() << seed << "/" << dataset);
      std::vector<std::string> users;
      for (std::size_t index = 0; index < 12; ++index) {
        std::string user(rng() % 140, static_cast<char>(rng()));
        user.push_back(static_cast<char>(index));
        users.push_back(std::move(user));
      }
      std::vector<ReferenceEntry> entries;
      for (SequenceNumber seq = 1; seq <= 96; ++seq) {
        const auto& user = users[rng() % users.size()];
        const auto type =
            rng() % 4 == 0 ? ValueType::kTypeDeletion : ValueType::kTypeValue;
        std::string value;
        if (type == ValueType::kTypeValue) {
          value.resize(rng() % 257);
          for (auto& byte : value) byte = static_cast<char>(rng());
        }
        entries.push_back(Record(Slice(user), seq, type, std::move(value)));
      }
      std::sort(
          entries.begin(), entries.end(), [](const auto& a, const auto& b) {
            return InternalKeyComparator{}(a.key.Encode(), b.key.Encode());
          });
      BlockBuilder builder(intervals[dataset % 6]);
      for (const auto& entry : entries) {
        ASSERT_TRUE(builder.Add(entry.key.Encode(), Slice(entry.value)).ok());
      }
      std::string bytes;
      ASSERT_TRUE(builder.Finish(bytes).ok());
      Block block;
      ASSERT_TRUE(Block::Open(Slice(bytes), block).ok());
      ExpectTraversal(block, entries);
      auto cursor = block.NewCursor();
      for (int i = 0; i < 128; ++i) {
        if (i % 4 == 0) {
          ExpectSeek(cursor, entries[rng() % entries.size()].key, entries);
        } else {
          const auto& user = users[rng() % users.size()];
          InternalKey lookup;
          ASSERT_TRUE(lookup.AssignForLookup(Slice(user), rng() % 104).ok());
          ExpectSeek(cursor, lookup, entries);
        }
      }
    }
  }
}

TEST(DataBlockTest, DeterministicMutatedPayloads) {
  const auto original = HistoryBlock();
  const auto trailer = MakeBlockTrailer(Slice(original));
  std::size_t rejected = 0;
  for (const std::uint32_t seed : {1103U, 84589U, 0x67B2U}) {
    std::mt19937 rng(seed);
    for (std::size_t i = 0; i < 256; ++i) {
      SCOPED_TRACE(::testing::Message() << seed << "/" << i);
      auto bytes = original;
      if (i % 2 == 0) {
        const auto offset = rng() % bytes.size();
        bytes[offset] ^= static_cast<char>(1U << (rng() % 8));
        EXPECT_TRUE(VerifyBlockTrailer(Slice(bytes),
                                       Slice(trailer.data(), trailer.size()))
                        .IsCorruption());
      } else {
        bytes.resize(rng() % bytes.size());
      }
      Block block;
      const auto status = Block::Open(Slice(bytes), block);
      if (!status.ok()) {
        EXPECT_TRUE(status.IsCorruption());
        ++rejected;
        continue;
      }
      // Structural decoding can accept a mutation that changes legal data.
      auto cursor = block.NewCursor();
      ASSERT_TRUE(cursor.First().ok());
      std::string previous;
      std::size_t count = 0;
      while (cursor.Valid()) {
        ASSERT_LE(++count, bytes.size() / 3);
        ParsedInternalKey key;
        ASSERT_TRUE(ParseInternalKey(cursor.key(), key).ok());
        if (key.type == ValueType::kTypeDeletion) {
          EXPECT_TRUE(cursor.value().empty());
        }
        if (!previous.empty()) {
          EXPECT_LT(
              InternalKeyComparator{}.Compare(Slice(previous), cursor.key()),
              0);
        }
        previous = cursor.key().ToString();
        ASSERT_TRUE(cursor.Next().ok());
      }
    }
  }
  EXPECT_GT(rejected, 384U);
}

}  // namespace
}  // namespace lsmkv::table
