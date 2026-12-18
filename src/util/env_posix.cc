#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <new>
#include <system_error>
#include <utility>

#include "util/env_internal.h"
#include "util/posix_io.h"

namespace lsmkv {
namespace posix {

Status IOError(std::string_view operation, int error) {
  try {
    std::string detail(operation);
    detail.append(": ").append(std::system_category().message(error));
    return Status::IOError(detail);
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  }
}

Status PathError(std::string_view operation, int error) {
  if (error == ENOENT) {
    return Status::NotFound(operation);
  }
  return IOError(operation, error);
}

}  // namespace posix
namespace {

using posix::RetryOnEintr;

bool ValidPath(const std::string& path) {
  return !path.empty() && path.find('\0') == std::string::npos;
}

class Fd {
 public:
  explicit Fd(int value) : value_(value) {}
  ~Fd() {
    if (value_ >= 0) ::close(value_);
  }
  Fd(Fd&& other) noexcept : value_(std::exchange(other.value_, -1)) {}

  int get() const noexcept { return value_; }

  Status Close() {
    const int fd = std::exchange(value_, -1);
    // The numeric descriptor may already be reusable, including after EINTR.
    if (fd >= 0 && ::close(fd) < 0) {
      return posix::IOError("close", errno);
    }
    return Status::OK();
  }

 private:
  int value_;
};

Status Stat(int fd, struct stat& info) {
  if (RetryOnEintr([&] { return ::fstat(fd, &info); }) < 0) {
    return posix::IOError("fstat", errno);
  }
  return Status::OK();
}

Status CheckRegular(int fd) {
  struct stat info{};
  auto status = Stat(fd, info);
  if (!status.ok()) return status;
  return S_ISREG(info.st_mode) ? Status::OK()
                               : Status::InvalidArgument("not a regular file");
}

Status SyncFd(int fd, bool directory) {
#if defined(__APPLE__)
  const auto result = RetryOnEintr([&] { return ::fcntl(fd, F_FULLFSYNC, 0); });
  if (result < 0) {
    const int error = errno;
    if (error == EINVAL || error == ENOTSUP || error == ENOTTY) {
      return Status::NotSupported(directory
                                      ? "directory F_FULLFSYNC unavailable"
                                      : "file F_FULLFSYNC unavailable");
    }
    return posix::IOError("F_FULLFSYNC", error);
  }
#else
  const auto result =
      RetryOnEintr([&] { return directory ? ::fsync(fd) : ::fdatasync(fd); });
  if (result < 0) {
    return posix::IOError(directory ? "fsync directory" : "fdatasync", errno);
  }
#endif
  return Status::OK();
}

template <typename Base>
class PosixReadFile : public Base {
 public:
  explicit PosixReadFile(Fd fd) : fd_(std::move(fd)) {}

  Status ReadAt(std::uint64_t offset, char* scratch, std::size_t size,
                std::size_t& bytes_read) const override {
    if (fd_.get() < 0) return Status::IOError("closed file");
    return posix::ReadAt(offset, scratch, size, bytes_read,
                         [&](char* data, std::size_t count, off_t position) {
                           return ::pread(fd_.get(), data, count, position);
                         });
  }

  Status Size(std::uint64_t& size) const override {
    struct stat info{};
    auto status = Stat(fd_.get(), info);
    if (!status.ok()) return status;
    if (info.st_size < 0) return Status::IOError("negative file size");
    size = static_cast<std::uint64_t>(info.st_size);
    return Status::OK();
  }

  Status Close() override { return fd_.Close(); }

 protected:
  Fd fd_;
};

class PosixWritable final : public PosixReadFile<WritableFile> {
 public:
  using PosixReadFile::PosixReadFile;

  Status Append(Slice bytes) override {
    if (fd_.get() < 0) return Status::IOError("closed file");
    return posix::WriteAll(bytes, [&](const char* data, std::size_t size) {
      return ::write(fd_.get(), data, size);
    });
  }

  Status Sync() override { return SyncFd(fd_.get(), false); }

  Status Truncate(std::uint64_t size) override {
    if (size > posix::kMaxOffset) return Status::InvalidArgument();
    if (RetryOnEintr([&] {
          return ::ftruncate(fd_.get(), static_cast<off_t>(size));
        }) < 0) {
      return posix::IOError("ftruncate", errno);
    }
    return Status::OK();
  }
};

class PosixLock final : public FileLock {
 public:
  explicit PosixLock(Fd fd) : fd_(std::move(fd)) {}

 private:
  Fd fd_;
};

class SequentialReader final : public SequentialFile {
 public:
  explicit SequentialReader(std::unique_ptr<RandomAccessFile> file)
      : file_(std::move(file)) {}

  Status Read(char* scratch, std::size_t size,
              std::size_t& bytes_read) override {
    auto status = file_->ReadAt(offset_, scratch, size, bytes_read);
    if (status.ok()) offset_ += bytes_read;
    return status;
  }

  Status Close() override { return file_->Close(); }

 private:
  std::unique_ptr<RandomAccessFile> file_;
  std::uint64_t offset_ = 0;
};

class PosixEnv final : public Env {
 public:
  Status NewWritableFile(const std::string& path, WriteMode mode,
                         std::unique_ptr<WritableFile>& output) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    int flags = O_RDWR | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    switch (mode) {
      case WriteMode::kCreateExclusive:
        flags |= O_CREAT | O_EXCL;
        break;
      case WriteMode::kCreateOrTruncate:
        flags |= O_CREAT | O_TRUNC;
        break;
      case WriteMode::kAppendExisting:
        break;
    }
    Fd fd(RetryOnEintr([&] { return ::open(path.c_str(), flags, 0600); }));
    if (fd.get() < 0) return posix::PathError("open writable file", errno);
    auto status = CheckRegular(fd.get());
    if (!status.ok()) return status;
    try {
      output = std::make_unique<PosixWritable>(std::move(fd));
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
    return Status::OK();
  }

