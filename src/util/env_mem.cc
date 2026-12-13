#include <algorithm>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <stdexcept>
#include <utility>

#include "lsmkv/env.h"

namespace lsmkv {
namespace {

struct MemoryFile {
  std::mutex mutex;
  std::string bytes;
  bool locked = false;
};

template <typename Base>
class MemReadFile : public Base {
 public:
  explicit MemReadFile(std::shared_ptr<MemoryFile> file)
      : file_(std::move(file)) {}

  Status ReadAt(std::uint64_t offset, char* scratch, std::size_t size,
                std::size_t& bytes_read) const override {
    if (!file_) return Status::IOError("closed file");
    if (size > std::numeric_limits<std::uint64_t>::max() - offset ||
        (size != 0 && scratch == nullptr)) {
      return Status::InvalidArgument();
    }
    const std::lock_guard<std::mutex> guard(file_->mutex);
    bytes_read = 0;
    if (size != 0 && offset < file_->bytes.size()) {
      const auto start = static_cast<std::size_t>(offset);
      bytes_read = std::min(size, file_->bytes.size() - start);
      std::memcpy(scratch, file_->bytes.data() + start, bytes_read);
    }
    return Status::OK();
  }

  Status Size(std::uint64_t& size) const override {
    if (!file_) return Status::IOError("closed file");
    const std::lock_guard<std::mutex> guard(file_->mutex);
    size = file_->bytes.size();
    return Status::OK();
  }

  Status Close() override {
    file_.reset();
    return Status::OK();
  }

 protected:
  std::shared_ptr<MemoryFile> file_;
};

class MemWritable final : public MemReadFile<WritableFile> {
 public:
  using MemReadFile::MemReadFile;

  Status Append(Slice bytes) override {
    if (!file_) return Status::IOError("closed file");
    const std::lock_guard<std::mutex> guard(file_->mutex);
    try {
      if (!bytes.empty()) file_->bytes.append(bytes.data(), bytes.size());
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    } catch (const std::length_error&) {
      return Status::ResourceExhausted();
    }
    return Status::OK();
  }

  Status Sync() override {
    return file_ ? Status::OK() : Status::IOError("closed file");
  }

  Status Truncate(std::uint64_t size) override {
    if (!file_) return Status::IOError("closed file");
    const std::lock_guard<std::mutex> guard(file_->mutex);
    if (size > file_->bytes.max_size()) return Status::InvalidArgument();
    try {
      file_->bytes.resize(static_cast<std::size_t>(size), '\0');
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
    return Status::OK();
  }
};

class MemLock final : public FileLock {
 public:
  explicit MemLock(std::shared_ptr<MemoryFile> file) : file_(std::move(file)) {}
  ~MemLock() override {
    const std::lock_guard<std::mutex> guard(file_->mutex);
    file_->locked = false;
  }

 private:
  std::shared_ptr<MemoryFile> file_;
};

bool ValidPath(const std::string& path) {
  return !path.empty() && path.find('\0') == std::string::npos;
}

std::string Normalize(const std::string& path) {
  auto normalized = std::filesystem::path(path).lexically_normal();
  if (!normalized.has_filename() && normalized != "/") {
    normalized = normalized.parent_path();
  }
  return normalized.generic_string();
}

std::string Parent(const std::string& path) {
  auto parent = std::filesystem::path(path).parent_path().generic_string();
  return parent.empty() ? "." : parent;
}

class MemEnv final : public Env {
 public:
  Status NewWritableFile(const std::string& path, WriteMode mode,
                         std::unique_ptr<WritableFile>& output) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    try {
      const auto name = Normalize(path);
      const std::lock_guard<std::mutex> guard(mutex_);
      if (directories_.count(name))
        return Status::InvalidArgument("is a directory");
      auto found = files_.find(name);
      if (found == files_.end() && (mode == WriteMode::kAppendExisting ||
                                    !directories_.count(Parent(name)))) {
        return Status::NotFound();
      }
      if (found != files_.end() && mode == WriteMode::kCreateExclusive) {
        return Status::IOError("file exists");
      }
      auto file = found == files_.end() ? std::make_shared<MemoryFile>()
                                        : found->second;
      auto handle = std::make_unique<MemWritable>(file);
      if (found == files_.end()) {
        files_.emplace(name, file);
      } else if (mode == WriteMode::kCreateOrTruncate) {
        const std::lock_guard<std::mutex> file_guard(file->mutex);
        file->bytes.clear();
      }
      output = std::move(handle);
      return Status::OK();
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
  }

