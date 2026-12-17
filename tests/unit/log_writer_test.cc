#include "wal/log_writer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>

#include "wal/log_reader.h"
#include "wal_test_support.h"

namespace lsmkv::wal {
namespace {

TEST(LogWriterTest, KnownPhysicalBytesAndChecksum) {
  auto env = NewMemEnv();
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
  std::unique_ptr<LogWriter> writer;
  ASSERT_TRUE(LogWriter::Create(std::move(file), writer).ok());
  ASSERT_TRUE(writer->Append(Slice("a\0\xff", 3)).ok());
  ASSERT_TRUE(writer->Append(Slice()).ok());
  ASSERT_TRUE(writer->Close().ok());
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kAppendExisting, file).ok());
  std::array<char, 32> bytes{};
  std::size_t read = 0;
  ASSERT_TRUE(file->ReadAt(0, bytes.data(), bytes.size(), read).ok());
  // Independently computed Castagnoli CRCs: bb3f5b9d and a016d052.
  EXPECT_EQ(Slice(bytes.data(), read), Slice("\x56\x61\xbe\x59\x03\0\x01"
                                             "a\0\xff"
                                             "\x05\x2b\x28\x43\0\0\x01",
                                             17));
}

TEST(LogWriterTest, BoundaryPayloadsAndOffsetReopen) {
  constexpr std::array<std::size_t, 9> sizes{0,     1,     32760, 32761, 32762,
                                             32767, 32768, 32769, 65536};
  for (const auto size : sizes) {
    SCOPED_TRACE(size);
    auto env = NewMemEnv();
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
    std::unique_ptr<LogWriter> writer;
    ASSERT_TRUE(LogWriter::Create(std::move(file), writer).ok());
    const std::string first(size, '\xff');
    ASSERT_TRUE(writer->Append(Slice(first)).ok());
    ASSERT_TRUE(writer->Close().ok());

    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kAppendExisting, file).ok());
    ASSERT_TRUE(LogWriter::OpenExisting(std::move(file), writer).ok());
    const std::string second(100U * 1024, '\0');
    ASSERT_TRUE(writer->Append(Slice(second)).ok());
    ASSERT_TRUE(writer->Append(Slice("last")).ok());
    ASSERT_TRUE(writer->Close().ok());
    std::unique_ptr<RandomAccessFile> input;
    ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
    LogReader reader(*input);
    LogRecord record;
    for (Slice expected : {Slice(first), Slice(second), Slice("last")}) {
      ASSERT_TRUE(reader.Next(record).ok());
      EXPECT_EQ(record.kind, ReadKind::kRecord);
      EXPECT_EQ(Slice(record.bytes), expected);
      EXPECT_EQ(reader.last_record_end(), record.end_offset);
    }
    ASSERT_TRUE(reader.Next(record).ok());
    EXPECT_EQ(record.kind, ReadKind::kEof);
  }
}

TEST(LogWriterTest, EmitsPaddingAndHeaderOnlyFirstAtExactOffsets) {
  for (std::size_t remainder = 0; remainder <= kHeaderSize; ++remainder) {
    SCOPED_TRACE(remainder);
    auto env = NewMemEnv();
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
    std::unique_ptr<LogWriter> writer;
    ASSERT_TRUE(LogWriter::Create(std::move(file), writer).ok());
    const std::string first(kBlockSize - kHeaderSize - remainder, 'a');
    ASSERT_TRUE(writer->Append(Slice(first)).ok());
    ASSERT_TRUE(writer->Close().ok());
    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kAppendExisting, file).ok());
    ASSERT_TRUE(LogWriter::OpenExisting(std::move(file), writer).ok());
    ASSERT_TRUE(writer->Append(Slice("x")).ok());
    ASSERT_TRUE(writer->Close().ok());

    std::unique_ptr<RandomAccessFile> input;
    ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
    std::array<char, 15> raw{};
    std::size_t got = 0;
    ASSERT_TRUE(
        input->ReadAt(kBlockSize - remainder, raw.data(), raw.size(), got)
            .ok());
    ASSERT_EQ(got, remainder + kHeaderSize + 1);
    if (remainder == kHeaderSize) {
      EXPECT_EQ(Slice(raw.data(), remainder),
                Slice("\x64\x51\xd0\xe9\0\0\x02", 7));
      EXPECT_EQ(raw[remainder + 6], 4);
    } else {
      EXPECT_TRUE(std::all_of(raw.data(), raw.data() + remainder,
                              [](char c) { return c == 0; }));
      EXPECT_EQ(raw[remainder + 6], 1);
    }
    LogReader reader(*input);
    LogRecord result;
    ASSERT_TRUE(reader.Next(result).ok());
    ASSERT_TRUE(reader.Next(result).ok());
    EXPECT_EQ(result.start_offset,
              remainder == kHeaderSize ? kBlockSize - kHeaderSize : kBlockSize);
    EXPECT_EQ(result.last_fragment_offset, kBlockSize);
    EXPECT_EQ(result.end_offset, kBlockSize + kHeaderSize + 1);
  }
}

