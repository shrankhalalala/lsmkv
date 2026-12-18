#include "lsmkv/db.h"

#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../support/read_fixture.h"
#include "../unit/wal_test_support.h"
#include "db/db_impl.h"
#include "util/posix_io.h"
#include "wal/log_recovery.h"

extern char** environ;

namespace lsmkv {
namespace {

class FaultEnv final : public Env {
 public:
  enum class Fault {
    kNone,
    kMkdir,
    kLock,
    kOpenWal,
    kFileSync,
    kDirSync,
    kParentSync,
    kRead,
    kTruncate
  };

  Options Config() {
    Options options;
    options.env = this;
    return options;
  }

  Status NewWritableFile(const std::string& path, WriteMode mode,
                         std::unique_ptr<WritableFile>& out) override {
    if (fault == Fault::kOpenWal) return Status::IOError();
    std::unique_ptr<WritableFile> opened;
    auto status = storage->NewWritableFile(path, mode, opened);
    if (!status.ok()) return status;
    auto wrapped = std::make_unique<test::FailingFile>(std::move(opened));
    wrapped->fail_sync = fault == Fault::kFileSync;
    wrapped->fail_reads = fault == Fault::kRead;
    wrapped->fail_truncate = fault == Fault::kTruncate;
    file = wrapped.get();
    out = std::move(wrapped);
    return Status::OK();
  }

  Status NewRandomAccessFile(const std::string& path,
                             std::unique_ptr<RandomAccessFile>& out) override {
    return storage->NewRandomAccessFile(path, out);
  }
  Status CreateDir(const std::string& path) override {
    return fault == Fault::kMkdir ? Status::IOError()
                                  : storage->CreateDir(path);
  }
  Status SyncDir(const std::string& path) override {
    sync_paths.push_back(path);
    if (fault == Fault::kDirSync ||
        (fault == Fault::kParentSync && path == "/db/..")) {
      return Status::IOError();
    }
    return storage->SyncDir(path);
  }
  Status Rename(const std::string& from, const std::string& to) override {
    return storage->Rename(from, to);
  }
  Status DeleteFile(const std::string& path) override {
    return storage->DeleteFile(path);
  }
  Status GetChildren(const std::string& path,
                     std::vector<std::string>& out) override {
    return storage->GetChildren(path, out);
  }
  Status LockFile(const std::string& path, std::unique_ptr<FileLock>& out,
                  bool* created) override {
    if (competing_lock_creation) {
      std::unique_ptr<FileLock> peer;
      auto status = storage->LockFile(path, peer);
      if (!status.ok()) return status;
      competing_lock_creation = false;
    }
    return fault == Fault::kLock ? Status::IOError()
                                 : storage->LockFile(path, out, created);
  }

  std::unique_ptr<Env> storage = NewMemEnv();
  test::FailingFile* file = nullptr;  // Used only while its DB lives.
  std::vector<std::string> sync_paths;
  Fault fault = Fault::kNone;
  bool competing_lock_creation = false;
};

class DBTest : public ::testing::Test {
 protected:
  void Open() {
    ASSERT_TRUE(DBTestAccess::OpenM1(env.Config(), "/db", &db).ok());
  }

  void Put(const char* key, const char* value) {
    ASSERT_TRUE(db->Put({}, Slice(key), Slice(value)).ok());
  }

  std::uint64_t Extent() {
    std::unique_ptr<RandomAccessFile> file;
    std::uint64_t size = 0;
    EXPECT_TRUE(env.NewRandomAccessFile("/db/000001.log", file).ok());
    if (file) {
      EXPECT_TRUE(file->Size(size).ok());
    }
    return size;
  }

  void ExpectValue(Slice key, Slice expected) {
    std::string actual = "sentinel";
    ASSERT_TRUE(db->Get({}, key, &actual).ok());
    EXPECT_EQ(Slice(actual), expected);
  }

  void ExpectMissing(Slice key) {
    std::string actual = "sentinel";
    EXPECT_TRUE(db->Get({}, key, &actual).IsNotFound());
    EXPECT_EQ(actual, "sentinel");
  }

  void ReadWal(std::string& output) {
    const auto status =
        test::ReadFixtureBytes(env, "/db/000001.log", 4096, output);
    ASSERT_TRUE(status.ok()) << status.ToString();
  }

  void AppendRaw(Slice bytes) {
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(env.storage
                    ->NewWritableFile("/db/000001.log",
                                      WriteMode::kAppendExisting, file)
                    .ok());
    ASSERT_TRUE(file->Append(bytes).ok());
  }

  FaultEnv env;
  std::unique_ptr<DB> db;
};

TEST_F(DBTest, CreateFlagsAndOutputPreservation) {
  auto options = env.Config();
  options.create_if_missing = false;
  EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsNotFound());
  ASSERT_TRUE(env.CreateDir("/db").ok());
  EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsNotFound());
  std::vector<std::string> names;
  ASSERT_TRUE(env.GetChildren("/db", names).ok());
  EXPECT_TRUE(names.empty());
  options.create_if_missing = true;
  options.error_if_exists = true;
  ASSERT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).ok());
  EXPECT_EQ(env.sync_paths, (std::vector<std::string>{"/db", "/db/.."}));
  DB* existing = db.get();
  EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsIOError());
  EXPECT_EQ(db.get(), existing);
  db.reset();
  EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsInvalidArgument());
  options.error_if_exists = false;
  options.create_if_missing = false;
  ASSERT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).ok());
  EXPECT_EQ(DBTestAccess::Committed(*db), 0U);
}

