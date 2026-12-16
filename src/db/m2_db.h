#ifndef LSMKV_DB_M2_DB_H_
#define LSMKV_DB_M2_DB_H_

#include "db/m2_wal.h"
#include "lsmkv/options.h"
#include "metadata/publisher.h"

namespace lsmkv::m2 {

// Private recovered read handle for M2.5. The immutable read view is installed
// once, at successful Open. Caller quiescence is required before destruction.
class RecoveredDB {
 public:
  static Status Open(const Options& options, const std::string& directory,
                     std::unique_ptr<RecoveredDB>& output);
  Status Get(const ReadOptions& options, Slice key, std::string& value) const;
  Status GetAt(Slice key, SequenceNumber captured, std::string& value) const;

  SequenceNumber committed() const noexcept { return wal_.sequence; }
  const metadata::Authority& authority() const noexcept { return authority_; }
  const WalPlan& wal_plan() const noexcept { return wal_; }
  const Status& cleanup_status() const noexcept { return cleanup_; }
  std::size_t replay_memory() const noexcept;

 private:
  RecoveredDB(Env& env, std::string directory);

  Env& env_;
  std::string directory_;
  // Destroy pins before releasing ownership of the directory.
  std::unique_ptr<FileLock> lock_;
  std::shared_ptr<const MemTable> active_;
  std::shared_ptr<const MemTable> sealed_;
  metadata::Authority authority_;
  WalPlan wal_;
  Status cleanup_;
};

}  // namespace lsmkv::m2

#endif  // LSMKV_DB_M2_DB_H_
