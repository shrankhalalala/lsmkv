#ifndef LSMKV_METADATA_VERSION_H_
#define LSMKV_METADATA_VERSION_H_

#include <memory>
#include <vector>

#include "lsmkv/env.h"
#include "metadata/format.h"

namespace lsmkv::metadata {

struct Version {
  SequenceNumber flushed = 0;
  FileId active = 0;
  FileId sealed = 0;
  SequenceNumber through = 0;
  FileId next = 0;
  std::vector<TableFile> tables;

  SequenceNumber seed() const noexcept { return sealed ? through : flushed; }
};
using VersionPin = std::shared_ptr<const Version>;

struct Flush {
  FileId sealed;
  FileId active;
  SequenceNumber through;
  FileId next;
  std::vector<TableFile> tables;
};

enum class EditKind { kSnapshot, kRotate, kFlush };
struct ReplayResult {
  VersionPin version;
  std::uint64_t snapshot_end = 0;
  // With a prior root supplied, counts only the complete edits after its E.
  std::uint64_t edits = 0;
  EditKind last = EditKind::kSnapshot;
};

bool InitialVersion(const Version& version) noexcept;
Status PrepareSnapshot(FileId manifest, const Version& version,
                       VersionPin& output);
// The prior Version has already been validated by replay or preparation.
Status PrepareEdit(const Version& prior, const Rotate& rotate,
                   VersionPin& output);
Status PrepareEdit(const Version& prior, const Flush& flush,
                   VersionPin& output);
bool ValidFence(const Root& root, const Version& version) noexcept;

// If prior is provided it names the same manifest with E <= root.E. The
// prior E must be a complete transaction boundary with a consistent fence.
Status Replay(const RandomAccessFile& file, const Root& root, const Root* prior,
              ReplayResult& output);

}  // namespace lsmkv::metadata

#endif