TEST_F(DBTest,
       RejectsPartialUnexpectedAndUnsupportedLayoutsWithoutModification) {
  for (const auto* name : {"LOCK", "other.log", "000001.log", "CURRENT",
                           "MANIFEST-000001", "000001.sst"}) {
    SCOPED_TRACE(name);
    FaultEnv isolated;
    ASSERT_TRUE(isolated.CreateDir("/db").ok());
    const std::string path = std::string("/db/") + name;
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(isolated.storage
                    ->NewWritableFile(path, WriteMode::kCreateExclusive, file)
                    .ok());
    ASSERT_TRUE(file->Append(Slice("preserve")).ok());
    ASSERT_TRUE(file->Close().ok());
    const auto status = DBTestAccess::OpenM1(isolated.Config(), "/db", &db);
    if (std::string(name) == "CURRENT" ||
        std::string(name).find("MANIFEST") == 0) {
      EXPECT_TRUE(status.IsNotSupported());
    } else {
      EXPECT_TRUE(status.IsCorruption());
    }
    EXPECT_EQ(db, nullptr);
    std::vector<std::string> names;
    ASSERT_TRUE(isolated.GetChildren("/db", names).ok());
    EXPECT_EQ(names, (std::vector<std::string>{name}));
    std::unique_ptr<RandomAccessFile> input;
    ASSERT_TRUE(isolated.NewRandomAccessFile(path, input).ok());
    std::array<char, 8> data{};
    std::size_t n = 0;
    ASSERT_TRUE(input->ReadAt(0, data.data(), data.size(), n).ok());
    EXPECT_EQ(Slice(data.data(), n), Slice("preserve"));
  }
}

TEST_F(DBTest, EmptyDirectoryObservationCannotAuthorizeCompetingLockCreation) {
  env.competing_lock_creation = true;
  EXPECT_TRUE(DBTestAccess::OpenM1(env.Config(), "/db", &db).IsCorruption());
  EXPECT_EQ(db, nullptr);
  std::vector<std::string> names;
  ASSERT_TRUE(env.GetChildren("/db", names).ok());
  EXPECT_EQ(names, (std::vector<std::string>{"LOCK"}));
  std::unique_ptr<FileLock> available;
  EXPECT_TRUE(env.LockFile("/db/LOCK", available, nullptr).ok());
}

TEST_F(DBTest, RejectsInvalidArgumentsAndUnsupportedReadOptions) {
  auto no_env = env.Config();
  no_env.env = nullptr;
  EXPECT_TRUE(DBTestAccess::OpenM1(no_env, "/db", &db).IsInvalidArgument());
  EXPECT_TRUE(DBTestAccess::OpenM1(env.Config(), "", &db).IsInvalidArgument());
  EXPECT_TRUE(DBTestAccess::OpenM1(env.Config(), std::string("x\0y", 3), &db)
                  .IsInvalidArgument());
  EXPECT_TRUE(
      DBTestAccess::OpenM1(env.Config(), "/db", nullptr).IsInvalidArgument());
  ASSERT_NO_FATAL_FAILURE(Open());
  EXPECT_TRUE(db->Write({}, nullptr).IsInvalidArgument());
  EXPECT_TRUE(db->Get({}, Slice("k"), nullptr).IsInvalidArgument());
  std::string output = "preserved";
  ReadOptions options;
  options.verify_checksums = true;
  EXPECT_TRUE(db->Get(options, Slice("k"), &output).IsNotSupported());
  EXPECT_EQ(output, "preserved");
}

TEST_F(DBTest, BinaryValuesVersionsTombstonesAndReopen) {
  ASSERT_NO_FATAL_FAILURE(Open());
  const std::string key("k\0\xff", 3);
  const std::string value("v\xff\0", 3);
  ExpectMissing(Slice(key));
  ASSERT_TRUE(db->Put({}, Slice(key), Slice(value)).ok());
  ASSERT_TRUE(db->Put({}, Slice(), Slice()).ok());
  ExpectValue(Slice(key), Slice(value));
  ExpectValue(Slice(), Slice());
  std::string owned;
  ASSERT_TRUE(db->Get({}, Slice(key), &owned).ok());
  ASSERT_TRUE(db->Put({}, Slice(key), Slice("second")).ok());
  ASSERT_TRUE(db->Delete({}, Slice(key)).ok());
  ASSERT_TRUE(db->Delete({}, Slice(key)).ok());
  ASSERT_TRUE(db->Delete({}, Slice("absent")).ok());
  EXPECT_EQ(owned, value);
  ExpectMissing(Slice(key));
  ExpectMissing(Slice("absent"));
  db.reset();
  ASSERT_NO_FATAL_FAILURE(Open());
  ExpectMissing(Slice(key));
  ExpectValue(Slice(), Slice());
  ASSERT_TRUE(db->Put({}, Slice(key), Slice("reinsert")).ok());
  db.reset();
  ASSERT_NO_FATAL_FAILURE(Open());
  ExpectValue(Slice(key), Slice("reinsert"));
  EXPECT_EQ(DBTestAccess::Committed(*db), 7U);
}

