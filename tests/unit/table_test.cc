#include "table/table.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <random>
#include <sstream>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "table/table_builder.h"

namespace lsmkv::table {
namespace {

struct FileState {
  std::string bytes;
  std::uint64_t size = 0;
  std::vector<std::uint64_t> reads;
  std::vector<std::size_t> read_sizes;
  std::uintptr_t last_destination = 0;
  std::uint64_t zero_read = UINT64_MAX;
  std::uint64_t fail_read = UINT64_MAX;
  std::uint64_t short_read = UINT64_MAX;
  bool fail_write = false;
  bool short_write = false;
  bool zero_write = false;
  bool fail_size = false;
  bool store = true;
  int closes = 0;
};

class TestFile final : public WritableFile {
 public:
  explicit TestFile(std::shared_ptr<FileState> state)
      : state_(std::move(state)) {}
  ~TestFile() override { ++state_->closes; }

  Status Append(Slice bytes) override {
    auto size = bytes.size();
    if (state_->short_write || state_->fail_write) size /= 2;
    if (state_->zero_write) size = 0;
    if (state_->store) state_->bytes.append(bytes.data(), size);
    state_->size += size;
    return state_->fail_write ? Status::IOError() : Status::OK();
  }
  Status ReadAt(std::uint64_t offset, char* dst, std::size_t size,
                std::size_t& count) const override {
    state_->reads.push_back(offset);
    state_->read_sizes.push_back(size);
    state_->last_destination = reinterpret_cast<std::uintptr_t>(dst);
    if (offset == state_->fail_read) return Status::IOError();
    const auto begin = std::min<std::uint64_t>(offset, state_->bytes.size());
    count =
        std::min(size, state_->bytes.size() - static_cast<std::size_t>(begin));
    if (offset == state_->short_read) count /= 2;
    if (offset == state_->zero_read) count = 0;
    if (count) std::memcpy(dst, state_->bytes.data() + begin, count);
    return Status::OK();
  }
  Status Size(std::uint64_t& size) const override {
    if (state_->fail_size) return Status::IOError();
    size = state_->size;
    return Status::OK();
  }
  Status Close() override { return Status::OK(); }
  Status Sync() override { return Status::IOError("unexpected sync"); }
  Status Truncate(std::uint64_t) override { return Status::IOError(); }

 private:
  std::shared_ptr<FileState> state_;
};

using Entry = std::pair<InternalKey, std::string>;

Entry Record(const std::string& user, SequenceNumber seq = 1,
             std::string value = {}, ValueType type = ValueType::kTypeValue) {
  Entry entry;
  EXPECT_TRUE(entry.first.Assign(Slice(user), seq, type).ok());
  entry.second = std::move(value);
  return entry;
}

void Fixed(std::string& out, std::uint64_t value, unsigned size) {
  for (unsigned i = 0; i < size; ++i) {
    out.push_back(static_cast<char>(value & 255));
    value >>= 8;
  }
}

void Varint(std::string& out, std::uint64_t value) {
  while (value >= 128) {
    out.push_back(static_cast<char>((value & 127) + 128));
    value /= 128;
  }
  out.push_back(static_cast<char>(value));
}

std::uint32_t Checksum(const std::string& bytes) {
  std::uint32_t crc = UINT32_MAX;
  for (const auto c : bytes) {
    crc ^= static_cast<unsigned char>(c);
    for (int j = 0; j != 8; ++j) {
      crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78U : 0U);
    }
  }
  crc ^= UINT32_MAX;
  return ((crc >> 15) | (crc << 17)) + 0xa282ead8U;
}

std::string Handle(std::uint64_t offset, std::uint64_t size) {
  std::string bytes;
  Varint(bytes, offset);
  Varint(bytes, size);
  return bytes;
}

std::string Frame(std::string payload, char tag = 0) {
  payload.push_back(tag);
  Fixed(payload, Checksum(payload), 4);
  return payload;
}

std::string Payload(const std::vector<Entry>& entries,
                    std::size_t interval = 1) {
  std::string result;
  std::string previous;
  std::vector<std::size_t> restarts;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto key = entries[i].first.Encode().ToString();
    std::size_t shared = 0;
    if (i % interval == 0) {
      restarts.push_back(result.size());
    } else {
      while (shared < key.size() && shared < previous.size() &&
             key[shared] == previous[shared]) {
        ++shared;
      }
    }
    Varint(result, shared);
    Varint(result, key.size() - shared);
    Varint(result, entries[i].second.size());
    result.append(key, shared, std::string::npos);
    result.append(entries[i].second);
    previous = key;
  }
  for (const auto offset : restarts) Fixed(result, offset, 4);
  Fixed(result, restarts.size(), 4);
  return result;
}

std::string Footer(std::string handles, std::uint32_t version = 1,
                   bool nonzero_padding = false) {
  handles.resize(32, '\0');
  if (nonzero_padding) handles[31] = 1;
  Fixed(handles, version, 4);
  Fixed(handles, Checksum(handles + "LSMKVSST"), 4);
  return handles + "LSMKVSST";
}

