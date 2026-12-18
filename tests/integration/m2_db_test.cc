#include "db/m2_db.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

#include "db/db_impl.h"
#include "db/write_batch_internal.h"
#include "fuzz/temp_directory.h"
#include "gtest/gtest.h"
#include "lsmkv/db.h"
#include "table/table.h"
#include "table/table_builder.h"
#include "util/coding.h"
#include "util/crc32c.h"
#include "wal/log_reader.h"
#include "wal/log_writer.h"

namespace lsmkv::m2 {
namespace {

using metadata::FileId;
using metadata::FileKind;
using metadata::Publisher;
using metadata::Root;
using metadata::RootKind;
using metadata::TableFile;
using metadata::Version;

constexpr char kDir[] = "/db";
const std::string kBinary("\xff\0", 2);

struct Mutation {
  std::string key, value;
  bool deleted = false;
  SequenceNumber seq = 0;
};

Options Settings(Env& env, bool paranoid = false) {
  Options options;
  options.env = &env;
  options.paranoid_checks = paranoid;
  return options;
}

std::string Named(const std::string& dir, FileKind kind, FileId id) {
  std::string result;
  EXPECT_TRUE(FileName(kind, id, result).ok());
  return dir + "/" + result;
}

void PutFile(Env& env, const std::string& path, const std::string& bytes) {
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env.NewWritableFile(path, WriteMode::kCreateOrTruncate, file).ok());
  ASSERT_TRUE(file->Append(Slice(bytes)).ok());
  ASSERT_TRUE(file->Sync().ok());
  ASSERT_TRUE(file->Close().ok());
}

std::string ReadFile(Env& env, const std::string& path) {
  std::unique_ptr<RandomAccessFile> file;
  if (!env.NewRandomAccessFile(path, file).ok()) return {};
  std::uint64_t size = 0;
  EXPECT_TRUE(file->Size(size).ok());
  std::string result(static_cast<std::size_t>(size), 0);
  std::size_t read = 0;
  EXPECT_TRUE(file->ReadAt(0, result.data(), result.size(), read).ok());
  EXPECT_EQ(read, result.size());
  return result;
}

bool Exists(Env& env, const std::string& path) {
  std::unique_ptr<RandomAccessFile> file;
  return env.NewRandomAccessFile(path, file).ok();
}

std::map<std::string, std::string> Contents(Env& env,
                                            const std::string& dir = kDir) {
  std::vector<std::string> names;
  EXPECT_TRUE(env.GetChildren(dir, names).ok());
  std::map<std::string, std::string> result;
  for (const auto& name : names) result[name] = ReadFile(env, dir + "/" + name);
  return result;
}

void RootFile(Env& env, Root root, RootKind kind = RootKind::kCurrent) {
  std::string bytes;
  ASSERT_TRUE(EncodeRoot(kind, root, bytes).ok());
  PutFile(env, kind == RootKind::kCurrent ? "/db/CURRENT" : "/db/CURRENT.guard",
          bytes);
}

void WriteBatchRecords(wal::LogWriter& writer,
                       const std::vector<Mutation>& batch) {
  ASSERT_FALSE(batch.empty());
  WriteBatch writes;
  for (const auto& mutation : batch) {
    if (mutation.deleted)
      writes.Delete(Slice(mutation.key));
    else
      writes.Put(Slice(mutation.key), Slice(mutation.value));
  }
  std::string encoded;
  ASSERT_TRUE(
      WriteBatchAccess::Encode(writes, batch.front().seq, encoded).ok());
  ASSERT_TRUE(writer.Append(Slice(encoded)).ok());
}

void WriteWal(Env& env, const std::string& path,
              const std::vector<std::vector<Mutation>>& batches,
              bool append = false) {
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(env.NewWritableFile(path,
                                  append ? WriteMode::kAppendExisting
                                         : WriteMode::kCreateExclusive,
                                  file)
                  .ok());
  std::unique_ptr<wal::LogWriter> writer;
  const auto status =
      append ? wal::LogWriter::OpenExisting(std::move(file), writer)
             : wal::LogWriter::Create(std::move(file), writer);
  ASSERT_TRUE(status.ok()) << status.ToString();
  for (const auto& batch : batches) WriteBatchRecords(*writer, batch);
  ASSERT_TRUE(writer->Sync().ok());
  ASSERT_TRUE(writer->Close().ok());
}

void WriteTable(Env& env, const std::string& dir, FileId id,
                const std::vector<Mutation>& records, SequenceNumber first,
                SequenceNumber last, TableFile& desc) {
  auto ordered = records;
  std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
    const auto cmp = Slice(a.key).compare(Slice(b.key));
    return cmp == 0 ? a.seq > b.seq : cmp < 0;
  });
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(env.NewWritableFile(Named(dir, FileKind::kTable, id),
                                  WriteMode::kCreateExclusive, file)
                  .ok());
  std::unique_ptr<table::TableBuilder> builder;
  ASSERT_TRUE(table::TableBuilder::Create(*file, {1, 1}, builder).ok());
  for (const auto& record : ordered) {
    InternalKey key;
    ASSERT_TRUE(key.Assign(Slice(record.key), record.seq,
                           record.deleted ? ValueType::kTypeDeletion
                                          : ValueType::kTypeValue)
                    .ok());
    table::TableAddResult added{};
    ASSERT_TRUE(builder->Add(key.Encode(), Slice(record.value), added).ok());
    ASSERT_EQ(added, table::TableAddResult::kAdded);
  }
  table::TableProperties stats;
  ASSERT_TRUE(builder->Finish(stats).ok());
  ASSERT_TRUE(file->Sync().ok());
  ASSERT_TRUE(file->Close().ok());
  desc = {id,
          stats.file_size,
          first,
          last,
          stats.entries,
          stats.min_sequence,
          stats.max_sequence,
          stats.smallest,
          stats.largest};
}

void Bootstrap(Env& env, const std::string& dir,
               std::unique_ptr<Publisher>& pub) {
  ASSERT_TRUE(env.CreateDir(dir).ok());
  PutFile(env, dir + "/LOCK", "");
  WriteWal(env, dir + "/000001.log", {});
  ASSERT_TRUE(Publisher::Open(env, dir, pub).ok());
  ASSERT_TRUE(pub->PublishSnapshot(2, Version{0, 1, 0, 0, 3, {}}, 0, 0).ok());
}

struct Compound {
  std::unique_ptr<Env> mem = NewMemEnv();
  std::vector<Mutation> records;
  Root root;
  std::string wal, manifest;
  std::uint64_t fence = 0, last_end = 0;

  void Build() {
    std::unique_ptr<Publisher> pub;
    Bootstrap(*mem, kDir, pub);
    const std::vector<Mutation> oldest{{"k", "k-old", false, 1},
                                       {"", "empty-key", false, 2},
                                       {"only", "disk", false, 3},
                                       {"gap-c", "right", false, 4}};
    const std::vector<Mutation> second{{"k", "k-mid", false, 5},
                                       {"k", "", true, 6},
                                       {"a", "", false, 7},
                                       {kBinary, "disk-bin", false, 8}};
    const std::vector<Mutation> sealed{{"k", "sealed", false, 9},
                                       {"only", "", true, 10},
                                       {"sealed-only", "value", false, 11}};
    const std::vector<Mutation> active{
        {"k", "", true, 12}, {kBinary, std::string("\0v", 2), false, 13}};
    const std::vector<Mutation> tail{{"k", "tail", false, 14},
                                     {"async", "yes", false, 15}};
    ASSERT_TRUE(pub->PublishRotate({1, 3, 4, 4}).ok());
    TableFile a, b, c, d;
    WriteTable(*mem, kDir, 4, {oldest[1], oldest[3]}, 1, 4, a);
    WriteTable(*mem, kDir, 5, {oldest[0], oldest[2]}, 1, 4, b);
    ASSERT_TRUE(pub->PublishFlush({1, 3, 4, 6, {a, b}}).ok());
    ASSERT_TRUE(pub->PublishRotate({3, 6, 8, 7}).ok());
    WriteTable(*mem, kDir, 7, {second[2], second[1]}, 5, 8, c);
    WriteTable(*mem, kDir, 8, {second[0], second[3]}, 5, 8, d);
    ASSERT_TRUE(pub->PublishFlush({3, 6, 8, 9, {c, d}}).ok());
    // Only the final sealed and active files are referenced.
    WriteWal(*mem, "/db/000006.log", {sealed});
    wal = "/db/000009.log";
    WriteWal(*mem, wal, {{active[0]}, {active[1]}});
    fence = ReadFile(*mem, wal).size();
    WriteWal(*mem, wal, {tail}, true);
    last_end = ReadFile(*mem, wal).size();
    ASSERT_TRUE(pub->PublishRotate({6, 9, 11, 10}).ok());
    ASSERT_TRUE(pub->PublishFence(13, fence).ok());
    ASSERT_TRUE(mem->DeleteFile("/db/000001.log").ok());
    root = pub->authority().root;
    manifest = Named(kDir, FileKind::kManifest, root.manifest);
    for (const auto* group : {&oldest, &second, &sealed, &active, &tail})
      records.insert(records.end(), group->begin(), group->end());
  }
};

void ExpectValue(const RecoveredDB& db, Slice key, SequenceNumber seq,
                 const std::vector<Mutation>& records) {
  const Mutation* expected = nullptr;
  for (const auto& mutation : records) {
    if (Slice(mutation.key) == key && mutation.seq <= seq &&
        (!expected || mutation.seq > expected->seq))
      expected = &mutation;
  }
  std::string value = "untouched";
  const auto status = db.GetAt(key, seq, value);
  if (!expected || expected->deleted) {
    EXPECT_TRUE(status.IsNotFound()) << status.ToString();
    EXPECT_EQ(value, "untouched");
  } else {
    EXPECT_TRUE(status.ok()) << status.ToString();
    EXPECT_EQ(value, expected->value);
  }
}

TEST(M2AdoptionTest, PublicM1CompatibilityHistoryAndLockContention) {
  test::TempDirectory directory;
  auto options = Settings(*Env::Default());
  const auto path = directory.path();
  std::unique_ptr<DB> legacy;
  ASSERT_TRUE(DBTestAccess::OpenM1(options, path, &legacy).ok());
  ASSERT_TRUE(legacy->Put({true}, Slice("k"), Slice("old")).ok());
  WriteBatch batch;
  batch.Put(Slice(kBinary), Slice("", 0));
  const std::string large(1U << 20, 'v');
  batch.Put(Slice("large"), Slice(large));
  batch.Delete(Slice("k"));
  ASSERT_TRUE(legacy->Write({true}, &batch).ok());
  const auto original = ReadFile(*options.env, path + "/000001.log");
  std::unique_ptr<RecoveredDB> adopted;
  EXPECT_TRUE(RecoveredDB::Open(options, path, adopted).IsIOError());
  EXPECT_FALSE(adopted);
  legacy.reset();
  options.error_if_exists = true;
  EXPECT_TRUE(RecoveredDB::Open(options, path, adopted).IsInvalidArgument());
  EXPECT_EQ(Contents(*options.env, path).size(), 2U);
  options.error_if_exists = false;
  options.create_if_missing = false;
  for (unsigned repeat = 0; repeat < 3; ++repeat) {
    ASSERT_TRUE(RecoveredDB::Open(options, path, adopted).ok());
    EXPECT_EQ(adopted->committed(), 4U);
    EXPECT_EQ(adopted->authority().root.publication, repeat + 1);
    EXPECT_EQ(ReadFile(*options.env, path + "/000001.log"), original);
    ExpectValue(*adopted, Slice("k"), 1, {{"k", "old", false, 1}});
    ExpectValue(*adopted, Slice("k"), 4, {{"k", "", true, 4}});
    ExpectValue(*adopted, Slice(kBinary), 4, {{kBinary, "", false, 2}});
    ExpectValue(*adopted, Slice("large"), 4, {{"large", large, false, 3}});
    EXPECT_TRUE(DBTestAccess::OpenM1(options, path, &legacy).IsNotSupported());
    adopted.reset();
  }
}