TEST_F(DBTest, BatchesPreserveOrderingAndEmptyBatchDoesNoIo) {
  ASSERT_NO_FATAL_FAILURE(Open());
  WriteBatch batch;
  const auto initial = Extent();
  env.file->fail_sync = true;
  EXPECT_TRUE(db->Write({true}, &batch).ok());
  EXPECT_EQ(env.file->append_calls, 0);
  EXPECT_EQ(Extent(), initial);
  EXPECT_EQ(DBTestAccess::Committed(*db), 0U);
  env.file->fail_sync = false;
  batch.Put(Slice("key"), Slice("first"));
  batch.Delete(Slice("key"));
  batch.Put(Slice("key"), Slice("last"));
  batch.Put(Slice("other"), Slice("value"));
  ASSERT_TRUE(db->Write({true}, &batch).ok());
  for (int attempt = 0; attempt < 3; ++attempt) {
    ExpectValue(Slice("key"), Slice("last"));
    ExpectValue(Slice("other"), Slice("value"));
    EXPECT_EQ(DBTestAccess::Committed(*db),
              4U + static_cast<unsigned>(attempt));
    ASSERT_TRUE(db->Put({}, Slice("counter"), Slice("next")).ok());
    db.reset();
    ASSERT_NO_FATAL_FAILURE(Open());
  }
  EXPECT_EQ(DBTestAccess::Committed(*db), 7U);
}

TEST_F(DBTest, WriteAcknowledgmentRequiresTheRequestedWalSync) {
  ASSERT_NO_FATAL_FAILURE(Open());
  ASSERT_EQ(env.file->sync_calls, 1U);  // Creation syncs the empty WAL.
  ASSERT_EQ(env.file->successful_syncs, 1U);

  ASSERT_TRUE(db->Put({}, Slice("async"), Slice("value")).ok());
  EXPECT_EQ(env.file->sync_calls, 1U);
  EXPECT_EQ(env.file->successful_syncs, 1U);

  ASSERT_TRUE(db->Put({true}, Slice("synced"), Slice("value")).ok());
  EXPECT_EQ(env.file->sync_calls, 2U);
  EXPECT_EQ(env.file->successful_syncs, 2U);
  ASSERT_EQ(DBTestAccess::Committed(*db), 2U);

  env.file->fail_sync = true;
  EXPECT_TRUE(db->Put({true}, Slice("uncertain"), Slice("value")).IsIOError());
  EXPECT_EQ(env.file->sync_calls, 3U);
  EXPECT_EQ(env.file->successful_syncs, 2U);
  EXPECT_EQ(DBTestAccess::Committed(*db), 2U);
  ExpectMissing(Slice("uncertain"));

  db.reset();
  ASSERT_NO_FATAL_FAILURE(Open());
  EXPECT_EQ(env.file->sync_calls, 1U);  // A separately opened recovery handle.
  EXPECT_EQ(env.file->successful_syncs, 1U);
  ExpectValue(Slice("async"), Slice("value"));
  ExpectValue(Slice("synced"), Slice("value"));
  ExpectValue(Slice("uncertain"), Slice("value"));
  EXPECT_EQ(DBTestAccess::Committed(*db), 3U);
}

TEST_F(DBTest, RejectsLatchedAndOversizedInputWithoutSideEffects) {
  ASSERT_NO_FATAL_FAILURE(Open());
  std::string key(kMaxUserKeySize + 1, 'x');
  WriteBatch batch;
  batch.Put(Slice("good"), Slice("value"));
  batch.Delete(Slice(key));
  EXPECT_TRUE(db->Write({}, &batch).IsInvalidArgument());
  EXPECT_TRUE(db->Delete({}, Slice(key)).IsInvalidArgument());
  std::string old = "old";
  EXPECT_TRUE(db->Get({}, Slice(key), &old).IsInvalidArgument());
  EXPECT_EQ(old, "old");
  const std::string value(kMaxMemTableValueSize + 1U, 'v');
  EXPECT_TRUE(db->Put({}, Slice("valid"), Slice(value)).IsInvalidArgument());
  EXPECT_EQ(Extent(), 0U);
  EXPECT_EQ(DBTestAccess::Committed(*db), 0U);
  ExpectMissing(Slice("good"));
  key.pop_back();
  ASSERT_TRUE(db->Put({}, Slice(key), Slice("boundary")).ok());
  ExpectValue(Slice(key), Slice("boundary"));
}

