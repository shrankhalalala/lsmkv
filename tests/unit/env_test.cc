#include "lsmkv/env.h"

#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "util/posix_io.h"
#include "wal_test_support.h"

extern char** environ;

namespace lsmkv {
namespace {

void ExerciseFiles(Env& env, const std::string& root) {
  const auto original = root + "/a";
  const auto renamed = root + "/b";
  std::unique_ptr<WritableFile> writer;
  ASSERT_TRUE(
      env.NewWritableFile(original, WriteMode::kCreateExclusive, writer).ok());
  std::uint64_t size = 9;
  ASSERT_TRUE(writer->Size(size).ok());
  EXPECT_EQ(size, 0U);
  std::array<char, 10> bytes{};
  std::size_t read = 0;
  ASSERT_TRUE(writer->ReadAt(0, bytes.data(), bytes.size(), read).ok());
  EXPECT_EQ(read, 0U);
  ASSERT_TRUE(writer->Append(Slice("a\0\xff", 3)).ok());
  ASSERT_TRUE(writer->Close().ok());
  EXPECT_TRUE(writer->Append(Slice("bad")).IsIOError());
  EXPECT_FALSE(
      env.NewWritableFile(original, WriteMode::kCreateExclusive, writer).ok());
  ASSERT_TRUE(
      env.NewWritableFile(original, WriteMode::kAppendExisting, writer).ok());
  ASSERT_TRUE(writer->Append(Slice("x")).ok());
  ASSERT_TRUE(writer->Size(size).ok());
  EXPECT_EQ(size, 4U);

  std::unique_ptr<RandomAccessFile> random;
  ASSERT_TRUE(env.NewRandomAccessFile(original, random).ok());
  ASSERT_TRUE(random->ReadAt(1, bytes.data(), bytes.size(), read).ok());
  EXPECT_EQ(Slice(bytes.data(), read), Slice("\0\xffx", 3));
  ASSERT_TRUE(random->ReadAt(7, bytes.data(), bytes.size(), read).ok());
  EXPECT_EQ(read, 0U);
  EXPECT_TRUE(random
                  ->ReadAt(std::numeric_limits<std::uint64_t>::max(),
                           bytes.data(), 1, read)
                  .IsInvalidArgument());

  std::unique_ptr<SequentialFile> sequential;
  ASSERT_TRUE(env.NewSequentialFile(original, sequential).ok());
  ASSERT_TRUE(sequential->Read(bytes.data(), 1, read).ok());
  EXPECT_EQ(Slice(bytes.data(), read), Slice("a"));
  ASSERT_TRUE(sequential->Read(bytes.data(), bytes.size(), read).ok());
  EXPECT_EQ(Slice(bytes.data(), read), Slice("\0\xffx", 3));
  ASSERT_TRUE(sequential->Read(bytes.data(), bytes.size(), read).ok());
  EXPECT_EQ(read, 0U);
  ASSERT_TRUE(sequential->Close().ok());

  ASSERT_TRUE(writer->Truncate(2).ok());
  ASSERT_TRUE(writer->Append(Slice("q")).ok());
  ASSERT_TRUE(writer->Truncate(5).ok());
  ASSERT_TRUE(random->ReadAt(0, bytes.data(), bytes.size(), read).ok());
  EXPECT_EQ(Slice(bytes.data(), read), Slice("a\0q\0\0", 5));
  ASSERT_TRUE(env.Rename(original, renamed).ok());
  std::vector<std::string> children;
  ASSERT_TRUE(env.CreateDir(root + "/child").ok());
  ASSERT_TRUE(env.GetChildren(root, children).ok());
  EXPECT_EQ(children, (std::vector<std::string>{"b", "child"}));
  ASSERT_TRUE(env.DeleteFile(renamed).ok());
  ASSERT_TRUE(random->Size(size).ok());  // Open handles pin the old inode.
  EXPECT_EQ(size, 5U);
  EXPECT_TRUE(env.NewWritableFile(renamed, WriteMode::kAppendExisting, writer)
                  .IsNotFound());
  EXPECT_TRUE(env.NewRandomAccessFile(renamed, random).IsNotFound());
  ASSERT_TRUE(random->Close().ok());
  ASSERT_TRUE(writer->Close().ok());
  ASSERT_TRUE(
      env.NewWritableFile(original, WriteMode::kCreateExclusive, writer).ok());
  ASSERT_TRUE(writer->Append(Slice("replaced")).ok());
  ASSERT_TRUE(
      env.NewWritableFile(original, WriteMode::kCreateOrTruncate, writer).ok());
  ASSERT_TRUE(writer->Size(size).ok());
  EXPECT_EQ(size, 0U);
}

void ExerciseLock(Env& env, const std::string& path) {
  std::unique_ptr<FileLock> lock;
  std::unique_ptr<FileLock> other;
  ASSERT_TRUE(env.LockFile(path, lock).ok());
  EXPECT_TRUE(env.LockFile(path, other).IsIOError());
  EXPECT_EQ(other, nullptr);
  lock.reset();
  ASSERT_TRUE(env.LockFile(path, other).ok());
  other.reset();
  std::vector<std::string> children;
  ASSERT_TRUE(
      env.GetChildren(std::filesystem::path(path).parent_path().string(),
                      children)
          .ok());
  EXPECT_NE(std::find(children.begin(), children.end(), "LOCK"),
            children.end());
}

TEST(EnvTest, PosixBinaryIoNamespaceAndClose) {
  test::TempDir directory;
  ASSERT_FALSE(directory.path().empty());
  ExerciseFiles(*Env::Default(), directory.path());
}

TEST(EnvTest, MemEnvUsesTheSameBasicFileSemantics) {
  auto env = NewMemEnv();
  ASSERT_TRUE(env->CreateDir("/db").ok());
  ExerciseFiles(*env, "/db");
  EXPECT_TRUE(env->SyncDir("/db").ok());
  EXPECT_TRUE(env->SyncDir("/missing").IsNotFound());
}

TEST(EnvTest, LocksConflictWithinOneProcessAndLeaveTheFileInPlace) {
  test::TempDir directory;
  ASSERT_FALSE(directory.path().empty());
  ExerciseLock(*Env::Default(), directory.path() + "/LOCK");
  auto env = NewMemEnv();
  ExerciseLock(*env, "/LOCK");
}

TEST(EnvTest, PosixLockConflictsWithAnIndependentProcess) {
  test::TempDir directory;
  ASSERT_FALSE(directory.path().empty());
  auto lock_path = directory.path() + "/LOCK";
  std::unique_ptr<FileLock> lock;
  ASSERT_TRUE(Env::Default()->LockFile(lock_path, lock).ok());
  auto probe = [&](int expected) {
    std::string program = LSMKV_LOCK_PROBE;
    std::array<char*, 3> argv{program.data(), lock_path.data(), nullptr};
    pid_t child;
    ASSERT_EQ(::posix_spawn(&child, program.c_str(), nullptr, nullptr,
                            argv.data(), environ),
              0);
    int status = 0;
    ASSERT_EQ(posix::RetryOnEintr([&] { return ::waitpid(child, &status, 0); }),
              child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), expected);
  };
  probe(10);
  lock.reset();
  probe(0);
}

TEST(EnvTest, PosixSyncReportsPlatformSupportAndErrors) {
  test::TempDir directory;
  ASSERT_FALSE(directory.path().empty());
  auto* env = Env::Default();
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(env->NewWritableFile(directory.path() + "/sync",
                                   WriteMode::kCreateExclusive, file)
                  .ok());
  ASSERT_TRUE(file->Append(Slice("data")).ok());
  const auto sync = file->Sync();
  const auto directory_sync = env->SyncDir(directory.path());
#if defined(__APPLE__)
  EXPECT_TRUE(sync.ok() || sync.IsNotSupported()) << sync.ToString();
  EXPECT_TRUE(directory_sync.ok() || directory_sync.IsNotSupported())
      << directory_sync.ToString();
  std::cout << "file sync: " << sync.ToString()
            << "; directory sync: " << directory_sync.ToString() << '\n';
#else
  EXPECT_TRUE(sync.ok()) << sync.ToString();
  EXPECT_TRUE(directory_sync.ok()) << directory_sync.ToString();
#endif
  ASSERT_TRUE(file->Close().ok());
  EXPECT_FALSE(file->Sync().ok());
  EXPECT_TRUE(env->SyncDir(directory.path() + "/missing").IsNotFound());
  const std::string invalid("bad\0path", 8);
  EXPECT_TRUE(env->NewWritableFile(invalid, WriteMode::kAppendExisting, file)
                  .IsInvalidArgument());
}

TEST(EnvTest, ShortWritesInterruptedCallsAndZeroProgress) {
  std::string output;
  int calls = 0;
  ASSERT_TRUE(posix::WriteAll(Slice("abcdef"),
                              [&](const char* data, std::size_t n) -> ssize_t {
                                if (calls++ == 0) {
                                  errno = EINTR;
                                  return -1;
                                }
                                const auto count = std::min(n, std::size_t{2});
                                output.append(data, count);
                                return static_cast<ssize_t>(count);
                              })
                  .ok());
  EXPECT_EQ(calls, 4);
  EXPECT_EQ(output, "abcdef");
  EXPECT_TRUE(
      posix::WriteAll(Slice("a"), [](const char*, std::size_t) -> ssize_t {
        return 0;
      }).IsIOError());
}

TEST(EnvTest, PositionedReadRetriesAndPropagatesErrors) {
  constexpr char source[] = "abc";
  std::array<char, 7> scratch{};
  std::size_t read = 99;
  int calls = 0;
  ASSERT_TRUE(
      posix::ReadAt(0, scratch.data(), scratch.size(), read,
                    [&](char* out, std::size_t, off_t offset) -> ssize_t {
                      if (calls++ == 0) {
                        errno = EINTR;
                        return -1;
                      }
                      if (offset == 3) return 0;
                      *out = source[offset];
                      return 1;
                    })
          .ok());
  EXPECT_EQ(Slice(scratch.data(), read), Slice("abc"));
  EXPECT_EQ(calls, 5);
  EXPECT_TRUE(posix::ReadAt(0, scratch.data(), scratch.size(), read,
                            [](char*, std::size_t, off_t) -> ssize_t {
                              errno = EIO;
                              return -1;
                            })
                  .IsIOError());
  EXPECT_EQ(read, 3U);
}

}  // namespace
}  // namespace lsmkv
