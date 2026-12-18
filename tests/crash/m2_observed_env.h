#ifndef LSMKV_TESTS_CRASH_M2_OBSERVED_ENV_H_
#define LSMKV_TESTS_CRASH_M2_OBSERVED_ENV_H_

#include <algorithm>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "lsmkv/env.h"

namespace lsmkv::test::crash {

enum class IoKind {
  kOpen,
  kCreate,
  kReplace,
  kRead,
  kAppend,
  kSync,
  kClose,
  kTruncate,
  kMkdir,
  kSyncDir,
  kRename,
  kUnlink,
  kList,
  kLock,
};

struct Io {
  IoKind kind;
  const std::string& path;
  Slice data{};
  const std::string* destination = nullptr;
  std::uint64_t length = 0;
};

struct Effect {
  enum class Kind { kProceed, kError, kThrow, kShort } kind = Kind::kProceed;
  std::size_t bytes = 0;
};

// The after callback runs only when the backing operation took effect.
// An append shortened by the observer reports the actual prefix to it.
class ObservedEnv final : public Env {
 public:
  using Observe = std::function<Effect(const Io&, bool after)>;
  ObservedEnv(Env& base, Observe observe)
      : base_(base), observe_(std::move(observe)) {}

  Status NewWritableFile(const std::string& path, WriteMode mode,
                         std::unique_ptr<WritableFile>& output) override {
    const IoKind kind = mode == WriteMode::kAppendExisting ? IoKind::kOpen
                        : mode == WriteMode::kCreateExclusive
                            ? IoKind::kCreate
                            : IoKind::kReplace;
    std::unique_ptr<WritableFile> inner;
    auto status = Apply({kind, path}, [&](const Io&) {
      return base_.NewWritableFile(path, mode, inner);
    });
    if (status.ok())
      output = std::make_unique<Writer>(*this, path, std::move(inner));
    return status;
  }

  Status NewRandomAccessFile(
      const std::string& path,
      std::unique_ptr<RandomAccessFile>& output) override {
    return Apply({IoKind::kRead, path}, [&](const Io&) {
      return base_.NewRandomAccessFile(path, output);
    });
  }

  Status CreateDir(const std::string& path) override {
    return Apply({IoKind::kMkdir, path},
                 [&](const Io&) { return base_.CreateDir(path); });
  }

  Status SyncDir(const std::string& path) override {
    return Apply({IoKind::kSyncDir, path},
                 [&](const Io&) { return base_.SyncDir(path); });
  }

  Status Rename(const std::string& from, const std::string& to) override {
    return Apply({IoKind::kRename, from, {}, &to},
                 [&](const Io&) { return base_.Rename(from, to); });
  }

  Status DeleteFile(const std::string& path) override {
    return Apply({IoKind::kUnlink, path},
                 [&](const Io&) { return base_.DeleteFile(path); });
  }

  Status GetChildren(const std::string& path,
                     std::vector<std::string>& names) override {
    return Apply({IoKind::kList, path},
                 [&](const Io&) { return base_.GetChildren(path, names); });
  }

  Status LockFile(const std::string& path, std::unique_ptr<FileLock>& lock,
                  bool* created) override {
    return Apply({IoKind::kLock, path}, [&](const Io&) {
      return base_.LockFile(path, lock, created);
    });
  }

 private:
  static Status Failure(Effect effect) {
    if (effect.kind == Effect::Kind::kThrow)
      throw std::runtime_error("injected storage exception");
    if (effect.kind == Effect::Kind::kError)
      return Status::IOError("injected storage failure");
    return Status::OK();
  }

  template <typename Run>
  Status Apply(Io event, Run run) {
    const auto effect = observe_(event, false);
    auto status = Failure(effect);
    if (!status.ok()) return status;
    if (effect.kind == Effect::Kind::kShort) {
      if (event.kind != IoKind::kAppend) return Status::InvalidArgument();
      event.data =
          Slice(event.data.data(), std::min(event.data.size(), effect.bytes));
    }
    status = run(event);
    return status.ok() ? Failure(observe_(event, true)) : status;
  }

  class Writer final : public WritableFile {
   public:
    Writer(ObservedEnv& env, std::string path,
           std::unique_ptr<WritableFile> file)
        : env_(env), path_(std::move(path)), file_(std::move(file)) {}

    Status Append(Slice bytes) override {
      return env_.Apply({IoKind::kAppend, path_, bytes}, [&](const Io& event) {
        return file_->Append(event.data);
      });
    }

    Status Sync() override {
      return env_.Apply({IoKind::kSync, path_},
                        [&](const Io&) { return file_->Sync(); });
    }

    Status Close() override {
      return env_.Apply({IoKind::kClose, path_},
                        [&](const Io&) { return file_->Close(); });
    }

    Status Truncate(std::uint64_t length) override {
      return env_.Apply({IoKind::kTruncate, path_, {}, nullptr, length},
                        [&](const Io&) { return file_->Truncate(length); });
    }

    Status Size(std::uint64_t& size) const override {
      return file_->Size(size);
    }

    Status ReadAt(std::uint64_t offset, char* scratch, std::size_t count,
                  std::size_t& read) const override {
      return env_.Apply({IoKind::kRead, path_}, [&](const Io&) {
        return file_->ReadAt(offset, scratch, count, read);
      });
    }

   private:
    ObservedEnv& env_;
    const std::string path_;
    std::unique_ptr<WritableFile> file_;
  };
  Env& base_;
  Observe observe_;
};

}  // namespace lsmkv::test::crash
#endif