TEST(M2AdoptionTest, M2FirstLockBlocksM1DuringUnrootedInspection) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  std::unique_ptr<DB> legacy;
  ASSERT_TRUE(DBTestAccess::OpenM1(options, kDir, &legacy).ok());
  legacy.reset();
  std::unique_ptr<FileLock> same_inode;
  ASSERT_TRUE(env->LockFile("/db/LOCK", same_inode).ok());
  EXPECT_TRUE(DBTestAccess::OpenM1(options, kDir, &legacy).IsIOError());
  EXPECT_FALSE(legacy);
  same_inode.reset();
  std::unique_ptr<RecoveredDB> adopted;
  ASSERT_TRUE(RecoveredDB::Open(options, kDir, adopted).ok());
  EXPECT_EQ(adopted->committed(), 0U);
  EXPECT_EQ(adopted->authority().root.wal_end, 0U);
}

TEST(M2AdoptionTest, FreshFlagsAndFailClosedDirectoryShapes) {
  for (const auto& name : {"LOCK", "000001.log", "arbitrary", "CURRENT",
                           "CURRENT.guard", "CURRENT.guard.tmp"}) {
    auto env = NewMemEnv();
    ASSERT_TRUE(env->CreateDir(kDir).ok());
    PutFile(*env, std::string(kDir) + "/" + name, "");
    const auto initial = Contents(*env);
    auto options = Settings(*env);
    std::unique_ptr<RecoveredDB> db;
    for (bool create : {false, true}) {
      options.create_if_missing = create;
      EXPECT_TRUE(RecoveredDB::Open(options, kDir, db).IsCorruption()) << name;
      EXPECT_FALSE(db);
      EXPECT_EQ(Contents(*env), initial);
    }
  }
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.create_if_missing = false;
  std::unique_ptr<RecoveredDB> db;
  EXPECT_TRUE(RecoveredDB::Open(options, kDir, db).IsNotFound());
  ASSERT_TRUE(env->CreateDir(kDir).ok());
  EXPECT_TRUE(RecoveredDB::Open(options, kDir, db).IsNotFound());
  EXPECT_TRUE(Contents(*env).empty());
  options.create_if_missing = true;
  options.error_if_exists = true;
  ASSERT_TRUE(RecoveredDB::Open(options, kDir, db).ok());
  EXPECT_EQ(db->committed(), 0U);
  db.reset();
  const auto contents = Contents(*env);
  EXPECT_TRUE(RecoveredDB::Open(options, kDir, db).IsInvalidArgument());
  EXPECT_EQ(Contents(*env), contents);
}

TEST(M2AdoptionTest, LegacyTailsAreStrictAndPreserveAllBytes) {
  auto env = NewMemEnv();
  ASSERT_TRUE(env->CreateDir(kDir).ok());
  PutFile(*env, "/db/LOCK", "");
  WriteWal(*env, "/good", {{{"a", "1", false, 1}}, {{"a", "2", false, 2}}});
  WriteWal(*env, "/gap", {{{"a", "1", false, 1}}, {{"b", "gap", false, 3}}});
  const auto good = ReadFile(*env, "/good");
  auto crc = good;
  crc.back() ^= 1;
  for (const auto& bytes : {good.substr(0, good.size() - 1), crc,
                            ReadFile(*env, "/gap"), good + "\xff"}) {
    PutFile(*env, "/db/000001.log", bytes);
    const auto before = Contents(*env);
    std::unique_ptr<RecoveredDB> db;
    const auto status = RecoveredDB::Open(Settings(*env), kDir, db);
    EXPECT_TRUE(status.IsCorruption());
    EXPECT_NE(status.message().find("000001.log at byte"),
              std::string_view::npos);
    EXPECT_NE(status.message().find("operator-repair"), std::string_view::npos);
    EXPECT_FALSE(db);
    EXPECT_EQ(Contents(*env), before);
  }
}

TEST(M2ReadTest, LayeredLookupsMatchHistoricalReferenceAndConcurrentReaders) {
  Compound f;
  f.Build();
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::Open(Settings(*f.mem, true), kDir, db).ok());
  ASSERT_EQ(db->committed(), 15U);
  EXPECT_EQ(db->authority().root.wal_end, f.last_end);
  EXPECT_EQ(db->authority().version->flushed, 8U);
  EXPECT_EQ(db->authority().version->through, 11U);
  EXPECT_GT(db->replay_memory(), 0U);
  std::vector<std::string> keys{
      "",      "k",     "only",  "a",           "gap-b",
      "gap-c", "async", kBinary, "sealed-only", "absent"};
  for (SequenceNumber seq = 0; seq <= db->committed(); ++seq)
    for (const auto& key : keys) ExpectValue(*db, Slice(key), seq, f.records);
  std::vector<std::thread> readers;
  for (unsigned i = 0; i < 4; ++i)
    readers.emplace_back([&, i] {
      for (unsigned j = 0; j < 100; ++j)
        ExpectValue(*db, Slice(keys[(i + j) % keys.size()]), (i + j) % 16,
                    f.records);
    });
  for (auto& reader : readers) reader.join();
  db.reset();
  ASSERT_TRUE(RecoveredDB::Open(Settings(*f.mem, true), kDir, db).ok());
  for (const auto& key : keys)
    ExpectValue(*db, Slice(key), db->committed(), f.records);
}

TEST(M2ReadTest, LazyDamageAndMissingFileErrorsPreserveGetOutput) {
  Compound f;
  f.Build();
  const auto path = "/db/000005.sst";
  const auto good = ReadFile(*f.mem, path);
  auto corrupt = good;
  corrupt[4] ^= 1;
  PutFile(*f.mem, path, corrupt);
  const auto initial = Contents(*f.mem);
  std::unique_ptr<RecoveredDB> db;
  EXPECT_TRUE(
      RecoveredDB::Open(Settings(*f.mem, true), kDir, db).IsCorruption());
  EXPECT_EQ(Contents(*f.mem), initial);
  PutFile(*f.mem, "/db/000091.log", "orphan");
  const auto pending = Contents(*f.mem);
  EXPECT_TRUE(RecoveredDB::Open(Settings(*f.mem), kDir, db).IsCorruption());
  EXPECT_EQ(Contents(*f.mem), pending);
  ASSERT_TRUE(f.mem->DeleteFile("/db/000091.log").ok());
  ASSERT_TRUE(RecoveredDB::Open(Settings(*f.mem), kDir, db).ok());
  std::string value = "saved";
  EXPECT_TRUE(db->GetAt(Slice("k"), 1, value).IsCorruption());
  EXPECT_EQ(value, "saved");
  ASSERT_TRUE(f.mem->DeleteFile(path).ok());
  EXPECT_TRUE(db->GetAt(Slice("k"), 1, value).IsCorruption());
  EXPECT_EQ(value, "saved");
}

TEST(M2ReadTest, ChecksummedMisroutingRespectsFullVerificationBoundary) {
  auto env = NewMemEnv();
  std::unique_ptr<Publisher> pub;
  Bootstrap(*env, kDir, pub);
  ASSERT_TRUE(pub->PublishRotate({1, 3, 2, 4}).ok());
  WriteWal(*env, "/db/000003.log", {});
  TableFile file;
  WriteTable(*env, kDir, 4,
             {{"a", "hidden", false, 1}, {"d", "visible", false, 2}}, 1, 2,
             file);
  ASSERT_TRUE(pub->PublishFlush({1, 3, 2, 5, {file}}).ok());
  ASSERT_TRUE(env->DeleteFile("/db/000001.log").ok());
  auto bytes = ReadFile(*env, "/db/000004.sst");
  table::TableFooter footer;
  ASSERT_TRUE(DecodeTableFooter(
                  Slice(bytes.data() + bytes.size() - table::kTableFooterSize,
                        table::kTableFooterSize),
                  footer)
                  .ok());
  const auto start = static_cast<std::size_t>(footer.index.offset);
  const auto payload = static_cast<std::size_t>(footer.index.size);
  ASSERT_EQ(bytes[start + 3], 'b');  // The shorter separator between a and d.
  bytes[start + 3] = '`';  // Still ordered, but below block one's last key.
  const auto crc =
      crc32c::Mask(crc32c::Value(Slice(bytes.data() + start, payload + 1)));
  std::string trailer;
  coding::PutFixed32(trailer, crc);
  bytes.replace(start + payload + 1, trailer.size(), trailer);
  PutFile(*env, "/db/000004.sst", bytes);
  std::shared_ptr<const table::Table> standalone;
  ASSERT_TRUE(table::Table::Open(*env, "/db/000004.sst", standalone).ok());
  table::TableProperties verified;
  EXPECT_TRUE(standalone->Verify(verified).IsCorruption());
  standalone.reset();

  std::unique_ptr<RecoveredDB> db;
  const auto initial = Contents(*env);
  EXPECT_TRUE(RecoveredDB::Open(Settings(*env, true), kDir, db).IsCorruption());
  EXPECT_EQ(Contents(*env), initial);
  ASSERT_TRUE(RecoveredDB::Open(Settings(*env), kDir, db).ok());
  ExpectValue(*db, Slice("d"), 2, {{"d", "visible", false, 2}});
  std::string value = "retained";
  EXPECT_TRUE(db->Get({}, Slice("a"), value).IsNotFound());
  EXPECT_EQ(value, "retained");
  db.reset();
  PutFile(*env, "/db/000095.log", "orphan evidence");
  const auto before_cleanup = Contents(*env);
  EXPECT_TRUE(RecoveredDB::Open(Settings(*env), kDir, db).IsCorruption());
  EXPECT_EQ(Contents(*env), before_cleanup);
}

TEST(M2ReadTest, NativeRelativePathKeepsOriginalReadViewAfterChdir) {
  auto& env = *Env::Default();
  test::TempDirectory left;
  test::TempDirectory right;
  for (const auto* parent : {&left, &right}) {
    const auto dir = parent->path() + "/db";
    std::unique_ptr<Publisher> pub;
    Bootstrap(env, dir, pub);
    ASSERT_TRUE(pub->PublishRotate({1, 3, 1, 4}).ok());
    WriteWal(env, dir + "/000003.log", {});
    TableFile file;
    WriteTable(env, dir, 4,
               {{"key", parent == &left ? "alpha" : "omega", false, 1}}, 1, 1,
               file);
    ASSERT_TRUE(pub->PublishFlush({1, 3, 1, 5, {file}}).ok());
    ASSERT_TRUE(env.DeleteFile(dir + "/000001.log").ok());
  }
  struct RestoreDirectory {
    std::filesystem::path saved = std::filesystem::current_path();
    ~RestoreDirectory() {
      std::error_code error;
      std::filesystem::current_path(saved, error);
      EXPECT_FALSE(error);
    }
  } restore;
  std::filesystem::current_path(left.path());
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::Open(Settings(env), "db/.", db).ok());
  std::string value;
  ASSERT_TRUE(db->Get({}, Slice("key"), value).ok());
  ASSERT_EQ(value, "alpha");
  std::filesystem::current_path(right.path());
  ASSERT_TRUE(db->Get({}, Slice("key"), value).ok());
  EXPECT_EQ(value, "alpha");
}

TEST(M2RecoveryTest, RequiredDependenciesAndFencesFailWithoutMutation) {
  for (unsigned fault = 0; fault < 12; ++fault) {
    SCOPED_TRACE(fault);
    Compound f;
    f.Build();
    auto active = ReadFile(*f.mem, f.wal);
    switch (fault) {
      case 0:
        ASSERT_TRUE(f.mem->DeleteFile(f.wal).ok());
        break;
      case 1:
        ASSERT_TRUE(f.mem->DeleteFile("/db/000006.log").ok());
        break;
      case 2:
        ASSERT_TRUE(f.mem->DeleteFile("/db/000007.sst").ok());
        break;
      case 3:
        PutFile(*f.mem, f.wal, active.substr(0, f.fence - 1));
        break;
      case 4: {
        // The first committed record's exact physical boundary.
        std::unique_ptr<RandomAccessFile> file;
        ASSERT_TRUE(f.mem->NewRandomAccessFile(f.wal, file).ok());
        wal::LogReader reader(*file);
        wal::LogRecord record;
        ASSERT_TRUE(reader.Next(record).ok());
        ASSERT_LT(record.end_offset, f.fence);
        PutFile(*f.mem, f.wal, active.substr(0, record.end_offset));
        break;
      }
      case 5:
        active[0] ^= 1;
        PutFile(*f.mem, f.wal, active);
        break;
      case 6: {
        auto root = f.root;
        ++root.durable;  // independently checksummed wrong D.
        RootFile(*f.mem, root);
        RootFile(*f.mem, root, RootKind::kGuard);
        break;
      }
      case 7:
        PutFile(*f.mem, f.manifest,
                ReadFile(*f.mem, f.manifest).substr(0, f.root.extent - 1));
        break;
      case 8:
        PutFile(*f.mem, "/db/CURRENT", "invalid");
        break;
      case 9: {
        auto wrong = f.root;
        wrong.wal_end -= 1;
        RootFile(*f.mem, wrong, RootKind::kGuard);
        break;
      }
      case 10: {
        auto sst = ReadFile(*f.mem, "/db/000007.sst");
        sst.pop_back();
        PutFile(*f.mem, "/db/000007.sst", sst);
        break;
      }
      case 11: {
        ASSERT_TRUE(f.mem->DeleteFile("/db/000006.log").ok());
        WriteWal(*f.mem, "/db/000006.log", {{{"k", "overlap", false, 8}}});
        break;
      }
    }
    const auto initial = Contents(*f.mem);
    auto sentinel_env = NewMemEnv();
    std::unique_ptr<RecoveredDB> db;
    ASSERT_TRUE(
        RecoveredDB::Open(Settings(*sentinel_env), "/sentinel", db).ok());
    auto* const old = db.get();
    EXPECT_TRUE(RecoveredDB::Open(Settings(*f.mem), kDir, db).IsCorruption());
    EXPECT_EQ(db.get(), old);
    EXPECT_EQ(Contents(*f.mem), initial);
  }
}

