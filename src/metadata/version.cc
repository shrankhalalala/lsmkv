#include "metadata/version.h"

#include <iterator>
#include <new>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include "wal/log_reader.h"

namespace lsmkv::metadata {
namespace {

bool ValidHeader(FileId manifest, const Version& v) {
  return ValidFileId(manifest) && ValidFileId(v.active) &&
         manifest != v.active && manifest != v.sealed && v.active < v.next &&
         manifest < v.next && v.flushed <= kMaxSequenceNumber &&
         (v.sealed == 0 ? v.through == 0
                        : v.sealed < v.active && v.flushed < v.through &&
                              v.through <= kMaxSequenceNumber);
}

// Verify a dense partition of [first,last] in one pass. The edit path
// separately checks the allocated ID range, which excludes all earlier IDs.
bool ValidBands(const std::vector<TableFile>& tables, SequenceNumber first,
                SequenceNumber last, FileId floor, FileId ceiling) {
  SequenceNumber expected = first;
  const TableFile* previous = nullptr;
  std::uint64_t remaining = 0;
  for (const auto& table : tables) {
    if (!ValidTable(table) || table.file < floor || table.file >= ceiling)
      return false;
    if (remaining == 0) {
      if (table.first != expected || table.last > last) return false;
      remaining = table.last - table.first + 1;
      expected = table.last + 1;  // Stored sequences are at most 56 bits.
    } else if (table.first != previous->first || table.last != previous->last ||
               table.file <= previous->file ||
               InternalKeyComparator{}.Compare(Slice(previous->largest),
                                               Slice(table.smallest)) >= 0) {
      return false;
    }
    if (table.entries > remaining) return false;
    remaining -= table.entries;
    previous = &table;
  }
  // Completed bands cannot be opened again. An empty interval has no files.
  return remaining == 0 && expected == last + 1;
}

bool ValidSnapshot(FileId manifest, const Version& v) {
  if (!ValidHeader(manifest, v) ||
      !ValidBands(v.tables, 1, v.flushed, 1, v.next))
    return false;
  std::unordered_set<FileId> ids{manifest, v.active};
  if (v.sealed) ids.insert(v.sealed);
  for (const auto& table : v.tables) {
    if (!ids.insert(table.file).second) return false;
  }
  return true;
}

bool ApplyRotate(Version& version, const Rotate& r) {
  if (version.sealed != 0 || r.old_active != version.active ||
      !ValidFileId(r.new_active) || r.new_active < version.next ||
      r.next <= r.new_active || r.through <= version.flushed ||
      r.through > kMaxSequenceNumber) {
    return false;
  }
  version.sealed = r.old_active;
  version.active = r.new_active;
  version.through = r.through;
  version.next = r.next;
  return true;
}

bool ValidFlush(const Version& v, const FlushBegin& begin) {
  return v.sealed != 0 && begin.sealed == v.sealed &&
         begin.active == v.active && begin.through == v.through &&
         begin.next > v.next && begin.count != 0 &&
         begin.count <= v.through - v.flushed;
}

bool ValidGeneration(const Version& v, const FlushBegin& begin,
                     const std::vector<TableFile>& tables) {
  if (!ValidFlush(v, begin) || begin.count != tables.size() ||
      !ValidBands(tables, v.flushed + 1, v.through, v.next, begin.next)) {
    return false;
  }
  // ValidBands permits multiple bands for snapshots. A flush has exactly one.
  return tables.front().first == v.flushed + 1 &&
         tables.front().last == v.through;
}

void ApplyFlush(Version& version, FileId next) {
  version.flushed = version.through;
  version.sealed = 0;
  version.through = 0;
  version.next = next;
}

enum class Phase { kBegin, kSnapshot, kReady, kFlush };

class ReplayState {
 public:
  explicit ReplayState(FileId manifest) : manifest_(manifest) {}

  bool Apply(Record&& record, std::uint64_t end) {
    switch (phase_) {
      case Phase::kBegin: {
        const auto* begin = std::get_if<SnapshotBegin>(&record);
        if (!begin) return false;
        version_ = {begin->flushed, begin->active, begin->sealed,
                    begin->through, begin->next,   {}};
        if (!ValidHeader(manifest_, version_) ||
            begin->count > version_.flushed)
          return false;
        count_ = begin->count;
        phase_ = Phase::kSnapshot;
        return true;
      }
      case Phase::kSnapshot: {
        if (auto* table = std::get_if<SnapshotTable>(&record)) {
          if (version_.tables.size() >= count_) return false;
          version_.tables.push_back(std::move(table->table));
          return true;
        }
        const auto* finish = std::get_if<SnapshotEnd>(&record);
        if (!finish || finish->count != count_ ||
            version_.tables.size() != count_ ||
            !ValidSnapshot(manifest_, version_)) {
          return false;
        }
        phase_ = Phase::kReady;
        snapshot_end_ = end;
        return true;
      }
      case Phase::kReady: {
        if (const auto* rotate = std::get_if<Rotate>(&record)) {
          if (!ApplyRotate(version_, *rotate)) return false;
          last_ = EditKind::kRotate;
          ++edits_;
          return true;
        }
        const auto* flush = std::get_if<FlushBegin>(&record);
        if (!flush || !ValidFlush(version_, *flush)) return false;
        flush_ = *flush;
        phase_ = Phase::kFlush;
        return true;
      }
      case Phase::kFlush: {
        if (auto* table = std::get_if<FlushTable>(&record)) {
          if (pending_.size() >= flush_.count) return false;
          pending_.push_back(std::move(table->table));
          return true;
        }
        const auto* commit = std::get_if<FlushCommit>(&record);
        if (!commit || commit->sealed != flush_.sealed ||
            commit->through != flush_.through ||
            commit->count != flush_.count ||
            !ValidGeneration(version_, flush_, pending_)) {
          return false;
        }
        version_.tables.insert(version_.tables.end(),
                               std::make_move_iterator(pending_.begin()),
                               std::make_move_iterator(pending_.end()));
        pending_.clear();
        ApplyFlush(version_, flush_.next);
        phase_ = Phase::kReady;
        last_ = EditKind::kFlush;
        ++edits_;
        return true;
      }
    }
    return false;
  }

