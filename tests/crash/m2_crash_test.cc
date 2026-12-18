#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "../support/read_fixture.h"
#include "crash_child.h"
#include "db/db_impl.h"
#include "m2_fixture.h"
#include "metadata/publisher.h"

namespace lsmkv::test::crash {
namespace {

struct Cut {
  std::string mode, operation, file, side;
  unsigned occurrence;
  unsigned sequence;
  // The authority fields are independent of the recovery result.
  unsigned active = 1, sealed = 0, flushed = 0, tables = 0;
};

std::string Command(const Cut& cut) {
  return cut.mode + ":" + cut.operation + ":" + cut.file + ":" +
         std::to_string(cut.occurrence) + ":" + cut.side;
}

std::vector<Cut> Cuts() {
  std::vector<Cut> cuts;
  const auto pair = [&](Cut cut) {
    cut.side = "before";
    cuts.push_back(cut);
    cut.side = "after";
    cuts.push_back(cut);
  };
  const auto root = [&](const char* mode, unsigned edit, unsigned sequence,
                        unsigned old_active, unsigned old_sealed,
                        unsigned new_active, unsigned new_sealed,
                        unsigned flushed, unsigned tables, unsigned dir) {
    for (const auto* file : {"CURRENT.tmp", "CURRENT.guard.tmp"}) {
      const bool guard = std::string_view(file) == "CURRENT.guard.tmp";
      for (const auto* operation :
           {"create", "append", "sync", "close", "rename"}) {
        Cut cut{mode,
                operation,
                file,
                "before",
                edit,
                sequence,
                guard ? new_active : old_active,
                guard ? new_sealed : old_sealed,
                guard ? flushed : 0,
                guard ? tables : 0};
        cuts.push_back(cut);
        cut.side = "after";
        if (std::string_view(operation) == "rename") {
          cut.active = new_active;
          cut.sealed = new_sealed;
          cut.flushed = flushed;
          cut.tables = tables;
        }
        cuts.push_back(cut);
      }
    }
    pair({mode,
          "dir",
          "db",
          {},
          dir,
          sequence,
          new_active,
          new_sealed,
          flushed,
          tables});
    pair({mode,
          "dir",
          "db",
          {},
          dir + 1,
          sequence,
          new_active,
          new_sealed,
          flushed,
          tables});
  };

  cuts.push_back({"write", "prepared", "*", "stage", 1, 4});
  for (unsigned append : {1U, 2U, 4U}) {
    cuts.push_back({"write", "append", "000001.log", "prefix", append, 4});
  }
  pair({"write", "append", "000001.log", {}, 1, 4});
  pair({"write", "sync", "000001.log", {}, 1, 6});
  root("write", 1, 6, 1, 0, 1, 0, 0, 0, 1);
  cuts.push_back({"write", "linked", "*", "stage", 1, 6});
  cuts.push_back({"write", "commit", "*", "stage", 1, 6});
  cuts.push_back({"write", "ack", "*", "stage", 1, 6});
  cuts.push_back({"async", "ack", "*", "stage", 1, 6});
  cuts.push_back({"async", "append", "000001.log", "prefix", 2, 4});

  // The triggering sync is first on the old WAL. Its root pair consumes
  // directory barriers 1 and 2. Rotation names WAL3 at barrier 3.
  pair({"flush", "sync", "000001.log", {}, 2, 2});
  pair({"flush", "close", "000001.log", {}, 1, 2});
  pair({"flush", "create", "000003.log", {}, 1, 2});
  pair({"flush", "sync", "000003.log", {}, 1, 2});
  pair({"flush", "dir", "db", {}, 3, 2});
  pair({"flush", "append", "MANIFEST-000002", {}, 1, 2});
  pair({"flush", "sync", "MANIFEST-000002", {}, 1, 2});
  pair({"flush", "close", "MANIFEST-000002", {}, 1, 2});
  root("flush", 2, 2, 1, 0, 3, 1, 0, 0, 4);
  cuts.push_back({"flush", "rotated", "*", "stage", 1, 2, 3, 1});
  cuts.push_back({"flush", "beforebuild", "*", "stage", 1, 2, 3, 1});
  for (const auto* op : {"create", "append", "sync", "close", "rename"})
    pair({"flush", op, "000004.sst.tmp", {}, 1, 2, 3, 1});
  cuts.push_back({"flush", "beforeinstall", "*", "stage", 1, 2, 3, 1});
  pair({"flush", "dir", "db", {}, 6, 2, 3, 1});
  for (auto call : {3U, 5U, 7U})
    pair({"flush", "append", "MANIFEST-000002", {}, call, 2, 3, 1});
  pair({"flush", "sync", "MANIFEST-000002", {}, 2, 2, 3, 1});
  pair({"flush", "close", "MANIFEST-000002", {}, 2, 2, 3, 1});
  root("flush", 3, 2, 3, 1, 3, 0, 2, 1, 7);
  cuts.push_back({"flush", "installed", "*", "stage", 1, 2, 3, 0, 2, 1});
  pair({"flush", "unlink", "000001.log", {}, 1, 2, 3, 0, 2, 1});
  pair({"flush", "dir", "db", {}, 9, 2, 3, 0, 2, 1});

  for (auto file : {"000004.sst.tmp", "000005.sst.tmp"})
    for (const auto* op : {"append", "sync", "rename"})
      pair({"wide", op, file, {}, 1, 5, 3, 1});
  pair({"wide", "rename", "CURRENT.guard.tmp", {}, 2, 5, 3, 0, 5, 2});
  pair({"wide", "unlink", "000001.log", {}, 1, 5, 3, 0, 5, 2});
  return cuts;
}

void Verify(const Child& fixture_owner, unsigned expected, bool wide = false,
            bool paranoid = false) {
  Child child("fresh verifier", fixture_owner);
  const auto command = std::string(wide ? "verifywide" : "verify") +
                       ":_:_:" + std::to_string(expected) +
                       (paranoid ? ":strict" : ":normal");
  child.Start(LSMKV_M2_CRASH_WORKER, command);
  Message result{};
  ASSERT_EQ(child.Receive(result, std::chrono::seconds(40)), 0)
      << "verifier failed";
  EXPECT_EQ(result,
            MakeMessage(Event::kReady, static_cast<std::uint8_t>(expected)));
  int status = 0;
  ASSERT_EQ(child.WaitForExit(status), 0);
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 0);
}

unsigned Crash(Child& child, const Cut& cut) {
  child.Start(LSMKV_M2_CRASH_WORKER, Command(cut));
  unsigned last_ack = 0;
  const bool startup = cut.mode == "adopt" || cut.mode == "recover";
  bool ready = false;
  for (unsigned count = 0; count < 9; ++count) {
    Message event{};
    const auto error = child.Receive(event, std::chrono::seconds(40));
    if (error != 0) {
      ADD_FAILURE() << "checkpoint not reached " << Command(cut)
                    << " error=" << error;
      return 0;
    }
    if (event == MakeMessage(Event::kParked,
                             static_cast<std::uint8_t>(cut.occurrence))) {
      EXPECT_EQ(ready, !startup);
      int status = 0;
      EXPECT_EQ(child.KillAndWait(status), 0);
      EXPECT_TRUE(WIFSIGNALED(status));
      if (WIFSIGNALED(status)) {
        EXPECT_EQ(WTERMSIG(status), SIGKILL);
      }
      return last_ack;
    }
    if (event == MakeMessage(Event::kReady, 0)) {
      EXPECT_FALSE(ready);
      ready = true;
    } else {
      ++last_ack;
      EXPECT_EQ(event,
                MakeMessage(Event::kAck, static_cast<std::uint8_t>(last_ack)));
    }
  }
  ADD_FAILURE() << "missing checkpoint " << Command(cut);
  return 0;
}

pid_t ReapWithoutStatus(pid_t pid, int* status, int options) {
  const auto result = ::waitpid(pid, status, options);
  if (result != pid) return result;
  // Collect the real child before simulating a lost exit status.
  errno = ECHILD;
  return -1;
}

TEST(CrashChildTest, SharedFixtureSurvivesUnconfirmedReap) {
  for (const bool lose_status : {false, true}) {
    SCOPED_TRACE(lose_status);
    auto owner = std::make_unique<Child>("fixture owner");
    const std::filesystem::path database(owner->database());
    ASSERT_TRUE(m2fixture::Legacy(database.string()).ok());
    auto child = std::make_unique<Child>(
        "shared worker", *owner, lose_status ? ReapWithoutStatus : ::waitpid);
    child->Start(LSMKV_M2_CRASH_WORKER, "adopt:lock:*:1:after");
    Message event{};
    EXPECT_EQ(child->Receive(event), 0);
    EXPECT_EQ(event, MakeMessage(Event::kParked, 1));
    owner.reset();
    EXPECT_TRUE(std::filesystem::exists(database / "000001.log"));

    ::testing::TestPartResultArray failures;
    {
      using Reporter = ::testing::ScopedFakeTestPartResultReporter;
      Reporter reporter(Reporter::INTERCEPT_ONLY_CURRENT_THREAD, &failures);
      child.reset();
    }
    EXPECT_EQ(failures.size(), lose_status ? 1 : 0);
    if (failures.size() != 0) {
      const auto& failure = failures.GetTestPartResult(0);
      EXPECT_TRUE(failure.nonfatally_failed());
      const std::string message = failure.message();
      EXPECT_NE(message.find("reap worker (fixture retained)"),
                std::string::npos);
      EXPECT_NE(message.find(database.string()), std::string::npos);
    }
    EXPECT_EQ(std::filesystem::exists(database / "000001.log"), lose_status);
    EXPECT_EQ(std::filesystem::exists(database.parent_path()), lose_status);
    std::error_code cleanup;
    std::filesystem::remove_all(database.parent_path(), cleanup);
    EXPECT_FALSE(cleanup) << cleanup.message();
  }
}

void Inspect(const std::string& dir, const Cut& cut) {
  metadata::Authority authority;
  auto& env = *Env::Default();
  const auto status = metadata::ReadAuthority(env, dir, authority);
  ASSERT_TRUE(status.ok()) << status.ToString();
  ASSERT_TRUE(authority.version);
  EXPECT_EQ(authority.version->active, cut.active);
  EXPECT_EQ(authority.version->sealed, cut.sealed);
  EXPECT_EQ(authority.version->flushed, cut.flushed);
  EXPECT_EQ(authority.version->tables.size(), cut.tables);
  EXPECT_GE(cut.sequence, authority.root.durable);
  EXPECT_TRUE(std::filesystem::exists(dir + "/LOCK"));
  EXPECT_TRUE(std::filesystem::exists(
      dir + (cut.active == 1 ? "/000001.log" : "/000003.log")));
  if (cut.sealed != 0) {
    EXPECT_TRUE(std::filesystem::exists(dir + "/000001.log"));
  }
  for (const auto& table : authority.version->tables) {
    std::string name;
    ASSERT_TRUE(
        metadata::FileName(metadata::FileKind::kTable, table.file, name).ok());
    EXPECT_EQ(std::filesystem::file_size(dir + "/" + name), table.size);
  }
  if (authority.state == metadata::RootState::kPending && cut.flushed != 0) {
    EXPECT_TRUE(std::filesystem::exists(dir + "/000001.log"));
  }
}

metadata::FileId HighestNumber(const std::string& dir) {
  metadata::FileId highest = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    metadata::NumberedFile parsed{};
    if (metadata::ParseName(entry.path().filename().string(), parsed)) {
      highest = std::max(highest, parsed.id);
    }
  }
  return highest;
}