std::string Fixture(const std::vector<std::string>& blocks,
                    std::vector<Entry> separators, bool filter = false,
                    char data_tag = 0) {
  std::string bytes;
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    separators[i].second = Handle(bytes.size(), blocks[i].size());
    bytes += Frame(blocks[i], data_tag);
  }
  auto filter_handle = Handle(0, 0);
  if (filter) {
    filter_handle = Handle(bytes.size(), 1);
    bytes += Frame("f");
  }
  const auto index = Payload(separators);
  const auto handle = Handle(bytes.size(), index.size());
  return bytes + Frame(index) + Footer(handle + filter_handle);
}

std::shared_ptr<FileState> ReadFixture(std::string bytes) {
  auto state = std::make_shared<FileState>();
  state->size = bytes.size();
  state->bytes = std::move(bytes);
  return state;
}

Status Open(const std::shared_ptr<FileState>& file,
            std::shared_ptr<const Table>& table) {
  return Table::Open(std::make_unique<TestFile>(file), table);
}

void Add(TableBuilder& builder, const Entry& entry) {
  TableAddResult result = TableAddResult::kFull;
  ASSERT_TRUE(
      builder.Add(entry.first.Encode(), Slice(entry.second), result).ok());
  EXPECT_EQ(result, TableAddResult::kAdded);
}

TableProperties Build(const std::shared_ptr<FileState>& file,
                      const std::vector<Entry>& entries, TableOptions options) {
  TestFile writer(file);
  std::unique_ptr<TableBuilder> builder;
  EXPECT_TRUE(TableBuilder::Create(writer, options, builder).ok());
  if (!builder) return {};
  for (const auto& entry : entries) Add(*builder, entry);
  TableProperties stats;
  EXPECT_TRUE(builder->Finish(stats).ok());
  return stats;
}

void Walk(const Table& table, const std::vector<Entry>& expected) {
  auto cursor = table.NewCursor();
  ASSERT_TRUE(cursor.First().ok());
  for (const auto& entry : expected) {
    ASSERT_TRUE(cursor.Valid());
    EXPECT_EQ(cursor.key(), entry.first.Encode());
    EXPECT_EQ(cursor.value(), Slice(entry.second));
    ASSERT_TRUE(cursor.Next().ok());
  }
  EXPECT_FALSE(cursor.Valid());
  EXPECT_TRUE(cursor.status().ok());
  EXPECT_TRUE(cursor.Next().ok());
}

void Seek(TableCursor& cursor, const InternalKey& key,
          const std::vector<Entry>& entries) {
  const auto expected = std::lower_bound(
      entries.begin(), entries.end(), key.Encode(),
      [](const Entry& entry, Slice target) {
        return InternalKeyComparator{}(entry.first.Encode(), target);
      });
  ASSERT_TRUE(cursor.Seek(key).ok());
  ASSERT_EQ(cursor.Valid(), expected != entries.end());
  if (cursor.Valid()) {
    EXPECT_EQ(cursor.key(), expected->first.Encode());
    EXPECT_EQ(cursor.value(), Slice(expected->second));
  }
}

TEST(TableTest, PublishedGoldenMinimumMatchesBothWays) {
  std::istringstream hex(
      "00 08 00 01 01 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 4e d0 00 e7 "
      "00 08 02 01 01 00 00 00 00 00 00 00 13 00 00 00 00 01 00 00 00 00 60 c9 "
      "2d 99 "
      "18 15 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 "
      "00 00 "
      "00 00 00 00 00 00 01 00 00 00 26 f4 91 fe 4c 53 4d 4b 56 53 53 54");
  std::string golden;
  unsigned byte = 0;
  while (hex >> std::hex >> byte) golden.push_back(static_cast<char>(byte));
  const std::vector<Entry> entries{Record("")};
  ASSERT_EQ(golden.size(), 98U);
  auto file = std::make_shared<FileState>();
  EXPECT_EQ(Build(file, entries, {}).file_size, golden.size());
  EXPECT_EQ(file->bytes, golden);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(ReadFixture(golden), table).ok());
  Walk(*table, entries);
}

TEST(TableTest, GoldenMultipleBlocksWithShorteningAndBinaryHistory) {
  const std::vector<Entry> entries{
      Record(std::string("a\0", 2), 300, std::string("x\0", 2)),
      Record(std::string("a\0", 2), 1, {}, ValueType::kTypeDeletion),
      Record("d", kMaxSequenceNumber, "end")};
  const auto golden = Fixture(
      {Payload({entries[0]}), Payload({entries[1]}), Payload({entries[2]})},
      {entries[0], Record("b", kMaxSequenceNumber), entries[2]});
  auto file = std::make_shared<FileState>();
  const auto stats = Build(file, entries, {1, 1});
  EXPECT_EQ(stats.data_blocks, 3U);
  EXPECT_EQ(stats.min_sequence, 1U);
  EXPECT_EQ(stats.max_sequence, kMaxSequenceNumber);
  EXPECT_EQ(file->bytes, golden);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(ReadFixture(golden), table).ok());
  Walk(*table, entries);
  auto cursor = table->NewCursor();
  for (const auto& target : {Record(""), entries[0], entries[1], Record("b"),
                             Record("b", kMaxSequenceNumber), Record("c"),
                             entries[2], Record("z")}) {
    Seek(cursor, target.first, entries);
  }
  TableProperties verified;
  ASSERT_TRUE(table->Verify(verified).ok());
  EXPECT_EQ(verified.entries, stats.entries);
  EXPECT_EQ(verified.data_blocks, stats.data_blocks);
  EXPECT_EQ(verified.file_size, stats.file_size);
  EXPECT_EQ(verified.smallest, stats.smallest);
  EXPECT_EQ(verified.largest, stats.largest);
  EXPECT_EQ(verified.min_sequence, stats.min_sequence);
  EXPECT_EQ(verified.max_sequence, stats.max_sequence);
}

