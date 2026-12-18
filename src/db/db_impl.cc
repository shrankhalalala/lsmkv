#include "db/db_impl.h"

#include <cassert>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#include "db/m2_db.h"
#include "db/write_batch_internal.h"
#include "wal/log_recovery.h"

namespace lsmkv {
namespace {

enum class Layout { kUnclassified, kEmpty, kLockOnly, kDatabase };

Status ClassifyDirectory(const std::vector<std::string>& names,
                         Layout& layout) {
  bool lock = false;
  bool wal = false;
  bool unexpected = false;
  for (const auto& name : names) {
    if (name == "CURRENT" || name.rfind("MANIFEST-", 0) == 0) {
      return Status::NotSupported("MANIFEST-based database");
    }
    if (name == "LOCK") {
      lock = true;
    } else if (name == "000001.log") {
      wal = true;
    } else {
      unexpected = true;
    }
  }
  if (unexpected || (wal && !lock)) {
    return Status::Corruption("unexpected M1 database layout");
  }
  layout =
      wal ? Layout::kDatabase : (lock ? Layout::kLockOnly : Layout::kEmpty);
  return Status::OK();
}

Status LocateDirectory(Env& env, const Options& options,
                       const std::string& path, Layout& layout) {
  std::vector<std::string> names;
  auto status = env.GetChildren(path, names);
  if (status.IsNotFound() && options.create_if_missing) {
    auto create = env.CreateDir(path);
    // A concurrent creator can win mkdir. Reinspect the actual directory.
    status = env.GetChildren(path, names);
    if (!status.ok() && !create.ok()) return create;
  }
  if (!status.ok()) return status;
  return ClassifyDirectory(names, layout);
}

}  // namespace

Status DBImpl::Open(const Options& options, const std::string& path,
                    const DBHooks* hooks) {
  if (hooks) hooks_ = *hooks;
  auto& env = *options.env;
  Layout initial = Layout::kUnclassified;
  auto status = LocateDirectory(env, options, path, initial);
  if (!status.ok()) return status;
  if (initial == Layout::kEmpty && !options.create_if_missing) {
    return Status::NotFound();
  }

  const auto lock_path = path + "/LOCK";
  const auto wal_path = path + "/000001.log";
  const auto parent = path + "/..";
  bool created_lock = false;
  status = env.LockFile(lock_path, lock_, &created_lock);
  if (!status.ok()) return status;
  std::vector<std::string> names;
  status = env.GetChildren(path, names);
  if (!status.ok()) return status;
  Layout layout = Layout::kUnclassified;
  status = ClassifyDirectory(names, layout);
  if (!status.ok()) return status;

  std::unique_ptr<WritableFile> file;
  if (layout == Layout::kDatabase) {
    if (created_lock)
      return Status::Corruption("database lock inode was missing");
    if (options.error_if_exists)
      return Status::InvalidArgument("database exists");
    // Re-establish namespace durability, including after an earlier failed
    // initialization that left both names in place. Do this before replay
    // can repair the file.
    status = env.SyncDir(path);
    if (!status.ok()) return status;
    status = env.SyncDir(parent);
    if (!status.ok()) return status;
    status = env.NewWritableFile(wal_path, WriteMode::kAppendExisting, file);
    if (!status.ok()) return status;
    wal::RecoveryReport report;
    status = wal::LogRecovery::Reopen(
        std::move(file), {options.paranoid_checks}, report, wal_,
        [this](const DecodedBatch& batch) {
          MemTable::PreparedBatch staged;
          auto prepared = table_.PrepareBatch(
              batch, staged, hooks_.fail_preparation, hooks_.context);
          if (prepared.ok()) table_.PublishPreparedBatch(staged);
          return prepared;
        });
    if (status.ok())
      committed_.store(report.last_sequence, std::memory_order_release);
    return status;
  }

  if (initial != Layout::kEmpty || layout != Layout::kLockOnly ||
      !created_lock || !options.create_if_missing) {
    return Status::Corruption("incomplete database initialization");
  }
  status = env.NewWritableFile(wal_path, WriteMode::kCreateExclusive, file);
  if (!status.ok()) return status;
  status = wal::LogWriter::Create(std::move(file), wal_);
  if (!status.ok()) return status;
  status = wal_->Sync();
  if (!status.ok()) return status;
  status = env.SyncDir(path);
  if (!status.ok()) return status;
  return env.SyncDir(parent);
}

void DBImpl::Observe(DBHooks::Stage stage, std::size_t count) noexcept {
  if (hooks_.observe) hooks_.observe(hooks_.context, stage, count);
}

void DBImpl::ObserveLink(void* db, std::size_t count) noexcept {
  static_cast<DBImpl*>(db)->Observe(DBHooks::Stage::kLinked, count);
}

Status DBImpl::Write(const WriteOptions& options, const WriteBatch& batch) {
  const std::lock_guard<std::mutex> guard(writer_);
  auto status = WriteBatchAccess::Validate(batch);
  if (!status.ok()) return status;
  if (write_failed_)
    return Status::IOError("database writes disabled until reopen");
  const auto count = WriteBatchAccess::Count(batch);
  if (count == 0) return Status::OK();

  SequenceRange range;
  status = ReserveSequenceRange(Committed(), count, range);
  if (!status.ok()) return status;
  Observe(DBHooks::Stage::kBeforePrepare);
  if (hooks_.fail_encode) return Status::ResourceExhausted();
  std::string encoded;
  status = WriteBatchAccess::Encode(batch, range.first, encoded);
  if (!status.ok()) return status;
  DecodedBatch decoded;
  status = DecodeWriteBatch(Slice(encoded), decoded);
  if (!status.ok()) return status;
  MemTable::PreparedBatch staged;
  status = table_.PrepareBatch(decoded, staged, hooks_.fail_preparation,
                               hooks_.context);
  if (!status.ok()) return status;

  Observe(DBHooks::Stage::kBeforeAppend);
  // Latch before attempting I/O, including a custom Env that throws while
  // constructing an error. Clear only after a complete publication.
  write_failed_ = true;
  status = wal_->Append(Slice(encoded));
  if (!status.ok()) return status;
  if (options.sync) {
    Observe(DBHooks::Stage::kBeforeSync);
    status = wal_->Sync();
    if (!status.ok()) return status;
    Observe(DBHooks::Stage::kAfterSync);
  }

  table_.PublishPreparedBatch(staged, hooks_.observe ? ObserveLink : nullptr,
                              this);
  Observe(DBHooks::Stage::kBeforeCommit);
  committed_.store(range.last, std::memory_order_release);
  Observe(DBHooks::Stage::kAfterCommit);
  write_failed_ = false;
  return Status::OK();
}

Status DBImpl::GetAt(Slice key, SequenceNumber sequence,
                     std::string& value) const {
  LookupResult found;
  auto status = table_.Get(key, sequence, found);
  if (!status.ok()) return status;
  if (found.kind != LookupKind::kValue) return Status::NotFound();
  auto result = found.value.ToString();
  value.swap(result);
  return Status::OK();
}

DBImpl::~DBImpl() noexcept = default;
DB::DB() : impl_(std::make_unique<DBImpl>()) {}
DB::~DB() noexcept = default;

Status DB::Open(const Options& options, const std::string& path,
                std::unique_ptr<DB>* db) try {
  if (!db || !options.env || path.empty() ||
      path.find('\0') != std::string::npos)
    return Status::InvalidArgument();
  std::unique_ptr<DB> candidate(new DB);
  auto status = m2::RecoveredDB::OpenLive(options, path, candidate->impl_->m2_);
  if (!status.ok()) return status;
  *db = std::move(candidate);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status DBTestAccess::OpenM1(const Options& options, const std::string& path,
                            std::unique_ptr<DB>* db, const DBHooks* hooks) try {
  if (!db || !options.env || path.empty() ||
      path.find('\0') != std::string::npos) {
    return Status::InvalidArgument();
  }
  std::unique_ptr<DB> candidate(new DB);
  auto status = candidate->impl_->Open(options, path, hooks);
  if (!status.ok()) return status;
  candidate->impl_->hooks_ = {};
  *db = std::move(candidate);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (const std::system_error&) {
  return Status::IOError();
}

Status DB::Put(const WriteOptions& options, const Slice& key,
               const Slice& value) {
  WriteBatch batch;
  batch.Put(key, value);
  return Write(options, &batch);
}

Status DB::Delete(const WriteOptions& options, const Slice& key) {
  WriteBatch batch;
  batch.Delete(key);
  return Write(options, &batch);
}

Status DB::Write(const WriteOptions& options, WriteBatch* batch) try {
  if (!batch) return Status::InvalidArgument();
  if (impl_->m2_) return impl_->m2_->Write(options, *batch);
  return impl_->Write(options, *batch);
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (const std::system_error&) {
  return Status::IOError();
}

Status DB::Get(const ReadOptions& options, const Slice& key,
               std::string* value) try {
  if (!value || key.size() > kMaxUserKeySize) return Status::InvalidArgument();
  if (impl_->m2_) return impl_->m2_->Get(options, key, *value);
  if (options.snapshot || options.verify_checksums)
    return Status::NotSupported();
  return impl_->GetAt(key, impl_->Committed(), *value);
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

m2::RecoveredDB& DBTestAccess::LiveM2(const DB& db) {
  assert(db.impl_->m2_);
  return *db.impl_->m2_;
}

void DBTestAccess::SetHooks(DB& db, DBHooks hooks) { db.impl_->hooks_ = hooks; }

SequenceNumber DBTestAccess::Committed(const DB& db) {
  if (db.impl_->m2_) return db.impl_->m2_->committed();
  return db.impl_->Committed();
}

Status DBTestAccess::GetAt(const DB& db, Slice key, SequenceNumber sequence,
                           std::string& value) {
  if (db.impl_->m2_) return db.impl_->m2_->GetAt(key, sequence, value);
  return db.impl_->GetAt(key, sequence, value);
}

}  // namespace lsmkv