class M2ProcessTest : public ::testing::TestWithParam<Cut> {};
TEST_P(M2ProcessTest, ReopensExactPrefixAndInventory) {
  const auto cut = GetParam();
  SCOPED_TRACE(Command(cut));
  Child child("private crash");
  const auto& dir = child.database();
  const auto acked = Crash(child, cut);
  ASSERT_FALSE(HasFailure());
  if (cut.mode == "write" || cut.mode == "async") {
    EXPECT_GE(acked, 2U);
    EXPECT_GE(cut.sequence, acked * 2);
    if (cut.operation == "ack") {
      EXPECT_EQ(acked, 3U);
    }
  }
  Inspect(dir, cut);
  ASSERT_FALSE(HasFailure());
  const auto observed_id = HighestNumber(dir);
  Verify(child, cut.sequence, cut.mode == "wide");
  ASSERT_FALSE(HasFailure());
  Inspect(dir, cut);
  metadata::Authority settled;
  ASSERT_TRUE(metadata::ReadAuthority(*Env::Default(), dir, settled).ok());
  ASSERT_TRUE(settled.version);
  EXPECT_EQ(settled.state, metadata::RootState::kSettled);
  EXPECT_EQ(settled.root.durable, cut.sequence);
  EXPECT_GT(settled.version->next, observed_id);
}