TEST(DBPosixTest, DatabaseOwnershipConflictsAcrossIndependentProcesses) {
  test::TempDir directory;
  ASSERT_FALSE(directory.path().empty());
  auto path = directory.path() + "/db";
  std::unique_ptr<DB> db;
  const auto open = DBTestAccess::OpenM1({}, path, &db);
  if (open.IsNotSupported()) {
    // The strict sync policy must reject creation when the filesystem cannot
    // support strong sync. Lower-level POSIX lock tests still run there.
    ASSERT_EQ(db, nullptr);
    GTEST_SKIP() << open.ToString();
  }
  ASSERT_TRUE(open.ok()) << open.ToString();
  ASSERT_TRUE(db->Put({true}, Slice("durable"), Slice("value")).ok());
  const auto probe = [&](int expected) {
    std::string program = LSMKV_LOCK_PROBE;
    char flag[] = "--db";
    std::array<char*, 4> args{program.data(), flag, path.data(), nullptr};
    pid_t child;
    ASSERT_EQ(::posix_spawn(&child, program.c_str(), nullptr, nullptr,
                            args.data(), environ),
              0);
    int status = 0;
    ASSERT_EQ(posix::RetryOnEintr([&] { return ::waitpid(child, &status, 0); }),
              child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), expected);
  };
  probe(10);
  db.reset();
  probe(0);
  ASSERT_TRUE(DBTestAccess::OpenM1({}, path, &db).ok());
  std::string value;
  ASSERT_TRUE(db->Get({}, Slice("durable"), &value).ok());
  EXPECT_EQ(value, "value");
}

TEST_F(DBTest, InitializationFailuresPreserveNamesAndReleaseLocks) {
  for (const auto fault :
       {FaultEnv::Fault::kMkdir, FaultEnv::Fault::kLock,
        FaultEnv::Fault::kOpenWal, FaultEnv::Fault::kFileSync,
        FaultEnv::Fault::kDirSync, FaultEnv::Fault::kParentSync}) {
    SCOPED_TRACE(static_cast<int>(fault));
    FaultEnv isolated;
    isolated.fault = fault;
    EXPECT_TRUE(
        DBTestAccess::OpenM1(isolated.Config(), "/db", &db).IsIOError());
    EXPECT_EQ(db, nullptr);
    isolated.fault = FaultEnv::Fault::kNone;
    std::vector<std::string> names;
    if (fault == FaultEnv::Fault::kMkdir) {
      EXPECT_TRUE(isolated.GetChildren("/db", names).IsNotFound());
    } else {
      ASSERT_TRUE(isolated.GetChildren("/db", names).ok());
      if (fault == FaultEnv::Fault::kLock) {
        EXPECT_TRUE(names.empty());
      } else if (fault == FaultEnv::Fault::kOpenWal) {
        EXPECT_EQ(names, (std::vector<std::string>{"LOCK"}));
        EXPECT_TRUE(
            DBTestAccess::OpenM1(isolated.Config(), "/db", &db).IsCorruption());
        std::unique_ptr<FileLock> released;
        EXPECT_TRUE(isolated.LockFile("/db/LOCK", released, nullptr).ok());
        continue;
      } else {
        EXPECT_EQ(names, (std::vector<std::string>{"000001.log", "LOCK"}));
      }
    }
    ASSERT_TRUE(DBTestAccess::OpenM1(isolated.Config(), "/db", &db).ok());
    db.reset();
  }
}

TEST_F(DBTest, ReadOnlyRecoveryFailurePreservesFileAndOutput) {
  ASSERT_NO_FATAL_FAILURE(Open());
  ASSERT_NO_FATAL_FAILURE(Put("key", "valid"));
  ASSERT_NO_FATAL_FAILURE(Put("second", "also valid"));
  std::string valid;
  ASSERT_NO_FATAL_FAILURE(ReadWal(valid));
  db.reset();
  AppendRaw(Slice("abc", 3));
  std::string torn;
  ASSERT_NO_FATAL_FAILURE(ReadWal(torn));
  ASSERT_EQ(torn, valid + "abc");
  std::string actual;
  auto options = env.Config();
  options.paranoid_checks = true;
  EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsCorruption());
  EXPECT_EQ(db, nullptr);
  ASSERT_NO_FATAL_FAILURE(ReadWal(actual));
  EXPECT_EQ(actual, torn);
  options.paranoid_checks = false;
  for (const auto fault :
       {FaultEnv::Fault::kRead, FaultEnv::Fault::kTruncate}) {
    env.fault = fault;
    EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsIOError());
    EXPECT_EQ(db, nullptr);
    ASSERT_NO_FATAL_FAILURE(ReadWal(actual));
    EXPECT_EQ(actual, torn);
  }
  env.fault = FaultEnv::Fault::kNone;
  DBHooks hooks;
  std::size_t batches = 0;
  hooks.context = &batches;
  hooks.fail_preparation = [](void* context, MemTable::PrepareStage stage,
                              std::size_t) noexcept {
    return stage == MemTable::PrepareStage::kBookkeeping &&
           ++*static_cast<std::size_t*>(context) == 2;
  };
  EXPECT_TRUE(
      DBTestAccess::OpenM1(options, "/db", &db, &hooks).IsResourceExhausted());
  EXPECT_EQ(db, nullptr);
  ASSERT_NO_FATAL_FAILURE(ReadWal(actual));
  EXPECT_EQ(actual, torn);
  env.fault = FaultEnv::Fault::kFileSync;
  EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsIOError());
  EXPECT_EQ(db, nullptr);
  ASSERT_NO_FATAL_FAILURE(ReadWal(actual));
  EXPECT_EQ(actual, valid);
  env.fault = FaultEnv::Fault::kOpenWal;
  EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsIOError());
  ASSERT_NO_FATAL_FAILURE(ReadWal(actual));
  EXPECT_EQ(actual, valid);
  env.fault = FaultEnv::Fault::kNone;
  ASSERT_NO_FATAL_FAILURE(Open());
  ASSERT_NO_FATAL_FAILURE(ReadWal(actual));
  EXPECT_EQ(actual, valid);
  ExpectValue(Slice("key"), Slice("valid"));
  ASSERT_NO_FATAL_FAILURE(Put("new", "after repair"));
  db.reset();
  ASSERT_NO_FATAL_FAILURE(Open());
  ExpectValue(Slice("new"), Slice("after repair"));
}

