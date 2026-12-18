#ifndef LSMKV_DB_H_
#define LSMKV_DB_H_

#include <memory>
#include <string>

#include "lsmkv/options.h"
#include "lsmkv/write_batch.h"

namespace lsmkv {

class DBImpl;
struct DBTestAccess;

// Public operations on a live DB may run concurrently. The caller must
// finish all calls before destruction and synchronize mutations to shared
// inputs and outputs. Destruction joins background work and releases LOCK.
class DB {
 public:
  ~DB() noexcept;
  DB(const DB&) = delete;
  DB& operator=(const DB&) = delete;

  // Open adopts a clean M1 directory in place. Open and Get preserve their
  // output objects on failure.
  [[nodiscard]] static Status Open(const Options& options,
                                   const std::string& path,
                                   std::unique_ptr<DB>* db);
  [[nodiscard]] Status Put(const WriteOptions& options, const Slice& key,
                           const Slice& value);
  [[nodiscard]] Status Delete(const WriteOptions& options, const Slice& key);
  [[nodiscard]] Status Write(const WriteOptions& options, WriteBatch* batch);
  [[nodiscard]] Status Get(const ReadOptions& options, const Slice& key,
                           std::string* value);

 private:
  friend class DBImpl;
  friend struct DBTestAccess;
  DB();
  std::unique_ptr<DBImpl> impl_;
};

}  // namespace lsmkv

#endif  // LSMKV_DB_H_