TEST(TableTest, VisibilityAndUnshortenedSeparator) {
  const std::vector<Entry> entries{
      Record("a", 90), Record("a", 15, {}, ValueType::kTypeDeletion),
      Record("a", 2, "old"), Record("z", 1)};
  auto file =
      ReadFixture(Fixture({Payload({entries[0], entries[1]}, 2),
                           Payload({entries[2]}), Payload({entries[3]})},
                          {entries[1], entries[2], entries[3]}));
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(file, table).ok());
  Walk(*table, entries);
  TableProperties stats;
  ASSERT_TRUE(table->Verify(stats).ok());
  TableLookup result;
  ASSERT_TRUE(table->InternalGet(Slice("a"), 100, result).ok());
  EXPECT_EQ(result.kind, TableLookupKind::kValue);
  EXPECT_TRUE(result.value.empty());
  ASSERT_TRUE(table->InternalGet(Slice("a"), 20, result).ok());
  EXPECT_EQ(result.kind, TableLookupKind::kTombstone);
  ASSERT_TRUE(table->InternalGet(Slice("a"), 10, result).ok());
  EXPECT_EQ(result.kind, TableLookupKind::kValue);
  EXPECT_EQ(result.value, "old");
  ASSERT_TRUE(table->InternalGet(Slice("a"), 0, result).ok());
  EXPECT_EQ(result.kind, TableLookupKind::kMissing);
  ASSERT_TRUE(table->InternalGet(Slice("x"), 100, result).ok());
  EXPECT_EQ(result.kind, TableLookupKind::kMissing);
  EXPECT_TRUE(table->InternalGet(Slice("a"), kMaxSequenceNumber + 1, result)
                  .IsInvalidArgument());
}

TEST(TableTest, ExactBlockTargetAndOversizedEntry) {
  const std::vector<Entry> entries{Record("a"), Record("b"),
                                   Record("c", 2, "value")};
  const auto target = Payload({entries[0], entries[1]}, 2).size();
  auto at = std::make_shared<FileState>();
  auto below = std::make_shared<FileState>();
  EXPECT_EQ(Build(at, entries, {target, 2}).data_blocks, 2U);
  EXPECT_EQ(Build(below, entries, {target - 1, 2}).data_blocks, 3U);
  auto one = std::make_shared<FileState>();
  EXPECT_EQ(Build(one, {entries[2]}, {1, 16}).data_blocks, 1U);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(one, table).ok());
  Walk(*table, {entries[2]});
}

TEST(TableTest, BoundsAndTerminalBuilderFailures) {
  auto state = std::make_shared<FileState>();
  TestFile file(state);
  std::unique_ptr<TableBuilder> builder;
  EXPECT_TRUE(TableBuilder::Create(file, {0, 16}, builder).IsInvalidArgument());
  EXPECT_TRUE(TableBuilder::Create(file, {kMaxBlockTarget + 1, 16}, builder)
                  .IsInvalidArgument());
  EXPECT_TRUE(
      TableBuilder::Create(file, {4096, 65536}, builder).IsInvalidArgument());
  ASSERT_TRUE(TableBuilder::Create(file, {}, builder).ok());
  TableProperties stats;
  stats.file_size = 17;
  EXPECT_TRUE(builder->Finish(stats).IsInvalidArgument());
  EXPECT_EQ(stats.file_size, 17U);
  ASSERT_TRUE(TableBuilder::Create(file, {}, builder).ok());
  const auto entry = Record("b", 9, "v");
  Add(*builder, entry);
  auto result = TableAddResult::kFull;
  EXPECT_TRUE(
      builder->Add(entry.first.Encode(), {}, result).IsInvalidArgument());
  EXPECT_EQ(result, TableAddResult::kFull);
  EXPECT_TRUE(builder->Finish(stats).IsInvalidArgument());
  EXPECT_EQ(state->size, 0U);
  ASSERT_TRUE(TableBuilder::Create(file, {}, builder).ok());
  Add(*builder, entry);
  const auto before = Record("a");
  EXPECT_TRUE(
      builder->Add(before.first.Encode(), {}, result).IsInvalidArgument());
  ASSERT_TRUE(TableBuilder::Create(file, {}, builder).ok());
  Add(*builder, entry);
  ASSERT_TRUE(builder->Finish(stats).ok());
  EXPECT_TRUE(builder->Finish(stats).IsInvalidArgument());
  EXPECT_TRUE(TableBuilder::Create(file, {}, builder).IsInvalidArgument());
}

