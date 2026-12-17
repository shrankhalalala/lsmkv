#include "memtable/memtable.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <utility>

#include "concurrent_readers.h"
#include "db/write_batch_internal.h"
#include "util/coding.h"

namespace lsmkv {
namespace {

constexpr auto kValue = ValueType::kTypeValue;
constexpr auto kDeletion = ValueType::kTypeDeletion;

void ExpectLookup(const MemTable& table, Slice key, SequenceNumber sequence,
                  LookupKind expected, Slice expected_value = {}) {
  LookupResult result;
  const auto status = table.Get(key, sequence, result);
  ASSERT_TRUE(status.ok()) << status.ToString();
  EXPECT_EQ(result.kind, expected);
  EXPECT_EQ(result.value, expected_value);
}

TEST(MemTableTest, PreparedNodesOwnBytesAndPublishAtSequenceCeiling) {
  MemTable table;
  MemTable::PreparedBatch staged;
  WriteBatch batch;
  batch.Put(Slice("key"), Slice("first"));
  batch.Delete(Slice("key"));
  batch.Put(Slice("key"), Slice("last"));
  {
    std::string encoded;
    ASSERT_TRUE(
        WriteBatchAccess::Encode(batch, kMaxSequenceNumber - 2, encoded).ok());
    DecodedBatch decoded;
    ASSERT_TRUE(DecodeWriteBatch(Slice(encoded), decoded).ok());
    ASSERT_TRUE(table.PrepareBatch(decoded, staged).ok());
  }
  ExpectLookup(table, Slice("key"), kMaxSequenceNumber, LookupKind::kMissing);
  const auto reserved = table.MemoryUsage();
  table.PublishPreparedBatch(staged);
  EXPECT_EQ(table.MemoryUsage(), reserved);
  ExpectLookup(table, Slice("key"), kMaxSequenceNumber - 2, LookupKind::kValue,
               Slice("first"));
  ExpectLookup(table, Slice("key"), kMaxSequenceNumber - 1,
               LookupKind::kTombstone);
  ExpectLookup(table, Slice("key"), kMaxSequenceNumber, LookupKind::kValue,
               Slice("last"));

  batch.Clear();
  batch.Put(Slice("key"), Slice("duplicate"));
  std::string encoded;
  ASSERT_TRUE(
      WriteBatchAccess::Encode(batch, kMaxSequenceNumber, encoded).ok());
  DecodedBatch decoded;
  ASSERT_TRUE(DecodeWriteBatch(Slice(encoded), decoded).ok());
  EXPECT_TRUE(table.PrepareBatch(decoded, staged).IsInvalidArgument());
  SequenceRange range{5, 6};
  EXPECT_TRUE(ReserveSequenceRange(decoded.last_sequence(), 1, range)
                  .IsResourceExhausted());
  EXPECT_EQ(range.first, 5U);
  EXPECT_EQ(range.last, 6U);
}

TEST(MemTableTest, EmptyAndSingleValue) {
  MemTable table;
  EXPECT_EQ(table.MemoryUsage(), 0U);
  ExpectLookup(table, Slice("key"), 0, LookupKind::kMissing);
  ExpectLookup(table, Slice("key"), kMaxSequenceNumber, LookupKind::kMissing);
  ASSERT_TRUE(table.Add(1, kValue, Slice("key"), Slice("value")).ok());
  ExpectLookup(table, Slice("key"), 1, LookupKind::kValue, Slice("value"));
  EXPECT_EQ(table.MemoryUsage(), Arena::kBlockSize);
}

TEST(MemTableTest, CopiesBinaryInputsAndKeepsBorrowedResultsStable) {
  MemTable table;
  std::string key("a\0\xff", 3);
  std::string value("v\0\x80", 3);
  ASSERT_TRUE(table.Add(1, kValue, Slice(key), Slice(value)).ok());
  key.assign("changed");
  value.clear();
  LookupResult saved;
  ASSERT_TRUE(table.Get(Slice("a\0\xff", 3), 1, saved).ok());
  ASSERT_EQ(saved.kind, LookupKind::kValue);
  EXPECT_EQ(saved.value, Slice("v\0\x80", 3));
  ASSERT_TRUE(table.Add(2, kValue, Slice(), Slice()).ok());
  ExpectLookup(table, Slice(), 2, LookupKind::kValue, Slice());
  std::string payload(1024, 'q');
  for (SequenceNumber sequence = 3; sequence <= 130; ++sequence) {
    const auto another = std::to_string(sequence);
    ASSERT_TRUE(
        table.Add(sequence, kValue, Slice(another), Slice(payload)).ok());
  }
  EXPECT_GT(table.MemoryUsage(), Arena::kBlockSize);
  EXPECT_EQ(saved.value, Slice("v\0\x80", 3));
  LookupResult reread;
  ASSERT_TRUE(table.Get(Slice("a\0\xff", 3), kMaxSequenceNumber, reread).ok());
  EXPECT_EQ(saved.value.data(), reread.value.data());
}

TEST(MemTableTest, EnforcesKeyValueAndSequenceLimitsBeforeAllocation) {
  MemTable table;
  std::string key(kMaxUserKeySize + 1, 'k');
  EXPECT_TRUE(table.Add(1, kValue, Slice(key), Slice()).IsInvalidArgument());
  EXPECT_TRUE(table.Add(0, kValue, Slice(), Slice()).IsInvalidArgument());
  EXPECT_TRUE(table.Add(kMaxSequenceNumber + 1, kValue, Slice(), Slice())
                  .IsInvalidArgument());
  EXPECT_TRUE(table.Add(1, static_cast<ValueType>(42), Slice(), Slice())
                  .IsInvalidArgument());
  EXPECT_TRUE(
      table.Add(1, kDeletion, Slice(), Slice("invalid")).IsInvalidArgument());
  EXPECT_EQ(table.MemoryUsage(), 0U);

  LookupResult output{LookupKind::kValue, Slice("untouched")};
  EXPECT_TRUE(table.Get(Slice(key), 1, output).IsInvalidArgument());
  EXPECT_TRUE(
      table.Get(Slice(), kMaxSequenceNumber + 1, output).IsInvalidArgument());
  EXPECT_EQ(output.kind, LookupKind::kValue);
  EXPECT_EQ(output.value, Slice("untouched"));

  key.pop_back();
  ASSERT_TRUE(
      table.Add(kMaxSequenceNumber, kValue, Slice(key), Slice("v")).ok());
  ExpectLookup(table, Slice(key), kMaxSequenceNumber, LookupKind::kValue,
               Slice("v"));
}

TEST(MemTableTest, AcceptsMaximumValueAndRejectsOneMoreByte) {
  MemTable table;
  const std::string large(kMaxMemTableValueSize + 1U, '\xa5');
  EXPECT_TRUE(
      table.Add(1, kValue, Slice("key"), Slice(large)).IsInvalidArgument());
  EXPECT_EQ(table.MemoryUsage(), 0U);
  const Slice value(large.data(), kMaxMemTableValueSize);
  ASSERT_TRUE(table.Add(1, kValue, Slice("key"), value).ok());
  ExpectLookup(table, Slice("key"), 1, LookupKind::kValue, value);
  // One dedicated record plus the shared block containing the node.
  EXPECT_EQ(table.MemoryUsage(),
            kMaxMemTableValueSize + Arena::kBlockSize + 1 + 11 + 4);
}

TEST(MemTableTest, HistoricalSeeksDistinguishTombstoneMissAndReinsertion) {
  MemTable table;
  ASSERT_TRUE(table.Add(8, kValue, Slice("a"), Slice("left")).ok());
  ASSERT_TRUE(table.Add(1, kValue, Slice("key"), Slice("v1")).ok());
  ASSERT_TRUE(table.Add(2, kValue, Slice("key"), Slice("v2")).ok());
  ASSERT_TRUE(table.Add(3, kDeletion, Slice("key"), Slice()).ok());
  ASSERT_TRUE(table.Add(5, kValue, Slice("key"), Slice("v5")).ok());
  ASSERT_TRUE(table.Add(1, kValue, Slice("z"), Slice("right")).ok());

  ExpectLookup(table, Slice("key"), 0, LookupKind::kMissing);
  ExpectLookup(table, Slice("key"), 1, LookupKind::kValue, Slice("v1"));
  ExpectLookup(table, Slice("key"), 2, LookupKind::kValue, Slice("v2"));
  ExpectLookup(table, Slice("key"), 3, LookupKind::kTombstone);
  ExpectLookup(table, Slice("key"), 4, LookupKind::kTombstone);
  ExpectLookup(table, Slice("key"), 5, LookupKind::kValue, Slice("v5"));
  ExpectLookup(table, Slice("key"), 900, LookupKind::kValue, Slice("v5"));
  for (Slice absent : {Slice(), Slice("missing"), Slice("zz")}) {
    ExpectLookup(table, absent, 900, LookupKind::kMissing);
  }
}

TEST(MemTableTest, DuplicateInternalKeyPreservesFirstImmutableRecord) {
  MemTable table;
  ASSERT_TRUE(table.Add(1, kValue, Slice("key"), Slice("original")).ok());
  const auto usage = table.MemoryUsage();
  for (int i = 0; i < 200; ++i) {
    EXPECT_TRUE(table.Add(1, kValue, Slice("key"), Slice("replacement"))
                    .IsInvalidArgument());
  }
  EXPECT_EQ(table.MemoryUsage(), usage);
  ExpectLookup(table, Slice("key"), 1, LookupKind::kValue, Slice("original"));

  // A different type has a different internal trailer. Equal-sequence lookup
  // chooses the highest type as defined by the internal-key comparator.
  ASSERT_TRUE(table.Add(1, kDeletion, Slice("key"), Slice()).ok());
  ExpectLookup(table, Slice("key"), 1, LookupKind::kValue, Slice("original"));
}

TEST(MemTableTest, RecordCodecMatchesFormatAndAllowsBorrowedInput) {
  std::string encoded;
  ASSERT_TRUE(AppendInternalKey(encoded, Slice("a\0", 2), 7, kValue).ok());
  ASSERT_TRUE(
      EncodeMemTableRecord(Slice(encoded), Slice("\0\xff", 2), encoded).ok());
  const std::string expected(
      "\x0a"
      "a\0\x01\x07\0\0\0\0\0\0\x02\0\xff",
      14);
  EXPECT_EQ(encoded, expected);
  MemTableRecord record;
  ASSERT_TRUE(DecodeMemTableRecord(Slice(encoded), record).ok());
  EXPECT_EQ(record.key.user_key, Slice("a\0", 2));
  EXPECT_EQ(record.key.sequence, 7U);
  EXPECT_EQ(record.key.type, kValue);
  EXPECT_EQ(record.internal_key.data(), encoded.data() + 1);
  EXPECT_EQ(record.value, Slice("\0\xff", 2));
}

TEST(MemTableTest, RecordCodecRejectsTruncationAndCorruptionTransactionally) {
  InternalKey deletion;
  ASSERT_TRUE(deletion.Assign(Slice("k"), 1, kDeletion).ok());
  std::string valid;
  ASSERT_TRUE(EncodeMemTableRecord(deletion.Encode(), Slice(), valid).ok());
  MemTableRecord result{
      Slice("sentinel"), {Slice("keep"), 7, kValue}, Slice("old")};
  const auto reject = [&](Slice input) {
    EXPECT_TRUE(DecodeMemTableRecord(input, result).IsCorruption());
    EXPECT_EQ(result.internal_key, Slice("sentinel"));
    EXPECT_EQ(result.key.user_key, Slice("keep"));
    EXPECT_EQ(result.key.sequence, 7U);
    EXPECT_EQ(result.key.type, kValue);
    EXPECT_EQ(result.value, Slice("old"));
  };
  for (std::size_t length = 0; length < valid.size(); ++length) {
    reject(Slice(valid.data(), length));
  }
  auto malformed = valid + "trailing";
  reject(Slice(malformed));
  malformed = valid;
  malformed[2] = '\x02';  // Unknown type in the fixed trailer.
  reject(Slice(malformed));
  malformed = valid;
  malformed[3] = '\0';  // Stored sequence zero.
  reject(Slice(malformed));
  malformed = valid;
  malformed.back() = '\x01';
  malformed += 'x';  // Tombstones require an empty value.
  reject(Slice(malformed));
  malformed =
      std::string("\x89\0", 2) + valid.substr(1);  // Noncanonical length.
  reject(Slice(malformed));
  malformed = valid.substr(0, valid.size() - 1);
  coding::PutVarint32(malformed, kMaxMemTableValueSize + 1U);
  reject(Slice(malformed));
  malformed.clear();
  coding::PutVarint32(malformed,
                      static_cast<std::uint32_t>(kMaxUserKeySize +
                                                 kInternalKeyTrailerSize + 1));
  reject(Slice(malformed));

  const std::string original = valid;
  EXPECT_TRUE(EncodeMemTableRecord(deletion.Encode(), Slice("bad"), valid)
                  .IsInvalidArgument());
  EXPECT_TRUE(
      EncodeMemTableRecord(Slice(), Slice(), valid).IsInvalidArgument());
  EXPECT_EQ(valid, original);
}

struct Version {
  ValueType type;
  std::string value;
};

using History = std::map<std::string, std::map<SequenceNumber, Version>>;

void CheckModel(const MemTable& table, const History& model,
                const std::string& user, SequenceNumber sequence) {
  const auto by_user = model.find(user);
  if (by_user != model.end()) {
    const auto bound = by_user->second.upper_bound(sequence);
    if (bound != by_user->second.begin()) {
      const auto& version = std::prev(bound)->second;
      if (version.type == kDeletion) {
        ExpectLookup(table, Slice(user), sequence, LookupKind::kTombstone);
      } else {
        ExpectLookup(table, Slice(user), sequence, LookupKind::kValue,
                     Slice(version.value));
      }
      return;
    }
  }
  ExpectLookup(table, Slice(user), sequence, LookupKind::kMissing);
}

TEST(MemTableTest, SeededVersionedWorkloadAgreesWithIndependentHistory) {
  constexpr unsigned kSeed = 20261213;
  std::mt19937 random(kSeed);
  MemTable table(99519);
  History model;
  const std::array users{
      std::string(),       std::string("a"),    std::string("a\0\xff", 3),
      std::string("\x80"), std::string("\xff"), std::string("missing")};
  for (SequenceNumber sequence = 1; sequence <= 1500; ++sequence) {
    SCOPED_TRACE(::testing::Message()
                 << "seed " << kSeed << " write " << sequence);
    const auto& user = users[random() % (users.size() - 1)];
    const auto type = random() % 3 == 0 ? kDeletion : kValue;
    const auto value = type == kDeletion || sequence % 7 == 0
                           ? std::string()
                           : std::to_string(random());
    ASSERT_TRUE(table.Add(sequence, type, Slice(user), Slice(value)).ok());
    model[user].emplace(sequence, Version{type, value});
    for (int i = 0; i < 3; ++i) {
      const auto& target = users[random() % users.size()];
      const auto read_sequence = random() % (sequence + 5);
      SCOPED_TRACE(::testing::Message() << "read sequence " << read_sequence);
      CheckModel(table, model, target, read_sequence);
    }
  }
}

TEST(MemTableTest, ConcurrentWatermarkAndHistoricalReads) {
  constexpr SequenceNumber kCount = 1536;
  constexpr std::size_t kKeys = 13;
  std::array<std::string, kKeys> users;
  for (std::size_t i = 0; i < kKeys; ++i) {
    users[i] = "key" + std::to_string(i);
  }
  History model;
  for (SequenceNumber sequence = 1; sequence <= kCount; ++sequence) {
    const auto& user = users[(sequence - 1) % kKeys];
    const auto type = ((sequence - 1) / kKeys) % 4 == 1 ? kDeletion : kValue;
    auto value = type == kDeletion ? std::string() : std::to_string(sequence);
    model[user].emplace(sequence, Version{type, std::move(value)});
  }

  MemTable table(48313);
  std::atomic<SequenceNumber> committed{0};
  {
    test::ConcurrentReaders readers([&](std::size_t reader) {
      const auto watermark = committed.load(std::memory_order_acquire);
      const auto& user = users[(watermark + reader) % kKeys];
      const auto& recent =
          users[watermark == 0 ? reader : (watermark - 1) % kKeys];
      CheckModel(table, model, recent, watermark);
      CheckModel(table, model, user, watermark / 2);
      ExpectLookup(table, Slice("missing"), watermark, LookupKind::kMissing);
    });
    readers.Checkpoint();
    for (SequenceNumber sequence = 1; sequence <= kCount; ++sequence) {
      const auto& user = users[(sequence - 1) % kKeys];
      const auto& version = model.at(user).at(sequence);
      ASSERT_TRUE(
          table.Add(sequence, version.type, Slice(user), Slice(version.value))
              .ok());
      // A newly linked record still obeys the reader's older watermark.
      if (sequence % 32 == 0) {
        CheckModel(table, model, user, sequence - 1);
      }
      committed.store(sequence, std::memory_order_release);
      if (sequence % 32 == 0) {
        readers.Checkpoint();
      }
    }
  }
  for (const auto& user : users) {
    CheckModel(table, model, user, kCount);
  }
}

TEST(MemTableTest, FrozenTraversalRejectsOutstandingPreparationAndMutation) {
  MemTable table;
  MemTable::FrozenCursor cursor;
  EXPECT_TRUE(table.Traverse(cursor).IsInvalidArgument());
  WriteBatch batch;
  batch.Put(Slice("z"), Slice("first"));
  batch.Put(Slice("a"), Slice("second"));
  batch.Delete(Slice("z"));
  std::string encoded;
  ASSERT_TRUE(WriteBatchAccess::Encode(batch, 1, encoded).ok());
  DecodedBatch decoded;
  ASSERT_TRUE(DecodeWriteBatch(Slice(encoded), decoded).ok());
  {
    MemTable::PreparedBatch discarded;
    ASSERT_TRUE(table.PrepareBatch(decoded, discarded).ok());
    EXPECT_TRUE(table.Freeze().IsInvalidArgument());
  }
  MemTable::PreparedBatch prepared;
  ASSERT_TRUE(table.PrepareBatch(decoded, prepared).ok());
  MemTable::PreparedBatch moved(std::move(prepared));
  EXPECT_TRUE(table.Freeze().IsInvalidArgument());
  table.PublishPreparedBatch(moved);
  ASSERT_TRUE(table.Freeze().ok());
  EXPECT_TRUE(table.Freeze().IsInvalidArgument());
  EXPECT_TRUE(table.PrepareBatch(decoded, moved).IsInvalidArgument());
  EXPECT_TRUE(table.Add(4, ValueType::kTypeValue, Slice(""), Slice(""))
                  .IsInvalidArgument());
  ASSERT_TRUE(table.Traverse(cursor).ok());
  for (const auto expected : std::array<SequenceNumber, 3>{2, 3, 1}) {
    ASSERT_TRUE(cursor.Valid());
    MemTableRecord record;
    ASSERT_TRUE(cursor.Next(record).ok());
    EXPECT_EQ(record.key.sequence, expected);
    if (expected == 3) {
      EXPECT_EQ(record.key.type, ValueType::kTypeDeletion);
    }
  }
  EXPECT_FALSE(cursor.Valid());
}

}  // namespace
}  // namespace lsmkv
