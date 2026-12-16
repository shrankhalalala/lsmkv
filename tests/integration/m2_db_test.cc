#include "db/m2_db.h"

#include <array>
#include <filesystem>
#include <iterator>
#include <map>
#include <random>
#include <thread>
#include <type_traits>
#include <utility>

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
  ASSERT_TRUE(DB::Open(options, path, &legacy).ok());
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
    EXPECT_TRUE(DB::Open(options, path, &legacy).IsNotSupported());
    adopted.reset();
  }
}

TEST(M2AdoptionTest, M2FirstLockBlocksM1DuringUnrootedInspection) {
  auto env = NewMemEnv();
  auto options = Settings(*env);
  std::unique_ptr<DB> legacy;
  ASSERT_TRUE(DB::Open(options, kDir, &legacy).ok());
  legacy.reset();
  std::unique_ptr<FileLock> same_inode;
  ASSERT_TRUE(env->LockFile("/db/LOCK", same_inode).ok());
  EXPECT_TRUE(DB::Open(options, kDir, &legacy).IsIOError());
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
    if (fail && !after) return Status::IOError("injected before");
    auto status = fn();
    return fail && status.ok() ? Status::IOError("injected after") : status;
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
      return owner_.Call("write " + name_,
                         [&] { return file_->Append(bytes); });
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
      EXPECT_TRUE(DB::Open(Settings(base_), kDir, &contender).IsIOError());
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
  ASSERT_TRUE(DB::Open(Settings(*mem), kDir, &public_db).ok());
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
      ASSERT_TRUE(DB::Open(Settings(*mem), kDir, &legacy).ok());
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

}  // namespace
}  // namespace lsmkv::m2
