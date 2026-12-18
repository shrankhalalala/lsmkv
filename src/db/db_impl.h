#ifndef LSMKV_DB_DB_IMPL_H_
#define LSMKV_DB_DB_IMPL_H_

#include <atomic>
#include <mutex>

#include "lsmkv/db.h"
#include "memtable/memtable.h"
#include "wal/log_writer.h"

namespace lsmkv {

namespace m2 {
class RecoveredDB;
}

struct DBHooks {
  enum class Stage {
    kBeforePrepare,
    kBeforeAppend,
    kBeforeSync,
    kAfterSync,
    kLinked,
    kBeforeCommit,
    kAfterCommit
  };
  using Observe = void (*)(void*, Stage, std::size_t) noexcept;
  void* context = nullptr;
  MemTable::FailPreparation fail_preparation = nullptr;
  bool fail_encode = false;
  Observe observe = nullptr;
};

class DBImpl {
 public:
  ~DBImpl() noexcept;
  Status Write(const WriteOptions& options, const WriteBatch& batch);
  Status GetAt(Slice key, SequenceNumber sequence, std::string& value) const;
  SequenceNumber Committed() const noexcept {
    return committed_.load(std::memory_order_acquire);
  }

 private:
  friend class DB;
  friend struct DBTestAccess;
  Status Open(const Options& options, const std::string& path,
              const DBHooks* hooks);
  void Observe(DBHooks::Stage stage, std::size_t count = 0) noexcept;
  static void ObserveLink(void* db, std::size_t count) noexcept;

  // Members are destroyed in reverse order. LOCK outlives the WAL handle.
  std::unique_ptr<FileLock> lock_;
  std::unique_ptr<wal::LogWriter> wal_;
  MemTable table_;
  std::mutex writer_;
  std::atomic<SequenceNumber> committed_{0};
  bool write_failed_ = false;  // Protected by writer_.
  DBHooks hooks_{};
  // Public handles own M2. The legacy state above is used only by OpenM1.
  std::unique_ptr<m2::RecoveredDB> m2_;
};

// Internal instrumentation. Public Open does not install hooks. Install or
// replace hooks only while the DB is quiescent. The borrowed context must
// outlive every callback and must not be mutated concurrently without its
// own synchronization. Observers are synchronous and noexcept, and run
// under the writer mutex. Callbacks must not re-enter the write path.
struct DBTestAccess {
  static Status OpenM1(const Options& options, const std::string& path,
                       std::unique_ptr<DB>* db, const DBHooks* hooks = nullptr);
  static m2::RecoveredDB& LiveM2(const DB& db);
  static void SetHooks(DB& db, DBHooks hooks);
  static SequenceNumber Committed(const DB& db);
  static Status GetAt(const DB& db, Slice key, SequenceNumber seq,
                      std::string& value);
};

}  // namespace lsmkv

#endif  // LSMKV_DB_DB_IMPL_H_
