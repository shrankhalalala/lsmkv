#include "m2_persistence.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../support/read_fixture.h"
#include "db/db_impl.h"
#include "m2_fixture.h"
#include "metadata/publisher.h"

namespace lsmkv::test::crash {
namespace {

constexpr char kDir[] = "/db";
constexpr char kWal[] = "/db/000001.log";
constexpr char kCurrent[] = "/db/CURRENT";
constexpr char kGuard[] = "/db/CURRENT.guard";
constexpr char kManifest[] = "/db/MANIFEST-000002";
using Image = Persistence::Image;
using Ranges = Persistence::Ranges;
using Selection = Persistence::Selection;
using metadata::Root;

Options Settings(Env& env, std::size_t threshold = 4U << 20) {
  Options options;
  options.env = &env;
  options.write_buffer_size = threshold;
  return options;
}

Status Write(m2::RecoveredDB& db, unsigned batch, bool sync) {
  return db.Write({sync}, m2fixture::Encode(m2fixture::Batch(batch)));
}

struct Boundary {
  IoKind kind;
  const char* path;
  unsigned occurrence;
  bool after;
  Effect effect{Effect::Kind::kError};
};

struct Scenario {
  explicit Scenario(Boundary point)
      : boundary(point),
        disk([this](Persistence& model, const Io& io, bool after) {
          if (!armed || io.kind != this->boundary.kind ||
              after != this->boundary.after ||
              Persistence::Normalize(io.path) != this->boundary.path ||
              ++hits != this->boundary.occurrence)
            return Effect{};
          for (const auto& variant : variants)
            images.push_back(model.Cut(variant));
          return this->boundary.effect;
        }) {}