TEST_F(DBTest, NormalRepairPreservesExactValidPrefix) {
  ASSERT_NO_FATAL_FAILURE(Open());
  ASSERT_NO_FATAL_FAILURE(Put("key", "valid"));
  std::string prefix;
  ASSERT_NO_FATAL_FAILURE(ReadWal(prefix));
  db.reset();
  AppendRaw(Slice("abc", 3));

  ASSERT_NO_FATAL_FAILURE(Open());
  std::string after;
  ASSERT_NO_FATAL_FAILURE(ReadWal(after));
  EXPECT_EQ(after, prefix);
  EXPECT_EQ(DBTestAccess::Committed(*db), 1U);
  ExpectValue(Slice("key"), Slice("valid"));
  ASSERT_TRUE(db->Put({true}, Slice("next"), Slice("appended")).ok());
  db.reset();

  auto options = env.Config();
  options.paranoid_checks = true;
  ASSERT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).ok());
  ExpectValue(Slice("key"), Slice("valid"));
  ExpectValue(Slice("next"), Slice("appended"));
  EXPECT_EQ(DBTestAccess::Committed(*db), 2U);
}

TEST(DBRecoveryTest, RejectsCompleteCorruptionWithoutReturningPartialState) {
  for (int mode = 0; mode < 5; ++mode) {
    SCOPED_TRACE(mode);
    FaultEnv env;
    std::unique_ptr<DB> db;
    ASSERT_TRUE(DBTestAccess::OpenM1(env.Config(), "/db", &db).ok());
    ASSERT_TRUE(db->Put({}, Slice("valid"), Slice("first")).ok());
    db.reset();
    std::unique_ptr<WritableFile> file;
    ASSERT_TRUE(env.storage
                    ->NewWritableFile("/db/000001.log",
                                      WriteMode::kAppendExisting, file)
                    .ok());
    if (mode == 0 || mode == 4) {
      auto header = wal::MakeHeader(wal::RecordType::kFull, Slice("x"));
      ASSERT_TRUE(file->Append(Slice(header.data(), header.size())).ok());
      ASSERT_TRUE(file->Append(Slice("y")).ok());
      if (mode == 4) {
        const auto valid_after =
            test::BatchBytes(3, Slice("valid-after-corruption"));
        const auto following =
            wal::MakeHeader(wal::RecordType::kFull, Slice(valid_after));
        ASSERT_TRUE(
            file->Append(Slice(following.data(), following.size())).ok());
        ASSERT_TRUE(file->Append(Slice(valid_after)).ok());
      }
    } else {
      std::unique_ptr<wal::LogWriter> writer;
      ASSERT_TRUE(wal::LogWriter::OpenExisting(std::move(file), writer).ok());
      const std::string logical =
          mode == 1
              ? "malformed"
              : test::BatchBytes(mode == 2 ? 3U : 1U, Slice("gap or overlap"));
      ASSERT_TRUE(writer->Append(Slice(logical)).ok());
      ASSERT_TRUE(writer->Close().ok());
    }
    file.reset();
    ASSERT_TRUE(DBTestAccess::OpenM1(env.Config(), "/other", &db).ok());
    const auto* old = db.get();
    std::string invalid_wal;
    ASSERT_TRUE(
        test::ReadFixtureBytes(env, "/db/000001.log", 4096, invalid_wal).ok());
    for (const bool paranoid : {false, true}) {
      auto options = env.Config();
      options.paranoid_checks = paranoid;
      EXPECT_TRUE(DBTestAccess::OpenM1(options, "/db", &db).IsCorruption());
      EXPECT_EQ(db.get(), old);
      std::string after;
      ASSERT_TRUE(
          test::ReadFixtureBytes(env, "/db/000001.log", 4096, after).ok());
      EXPECT_EQ(after, invalid_wal);
    }
    std::unique_ptr<FileLock> available;
    EXPECT_TRUE(env.LockFile("/db/LOCK", available, nullptr).ok());
  }
}

