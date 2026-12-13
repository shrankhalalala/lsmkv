#include "wal/log_recovery.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "wal_test_support.h"

namespace lsmkv::wal {
namespace {

std::string Fixture(const std::vector<std::string>& payloads) {
  auto env = NewMemEnv();
  std::unique_ptr<WritableFile> file;
  EXPECT_TRUE(
      env->NewWritableFile("/fixture", WriteMode::kCreateExclusive, file).ok());
  std::unique_ptr<LogWriter> writer;
  EXPECT_TRUE(LogWriter::Create(std::move(file), writer).ok());
  for (const auto& payload : payloads) {
    EXPECT_TRUE(writer->Append(Slice(payload)).ok());
  }
  EXPECT_TRUE(writer->Close().ok());
  std::unique_ptr<RandomAccessFile> input;
  EXPECT_TRUE(env->NewRandomAccessFile("/fixture", input).ok());
  std::uint64_t size = 0;
  EXPECT_TRUE(input->Size(size).ok());
  std::string result(static_cast<std::size_t>(size), '\0');
  std::size_t read = 0;
  EXPECT_TRUE(input->ReadAt(0, result.data(), result.size(), read).ok());
  EXPECT_EQ(read, result.size());
  return result;
}

void CheckCuts(const std::string& bytes, const std::vector<std::size_t>& ends,
               const std::set<std::size_t>& cuts) {
  auto env = NewMemEnv();
  for (const auto cut : cuts) {
    SCOPED_TRACE(cut);
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(
        env->NewWritableFile("/cut", WriteMode::kCreateOrTruncate, file).ok());
    ASSERT_TRUE(file->Append(Slice(bytes.data(), cut)).ok());
    const auto last = std::upper_bound(ends.begin(), ends.end(), cut);
    const auto count = static_cast<SequenceNumber>(last - ends.begin());
    const auto safe = count == 0 ? 0U : *std::prev(last);
    std::vector<SequenceNumber> accepted;
    const auto consume = [&](const DecodedBatch& batch) {
      accepted.push_back(batch.first_sequence());
      return Status::OK();
    };
    RecoveryReport report;
    ASSERT_TRUE(InspectLog(*file, {}, report, consume).ok());
    EXPECT_EQ(report.observed_size, cut);
    EXPECT_EQ(report.last_validated_end, safe);
    EXPECT_EQ(report.last_sequence, count);
    ASSERT_EQ(accepted.size(), count);
    for (std::size_t i = 0; i < accepted.size(); ++i) {
      EXPECT_EQ(accepted[i], i + 1);
    }
    EXPECT_EQ(report.needs_repair(), safe != cut);
    RecoveryReport paranoid;
    const auto strict = InspectLog(*file, {true}, paranoid);
    EXPECT_EQ(strict.IsCorruption(), safe != cut);
    EXPECT_EQ(strict.ok(), safe == cut);
    std::uint64_t size = 0;
    ASSERT_TRUE(file->Size(size).ok());
    EXPECT_EQ(size, cut);  // Inspection does not mutate the file.
  }
}

TEST(LogRecoveryTest, EveryByteCutInSmallMultiRecordLog) {
  std::vector<std::string> batches;
  std::vector<std::size_t> ends;
  std::size_t offset = 0;
  for (SequenceNumber seq = 1; seq <= 3; ++seq) {
    batches.push_back(test::BatchBytes(seq, Slice("key")));
    offset += batches.back().size() + kHeaderSize;
    ends.push_back(offset);
  }
  const auto bytes = Fixture(batches);
  ASSERT_EQ(bytes.size(), offset);
  std::set<std::size_t> cuts;
  for (std::size_t i = 0; i <= bytes.size(); ++i) cuts.insert(i);
  CheckCuts(bytes, ends, cuts);
}

TEST(LogRecoveryTest, FragmentedCutsUseWholeLogicalRecordBoundaries) {
  const auto first = test::BatchBytes(1, Slice("first"));
  const auto first_end = first.size() + kHeaderSize;
  const std::string data(100U * 1024, '\x83');
  const auto last = test::BatchBytes(2, Slice("big"), Slice(data));
  const auto bytes = Fixture({first, last});
  ASSERT_GT(bytes.size(), 3 * kBlockSize);
  std::set<std::size_t> cuts{0,
                             first_end,
                             first_end + 1,
                             first_end + 6,
                             first_end + 7,
                             bytes.size() - 1,
                             bytes.size()};
  for (std::size_t block = kBlockSize; block < bytes.size();
       block += kBlockSize) {
    for (auto delta : {0U, 1U, 6U, 7U, 8U}) cuts.insert(block + delta);
    cuts.insert(block - 1);
  }
  constexpr unsigned seed = 20261215;
  SCOPED_TRACE(seed);
  std::mt19937 random(seed);
  for (int i = 0; i < 64; ++i) cuts.insert(random() % (bytes.size() + 1));
  CheckCuts(bytes, {first_end, bytes.size()}, cuts);
}

TEST(LogRecoveryTest, SeededBinaryBatchesAcrossVariedOffsets) {
  constexpr unsigned seed = 0x4d313457;
  SCOPED_TRACE(seed);
  std::mt19937 random(seed);
  const auto binary = [&](std::size_t size) {
    std::string bytes(size, '\0');
    for (auto& byte : bytes) byte = static_cast<char>(random() & 0xffU);
    return bytes;
  };
  struct ExpectedOperation {
    ValueType type;
    std::string key;
    std::string value;
  };
  std::vector<std::vector<ExpectedOperation>> expected;
  std::vector<std::string> payloads;
  SequenceNumber next_sequence = 1;
  for (int i = 0; i < 40; ++i) {
    auto& operations = expected.emplace_back();
    WriteBatch batch;
    const auto count = 1U + random() % 3U;
    for (unsigned j = 0; j < count; ++j) {
      auto key = binary(random() % 27U);
      if (random() % 4U == 0) {
        batch.Delete(Slice(key));
        operations.push_back({ValueType::kTypeDeletion, std::move(key), {}});
      } else {
        auto value = binary(random() % 80000U);
        batch.Put(Slice(key), Slice(value));
        operations.push_back(
            {ValueType::kTypeValue, std::move(key), std::move(value)});
      }
    }
    ASSERT_TRUE(
        WriteBatchAccess::Encode(batch, next_sequence, payloads.emplace_back())
            .ok());
    next_sequence += count;
  }
  auto env = NewMemEnv();
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
  const auto bytes = Fixture(payloads);
  ASSERT_TRUE(file->Append(Slice(bytes)).ok());
  RecoveryReport report;
  std::size_t batch_index = 0;
  SequenceNumber sequence = 1;
  const auto consume = [&](const DecodedBatch& batch) {
    EXPECT_EQ(batch.first_sequence(), sequence);
    if (batch_index == expected.size())
      return Status::Corruption("extra batch");
    auto cursor = batch.Operations();
    BatchOperation op{};
    for (const auto& want : expected[batch_index++]) {
      if (!cursor.Next(op)) return Status::Corruption("missing operation");
      EXPECT_EQ(op.type, want.type);
      EXPECT_EQ(op.key, Slice(want.key));
      EXPECT_EQ(op.value, Slice(want.value));
      ++sequence;
    }
    EXPECT_FALSE(cursor.Next(op));
    return Status::OK();
  };
  ASSERT_TRUE(InspectLog(*file, {true}, report, consume).ok());
  EXPECT_EQ(batch_index, expected.size());
  EXPECT_EQ(sequence, next_sequence);
  EXPECT_EQ(report.last_sequence, next_sequence - 1);
}

TEST(LogRecoveryTest, ValidatedRepairThenAppendAndRecoverAgain) {
  auto env = NewMemEnv();
  std::unique_ptr<FileLock> lock;
  ASSERT_TRUE(env->LockFile("/LOCK", lock).ok());
  const auto first = test::BatchBytes(1, Slice("first"));
  const auto second = test::BatchBytes(2, Slice("second"));
  auto bytes = Fixture({first, second});
  bytes.resize(bytes.size() - 2);
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env->NewWritableFile("/000001.log", WriteMode::kCreateExclusive, file)
          .ok());
  ASSERT_TRUE(file->Append(Slice(bytes)).ok());