  Status NewRandomAccessFile(
      const std::string& path,
      std::unique_ptr<RandomAccessFile>& output) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    Fd fd(RetryOnEintr([&] {
      return ::open(path.c_str(),
                    O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    }));
    if (fd.get() < 0) {
      const int error = errno;
      if (error == ELOOP) return Status::InvalidArgument("symbolic link");
      return posix::PathError("open readable file", error);
    }
    auto status = CheckRegular(fd.get());
    if (!status.ok()) return status;
    try {
      output = std::make_unique<PosixReadFile<RandomAccessFile>>(std::move(fd));
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
    return Status::OK();
  }

  Status CreateDir(const std::string& path) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    if (RetryOnEintr([&] { return ::mkdir(path.c_str(), 0700); }) < 0) {
      return posix::PathError("mkdir", errno);
    }
    return Status::OK();
  }

  Status SyncDir(const std::string& path) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    Fd directory(RetryOnEintr([&] {
      return ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }));
    if (directory.get() < 0) return posix::PathError("open directory", errno);
    auto status = SyncFd(directory.get(), true);
    return status.ok() ? directory.Close() : std::move(status);
  }

  Status Rename(const std::string& from, const std::string& to) override {
    if (!ValidPath(from) || !ValidPath(to)) return Status::InvalidArgument();
    if (RetryOnEintr([&] { return ::rename(from.c_str(), to.c_str()); }) < 0) {
      return posix::PathError("rename", errno);
    }
    return Status::OK();
  }

  Status DeleteFile(const std::string& path) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    if (RetryOnEintr([&] { return ::unlink(path.c_str()); }) < 0) {
      return posix::PathError("unlink", errno);
    }
    return Status::OK();
  }

  Status GetChildren(const std::string& path,
                     std::vector<std::string>& output) override {
    return ListDirectory(path, false, output);
  }

  Status ListDirectory(const std::string& path, bool no_follow,
                       std::vector<std::string>& output) {
    if (!ValidPath(path)) return Status::InvalidArgument();
    DIR* stream = nullptr;
    if (no_follow) {
      int fd = RetryOnEintr([&] {
        return ::open(path.c_str(),
                      O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
      });
      if (fd < 0) {
        const int error = errno;
        if (error == ELOOP || error == ENOTDIR)
          return Status::InvalidArgument(
              "database path is not a physical directory");
        return posix::PathError("open database directory", error);
      }
      stream = ::fdopendir(fd);
      if (!stream) {
        const int error = errno;
        Fd owned(fd);
        return posix::IOError("fdopendir", error);
      }
    } else {
      stream = RetryOnEintr([&] { return ::opendir(path.c_str()); }, nullptr);
      if (!stream) return posix::PathError("opendir", errno);
    }
    const auto close_dir = [](DIR* dir) { ::closedir(dir); };
    std::unique_ptr<DIR, decltype(close_dir)> dir(stream, close_dir);
    std::vector<std::string> entries;
    try {
      for (;;) {
        errno = 0;
        const auto* entry = ::readdir(dir.get());
        if (entry == nullptr) {
          if (errno == EINTR) continue;
          if (errno != 0) return posix::IOError("readdir", errno);
          break;
        }
        const std::string_view name(entry->d_name);
        if (name != "." && name != "..") entries.emplace_back(name);
      }
      std::sort(entries.begin(), entries.end());
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
    if (::closedir(dir.release()) < 0) return posix::IOError("closedir", errno);
    output.swap(entries);
    return Status::OK();
  }

  Status LockFile(const std::string& path, std::unique_ptr<FileLock>& output,
                  bool* created) override {
    if (!ValidPath(path)) return Status::InvalidArgument();
    constexpr int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    const auto open = [&](int mode) {
      return RetryOnEintr([&] { return ::open(path.c_str(), mode, 0600); });
    };
    int raw = open(flags | O_CREAT | O_EXCL);
    const bool made_inode = raw >= 0;
    if (raw < 0 && errno == EEXIST) raw = open(flags);
    Fd fd(raw);
    if (fd.get() < 0) return posix::PathError("open lock file", errno);
    auto status = CheckRegular(fd.get());
    if (!status.ok()) return status;
    if (RetryOnEintr([&] { return ::flock(fd.get(), LOCK_EX | LOCK_NB); }) <
        0) {
      return posix::IOError("flock", errno);
    }
    try {
      output = std::make_unique<PosixLock>(std::move(fd));
    } catch (const std::bad_alloc&) {
      return Status::ResourceExhausted();
    }
    if (created) *created = made_inode;
    return Status::OK();
  }
};

}  // namespace

Env* Env::Default() {
  static PosixEnv env;
  return &env;
}

Status ListRecoveryDirectory(Env& env, const std::string& path,
                             std::vector<std::string>& names) {
  if (&env != Env::Default()) return env.GetChildren(path, names);
  return static_cast<PosixEnv&>(env).ListDirectory(path, true, names);
}

Status Env::NewSequentialFile(const std::string& path,
                              std::unique_ptr<SequentialFile>& output) {
  std::unique_ptr<RandomAccessFile> file;
  auto status = NewRandomAccessFile(path, file);
  if (!status.ok()) return status;
  try {
    output = std::make_unique<SequentialReader>(std::move(file));
  } catch (const std::bad_alloc&) {
    return Status::ResourceExhausted();
  }
  return Status::OK();
}

}  // namespace lsmkv
