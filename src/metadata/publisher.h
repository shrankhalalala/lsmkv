#ifndef LSMKV_METADATA_PUBLISHER_H_
#define LSMKV_METADATA_PUBLISHER_H_

#include "metadata/version.h"

namespace lsmkv::metadata {

enum class RootState { kAbsent, kSettled, kPending, kBootstrapPending };

struct Authority {
  RootState state = RootState::kAbsent;
  Root root;
  VersionPin version;
};

// Caller owns DB LOCK. This is read-only metadata inspection, not DB Open.
// Absent means no metadata authority; it does not authorize M1 adoption.
// Pending results still require validation of dependencies and WAL replay.
Status ReadAuthority(Env& env, const std::string& directory, Authority& output);

// Single writer under caller's DB LOCK and writer serialization. The caller
// validates dependencies before recovery settlement and syncs WAL/SST bytes
// and names before publishing any root that references them.
class Publisher {
 public:
  static Status Open(Env& env, const std::string& directory,
                     std::unique_ptr<Publisher>& output);

  Publisher(const Publisher&) = delete;
  Publisher& operator=(const Publisher&) = delete;

  const Authority& authority() const noexcept { return authority_; }
  const Status& terminal() const noexcept { return terminal_; }

  // Recover the allocation high-water mark without touching any files.
  Status ObserveFileNumbers(FileNumbers& numbers) const;
  // Recovery only, after caller validates dependencies/replay and preflights
  // the mandatory subsequent refresh. A surviving guard temp is discarded.
  Status SettlePending();
  // Recovery only, after caller validates authority/dependencies. Fixed
  // staging names alone never authorize publication. At bootstrap the sole
  // allowed initial manifest temp may also be discarded.
  Status ClearRootStaging();
  Status PublishSnapshot(FileId manifest, const Version& version,
                         SequenceNumber durable, std::uint64_t wal_end);
  class Prepared {
   public:
    Prepared() = default;
    Prepared(const Prepared&) = delete;
    Prepared& operator=(const Prepared&) = delete;

   private:
    friend class Publisher;
    const Publisher* owner_ = nullptr;
    Root prior_;
    Root next_;
    VersionPin version_;
    std::string current_;
    std::string guard_;
    std::string manifest_;
    std::string record_;
  };

  // Prepare checked offsets, allocations and bytes before touching a WAL.
  // Publish only after the corresponding dependency barriers, with no other
  // publication between these calls.
  Status PrepareFence(SequenceNumber durable, std::uint64_t wal_end,
                      Prepared& output) const;
  Status PrepareRotate(const Rotate& rotate, Prepared& output) const;
  Status PublishPrepared(Prepared& prepared);
  Status PublishFence(SequenceNumber durable, std::uint64_t wal_end);
  Status PublishRotate(const Rotate& rotate);
  Status PublishFlush(const Flush& flush);

 private:
  Publisher(Env& env, std::string directory, Authority authority);
  Status Latch(Status status);
  Status HealthySettled() const;
  Status Replace(const std::string& temp, const std::string& final,
                 Slice bytes);
  Status Finish(Root next, VersionPin version, Slice current, Slice guard);
  Status PrepareRoot(Root next, VersionPin version, Prepared& output) const;
  Status PublishEdit(VersionPin version, const Flush& flush);

  Env& env_;
  std::string directory_;
  std::string parent_;
  std::string current_;
  std::string current_temp_;
  std::string guard_;
  std::string guard_temp_;
  Authority authority_;
  // A rooted Open must install a fresh snapshot before admitting live edits.
  bool needs_refresh_;
  Status terminal_;
};

}  // namespace lsmkv::metadata

#endif