TEST_F(DBTest, PreparationFailuresLeaveNoRecordOrSequenceAndPermitRetry) {
  ASSERT_NO_FATAL_FAILURE(Open());
  ASSERT_NO_FATAL_FAILURE(Put("old", "visible"));
  const auto start = Extent();
  WriteBatch batch;
  batch.Put(Slice("key"), Slice("one"));
  batch.Delete(Slice("key"));
  batch.Put(Slice("key"), Slice("three"));
  for (int mode = 0; mode < 4; ++mode) {
    SCOPED_TRACE(mode);
    DBHooks hooks;
    hooks.context = &mode;
    hooks.fail_encode = mode == 0;
    hooks.fail_preparation = [](void* ctx, MemTable::PrepareStage stage,
                                std::size_t index) noexcept {
      const int selected = *static_cast<int*>(ctx);
      return (selected == 1 && stage == MemTable::PrepareStage::kBookkeeping) ||
             (selected == 2 && stage == MemTable::PrepareStage::kRecord &&
              index == 2) ||
             (selected == 3 && stage == MemTable::PrepareStage::kNode &&
              index == 2);
    };
    DBTestAccess::SetHooks(*db, hooks);
    EXPECT_TRUE(db->Write({}, &batch).IsResourceExhausted());
    EXPECT_EQ(DBTestAccess::Committed(*db), 1U);
    EXPECT_EQ(Extent(), start);
    ExpectMissing(Slice("key"));
    ExpectValue(Slice("old"), Slice("visible"));
  }
  DBTestAccess::SetHooks(*db, {});
  ASSERT_TRUE(db->Write({}, &batch).ok());
  EXPECT_EQ(DBTestAccess::Committed(*db), 4U);
  ExpectValue(Slice("key"), Slice("three"));
}

TEST(DBFailureTest, UncertainWritesPoisonAndMayReplayCompleteBatch) {
  for (int mode = 0; mode < 4; ++mode) {
    SCOPED_TRACE(mode);
    FaultEnv env;
    std::unique_ptr<DB> db;
    ASSERT_TRUE(DBTestAccess::OpenM1(env.Config(), "/db", &db).ok());
    ASSERT_TRUE(db->Put({}, Slice("old"), Slice("visible")).ok());
    env.file->fail_append_call = env.file->append_calls + (mode != 0 ? 1 : 0);
    env.file->prefix = mode == 1 ? 3U : (mode == 2 ? 256U : 0U);
    if (mode == 3) {
      env.file->fail_append_call = -1;
      env.file->fail_sync = true;
    }
    EXPECT_TRUE(db->Put({true}, Slice("new"), Slice("uncertain")).IsIOError());
    EXPECT_EQ(DBTestAccess::Committed(*db), 1U);
    std::string output;
    EXPECT_TRUE(db->Get({}, Slice("new"), &output).IsNotFound());
    ASSERT_TRUE(db->Get({}, Slice("old"), &output).ok());
    EXPECT_EQ(output, "visible");
    EXPECT_TRUE(db->Put({}, Slice("never"), Slice("later")).IsIOError());
    WriteBatch empty;
    EXPECT_TRUE(db->Write({}, &empty).IsIOError());
    db.reset();
    ASSERT_TRUE(DBTestAccess::OpenM1(env.Config(), "/db", &db).ok());
    EXPECT_TRUE(db->Get({}, Slice("never"), &output).IsNotFound());
    const auto recovered = db->Get({}, Slice("new"), &output);
    if (mode >= 2) {
      EXPECT_TRUE(recovered.ok());
      EXPECT_EQ(output, "uncertain");
    } else {
      EXPECT_TRUE(recovered.IsNotFound());
    }
    EXPECT_EQ(DBTestAccess::Committed(*db), mode >= 2 ? 2U : 1U);
    EXPECT_TRUE(db->Put({}, Slice("next"), Slice("safe")).ok());
  }
}

struct PublicationGate {
  std::atomic<unsigned> reached{0};
  std::atomic<unsigned> resume{0};

  static void Observe(void* context, DBHooks::Stage stage,
                      std::size_t linked) noexcept {
    auto& gate = *static_cast<PublicationGate*>(context);
    unsigned phase = 0;
    switch (stage) {
      case DBHooks::Stage::kAfterSync:
      case DBHooks::Stage::kAfterCommit:
        return;
      case DBHooks::Stage::kBeforePrepare:
        phase = 1;
        break;
      case DBHooks::Stage::kBeforeAppend:
        phase = 2;
        break;
      case DBHooks::Stage::kBeforeSync:
        phase = 3;
        break;
      case DBHooks::Stage::kLinked:
        phase = 3 + static_cast<unsigned>(linked);
        break;
      case DBHooks::Stage::kBeforeCommit:
        phase = 7;
        break;
    }
    gate.reached.store(phase, std::memory_order_release);
    while (gate.resume.load(std::memory_order_acquire) < phase) {
      std::this_thread::yield();
    }
  }
};