std::string CutName(const ::testing::TestParamInfo<Cut>& scenario) {
  return scenario.param.mode + "_" + scenario.param.operation + "_" +
         std::to_string(scenario.index);
}

INSTANTIATE_TEST_SUITE_P(Boundaries, M2ProcessTest, ::testing::ValuesIn(Cuts()),
                         CutName);

std::string Bytes(const std::string& file) {
  std::string out;
  const auto status = ReadFixtureBytes(*Env::Default(), file, 1U << 20, out);
  EXPECT_TRUE(status.ok()) << status.ToString();
  return out;
}

TEST(M2RecoveryProcessTest, RepeatedRepairThenRefresh) {
  Child writer("initial async tear");
  const auto& dir = writer.database();
  const Cut torn{"async", "append", "000001.log", "prefix", 2, 4};
  EXPECT_EQ(Crash(writer, torn), 2U);
  ASSERT_FALSE(HasFailure());
  const auto interrupted = Bytes(dir + "/000001.log");
  Child repair("repair interruption", writer);
  Crash(repair, {"recover", "truncate", "000001.log", "after", 1, 4});
  ASSERT_FALSE(HasFailure());
  const auto prefix = Bytes(dir + "/000001.log");
  EXPECT_LT(prefix.size(), interrupted.size());
  EXPECT_EQ(interrupted.substr(0, prefix.size()), prefix);
  Child refresh("refresh interruption", writer);
  Crash(refresh, {"recover", "rename", "CURRENT.tmp", "after", 1, 4});
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(Bytes(dir + "/000001.log"), prefix);
  Verify(writer, 4, false, true);

  Options options;
  options.create_if_missing = false;
  std::unique_ptr<m2::RecoveredDB> live;
  ASSERT_TRUE(m2::RecoveredDB::OpenLive(options, dir, live).ok());
  const auto final_batch = m2fixture::Encode(m2fixture::Batch(3));
  ASSERT_TRUE(live->Write({true}, final_batch).ok());
  EXPECT_EQ(live->committed(), 6U);
  ASSERT_TRUE(live->Close().ok());
  Verify(writer, 6, false, true);
}

