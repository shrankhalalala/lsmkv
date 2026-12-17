#include "db/m2_db.h"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <new>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

#include "db/write_batch_internal.h"
#include "table/table.h"
#include "util/env_internal.h"

namespace lsmkv::m2 {
namespace {

using metadata::Authority;
using metadata::FileId;
using metadata::FileKind;
using metadata::FileNumbers;
using metadata::Publisher;
using metadata::RootState;
using metadata::Version;

constexpr char kLock[] = "LOCK";
constexpr char kWal1[] = "000001.log";

bool Has(const std::vector<std::string>& names, std::string_view entry) {
  return std::find(names.begin(), names.end(), entry) != names.end();
}

std::string Path(const std::string& directory, std::string_view name) {
  return directory + "/" + std::string(name);
}

// Expose the actual final directory name to the POSIX no-follow open even
// when the spelling ends with a slash or a redundant "." component.
std::string Directory(std::string path) {
  while (path.size() > 1) {
    if (path.back() == '/') {
      path.pop_back();
    } else if (path.size() >= 2 &&
               path.compare(path.size() - 2, 2, "/.") == 0) {
      path.pop_back();
    } else {
      break;
    }
  }
  return path;
}

Status Required(Status status, std::string_view name) {
  if (status.IsNotFound() || status.IsInvalidArgument())
    return Status::Corruption("missing or nonregular required file " +
                              std::string(name));
  return status;
}

Status CheckRegular(Env& env, const std::string& directory,
                    std::string_view name) {
  std::unique_ptr<RandomAccessFile> file;
  auto status =
      Required(env.NewRandomAccessFile(Path(directory, name), file), name);
  return status.ok() ? file->Close() : status;
}

enum class Layout { kFresh, kLegacy, kRooted };

Status Classify(const std::vector<std::string>& names, bool own_new_lock,
                Layout& layout) {
  if (!Has(names, kLock)) return Status::Corruption("missing database LOCK");
  if (own_new_lock) {
    if (names.size() != 1)
      return Status::Corruption("unexpected files after acquiring new LOCK");
    layout = Layout::kFresh;
    return Status::OK();
  }
  if (Has(names, "CURRENT")) {
    layout = Layout::kRooted;
    return Status::OK();
  }
  if (Has(names, "CURRENT.guard") || Has(names, "CURRENT.guard.tmp") ||
      !Has(names, kWal1))
    return Status::Corruption("inconsistent unrooted database");
  for (const auto& name : names) {
    if (name != kLock && name != kWal1 && name != "MANIFEST-000002" &&
        name != "MANIFEST-000002.tmp" && name != "CURRENT.tmp")
      return Status::Corruption("unexpected file in unrooted database");
  }
  layout = Layout::kLegacy;
  return Status::OK();
}

Status LockDirectory(const Options& options, const std::string& directory,
                     std::unique_ptr<FileLock>& lock, Layout& layout,
                     std::vector<std::string>& names) {
  auto& env = *options.env;
  auto status = ListRecoveryDirectory(env, directory, names);
  if (status.IsNotFound() && options.create_if_missing) {
    status = env.CreateDir(directory);
    if (!status.ok()) return status;
    status = ListRecoveryDirectory(env, directory, names);
  }
  if (!status.ok()) return status;
  const bool initially_empty = names.empty();
  if (initially_empty && !options.create_if_missing) return Status::NotFound();
  if (!initially_empty) {
    // Confirm the known inode is regular before entering a potentially
    // creating lock API. Cooperating openers never remove the inode.
    if (!Has(names, kLock))
      return Status::Corruption("populated directory lacks LOCK");
    status = CheckRegular(env, directory, kLock);
    if (!status.ok()) return status;
  }
  bool created_lock = false;
  status = env.LockFile(Path(directory, kLock), lock, &created_lock);
  if (!status.ok()) return status;
  status = ListRecoveryDirectory(env, directory, names);
  if (!status.ok()) return status;
  if (created_lock && (!initially_empty || !options.create_if_missing))
    return Status::Corruption("database LOCK was replaced");
  status = Classify(names, created_lock, layout);
  if (status.ok() && layout != Layout::kFresh && options.error_if_exists)
    return Status::InvalidArgument("database exists");
  return status;
}

Status OpenTable(Env& env, const std::string& directory,
                 const metadata::TableFile& descriptor,
                 std::shared_ptr<const table::Table>& table) {
  std::string name;
  auto status = FileName(FileKind::kTable, descriptor.file, name);
  if (!status.ok()) return status;
  status =
      Required(table::Table::Open(env, Path(directory, name), table), name);
  return status.ok() ? table->CheckDescriptor(descriptor.size,
                                              Slice(descriptor.largest))
                     : status;
}

Status ValidateTables(Env& env, const std::string& directory,
                      const Version& version, bool full) {
  for (const auto& descriptor : version.tables) {
    std::shared_ptr<const table::Table> table;
    auto status = OpenTable(env, directory, descriptor, table);
    if (!status.ok()) return status;
    if (!full) continue;
    table::TableProperties actual;
    status = table->Verify(actual);
    if (!status.ok())
      return status.IsNotFound()
                 ? Status::Corruption("referenced SSTable disappeared")
                 : std::move(status);
    if (actual.entries != descriptor.entries ||
        actual.smallest != descriptor.smallest ||
        actual.largest != descriptor.largest ||
        actual.min_sequence != descriptor.min ||
        actual.max_sequence != descriptor.max)
      return Status::Corruption(
          "SSTable descriptor disagrees with verified data");
  }
  return Status::OK();
}

struct CleanupPlan {
  std::vector<std::string> paths;
  bool data_files = false;
};

CleanupPlan PlanCleanup(const std::string& directory,
                        const std::vector<std::string>& names,
                        const Version& version) {
  std::unordered_set<FileId> live;
  for (const auto& table : version.tables) live.insert(table.file);
  CleanupPlan plan;
  for (const auto& name : names) {
    metadata::NumberedFile file{};
    if (!ParseName(name, file)) continue;
    if (file.kind == FileKind::kWal &&
        (file.id == version.active || file.id == version.sealed))
      continue;
    if (file.kind == FileKind::kTable && live.count(file.id) != 0) continue;
    // All old manifest names are obsolete only after the fresh root settles.
    plan.data_files |= file.kind == FileKind::kWal ||
                       file.kind == FileKind::kTable ||
                       file.kind == FileKind::kTableTemp;
    plan.paths.push_back(Path(directory, name));
  }
  return plan;
}

Status Cleanup(Env& env, const std::string& directory,
               const CleanupPlan& plan) {
  Status first;
  for (const auto& path : plan.paths) {
    try {
      auto status = env.DeleteFile(path);
      if (first.ok() && !status.ok() && !status.IsNotFound())
        first = std::move(status);
    } catch (...) {
      if (first.ok()) first = Status::IOError();
    }
  }
  // A failed unlink can have taken effect, so sync after any attempt.
  if (!plan.paths.empty()) {
    try {
      auto status = env.SyncDir(directory);
      if (first.ok()) first = std::move(status);
    } catch (...) {
      if (first.ok()) first = Status::IOError();
    }
  }
  return first;
}

Status OpenWal(Env& env, const std::string& directory, FileId id, bool create,
               std::string& name, std::unique_ptr<WritableFile>& file) {
  auto status = FileName(FileKind::kWal, id, name);
  if (!status.ok()) return status;
  if (!create) {
    // Use Env's typed read-only check for a required path, including symlinks.
    // Replay and permitted repair both use the separate append handle below.
    status = CheckRegular(env, directory, name);
    if (!status.ok()) return status;
  }
  status = env.NewWritableFile(
      Path(directory, name),
      create ? WriteMode::kCreateExclusive : WriteMode::kAppendExisting, file);
  return create ? std::move(status) : Required(std::move(status), name);
}

Status ReplaySealed(Env& env, const std::string& directory,
                    const Version& version, MemTable& table) {
  std::string name;
  auto status = FileName(FileKind::kWal, version.sealed, name);
  if (!status.ok()) return status;
  std::unique_ptr<RandomAccessFile> file;
  status = Required(env.NewRandomAccessFile(Path(directory, name), file), name);
  if (!status.ok()) return status;
  WalPlan report;
  status = InspectWal(*file, name,
                      {WalRole::kSealed, version.flushed, version.through, 0},
                      table, report);
  return status.ok() ? file->Close() : Required(std::move(status), name);
}

Status ValidateBootstrapManifest(Env& env, const std::string& directory) {
  constexpr char name[] = "MANIFEST-000002";
  std::unique_ptr<RandomAccessFile> file;
  auto status =
      Required(env.NewRandomAccessFile(Path(directory, name), file), name);
  if (!status.ok()) return status;
  std::uint64_t size = 0;
  status = file->Size(size);
  if (!status.ok()) return status;
  if (size != metadata::kBootstrapExtent)
    return Status::Corruption("invalid surviving bootstrap manifest extent");
  metadata::ReplayResult replay;
  status = Replay(*file, metadata::Root{1, 2, size, 1, 0, 0}, nullptr, replay);
  if (!status.ok()) return status;
  if (!InitialVersion(*replay.version))
    return Status::Corruption("invalid surviving bootstrap manifest");
  return file->Close();
}

Status Namespace(Env& env, const std::string& directory) {
  auto status = env.SyncDir(directory);
  return status.ok() ? env.SyncDir(Path(directory, "..")) : status;
}

Status ReadMem(const MemTable* table, Slice key, SequenceNumber captured,
               std::string& value, bool& found) {
  found = false;
  if (!table) return Status::OK();
  LookupResult result;
  auto status = table->Get(key, captured, result);
  if (!status.ok() || result.kind == LookupKind::kMissing) return status;
  found = true;
  if (result.kind == LookupKind::kTombstone) return Status::NotFound();
  auto owned = result.value.ToString();
  value.swap(owned);
  return Status::OK();
}

}  // namespace

RecoveredDB::RecoveredDB(const Options& options, std::string directory,
                         LifecycleHooks hooks)
    : env_(*options.env),
      directory_(std::move(directory)),
      threshold_(options.write_buffer_size),
      table_options_{options.block_size, static_cast<std::uint32_t>(
                                             options.block_restart_interval)},
      hooks_(hooks) {}

Status RecoveredDB::Open(const Options& options, const std::string& path,
                         std::unique_ptr<RecoveredDB>& output) {
  return OpenImpl(options, path, output, false, {});
}

Status RecoveredDB::OpenLive(const Options& options, const std::string& path,
                             std::unique_ptr<RecoveredDB>& output,
                             LifecycleHooks hooks) {
  return OpenImpl(options, path, output, true, hooks);
}

Status RecoveredDB::OpenImpl(const Options& options, const std::string& path,
                             std::unique_ptr<RecoveredDB>& output, bool live,
                             LifecycleHooks hooks) try {
  if (!options.env || path.empty() || path.find('\0') != std::string::npos ||
      options.write_buffer_size == 0 || options.block_size == 0 ||
      options.block_size > table::kMaxBlockTarget ||
      options.block_restart_interval < 1 ||
      options.block_restart_interval > 65535)
    return Status::InvalidArgument("invalid recovery options or path");

  auto resolved = Directory(path);
  if (options.env == Env::Default()) {
    // Point reads open transient table handles long after Open. Keep their
    // base path independent of subsequent working-directory changes. An
    // absolute spelling preserves the final component for the no-follow check.
    resolved = std::filesystem::absolute(resolved).string();
  }
  auto candidate = std::unique_ptr<RecoveredDB>(
      new RecoveredDB(options, std::move(resolved), hooks));
  auto& env = candidate->env_;
  const auto& directory = candidate->directory_;
  Layout layout = Layout::kFresh;
  std::vector<std::string> names;
  auto status =
      LockDirectory(options, directory, candidate->lock_, layout, names);
  if (!status.ok()) return status;
  std::unique_ptr<Publisher> publisher;
  status = Publisher::Open(env, directory, publisher);
  if (!status.ok()) return status;
  const auto observed = publisher->authority();
  const bool rooted = layout == Layout::kRooted;
  if (rooted != (observed.state != RootState::kAbsent))
    return Status::Corruption("directory authority changed");
  const bool pending = observed.state == RootState::kPending ||
                       observed.state == RootState::kBootstrapPending;

  Version snapshot{0, 1, 0, 0, 3, {}};
  FileId manifest = 2;
  CleanupPlan cleanup;
  if (rooted) {
    // Reserve capacity before any filesystem mutation in this recovery.
    if (observed.root.publication == UINT64_MAX)
      return Status::ResourceExhausted();
    snapshot = *observed.version;
    FileNumbers numbers(snapshot.next);
    status = publisher->ObserveFileNumbers(numbers);
    if (status.ok()) status = numbers.Reserve(manifest);
    if (!status.ok()) return status;
    snapshot.next = numbers.floor();
    cleanup = PlanCleanup(directory, names, snapshot);
    status = ValidateTables(env, directory, snapshot,
                            options.paranoid_checks || cleanup.data_files);
    if (!status.ok()) return status;
  } else if (Has(names, "MANIFEST-000002")) {
    status = ValidateBootstrapManifest(env, directory);
    if (!status.ok()) return status;
  }

  auto active = std::make_shared<MemTable>();
  if (snapshot.sealed) {
    auto sealed = std::make_shared<MemTable>();
    status = ReplaySealed(env, directory, snapshot, *sealed);
    if (!status.ok()) return status;
    status = sealed->Freeze();
    if (!status.ok()) return status;
    candidate->view_.sealed = std::move(sealed);
  }

  std::string wal_name;
  std::unique_ptr<WritableFile> wal;
  status = OpenWal(env, directory, snapshot.active, layout == Layout::kFresh,
                   wal_name, wal);
  if (!status.ok()) return status;
  const auto role = !rooted ? WalRole::kLegacy
                    : observed.state == RootState::kBootstrapPending
                        ? WalRole::kBootstrapActive
                        : WalRole::kActive;
  status = InspectWal(*wal, wal_name,
                      {role, snapshot.seed(), observed.root.durable,
                       observed.root.wal_end, options.paranoid_checks},
                      *active, candidate->wal_);
  if (!status.ok()) return Required(std::move(status), wal_name);

  // Read-only validation is complete. A pending transition settles before any
  // active-WAL suffix repair. SyncRecoveredWal uses the very same handle.
  if (pending) {
    status = publisher->SettlePending();
  } else if (layout != Layout::kFresh) {
    status = Namespace(env, directory);
  }
  if (!status.ok()) return status;
  status = SyncRecoveredWal(*wal, candidate->wal_);
  if (!status.ok()) return status;
  if (live) {
    const auto& plan = candidate->wal_;
    const auto retained = plan.discarded.ok() ? plan.physical : plan.batch_end;
    status = wal::LogWriter::AtValidatedOffset(std::move(wal), retained,
                                               candidate->writer_);
  } else {
    status = wal->Close();
  }
  if (!status.ok()) return status;
  if (!rooted) {
    status = env.SyncDir(directory);
    if (!status.ok()) return status;
  }
  status = publisher->ClearRootStaging();
  if (status.ok()) {
    status =
        publisher->PublishSnapshot(manifest, snapshot, candidate->wal_.sequence,
                                   candidate->wal_.batch_end);
  }
  if (!status.ok()) return status;

  candidate->replay_memory_ =
      active->MemoryUsage() +
      (candidate->view_.sealed ? candidate->view_.sealed->MemoryUsage() : 0);
  candidate->view_.active = std::move(active);
  candidate->view_.authority = publisher->authority();
  candidate->view_.committed = candidate->wal_.sequence;
  if (rooted) candidate->cleanup_ = Cleanup(env, directory, cleanup);
  if (live) {
    candidate->publisher_ = std::move(publisher);
    candidate->worker_ = std::thread(&RecoveredDB::Worker, candidate.get());
  }
  output = std::move(candidate);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (const std::exception& error) {
  try {
    return Status::IOError(error.what());
  } catch (...) {
    return Status::IOError();
  }
} catch (...) {
  return Status::IOError();
}

RecoveredDB::ReadView RecoveredDB::Capture() const {
  const std::lock_guard<std::mutex> lock(state_mu_);
  return view_;
}

SequenceNumber RecoveredDB::committed() const { return Capture().committed; }

metadata::Authority RecoveredDB::authority() const {
  return Capture().authority;
}

Status RecoveredDB::cleanup_status() const {
  const std::lock_guard<std::mutex> lock(writer_mu_);
  return cleanup_;
}

Status RecoveredDB::Get(const ReadOptions& options, Slice key,
                        std::string& value) const {
  if (options.snapshot)
    return Status::NotSupported("public snapshots are unavailable");
  const auto view = Capture();
  return Read(view, key, view.committed, value);
}

Status RecoveredDB::GetAt(Slice key, SequenceNumber captured,
                          std::string& value) const {
  return Read(Capture(), key, captured, value);
}

Status RecoveredDB::Read(const ReadView& view, Slice key,
                         SequenceNumber captured, std::string& value) const
    try {
  if (!view.active) return Status::IOError("database is closed");
  if (key.size() > kMaxUserKeySize || captured > view.committed)
    return Status::InvalidArgument();
  Observe(LifecycleHooks::Stage::kReadCaptured);
  bool found = false;
  auto status = ReadMem(view.active.get(), key, captured, value, found);
  if (found) Observe(LifecycleHooks::Stage::kReadActive);
  if (!status.ok() || found) return status;
  status = ReadMem(view.sealed.get(), key, captured, value, found);
  if (found) Observe(LifecycleHooks::Stage::kReadSealed);
  if (!status.ok() || found) return status;
  const auto& files = view.authority.version->tables;
  auto end = files.size();
  while (end != 0) {
    auto begin = end - 1;
    const auto first = files[begin].first;
    while (begin != 0 && files[begin - 1].first == first) --begin;
    // Sequence bands outrank older sources. Within a band, internal-key
    // extent order keeps the newest candidate first even across split keys.
    for (auto i = begin; i < end && first <= captured; ++i) {
      const auto& file = files[i];
      if (file.min > captured ||
          key.compare(ExtractUserKey(Slice(file.smallest))) < 0 ||
          key.compare(ExtractUserKey(Slice(file.largest))) > 0)
        continue;
      std::shared_ptr<const table::Table> handle;
      status = OpenTable(env_, directory_, file, handle);
      if (!status.ok()) return status;
      table::TableLookup result;
      status = handle->InternalGet(key, captured, result);
      if (!status.ok())
        return status.IsNotFound()
                   ? Status::Corruption("referenced SSTable disappeared")
                   : std::move(status);
      if (result.kind == table::TableLookupKind::kMissing) continue;
      Observe(LifecycleHooks::Stage::kReadTable);
      if (result.kind == table::TableLookupKind::kTombstone)
        return Status::NotFound();
      value.swap(result.value);
      return Status::OK();
    }
    end = begin;
  }
  return Status::NotFound();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (...) {
  return Status::IOError();
}

void RecoveredDB::Observe(LifecycleHooks::Stage stage,
                          std::size_t count) const noexcept {
  if (hooks_.observe) hooks_.observe(hooks_.context, stage, count);
}

void RecoveredDB::ObserveLink(void* db, std::size_t count) noexcept {
  static_cast<RecoveredDB*>(db)->Observe(LifecycleHooks::Stage::kLinked, count);
}

bool RecoveredDB::NeedsRotation() const noexcept {
  return view_.committed > view_.authority.version->seed() &&
         view_.active->MemoryUsage() >= threshold_;
}

Status RecoveredDB::Latch(Status status) {
  if (terminal_.ok()) terminal_ = std::move(status);
  changed_.notify_all();
  return terminal_;
}

Status RecoveredDB::Put(const WriteOptions& options, Slice key, Slice value) {
  WriteBatch batch;
  batch.Put(key, value);
  return Write(options, batch);
}

Status RecoveredDB::Delete(const WriteOptions& options, Slice key) {
  WriteBatch batch;
  batch.Delete(key);
  return Write(options, batch);
}

Status RecoveredDB::Write(const WriteOptions& options,
                          const WriteBatch& batch) try {
  std::unique_lock<std::mutex> lock(writer_mu_);
  auto status = WriteBatchAccess::Validate(batch);
  if (!status.ok()) return status;
  if (!terminal_.ok()) return terminal_;
  if (!publisher_ || stopping_) return Status::IOError("M2 writer unavailable");
  const auto count = WriteBatchAccess::Count(batch);
  if (count == 0) return Status::OK();
  while (terminal_.ok() && !stopping_ && NeedsRotation()) {
    Observe(LifecycleHooks::Stage::kWaiting);
    changed_.wait(lock);
  }
  if (!terminal_.ok()) return terminal_;
  if (stopping_) return Status::IOError("M2 writer stopping");

  SequenceRange range;
  status = ReserveSequenceRange(view_.committed, count, range);
  if (!status.ok()) return status;
  std::string record;
  status = WriteBatchAccess::Encode(batch, range.first, record);
  if (!status.ok()) return status;
  std::uint64_t end = 0;
  status = writer_->PredictEnd(record.size(), end);
  if (!status.ok()) return status;
  Publisher::Prepared fence;
  if (options.sync) {
    status = publisher_->PrepareFence(range.last, end, fence);
    if (!status.ok()) return status;
  }

  // Discard empty arenas inflated by failed preparation. Existing readers
  // retain their old (empty) pin until they finish.
  if (view_.committed == view_.authority.version->seed() &&
      view_.active->MemoryUsage() != 0) {
    auto fresh = std::make_shared<MemTable>();
    {
      const std::lock_guard<std::mutex> state(state_mu_);
      fresh.swap(view_.active);
    }
  }
  DecodedBatch decoded;
  status = DecodeWriteBatch(Slice(record), decoded);
  if (!status.ok()) return status;
  MemTable::PreparedBatch prepared;
  status = view_.active->PrepareBatch(decoded, prepared,
                                      hooks_.fail_preparation, hooks_.context);
  changed_.notify_all();  // A failed preparation can retain arena allocations.
  if (!status.ok()) return status;
  Observe(LifecycleHooks::Stage::kPrepared);

  // Hold writer serialization through the exception guards. A thrown Env
  // operation can have already performed its side effect.
  try {
    status = writer_->AppendChecked(Slice(record), end);
    if (status.ok() && options.sync) status = writer_->Sync();
    if (status.ok() && options.sync)
      status = publisher_->PublishPrepared(fence);
    if (!status.ok()) return Latch(std::move(status));

    view_.active->PublishPreparedBatch(prepared, ObserveLink, this);
    Observe(LifecycleHooks::Stage::kBeforeCommit);
    {
      const std::lock_guard<std::mutex> state(state_mu_);
      view_.committed = range.last;
      if (options.sync) view_.authority.root = publisher_->authority().root;
    }
    changed_.notify_all();
    return Status::OK();
  } catch (const std::bad_alloc&) {
    return Latch(Status::ResourceExhausted());
  } catch (const std::length_error&) {
    return Latch(Status::ResourceExhausted());
  } catch (...) {
    return Latch(Status::IOError());
  }
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (...) {
  return Status::IOError();
}

Status RecoveredDB::Rotate() {
  const auto& old = *view_.authority.version;
  FileNumbers numbers(old.next);
  FileId id = 0;
  auto status = numbers.Reserve(id);
  if (!status.ok()) return status;
  auto fresh = std::make_shared<MemTable>();
  Publisher::Prepared publication;
  status = publisher_->PrepareRotate(
      {old.active, id, view_.committed, numbers.floor()}, publication);
  std::string name;
  if (status.ok()) status = FileName(FileKind::kWal, id, name);
  if (!status.ok()) return status;
  const auto path = Path(directory_, name);

  status = writer_->Sync();
  if (status.ok()) status = writer_->Close();
  std::unique_ptr<WritableFile> file;
  if (status.ok())
    status = env_.NewWritableFile(path, WriteMode::kCreateExclusive, file);
  std::unique_ptr<wal::LogWriter> replacement;
  if (status.ok())
    status = wal::LogWriter::Create(std::move(file), replacement);
  if (status.ok()) status = replacement->Sync();
  if (status.ok()) status = env_.SyncDir(directory_);
  if (status.ok()) status = publisher_->PublishPrepared(publication);
  if (!status.ok()) return status;

  // No outstanding prepared nodes can exist while the worker holds writer_mu_.
  status = view_.active->Freeze();
  if (!status.ok()) return status;
  writer_ = std::move(replacement);
  auto authority = publisher_->authority();
  {
    const std::lock_guard<std::mutex> state(state_mu_);
    view_.sealed = std::move(view_.active);
    view_.active = std::move(fresh);
    std::swap(view_.authority, authority);
  }
  changed_.notify_all();
  return Status::OK();
}

Status RecoveredDB::BuildTables(const MemTable& frozen, SequenceNumber first,
                                metadata::Flush& edit) {
  MemTable::FrozenCursor cursor;
  auto status = frozen.Traverse(cursor);
  if (!status.ok()) return status;
  if (!cursor.Valid()) return Status::Corruption("sealed MemTable is empty");
  MemTableRecord record;
  status = cursor.Next(record);
  if (!status.ok()) return status;
  FileNumbers numbers(edit.next);
  bool more = true;
  while (more) {
    {
      const std::lock_guard<std::mutex> lock(writer_mu_);
      if (stopping_ || !terminal_.ok()) return Status::OK();
    }
    FileId id = 0;
    std::string temporary, final;
    status = numbers.Reserve(id);
    if (status.ok()) status = FileName(FileKind::kTableTemp, id, temporary);
    if (status.ok()) status = FileName(FileKind::kTable, id, final);
    if (!status.ok()) return status;
    const auto stage = Path(directory_, temporary);
    const auto installed = Path(directory_, final);
    std::unique_ptr<WritableFile> file;
    status = env_.NewWritableFile(stage, WriteMode::kCreateExclusive, file);
    if (!status.ok()) return status;
    std::unique_ptr<table::TableBuilder> builder;
    status = table::TableBuilder::Create(*file, table_options_, builder);
    if (!status.ok()) return status;
    while (more) {
      table::TableAddResult result;
      status = builder->Add(record.internal_key, record.value, result);
      if (!status.ok()) return status;
      if (result == table::TableAddResult::kFull) break;
      more = cursor.Valid();
      if (more) {
        status = cursor.Next(record);
        if (!status.ok()) return status;
      }
    }
    table::TableProperties properties;
    status = builder->Finish(properties);
    if (!status.ok()) return status;
    builder.reset();
    std::uint64_t size = 0;
    status = file->Size(size);
    if (!status.ok()) return status;
    if (size != properties.file_size)
      return Status::IOError("flush output extent mismatch");
    edit.tables.push_back({id, size, first, edit.through, properties.entries,
                           properties.min_sequence, properties.max_sequence,
                           std::move(properties.smallest),
                           std::move(properties.largest)});
    status = file->Sync();
    if (status.ok()) status = file->Close();
    std::vector<std::string> names;
    if (status.ok()) status = env_.GetChildren(directory_, names);
    if (status.ok() && Has(names, final))
      return Status::Corruption("flush output name is occupied");
    if (!status.ok()) return status;
    {
      // Streaming and file Sync are independent of the writer. Namespace
      // publication is serialized so a latched write failure can stop it.
      const std::lock_guard<std::mutex> lock(writer_mu_);
      if (stopping_ || !terminal_.ok()) return Status::OK();
      try {
        status = env_.Rename(stage, installed);
      } catch (const std::bad_alloc&) {
        status = Status::ResourceExhausted();
      } catch (const std::length_error&) {
        status = Status::ResourceExhausted();
      } catch (...) {
        status = Status::IOError();
      }
      if (!status.ok()) return Latch(std::move(status));
    }
  }
  edit.next = numbers.floor();
  return Status::OK();
}

void RecoveredDB::Retire(const std::string& path) noexcept {
  Status removed;
  Status synced;
  try {
    removed = env_.DeleteFile(path);
  } catch (...) {
    removed = Status::IOError();
  }
  // Even an unsuccessful return may have removed the name.
  try {
    synced = env_.SyncDir(directory_);
  } catch (...) {
    synced = Status::IOError();
  }
  if (cleanup_.ok() && !removed.ok() && !removed.IsNotFound())
    cleanup_ = std::move(removed);
  if (cleanup_.ok() && !synced.ok()) cleanup_ = std::move(synced);
}

void RecoveredDB::Worker() noexcept {
  std::unique_lock<std::mutex> lock(writer_mu_);
  try {
    for (;;) {
      changed_.wait(lock, [&] {
        return stopping_ || !terminal_.ok() || view_.sealed || NeedsRotation();
      });
      if (stopping_ || !terminal_.ok()) return;

      if (!view_.sealed) {
        auto status = Rotate();
        if (!status.ok()) {
          Latch(std::move(status));
          return;
        }
        Observe(LifecycleHooks::Stage::kRotated);
      }
      auto frozen = view_.sealed;
      const auto& version = *view_.authority.version;
      const auto first = version.flushed + 1;
      metadata::Flush edit{
          version.sealed, version.active, version.through, version.next, {}};
      std::string name;
      auto status = FileName(FileKind::kWal, edit.sealed, name);
      if (!status.ok()) {
        Latch(std::move(status));
        return;
      }
      const auto retired = Path(directory_, name);

      lock.unlock();
      try {
        Observe(LifecycleHooks::Stage::kBeforeBuild);
        status = BuildTables(*frozen, first, edit);
        Observe(LifecycleHooks::Stage::kBeforeInstall);
      } catch (const std::bad_alloc&) {
        status = Status::ResourceExhausted();
      } catch (const std::length_error&) {
        status = Status::ResourceExhausted();
      } catch (...) {
        status = Status::IOError();
      }
      lock.lock();
      if (stopping_ || !terminal_.ok()) return;
      if (!status.ok()) {
        Latch(std::move(status));
        return;
      }

      status = env_.SyncDir(directory_);
      if (status.ok()) status = publisher_->PublishFlush(edit);
      if (!status.ok()) {
        Latch(std::move(status));
        return;
      }
      auto authority = publisher_->authority();
      {
        const std::lock_guard<std::mutex> state(state_mu_);
        view_.sealed.reset();  // frozen holds a pin until outside this lock.
        std::swap(view_.authority, authority);
      }
      Observe(LifecycleHooks::Stage::kInstalled);
      changed_.notify_all();
      Retire(retired);
    }
  } catch (const std::bad_alloc&) {
    if (terminal_.ok()) terminal_ = Status::ResourceExhausted();
  } catch (const std::length_error&) {
    if (terminal_.ok()) terminal_ = Status::ResourceExhausted();
  } catch (...) {
    if (terminal_.ok()) terminal_ = Status::IOError();
  }
  changed_.notify_all();
}

Status RecoveredDB::WaitForFlush(SequenceNumber through) {
  std::unique_lock<std::mutex> lock(writer_mu_);
  if (!publisher_ || through > view_.committed)
    return Status::InvalidArgument();
  changed_.wait(lock, [&] {
    return stopping_ || !terminal_.ok() ||
           view_.authority.version->flushed >= through;
  });
  if (view_.authority.version->flushed >= through) return Status::OK();
  return terminal_.ok() ? Status::IOError("M2 writer stopping") : terminal_;
}

Status RecoveredDB::Close() noexcept {
  {
    const std::lock_guard<std::mutex> lock(writer_mu_);
    if (stopping_) return Status::OK();
    stopping_ = true;
    Observe(LifecycleHooks::Stage::kStopping);
    changed_.notify_all();
  }
  if (worker_.joinable()) worker_.join();
  Status status;
  if (writer_) {
    try {
      status = writer_->Close();
    } catch (...) {
      status = Status::IOError();
    }
    writer_.reset();
  }
  publisher_.reset();
  view_ = {};
  lock_.reset();
  return status;
}

RecoveredDB::~RecoveredDB() noexcept { static_cast<void>(Close()); }

}  // namespace lsmkv::m2
