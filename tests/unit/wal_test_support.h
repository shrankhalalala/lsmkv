#ifndef LSMKV_TESTS_UNIT_WAL_TEST_SUPPORT_H_
#define LSMKV_TESTS_UNIT_WAL_TEST_SUPPORT_H_

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

#include "db/write_batch_internal.h"
#include "lsmkv/env.h"
#include "wal/log_writer.h"

namespace lsmkv::test {

class TempDir {
 public:
  TempDir() {
    auto pattern =
        (std::filesystem::temp_directory_path() / "lsmkv-test-XXXXXX").string();
    if (::mkdtemp(pattern.data()) != nullptr) path_ = std::move(pattern);
  }
  ~TempDir() {
    if (!path_.empty()) {
      std::error_code error;
      std::filesystem::remove_all(path_, error);
    }
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  const std::string& path() const noexcept { return path_; }

 private:
  std::string path_;
};

inline std::string BatchBytes(SequenceNumber first, Slice key,
                              Slice value = Slice("value")) {
  WriteBatch batch;
  batch.Put(key, value);
  std::string bytes;
  EXPECT_TRUE(WriteBatchAccess::Encode(batch, first, bytes).ok());
  return bytes;
}

// Faults are explicit and local to this handle. A failed append can leave
// exactly the requested number of prefix bytes.
class FailingFile final : public WritableFile {
 public:
  explicit FailingFile(std::unique_ptr<WritableFile> file)
      : file_(std::move(file)) {}

  Status ReadAt(std::uint64_t offset, char* data, std::size_t size,
                std::size_t& bytes_read) const override {
    if (fail_reads) return Status::IOError("injected read");
    return file_->ReadAt(offset, data, size, bytes_read);
  }

  Status Size(std::uint64_t& size) const override {
    auto status = file_->Size(size);
    if (status.ok() && change_extent && size_calls++ > 0) ++size;
    return status;
  }

  Status Append(Slice bytes) override {
    if (append_calls++ == fail_append_call) {
      if (prefix != 0) {
        auto status =
            file_->Append(Slice(bytes.data(), std::min(prefix, bytes.size())));
        if (!status.ok()) return status;
      }
      return Status::IOError("injected append");
    }
    return file_->Append(bytes);
  }

  Status Sync() override {
    ++sync_calls;
    if (fail_sync) return Status::IOError("injected sync");
    auto status = file_->Sync();
    if (status.ok()) ++successful_syncs;
    return status;
  }

  Status Truncate(std::uint64_t size) override {
    if (fail_truncate) return Status::IOError("injected truncate");
    return file_->Truncate(size);
  }

  Status Close() override {
    auto status = file_->Close();
    return status.ok() && fail_close ? Status::IOError("injected close")
                                     : std::move(status);
  }

  int fail_append_call = -1;
  int append_calls = 0;
  unsigned sync_calls = 0;
  unsigned successful_syncs = 0;
  std::size_t prefix = 0;
  bool fail_reads = false;
  bool fail_sync = false;
  bool fail_truncate = false;
  bool fail_close = false;
  bool change_extent = false;
  mutable int size_calls = 0;

 private:
  std::unique_ptr<WritableFile> file_;
};

}  // namespace lsmkv::test

#endif  // LSMKV_TESTS_UNIT_WAL_TEST_SUPPORT_H_