  Status NewRandomAccessFile(
      const std::string& path,
      std::unique_ptr<RandomAccessFile>& output) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    try {
      const auto name = Normalize(path);
      const std::lock_guard<std::mutex> guard(mutex_);
      const auto found = files_.find(name);
      if (found == files_.end()) return Status::NotFound();
      output = std::make_unique<MemReadFile<RandomAccessFile>>(found->second);
      return Status::OK();
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
  }

  Status CreateDir(const std::string& path) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    const auto name = Normalize(path);
    const std::lock_guard<std::mutex> guard(mutex_);
    if (!directories_.count(Parent(name))) return Status::NotFound();
    if (files_.count(name) || !directories_.insert(name).second) {
      return Status::IOError("path exists");
    }
    return Status::OK();
  }

  Status SyncDir(const std::string& path) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    const auto name = Normalize(path);
    const std::lock_guard<std::mutex> guard(mutex_);
    return directories_.count(name) ? Status::OK() : Status::NotFound();
  }

  Status Rename(const std::string& from, const std::string& to) override {
    if (!ValidPath(from) || !ValidPath(to)) return Status::InvalidArgument();
    const auto source = Normalize(from);
    const auto destination = Normalize(to);
    const std::lock_guard<std::mutex> guard(mutex_);
    const auto found = files_.find(source);
    if (found == files_.end() || !directories_.count(Parent(destination))) {
      return Status::NotFound();
    }
    if (directories_.count(destination))
      return Status::InvalidArgument("is a directory");
    if (source != destination) {
      files_.insert_or_assign(destination, found->second);
      files_.erase(found);
    }
    return Status::OK();
  }

  Status DeleteFile(const std::string& path) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    const auto name = Normalize(path);
    const std::lock_guard<std::mutex> guard(mutex_);
    return files_.erase(name) != 0 ? Status::OK() : Status::NotFound();
  }

  Status GetChildren(const std::string& path,
                     std::vector<std::string>& output) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    const auto name = Normalize(path);
    const std::lock_guard<std::mutex> guard(mutex_);
    if (!directories_.count(name)) return Status::NotFound();
    std::vector<std::string> entries;
    const auto add = [&](const std::string& entry) {
      if (entry != name && Parent(entry) == name) {
        entries.push_back(
            std::filesystem::path(entry).filename().generic_string());
      }
    };
    for (const auto& entry : directories_) add(entry);
    for (const auto& entry : files_) add(entry.first);
    std::sort(entries.begin(), entries.end());
    output.swap(entries);
    return Status::OK();
  }

  Status LockFile(const std::string& path, std::unique_ptr<FileLock>& output,
                  bool* created) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    std::unique_ptr<FileLock> lock;
    bool made_inode = false;
    try {
      const auto name = Normalize(path);
      {
        const std::lock_guard<std::mutex> guard(mutex_);
        if (!directories_.count(Parent(name))) return Status::NotFound();
        if (directories_.count(name)) return Status::InvalidArgument();
        auto found = files_.find(name);
        made_inode = found == files_.end();
        if (made_inode) {
          found = files_.emplace(name, std::make_shared<MemoryFile>()).first;
        }
        const auto& file = found->second;
        const std::lock_guard<std::mutex> file_guard(file->mutex);
        if (file->locked) return Status::IOError("lock already held");
        lock = std::make_unique<MemLock>(file);
        file->locked = true;
      }
      output = std::move(lock);
      if (created) *created = made_inode;
      return Status::OK();
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
  }

 private:
  std::mutex mutex_;
  std::map<std::string, std::shared_ptr<MemoryFile>> files_;
  std::set<std::string> directories_{".", "/"};
};

}  // namespace

std::unique_ptr<Env> NewMemEnv() { return std::make_unique<MemEnv>(); }

}  // namespace lsmkv
