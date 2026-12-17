#ifndef LSMKV_TESTS_CRASH_CRASH_CHILD_H_
#define LSMKV_TESTS_CRASH_CRASH_CHILD_H_

#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <system_error>
#include <thread>

#include "../fuzz/temp_directory.h"
#include "crash_protocol.h"

extern char** environ;

namespace lsmkv::test::crash {
using Clock = std::chrono::steady_clock;

class Child {
 public:
  using WaitPid = pid_t (*)(pid_t, int*, int);

  explicit Child(const char* scenario)
      : fixture_(std::make_shared<Fixture>(scenario)), scenario_(scenario) {}
  Child(const char* scenario, const Child& fixture_owner,
        WaitPid wait_pid = ::waitpid)
      : fixture_(fixture_owner.fixture_),
        scenario_(scenario),
        wait_pid_(wait_pid) {}

  ~Child() noexcept {
    int ignored = 0;
    if (pid_ > 0) {
      if (const auto error = KillAndWait(ignored)) {
        fixture_->directory.Preserve();
        ReportCleanupFailure(scenario_, "reap worker (fixture retained)", error,
                             database());
      }
    }
    if (fd_ >= 0 && ::close(fd_) != 0) {
      ReportCleanupFailure(scenario_, "close controller channel", errno,
                           database());
    }
  }

  const std::string& database() const noexcept { return fixture_->database; }
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;

  void Start(std::string executable, std::string checkpoint) {
    std::string database_path = database();
    int pair[2] = {-1, -1};
    Check(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0 ? errno : 0,
          "socketpair");
    fd_ = pair[0];
    const int peer = pair[1];
    // The test runner supplies standard descriptors. Never overwrite an
    // endpoint accidentally if launched with a standard descriptor closed.
    int error = 0;
    if (fd_ <= STDERR_FILENO || peer <= STDERR_FILENO) error = EBADF;
    if (error == 0 &&
        (::fcntl(fd_, F_SETFD, FD_CLOEXEC) == -1 ||
         ::fcntl(peer, F_SETFD, FD_CLOEXEC) == -1 || !SuppressSigpipe(fd_))) {
      error = errno;
    }
    posix_spawn_file_actions_t actions;
    if (error == 0) {
      error = ::posix_spawn_file_actions_init(&actions);
      if (error == 0) {
        error =
            ::posix_spawn_file_actions_adddup2(&actions, peer, STDIN_FILENO);
        if (error == 0) {
          error = ::posix_spawn_file_actions_addclose(&actions, fd_);
        }
        if (error == 0) {
          error = ::posix_spawn_file_actions_addclose(&actions, peer);
        }
        if (error == 0) {
          std::array<char*, 4> args{executable.data(), database_path.data(),
                                    checkpoint.data(), nullptr};
          pid_t child = -1;
          error = ::posix_spawn(&child, executable.c_str(), &actions, nullptr,
                                args.data(), environ);
          if (error == 0) pid_ = child;
        }
        ::posix_spawn_file_actions_destroy(&actions);
      }
    }
    if (::close(peer) != 0 && error == 0) error = errno;
    Check(error, "launch crash worker");
  }

  bool Submit(std::uint8_t id) {
    return Send(fd_, MakeMessage(Event::kSubmit, id));
  }

  int Receive(Message& message,
              std::chrono::seconds timeout = std::chrono::seconds(8)) {
    const auto until = Clock::now() + timeout;
    std::size_t read = 0;
    while (read < message.size()) {
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(until -
                                                                Clock::now())
              .count();
      if (remaining <= 0) return ETIMEDOUT;
      struct pollfd socket{fd_, POLLIN, 0};
      const auto ready = ::poll(&socket, 1, static_cast<int>(remaining));
      if (ready == 0) return ETIMEDOUT;
      if (ready < 0) {
        if (errno == EINTR) continue;
        return errno;
      }
      const auto bytes =
          ::recv(fd_, message.data() + read, message.size() - read, 0);
      if (bytes < 0 && errno == EINTR) continue;
      if (bytes <= 0) return bytes == 0 ? EPIPE : errno;
      read += static_cast<std::size_t>(bytes);
    }
    return 0;
  }

  int KillAndWait(int& status) noexcept {
    if (pid_ <= 0) return ECHILD;
    // pid_ is a directly spawned, unreaped child. We never signal a PID
    // after waitpid has reaped it.
    if (::kill(pid_, SIGKILL) != 0 && errno != ESRCH) return errno;
    return WaitForExit(status);
  }

  int WaitForExit(int& status) noexcept {
    if (pid_ <= 0) return ECHILD;
    const auto until = Clock::now() + std::chrono::seconds(3);
    do {
      const auto result = wait_pid_(pid_, &status, WNOHANG);
      if (result == pid_) {
        pid_ = -1;
        return 0;
      }
      if (result < 0 && errno != EINTR) {
        const int error = errno;
        if (error == ECHILD) {
          // The PID is no longer waitable and may be reused. We never
          // obtained an exit status, so leave the shared database in place.
          fixture_->directory.Preserve();
          pid_ = -1;
        }
        return error;
      }
      // This is a bounded reap poll, independent of checkpoint timing.
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (Clock::now() < until);
    return ETIMEDOUT;
  }

 private:
  static void Check(int error, const char* operation) {
    if (error != 0)
      throw std::system_error(error, std::generic_category(), operation);
  }

  static void ReportCleanupFailure(const char* scenario, const char* action,
                                   int error,
                                   const std::string& path) noexcept {
    try {
      ADD_FAILURE() << scenario << ": " << action << " failed (error " << error
                    << ") for " << path;
    } catch (...) {
      std::fprintf(stderr, "%s: %s failed (error %d) for %s\n", scenario,
                   action, error, path.c_str());
      // GoogleTest can throw after recording a failure. If reporting
      // failed before it recorded one, fail the controller process.
      if (!::testing::Test::HasFailure()) std::abort();
    }
  }

  struct Fixture {
    explicit Fixture(const char* label)
        : database(directory.path() + "/db"), scenario(label) {}

    ~Fixture() noexcept {
      if (const auto error = directory.Cleanup()) {
        ReportCleanupFailure(scenario, "remove fixture", error.value(),
                             directory.path());
      }
    }

    TempDirectory directory;
    const std::string database;
    const char* scenario;
  };

  // Each controller holds the actual fixture through process cleanup. Only
  // the last controller can remove it, and any controller can preserve it.
  const std::shared_ptr<Fixture> fixture_;
  const char* scenario_;
  const WaitPid wait_pid_ = ::waitpid;
  int fd_ = -1;
  pid_t pid_ = -1;
};

}  // namespace lsmkv::test::crash
#endif