TEST_F(DBTest, CapturedWatermarkHidesEachPartialPublication) {
  ASSERT_NO_FATAL_FAILURE(Open());
  ASSERT_NO_FATAL_FAILURE(Put("overwrite", "old"));
  const auto previous = DBTestAccess::Committed(*db);
  WriteBatch batch;
  batch.Put(Slice("overwrite"), Slice("new"));
  batch.Put(Slice("insert"), Slice("new"));
  batch.Delete(Slice("overwrite"));

  PublicationGate gate;
  DBHooks hooks;
  hooks.context = &gate;
  hooks.observe = PublicationGate::Observe;
  DBTestAccess::SetHooks(*db, hooks);
  Status written;
  std::thread writer([&] {
    written = db->Write({true}, &batch);
    gate.reached.store(8, std::memory_order_release);
  });
  for (unsigned phase = 1; phase <= 7; ++phase) {
    unsigned reached;
    while ((reached = gate.reached.load(std::memory_order_acquire)) < phase) {
      std::this_thread::yield();
    }
    EXPECT_EQ(reached, phase);
    if (reached != phase) break;
    const auto captured = DBTestAccess::Committed(*db);
    EXPECT_EQ(captured, previous);
    std::string result;
    EXPECT_TRUE(
        DBTestAccess::GetAt(*db, Slice("overwrite"), captured, result).ok());
    EXPECT_EQ(result, "old");
    EXPECT_TRUE(DBTestAccess::GetAt(*db, Slice("insert"), captured, result)
                    .IsNotFound());

    // Inspect linked nodes at alternate internal test sequences while the
    // writer is parked. This proves the gates observe partial physical state.
    if (phase >= 4 && phase <= 5) {
      EXPECT_TRUE(
          DBTestAccess::GetAt(*db, Slice("overwrite"), previous + 3, result)
              .ok());
      EXPECT_EQ(result, "new");
    }
    if (phase == 4) {
      EXPECT_TRUE(
          DBTestAccess::GetAt(*db, Slice("insert"), previous + 3, result)
              .IsNotFound());
    }
    gate.resume.store(phase, std::memory_order_release);
  }
  gate.resume.store(8, std::memory_order_release);
  writer.join();
  DBTestAccess::SetHooks(*db, {});
  ASSERT_TRUE(written.ok()) << written.ToString();
  const auto captured = DBTestAccess::Committed(*db);
  EXPECT_EQ(captured, previous + 3);
  std::string result;
  EXPECT_TRUE(DBTestAccess::GetAt(*db, Slice("overwrite"), captured, result)
                  .IsNotFound());
  EXPECT_TRUE(DBTestAccess::GetAt(*db, Slice("insert"), captured, result).ok());
  EXPECT_EQ(result, "new");
  EXPECT_TRUE(
      DBTestAccess::GetAt(*db, Slice("overwrite"), previous, result).ok());
  EXPECT_EQ(result, "old");
}

