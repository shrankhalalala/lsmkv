#include "db/m2_db.h"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <new>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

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

RecoveredDB::RecoveredDB(Env& env, std::string directory)
    : env_(env), directory_(std::move(directory)) {}

Status RecoveredDB::Open(const Options& options, const std::string& path,
                         std::unique_ptr<RecoveredDB>& output) try {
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
      new RecoveredDB(*options.env, std::move(resolved)));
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
    candidate->sealed_ = std::move(sealed);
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
  if (status.ok()) status = wal->Close();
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

  candidate->active_ = std::move(active);
  candidate->authority_ = publisher->authority();
  if (rooted) candidate->cleanup_ = Cleanup(env, directory, cleanup);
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

Status RecoveredDB::Get(const ReadOptions& options, Slice key,
                        std::string& value) const {
  if (options.snapshot)
    return Status::NotSupported("public snapshots are unavailable");
  return GetAt(key, committed(), value);
}

Status RecoveredDB::GetAt(Slice key, SequenceNumber captured,
                          std::string& value) const try {
  if (key.size() > kMaxUserKeySize || captured > committed())
    return Status::InvalidArgument();
  bool found = false;
  auto status = ReadMem(active_.get(), key, captured, value, found);
  if (!status.ok() || found) return status;
  status = ReadMem(sealed_.get(), key, captured, value, found);
  if (!status.ok() || found) return status;
  const auto& files = authority_.version->tables;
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

std::size_t RecoveredDB::replay_memory() const noexcept {
  return active_->MemoryUsage() + (sealed_ ? sealed_->MemoryUsage() : 0);
}

}  // namespace lsmkv::m2