  Boundary boundary;
  bool armed = false;
  unsigned hits = 0;
  const std::array<Selection, 5> variants{{
      {{}, Ranges::kNone, false},
      {{"/db", "/"}, Ranges::kNone, false},
      {{}, Ranges::kAll, true},
      {{"/db", "/"}, Ranges::kOdd, true},
      {{"/db", "/"}, Ranges::kTailPair, true},
  }};
  std::vector<Image> images;
  Persistence disk;
};

std::string Bytes(Env& env, const std::string& name) {
  std::string bytes;
  const auto status = ReadFixtureBytes(env, name, 1U << 20, bytes);
  EXPECT_TRUE(status.ok()) << status.ToString();
  return bytes;
}

void AssertRecovered(const Image& image, unsigned expected, unsigned active,
                     unsigned sealed, unsigned tables, bool paranoid = false) {
  auto env = NewMemEnv();
  ASSERT_TRUE(image.Restore(*env).ok());
  metadata::Authority before;
  ASSERT_TRUE(metadata::ReadAuthority(*env, kDir, before).ok());
  ASSERT_TRUE(before.version);
  EXPECT_EQ(before.version->active, active);
  EXPECT_EQ(before.version->sealed, sealed);
  EXPECT_EQ(before.version->tables.size(), tables);
  if (sealed) {
    EXPECT_EQ(image.files.count(kWal), 1U);
  }
  auto options = Settings(*env);
  options.create_if_missing = false;
  options.paranoid_checks = paranoid;
  std::unique_ptr<m2::RecoveredDB> recovered;
  const auto result = m2::RecoveredDB::Open(options, kDir, recovered);
  ASSERT_TRUE(result.ok()) << result.ToString();
  const auto history = m2fixture::CheckHistory(*recovered, expected);
  EXPECT_TRUE(history.ok()) << history.ToString();
  EXPECT_EQ(recovered->authority().root.durable, expected);
  EXPECT_EQ(recovered->authority().version->active, active);
  EXPECT_EQ(recovered->authority().version->sealed, sealed);
  EXPECT_EQ(recovered->authority().version->tables.size(), tables);
}

void AssertRejected(const Image& image) {
  for (const bool paranoid : {false, true}) {
    auto env = NewMemEnv();
    ASSERT_TRUE(image.Restore(*env).ok());
    auto options = Settings(*env);
    options.paranoid_checks = paranoid;
    options.create_if_missing = false;
    std::unique_ptr<m2::RecoveredDB> handle;
    const auto status = m2::RecoveredDB::OpenLive(options, kDir, handle);
    EXPECT_TRUE(status.IsCorruption()) << status.ToString();
    EXPECT_FALSE(handle);
    std::vector<std::string> children;
    ASSERT_TRUE(env->GetChildren(kDir, children).ok());
    EXPECT_EQ(children.size(), image.files.size());
    for (const auto& file : image.files)
      EXPECT_EQ(Bytes(*env, file.first), file.second) << file.first;
  }
}

TEST(M2PersistenceTest, DataExtentAndNamespaceAreIndependent) {
  Persistence model;
  auto& env = model.env();
  ASSERT_TRUE(env.CreateDir(kDir).ok());
  ASSERT_TRUE(env.SyncDir("/").ok());
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env.NewWritableFile("/db/stage", WriteMode::kCreateExclusive, file).ok());
  ASSERT_TRUE(file->Append(Slice("prefix")).ok());
  ASSERT_TRUE(file->Sync().ok());
  EXPECT_TRUE(model.Cut({}).files.empty());
  ASSERT_TRUE(env.SyncDir(kDir).ok());
  ASSERT_TRUE(file->Append(Slice("A")).ok());
  ASSERT_TRUE(file->Append(Slice("BC")).ok());
  ASSERT_TRUE(file->Append(Slice("D")).ok());
  ASSERT_TRUE(file->Close().ok());
  ASSERT_TRUE(env.Rename("/db/stage", "/db/final").ok());
  EXPECT_EQ(model.Cut({}).files.at("/db/stage"), "prefix");
  EXPECT_EQ(model.Cut({{"/db"}, Ranges::kOdd, true}).files.at("/db/final"),
            std::string("prefix\0BC\0", 10));
  EXPECT_EQ(model.Cut({{"/db"}, Ranges::kAll, false}).files.at("/db/final"),
            "prefix");
  ASSERT_TRUE(env.SyncDir(kDir).ok());
  EXPECT_EQ(model.Cut({}).files.at("/db/final"), "prefix");
}

TEST(M2PersistenceTest, FenceProtectsAcknowledgedPrefixAcrossUncertainEffects) {
  constexpr Boundary boundaries[] = {
      {IoKind::kAppend, kWal, 2, true},
      {IoKind::kSync, kWal, 1, false},
      {IoKind::kSync, kWal, 1, true},
      {IoKind::kSync, "/db/CURRENT.tmp", 1, false},
      {IoKind::kSync, "/db/CURRENT.tmp", 1, true},
      {IoKind::kRename, "/db/CURRENT.tmp", 1, false},
      {IoKind::kRename, "/db/CURRENT.tmp", 1, true},
      {IoKind::kSyncDir, kDir, 1, false},
      {IoKind::kSyncDir, kDir, 1, true},
      {IoKind::kAppend, "/db/CURRENT.guard.tmp", 1, true},
      {IoKind::kSync, "/db/CURRENT.guard.tmp", 1, false},
      {IoKind::kSync, "/db/CURRENT.guard.tmp", 1, true},
      {IoKind::kClose, "/db/CURRENT.guard.tmp", 1, true},
      {IoKind::kRename, "/db/CURRENT.guard.tmp", 1, false},
      {IoKind::kRename,
       "/db/CURRENT.guard.tmp",
       1,
       true,
       {Effect::Kind::kThrow}},
      {IoKind::kSyncDir, kDir, 2, false},
      {IoKind::kSyncDir, kDir, 2, true},
  };
  for (unsigned i = 0; i < std::size(boundaries); ++i) {
    const auto& point = boundaries[i];
    SCOPED_TRACE(::testing::Message()
                 << i << ' ' << point.path << " after=" << point.after);
    Scenario s(point);
    std::unique_ptr<m2::RecoveredDB> db;
    ASSERT_TRUE(
        m2::RecoveredDB::OpenLive(Settings(s.disk.env()), kDir, db).ok());
    ASSERT_TRUE(Write(*db, 1, true).ok());
    const auto fence = db->authority().root;
    const auto prefix = s.disk.Cut({}).files.at(kWal);
    ASSERT_TRUE(Write(*db, 2, false).ok());
    EXPECT_EQ(db->authority().root, fence);
    s.armed = true;
    EXPECT_TRUE(Write(*db, 3, true).IsIOError());
    EXPECT_EQ(db->authority().root, fence);
    EXPECT_TRUE(m2fixture::CheckHistory(*db, 4).ok());
    EXPECT_TRUE(Write(*db, 3, false).IsIOError());
    db.reset();
    ASSERT_EQ(s.images.size(), s.variants.size());
    for (unsigned variant = 0; variant < s.images.size(); ++variant) {
      SCOPED_TRACE(variant);
      const auto& image = s.images[variant];
      EXPECT_EQ(image.files.at(kWal).substr(0, fence.wal_end), prefix);
      unsigned sequence = 6;
      if (i < 2) {
        // An unsynced extent can be dropped entirely; complete batch two
        // survives with the complete-range choice. The full final batch
        // requires reaching its final fragment, which case zero has not.
        sequence = variant < 2 ? 2 : variant == 2 ? (i == 0 ? 4 : 6) : 2;
      }
      AssertRecovered(image, sequence, 1, 0, 0);
    }
  }
}

TEST(M2PersistenceTest, FalseSuccessShortAndZeroWritesDoNotAdvanceTheFence) {
  for (const auto count : {0U, 3U}) {
    Scenario s(
        {IoKind::kAppend, kWal, 2, false, {Effect::Kind::kShort, count}});
    std::unique_ptr<m2::RecoveredDB> db;
    ASSERT_TRUE(
        m2::RecoveredDB::OpenLive(Settings(s.disk.env()), kDir, db).ok());
    ASSERT_TRUE(Write(*db, 1, true).ok());
    const auto previous = db->authority().root;
    s.armed = true;
    EXPECT_TRUE(Write(*db, 2, true).IsIOError());
    EXPECT_EQ(db->authority().root, previous);
    EXPECT_TRUE(m2fixture::CheckHistory(*db, 2).ok());
    EXPECT_TRUE(Write(*db, 2, false).IsIOError());
    db.reset();
    AssertRecovered(s.disk.Cut({{"/db"}, Ranges::kAll, true}), 2, 1, 0, 0);
  }
}

TEST(M2PersistenceTest, ManifestExtentGatesCollectiveInstallAndRetirement) {
  struct Case {
    Boundary point;
    unsigned old_active, old_sealed, old_tables;
    unsigned new_active, new_sealed, new_tables;
  };
  const Case cases[] = {
      {{IoKind::kSyncDir, kDir, 3, false}, 1, 0, 0, 1, 0, 0},
      {{IoKind::kRename, "/db/CURRENT.tmp", 2, true}, 1, 0, 0, 3, 1, 0},
      {{IoKind::kSyncDir, kDir, 4, false}, 1, 0, 0, 3, 1, 0},
      {{IoKind::kSync, "/db/000004.sst.tmp", 1, true}, 3, 1, 0, 3, 1, 0},
      {{IoKind::kRename, "/db/000004.sst.tmp", 1, true}, 3, 1, 0, 3, 1, 0},
      {{IoKind::kAppend, kManifest, 8, true}, 3, 1, 0, 3, 1, 0},
      {{IoKind::kSync, kManifest, 2, true}, 3, 1, 0, 3, 1, 0},
      {{IoKind::kRename, "/db/CURRENT.tmp", 3, true}, 3, 1, 0, 3, 0, 1},
      {{IoKind::kSyncDir, kDir, 7, false}, 3, 1, 0, 3, 0, 1},
      {{IoKind::kSyncDir, kDir, 8, false}, 3, 0, 1, 3, 0, 1},
      {{IoKind::kUnlink, kWal, 1, false}, 3, 0, 1, 3, 0, 1},
      {{IoKind::kUnlink, kWal, 1, true}, 3, 0, 1, 3, 0, 1},
      {{IoKind::kSyncDir, kDir, 9, false}, 3, 0, 1, 3, 0, 1},
  };
  for (unsigned i = 0; i < std::size(cases); ++i) {
    const auto& point = cases[i];
    SCOPED_TRACE(::testing::Message() << i << ' ' << point.point.path);
    Scenario s(point.point);
    std::unique_ptr<m2::RecoveredDB> db;
    ASSERT_TRUE(
        m2::RecoveredDB::OpenLive(Settings(s.disk.env(), 1), kDir, db).ok());
    s.armed = true;
    ASSERT_TRUE(Write(*db, 1, true).ok());
    const auto result = db->WaitForFlush(2);
    if (i < 10) {
      EXPECT_TRUE(result.IsIOError());
      EXPECT_TRUE(Write(*db, 2, false).IsIOError());
    } else {
      EXPECT_TRUE(result.ok());
      EXPECT_TRUE(db->cleanup_status().IsIOError());
    }
    EXPECT_TRUE(m2fixture::CheckHistory(*db, 2).ok());
    db.reset();
    ASSERT_EQ(s.images.size(), s.variants.size());
    for (unsigned variant = 0; variant < s.images.size(); ++variant) {
      SCOPED_TRACE(variant);
      const auto& image = s.images[variant];
      const bool namespace_effect = variant == 1 || variant >= 3;
      if (i == 11 || i == 12) {
        EXPECT_EQ(image.files.count(kWal), namespace_effect ? 0U : 1U);
      }
      AssertRecovered(image, 2,
                      namespace_effect ? point.new_active : point.old_active,
                      namespace_effect ? point.new_sealed : point.old_sealed,
                      namespace_effect ? point.new_tables : point.old_tables,
                      variant % 2 == 0);
    }
    if (i == 5) {
      // The final pair (commit header and payload) can persist on their own
      // while unsynced Begin and descriptor ranges remain zero.
      const auto& tail = s.images.back().files.at(kManifest);
      const auto& prefix = s.images.front().files.at(kManifest);
      ASSERT_GT(tail.size(), prefix.size() + 7);
      EXPECT_EQ(tail[prefix.size()], '\0');
      const auto& all = s.images[2].files.at(kManifest);
      constexpr std::size_t commit_bytes = 7 + 1 + 3 * 8;
      ASSERT_GE(tail.size(), prefix.size() + commit_bytes);
      ASSERT_EQ(tail.size(), all.size());
      EXPECT_EQ(tail.substr(tail.size() - commit_bytes),
                all.substr(all.size() - commit_bytes));
      EXPECT_NE(tail, all);
      AssertRecovered(s.images.back(), 2, 3, 1, 0, false);
    }
  }
}

TEST(M2PersistenceTest, RetiredWalCannotResurrectDeletedKey) {
  for (const bool unlink : {true, false}) {
    for (const bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << (unlink ? "unlink" : "cleanup SyncDir")
                   << " after=" << after);
      // After arming, the final write, rotation and flush consume eight
      // directory barriers. The ninth persists the retirement.
      Scenario s({unlink ? IoKind::kUnlink : IoKind::kSyncDir,
                  unlink ? kWal : kDir, unlink ? 1U : 9U, after});
      std::unique_ptr<m2::RecoveredDB> db;
      ASSERT_TRUE(
          m2::RecoveredDB::OpenLive(Settings(s.disk.env(), 32U << 10), kDir, db)
              .ok());
      ASSERT_TRUE(Write(*db, 1, true).ok());
      ASSERT_TRUE(Write(*db, 2, true).ok());
      ASSERT_EQ(db->authority().version->active, 1U);
      ASSERT_EQ(db->authority().version->flushed, 0U);
      s.armed = true;
      // The large companion put crosses the threshold in the same batch as
      // the tombstone, so the retired WAL contained the entire history.
      ASSERT_TRUE(Write(*db, 3, true).ok());
      ASSERT_TRUE(db->WaitForFlush(m2fixture::kFull).ok());
      EXPECT_TRUE(db->cleanup_status().IsIOError());
      EXPECT_EQ(db->authority().version->flushed, m2fixture::kFull);
      const auto history = m2fixture::CheckHistory(*db, m2fixture::kFull);
      EXPECT_TRUE(history.ok()) << history.ToString();
      db.reset();

      ASSERT_EQ(s.images.size(), s.variants.size());
      // The first image uses the last durable names. The second also
      // persists the live names. A completed SyncDir makes the two agree.
      EXPECT_EQ(s.images[0].files.count(kWal), (unlink || !after) ? 1U : 0U);
      EXPECT_EQ(s.images[1].files.count(kWal), (unlink && !after) ? 1U : 0U);
      for (const auto index : {0U, 1U}) {
        SCOPED_TRACE(index);
        for (const bool paranoid : {false, true}) {
          SCOPED_TRACE(paranoid);
          AssertRecovered(s.images[index], m2fixture::kFull, 3, 0, 1, paranoid);
        }
      }
    }
  }
}