TEST(TableTest, ExactFileCapAndUnconsumedRollover) {
  // Count bytes without storing 256 MiB. All four one-entry data blocks
  // have a 9-byte key, a four-byte value length, and the same framing.
  const std::string value(kMaxDataValueSize, 'v');
  std::vector<Entry> entries{Record("a"), Record("b"), Record("c"),
                             Record("d")};
  const auto encoded_block = value.size() + 6 + 9 + 8 + 5;
  auto separators = entries;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    separators[i].second = Handle(i * encoded_block, encoded_block - 5);
  }
  const auto overhead = Payload(separators).size() + 5 + 48;
  const auto fourth =
      kMaxTableSize - 3 * encoded_block - overhead - (6 + 9 + 8 + 5);

  auto state = std::make_shared<FileState>();
  state->store = false;
  TestFile writer(state);
  std::unique_ptr<TableBuilder> builder;
  ASSERT_TRUE(TableBuilder::Create(writer, {1, 1}, builder).ok());
  TableAddResult outcome{};
  for (std::size_t i = 0; i < 4; ++i) {
    ASSERT_TRUE(builder
                    ->Add(entries[i].first.Encode(),
                          Slice(value.data(), i == 3 ? fourth : value.size()),
                          outcome)
                    .ok());
    ASSERT_EQ(outcome, TableAddResult::kAdded);
  }
  const auto next = Record("e", 1, "rollover");
  ASSERT_TRUE(
      builder->Add(next.first.Encode(), Slice(next.second), outcome).ok());
  EXPECT_EQ(outcome, TableAddResult::kFull);
  TableProperties stats;
  ASSERT_TRUE(builder->Finish(stats).ok());
  EXPECT_EQ(stats.file_size, kMaxTableSize);
  EXPECT_EQ(stats.entries, 4U);
  EXPECT_EQ(stats.largest, entries.back().first.Encode().ToString());
  auto replacement = std::make_shared<FileState>();
  EXPECT_EQ(Build(replacement, {next}, {}).entries, 1U);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(replacement, table).ok());
  Walk(*table, {next});
}

TEST(TableTest, IndexCapLeavesNextEntryForFreshFile) {
  auto state = std::make_shared<FileState>();
  state->store = false;
  TestFile writer(state);
  std::unique_ptr<TableBuilder> builder;
  ASSERT_TRUE(TableBuilder::Create(writer, {1, 1}, builder).ok());
  std::string user(kMaxUserKeySize, '\0');
  for (unsigned n = 0; n < 255; ++n) {
    user[0] = static_cast<char>(n);
    Add(*builder, Record(user));
  }
  user[0] = static_cast<char>(255);
  const auto next = Record(user);
  TableAddResult outcome{};
  ASSERT_TRUE(builder->Add(next.first.Encode(), {}, outcome).ok());
  EXPECT_EQ(outcome, TableAddResult::kFull);
  TableProperties stats;
  ASSERT_TRUE(builder->Finish(stats).ok());
  EXPECT_EQ(stats.entries, 255U);
  EXPECT_EQ(stats.data_blocks, 255U);
  auto replacement = std::make_shared<FileState>();
  EXPECT_EQ(Build(replacement, {next}, {1, 1}).entries, 1U);
}

TEST(TableTest, LargestEntryRoundTrip) {
  auto state = std::make_shared<FileState>();
  TestFile file(state);
  std::unique_ptr<TableBuilder> builder;
  ASSERT_TRUE(TableBuilder::Create(file, {1, 16}, builder).ok());
  const auto largest =
      Record(std::string(kMaxUserKeySize, 'a'), kMaxSequenceNumber);
  {
    std::string value(kMaxDataValueSize, 'x');
    value.back() = '\0';
    TableAddResult result{};
    ASSERT_TRUE(
        builder->Add(largest.first.Encode(), Slice(value), result).ok());
    ASSERT_EQ(result, TableAddResult::kAdded);
  }
  TableProperties stats;
  ASSERT_TRUE(builder->Finish(stats).ok());
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(state, table).ok());
  auto cursor = table->NewCursor();
  ASSERT_TRUE(cursor.First().ok());
  ASSERT_TRUE(cursor.Valid());
  EXPECT_EQ(cursor.key(), largest.first.Encode());
  EXPECT_EQ(cursor.value().size(), kMaxDataValueSize);
  EXPECT_EQ(cursor.value()[kMaxDataValueSize - 1], 0);
  ASSERT_TRUE(cursor.Next().ok());
  EXPECT_FALSE(cursor.Valid());
}