TEST(M2PublicProcessTest, ReopensAcknowledgedBatchesThroughPublicApi) {
  Child child("public M2 writer");
  EXPECT_EQ(Crash(child, {"public", "ack", "*", "stage", 1, 6}), 3U);
  ASSERT_FALSE(HasFailure());
  Options options;
  options.create_if_missing = false;
  options.paranoid_checks = true;
  std::unique_ptr<DB> db;
  const auto opened = DB::Open(options, child.database(), &db);
  ASSERT_TRUE(opened.ok()) << opened.ToString();
  const auto& live = DBTestAccess::LiveM2(*db);
  const auto history = m2fixture::CheckHistory(live, 6);
  EXPECT_TRUE(history.ok()) << history.ToString();
  std::string value = "untouched";
  EXPECT_TRUE(db->Get({}, Slice("key"), &value).IsNotFound());
  EXPECT_EQ(value, "untouched");
  ASSERT_TRUE(db->Get({}, Slice("later"), &value).ok());
  EXPECT_EQ(value, std::string(70U << 10, 'z'));
  ASSERT_TRUE(db->Put({true}, Slice("key"), Slice("new")).ok());
  EXPECT_EQ(live.committed(), 7U);
  db.reset();
  ASSERT_TRUE(DB::Open(options, child.database(), &db).ok());
  ASSERT_TRUE(db->Get({}, Slice("key"), &value).ok());
  EXPECT_EQ(value, "new");
}