TEST(M2PersistenceTest, RequiredDamageRejectsWithoutMutatingEvidence) {
  Persistence setup;
  std::unique_ptr<m2::RecoveredDB> db;
  ASSERT_TRUE(m2::RecoveredDB::OpenLive(Settings(setup.env()), kDir, db).ok());
  ASSERT_TRUE(Write(*db, 1, true).ok());
  const auto old = setup.Cut({});
  ASSERT_TRUE(Write(*db, 2, true).ok());
  ASSERT_TRUE(Write(*db, 3, true).ok());
  const auto root = db->authority().root;
  db.reset();
  const auto settled = setup.Cut({});
  {
    auto restored = old;
    AssertRecovered(restored, 2, 1, 0, 0);
  }
  for (unsigned damage = 0; damage < 13; ++damage) {
    SCOPED_TRACE(damage);
    auto image = settled;
    switch (damage) {
      case 0:
        image.files[kCurrent][26] ^= 1;
        break;
      case 1:
        image.files[kCurrent].pop_back();
        break;
      case 2:
        image.files[kCurrent] = old.files.at(kCurrent);
        break;
      case 3:
        image.files.erase(kCurrent);
        break;
      case 4:
        image.files[kManifest].pop_back();
        break;
      case 5:
        image.files[kManifest][12] ^= 1;
        break;
      case 6:
        image.files[kWal] = old.files.at(kWal);
        break;
      case 7:
        image.files[kWal].resize(static_cast<std::size_t>(root.wal_end) - 4);
        break;
      case 8:
        image.files[kWal][old.files.at(kWal).size() + 6] ^= 1;
        break;
      case 9: {
        auto impossible = root;
        impossible.publication += 2;
        ASSERT_TRUE(metadata::EncodeRoot(metadata::RootKind::kCurrent,
                                         impossible, image.files[kCurrent])
                        .ok());
        break;
      }
      case 10:
        image.files[kGuard][16] ^= 1;
        break;
      case 11: {
        auto wrong = root;
        --wrong.durable;
        ASSERT_TRUE(metadata::EncodeRoot(metadata::RootKind::kCurrent, wrong,
                                         image.files[kCurrent])
                        .ok());
        ASSERT_TRUE(metadata::EncodeRoot(metadata::RootKind::kGuard, wrong,
                                         image.files[kGuard])
                        .ok());
        break;
      }
      case 12: {
        auto wrong = root;
        --wrong.wal_end;
        ASSERT_TRUE(metadata::EncodeRoot(metadata::RootKind::kCurrent, wrong,
                                         image.files[kCurrent])
                        .ok());
        break;
      }
    }
    // A numbered orphan makes attempted cleanup observable.
    image.files["/db/000400.log"] = "evidence";
    AssertRejected(image);
  }
}