TEST(TableTest, FaultsAndFileOwnership) {
  const auto a = Record("a", 1, "x");
  const auto b = Record("b", 1, "y");
  const auto payload = Fixture({Payload({a}), Payload({b})}, {a, b});
  auto state = ReadFixture(payload);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(state, table).ok());
  auto cursor = table->NewCursor();
  ASSERT_TRUE(cursor.First().ok());
  auto moved = std::move(cursor);
  EXPECT_FALSE(cursor.Valid());
  EXPECT_TRUE(cursor.Next().IsInvalidArgument());
  table.reset();
  EXPECT_EQ(state->closes, 0);
  EXPECT_EQ(moved.key(), a.first.Encode());
  state->fail_read = Payload({a}).size() + 5;
  EXPECT_TRUE(moved.Next().IsIOError());
  EXPECT_TRUE(moved.status().IsIOError());
  EXPECT_FALSE(moved.Valid());
  ASSERT_TRUE(Open(state, table).ok());
  moved = table->NewCursor();
  EXPECT_EQ(state->closes, 1);
  state->fail_read = UINT64_MAX;
  state->short_read = 0;
  EXPECT_TRUE(moved.First().IsCorruption());
  state->short_read = state->size - 48;
  const auto* saved = table.get();
  EXPECT_TRUE(Open(state, table).IsCorruption());
  EXPECT_EQ(table.get(), saved);
  state->fail_size = true;
  EXPECT_TRUE(Open(state, table).IsIOError());

  for (bool short_write : {false, true}) {
    auto output = std::make_shared<FileState>();
    TestFile file(output);
    std::unique_ptr<TableBuilder> builder;
    ASSERT_TRUE(TableBuilder::Create(file, {}, builder).ok());
    Add(*builder, a);
    output->fail_write = !short_write;
    output->short_write = short_write;
    TableProperties props;
    props.entries = 3;
    EXPECT_TRUE(builder->Finish(props).IsIOError());
    EXPECT_EQ(props.entries, 3U);
    EXPECT_TRUE(builder->Finish(props).IsIOError());
    EXPECT_GT(output->size, 0U);
    EXPECT_EQ(output->closes, 0);
  }
}

TEST(TableTest, OpenChecksMetadataWithoutScanningData) {
  const auto a = Record("a");
  const auto b = Record("b");
  const auto c = Record("c");
  auto state = ReadFixture(
      Fixture({Payload({a}), Payload({b}), Payload({c})}, {a, b, c}));
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(state, table).ok());
  ASSERT_EQ(state->reads.size(), 2U);
  EXPECT_NE(state->reads[0], 0U);
  EXPECT_NE(state->reads[1], 0U);
  auto cursor = table->NewCursor();
  ASSERT_TRUE(cursor.Seek(b.first).ok());
  ASSERT_EQ(state->reads.size(), 3U);
  EXPECT_EQ(state->reads.back(), Payload({a}).size() + 5);
  ASSERT_TRUE(cursor.Valid());
  EXPECT_EQ(cursor.key(), b.first.Encode());
  ASSERT_TRUE(cursor.Seek(Record("x").first).ok());
  EXPECT_FALSE(cursor.Valid());
  EXPECT_EQ(state->reads.size(), 3U);
}

TEST(TableTest, InvalidFooterIndexAndGeometry) {
  const auto key = Record("a");
  const auto raw = Payload({key});
  const auto data = Frame(raw);
  auto indexed = [&](const std::vector<Entry>& entries, unsigned version = 1,
                     bool padding = false, char tag = 0) {
    const auto index = Payload(entries);
    return data + Frame(index, tag) +
           Footer(Handle(data.size(), index.size()) + Handle(0, 0), version,
                  padding);
  };
  const auto good = Fixture({raw}, {key});
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(ReadFixture(good), table).ok());
  const auto* saved = table.get();
  for (std::size_t size = 0; size < good.size(); ++size) {
    EXPECT_TRUE(Open(ReadFixture(good.substr(0, size)), table).IsCorruption());
    EXPECT_EQ(table.get(), saved);
  }
  auto bad_footer = good;
  bad_footer.back() ^= 1;
  auto bad_crc = good;
  bad_crc[bad_crc.size() - 12] ^= 1;
  auto bad_index_crc = good;
  bad_index_crc[data.size() + 4] ^= 1;
  auto oversize = ReadFixture(good);
  oversize->size = kMaxTableSize + 1;
  EXPECT_TRUE(Open(oversize, table).IsCorruption());
  EXPECT_TRUE(Open(ReadFixture(bad_footer), table).IsCorruption());
  EXPECT_TRUE(Open(ReadFixture(bad_crc), table).IsCorruption());
  EXPECT_TRUE(Open(ReadFixture(bad_index_crc), table).IsCorruption());
  const auto valid_index = Record("a", 1, Handle(0, raw.size()));
  EXPECT_TRUE(
      Open(ReadFixture(indexed({valid_index}, 2)), table).IsNotSupported());
  EXPECT_TRUE(
      Open(ReadFixture(indexed({valid_index}, 1, true)), table).IsCorruption());
  EXPECT_TRUE(Open(ReadFixture(indexed({valid_index}, 1, false, 1)), table)
                  .IsNotSupported());
  EXPECT_TRUE(
      Open(ReadFixture(Fixture({raw}, {key}, true)), table).IsNotSupported());
  for (const auto& value :
       {Handle(0, 0), Handle(1, raw.size()), Handle(0, raw.size() + 1),
        Handle(0, raw.size() - 1), Handle(UINT64_MAX, raw.size()),
        Handle(0, UINT64_MAX), Handle(data.size(), raw.size()),
        std::string("\x80\0", 2), Handle(0, raw.size()) + 'x'}) {
    EXPECT_TRUE(Open(ReadFixture(indexed({Record("a", 1, value)})), table)
                    .IsCorruption());
  }
  EXPECT_TRUE(Open(ReadFixture(indexed({valid_index, valid_index})), table)
                  .IsCorruption());
  EXPECT_TRUE(
      Open(ReadFixture(data + Footer(Handle(UINT64_MAX, 20) + Handle(0, 0))),
           table)
          .IsCorruption());
  EXPECT_TRUE(Open(ReadFixture(data + Footer(Handle(0, 16U * 1024 * 1024 + 1) +
                                             Handle(0, 0))),
                   table)
                  .IsCorruption());
  EXPECT_EQ(table.get(), saved);
}