  bool ready() const { return phase_ == Phase::kReady; }
  Version version_;
  std::uint64_t snapshot_end_ = 0;
  std::uint64_t edits_ = 0;
  EditKind last_ = EditKind::kSnapshot;

 private:
  FileId manifest_;
  Phase phase_ = Phase::kBegin;
  std::uint64_t count_ = 0;
  FlushBegin flush_{};
  std::vector<TableFile> pending_;
};

}  // namespace

bool InitialVersion(const Version& v) noexcept {
  return v.active == 1 && v.flushed == 0 && v.sealed == 0 && v.through == 0 &&
         v.next == 3 && v.tables.empty();
}

Status PrepareSnapshot(FileId manifest, const Version& version,
                       VersionPin& output) try {
  if (!ValidSnapshot(manifest, version)) return Status::InvalidArgument();
  output = std::make_shared<const Version>(version);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status PrepareEdit(const Version& prior, const Rotate& rotate,
                   VersionPin& output) try {
  auto version = std::make_shared<Version>(prior);
  if (!ApplyRotate(*version, rotate)) return Status::InvalidArgument();
  output = std::move(version);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status PrepareEdit(const Version& prior, const Flush& flush,
                   VersionPin& output) try {
  const FlushBegin begin{flush.sealed, flush.active, flush.through, flush.next,
                         flush.tables.size()};
  if (!ValidGeneration(prior, begin, flush.tables))
    return Status::InvalidArgument();
  auto version = std::make_shared<Version>(prior);
  version->tables.insert(version->tables.end(), flush.tables.begin(),
                         flush.tables.end());
  ApplyFlush(*version, flush.next);
  output = std::move(version);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

bool ValidFence(const Root& root, const Version& version) noexcept {
  return root.active == version.active && root.durable <= kMaxSequenceNumber &&
         (root.wal_end == 0 ? root.durable == version.seed()
                            : root.durable > version.seed());
}

Status Replay(const RandomAccessFile& file, const Root& root, const Root* prior,
              ReplayResult& output) try {
  if (root.extent == 0 || root.extent > kMaxOffset ||
      !ValidFileId(root.manifest) ||
      (prior && (prior->extent == 0 || prior->extent > root.extent ||
                 prior->manifest != root.manifest))) {
    return Status::InvalidArgument();
  }
  wal::LogReader reader(file, root.extent, kMaxManifestRecord);
  ReplayState state(root.manifest);
  bool prior_seen = !prior;
  std::uint64_t prior_edits = 0;
  while (reader.last_record_end() < root.extent) {
    wal::LogRecord framed;
    auto status = reader.Next(framed);
    if (!status.ok()) return status;
    if (framed.kind != wal::ReadKind::kRecord)
      return Status::Corruption("committed extent is not a record boundary");
    Record record;
    status = DecodeRecord(Slice(framed.bytes), record);
    // Only the first record can declare the format for this stream.
    if (status.IsNotSupported() && framed.start_offset != 0)
      return Status::Corruption("interleaved manifest snapshot");
    if (!status.ok()) return status;
    if (!state.Apply(std::move(record), framed.end_offset))
      return Status::Corruption("invalid manifest transition");
    if (prior && !prior_seen && framed.end_offset >= prior->extent) {
      if (framed.end_offset != prior->extent || !state.ready() ||
          !ValidFence(*prior, state.version_) ||
          (prior->publication == 1 && !InitialVersion(state.version_))) {
        return Status::Corruption("invalid guard manifest prefix");
      }
      prior_seen = true;
      prior_edits = state.edits_;
    }
  }
  if (!prior_seen || !state.ready() || !ValidFence(root, state.version_))
    return Status::Corruption("incomplete manifest or invalid active fence");
  output = {std::make_shared<const Version>(std::move(state.version_)),
            state.snapshot_end_, state.edits_ - prior_edits, state.last_};
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
} catch (...) {
  return Status::IOError();
}

}  // namespace lsmkv::metadata
