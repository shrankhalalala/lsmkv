#ifndef LSMKV_TESTS_FUZZ_TEMP_DIRECTORY_H_
#define LSMKV_TESTS_FUZZ_TEMP_DIRECTORY_H_

#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace lsmkv::test {

class TempDirectory {
 public:
  TempDirectory()
      : path_((std::filesystem::temp_directory_path() / "lsmkv-m16-XXXXXX")
                  .string()) {
    if (::mkdtemp(path_.data()) == nullptr) {
      throw std::system_error(errno, std::generic_category(), "mkdtemp");
    }
  }
  ~TempDirectory() noexcept {
    if (const auto error = Cleanup()) {
      std::fprintf(stderr,
                   "Temporary database cleanup failed for %s (error %d)\n",
                   path_.c_str(), error.value());
    }
  }

  std::error_code Cleanup() noexcept {
    if (!owns_path_) return {};
    try {
      std::error_code error;
      std::filesystem::remove_all(path_, error);
      if (!error) owns_path_ = false;
      return error;
    } catch (...) {
      return std::make_error_code(std::errc::io_error);
    }
  }

  // Leave the fixture in place if a dependent resource may still be active.
  void Preserve() noexcept { owns_path_ = false; }

  TempDirectory(const TempDirectory&) = delete;
  TempDirectory& operator=(const TempDirectory&) = delete;
  TempDirectory(TempDirectory&&) = delete;
  TempDirectory& operator=(TempDirectory&&) = delete;
  const std::string& path() const { return path_; }

 private:
  std::string path_;
  bool owns_path_ = true;
};

}  // namespace lsmkv::test

#endif  // LSMKV_TESTS_FUZZ_TEMP_DIRECTORY_H_