TEST(M2RecoveryTest, OnlyValidNativeSuffixPrefixIsRetained) {
  for (unsigned mode = 0; mode < 5; ++mode) {
    SCOPED_TRACE(mode);
    Compound f;
    f.Build();
    const auto good = ReadFile(*f.mem, f.wal);
    if (mode == 0) {
      PutFile(*f.mem, f.wal, good + "\xa1");
    } else if (mode == 1 || mode == 2) {
      const auto invalid = mode == 1 ? 18U : 15U;
      WriteWal(*f.mem, f.wal, {{{"ignored", "bad", false, invalid}}}, true);
    } else {
      WriteWal(*f.mem, f.wal, {{{"ignored", "bad", false, 16}}}, true);
      auto bytes = ReadFile(*f.mem, f.wal);
      if (mode == 3)
        bytes.back() ^= 1;
      else
        bytes.resize(bytes.size() - 1);
      PutFile(*f.mem, f.wal, bytes);
    }
    const auto before = Contents(*f.mem);
    std::unique_ptr<RecoveredDB> db;
    EXPECT_TRUE(
        RecoveredDB::Open(Settings(*f.mem, true), kDir, db).IsCorruption());
    EXPECT_EQ(Contents(*f.mem), before);
    ASSERT_TRUE(RecoveredDB::Open(Settings(*f.mem), kDir, db).ok());
    EXPECT_EQ(db->committed(), 15U);
    EXPECT_EQ(db->authority().root.wal_end, good.size());
    EXPECT_EQ(db->wal_plan().batch_end, good.size());
    EXPECT_TRUE(db->wal_plan().discarded.IsCorruption());
    EXPECT_EQ(ReadFile(*f.mem, f.wal), good);
    ExpectValue(*db, Slice("ignored"), 15, {});
    db.reset();
    ASSERT_TRUE(RecoveredDB::Open(Settings(*f.mem, true), kDir, db).ok());
    EXPECT_TRUE(db->wal_plan().discarded.ok());
  }
}

TEST(M2RecoveryTest, FragmentedActiveFenceAndSequenceExhaustion) {
  auto env = NewMemEnv();
  const auto high = kMaxSequenceNumber;
  // The required prefix ends inside a physical block, after a fragmented batch.
  const std::string large(97000, 'q');
  WriteWal(*env, "/test", {{{"frag", large, false, high - 1}}});
  const auto fence = ReadFile(*env, "/test").size();
  WriteWal(*env, "/test", {{{"exhausted", "last", false, high}}}, true);
  std::unique_ptr<RandomAccessFile> handle;
  ASSERT_TRUE(env->NewRandomAccessFile("/test", handle).ok());
  MemTable table;
  WalPlan plan;
  ASSERT_TRUE(InspectWal(*handle, "test",
                         {WalRole::kActive, high - 2, high - 1, fence}, table,
                         plan)
                  .ok());
  EXPECT_EQ(plan.sequence, high);
  SequenceRange reserved{};
  EXPECT_TRUE(
      ReserveSequenceRange(plan.sequence, 1, reserved).IsResourceExhausted());
  LookupResult result;
  ASSERT_TRUE(table.Get(Slice("frag"), high, result).ok());
  EXPECT_EQ(result.value, Slice(large));
  ASSERT_TRUE(table.Get(Slice("exhausted"), high, result).ok());
  EXPECT_EQ(result.value, Slice("last"));
  const std::array<std::uint64_t, 4> bad_ends{
      {1U, 32768U, fence - 1, fence + 1}};
  for (auto endpoint : bad_ends) {
    MemTable only_private;
    EXPECT_TRUE(InspectWal(*handle, "test",
                           {WalRole::kActive, high - 2, high - 1, endpoint},
                           only_private, plan)
                    .IsCorruption())
        << endpoint;
    EXPECT_EQ(plan.sequence, high);
  }
}

TEST(M2RecoveryTest, FenceAtPhysicalPaddingAndHeaderOnlyFirst) {
  for (const std::size_t remaining : {3U, 7U}) {
    auto env = NewMemEnv();
    const std::string value(wal::kBlockSize - remaining - 24, 'q');
    WriteWal(*env, "/range", {{{"", value, false, 1}}});
    const auto prefix = ReadFile(*env, "/range");
    const auto fence = prefix.size();
    ASSERT_EQ(fence, wal::kBlockSize - remaining);
    WriteWal(*env, "/range", {{{"suffix", "visible", false, 2}}}, true);
    const auto whole = ReadFile(*env, "/range");
    if (remaining == 7) {
      EXPECT_EQ(static_cast<unsigned char>(whole[fence + 6]), 2U);
    } else {
      EXPECT_EQ(whole.substr(fence, remaining), std::string(remaining, '\0'));
      PutFile(*env, "/pad", prefix + std::string(remaining, '\0'));
      std::unique_ptr<RandomAccessFile> padded;
      ASSERT_TRUE(env->NewRandomAccessFile("/pad", padded).ok());
      MemTable initial;
      WalPlan clean;
      ASSERT_TRUE(InspectWal(*padded, "pad",
                             {WalRole::kBootstrapActive, 0, 1, fence}, initial,
                             clean)
                      .ok());
      EXPECT_EQ(clean.batch_end, fence);
      EXPECT_EQ(clean.physical, wal::kBlockSize);
      EXPECT_TRUE(clean.discarded.ok());
    }
    std::unique_ptr<RandomAccessFile> file;
    ASSERT_TRUE(env->NewRandomAccessFile("/range", file).ok());
    MemTable table;
    WalPlan plan;
    ASSERT_TRUE(
        InspectWal(*file, "range", {WalRole::kActive, 0, 1, fence}, table, plan)
            .ok());
    EXPECT_EQ(plan.sequence, 2U);
    EXPECT_EQ(plan.batch_end, whole.size());
    EXPECT_TRUE(plan.discarded.ok());
    LookupResult result;
    ASSERT_TRUE(table.Get(Slice("suffix"), 2, result).ok());
    EXPECT_EQ(result.value, Slice("visible"));
  }
}

TEST(M2RecoveryTest, UnpublishedManifestTailAndOrphansAreExcluded) {
  Compound f;
  f.Build();
  // A complete checksummed Rotate after the committed prefix violates the
  // current sealed role. Even so, the committed prefix is the sole authority.
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      f.mem->NewWritableFile(f.manifest, WriteMode::kAppendExisting, file)
          .ok());
  std::unique_ptr<wal::LogWriter> writer;
  ASSERT_TRUE(wal::LogWriter::OpenExisting(std::move(file), writer).ok());
  std::string edit;
  ASSERT_TRUE(EncodeRecord(metadata::Rotate{9, 20, 15, 21}, edit).ok());
  ASSERT_TRUE(writer->Append(Slice(edit)).ok());
  ASSERT_TRUE(writer->Close().ok());
  PutFile(*f.mem, f.manifest, ReadFile(*f.mem, f.manifest) + "\x01");
  WriteWal(*f.mem, "/db/000097.log", {{{"foreign", "ignore", false, 1}}});
  PutFile(*f.mem, "/db/000111.sst.tmp", "unpublished");
  PutFile(*f.mem, "/db/000999.log.tmp", "unrecognized");
  PutFile(*f.mem, "/db/MANIFEST-000120.tmp", "stale manifest");
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::Open(Settings(*f.mem), kDir, db).ok());
  EXPECT_EQ(db->authority().root.manifest, 121U);
  EXPECT_EQ(db->authority().version->next, 122U);
  EXPECT_EQ(db->committed(), 15U);
  ExpectValue(*db, Slice("foreign"), 15, {});
  EXPECT_FALSE(Exists(*f.mem, "/db/000097.log"));
  EXPECT_FALSE(Exists(*f.mem, "/db/000111.sst.tmp"));
  EXPECT_FALSE(Exists(*f.mem, f.manifest));
  EXPECT_FALSE(Exists(*f.mem, "/db/MANIFEST-000120.tmp"));
  EXPECT_EQ(ReadFile(*f.mem, "/db/000999.log.tmp"), "unrecognized");
}

TEST(M2RecoveryTest, PendingBootstrapRequiresExactCleanFencedWAL) {
  for (bool extra : {false, true}) {
    auto env = NewMemEnv();
    std::unique_ptr<Publisher> pub;
    Bootstrap(*env, kDir, pub);
    pub.reset();
    ASSERT_TRUE(env->DeleteFile("/db/000001.log").ok());
    WriteWal(*env, "/db/000001.log", {{{"a", "adopted", false, 1}}});
    const auto end = ReadFile(*env, "/db/000001.log").size();
    RootFile(*env, Root{1, 2, 84, 1, 1, end});
    ASSERT_TRUE(env->DeleteFile("/db/CURRENT.guard").ok());
    PutFile(*env, "/db/CURRENT.guard.tmp", "interrupted stage");
    if (extra)
      WriteWal(*env, "/db/000001.log", {{{"tail", "unexpected", false, 2}}},
               true);
    const auto before = Contents(*env);
    std::unique_ptr<RecoveredDB> db;
    const auto status = RecoveredDB::Open(Settings(*env), kDir, db);
    if (extra) {
      EXPECT_TRUE(status.IsCorruption());
      EXPECT_EQ(Contents(*env), before);
    } else {
      ASSERT_TRUE(status.ok()) << status.ToString();
      EXPECT_EQ(db->authority().root.publication, 2U);
      ExpectValue(*db, Slice("a"), 1, {{"a", "adopted", false, 1}});
    }
  }
}

TEST(M2RecoveryTest, ExhaustionPreservesRepairAndCleanupEvidence) {
  for (bool publication : {false, true}) {
    Compound f;
    f.Build();
    if (publication) {
      auto root = f.root;
      root.publication = UINT64_MAX;
      RootFile(*f.mem, root);
      RootFile(*f.mem, root, RootKind::kGuard);
    } else {
      PutFile(*f.mem, "/db/18446744073709551614.sst.tmp", "orphan");
    }
    PutFile(*f.mem, "/db/CURRENT.tmp", "staging");
    PutFile(*f.mem, f.wal, ReadFile(*f.mem, f.wal) + "\xa1");
    const auto before = Contents(*f.mem);
    std::unique_ptr<RecoveredDB> db;
    EXPECT_TRUE(
        RecoveredDB::Open(Settings(*f.mem), kDir, db).IsResourceExhausted());
    EXPECT_EQ(Contents(*f.mem), before);
  }
}

TEST(M2AdoptionTest, NativeDirectoryAndRequiredFileSymlinksAreRejected) {
  test::TempDirectory temp;
  const auto dir = temp.path() + "/real";
  const auto alias = temp.path() + "/alias";
  std::filesystem::create_directory(dir);
  std::filesystem::create_directory_symlink(dir, alias);
  const auto options = Settings(*Env::Default());
  std::unique_ptr<RecoveredDB> db;
  EXPECT_TRUE(RecoveredDB::Open(options, alias + "/.", db).IsInvalidArgument());
  EXPECT_TRUE(std::filesystem::is_empty(dir));
  PutFile(*options.env, dir + "/LOCK", "");
  PutFile(*options.env, temp.path() + "/outside", "target");
  std::filesystem::create_symlink(temp.path() + "/outside",
                                  dir + "/000001.log");
  EXPECT_TRUE(RecoveredDB::Open(options, dir, db).IsCorruption());
  EXPECT_EQ(ReadFile(*options.env, temp.path() + "/outside"), "target");
  EXPECT_FALSE(Exists(*options.env, dir + "/CURRENT"));
}