TEST(LogWriterTest, EmptyCheckedAppendIncludesHeaderAfterTailPadding) {
  for (std::size_t tail = 1; tail <= kHeaderSize; ++tail) {
    SCOPED_TRACE(tail);
    auto env = NewMemEnv();
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(
        env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
    std::unique_ptr<LogWriter> writer;
    ASSERT_TRUE(LogWriter::Create(std::move(file), writer).ok());
    const std::string first(kBlockSize - kHeaderSize - tail, 'a');
    ASSERT_TRUE(writer->Append(Slice(first)).ok());
    std::uint64_t end = 0;
    ASSERT_TRUE(writer->PredictEnd(0, end).ok());
    EXPECT_EQ(end, tail < kHeaderSize ? kBlockSize + kHeaderSize : kBlockSize);
    ASSERT_TRUE(writer->AppendChecked(Slice(), end).ok());
    ASSERT_TRUE(writer->Close().ok());
    std::unique_ptr<RandomAccessFile> input;
    ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
    LogReader reader(*input);
    LogRecord record;
    ASSERT_TRUE(reader.Next(record).ok());
    ASSERT_TRUE(reader.Next(record).ok());
    EXPECT_EQ(record.kind, ReadKind::kRecord);
    EXPECT_TRUE(record.bytes.empty());
    EXPECT_EQ(record.end_offset, end);
  }
}

TEST(LogWriterTest, MaximumLogicalRecordOnDisk) {
  test::TempDir directory;
  ASSERT_FALSE(directory.path().empty());
  auto* env = Env::Default();
  const auto path = directory.path() + "/log";
  {
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(
        env->NewWritableFile(path, WriteMode::kCreateExclusive, file).ok());
    std::unique_ptr<LogWriter> writer;
    ASSERT_TRUE(LogWriter::Create(std::move(file), writer).ok());
    std::string record(kMaxLogicalRecordSize + 1, 'q');
    record.front() = '\0';
    record[kMaxLogicalRecordSize - 1] = 'z';
    EXPECT_TRUE(writer->Append(Slice(record)).IsInvalidArgument());
    EXPECT_FALSE(writer->failed());
    ASSERT_TRUE(
        writer->Append(Slice(record.data(), kMaxLogicalRecordSize)).ok());
    ASSERT_TRUE(writer->Close().ok());
  }
  std::unique_ptr<RandomAccessFile> input;
  ASSERT_TRUE(env->NewRandomAccessFile(path, input).ok());
  LogReader reader(*input);
  LogRecord record;
  ASSERT_TRUE(reader.Next(record).ok());
  ASSERT_EQ(record.bytes.size(), kMaxLogicalRecordSize);
  EXPECT_EQ(record.bytes.front(), '\0');
  EXPECT_EQ(record.bytes.back(), 'z');
  EXPECT_TRUE(std::all_of(record.bytes.begin() + 1, record.bytes.end() - 1,
                          [](char c) { return c == 'q'; }));
  ASSERT_TRUE(reader.Next(record).ok());
  EXPECT_EQ(record.kind, ReadKind::kEof);
}

TEST(LogWriterTest, AppendFailureBeforeOrAfterPrefixPoisonsWriter) {
  for (const auto call : {0, 1}) {
    for (const std::size_t prefix : {std::size_t{0}, std::size_t{2}}) {
      SCOPED_TRACE(call);
      SCOPED_TRACE(prefix);
      auto env = NewMemEnv();
      std::unique_ptr<WritableFile> file;
      ASSERT_TRUE(
          env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
      auto failing = std::make_unique<test::FailingFile>(std::move(file));
      auto* faults = failing.get();
      faults->prefix = prefix;
      faults->fail_append_call = call;
      std::unique_ptr<LogWriter> writer;
      ASSERT_TRUE(LogWriter::Create(std::move(failing), writer).ok());
      EXPECT_TRUE(writer->Append(Slice("payload")).IsIOError());
      EXPECT_TRUE(writer->failed());
      EXPECT_TRUE(writer->Append(Slice("blocked")).IsIOError());
      EXPECT_TRUE(writer->Sync().IsIOError());
      EXPECT_EQ(faults->append_calls, call + 1);
      EXPECT_TRUE(writer->Close().ok());

      std::unique_ptr<RandomAccessFile> input;
      ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
      std::uint64_t size = 0;
      ASSERT_TRUE(input->Size(size).ok());
      EXPECT_EQ(size, (call == 0 ? 0 : kHeaderSize) + prefix);
      LogReader reader(*input);
      LogRecord result;
      ASSERT_TRUE(reader.Next(result).ok());
      EXPECT_EQ(result.kind,
                size == 0 ? ReadKind::kEof : ReadKind::kIncompleteTail);
    }
  }
}

TEST(LogWriterTest, FailedSyncAndClosePropagate) {
  auto env = NewMemEnv();
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env->NewWritableFile("/log", WriteMode::kCreateExclusive, file).ok());
  auto failing = std::make_unique<test::FailingFile>(std::move(file));
  failing->fail_sync = true;
  failing->fail_close = true;
  std::unique_ptr<LogWriter> writer;
  ASSERT_TRUE(LogWriter::Create(std::move(failing), writer).ok());
  ASSERT_TRUE(writer->Append(Slice("maybe durable")).ok());
  EXPECT_TRUE(writer->Sync().IsIOError());
  EXPECT_TRUE(writer->failed());
  EXPECT_TRUE(writer->Append(Slice("blocked")).IsIOError());
  EXPECT_TRUE(writer->Close().IsIOError());
  std::unique_ptr<RandomAccessFile> input;
  ASSERT_TRUE(env->NewRandomAccessFile("/log", input).ok());
  LogReader reader(*input);
  LogRecord result;
  ASSERT_TRUE(reader.Next(result).ok());
  EXPECT_EQ(result.bytes, "maybe durable");
}

}  // namespace
}  // namespace lsmkv::wal