TEST(TableTest, LazyFailuresAndFullVerificationOfCrossBlockOrdering) {
  const auto a = Record("a");
  const auto b = Record("b");
  const auto d = Record("d");
  const auto z = Record("z");
  const auto first = Payload({a});
  const auto second = Payload({b});
  const auto good = Fixture({first, second}, {a, b});
  auto broken_crc = good;
  broken_crc[first.size() + 5 + second.size() + 1] ^= 1;
  auto broken_structure = second;
  broken_structure[0] = 1;
  for (const auto& bytes :
       {broken_crc, Fixture({first, broken_structure}, {a, b}),
        Fixture({first, second}, {a, d}),
        Fixture({Payload({d}), second}, {a, b}),
        Fixture({first, second}, {b, z})}) {
    std::shared_ptr<const Table> table;
    ASSERT_TRUE(Open(ReadFixture(bytes), table).ok());
    TableProperties properties;
    properties.file_size = 7;
    EXPECT_TRUE(table->Verify(properties).IsCorruption());
    EXPECT_EQ(properties.file_size, 7U);
  }
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(ReadFixture(broken_crc), table).ok());
  auto cursor = table->NewCursor();
  ASSERT_TRUE(cursor.First().ok());
  ASSERT_TRUE(cursor.Valid());
  EXPECT_TRUE(cursor.Next().IsCorruption());
  EXPECT_FALSE(cursor.Valid());
  EXPECT_TRUE(cursor.Seek(a.first).IsCorruption());
  TableLookup output{TableLookupKind::kValue, "unchanged"};
  EXPECT_TRUE(table->InternalGet(Slice("b"), 1, output).IsCorruption());
  EXPECT_EQ(output.value, "unchanged");

  ASSERT_TRUE(
      Open(ReadFixture(Fixture({first, second}, {a, b}, false, 1)), table)
          .ok());
  TableProperties unsupported;
  EXPECT_TRUE(table->Verify(unsupported).IsNotSupported());
}

TEST(TableTest, EnvOpenReopenAndCursorPin) {
  auto env = NewMemEnv();
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env->NewWritableFile("/example.sst", WriteMode::kCreateExclusive, file)
          .ok());
  std::unique_ptr<TableBuilder> builder;
  ASSERT_TRUE(TableBuilder::Create(*file, {}, builder).ok());
  const auto entry = Record("registered", 12, "contents");
  Add(*builder, entry);
  TableProperties stats;
  ASSERT_TRUE(builder->Finish(stats).ok());
  ASSERT_TRUE(file->Close().ok());
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Table::Open(*env, "/example.sst", table).ok());
  auto cursor = table->NewCursor();
  ASSERT_TRUE(Table::Open(*env, "/example.sst", table).ok());
  EXPECT_TRUE(Table::Open(*env, "/missing.sst", table).IsNotFound());
  table.reset();
  ASSERT_TRUE(cursor.First().ok());
  ASSERT_TRUE(cursor.Valid());
  EXPECT_EQ(cursor.key(), entry.first.Encode());
  EXPECT_EQ(cursor.value(), Slice(entry.second));
}

TEST(TableTest, OversizedReadBufferIsReplacedOnSmallBlockTransition) {
  const auto first = Record("a", 1, std::string(5U << 20, '\0'));
  const auto second = Record("b", 1, "small");
  auto file = std::make_shared<FileState>();
  ASSERT_EQ(Build(file, {first, second}, {4096, 16}).data_blocks, 2U);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(file, table).ok());
  auto cursor = table->NewCursor();
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(cursor.Seek(first.first).ok());
    ASSERT_TRUE(cursor.Valid());
    EXPECT_EQ(cursor.value().size(), 5U << 20);
    const auto oversized_destination = file->last_destination;
    ASSERT_TRUE(cursor.Next().ok());
    ASSERT_TRUE(cursor.Valid());
    EXPECT_EQ(cursor.value(), Slice("small"));
    EXPECT_NE(file->last_destination, oversized_destination);
    ASSERT_TRUE(cursor.Next().ok());
    EXPECT_FALSE(cursor.Valid());
  }
}