TEST(M2ReadTest, SeededPrivateReadDifferentialWithRepeatedRecovery) {
  for (auto seed : {1103U, 84589U}) {
    SCOPED_TRACE(seed);
    Compound f;
    f.Build();
    const std::vector<std::string> keys{
        "k",     "",      kBinary, "only", "sealed-only",
        "async", "gap-c", "gap-b", "a",    "missing"};
    std::mt19937 random(seed);
    for (unsigned reopen = 0; reopen < 5; ++reopen) {
      std::unique_ptr<RecoveredDB> db;
      ASSERT_TRUE(
          RecoveredDB::Open(Settings(*f.mem, reopen % 2 == 0), kDir, db).ok());
      ASSERT_EQ(db->committed(), 15U);
      for (unsigned query = 0; query < 2000; ++query) {
        const auto key = random() % keys.size();
        const auto seq = random() % 16;
        ExpectValue(*db, Slice(keys[key]), seq, f.records);
      }
    }
  }
}

TEST(M2ReadTest, GeneratedStorageHistoriesMatchIndependentReference) {
  for (auto seed : {23981U, 78157U}) {
    SCOPED_TRACE(seed);
    std::mt19937 generator(seed);
    const std::vector<std::string> keys{"",
                                        kBinary,
                                        "a",
                                        "a-a",
                                        "a-c",
                                        "b",
                                        "c",
                                        "d",
                                        "e",
                                        "f",
                                        "g",
                                        "h",
                                        "i",
                                        "j",
                                        "shared-prefix-1",
                                        "shared-prefix-2",
                                        "z",
                                        "zz"};
    auto env = NewMemEnv();
    std::unique_ptr<Publisher> pub;
    Bootstrap(*env, kDir, pub);
    std::vector<Mutation> history;
    SequenceNumber sequence = 0;
    const auto generate = [&](unsigned count) {
      std::vector<Mutation> group;
      for (unsigned i = 0; i < count; ++i) {
        const auto& key = keys[generator() % keys.size()];
        const auto kind = generator() % 5;
        std::string value;
        if (kind > 1) value = "version-" + std::to_string(sequence + 1);
        group.push_back({key, std::move(value), kind == 0, ++sequence});
      }
      history.insert(history.end(), group.begin(), group.end());
      return group;
    };
    FileId active = 1;
    FileId next = 3;
    for (unsigned generation = 0; generation < 3; ++generation) {
      const auto first = sequence + 1;
      auto group = generate(24);
      const auto sealed = active;
      active = next++;
      ASSERT_TRUE(pub->PublishRotate({sealed, active, sequence, next}).ok());
      std::sort(group.begin(), group.end(), [](const auto& a, const auto& b) {
        const auto order = Slice(a.key).compare(Slice(b.key));
        return order == 0 ? a.seq > b.seq : order < 0;
      });
      std::vector<TableFile> tables;
      for (auto begin = group.begin(); begin != group.end(); begin += 6) {
        TableFile file;
        WriteTable(*env, kDir, next++, {begin, begin + 6}, first, sequence,
                   file);
        tables.push_back(std::move(file));
      }
      ASSERT_TRUE(
          pub->PublishFlush({sealed, active, sequence, next, tables}).ok());
    }
    const auto sealed = active;
    WriteWal(*env, Named(kDir, FileKind::kWal, sealed),
             {generate(6), generate(6)});
    active = next++;
    ASSERT_TRUE(pub->PublishRotate({sealed, active, sequence, next}).ok());
    const auto wal = Named(kDir, FileKind::kWal, active);
    WriteWal(*env, wal, {generate(6)});
    ASSERT_TRUE(pub->PublishFence(sequence, ReadFile(*env, wal).size()).ok());
    WriteWal(*env, wal, {generate(6)}, true);
    ASSERT_TRUE(env->DeleteFile("/db/000001.log").ok());
    ASSERT_EQ(history.size(), 96U);
    ASSERT_EQ(pub->authority().version->tables.size(), 12U);
    const auto tombstones =
        std::count_if(history.begin(), history.end(),
                      [](const auto& r) { return r.deleted; });
    EXPECT_GT(tombstones, 0);
    RecordProperty("tombstones_seed_" + std::to_string(seed),
                   std::to_string(tombstones));
    std::mt19937 query(seed ^ 0xa26fU);
    for (unsigned reopen = 0; reopen < 4; ++reopen) {
      std::unique_ptr<RecoveredDB> db;
      const auto status =
          RecoveredDB::Open(Settings(*env, reopen % 2 != 0), kDir, db);
      ASSERT_TRUE(status.ok()) << status.ToString();
      ASSERT_EQ(db->committed(), 96U);
      for (unsigned q = 0; q < 1000; ++q) {
        const auto& key = keys[query() % keys.size()];
        const auto captured = query() % 97;
        ExpectValue(*db, Slice(key), captured, history);
      }
    }
  }
}

class RecoveryFaultEnv final : public Env {
 public:
  explicit RecoveryFaultEnv(Env& base) : base_(base) {}
  std::vector<std::string> actions;
  std::string fail_action;
  bool after = false;
  bool check_m1_lock = false;
  bool throw_on_failure = false;
  enum class ShortWrite { kNone, kZero, kPrefix };
  ShortWrite short_write = ShortWrite::kNone;
  bool source_corruption = false;
  bool source_short_read = false;
  unsigned fail_on_match = 1;
  unsigned matches = 0;
  int live_handles = 0;
  unsigned active_inspections = 0;

  template <class Fn>
  Status Call(const std::string& action, Fn fn) {
    actions.push_back(action);
    const bool fail = action == fail_action && ++matches == fail_on_match;
    if (fail && !after) {
      if (throw_on_failure) throw std::runtime_error("injected before");
      return Status::IOError("injected before");
    }
    auto status = fn();
    if (fail && status.ok()) {
      if (throw_on_failure) throw std::runtime_error("injected after");
      return Status::IOError("injected after");
    }
    return status;
  }

  template <class Interface>
  class Handle : public Interface {
   public:
    Handle(RecoveryFaultEnv& owner, std::string name,
           std::unique_ptr<Interface> file)
        : owner_(owner), name_(std::move(name)), file_(std::move(file)) {
      ++owner_.live_handles;
    }
    ~Handle() override { --owner_.live_handles; }
    Status Size(std::uint64_t& size) const override {
      return file_->Size(size);
    }
    Status ReadAt(std::uint64_t off, char* dst, std::size_t count,
                  std::size_t& read) const override {
      did_read_ = true;
      if constexpr (std::is_same_v<Interface, WritableFile>)
        ++owner_.active_inspections;
      if (owner_.source_corruption && name_ == "/db/000009.log" && off != 0)
        return Status::Corruption("injected backing read failure");
      return owner_.Call("read " + name_, [&] {
        auto status = file_->ReadAt(off, dst, count, read);
        if (status.ok() && owner_.source_short_read &&
            name_ == "/db/000009.log" && off != 0 && read != 0)
          --read;
        return status;
      });
    }
    Status Close() override {
      return owner_.Call("close " + name_, [&] { return file_->Close(); });
    }

   protected:
    RecoveryFaultEnv& owner_;
    std::string name_;
    std::unique_ptr<Interface> file_;
    mutable bool did_read_ = false;
  };

  class Writer final : public Handle<WritableFile> {
   public:
    using Handle::Handle;
    Status Append(Slice bytes) override {
      return owner_.Call("write " + name_, [&] {
        if (owner_.short_write == ShortWrite::kZero) return Status::OK();
        if (owner_.short_write == ShortWrite::kPrefix)
          return file_->Append(Slice(bytes.data(), bytes.size() / 2));
        return file_->Append(bytes);
      });
    }
    Status Sync() override {
      return owner_.Call("sync " + name_, [&] { return file_->Sync(); });
    }
    Status Truncate(std::uint64_t end) override {
      EXPECT_TRUE(did_read_) << "truncate must use the exact inspected handle";
      return owner_.Call("truncate " + name_,
                         [&] { return file_->Truncate(end); });
    }
  };

  Status NewWritableFile(const std::string& path, WriteMode mode,
                         std::unique_ptr<WritableFile>& output) override {
    if (check_m1_lock && path == "/db/000001.log" &&
        mode == WriteMode::kAppendExisting) {
      check_m1_lock = false;
      std::unique_ptr<DB> contender;
      EXPECT_TRUE(
          DBTestAccess::OpenM1(Settings(base_), kDir, &contender).IsIOError());
      EXPECT_FALSE(contender);
    }
    std::unique_ptr<WritableFile> inner;
    const auto status = Call("open-write " + path, [&] {
      return base_.NewWritableFile(path, mode, inner);
    });
    if (status.ok())
      output = std::make_unique<Writer>(*this, path, std::move(inner));
    return status;
  }
  Status NewRandomAccessFile(
      const std::string& path,
      std::unique_ptr<RandomAccessFile>& output) override {
    std::unique_ptr<RandomAccessFile> inner;
    const auto status = Call("open-read " + path, [&] {
      return base_.NewRandomAccessFile(path, inner);
    });
    if (status.ok())
      output = std::make_unique<Handle<RandomAccessFile>>(*this, path,
                                                          std::move(inner));
    return status;
  }
  Status CreateDir(const std::string& path) override {
    return Call("mkdir " + path, [&] { return base_.CreateDir(path); });
  }
  Status SyncDir(const std::string& path) override {
    return Call("syncdir " + path, [&] { return base_.SyncDir(path); });
  }
  Status Rename(const std::string& from, const std::string& to) override {
    return Call("rename " + from, [&] { return base_.Rename(from, to); });
  }
  Status DeleteFile(const std::string& path) override {
    return Call("delete " + path, [&] { return base_.DeleteFile(path); });
  }
  Status GetChildren(const std::string& path,
                     std::vector<std::string>& names) override {
    return base_.GetChildren(path, names);
  }
  Status LockFile(const std::string& path, std::unique_ptr<FileLock>& out,
                  bool* created) override {
    return Call("lock " + path,
                [&] { return base_.LockFile(path, out, created); });
  }

 private:
  Env& base_;
};

TEST(M2AdoptionTest, ActualM2FirstOpenerBlocksM1OnLegacyLock) {
  auto mem = NewMemEnv();
  std::unique_ptr<DB> public_db;
  ASSERT_TRUE(DBTestAccess::OpenM1(Settings(*mem), kDir, &public_db).ok());
  public_db.reset();
  RecoveryFaultEnv env(*mem);
  env.check_m1_lock = true;
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::Open(Settings(env), kDir, db).ok());
  EXPECT_FALSE(env.check_m1_lock);
}

TEST(M2FaultTest, AdoptionFailuresRetainLegacyBytesAndReopen) {
  const std::array<const char*, 13> steps{
      {"read /db/000001.log", "sync /db/000001.log", "close /db/000001.log",
       "syncdir /db/..", "open-write /db/MANIFEST-000002.tmp",
       "write /db/MANIFEST-000002.tmp", "sync /db/MANIFEST-000002.tmp",
       "rename /db/MANIFEST-000002.tmp", "write /db/CURRENT.tmp",
       "rename /db/CURRENT.tmp", "sync /db/CURRENT.guard.tmp",
       "rename /db/CURRENT.guard.tmp", "close /db/CURRENT.guard.tmp"}};
  for (const auto* step : steps) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message() << step << '/' << after);
      auto mem = NewMemEnv();
      std::unique_ptr<DB> legacy;
      ASSERT_TRUE(DBTestAccess::OpenM1(Settings(*mem), kDir, &legacy).ok());
      ASSERT_TRUE(legacy->Put({true}, Slice("old"), Slice("legacy")).ok());
      legacy.reset();
      const auto bytes = ReadFile(*mem, "/db/000001.log");
      RecoveryFaultEnv env(*mem);
      env.fail_action = step;
      env.after = after;
      std::unique_ptr<RecoveredDB> db;
      EXPECT_TRUE(RecoveredDB::Open(Settings(env), kDir, db).IsIOError());
      EXPECT_FALSE(db);
      EXPECT_EQ(env.live_handles, 0);
      EXPECT_EQ(ReadFile(*mem, "/db/000001.log"), bytes);
      env.fail_action.clear();
      const auto reopened = RecoveredDB::Open(Settings(env), kDir, db);
      ASSERT_TRUE(reopened.ok()) << reopened.ToString();
      EXPECT_EQ(db->committed(), 1U);
      ExpectValue(*db, Slice("old"), 1, {{"old", "legacy", false, 1}});
    }
  }
}