TEST(M2PersistenceTest, InterruptedRepairAndRefreshCanRebootTwice) {
  Persistence setup;
  std::unique_ptr<m2::RecoveredDB> db;
  ASSERT_TRUE(m2::RecoveredDB::OpenLive(Settings(setup.env()), kDir, db).ok());
  ASSERT_TRUE(Write(*db, 1, true).ok());
  const auto first = setup.Cut({}).files.at(kWal);
  ASSERT_TRUE(Write(*db, 2, false).ok());
  ASSERT_TRUE(db->Close().ok());
  std::unique_ptr<WritableFile> handle;
  ASSERT_TRUE(setup.env()
                  .NewWritableFile(kWal, WriteMode::kAppendExisting, handle)
                  .ok());
  ASSERT_TRUE(handle->Append(Slice("bad")).ok());
  ASSERT_TRUE(handle->Close().ok());
  const auto damaged = setup.Cut({{}, Ranges::kAll, true});
  const auto length = damaged.files.at(kWal).size();
  for (bool after : {false, true}) {
    Scenario repair({IoKind::kTruncate, kWal, 1, after});
    ASSERT_TRUE(repair.disk.Seed(damaged).ok());
    repair.armed = true;
    EXPECT_TRUE(m2::RecoveredDB::OpenLive(Settings(repair.disk.env()), kDir, db)
                    .IsIOError());
    ASSERT_EQ(repair.images.size(), repair.variants.size());
    for (auto variant : {0U, 2U}) {
      const auto& interrupted = repair.images[variant];
      const auto expected_size = after && variant == 2 ? length - 3 : length;
      EXPECT_EQ(interrupted.files.at(kWal).size(), expected_size);
      EXPECT_EQ(interrupted.files.at(kWal).substr(0, first.size()), first);
      Scenario refresh({IoKind::kRename, "/db/CURRENT.tmp", 1, true});
      ASSERT_TRUE(refresh.disk.Seed(interrupted).ok());
      refresh.armed = true;
      EXPECT_TRUE(
          m2::RecoveredDB::OpenLive(Settings(refresh.disk.env()), kDir, db)
              .IsIOError());
      ASSERT_EQ(refresh.images.size(), refresh.variants.size());
      for (const auto& rebooted : refresh.images) {
        EXPECT_EQ(rebooted.files.at(kWal).size(), length - 3);
        EXPECT_EQ(rebooted.files.at(kWal).substr(0, first.size()), first);
        AssertRecovered(rebooted, 4, 1, 0, 0, true);
      }
    }
  }
}