TEST_F(DBTest, ConcurrentWritersReadersAndRecoveryMatchExpectedOperations) {
  constexpr unsigned kSeed = 0x1a5c37U;
  constexpr std::size_t kWriters = 4;
  constexpr std::size_t kReaders = 3;
  constexpr std::size_t kRounds = 100;
  SCOPED_TRACE(kSeed);
  ASSERT_NO_FATAL_FAILURE(Open());
  ASSERT_NO_FATAL_FAILURE(Put("stable", "unchanged"));
  ASSERT_NO_FATAL_FAILURE(Put("absent-after-delete", "old"));
  ASSERT_TRUE(db->Delete({}, Slice("absent-after-delete")).ok());

  std::array<std::array<std::string, kRounds>, kWriters> keys;
  std::array<std::array<std::string, kRounds>, kWriters> values;
  std::mt19937 random(kSeed);
  for (std::size_t t = 0; t < kWriters; ++t) {
    for (std::size_t n = 0; n < kRounds; ++n) {
      keys[t][n] = std::to_string(t) + "/" + std::to_string(n);
      auto& value = values[t][n];
      for (int i = 0; i < 20; ++i) {
        value.push_back(static_cast<char>(random() & 0xffU));
      }
    }
  }

  std::atomic<std::size_t> ready{0};
  std::atomic<std::size_t> writers_done{0};
  std::atomic<std::size_t> saw_midpoint{0};
  std::atomic<bool> start{false};
  std::atomic<bool> bad{false};
  std::vector<std::thread> threads;
  threads.reserve(kWriters + kReaders);
  const auto enter = [&] {
    ready.fetch_add(1, std::memory_order_release);
    while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
  };
  for (std::size_t t = 0; t < kWriters; ++t) {
    threads.emplace_back([&, t] {
      enter();
      for (std::size_t n = 0; n < kRounds; ++n) {
        const auto key = Slice(keys[t][n]);
        const auto value = Slice(values[t][n]);
        auto status = db->Put({}, key, value);
        if (status.ok()) status = db->Delete({}, key);
        if (status.ok()) {
          WriteBatch batch;
          batch.Put(key, value);
          batch.Put(Slice("hot"), value);
          batch.Put(Slice("hot-mirror"), value);
          status = db->Write({}, &batch);
        }
        if (!status.ok()) bad.store(true, std::memory_order_relaxed);
        if (n == kRounds / 2) {
          while (saw_midpoint.load(std::memory_order_acquire) < kReaders) {
            std::this_thread::yield();
          }
        }
      }
      writers_done.fetch_add(1, std::memory_order_release);
    });
  }
  for (std::size_t t = 0; t < kReaders; ++t) {
    threads.emplace_back([&] {
      enter();
      bool midpoint = false;
      do {
        std::string a;
        std::string b;
        const auto seq = DBTestAccess::Committed(*db);
        const auto first = DBTestAccess::GetAt(*db, Slice("hot"), seq, a);
        const auto second =
            DBTestAccess::GetAt(*db, Slice("hot-mirror"), seq, b);
        if (first.ok() != second.ok() || a != b ||
            (!first.ok() && (!first.IsNotFound() || !second.IsNotFound()))) {
          bad.store(true, std::memory_order_relaxed);
        }
        if (!db->Get({}, Slice("stable"), &a).ok() || a != "unchanged" ||
            !db->Get({}, Slice("absent-after-delete"), &a).IsNotFound()) {
          bad.store(true, std::memory_order_relaxed);
        }
        if (!midpoint && (seq > 3 || bad.load(std::memory_order_relaxed))) {
          midpoint = true;
          saw_midpoint.fetch_add(1, std::memory_order_release);
        }
      } while (writers_done.load(std::memory_order_acquire) != kWriters);
    });
  }
  while (ready.load(std::memory_order_acquire) != kWriters + kReaders) {
    std::this_thread::yield();
  }
  start.store(true, std::memory_order_release);
  for (auto& thread : threads) thread.join();
  EXPECT_FALSE(bad.load());
  EXPECT_EQ(saw_midpoint.load(), kReaders);

  using Reference = std::array<std::size_t, kWriters>;
  Reference progress{};
  std::string hot;
  std::unique_ptr<RandomAccessFile> log;
  ASSERT_TRUE(env.NewRandomAccessFile("/db/000001.log", log).ok());
  wal::RecoveryReport report;
  const auto consume = [&](const DecodedBatch& decoded) {
    if (decoded.last_sequence() <= 3) return Status::OK();
    auto cursor = decoded.Operations();
    BatchOperation op{};
    if (!cursor.Next(op)) return Status::Corruption();
    const auto found =
        std::find_if(keys.begin(), keys.end(), [&](const auto& per_writer) {
          const auto t = static_cast<std::size_t>(&per_writer - keys.data());
          const auto n = progress[t] / 3;
          return n < kRounds && Slice(per_writer[n]) == op.key;
        });
    if (found == keys.end())
      return Status::Corruption("unexpected serialized key");
    const auto t = static_cast<std::size_t>(found - keys.begin());
    const auto n = progress[t] / 3;
    const auto stage = progress[t]++ % 3;
    const auto expected = Slice(values[t][n]);
    EXPECT_EQ(op.type,
              stage == 1 ? ValueType::kTypeDeletion : ValueType::kTypeValue);
    EXPECT_EQ(op.value, stage == 1 ? Slice() : expected);
    EXPECT_EQ(decoded.count(), stage == 2 ? 3U : 1U);
    if (stage == 2) {
      for (const auto* name : {"hot", "hot-mirror"}) {
        if (!cursor.Next(op)) return Status::Corruption();
        EXPECT_EQ(op.key, Slice(name));
        EXPECT_EQ(op.value, expected);
      }
      hot = expected.ToString();
    }
    return Status::OK();
  };
  ASSERT_TRUE(wal::InspectLog(*log, {true}, report, consume).ok());
  EXPECT_EQ(report.last_sequence, 3U + kWriters * kRounds * 5U);
  EXPECT_EQ(DBTestAccess::Committed(*db), report.last_sequence);
  for (const auto count : progress) EXPECT_EQ(count, 3U * kRounds);
  log.reset();
  db.reset();
  ASSERT_NO_FATAL_FAILURE(Open());
  EXPECT_EQ(DBTestAccess::Committed(*db), report.last_sequence);
  ExpectValue(Slice("hot"), Slice(hot));
  ExpectValue(Slice("hot-mirror"), Slice(hot));
  for (std::size_t t = 0; t < kWriters; ++t) {
    for (std::size_t n = 0; n < kRounds; ++n) {
      ExpectValue(Slice(keys[t][n]), Slice(values[t][n]));
    }
  }
}

TEST_F(DBTest, LargeBatchRetainsValuesAcrossReopen) {
  ASSERT_NO_FATAL_FAILURE(Open());
  constexpr std::size_t kCount = 2000;
  const std::string payload(2048, '\xff');
  WriteBatch batch;
  for (std::size_t i = 0; i < kCount; ++i) {
    const auto key = std::to_string(i);
    batch.Put(Slice(key), Slice(payload));
  }
  ASSERT_TRUE(db->Write({true}, &batch).ok());
  db.reset();
  ASSERT_NO_FATAL_FAILURE(Open());
  EXPECT_EQ(DBTestAccess::Committed(*db), kCount);
  for (std::size_t i = 0; i < kCount; ++i) {
    const auto key = std::to_string(i);
    ExpectValue(Slice(key), Slice(payload));
  }
}

}  // namespace
}  // namespace lsmkv