TEST(M2FaultTest, FreshCreationFailuresFollowLockOnlyRule) {
  for (const auto* step :
       {"mkdir /db", "lock /db/LOCK", "open-write /db/000001.log",
        "sync /db/000001.log", "rename /db/CURRENT.tmp"}) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message() << step << '/' << after);
      auto mem = NewMemEnv();
      RecoveryFaultEnv env(*mem);
      env.fail_action = step;
      env.after = after;
      std::unique_ptr<RecoveredDB> db;
      EXPECT_TRUE(RecoveredDB::Open(Settings(env), kDir, db).IsIOError());
      EXPECT_FALSE(db);
      EXPECT_EQ(env.live_handles, 0);
      env.fail_action.clear();
      const bool lock_only =
          Exists(*mem, "/db/LOCK") && !Exists(*mem, "/db/000001.log");
      const auto status = RecoveredDB::Open(Settings(env), kDir, db);
      if (lock_only) {
        EXPECT_TRUE(status.IsCorruption());
        EXPECT_FALSE(Exists(*mem, "/db/000001.log"));
      } else {
        ASSERT_TRUE(status.ok()) << status.ToString();
        EXPECT_EQ(db->committed(), 0U);
      }
    }
  }
}

TEST(M2FaultTest, NativeRepairOrderingAndResourceRelease) {
  for (const auto* step :
       {"read /db/000007.sst", "read /db/000006.log", "truncate /db/000009.log",
        "sync /db/000009.log", "rename /db/CURRENT.tmp",
        "rename /db/CURRENT.guard.tmp", "delete /db/000120.log"}) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message() << step << '/' << after);
      Compound f;
      f.Build();
      const auto good = ReadFile(*f.mem, f.wal);
      PutFile(*f.mem, f.wal, good + "\xff");
      PutFile(*f.mem, "/db/000120.log", "orphan");
      const auto before = Contents(*f.mem);
      RecoveryFaultEnv env(*f.mem);
      env.fail_action = step;
      env.after = after;
      std::unique_ptr<RecoveredDB> db;
      const auto status = RecoveredDB::Open(Settings(env), kDir, db);
      if (env.fail_action.find("delete") == 0) {
        ASSERT_TRUE(status.ok()) << status.ToString();
        EXPECT_TRUE(db->cleanup_status().IsIOError());
        EXPECT_EQ(db->authority().root.manifest, 121U);
      } else {
        EXPECT_TRUE(status.IsIOError()) << status.ToString();
        EXPECT_FALSE(db);
        EXPECT_TRUE(Exists(*f.mem, "/db/000120.log"));
      }
      if (env.fail_action.find("read") == 0) {
        EXPECT_EQ(Contents(*f.mem), before);
      }
      EXPECT_EQ(env.live_handles, 0);
      const auto result = ReadFile(*f.mem, f.wal);
      EXPECT_TRUE(result == good || result == good + "\xff");
      db.reset();
      env.fail_action.clear();
      ASSERT_TRUE(RecoveredDB::Open(Settings(env), kDir, db).ok());
      EXPECT_EQ(ReadFile(*f.mem, f.wal), good);
      EXPECT_EQ(db->committed(), 15U);
      EXPECT_FALSE(Exists(*f.mem, "/db/000120.log"));
    }
  }
}

TEST(M2FaultTest, SuffixBackingReadErrorIsNeverRepairAuthority) {
  for (bool short_read : {false, true}) {
    Compound f;
    f.Build();
    const auto initial = Contents(*f.mem);
    RecoveryFaultEnv env(*f.mem);
    env.source_corruption = !short_read;
    env.source_short_read = short_read;
    std::unique_ptr<RecoveredDB> db;
    const auto status = RecoveredDB::Open(Settings(env), kDir, db);
    EXPECT_TRUE(short_read ? status.IsIOError() : status.IsCorruption());
    EXPECT_FALSE(db);
    EXPECT_EQ(Contents(*f.mem), initial);
    EXPECT_EQ(env.live_handles, 0);
    EXPECT_GT(env.active_inspections, 0U);
  }
}

TEST(M2FaultTest, CleanupWaitsForSuccessfulFinalGuardBarrier) {
  for (bool fail : {false, true}) {
    for (bool after : {false, true}) {
      if (!fail && after) continue;
      SCOPED_TRACE(::testing::Message() << fail << '/' << after);
      Compound f;
      f.Build();
      PutFile(*f.mem, "/db/000120.log", "orphan");
      PutFile(*f.mem, "/db/unknown", "retain");
      const auto selected_active = ReadFile(*f.mem, f.wal);
      const auto selected_sealed = ReadFile(*f.mem, "/db/000006.log");
      RecoveryFaultEnv env(*f.mem);
      if (fail) env.fail_action = "syncdir /db";
      env.fail_on_match = 4;  // Namespace, manifest, CURRENT, guard.
      std::unique_ptr<RecoveredDB> db;
      const auto status = RecoveredDB::Open(Settings(env), kDir, db);
      const auto guard = std::find(env.actions.begin(), env.actions.end(),
                                   "rename /db/CURRENT.guard.tmp");
      ASSERT_NE(guard, env.actions.end());
      const auto final_barrier = std::next(guard);
      ASSERT_NE(final_barrier, env.actions.end());
      EXPECT_EQ(*final_barrier, "syncdir /db");
      const auto first_unlink = std::find_if(
          env.actions.begin(), env.actions.end(),
          [](const auto& action) { return action.rfind("delete ", 0) == 0; });
      if (fail) {
        EXPECT_TRUE(status.IsIOError());
        EXPECT_FALSE(db);
        EXPECT_EQ(first_unlink, env.actions.end());
        EXPECT_TRUE(Exists(*f.mem, "/db/000120.log"));
        EXPECT_TRUE(Exists(*f.mem, f.manifest));
        env.fail_action.clear();
        ASSERT_TRUE(RecoveredDB::Open(Settings(env), kDir, db).ok());
      } else {
        ASSERT_TRUE(status.ok()) << status.ToString();
        EXPECT_NE(first_unlink, env.actions.end());
        EXPECT_GT(first_unlink, final_barrier);
        EXPECT_EQ(env.actions.back(), "syncdir /db");
      }
      ASSERT_TRUE(db);
      EXPECT_EQ(db->committed(), 15U);
      EXPECT_FALSE(Exists(*f.mem, "/db/000120.log"));
      EXPECT_EQ(ReadFile(*f.mem, f.wal), selected_active);
      EXPECT_EQ(ReadFile(*f.mem, "/db/000006.log"), selected_sealed);
      EXPECT_EQ(ReadFile(*f.mem, "/db/unknown"), "retain");
      EXPECT_EQ(env.live_handles, 0);
    }
  }
}

using Stage = LifecycleHooks::Stage;

class StageGate {
 public:
  explicit StageGate(Stage pause, std::size_t count = 0)
      : pause_(pause), count_(count) {}

  LifecycleHooks Hooks() { return {Observe, nullptr, this}; }

  bool Wait(Stage stage, unsigned count = 1) {
    std::unique_lock<std::mutex> lock(mu_);
    return changed_.wait_for(lock, std::chrono::seconds(10),
                             [&] { return seen_[Index(stage)] >= count; });
  }

  void Release() {
    const std::lock_guard<std::mutex> lock(mu_);
    released_ = true;
    changed_.notify_all();
  }

 private:
  static std::size_t Index(Stage stage) {
    return static_cast<std::size_t>(stage);
  }
  static void Observe(void* context, Stage stage, std::size_t count) noexcept {
    auto& self = *static_cast<StageGate*>(context);
    std::unique_lock<std::mutex> lock(self.mu_);
    const auto visits = ++self.seen_[Index(stage)];
    self.changed_.notify_all();
    if (stage == self.pause_ && visits == 1 && count == self.count_)
      self.changed_.wait(lock, [&] { return self.released_; });
  }

  Stage pause_;
  std::size_t count_;
  std::mutex mu_;
  std::condition_variable changed_;
  bool released_ = false;
  std::array<unsigned, static_cast<std::size_t>(Stage::kStopping) + 1> seen_{};
};

TEST(M2LifecycleTest, HistoricalM1AndExplicitPrivateAdoption) {
  auto env = NewMemEnv();
  std::unique_ptr<DB> public_db;
  const auto options = Settings(*env);
  ASSERT_TRUE(DBTestAccess::OpenM1(options, kDir, &public_db).ok());
  EXPECT_EQ(Contents(*env), (std::map<std::string, std::string>{
                                {"000001.log", ""}, {"LOCK", ""}}));
  ASSERT_TRUE(public_db->Put({true}, Slice(kBinary), Slice("m1")).ok());
  public_db.reset();
  const auto original = Contents(*env);
  ASSERT_TRUE(DBTestAccess::OpenM1(options, kDir, &public_db).ok());
  EXPECT_EQ(Contents(*env), original);
  ASSERT_TRUE(public_db->Put({}, Slice(""), Slice("")).ok());
  public_db.reset();
  const auto legacy = Contents(*env);
  ASSERT_EQ(legacy.size(), 2U);

  std::unique_ptr<RecoveredDB> live;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, live).ok());
  EXPECT_EQ(live->committed(), 2U);
  EXPECT_EQ(ReadFile(*env, "/db/000001.log"), legacy.at("000001.log"));
  ExpectValue(*live, Slice(kBinary), 2, {{kBinary, "m1", false, 1}});
  ASSERT_TRUE(live->Delete({true}, Slice(kBinary)).ok());
  ASSERT_TRUE(live->Close().ok());
  const auto adopted = Contents(*env);
  EXPECT_TRUE(DBTestAccess::OpenM1(options, kDir, &public_db).IsNotSupported());
  EXPECT_FALSE(public_db);
  EXPECT_EQ(Contents(*env), adopted);
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, live).ok());
  EXPECT_EQ(live->committed(), 3U);
  ExpectValue(*live, Slice(kBinary), 3, {{kBinary, "", true, 3}});
  ExpectValue(*live, Slice(""), 3, {{"", "", false, 2}});
}

TEST(DBPublicM2Test, FreshOpenValidatesOptionsAndPreservesOutputOnFailure) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  std::unique_ptr<DB> db;
  std::vector<std::string> names;
  options.create_if_missing = false;
  EXPECT_TRUE(DB::Open(options, kDir, &db).IsNotFound());
  EXPECT_TRUE(env->GetChildren(kDir, names).IsNotFound());
  options.create_if_missing = true;
  for (int invalid = 0; invalid < 5; ++invalid) {
    auto bad = options;
    if (invalid == 0) bad.write_buffer_size = 0;
    if (invalid == 1) bad.block_size = 0;
    if (invalid == 2) bad.block_size = (4U << 20) + 1;
    if (invalid == 3) bad.block_restart_interval = 0;
    if (invalid == 4) bad.block_restart_interval = 65536;
    EXPECT_TRUE(DB::Open(bad, kDir, &db).IsInvalidArgument());
    EXPECT_TRUE(env->GetChildren(kDir, names).IsNotFound());
  }
  EXPECT_TRUE(DB::Open(options, kDir, nullptr).IsInvalidArgument());
  options.error_if_exists = true;
  ASSERT_TRUE(DB::Open(options, kDir, &db).ok());
  EXPECT_TRUE(Exists(*env, "/db/CURRENT"));
  EXPECT_TRUE(Exists(*env, "/db/CURRENT.guard"));
  const auto original = db.get();
  EXPECT_TRUE(DB::Open(options, kDir, &db).IsIOError());
  EXPECT_EQ(db.get(), original);
  EXPECT_TRUE(db->Write({}, nullptr).IsInvalidArgument());
  EXPECT_TRUE(db->Get({}, Slice(), nullptr).IsInvalidArgument());
  ReadOptions read;
  read.snapshot = reinterpret_cast<const Snapshot*>(&options);
  std::string value = "untouched";
  EXPECT_TRUE(db->Get(read, Slice(), &value).IsNotSupported());
  EXPECT_EQ(value, "untouched");
  db.reset();
  const auto files = Contents(*env);
  EXPECT_TRUE(DB::Open(options, kDir, &db).IsInvalidArgument());
  EXPECT_EQ(Contents(*env), files);
  options.error_if_exists = false;
  ASSERT_TRUE(DB::Open(options, kDir, &db).ok());
  EXPECT_EQ(DBTestAccess::Committed(*db), 0U);
}