TEST(TableTest, InvalidSeekClearsPositionAndCanBeRetried) {
  const auto entry = Record("a", 1, "value");
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(
      Open(ReadFixture(Fixture({Payload({entry})}, {entry})), table).ok());
  auto cursor = table->NewCursor();
  ASSERT_TRUE(cursor.First().ok());
  EXPECT_TRUE(cursor.Seek(InternalKey{}).IsInvalidArgument());
  EXPECT_FALSE(cursor.Valid());
  EXPECT_TRUE(cursor.status().ok());
  ASSERT_TRUE(cursor.Seek(entry.first).ok());
  ASSERT_TRUE(cursor.Valid());
  EXPECT_EQ(cursor.value(), Slice("value"));
}

TEST(TableTest, ChecksummedIndexInconsistencyAndVerifiedCoverage) {
  const auto hidden = Record("b", 10, {}, ValueType::kTypeDeletion);
  const auto last = Record("d", 2, "visible");
  const auto too_low = Record("a");
  const auto first = Payload({hidden});
  const auto second = Payload({last});
  const auto fixture = Fixture({first, second}, {too_low, last});
  auto file = ReadFixture(fixture);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(file, table).ok());
  TableLookup found;
  ASSERT_TRUE(table->InternalGet(Slice("b"), 10, found).ok());
  // The checksum-valid index skips the first block. The selected
  // block satisfies its local bounds. Full Verify checks the skipped block.
  EXPECT_EQ(found.kind, TableLookupKind::kMissing);
  EXPECT_EQ(file->reads.back(), first.size() + 5);
  TableProperties props;
  props.entries = 77;
  EXPECT_TRUE(table->Verify(props).IsCorruption());
  EXPECT_TRUE(table->Verify(props).IsCorruption());
  EXPECT_EQ(props.entries, 77U);
  EXPECT_EQ(file->bytes, fixture);

  const auto data = Frame(first) + Frame(second);
  for (const auto offset :
       {std::size_t{0}, first.size() + 4, first.size() + 6, data.size()}) {
    const auto index = Payload({Record("b", 10, Handle(0, first.size())),
                                Record("d", 2, Handle(offset, second.size()))});
    const auto malformed =
        data + Frame(index) +
        Footer(Handle(data.size(), index.size()) + Handle(0, 0));
    EXPECT_TRUE(Open(ReadFixture(malformed), table).IsCorruption());
  }
}

TEST(TableTest, ZeroProgressAndReadErrorsAtEachValidationStage) {
  const auto a = Record("a", 1, "x");
  const auto b = Record("b", 1, "y");
  const auto first = Payload({a});
  const auto second = Payload({b});
  const auto fixture = Fixture({first, second}, {a, b});
  const auto index = first.size() + second.size() + 10;
  for (const auto offset : {index, fixture.size() - kTableFooterSize}) {
    auto file = ReadFixture(fixture);
    std::shared_ptr<const Table> table;
    file->zero_read = offset;
    EXPECT_TRUE(Open(file, table).IsCorruption());
    EXPECT_EQ(file->closes, 1);
    file->zero_read = UINT64_MAX;
    file->fail_read = offset;
    EXPECT_TRUE(Open(file, table).IsIOError());
    EXPECT_EQ(file->closes, 2);
  }
  auto file = ReadFixture(fixture);
  std::shared_ptr<const Table> table;
  ASSERT_TRUE(Open(file, table).ok());
  for (const auto offset : {std::size_t{0}, first.size() + 5}) {
    TableProperties props;
    props.entries = 47;
    file->zero_read = offset;
    EXPECT_TRUE(table->Verify(props).IsCorruption());
    EXPECT_EQ(props.entries, 47U);
    file->zero_read = UINT64_MAX;
    file->fail_read = offset;
    EXPECT_TRUE(table->Verify(props).IsIOError());
    EXPECT_EQ(props.entries, 47U);
    file->fail_read = UINT64_MAX;
  }
  TableProperties verified;
  ASSERT_TRUE(table->Verify(verified).ok());
  auto state = std::make_shared<FileState>();
  TestFile writer(state);
  std::unique_ptr<TableBuilder> builder;
  ASSERT_TRUE(TableBuilder::Create(writer, {1, 1}, builder).ok());
  Add(*builder, a);
  state->zero_write = true;
  Add(*builder, b);
  TableProperties props;
  EXPECT_TRUE(builder->Finish(props).IsIOError());
  EXPECT_EQ(props.entries, 0U);
  EXPECT_EQ(state->size, 0U);
  EXPECT_TRUE(builder->Finish(props).IsIOError());
}

