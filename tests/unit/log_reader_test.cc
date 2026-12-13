#include "wal/log_reader.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "wal_test_support.h"

namespace lsmkv::wal {
namespace {

void AddFragment(std::string& bytes, RecordType type, Slice payload) {
  const auto header = MakeHeader(type, payload);
  bytes.append(header.data(), header.size());
  if (!payload.empty()) bytes.append(payload.data(), payload.size());
}

void ExpectOutcome(Slice bytes, ReadKind kind, bool corruption = false,
                   unsigned valid_records = 0) {
  auto env = NewMemEnv();
  std::unique_ptr<WritableFile> input;
  ASSERT_TRUE(
      env->NewWritableFile("/raw", WriteMode::kCreateExclusive, input).ok());
  ASSERT_TRUE(input->Append(bytes).ok());
  LogReader reader(*input);
  LogRecord result;
  for (unsigned i = 0; i < valid_records; ++i) {
    ASSERT_TRUE(reader.Next(result).ok());
    ASSERT_EQ(result.kind, ReadKind::kRecord);
  }
  result.bytes = "unchanged";
  const auto status = reader.Next(result);
  if (corruption) {
    EXPECT_TRUE(status.IsCorruption()) << status.ToString();
    EXPECT_EQ(result.bytes, "unchanged");
  } else {
    EXPECT_TRUE(status.ok()) << status.ToString();
    EXPECT_EQ(result.kind, kind);
    EXPECT_TRUE(result.bytes.empty());
  }
}

TEST(LogReaderTest, RejectsBadChecksumsAtEofAndInInterior) {
  const std::string known(
      "\x56\x61\xbe\x59\x03\0\x01"
      "a\0\xff",
      10);
  auto bad = known;
  bad.back() = 'x';
  ExpectOutcome(Slice(bad), ReadKind::kEof, true);
  bad += known;
  ExpectOutcome(Slice(bad), ReadKind::kEof, true);
  bad = known;
  bad[0] = '\0';
  ExpectOutcome(Slice(bad), ReadKind::kEof, true);
}

TEST(LogReaderTest, RejectsInvalidTransitionsAndEmptyFragments) {
  for (const auto type :
       {RecordType::kMiddle, RecordType::kLast, static_cast<RecordType>(99)}) {
    std::string raw;
    AddFragment(raw, type, Slice("x"));
    ExpectOutcome(Slice(raw), ReadKind::kEof, true);
  }
  for (const auto type : {RecordType::kFull, RecordType::kFirst,
                          RecordType::kMiddle, RecordType::kLast}) {
    std::string raw;
    AddFragment(raw, RecordType::kFirst, Slice("prefix"));
    AddFragment(raw, type,
                type == RecordType::kFull || type == RecordType::kFirst
                    ? Slice("x")
                    : Slice());
    ExpectOutcome(Slice(raw), ReadKind::kEof, true);
  }
  std::string raw;
  AddFragment(raw, RecordType::kFirst, Slice());
  ExpectOutcome(Slice(raw), ReadKind::kEof, true);
}

TEST(LogReaderTest, PlausibleCutsDifferFromImpossibleHeaders) {
  const std::string full(
      "\x56\x61\xbe\x59\x03\0\x01"
      "a\0\xff",
      10);
  for (std::size_t size = 1; size < full.size(); ++size) {
    SCOPED_TRACE(size);
    ExpectOutcome(Slice(full.data(), size), ReadKind::kIncompleteTail);
  }
  auto bad = full.substr(0, kHeaderSize);
  bad[4] = '\xff';
  bad[5] = '\xff';  // Impossible block length, despite absent payload.
  ExpectOutcome(Slice(bad), ReadKind::kEof, true);
  bad.pop_back();  // The length already proves damage even before the type.
  ExpectOutcome(Slice(bad), ReadKind::kEof, true);

  bad = full.substr(0, 7);
  bad[6] = static_cast<char>(RecordType::kLast);
  ExpectOutcome(Slice(bad), ReadKind::kEof, true);
  bad.assign(6, '\0');  // Zero length plus impossible complete CRC.
  ExpectOutcome(Slice(bad), ReadKind::kEof, true);
}

TEST(LogReaderTest, PaddingAndFragmentedTailClassification) {
  std::string raw;
  const std::string payload(kBlockSize - kHeaderSize - 3, 'p');
  AddFragment(raw, RecordType::kFull, Slice(payload));
  const auto valid = raw;
  raw.append(2, '\0');
  ExpectOutcome(Slice(raw), ReadKind::kIncompleteTail, false, 1);
  raw += '\0';
  ExpectOutcome(Slice(raw), ReadKind::kEof, false, 1);
  raw.back() = 'x';
  ExpectOutcome(Slice(raw), ReadKind::kEof, true, 1);
  raw = valid;
  raw.append(3, '\0');
  const std::string first(kBlockSize - kHeaderSize, 'f');
  AddFragment(raw, RecordType::kFirst, Slice(first));
  ExpectOutcome(Slice(raw), ReadKind::kIncompleteTail, false, 1);
  AddFragment(raw, RecordType::kMiddle, Slice(first));
  ExpectOutcome(Slice(raw), ReadKind::kIncompleteTail, false, 1);
  raw.pop_back();
  ExpectOutcome(Slice(raw), ReadKind::kIncompleteTail, false, 1);
}

TEST(LogReaderTest, OversizedLogicalRecordHeaderIsCorruptionBeforePayloadRead) {
  test::TempDir directory;
  ASSERT_FALSE(directory.path().empty());
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(Env::Default()
                  ->NewWritableFile(directory.path() + "/big",
                                    WriteMode::kCreateExclusive, file)
                  .ok());
  const std::string fragment(kBlockSize - kHeaderSize, 'z');
  std::string block;
  std::size_t total = 0;
  while (fragment.size() < kMaxLogicalRecordSize - total) {
    block.clear();
    AddFragment(block, total == 0 ? RecordType::kFirst : RecordType::kMiddle,
                Slice(fragment));
    ASSERT_TRUE(file->Append(Slice(block)).ok());
    total += fragment.size();
  }
  const auto header = MakeHeader(RecordType::kLast, Slice(fragment));
  ASSERT_LT(kMaxLogicalRecordSize - total, fragment.size());
  ASSERT_TRUE(file->Append(Slice(header.data(), header.size())).ok());
  LogReader reader(*file);
  LogRecord result;
  EXPECT_TRUE(reader.Next(result).IsCorruption());
  EXPECT_EQ(reader.last_record_end(), 0U);
}

TEST(LogReaderTest, ReadFailureIsDistinctAndTerminal) {
  auto env = NewMemEnv();
  std::unique_ptr<WritableFile> input;
  ASSERT_TRUE(
      env->NewWritableFile("/raw", WriteMode::kCreateExclusive, input).ok());
  ASSERT_TRUE(input->Append(Slice("some bytes")).ok());
  test::FailingFile failing(std::move(input));
  failing.fail_reads = true;
  LogReader reader(failing);
  LogRecord output;
  output.bytes = "old";
  EXPECT_TRUE(reader.Next(output).IsIOError());
  EXPECT_EQ(output.bytes, "old");
  failing.fail_reads = false;
  EXPECT_TRUE(reader.Next(output).IsIOError());
}

}  // namespace
}  // namespace lsmkv::wal