TEST(DBPublicM2Test, AdoptsLegacyFlushesAndReopensThroughPublicApi) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.write_buffer_size = 32U << 10;
  options.block_size = 1024;
  options.block_restart_interval = 2;
  std::unique_ptr<DB> db;
  ASSERT_TRUE(DBTestAccess::OpenM1(options, kDir, &db).ok());
  ASSERT_TRUE(db->Put({true}, Slice(kBinary), Slice(kBinary)).ok());
  db.reset();
  const auto original = ReadFile(*env, "/db/000001.log");
  options.create_if_missing = false;
  ASSERT_TRUE(DB::Open(options, kDir, &db).ok());
  EXPECT_EQ(ReadFile(*env, "/db/000001.log"), original);
  EXPECT_EQ(DBTestAccess::Committed(*db), 1U);

  WriteBatch batch;
  const std::string fill(70U << 10, 'f');
  batch.Put(Slice("fill"), Slice(fill));
  batch.Put(Slice(), Slice());
  ASSERT_TRUE(db->Write({true}, &batch).ok());
  auto& live = DBTestAccess::LiveM2(*db);
  ASSERT_TRUE(live.WaitForFlush(3).ok());
  const auto installed = live.authority();
  ASSERT_EQ(installed.version->flushed, 3U);
  ASSERT_EQ(installed.version->tables.size(), 1U);
  EXPECT_FALSE(Exists(*env, "/db/000001.log"));
  ReadOptions read;
  read.verify_checksums = true;
  read.fill_cache = false;
  std::string value;
  ASSERT_TRUE(db->Get(read, Slice(kBinary), &value).ok());
  EXPECT_EQ(value, kBinary);
  ASSERT_TRUE(db->Get(read, Slice(), &value).ok());
  EXPECT_TRUE(value.empty());

  ASSERT_TRUE(db->Delete({}, Slice(kBinary)).ok());
  ASSERT_TRUE(db->Put({}, Slice("active"), Slice(kBinary)).ok());
  EXPECT_EQ(live.authority().root, installed.root);
  EXPECT_TRUE(db->Get(read, Slice(kBinary), &value).IsNotFound());
  EXPECT_TRUE(value.empty());
  ASSERT_TRUE(db->Get(read, Slice("active"), &value).ok());
  EXPECT_EQ(value, kBinary);
  ASSERT_TRUE(DBTestAccess::GetAt(*db, Slice(kBinary), 1, value).ok());
  EXPECT_EQ(value, kBinary);
  db.reset();

  options.paranoid_checks = true;
  ASSERT_TRUE(DB::Open(options, kDir, &db).ok());
  EXPECT_EQ(DBTestAccess::Committed(*db), 5U);
  EXPECT_TRUE(db->Get(read, Slice(kBinary), &value).IsNotFound());
  ASSERT_TRUE(db->Get(read, Slice("active"), &value).ok());
  EXPECT_EQ(value, kBinary);
  ASSERT_TRUE(db->Get(read, Slice(), &value).ok());
  EXPECT_TRUE(value.empty());
}

TEST(DBPublicM2Test, SuspiciousLegacyTailFailsClosed) {
  auto env = NewMemEnv();
  const auto options = Settings(*env);
  std::unique_ptr<DB> db;
  ASSERT_TRUE(DBTestAccess::OpenM1(options, kDir, &db).ok());
  ASSERT_TRUE(db->Put({true}, Slice("key"), Slice("value")).ok());
  db.reset();
  auto bytes = ReadFile(*env, "/db/000001.log");
  bytes.push_back('\x01');
  PutFile(*env, "/db/000001.log", bytes);
  const auto before = Contents(*env);
  EXPECT_TRUE(DB::Open(options, kDir, &db).IsCorruption());
  EXPECT_FALSE(db);
  EXPECT_EQ(Contents(*env), before);
}

TEST(DBPublicM2Test, UncertainSyncFailureLatchesWritesUntilPublicReopen) {
  auto mem = NewMemEnv();
  RecoveryFaultEnv env(*mem);
  auto options = Settings(env);
  std::unique_ptr<DB> db;
  ASSERT_TRUE(DB::Open(options, kDir, &db).ok());
  ASSERT_TRUE(db->Put({true}, Slice("key"), Slice("first")).ok());
  env.fail_action = "sync /db/000001.log";
  env.after = true;
  EXPECT_TRUE(db->Put({true}, Slice("key"), Slice("uncertain")).IsIOError());
  EXPECT_TRUE(db->Delete({}, Slice("key")).IsIOError());
  std::string value;
  ASSERT_TRUE(db->Get({}, Slice("key"), &value).ok());
  EXPECT_EQ(value, "first");
  EXPECT_EQ(DBTestAccess::Committed(*db), 1U);
  db.reset();
  EXPECT_EQ(env.live_handles, 0);
  env.fail_action.clear();
  options.create_if_missing = false;
  ASSERT_TRUE(DB::Open(options, kDir, &db).ok());
  ASSERT_TRUE(db->Get({}, Slice("key"), &value).ok());
  EXPECT_EQ(value, "uncertain");
  EXPECT_EQ(DBTestAccess::Committed(*db), 2U);
}

TEST(M2LifecycleTest, ExactFenceAndBarrierOrder) {
  auto mem = NewMemEnv();
  RecoveryFaultEnv env(*mem);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(Settings(env), kDir, db).ok());
  env.actions.clear();
  WriteBatch empty;
  ASSERT_TRUE(db->Write({true}, empty).ok());
  EXPECT_TRUE(env.actions.empty());
  // WAL header (7) + batch header (12) + type, key length and value length
  // (5 combined) place the first batch exactly seven bytes before block end.
  const std::string first(wal::kBlockSize - 7 - 24, 'a');
  ASSERT_TRUE(db->Put({}, Slice(""), Slice(first)).ok());
  ASSERT_EQ(ReadFile(*mem, "/db/000001.log").size(), wal::kBlockSize - 7);
  EXPECT_EQ(db->authority().root.wal_end, 0U);
  EXPECT_EQ(db->authority().root.durable, 0U);
  EXPECT_EQ(env.actions, (std::vector<std::string>{"write /db/000001.log",
                                                   "write /db/000001.log"}));
  env.actions.clear();
  const std::string second(2 * wal::kBlockSize, 'b');
  ASSERT_TRUE(db->Put({true}, Slice("long"), Slice(second)).ok());
  const auto actions = env.actions;
  std::unique_ptr<RandomAccessFile> file;
  ASSERT_TRUE(mem->NewRandomAccessFile("/db/000001.log", file).ok());
  wal::LogReader reader(*file);
  wal::LogRecord rec;
  ASSERT_TRUE(reader.Next(rec).ok());
  ASSERT_TRUE(reader.Next(rec).ok());
  EXPECT_EQ(rec.start_offset, wal::kBlockSize - 7);
  EXPECT_EQ(db->authority().root.wal_end, rec.end_offset);
  EXPECT_EQ(db->authority().root.durable, 2U);
  EXPECT_EQ(db->committed(), 2U);
  const std::vector<std::string> settlement{"sync /db/000001.log",
                                            "open-write /db/CURRENT.tmp",
                                            "write /db/CURRENT.tmp",
                                            "sync /db/CURRENT.tmp",
                                            "close /db/CURRENT.tmp",
                                            "rename /db/CURRENT.tmp",
                                            "syncdir /db",
                                            "open-write /db/CURRENT.guard.tmp",
                                            "write /db/CURRENT.guard.tmp",
                                            "sync /db/CURRENT.guard.tmp",
                                            "close /db/CURRENT.guard.tmp",
                                            "rename /db/CURRENT.guard.tmp",
                                            "syncdir /db"};
  auto sync = std::find(actions.begin(), actions.end(), settlement.front());
  ASSERT_NE(sync, actions.end());
  EXPECT_EQ((std::vector<std::string>(sync, actions.end())), settlement);
  EXPECT_EQ(std::count(actions.begin(), sync, "write /db/000001.log"), 7);
  const auto authority = db->authority();
  db.reset();
  ASSERT_TRUE(RecoveredDB::OpenLive(Settings(env), kDir, db).ok());
  EXPECT_EQ(db->authority().root.wal_end, authority.root.wal_end);
  ExpectValue(*db, Slice("long"), 2, {{"long", second, false, 2}});
}

TEST(M2LifecycleTest, RepeatedFlushRetiresCoveredWalAndPreservesHistory) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.write_buffer_size = 1;
  options.block_size = 32;
  options.block_restart_interval = 1;
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
  WriteBatch first;
  first.Put(Slice(kBinary), Slice("old"));
  first.Put(Slice(""), Slice(""));
  first.Put(Slice(kBinary), Slice("new"));
  ASSERT_TRUE(db->Write({}, first).ok());
  ASSERT_TRUE(db->WaitForFlush(3).ok());
  ASSERT_TRUE(db->Delete({true}, Slice(kBinary)).ok());
  ASSERT_TRUE(db->WaitForFlush(4).ok());
  const auto version = db->authority().version;
  ASSERT_EQ(version->tables.size(), 2U);
  EXPECT_EQ(version->flushed, 4U);
  EXPECT_EQ(version->sealed, 0U);
  EXPECT_FALSE(Exists(*env, "/db/000001.log"));
  EXPECT_EQ(std::count_if(version->tables.begin(), version->tables.end(),
                          [](const TableFile& f) { return f.entries == 3; }),
            1);
  for (const auto& descriptor : version->tables) {
    std::shared_ptr<const table::Table> table;
    ASSERT_TRUE(table::Table::Open(
                    *env, Named(kDir, FileKind::kTable, descriptor.file), table)
                    .ok());
    table::TableProperties verified;
    ASSERT_TRUE(table->Verify(verified).ok());
    EXPECT_EQ(verified.entries, descriptor.entries);
    EXPECT_EQ(verified.min_sequence, descriptor.min);
    EXPECT_EQ(verified.max_sequence, descriptor.max);
  }
  const std::vector<Mutation> history{{kBinary, "old", false, 1},
                                      {"", "", false, 2},
                                      {kBinary, "new", false, 3},
                                      {kBinary, "", true, 4}};
  for (unsigned reopen = 0; reopen < 3; ++reopen) {
    for (SequenceNumber seq = 0; seq <= 4; ++seq) {
      ExpectValue(*db, Slice(kBinary), seq, history);
      ExpectValue(*db, Slice(""), seq, history);
    }
    db.reset();
    options.paranoid_checks = reopen % 2 == 0;
    ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
  }
  ASSERT_TRUE(db->Put({}, Slice("next"), Slice("5")).ok());
  EXPECT_EQ(db->committed(), 5U);
}

TEST(M2LifecycleTest, BatchWatermarkHidesPartiallyLinkedNodes) {
  auto env = NewMemEnv();
  StageGate gate(Stage::kLinked, 1);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(
      RecoveredDB::OpenLive(Settings(*env), kDir, db, gate.Hooks()).ok());
  WriteBatch batch;
  batch.Put(Slice("a"), Slice("first"));
  batch.Put(Slice("b"), Slice("second"));
  Status written;
  std::thread writer([&] { written = db->Write({}, batch); });
  EXPECT_TRUE(gate.Wait(Stage::kLinked));
  EXPECT_EQ(db->committed(), 0U);
  ExpectValue(*db, Slice("a"), 0, {});
  ExpectValue(*db, Slice("b"), 0, {});
  gate.Release();
  writer.join();
  EXPECT_TRUE(written.ok());
  EXPECT_EQ(db->committed(), 2U);
  ExpectValue(*db, Slice("a"), 2, {{"a", "first", false, 1}});
  ExpectValue(*db, Slice("b"), 2, {{"b", "second", false, 2}});
}

