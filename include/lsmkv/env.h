#ifndef LSMKV_ENV_H_
#define LSMKV_ENV_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "lsmkv/slice.h"
#include "lsmkv/status.h"

namespace lsmkv {

class RandomAccessFile {
 public:
  virtual ~RandomAccessFile() = default;

  // Reads up to size bytes into caller-owned storage. A successful short read
  // means EOF. The count is unchanged on error, but scratch may be modified.
  virtual Status ReadAt(std::uint64_t offset, char* scratch, std::size_t size,
                        std::size_t& bytes_read) const = 0;
  virtual Status Size(std::uint64_t& size) const = 0;
  virtual Status Close() = 0;
};

class SequentialFile {
 public:
  virtual ~SequentialFile() = default;
  virtual Status Read(char* scratch, std::size_t size,
                      std::size_t& bytes_read) = 0;
  virtual Status Close() = 0;
};

class WritableFile : public RandomAccessFile {
 public:
  // Failure can leave a prefix of the bytes in the file.
  virtual Status Append(Slice bytes) = 0;
  virtual Status Sync() = 0;
  virtual Status Truncate(std::uint64_t size) = 0;
};

class FileLock {
 public:
  virtual ~FileLock() = default;
};

enum class WriteMode { kCreateExclusive, kCreateOrTruncate, kAppendExisting };

// Keep handles live through all operations. Serialize mutation and close on
// each handle; positioned reads do not alter a file cursor. Environments
// used by the M2 lifecycle support concurrent operations on different
// handles and on the database namespace. Their path semantics must keep
// database names anchored throughout the lifetime of the lock.
class Env {
 public:
  virtual ~Env() = default;
  static Env* Default();

  virtual Status NewWritableFile(const std::string& path, WriteMode mode,
                                 std::unique_ptr<WritableFile>& output) = 0;
  virtual Status NewRandomAccessFile(
      const std::string& path, std::unique_ptr<RandomAccessFile>& output) = 0;
  Status NewSequentialFile(const std::string& path,
                           std::unique_ptr<SequentialFile>& output);

  virtual Status CreateDir(const std::string& path) = 0;
  virtual Status SyncDir(const std::string& path) = 0;
  virtual Status Rename(const std::string& from, const std::string& to) = 0;
  virtual Status DeleteFile(const std::string& path) = 0;
  virtual Status GetChildren(const std::string& path,
                             std::vector<std::string>& output) = 0;
  // Closing the lock releases ownership. The caller must preserve the lock
  // file (including its inode) while any participant might use it.
  // If supplied, created reports whether this acquisition made the inode.
  // Failed acquisition can leave the inode in place.
  virtual Status LockFile(const std::string& path,
                          std::unique_ptr<FileLock>& output,
                          bool* created = nullptr) = 0;
};

// Deterministic in-memory files, not a persistence or power-loss simulator.
std::unique_ptr<Env> NewMemEnv();

}  // namespace lsmkv

#endif  // LSMKV_ENV_H_
