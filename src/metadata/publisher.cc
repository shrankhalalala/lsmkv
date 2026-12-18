#include "metadata/publisher.h"

#include <algorithm>
#include <array>
#include <exception>
#include <filesystem>
#include <new>
#include <stdexcept>
#include <utility>

#include "util/posix_io.h"
#include "wal/log_writer.h"

namespace lsmkv::metadata {
namespace {

std::string Path(const std::string& directory, std::string_view name) {
  return (std::filesystem::path(directory) / name).string();
}

bool Contains(const std::vector<std::string>& names, std::string_view name) {
  return std::find(names.begin(), names.end(), name) != names.end();
}

FileId ObservedFloor(const Version& version,
                     const std::vector<std::string>& names) noexcept {
  FileNumbers observed(version.next);
  for (const auto& name : names) observed.Observe(name);
  return observed.floor();
}

Status RefreshCapacity(const Authority& authority,
                       const std::vector<std::string>& names) {
  if (authority.root.publication == UINT64_MAX ||
      ObservedFloor(*authority.version, names) == kExhaustedFileFloor) {
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

// Convert an escaping Env exception without losing the diagnostic or risking
// another exception before the publication latch can be set.
Status EnvException() noexcept {
  try {
    throw;
  } catch (const std::exception& error) {
    try {
      return Status::IOError(error.what());
    } catch (...) {
      return Status::IOError();
    }
  } catch (...) {
    return Status::IOError();
  }
}

Status Required(Status status) {
  if (status.IsNotFound() || status.IsInvalidArgument())
    return Status::Corruption("missing or nonregular metadata file");
  return status;
}

Status ReadRoot(Env& env, const std::string& path, RootKind kind,
                Root& output) {
  std::unique_ptr<RandomAccessFile> file;
  auto status = env.NewRandomAccessFile(path, file);
  if (!status.ok()) return status;
  std::uint64_t size = 0;
  status = file->Size(size);
  if (!status.ok()) return status;
  if (size != kRootSize) return Status::Corruption("root size");
  std::array<char, kRootSize> buffer{};
  std::size_t read = 0;
  status = file->ReadAt(0, buffer.data(), buffer.size(), read);
  if (!status.ok()) return status;
  if (read != buffer.size()) return Status::Corruption("short root read");
  status = file->Close();
  return status.ok()
             ? DecodeRoot(kind, Slice(buffer.data(), buffer.size()), output)
             : status;
}

bool Advanced(const Root& old, const Root& next) {
  return next.durable > old.durable && next.wal_end > old.wal_end;
}

bool SameFence(const Root& a, const Root& b) {
  return a.active == b.active && a.durable == b.durable &&
         a.wal_end == b.wal_end;
}

bool ValidSuccessor(const Root& old, const Root& next,
                    const ReplayResult& replay) {
  if (old.manifest < next.manifest)
    return next.active == old.active && replay.snapshot_end == next.extent &&
           (SameFence(old, next) || Advanced(old, next));
  if (old.manifest != next.manifest) return false;
  if (old.extent == next.extent)
    return old.active == next.active && Advanced(old, next);
  if (old.extent > next.extent || replay.edits != 1) return false;
  if (replay.last == EditKind::kFlush) return SameFence(old, next);
  return replay.last == EditKind::kRotate && next.active > old.active &&
         replay.version->sealed == old.active &&
         next.durable == replay.version->through &&
         next.durable >= old.durable && next.wal_end == 0;
}

bool InitialTuple(const Root& r) {
  return r.publication == 1 && r.manifest == 2 &&
         r.extent == kBootstrapExtent && r.active == 1;
}

bool InitialNames(const std::vector<std::string>& names, bool pending) {
  if (!Contains(names, "LOCK") || !Contains(names, "000001.log")) return false;
  for (const auto& name : names) {
    if (name == "LOCK" || name == "000001.log" || name == "MANIFEST-000002" ||
        name == "MANIFEST-000002.tmp" || name == "CURRENT.tmp")
      continue;
    if (!pending || (name != "CURRENT" && name != "CURRENT.guard.tmp")) {
      return false;
    }
  }
  return true;
}

bool PreservesInventory(const Version& old, const Version& next) {
  return old.active == next.active && old.sealed == next.sealed &&
         old.flushed == next.flushed && old.through == next.through &&
         old.tables == next.tables;
}

Status ReplayFile(Env& env, const std::string& path, const Root& root,
                  const Root* prior, bool exact, ReplayResult& result) {
  std::unique_ptr<RandomAccessFile> file;
  auto status = Required(env.NewRandomAccessFile(path, file));
  if (!status.ok()) return status;
  if (exact) {
    std::uint64_t size = 0;
    status = file->Size(size);
    if (!status.ok()) return status;
    if (size != root.extent)
      return Status::Corruption("bootstrap manifest extent");
  }
  status = Replay(*file, root, prior, result);
  return status.ok() ? file->Close() : status;
}

Status CheckSize(const RandomAccessFile& file, std::uint64_t expected) {
  std::uint64_t size = 0;
  auto status = file.Size(size);
  if (status.ok() && size != expected)
    return Status::IOError("metadata append extent mismatch");
  return status;
}

Status RemoveStage(Env& env, const std::vector<std::string>& names,
                   const std::string& path, std::string_view basename) {
  if (!Contains(names, basename)) return Status::OK();
  return env.DeleteFile(path);
}

class ManifestRecords {
 public:
  ManifestRecords(const Version& version, const Flush* flush)
      : version_(version), flush_(flush) {}

  Status Walk(std::uint64_t& end, wal::LogWriter* writer) {
    const auto& tables = flush_ ? flush_->tables : version_.tables;
    const auto count = static_cast<std::uint64_t>(tables.size());
    auto status = flush_
                      ? Emit(FlushBegin{flush_->sealed, flush_->active,
                                        flush_->through, flush_->next, count},
                             end, writer)
                      : Emit(SnapshotBegin{version_.flushed, version_.active,
                                           version_.sealed, version_.through,
                                           version_.next, count},
                             end, writer);
    for (const auto& table : tables) {
      if (!status.ok()) return status;
      status = EncodeDescriptorInto(flush_ != nullptr, table, scratch_);
      if (status.ok()) status = Write(end, writer);
    }
    if (!status.ok()) return status;
    return flush_ ? Emit(FlushCommit{flush_->sealed, flush_->through, count},
                         end, writer)
                  : Emit(SnapshotEnd{count}, end, writer);
  }

 private:
  Status Emit(const Record& record, std::uint64_t& end,
              wal::LogWriter* writer) {
    const auto status = EncodeRecordInto(record, scratch_);
    return status.ok() ? Write(end, writer) : status;
  }
  Status Write(std::uint64_t& end, wal::LogWriter* writer) {
    auto status = wal::RecordEnd(end, scratch_.size(), end);
    if (status.ok() && writer) status = writer->Append(Slice(scratch_));
    return status;
  }

  const Version& version_;
  const Flush* flush_;
  std::string scratch_;
};

Status WriteManifest(Env& env, const std::string& path, WriteMode mode,
                     std::uint64_t start, std::uint64_t expected,
                     ManifestRecords& records) {
  std::unique_ptr<WritableFile> file;
  auto status = env.NewWritableFile(path, mode, file);
  if (!status.ok()) return status;
  const auto* handle = file.get();
  std::unique_ptr<wal::LogWriter> writer;
  status = wal::LogWriter::AtValidatedOffset(std::move(file), start, writer);
  if (!status.ok()) return status;
  auto end = start;
  status = records.Walk(end, writer.get());
  if (status.ok() && end != expected)
    return Status::IOError("unexpected planned extent");
  if (status.ok()) status = CheckSize(*handle, expected);
  if (status.ok()) status = writer->Sync();
  if (status.ok()) status = writer->Close();
  return status;
}

}  // namespace

Status ReadAuthority(Env& env, const std::string& directory,
                     Authority& output) try {
  if (directory.empty()) return Status::InvalidArgument();
  Root current, guard;
  const auto current_status =
      ReadRoot(env, Path(directory, "CURRENT"), RootKind::kCurrent, current);
  if (!current_status.ok() && !current_status.IsNotFound())
    return Required(current_status);
  if (current_status.IsNotFound()) {
    std::vector<std::string> names;
    const auto status = env.GetChildren(directory, names);
    if (!status.ok()) return status;
    if (Contains(names, "CURRENT") || Contains(names, "CURRENT.guard") ||
        Contains(names, "CURRENT.guard.tmp")) {
      return Status::Corruption("guard evidence without CURRENT");
    }
    output = {};
    return Status::OK();
  }
  const auto guard_status =
      ReadRoot(env, Path(directory, "CURRENT.guard"), RootKind::kGuard, guard);
  if (!guard_status.ok() && !guard_status.IsNotFound())
    return Required(guard_status);
  if ((current.publication == 1 && !InitialTuple(current)) ||
      (guard_status.ok() && guard.publication == 1 && !InitialTuple(guard))) {
    return Status::Corruption("invalid publication-one tuple");
  }

  RootState state = RootState::kSettled;
  const Root* prior = nullptr;
  if (guard_status.IsNotFound()) {
    if (!InitialTuple(current)) {
      return Status::Corruption("missing guard outside bootstrap");
    }
    std::vector<std::string> names;
    auto status = env.GetChildren(directory, names);
    if (!status.ok()) return status;
    if (!InitialNames(names, true))
      return Status::Corruption("invalid bootstrap namespace");
    state = RootState::kBootstrapPending;
  } else if (current.publication == guard.publication) {
    if (!(current == guard))
      return Status::Corruption("CURRENT and guard disagree");
  } else {
    if (current.publication < guard.publication ||
        current.publication - guard.publication != 1 ||
        current.manifest < guard.manifest ||
        (current.manifest == guard.manifest && current.extent < guard.extent)) {
      return Status::Corruption("invalid publication successor");
    }
    if (current.manifest == guard.manifest) prior = &guard;
    state = RootState::kPending;
  }

  std::string name;
  auto status = FileName(FileKind::kManifest, current.manifest, name);
  if (!status.ok()) return status;
  ReplayResult replay;
  status = ReplayFile(env, Path(directory, name), current, prior,
                      state == RootState::kBootstrapPending, replay);
  if (!status.ok()) return status;
  if (current.publication == 1 && !InitialVersion(*replay.version))
    return Status::Corruption("invalid bootstrap snapshot");
  if (state == RootState::kPending && !ValidSuccessor(guard, current, replay))
    return Status::Corruption("invalid successor metadata");
  output = {state, current, std::move(replay.version)};
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (...) {
  return EnvException();
}

Publisher::Publisher(Env& env, std::string directory, Authority authority)
    : env_(env),
      directory_(std::move(directory)),
      parent_(Path(directory_, "..")),
      current_(Path(directory_, "CURRENT")),
      current_temp_(Path(directory_, "CURRENT.tmp")),
      guard_(Path(directory_, "CURRENT.guard")),
      guard_temp_(Path(directory_, "CURRENT.guard.tmp")),
      authority_(std::move(authority)),
      needs_refresh_(authority_.state != RootState::kAbsent) {}

Status Publisher::Open(Env& env, const std::string& directory,
                       std::unique_ptr<Publisher>& output) try {
  Authority authority;
  auto status = ReadAuthority(env, directory, authority);
  if (status.ok())
    output.reset(new Publisher(env, directory, std::move(authority)));
  return status;
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status Publisher::ObserveFileNumbers(FileNumbers& numbers) const try {
  std::vector<std::string> names;
  const auto status = env_.GetChildren(directory_, names);
  if (!status.ok()) return status;
  auto observed = numbers;
  if (authority_.version) observed.RaiseFloor(authority_.version->next);
  for (const auto& name : names) observed.Observe(name);
  numbers = observed;
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (...) {
  return EnvException();
}

Status Publisher::Latch(Status status) {
  if (terminal_.ok()) terminal_ = std::move(status);
  try {
    return terminal_;
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return Status::ResourceExhausted();
  }
}

Status Publisher::HealthySettled() const {
  if (!terminal_.ok()) return terminal_;
  if (authority_.state != RootState::kSettled)
    return Status::InvalidArgument("publication requires settled metadata");
  if (authority_.root.publication == UINT64_MAX)
    return Status::ResourceExhausted();
  if (needs_refresh_)
    return Status::InvalidArgument("rooted reopen requires manifest refresh");
  return Status::OK();
}

Status Publisher::Replace(const std::string& temp, const std::string& final,
                          Slice bytes) {
  std::unique_ptr<WritableFile> file;
  auto status = env_.NewWritableFile(temp, WriteMode::kCreateExclusive, file);
  if (status.ok()) status = file->Append(bytes);
  if (status.ok()) status = CheckSize(*file, bytes.size());
  if (status.ok()) status = file->Sync();
  if (status.ok()) status = file->Close();
  if (status.ok()) status = env_.Rename(temp, final);
  if (status.ok()) status = env_.SyncDir(directory_);
  return status;
}

Status Publisher::Finish(Root next, VersionPin version, Slice current,
                         Slice guard) {
  auto status = Replace(current_temp_, current_, current);
  if (status.ok()) status = Replace(guard_temp_, guard_, guard);
  if (!status.ok()) return Latch(std::move(status));
  authority_ = {RootState::kSettled, next, std::move(version)};
  needs_refresh_ = false;
  return Status::OK();
}

Status Publisher::ClearRootStaging() {
  bool writing = false;
  try {
    if (!terminal_.ok()) return terminal_;
    if (authority_.state == RootState::kPending ||
        authority_.state == RootState::kBootstrapPending)
      return Status::InvalidArgument("settle pending guard first");
    std::vector<std::string> names;
    auto status = env_.GetChildren(directory_, names);
    if (!status.ok()) return status;
    std::string bootstrap_stage;
    if (authority_.state == RootState::kAbsent) {
      if (!InitialNames(names, false))
        return Status::Corruption("invalid bootstrap namespace");
      if (Contains(names, "MANIFEST-000002")) {
        const Root bootstrap{1, 2, kBootstrapExtent, 1, 0, 0};
        ReplayResult replay;
        status = ReplayFile(env_, Path(directory_, "MANIFEST-000002"),
                            bootstrap, nullptr, true, replay);
        if (!status.ok()) return status;
        if (!InitialVersion(*replay.version))
          return Status::Corruption("invalid surviving bootstrap manifest");
      }
      bootstrap_stage = Path(directory_, "MANIFEST-000002.tmp");
    } else {
      if (!needs_refresh_)
        return Status::InvalidArgument("staging cleanup requires a reopen");
      status = RefreshCapacity(authority_, names);
      if (!status.ok()) return status;
    }
    writing = true;
    status = RemoveStage(env_, names, current_temp_, "CURRENT.tmp");
    if (status.ok())
      status = RemoveStage(env_, names, guard_temp_, "CURRENT.guard.tmp");
    if (status.ok() && !bootstrap_stage.empty())
      status = RemoveStage(env_, names, bootstrap_stage, "MANIFEST-000002.tmp");
    return status.ok() ? status : Latch(std::move(status));
  } catch (const std::bad_alloc&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (...) {
    auto status = EnvException();
    return writing ? Latch(std::move(status)) : std::move(status);
  }
}

Status Publisher::SettlePending() {
  bool writing = false;
  try {
    if (!terminal_.ok()) return terminal_;
    if (authority_.state != RootState::kPending &&
        authority_.state != RootState::kBootstrapPending)
      return Status::InvalidArgument();
    std::string guard;
    auto status = EncodeRoot(RootKind::kGuard, authority_.root, guard);
    if (!status.ok()) return status;
    std::vector<std::string> names;
    status = env_.GetChildren(directory_, names);
    if (!status.ok()) return status;
    status = RefreshCapacity(authority_, names);
    if (!status.ok()) return status;
    writing = true;
    status = env_.SyncDir(directory_);
    if (status.ok()) status = env_.SyncDir(parent_);
    if (status.ok())
      status = RemoveStage(env_, names, guard_temp_, "CURRENT.guard.tmp");
    if (status.ok()) status = Replace(guard_temp_, guard_, Slice(guard));
    if (!status.ok()) return Latch(std::move(status));
    authority_.state = RootState::kSettled;
    return Status::OK();
  } catch (const std::bad_alloc&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (...) {
    auto status = EnvException();
    return writing ? Latch(std::move(status)) : std::move(status);
  }
}

Status Publisher::PublishSnapshot(FileId manifest, const Version& version,
                                  SequenceNumber durable,
                                  std::uint64_t wal_end) {
  bool writing = false;
  try {
    if (!terminal_.ok()) return terminal_;
    const auto initial = authority_.state == RootState::kAbsent;
    if (!initial && authority_.state != RootState::kSettled)
      return Status::InvalidArgument("settle pending guard first");
    if (!initial && !needs_refresh_)
      return Status::InvalidArgument(
          "manifest refresh requires a rooted reopen");
    Root next{0, manifest, 0, version.active, durable, wal_end};
    auto status =
        NextPublication(authority_.root.publication, next.publication);
    if (!status.ok()) return status;
    std::vector<std::string> names;
    status = env_.GetChildren(directory_, names);
    if (!status.ok()) return status;
    if (initial) {
      if (manifest != 2 || !InitialVersion(version))
        return Status::InvalidArgument();
      if (!InitialNames(names, false))
        return Status::Corruption("invalid bootstrap namespace");
    } else {
      const auto observed = ObservedFloor(*authority_.version, names);
      if (observed == kExhaustedFileFloor) return Status::ResourceExhausted();
      if (manifest < observed || version.next <= manifest ||
          !PreservesInventory(*authority_.version, version) ||
          (!SameFence(authority_.root, next) &&
           !Advanced(authority_.root, next))) {
        return Status::InvalidArgument("invalid refresh candidate");
      }
    }
    VersionPin candidate;
    status = PrepareSnapshot(manifest, version, candidate);
    if (!status.ok()) return status;
    if (!ValidFence(next, *candidate))
      return Status::InvalidArgument("invalid WAL fence");

    ManifestRecords records(*candidate, nullptr);
    status = records.Walk(next.extent, nullptr);
    if (!status.ok()) return status;
    std::string current, guard, basename, stage_name;
    status = EncodeRoot(RootKind::kCurrent, next, current);
    if (status.ok()) status = EncodeRoot(RootKind::kGuard, next, guard);
    if (status.ok()) status = FileName(FileKind::kManifest, manifest, basename);
    if (status.ok())
      status = FileName(FileKind::kManifestTemp, manifest, stage_name);
    if (!status.ok()) return status;
    const auto final = Path(directory_, basename);
    const auto stage = Path(directory_, stage_name);
    const bool reuse = Contains(names, basename);
    if (reuse) {
      // A surviving final bootstrap manifest is the only reusable numbered
      // artifact.
      if (!initial)
        return Status::InvalidArgument("manifest name already in use");
      ReplayResult replay;
      status = ReplayFile(env_, final, next, nullptr, true, replay);
      if (!status.ok()) return status;
      if (!InitialVersion(*replay.version))
        return Status::Corruption("invalid surviving bootstrap manifest");
    }

    writing = true;
    if (initial) status = env_.SyncDir(parent_);
    if (status.ok() && !reuse) {
      // Exclusivity is supplied by LOCK plus a checked vacant final name.
      status = WriteManifest(env_, stage, WriteMode::kCreateExclusive, 0,
                             next.extent, records);
      if (status.ok()) status = env_.Rename(stage, final);
    }
    if (status.ok()) status = env_.SyncDir(directory_);
    if (!status.ok()) return Latch(std::move(status));
    return Finish(next, std::move(candidate), Slice(current), Slice(guard));
  } catch (const std::bad_alloc&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (...) {
    auto status = EnvException();
    return writing ? Latch(std::move(status)) : std::move(status);
  }
}

Status Publisher::PrepareRoot(Root next, VersionPin version,
                              Prepared& output) const {
  auto status = EncodeRoot(RootKind::kCurrent, next, output.current_);
  if (status.ok()) status = EncodeRoot(RootKind::kGuard, next, output.guard_);
  if (!status.ok()) return status;
  output.prior_ = authority_.root;
  output.next_ = next;
  output.version_ = std::move(version);
  output.owner_ = this;
  return Status::OK();
}

Status Publisher::PrepareFence(SequenceNumber durable, std::uint64_t wal_end,
                               Prepared& output) const try {
  output.owner_ = nullptr;
  auto status = HealthySettled();
  if (!status.ok()) return status;
  auto next = authority_.root;
  status = NextPublication(next.publication, next.publication);
  if (!status.ok()) return status;
  next.durable = durable;
  next.wal_end = wal_end;
  if (!Advanced(authority_.root, next) ||
      !ValidFence(next, *authority_.version))
    return Status::InvalidArgument("invalid WAL fence progression");
  output.manifest_.clear();
  output.record_.clear();
  return PrepareRoot(next, authority_.version, output);
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status Publisher::PrepareRotate(const Rotate& rotate, Prepared& output) const
    try {
  output.owner_ = nullptr;
  auto status = HealthySettled();
  if (!status.ok()) return status;
  auto next = authority_.root;
  status = NextPublication(next.publication, next.publication);
  if (!status.ok()) return status;
  VersionPin version;
  status = PrepareEdit(*authority_.version, rotate, version);
  if (!status.ok()) return status;
  if (rotate.through < next.durable)
    return Status::InvalidArgument("sealed WAL fence regressed");
  next.active = version->active;
  next.durable = rotate.through;
  next.wal_end = 0;
  if (!ValidFence(next, *version))
    return Status::InvalidArgument("invalid edit fence");
  std::string name;
  status = FileName(FileKind::kManifest, next.manifest, name);
  if (!status.ok()) return status;
  output.manifest_ = Path(directory_, name);
  status = EncodeRecordInto(rotate, output.record_);
  if (status.ok())
    status = wal::RecordEnd(next.extent, output.record_.size(), next.extent);
  return status.ok() ? PrepareRoot(next, std::move(version), output) : status;
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status Publisher::PublishPrepared(Prepared& prepared) {
  bool writing = false;
  try {
    auto status = HealthySettled();
    if (!status.ok()) return status;
    if (prepared.owner_ != this || !(authority_.root == prepared.prior_))
      return Status::InvalidArgument("stale prepared publication");
    prepared.owner_ = nullptr;
    writing = true;
    if (!prepared.record_.empty()) {
      std::unique_ptr<WritableFile> file;
      status = env_.NewWritableFile(prepared.manifest_,
                                    WriteMode::kAppendExisting, file);
      std::unique_ptr<wal::LogWriter> writer;
      if (status.ok())
        status = wal::LogWriter::AtValidatedOffset(
            std::move(file), prepared.prior_.extent, writer);
      if (status.ok())
        status = writer->AppendChecked(Slice(prepared.record_),
                                       prepared.next_.extent);
      if (status.ok()) status = writer->Sync();
      if (status.ok()) status = writer->Close();
      if (!status.ok()) return Latch(Required(std::move(status)));
    }
    return Finish(prepared.next_, std::move(prepared.version_),
                  Slice(prepared.current_), Slice(prepared.guard_));
  } catch (const std::bad_alloc&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (...) {
    auto status = EnvException();
    return writing ? Latch(std::move(status)) : std::move(status);
  }
}

Status Publisher::PublishFence(SequenceNumber durable, std::uint64_t wal_end) {
  Prepared prepared;
  auto status = PrepareFence(durable, wal_end, prepared);
  return status.ok() ? PublishPrepared(prepared) : status;
}

Status Publisher::PublishRotate(const Rotate& rotate) {
  Prepared prepared;
  auto status = PrepareRotate(rotate, prepared);
  return status.ok() ? PublishPrepared(prepared) : status;
}

Status Publisher::PublishEdit(VersionPin version, const Flush& flush) {
  bool writing = false;
  try {
    auto next = authority_.root;
    auto status = NextPublication(next.publication, next.publication);
    if (!status.ok()) return status;
    if (!ValidFence(next, *version))
      return Status::InvalidArgument("invalid edit fence");
    const auto start = next.extent;
    ManifestRecords records(*version, &flush);
    status = records.Walk(next.extent, nullptr);
    if (!status.ok()) return status;
    std::string current, guard, name;
    status = EncodeRoot(RootKind::kCurrent, next, current);
    if (status.ok()) status = EncodeRoot(RootKind::kGuard, next, guard);
    if (status.ok())
      status = FileName(FileKind::kManifest, next.manifest, name);
    if (!status.ok()) return status;
    const auto path = Path(directory_, name);
    writing = true;
    status = WriteManifest(env_, path, WriteMode::kAppendExisting, start,
                           next.extent, records);
    if (!status.ok()) return Latch(Required(std::move(status)));
    return Finish(next, std::move(version), Slice(current), Slice(guard));
  } catch (const std::bad_alloc&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (const std::length_error&) {
    return writing ? Latch(Status::ResourceExhausted())
                   : Status::ResourceExhausted();
  } catch (...) {
    auto status = EnvException();
    return writing ? Latch(std::move(status)) : std::move(status);
  }
}

Status Publisher::PublishFlush(const Flush& flush) try {
  auto status = HealthySettled();
  if (!status.ok()) return status;
  VersionPin candidate;
  status = PrepareEdit(*authority_.version, flush, candidate);
  return status.ok() ? PublishEdit(std::move(candidate), flush) : status;
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

}  // namespace lsmkv::metadata
