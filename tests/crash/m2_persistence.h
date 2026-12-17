#ifndef LSMKV_TESTS_CRASH_M2_PERSISTENCE_H_
#define LSMKV_TESTS_CRASH_M2_PERSISTENCE_H_

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include "m2_observed_env.h"

namespace lsmkv::test::crash {

// Independent writeback oracle. Record bytes separately from their pathname
// binding. A replacement references the same inode in both names across the
// rename. A file Sync never commits a name and a directory Sync never commits
// file bytes. Clean Close has no durability effect.
class Persistence {
 public:
  struct Delta {
    std::size_t offset;
    std::string bytes;
  };
  struct File {
    std::string volatile_bytes;
    std::string synced_bytes;
    std::vector<Delta> unsynced;
  };
  using Names = std::map<std::string, std::size_t>;
  enum class Ranges { kNone, kAll, kOdd, kEven, kTailPair };
  struct Selection {
    // Choose the complete pre- or post-barrier binding independently per
    // directory. Atomic replacement of a name is never torn.
    std::set<std::string> unsynced_directories;
    Ranges ranges = Ranges::kNone;
    bool live_extent = false;
  };
  struct Image {
    std::set<std::string> directories;
    std::map<std::string, std::string> files;

    Status Restore(Env& env) const {
      for (const auto& dir : directories) {
        if (dir == "/") continue;
        auto status = env.CreateDir(dir);
        if (!status.ok()) return status;
      }
      for (const auto& item : files) {
        std::unique_ptr<WritableFile> file;
        auto status =
            env.NewWritableFile(item.first, WriteMode::kCreateExclusive, file);
        if (status.ok()) status = file->Append(Slice(item.second));
        if (status.ok()) status = file->Close();
        if (!status.ok()) return status;
      }
      return Status::OK();
    }
  };

  using Intercept = std::function<Effect(Persistence&, const Io&, bool)>;

  explicit Persistence(Intercept intercept = {})
      : backing_(NewMemEnv()),
        env_(*backing_, [this, intercept = std::move(intercept)](const Io& io,
                                                                 bool after) {
          const std::lock_guard<std::mutex> guard(mu_);
          if (after) Record(io);
          return intercept ? intercept(*this, io, after) : Effect{};
        }) {}

  Env& env() noexcept { return env_; }

  // Start a new journal from an already persistent image after a reboot.
  Status Seed(const Image& image) {
    auto status = image.Restore(env_);
    if (!status.ok()) return status;
    const std::lock_guard<std::mutex> guard(mu_);
    durable_ = current_;
    durable_dirs_ = dirs_;
    for (auto& file : files_) {
      file.synced_bytes = file.volatile_bytes;
      file.unsynced.clear();
    }
    return Status::OK();
  }

  // Call from the observer or after all database threads are quiesced.
  Image Cut(const Selection& selection) const {
    auto directories = durable_dirs_;
    Names chosen = durable_;
    for (const auto& directory : selection.unsynced_directories) {
      CopyChildren(directory, current_, chosen);
      for (const auto& candidate : dirs_) {
        if (Parent(candidate) == directory) directories.insert(candidate);
      }
    }

    Image image{std::move(directories), {}};
    for (const auto& entry : chosen) {
      if (image.directories.count(Parent(entry.first)) == 0) continue;
      const auto& file = files_.at(entry.second);
      auto bytes = file.synced_bytes;
      if (selection.live_extent) bytes.resize(file.volatile_bytes.size(), '\0');
      for (std::size_t i = 0; i < file.unsynced.size(); ++i) {
        const auto& delta = file.unsynced[i];
        const bool use = selection.ranges == Ranges::kAll ||
                         (selection.ranges == Ranges::kOdd && i % 2 == 1) ||
                         (selection.ranges == Ranges::kEven && i % 2 == 0) ||
                         (selection.ranges == Ranges::kTailPair &&
                          file.unsynced.size() - i <= 2);
        if (use && delta.offset < bytes.size()) {
          const auto count =
              std::min(delta.bytes.size(), bytes.size() - delta.offset);
          bytes.replace(delta.offset, count, delta.bytes, 0, count);
        }
      }
      image.files.emplace(entry.first, std::move(bytes));
    }
    return image;
  }

  static std::string Normalize(const std::string& path) {
    auto cleaned = std::filesystem::path(path).lexically_normal().string();
    if (cleaned.size() > 1 && cleaned.back() == '/') cleaned.pop_back();
    return cleaned;
  }

 private:
  static std::string Parent(const std::string& path) {
    return std::filesystem::path(path).parent_path().string();
  }

  static void CopyChildren(const std::string& directory, const Names& current,
                           Names& durable) {
    auto i = durable.begin();
    while (i != durable.end()) {
      if (Parent(i->first) == directory)
        i = durable.erase(i);
      else
        ++i;
    }
    for (const auto& entry : current) {
      if (Parent(entry.first) == directory) durable.insert(entry);
    }
  }

  void Record(const Io& io) {
    const auto path = Normalize(io.path);
    switch (io.kind) {
      case IoKind::kMkdir:
        dirs_.insert(path);
        break;
      case IoKind::kCreate:
      case IoKind::kLock:
        if (current_.count(path) == 0) {
          current_[path] = files_.size();
          files_.emplace_back();
        }
        break;
      case IoKind::kReplace:
        if (current_.count(path) == 0) {
          current_[path] = files_.size();
          files_.emplace_back();
        } else {
          auto& file = files_.at(current_.at(path));
          file.volatile_bytes.clear();
          file.unsynced.clear();
        }
        break;
      case IoKind::kAppend: {
        auto& file = files_.at(current_.at(path));
        if (io.data.empty()) break;
        file.unsynced.push_back(
            {file.volatile_bytes.size(), io.data.ToString()});
        file.volatile_bytes.append(io.data.data(), io.data.size());
        break;
      }
      case IoKind::kTruncate: {
        auto& file = files_.at(current_.at(path));
        file.volatile_bytes.resize(static_cast<std::size_t>(io.length), '\0');
        for (auto& delta : file.unsynced) {
          if (delta.offset >= file.volatile_bytes.size())
            delta.bytes.clear();
          else
            delta.bytes.resize(std::min(
                delta.bytes.size(), file.volatile_bytes.size() - delta.offset));
        }
        break;
      }
      case IoKind::kSync: {
        auto& file = files_.at(current_.at(path));
        file.synced_bytes = file.volatile_bytes;
        file.unsynced.clear();
        break;
      }
      case IoKind::kSyncDir:
        CopyChildren(path, current_, durable_);
        for (const auto& candidate : dirs_) {
          if (Parent(candidate) == path) durable_dirs_.insert(candidate);
        }
        break;
      case IoKind::kRename: {
        auto i = current_.find(path);
        current_[Normalize(*io.destination)] = i->second;
        current_.erase(i);
        break;
      }
      case IoKind::kUnlink:
        current_.erase(path);
        break;
      case IoKind::kOpen:
      case IoKind::kRead:
      case IoKind::kClose:
      case IoKind::kList:
        break;
    }
  }

  std::mutex mu_;
  Names current_, durable_;
  std::set<std::string> dirs_{"/"}, durable_dirs_{"/"};
  std::vector<File> files_;
  std::unique_ptr<Env> backing_;
  ObservedEnv env_;
};

}  // namespace lsmkv::test::crash
#endif