TEST(M2LifecycleTest, CapturedViewSurvivesRotationAndInstallation) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.write_buffer_size = 1;
  StageGate gate(Stage::kReadCaptured);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db, gate.Hooks()).ok());
  std::string first = "preserved";
  Status reading;
  std::thread reader([&] { reading = db->Get({}, Slice("key"), first); });
  EXPECT_TRUE(gate.Wait(Stage::kReadCaptured));
  EXPECT_TRUE(db->Put({}, Slice("key"), Slice("disk")).ok());
  EXPECT_TRUE(db->WaitForFlush(1).ok());
  gate.Release();
  reader.join();
  EXPECT_TRUE(reading.IsNotFound());
  EXPECT_EQ(first, "preserved");
  ExpectValue(*db, Slice("key"), 1, {{"key", "disk", false, 1}});
}

TEST(M2LifecycleTest, BlockedWritersWakeOnUncertainWorkerFailure) {
  auto mem = NewMemEnv();
  RecoveryFaultEnv env(*mem);
  auto options = Settings(env);
  options.write_buffer_size = 1;
  StageGate gate(Stage::kBeforeBuild);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db, gate.Hooks()).ok());
  env.fail_action = "sync /db/000004.sst.tmp";
  env.after = true;
  env.throw_on_failure = true;
  EXPECT_TRUE(db->Put({}, Slice("sealed"), Slice("old")).ok());
  EXPECT_TRUE(gate.Wait(Stage::kBeforeBuild));
  EXPECT_TRUE(db->Put({}, Slice("active"), Slice("new")).ok());
  EXPECT_EQ(db->authority().version->sealed, 1U);
  std::array<Status, 3> results;
  std::vector<std::thread> writers;
  for (unsigned i = 0; i < results.size(); ++i)
    writers.emplace_back(
        [&, i] { results[i] = db->Put({}, Slice("no"), Slice("no")); });
  EXPECT_TRUE(gate.Wait(Stage::kWaiting, 3));
  gate.Release();
  for (auto& writer : writers) writer.join();
  for (const auto& status : results) EXPECT_TRUE(status.IsIOError());
  EXPECT_TRUE(db->WaitForFlush(1).IsIOError());
  EXPECT_EQ(db->committed(), 2U);
  EXPECT_TRUE(Exists(*mem, "/db/000001.log"));
  EXPECT_TRUE(Exists(*mem, "/db/000004.sst.tmp"));
  ExpectValue(*db, Slice("sealed"), 2, {{"sealed", "old", false, 1}});
  db.reset();
  options.env = mem.get();
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
  EXPECT_TRUE(db->WaitForFlush(2).ok());
  EXPECT_FALSE(Exists(*mem, "/db/000001.log"));
  ExpectValue(*db, Slice("active"), 2, {{"active", "new", false, 2}});
}

TEST(M2LifecycleTest, CloseJoinsBeforeReleasingLockAndResumesSealedWal) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.write_buffer_size = 1;
  StageGate gate(Stage::kBeforeInstall);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db, gate.Hooks()).ok());
  EXPECT_TRUE(db->Put({true}, Slice("key"), Slice("value")).ok());
  EXPECT_TRUE(gate.Wait(Stage::kBeforeInstall));
  Status closed;
  std::thread closer([&] { closed = db->Close(); });
  EXPECT_TRUE(gate.Wait(Stage::kStopping));
  std::unique_ptr<RecoveredDB> contender;
  EXPECT_TRUE(RecoveredDB::OpenLive(options, kDir, contender).IsIOError());
  EXPECT_TRUE(Exists(*env, "/db/000001.log"));
  gate.Release();
  closer.join();
  EXPECT_TRUE(closed.ok());
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, contender).ok());
  EXPECT_TRUE(contender->WaitForFlush(1).ok());
  EXPECT_FALSE(Exists(*env, "/db/000001.log"));
  ExpectValue(*contender, Slice("key"), 1, {{"key", "value", false, 1}});
}

TEST(M2LifecycleTest, NativeRelativePathAnchorsWorkerAndAllPublication) {
  auto& env = *Env::Default();
  test::TempDirectory left, right;
  const auto cwd = std::filesystem::current_path();
  struct RestoreCwd {
    std::filesystem::path path;
    ~RestoreCwd() {
      std::error_code error;
      std::filesystem::current_path(path, error);
      EXPECT_FALSE(error);
    }
  } restore{cwd};
  const auto wrong = right.path() + "/db";
  std::unique_ptr<DB> legacy;
  ASSERT_TRUE(DBTestAccess::OpenM1({}, wrong, &legacy).ok());
  ASSERT_TRUE(legacy->Put({}, Slice("key"), Slice("untouched")).ok());
  legacy.reset();
  const auto before = Contents(env, wrong);
  std::filesystem::current_path(left.path());
  auto options = Settings(env);
  options.write_buffer_size = 1;
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, "db/.", db).ok());
  std::filesystem::current_path(right.path());
  ASSERT_TRUE(db->Put({true}, Slice("key"), Slice("rightful")).ok());
  ASSERT_TRUE(db->WaitForFlush(1).ok());
  ExpectValue(*db, Slice("key"), 1, {{"key", "rightful", false, 1}});
  EXPECT_EQ(Contents(env, wrong), before);
  EXPECT_FALSE(Exists(env, left.path() + "/db/000001.log"));
  db.reset();
  ASSERT_TRUE(RecoveredDB::OpenLive(options, left.path() + "/db", db).ok());
  ExpectValue(*db, Slice("key"), 1, {{"key", "rightful", false, 1}});
}

TEST(M2LifecycleTest, PreparationExhaustionLeavesWalUntouchedAndWorkerUsable) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.write_buffer_size = 1;
  bool fail = true;
  LifecycleHooks hooks;
  hooks.context = &fail;
  hooks.fail_preparation = [](void* context, MemTable::PrepareStage stage,
                              std::size_t index) noexcept {
    return *static_cast<bool*>(context) &&
           stage == MemTable::PrepareStage::kNode && index == 1;
  };
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db, hooks).ok());
  const auto initial = Contents(*env);
  WriteBatch batch;
  const std::string large(256U << 10, 'x');
  batch.Put(Slice("large"), Slice(large));
  batch.Delete(Slice("other"));
  EXPECT_TRUE(db->Write({true}, batch).IsResourceExhausted());
  EXPECT_EQ(db->committed(), 0U);
  EXPECT_EQ(Contents(*env), initial);
  fail = false;
  ASSERT_TRUE(db->Write({}, batch).ok());
  ASSERT_TRUE(db->WaitForFlush(2).ok());
  EXPECT_EQ(db->authority().version->tables.front().entries, 2U);

  // Retained arena bytes below threshold must also be discarded when the
  // active table is empty. Keeping them would stall the following small write.
  options.write_buffer_size = 16U << 10;
  fail = true;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, "/retry", db, hooks).ok());
  WriteBatch moderate;
  const std::string medium(7U << 10, 'm');
  moderate.Put(Slice("medium"), Slice(medium));
  moderate.Delete(Slice("other"));
  EXPECT_TRUE(db->Write({}, moderate).IsResourceExhausted());
  fail = false;
  ASSERT_TRUE(db->Write({}, moderate).ok());
  ASSERT_TRUE(db->Put({}, Slice("next"), Slice("small")).ok());
  EXPECT_EQ(db->authority().version->active, 1U);
  EXPECT_EQ(db->authority().version->flushed, 0U);
}

TEST(M2LifecycleTest, ExhaustedPublicationIsRejectedBeforeWalAppend) {
  auto mem = NewMemEnv();
  std::unique_ptr<Publisher> initial;
  Bootstrap(*mem, kDir, initial);
  auto root = initial->authority().root;
  root.publication = UINT64_MAX - 1;
  RootFile(*mem, root);
  RootFile(*mem, root, RootKind::kGuard);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(Settings(*mem), kDir, db).ok());
  ASSERT_EQ(db->authority().root.publication, UINT64_MAX);
  const auto before = Contents(*mem);
  EXPECT_TRUE(
      db->Put({true}, Slice("sync"), Slice("rejected")).IsResourceExhausted());
  EXPECT_EQ(Contents(*mem), before);
  EXPECT_EQ(db->committed(), 0U);
  EXPECT_TRUE(db->Put({}, Slice("async"), Slice("accepted")).ok());
  EXPECT_EQ(db->committed(), 1U);
}

struct LifecycleFault {
  const char* action;
  unsigned occurrence = 1;
};

TEST(M2LifecycleTest, SyncedWriteFailuresLatchAndPreserveAcknowledgedPrefix) {
  const LifecycleFault steps[] = {
      {"write /db/000001.log"},
      {"write /db/000001.log", 2},
      {"sync /db/000001.log"},
      {"open-write /db/CURRENT.tmp"},
      {"write /db/CURRENT.tmp"},
      {"sync /db/CURRENT.tmp"},
      {"close /db/CURRENT.tmp"},
      {"rename /db/CURRENT.tmp"},
      {"syncdir /db"},
      {"open-write /db/CURRENT.guard.tmp"},
      {"write /db/CURRENT.guard.tmp"},
      {"sync /db/CURRENT.guard.tmp"},
      {"close /db/CURRENT.guard.tmp"},
      {"rename /db/CURRENT.guard.tmp"},
      {"syncdir /db", 2},
  };
  for (const auto& step : steps) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << step.action << '/' << step.occurrence << '/' << after);
      auto mem = NewMemEnv();
      RecoveryFaultEnv env(*mem);
      std::unique_ptr<RecoveredDB> db;
      ASSERT_TRUE(RecoveredDB::OpenLive(Settings(env), kDir, db).ok());
      ASSERT_TRUE(db->Put({true}, Slice("stable"), Slice("keep")).ok());
      const auto prior = db->authority().root;
      env.fail_action = step.action;
      env.fail_on_match = step.occurrence;
      env.after = after;
      env.throw_on_failure = after;
      WriteBatch batch;
      batch.Delete(Slice("stable"));
      batch.Put(Slice("other"), Slice("whole"));
      EXPECT_TRUE(db->Write({true}, batch).IsIOError());
      EXPECT_EQ(db->committed(), 1U);
      EXPECT_TRUE(db->authority().root == prior);
      ExpectValue(*db, Slice("stable"), 1, {{"stable", "keep", false, 1}});
      const auto failed = Contents(*mem);
      EXPECT_TRUE(db->Put({}, Slice("late"), Slice("blocked")).IsIOError());
      EXPECT_EQ(Contents(*mem), failed);
      db.reset();
      ASSERT_TRUE(RecoveredDB::Open(Settings(*mem), kDir, db).ok());
      const auto sequence = db->committed();
      ASSERT_TRUE(sequence == 1 || sequence == 3);
      EXPECT_GE(db->authority().root.wal_end, prior.wal_end);
      ExpectValue(*db, Slice("stable"), sequence,
                  {{"stable", "keep", false, 1}, {"stable", "", true, 2}});
      ExpectValue(*db, Slice("other"), sequence,
                  {{"other", "whole", false, 3}});
      ExpectValue(*db, Slice("late"), sequence, {});
    }
  }
}