TEST(M2RecoveryProcessTest, ResumesSealedGenerationAndAppendsOnReplacement) {
  Child child("flush interrupted before manifest");
  const auto& dir = child.database();
  Crash(child, {"flush", "beforeinstall", "*", "stage", 1, 2, 3, 1, 0, 0});
  ASSERT_FALSE(HasFailure());
  const auto highest = HighestNumber(dir);
  EXPECT_TRUE(std::filesystem::exists(dir + "/000001.log"));
  EXPECT_TRUE(std::filesystem::exists(dir + "/000004.sst"));

  Options options;
  options.create_if_missing = false;
  std::unique_ptr<m2::RecoveredDB> db;
  ASSERT_TRUE(m2::RecoveredDB::OpenLive(options, dir, db).ok());
  ASSERT_TRUE(db->WaitForFlush(2).ok());
  const auto authority = db->authority();
  EXPECT_EQ(authority.version->active, 3U);
  EXPECT_EQ(authority.version->flushed, 2U);
  EXPECT_EQ(authority.version->sealed, 0U);
  ASSERT_EQ(authority.version->tables.size(), 1U);
  EXPECT_GT(authority.version->tables[0].file, highest);
  EXPECT_FALSE(std::filesystem::exists(dir + "/000001.log"));
  EXPECT_FALSE(std::filesystem::exists(dir + "/000004.sst"));
  ASSERT_TRUE(db->Write({true}, m2fixture::Encode(m2fixture::Batch(2))).ok());
  EXPECT_EQ(db->committed(), 4U);
  ASSERT_TRUE(db->Close().ok());
  Verify(child, 4, false, true);
}

class M2AdoptionProcessTest : public ::testing::TestWithParam<Cut> {};
TEST_P(M2AdoptionProcessTest, PreservesLegacyHistory) {
  Child child("adoption interruption");
  const auto& dir = child.database();
  // An independently built published m1 fixture can be selected by the
  // qualification runner. The default uses the unchanged public M1 path.
  if (const char* legacy = std::getenv("LSMKV_M2_LEGACY_FIXTURE")) {
    std::filesystem::create_directory(dir);
    std::filesystem::copy_file(std::filesystem::path(legacy) / "LOCK",
                               dir + "/LOCK");
    std::filesystem::copy_file(std::filesystem::path(legacy) / "000001.log",
                               dir + "/000001.log");
  } else {
    ASSERT_TRUE(m2fixture::Legacy(dir).ok());
  }
  const auto original = Bytes(dir + "/000001.log");
  Crash(child, GetParam());
  ASSERT_FALSE(HasFailure());
  EXPECT_EQ(Bytes(dir + "/000001.log"), original);
  Verify(child, 6, false, true);
  EXPECT_EQ(Bytes(dir + "/000001.log"), original);
  std::unique_ptr<DB> rejected;
  EXPECT_TRUE(DBTestAccess::OpenM1({}, dir, &rejected).IsNotSupported());
  EXPECT_FALSE(rejected);
}

std::vector<Cut> AdoptionCuts() {
  std::vector<Cut> result;
  for (auto file : {"000001.log", "MANIFEST-000002.tmp", "CURRENT.tmp",
                    "CURRENT.guard.tmp"}) {
    for (auto stage : {"append", "sync", "close", "rename"}) {
      // Live adoption keeps the inspected WAL handle.
      if (std::string_view(file) == "000001.log" &&
          std::string_view(stage) != "sync")
        continue;
      for (auto side : {"before", "after"})
        result.push_back({"adopt", stage, file, side, 1, 6});
    }
  }
  for (auto stage : {"list", "lock"})
    for (auto side : {"before", "after"})
      result.push_back({"adopt", stage, "*", side, 1, 6});
  for (unsigned dir = 1; dir <= 5; ++dir)
    for (auto side : {"before", "after"})
      result.push_back({"adopt", "dir", "db", side, dir, 6});
  return result;
}

INSTANTIATE_TEST_SUITE_P(Bootstrap, M2AdoptionProcessTest,
                         ::testing::ValuesIn(AdoptionCuts()));

}  // namespace
}  // namespace lsmkv::test::crash
