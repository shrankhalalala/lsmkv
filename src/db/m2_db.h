#ifndef LSMKV_DB_M2_DB_H_
#define LSMKV_DB_M2_DB_H_

#include <condition_variable>
#include <mutex>
#include <thread>

#include "db/m2_wal.h"
#include "lsmkv/options.h"
#include "lsmkv/write_batch.h"
#include "metadata/publisher.h"
#include "table/table_builder.h"
#include "wal/log_writer.h"

namespace lsmkv::m2 {

struct LifecycleHooks {
  enum class Stage {
    kPrepared,
    kLinked,
    kBeforeCommit,
    kReadCaptured,
    kReadActive,
    kReadSealed,
    kReadTable,
    kWaiting,
    kRotated,
    kBeforeBuild,
    kBeforeInstall,
    kInstalled,
    kStopping,
  };
  // Private deterministic instrumentation. Observers may block but must not
  // reenter the DB. No observer executes under the state mutex.
  void (*observe)(void*, Stage, std::size_t) noexcept = nullptr;
  MemTable::FailPreparation fail_preparation = nullptr;
  void* context = nullptr;
};

// Private integration, independent of public DB::Open through M2.7. Both
// entry points share recovery; the live entry point starts the writer/worker.
// The owner must quiesce callers before closing or destroying the handle.
class RecoveredDB {
 public:
  static Status Open(const Options& options, const std::string& directory,
                     std::unique_ptr<RecoveredDB>& output);
  static Status OpenLive(const Options& options, const std::string& directory,
                         std::unique_ptr<RecoveredDB>& output,
                         LifecycleHooks hooks = {});
  ~RecoveredDB() noexcept;

  Status Get(const ReadOptions& options, Slice key, std::string& value) const;
  Status GetAt(Slice key, SequenceNumber captured, std::string& value) const;
  Status Put(const WriteOptions& options, Slice key, Slice value);
  Status Delete(const WriteOptions& options, Slice key);
  Status Write(const WriteOptions& options, const WriteBatch& batch);
  Status Close() noexcept;

  // Wait for an interval scheduled by the ordinary threshold/recovery policy.
  Status WaitForFlush(SequenceNumber through);
  SequenceNumber committed() const;
  metadata::Authority authority() const;
  const WalPlan& wal_plan() const noexcept { return wal_; }
  Status cleanup_status() const;
  std::size_t replay_memory() const noexcept { return replay_memory_; }

 private:
  struct ReadView {
    SequenceNumber committed = 0;
    std::shared_ptr<MemTable> active;
    std::shared_ptr<const MemTable> sealed;
    metadata::Authority authority;
  };

  RecoveredDB(const Options& options, std::string directory,
              LifecycleHooks hooks);
  static Status OpenImpl(const Options& options, const std::string& path,
                         std::unique_ptr<RecoveredDB>& output, bool live,
                         LifecycleHooks hooks);
  ReadView Capture() const;
  Status Read(const ReadView& view, Slice key, SequenceNumber captured,
              std::string& value) const;
  Status Rotate();
  Status BuildTables(const MemTable& frozen, SequenceNumber first,
                     metadata::Flush& edit);
  void Worker() noexcept;
  void Observe(LifecycleHooks::Stage stage,
               std::size_t count = 0) const noexcept;
  static void ObserveLink(void* db, std::size_t count) noexcept;
  bool NeedsRotation() const noexcept;  // writer_mu_
  Status Latch(Status status);
  void Retire(const std::string& path) noexcept;

  Env& env_;
  const std::string directory_;
  const std::size_t threshold_;
  const table::TableOptions table_options_;
  const LifecycleHooks hooks_;
  // LOCK outlives the worker, handles and views.
  std::unique_ptr<FileLock> lock_;
  mutable std::mutex writer_mu_;
  mutable std::mutex state_mu_;
  std::condition_variable changed_;
  // Mutations hold writer_mu_ and state_mu_. Reads need only state_mu_.
  ReadView view_;
  std::unique_ptr<metadata::Publisher> publisher_;
  std::unique_ptr<wal::LogWriter> writer_;
  std::thread worker_;
  bool stopping_ = false;
  Status terminal_;
  WalPlan wal_;
  Status cleanup_;
  std::size_t replay_memory_ = 0;
};

}  // namespace lsmkv::m2

#endif  // LSMKV_DB_M2_DB_H_