TEST(M2LifecycleTest, RotationAndFlushFaultsPreserveReplayUntilGuardSettles) {
  const LifecycleFault steps[] = {
      {"sync /db/000001.log"},
      {"close /db/000001.log"},
      {"open-write /db/000003.log"},
      {"sync /db/000003.log"},
      {"syncdir /db"},
      {"open-write /db/MANIFEST-000002"},
      {"write /db/MANIFEST-000002"},
      {"sync /db/MANIFEST-000002"},
      {"close /db/MANIFEST-000002"},
      {"open-write /db/CURRENT.tmp"},
      {"write /db/CURRENT.tmp"},
      {"sync /db/CURRENT.tmp"},
      {"close /db/CURRENT.tmp"},
      {"rename /db/CURRENT.tmp"},
      {"syncdir /db", 2},
      {"open-write /db/CURRENT.guard.tmp"},
      {"write /db/CURRENT.guard.tmp"},
      {"sync /db/CURRENT.guard.tmp"},
      {"close /db/CURRENT.guard.tmp"},
      {"rename /db/CURRENT.guard.tmp"},
      {"syncdir /db", 3},
      {"open-write /db/000004.sst.tmp"},
      {"write /db/000004.sst.tmp"},
      {"sync /db/000004.sst.tmp"},
      {"close /db/000004.sst.tmp"},
      {"rename /db/000004.sst.tmp"},
      {"syncdir /db", 4},
      {"open-write /db/MANIFEST-000002", 2},
      {"write /db/MANIFEST-000002", 2 + 1},
      {"write /db/MANIFEST-000002", 2 + 3},
      {"write /db/MANIFEST-000002", 2 + 5},
      {"sync /db/MANIFEST-000002", 2},
      {"close /db/MANIFEST-000002", 2},
      {"open-write /db/CURRENT.tmp", 2},
      {"write /db/CURRENT.tmp", 2},
      {"sync /db/CURRENT.tmp", 2},
      {"close /db/CURRENT.tmp", 2},
      {"rename /db/CURRENT.tmp", 2},
      {"syncdir /db", 5},
      {"open-write /db/CURRENT.guard.tmp", 2},
      {"write /db/CURRENT.guard.tmp", 2},
      {"sync /db/CURRENT.guard.tmp", 2},
      {"close /db/CURRENT.guard.tmp", 2},
      {"rename /db/CURRENT.guard.tmp", 2},
      {"syncdir /db", 6},
  };
  for (const auto& step : steps) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << step.action << '/' << step.occurrence << '/' << after);
      auto mem = NewMemEnv();
      RecoveryFaultEnv env(*mem);
      auto options = Settings(env);
      options.write_buffer_size = 1;
      std::unique_ptr<RecoveredDB> db;
      ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
      env.actions.clear();
      env.fail_action = step.action;
      env.fail_on_match = step.occurrence;
      env.after = after;
      ASSERT_TRUE(db->Put({}, Slice("key"), Slice("survives")).ok());
      EXPECT_TRUE(db->WaitForFlush(1).IsIOError());
      EXPECT_EQ(db->authority().version->flushed, 0U);
      EXPECT_EQ(env.matches, step.occurrence);
      EXPECT_TRUE(Exists(*mem, "/db/000001.log"));
      EXPECT_TRUE(db->Delete({}, Slice("key")).IsIOError());
      ExpectValue(*db, Slice("key"), 1, {{"key", "survives", false, 1}});
      db.reset();
      options.env = mem.get();
      ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
      ASSERT_TRUE(db->WaitForFlush(1).ok());
      EXPECT_FALSE(Exists(*mem, "/db/000001.log"));
      ExpectValue(*db, Slice("key"), 1, {{"key", "survives", false, 1}});
    }
  }
}

TEST(M2LifecycleTest, RetirementFailuresKeepSettledGenerationWritable) {
  for (const auto& step : {LifecycleFault{"delete /db/000001.log"},
                           LifecycleFault{"syncdir /db", 7}}) {
    for (bool after : {false, true}) {
      auto mem = NewMemEnv();
      RecoveryFaultEnv env(*mem);
      auto options = Settings(env);
      options.write_buffer_size = 1;
      std::unique_ptr<RecoveredDB> db;
      ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
      env.fail_action = step.action;
      env.fail_on_match = step.occurrence;
      env.after = after;
      ASSERT_TRUE(db->Put({}, Slice("disk"), Slice("kept")).ok());
      ASSERT_TRUE(db->WaitForFlush(1).ok());
      EXPECT_TRUE(db->cleanup_status().IsIOError());
      EXPECT_EQ(db->authority().version->flushed, 1U);
      EXPECT_EQ(Exists(*mem, "/db/000001.log"), step.occurrence == 1 && !after);
      ASSERT_TRUE(db->Put({true}, Slice("later"), Slice("ok")).ok());
      db.reset();
      options.env = mem.get();
      ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
      EXPECT_FALSE(Exists(*mem, "/db/000001.log"));
      ExpectValue(*db, Slice("disk"), 2, {{"disk", "kept", false, 1}});
      ExpectValue(*db, Slice("later"), 2, {{"later", "ok", false, 2}});
    }
  }
}

TEST(M2LifecycleTest, ShortAndZeroSuccessWalAppendsLatchBeforeVisibility) {
  for (const auto mode : {RecoveryFaultEnv::ShortWrite::kZero,
                          RecoveryFaultEnv::ShortWrite::kPrefix}) {
    auto mem = NewMemEnv();
    RecoveryFaultEnv env(*mem);
    std::unique_ptr<RecoveredDB> db;
    ASSERT_TRUE(RecoveredDB::OpenLive(Settings(env), kDir, db).ok());
    ASSERT_TRUE(db->Put({true}, Slice("key"), Slice("stable")).ok());
    const auto prior = db->authority().root;
    env.short_write = mode;
    EXPECT_TRUE(db->Delete({}, Slice("key")).IsIOError());
    EXPECT_EQ(db->committed(), 1U);
    EXPECT_TRUE(db->authority().root == prior);
    EXPECT_TRUE(db->Delete({true}, Slice("key")).IsIOError());
    db.reset();
    ASSERT_TRUE(RecoveredDB::OpenLive(Settings(*mem), kDir, db).ok());
    EXPECT_EQ(db->committed(), 1U);
    ExpectValue(*db, Slice("key"), 1, {{"key", "stable", false, 1}});
  }
}

TEST(M2LifecycleTest, ReadersPinOlderDiskVersionAcrossInstallation) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.write_buffer_size = 1;
  StageGate gate(Stage::kReadCaptured);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db, gate.Hooks()).ok());
  ASSERT_TRUE(db->Put({}, Slice("versioned"), Slice("older")).ok());
  ASSERT_TRUE(db->WaitForFlush(1).ok());
  std::string value;
  Status read;
  std::thread reader([&] { read = db->Get({}, Slice("versioned"), value); });
  EXPECT_TRUE(gate.Wait(Stage::kReadCaptured));
  EXPECT_TRUE(db->Delete({}, Slice("versioned")).ok());
  EXPECT_TRUE(db->WaitForFlush(2).ok());
  gate.Release();
  reader.join();
  EXPECT_TRUE(read.ok());
  EXPECT_EQ(value, "older");
  ExpectValue(*db, Slice("versioned"), 2, {{"versioned", "", true, 2}});
  EXPECT_TRUE(gate.Wait(Stage::kReadTable));
}

TEST(M2LifecycleTest,
     ConcurrentReadersCheckHistoricalSequencesAcrossRotations) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  options.write_buffer_size = 8192;
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
  std::atomic<bool> stop{false};
  std::atomic<bool> mismatch{false};
  std::atomic<unsigned> checked{0};
  const auto value_for = [](SequenceNumber x) {
    return std::to_string(x) + std::string(384, 'x');
  };
  std::array<std::thread, 3> readers;
  for (auto& reader : readers) {
    reader = std::thread([&] {
      while (!stop.load()) {
        const auto capture = db->committed();
        if (capture == 0) {
          std::this_thread::yield();
          continue;
        }
        const auto check = (capture + 1) / 2;
        std::string output;
        const auto status = db->GetAt(Slice("history"), check, output);
        if (!status.ok() || output != value_for(check)) mismatch = true;
        ++checked;
      }
    });
  }
  for (SequenceNumber number = 1; number <= 220; ++number) {
    const auto value = value_for(number);
    const auto status =
        db->Put({number % 7 == 0}, Slice("history"), Slice(value));
    EXPECT_TRUE(status.ok()) << status.ToString();
    if (number == 1) {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (checked == 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    }
    if (!status.ok()) break;
  }
  stop = true;
  for (auto& reader : readers) reader.join();
  EXPECT_FALSE(mismatch);
  EXPECT_GT(checked, 0U);
  EXPECT_GT(db->authority().version->tables.size(), 2U);
}

TEST(M2LifecycleTest, WorkerDoesNotPublishAfterALatchedWriteFailure) {
  auto mem = NewMemEnv();
  RecoveryFaultEnv env(*mem);
  auto options = Settings(env);
  options.write_buffer_size = 1;
  StageGate gate(Stage::kBeforeBuild);
  std::unique_ptr<RecoveredDB> db;
  ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db, gate.Hooks()).ok());
  EXPECT_TRUE(db->Put({}, Slice("sealed"), Slice("safe")).ok());
  EXPECT_TRUE(gate.Wait(Stage::kBeforeBuild));
  env.fail_action = "write /db/000003.log";
  env.after = true;
  EXPECT_TRUE(db->Delete({true}, Slice("sealed")).IsIOError());
  EXPECT_EQ(db->committed(), 1U);
  const auto before = Contents(*mem);
  gate.Release();
  EXPECT_TRUE(db->Close().ok());
  EXPECT_EQ(Contents(*mem), before);
  EXPECT_TRUE(Exists(*mem, "/db/000001.log"));
}

TEST(M2LifecycleTest, LaterRolloverOutputCannotAuthorizeAPartialFlush) {
  // A long identical user key and restart interval 1 fill the 16 MiB index
  // before the 256 MiB file limit. This exercises real rollover cheaply.
  const std::string key(60U << 10, '\x81');
  constexpr SequenceNumber count = 280;
  WriteBatch batch;
  for (SequenceNumber i = 1; i <= count; ++i) {
    if (i == count - 1) {
      batch.Delete(Slice(key));
    } else {
      const auto value = std::to_string(i);
      batch.Put(Slice(key), Slice(value));
    }
  }

  for (const auto* fault :
       {"", "sync /db/000005.sst.tmp", "rename /db/000005.sst.tmp"}) {
    SCOPED_TRACE(fault);
    auto mem = NewMemEnv();
    RecoveryFaultEnv env(*mem);
    auto options = Settings(env);
    options.write_buffer_size = 1;
    options.block_size = 1;
    options.block_restart_interval = 1;
    std::unique_ptr<RecoveredDB> db;
    ASSERT_TRUE(RecoveredDB::OpenLive(options, kDir, db).ok());
    env.fail_action = fault;
    env.after = env.fail_action.find("rename") == 0;
    ASSERT_TRUE(db->Write({}, batch).ok());
    const auto flush = db->WaitForFlush(count);
    EXPECT_EQ(db->committed(), count);
    const auto installed = db->authority();
    metadata::Authority disk;
    ASSERT_TRUE(metadata::ReadAuthority(*mem, kDir, disk).ok());
    EXPECT_EQ(disk.root, installed.root);
    EXPECT_TRUE(Exists(*mem, "/db/000004.sst"));
    if (env.fail_action.empty()) {
      ASSERT_TRUE(flush.ok()) << flush.ToString();
      EXPECT_EQ(installed.version->flushed, count);
      ASSERT_EQ(installed.version->tables.size(), 2U);
      EXPECT_EQ(installed.version->tables[0].entries +
                    installed.version->tables[1].entries,
                count);
      EXPECT_EQ(disk.version->tables, installed.version->tables);
      EXPECT_FALSE(Exists(*mem, "/db/000001.log"));
    } else {
      ASSERT_TRUE(flush.IsIOError()) << flush.ToString();
      EXPECT_EQ(env.matches, 1U);
      EXPECT_EQ(installed.version->sealed, 1U);
      EXPECT_EQ(installed.version->flushed, 0U);
      EXPECT_TRUE(disk.version->tables.empty());
      EXPECT_TRUE(Exists(*mem, "/db/000001.log"));
      EXPECT_TRUE(db->Delete({true}, Slice(key)).IsIOError());
    }
    db.reset();
    EXPECT_EQ(env.live_handles, 0);
    ASSERT_TRUE(RecoveredDB::Open(Settings(*mem, true), kDir, db).ok());
    EXPECT_EQ(db->committed(), count);
    if (flush.IsIOError()) {
      EXPECT_FALSE(Exists(*mem, "/db/000004.sst"));
      EXPECT_FALSE(Exists(*mem, "/db/000005.sst"));
      EXPECT_FALSE(Exists(*mem, "/db/000005.sst.tmp"));
      EXPECT_TRUE(Exists(*mem, "/db/000001.log"));
    }
    for (const auto captured :
         {SequenceNumber{1}, count / 2, count - 1, count}) {
      std::string value = "unchanged";
      const auto read = db->GetAt(Slice(key), captured, value);
      if (captured == count - 1) {
        EXPECT_TRUE(read.IsNotFound());
        EXPECT_EQ(value, "unchanged");
      } else {
        EXPECT_TRUE(read.ok()) << read.ToString();
        EXPECT_EQ(value, std::to_string(captured));
      }
    }
  }
}

}  // namespace
}  // namespace lsmkv::m2