class ShortView final : public RandomAccessFile {
 public:
  Status ReadAt(std::uint64_t, char*, std::size_t,
                std::size_t&) const override {
    ADD_FAILURE() << "required truncation should fail before replay reads";
    return Status::IOError();
  }
  Status Size(std::uint64_t& bytes) const override {
    bytes = extent;
    return Status::OK();
  }
  Status Close() override { return Status::OK(); }
  std::uint64_t extent = 0;
};

TEST(M2PersistenceTest, EveryCutInsideFragmentedFenceFailsBeforeReplay) {
  Persistence setup;
  std::unique_ptr<m2::RecoveredDB> db;
  ASSERT_TRUE(m2::RecoveredDB::OpenLive(Settings(setup.env()), kDir, db).ok());
  ASSERT_TRUE(Write(*db, 1, true).ok());
  const auto begin = db->authority().root.wal_end;
  ASSERT_TRUE(Write(*db, 2, false).ok());
  ASSERT_TRUE(Write(*db, 3, true).ok());
  const auto root = db->authority().root;
  ShortView file;
  MemTable table;
  m2::WalPlan plan;
  plan.physical = 99;
  for (auto extent = begin; extent < root.wal_end; ++extent) {
    file.extent = extent;
    const auto result = m2::InspectWal(
        file, "000001.log", {m2::WalRole::kActive, 0, 6, root.wal_end, false},
        table, plan);
    ASSERT_TRUE(result.IsCorruption()) << extent << ' ' << result.ToString();
  }
  EXPECT_EQ(plan.physical, 99U);
  EXPECT_EQ(table.MemoryUsage(), 0U);
}