TEST(TableTest, IndexedReadAccountingAcrossTableSizes) {
  for (const std::size_t count : {4U, 64U}) {
    const auto name = [](std::size_t i, unsigned gap = 0) {
      auto key = std::string(128, 'x');
      key.push_back(static_cast<char>(i * 3 + gap));
      return key;
    };
    std::vector<Entry> entries;
    std::vector<Entry> separators;
    std::vector<std::string> blocks;
    for (std::size_t i = 0; i < count; ++i) {
      entries.push_back(Record(name(i), 256, "value"));
      blocks.push_back(Payload({entries.back()}));
      separators.push_back(i + 1 == count
                               ? entries.back()
                               : Record(name(i, 1), kMaxSequenceNumber));
    }
    auto file = ReadFixture(Fixture(blocks, separators));
    std::shared_ptr<const Table> table;
    ASSERT_TRUE(Open(file, table).ok());
    const auto block_bytes = blocks.front().size() + 5;
    EXPECT_EQ(file->reads.size(), 2U);
    EXPECT_EQ(file->read_sizes.front(), kTableFooterSize);
    EXPECT_EQ(file->read_sizes.back(),
              file->size - count * block_bytes - kTableFooterSize);
    auto cursor = table->NewCursor();
    const auto seek_reads = [&](const InternalKey& key, std::size_t reads) {
      const auto before = file->reads.size();
      Seek(cursor, key, entries);
      EXPECT_EQ(file->reads.size() - before, reads);
      for (std::size_t i = before; i < file->reads.size(); ++i) {
        EXPECT_EQ(file->read_sizes[i], block_bytes);
      }
    };
    seek_reads(entries[count / 2].first, 1);
    seek_reads(entries[count / 2].first, 1);
    seek_reads(Record("").first, 1);
    seek_reads(Record("z").first, 0);
    seek_reads(separators[count / 2].first, 2);
    seek_reads(Record(name(count / 2, 2), 256).first, 1);

    // For the earlier version of a single user, routing must select the block
    // after the exact separator of the newer version.
    const auto newer = Record(name(0), 100, {}, ValueType::kTypeDeletion);
    const auto older = Record(name(0), 1, "old");
    auto history = ReadFixture(
        Fixture({Payload({newer}), Payload({older})}, {newer, older}));
    std::shared_ptr<const Table> versioned;
    ASSERT_TRUE(Open(history, versioned).ok());
    TableLookup value;
    const auto user = name(0);
    ASSERT_TRUE(versioned->InternalGet(Slice(user), 99, value).ok());
    EXPECT_EQ(value.kind, TableLookupKind::kValue);
    EXPECT_EQ(value.value, "old");
    EXPECT_EQ(history->reads.size(), 3U);
    EXPECT_EQ(history->reads.back(), Payload({newer}).size() + 5);

    auto before = file->reads.size();
    Walk(*table, entries);
    EXPECT_EQ(file->reads.size() - before, count);
    before = file->reads.size();
    TableProperties props;
    ASSERT_TRUE(table->Verify(props).ok());
    ASSERT_TRUE(table->Verify(props).ok());
    EXPECT_EQ(file->reads.size() - before, 2 * count);
    EXPECT_EQ(props.entries, count);
  }
}

TEST(TableTest, SeededReferenceAndFileMutations) {
  for (const auto seed : {2203U, 48271U, 0xBAD5U}) {
    std::mt19937 rng(seed);
    for (std::size_t dataset = 0; dataset < 12; ++dataset) {
      SCOPED_TRACE(::testing::Message() << seed << "/" << dataset);
      std::vector<std::string> users{"", std::string("a\0", 2),
                                     std::string(170, '\0'), "a", "z"};
      users.push_back(std::string(170, '\0') + char(rng() & 255));
      std::vector<Entry> entries;
      for (SequenceNumber seq = 1; seq <= 96; ++seq) {
        auto type =
            rng() % 4 == 0 ? ValueType::kTypeDeletion : ValueType::kTypeValue;
        std::string value(type == ValueType::kTypeDeletion ? 0 : rng() % 300,
                          '\0');
        for (char& byte : value) byte = static_cast<char>(rng() & 255);
        entries.push_back(
            Record(users[rng() % users.size()], seq, std::move(value), type));
      }
      std::sort(
          entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return InternalKeyComparator{}(a.first.Encode(), b.first.Encode());
          });
      auto state = std::make_shared<FileState>();
      const std::size_t targets[]{1, 100, 1600, 4096};
      EXPECT_GT(
          Build(state, entries,
                {targets[dataset % 4], static_cast<std::uint32_t>(dataset + 1)})
              .data_blocks,
          1U);
      std::shared_ptr<const Table> table;
      ASSERT_TRUE(Open(state, table).ok());
      Walk(*table, entries);
      auto cursor = table->NewCursor();
      for (std::size_t query = 0; query < 128; ++query) {
        if (query % 3 == 0) {
          Seek(cursor, entries[rng() % entries.size()].first, entries);
        } else {
          InternalKey target;
          ASSERT_TRUE(target
                          .AssignForLookup(Slice(users[rng() % users.size()]),
                                           rng() % 110)
                          .ok());
          Seek(cursor, target, entries);
        }
      }
      for (std::size_t mutation = 0; mutation < 12; ++mutation) {
        auto bytes = state->bytes;
        bytes[rng() % bytes.size()] ^= static_cast<char>(1U << (rng() % 8));
        std::shared_ptr<const Table> corrupt;
        auto status = Open(ReadFixture(std::move(bytes)), corrupt);
        TableProperties props;
        if (status.ok()) status = corrupt->Verify(props);
        EXPECT_TRUE(status.IsCorruption());
      }
    }
  }
}

}  // namespace
}  // namespace lsmkv::table