  RecoveryReport report;
  std::unique_ptr<LogWriter> writer;
  std::vector<SequenceNumber> accepted;
  ASSERT_TRUE(LogRecovery::Reopen(std::move(file), {}, report, writer,
                                  [&](const DecodedBatch& batch) {
                                    accepted.push_back(batch.first_sequence());
                                    return Status::OK();
                                  })
                  .ok());
  EXPECT_EQ(accepted, (std::vector<SequenceNumber>{1}));
  EXPECT_EQ(report.observed_size, bytes.size());
  EXPECT_EQ(report.last_validated_end, first.size() + kHeaderSize);
  EXPECT_TRUE(report.needs_repair());
  ASSERT_TRUE(writer->Append(Slice(second)).ok());
  ASSERT_TRUE(writer->Sync().ok());
  ASSERT_TRUE(writer->Close().ok());

  std::unique_ptr<RandomAccessFile> input;
  ASSERT_TRUE(env->NewRandomAccessFile("/000001.log", input).ok());
  ASSERT_TRUE(InspectLog(*input, {true}, report).ok());
  EXPECT_EQ(report.last_sequence, 2U);
  EXPECT_EQ(report.last_validated_end, report.observed_size);
}

TEST(LogRecoveryTest, CleanPaddingAndInterruptedPaddingResumeAtCorrectOffset) {
  // A single small-key Put has 18 encoded overhead bytes at this value size.
  const std::string value(kBlockSize - kHeaderSize - 3 - 18, 'p');
  const auto first = test::BatchBytes(1, Slice("a"), Slice(value));
  ASSERT_EQ(first.size() + kHeaderSize, kBlockSize - 3);
  const auto second = test::BatchBytes(2, Slice("b"));
  for (const auto pads : {2U, 3U}) {
    auto env = NewMemEnv();
    std::unique_ptr<WritableFile> file;
    auto bytes = Fixture({first});
    bytes.append(pads, '\0');
    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
    ASSERT_TRUE(file->Append(Slice(bytes)).ok());
    RecoveryReport report;
    std::unique_ptr<LogWriter> writer;
    ASSERT_TRUE(LogRecovery::Reopen(std::move(file), {}, report, writer).ok());
    EXPECT_EQ(report.needs_repair(), pads < 3);
    EXPECT_EQ(report.last_validated_end, kBlockSize - 3);
    ASSERT_TRUE(writer->Append(Slice(second)).ok());
    ASSERT_TRUE(writer->Close().ok());
    std::unique_ptr<RandomAccessFile> input;
    ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
    LogReader reader(*input);
    LogRecord record;
    ASSERT_TRUE(reader.Next(record).ok());
    ASSERT_TRUE(reader.Next(record).ok());
    EXPECT_EQ(record.start_offset, kBlockSize);
    EXPECT_EQ(record.bytes, second);
  }
}

TEST(LogRecoveryTest, NeverRepairsInvalidBatchOrSequenceProgression) {
  const auto first = test::BatchBytes(1, Slice("first"));
  const auto gap = test::BatchBytes(3, Slice("gap"));
  const auto duplicate = test::BatchBytes(1, Slice("duplicate"));
  for (const auto& invalid : {std::string("valid checksum but invalid batch"),
                              std::string(), gap, duplicate}) {
    const auto bytes = Fixture({first, invalid});
    auto env = NewMemEnv();
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
    ASSERT_TRUE(file->Append(Slice(bytes)).ok());
    RecoveryReport report;
    report.last_sequence = 77;
    std::unique_ptr<LogWriter> writer;
    int consumed = 0;
    EXPECT_TRUE(LogRecovery::Reopen(std::move(file), {}, report, writer,
                                    [&](const DecodedBatch&) {
                                      ++consumed;
                                      return Status::OK();
                                    })
                    .IsCorruption());
    EXPECT_EQ(consumed, 1);
    EXPECT_EQ(report.last_sequence, 77U);
    EXPECT_EQ(writer, nullptr);
    std::unique_ptr<RandomAccessFile> input;
    ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
    std::uint64_t extent = 0;
    ASSERT_TRUE(input->Size(extent).ok());
    EXPECT_EQ(extent, bytes.size());
  }
  auto env = NewMemEnv();
  const auto bytes = Fixture({gap});
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
  ASSERT_TRUE(file->Append(Slice(bytes)).ok());
  RecoveryReport report;
  EXPECT_TRUE(InspectLog(*file, {}, report).IsCorruption());
}

TEST(LogRecoveryTest, FailedRepairAndChangedExtentLeaveNoWriter) {
  const auto first = test::BatchBytes(1, Slice("first"));
  const auto second = test::BatchBytes(2, Slice("second"));
  auto torn = Fixture({first, second});
  torn.pop_back();
  for (int mode = 0; mode < 4; ++mode) {
    SCOPED_TRACE(mode);
    auto env = NewMemEnv();
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
    ASSERT_TRUE(file->Append(Slice(torn)).ok());
    auto failing = std::make_unique<test::FailingFile>(std::move(file));
    failing->fail_truncate = mode == 0;
    failing->fail_sync = mode == 1;
    failing->change_extent = mode == 2;
    failing->fail_reads = mode == 3;
    RecoveryReport report;
    report.last_sequence = 77;
    std::unique_ptr<LogWriter> writer;
    EXPECT_TRUE(LogRecovery::Reopen(std::move(failing), {}, report, writer)
                    .IsIOError());
    EXPECT_EQ(report.last_sequence, 77U);
    EXPECT_EQ(writer, nullptr);
    std::unique_ptr<RandomAccessFile> input;
    ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
    std::uint64_t extent = 0;
    ASSERT_TRUE(input->Size(extent).ok());
    EXPECT_EQ(extent, mode == 1 ? first.size() + kHeaderSize : torn.size());
    if (mode == 1) {
      // A clean read after a failed sync must still pass a new sync.
      ASSERT_TRUE(
          env->NewWritableFile("/log", WriteMode::kAppendExisting, file).ok());
      auto still_bad = std::make_unique<test::FailingFile>(std::move(file));
      still_bad->fail_sync = true;
      EXPECT_TRUE(LogRecovery::Reopen(std::move(still_bad), {}, report, writer)
                      .IsIOError());
      EXPECT_EQ(writer, nullptr);
    }
  }
}

TEST(LogRecoveryTest, RefusesCorruptTailsAndDoesNotReuseOldInspection) {
  auto env = NewMemEnv();
  const auto first = test::BatchBytes(1, Slice("first"));
  const auto second = test::BatchBytes(2, Slice("second"));
  auto torn = Fixture({first, second});
  const char final_byte = torn.back();
  torn.pop_back();
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
  ASSERT_TRUE(file->Append(Slice(torn)).ok());
  RecoveryReport report;
  ASSERT_TRUE(InspectLog(*file, {}, report).ok());
  EXPECT_TRUE(report.needs_repair());

  std::unique_ptr<WritableFile> reopen;
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kAppendExisting, reopen).ok());
  std::unique_ptr<LogWriter> writer;
  EXPECT_TRUE(
      LogWriter::OpenExisting(std::move(reopen), writer).IsCorruption());

  const char wrong = final_byte == 'x' ? 'y' : 'x';
  ASSERT_TRUE(file->Append(Slice(&wrong, 1)).ok());
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kAppendExisting, reopen).ok());
  EXPECT_TRUE(LogRecovery::Reopen(std::move(reopen), {}, report, writer)
                  .IsCorruption());
  EXPECT_EQ(writer, nullptr);
  std::uint64_t extent = 0;
  ASSERT_TRUE(file->Size(extent).ok());
  EXPECT_EQ(extent, torn.size() + 1);
}

}  // namespace
}  // namespace lsmkv::wal