TEST(M2PersistenceTest, LegacyRootAndGuardBindingCanSurviveIndependently) {
  for (const char* name : {"/db/CURRENT.tmp", "/db/CURRENT.guard.tmp"}) {
    Scenario s({IoKind::kRename, name, 1, true});
    {
      std::unique_ptr<DB> m1;
      ASSERT_TRUE(DBTestAccess::OpenM1(Settings(s.disk.env()), kDir, &m1).ok());
      for (unsigned i = 1; i <= 3; ++i) {
        auto batch = m2fixture::Encode(m2fixture::Batch(i));
        ASSERT_TRUE(m1->Write({true}, &batch).ok());
      }
    }
    const auto wal = s.disk.Cut({}).files.at(kWal);
    s.armed = true;
    std::unique_ptr<m2::RecoveredDB> adopted;
    EXPECT_TRUE(m2::RecoveredDB::OpenLive(Settings(s.disk.env()), kDir, adopted)
                    .IsIOError());
    EXPECT_FALSE(adopted);
    ASSERT_EQ(s.images.size(), s.variants.size());
    for (auto& image : s.images) {
      EXPECT_EQ(image.files.at(kWal), wal);
      auto env = NewMemEnv();
      ASSERT_TRUE(image.Restore(*env).ok());
      ASSERT_TRUE(m2::RecoveredDB::Open(Settings(*env), kDir, adopted).ok());
      EXPECT_TRUE(m2fixture::CheckHistory(*adopted, 6).ok());
      EXPECT_EQ(Bytes(*env, kWal), wal);
      adopted.reset();
    }
  }
}

}  // namespace
}  // namespace lsmkv::test::crash
