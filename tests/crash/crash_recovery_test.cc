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
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <ostream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "../fuzz/temp_directory.h"
#include "../support/read_fixture.h"
#include "crash_protocol.h"
#include "db/db_impl.h"
#include "lsmkv/db.h"

namespace lsmkv::test::crash {

void PrintTo(const Scenario& scenario, std::ostream* out) {
  *out << scenario.name;
}

}  // namespace lsmkv::test::crash

extern char** environ;

namespace lsmkv::test::crash {
namespace {

using Clock = std::chrono::steady_clock;

class Child {
 public:
  explicit Child(const char* scenario) : scenario_(scenario) {}
  ~Child() noexcept {
    int ignored = 0;
    if (pid_ > 0) {
      if (const auto error = KillAndWait(ignored)) {
        directory_.Preserve();
        ReportCleanupFailure("reap worker (fixture retained)", error);
      }
    }
    if (fd_ >= 0 && ::close(fd_) != 0) {
      ReportCleanupFailure("close controller channel", errno);
    }
    if (const auto error = directory_.Cleanup()) {
      ReportCleanupFailure("remove fixture", error.value());
    }
  }

  const std::string& directory() const noexcept { return directory_.path(); }
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;

  void Start(std::string database, std::string checkpoint) {
    std::string executable = LSMKV_CRASH_WORKER;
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
          std::array<char*, 4> args{executable.data(), database.data(),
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

  int Receive(Message& message) {
    const auto until = Clock::now() + std::chrono::seconds(8);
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
    const auto until = Clock::now() + std::chrono::seconds(3);
    do {
      const auto result = ::waitpid(pid_, &status, WNOHANG);
      if (result == pid_) {
        pid_ = -1;
        return 0;
      }
      if (result < 0 && errno != EINTR) {
        const int error = errno;
        if (error == ECHILD) pid_ = -1;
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

  void ReportCleanupFailure(const char* action, int error) const noexcept {
    try {
      ADD_FAILURE() << scenario_ << ": " << action << " failed (error " << error
                    << ") for " << directory_.path();
    } catch (...) {
      std::fprintf(stderr, "%s: %s failed (error %d) for %s\n", scenario_,
                   action, error, directory_.path().c_str());
      // GoogleTest can throw after recording a failure. If reporting
      // failed before it recorded one, fail the controller process.
      if (!::testing::Test::HasFailure()) std::abort();
    }
  }

  TempDirectory directory_;
  const char* scenario_;
  int fd_ = -1;
  pid_t pid_ = -1;
};

void ExpectEvent(Child& child, Event event, std::uint8_t id, SyncResult sync) {
  Message message{};
  ASSERT_EQ(child.Receive(message), 0);
  ASSERT_EQ(message, MakeMessage(event, id, sync))
      << "received event=" << unsigned(message[0])
      << " id=" << unsigned(message[1]) << " sync=" << unsigned(message[2]);
}

SyncResult SyncAtCheckpoint(Point point) noexcept {
  switch (point) {
    case Point::kAfterSync:
    case Point::kFragmentedAfterSync:
    case Point::kPartialLink:
    case Point::kBeforeCommit:
    case Point::kAfterCommit:
    case Point::kAfterAck:
      return SyncResult::kSucceeded;
    default:
      return SyncResult::kNone;
  }
}

void ExpectState(DB& db, const ReferenceModel& model) {
  EXPECT_EQ(DBTestAccess::Committed(db), model.Sequence());
  for (const auto& key : model.Known()) {
    const auto* expected = model.Get(key);
    std::string value("left alone");
    const auto status = db.Get({}, Slice(key), &value);
    if (expected) {
      EXPECT_TRUE(status.ok()) << status.ToString();
      EXPECT_TRUE(value == *expected)
          << "key bytes=" << key.size()
          << " expected value bytes=" << expected->size()
          << " actual value bytes=" << value.size();
    } else {
      EXPECT_TRUE(status.IsNotFound()) << status.ToString();
      EXPECT_EQ(value, "left alone");
    }
  }
}

class ProcessCrashTest : public ::testing::TestWithParam<Scenario> {};

TEST_P(ProcessCrashTest, RecoversAcknowledgedPrefixAndCanAppend) {
  const auto scenario = GetParam();
  const auto plan = Plan(IsFragmented(scenario.point));
  SCOPED_TRACE(scenario.name);
  Child worker(scenario.name);
  const auto database = worker.directory() + "/db";
  const auto log = database + "/000001.log";
  constexpr std::size_t kFixtureBound = 128U * 1024U;
  const auto read_wal = [&](std::string& out) {
    const auto status =
        ReadFixtureBytes(*Env::Default(), log, kFixtureBound, out);
    ASSERT_TRUE(status.ok()) << status.ToString();
  };
  worker.Start(database, scenario.name);
  ASSERT_NO_FATAL_FAILURE(
      ExpectEvent(worker, Event::kReady, 0, SyncResult::kSucceeded));

  std::array<bool, 4> acknowledged{};
  ReferenceModel prior;
  for (const auto& batch : plan) {
    for (const auto& op : batch.mutations) prior.Remember(op.key);
  }
  for (std::size_t i = 0; i < 2; ++i) {
    ASSERT_TRUE(worker.Submit(plan[i].id));
    const auto sync = plan[i].sync ? SyncResult::kSucceeded : SyncResult::kNone;
    ASSERT_NO_FATAL_FAILURE(ExpectEvent(worker, Event::kAck, plan[i].id, sync));
    acknowledged[i] = true;
    prior.Apply(plan[i].mutations);
  }
  std::string baseline;
  ASSERT_NO_FATAL_FAILURE(read_wal(baseline));
  const auto baseline_size = baseline.size();
  ASSERT_TRUE(worker.Submit(plan[2].id));
  const auto event = scenario.point == Point::kAfterAck ? Event::kAck
                     : scenario.point == Point::kFailedComplete
                         ? Event::kFailed
                         : Event::kParked;
  ASSERT_NO_FATAL_FAILURE(
      ExpectEvent(worker, event, plan[2].id, SyncAtCheckpoint(scenario.point)));
  if (event == Event::kAck) acknowledged[2] = true;
  int child_status = 0;
  ASSERT_EQ(worker.KillAndWait(child_status), 0);
  ASSERT_TRUE(WIFSIGNALED(child_status));
  ASSERT_EQ(WTERMSIG(child_status), SIGKILL);

  std::string crashed;
  ASSERT_NO_FATAL_FAILURE(read_wal(crashed));
  const auto crashed_size = crashed.size();
  // The fixture starts in block zero. Confirm the physical boundary
  // independently from the engine reader before checking recovered state.
  if (scenario.point == Point::kPartialHeader) {
    EXPECT_EQ(crashed_size, baseline_size + 3);
  }
  if (scenario.point == Point::kAfterHeader) {
    EXPECT_EQ(crashed_size, baseline_size + 7);
  }
  if (scenario.point == Point::kPartialPayload) {
    EXPECT_EQ(crashed_size, baseline_size + 10);
  }
  if (scenario.point == Point::kFragmented) {
    EXPECT_EQ(crashed_size, 32768U + 7U);
  }
  if (scenario.point == Point::kFragmentedAfterSync) {
    EXPECT_GT(crashed_size, 2U * 32768U);
  }
  Options options;
  options.create_if_missing = false;
  options.paranoid_checks = true;
  std::unique_ptr<DB> recovered;
  auto status = DB::Open(options, database, &recovered);
  std::string post_open;
  if (scenario.torn) {
    ASSERT_TRUE(status.IsCorruption()) << status.ToString();
    EXPECT_EQ(recovered, nullptr);
    EXPECT_GT(crashed_size, baseline_size);
    ASSERT_NO_FATAL_FAILURE(read_wal(post_open));
    EXPECT_TRUE(post_open == crashed) << "Open changed existing WAL bytes";
    options.paranoid_checks = false;
    status = DB::Open(options, database, &recovered);
    ASSERT_TRUE(status.ok()) << status.ToString();
    ASSERT_NO_FATAL_FAILURE(read_wal(post_open));
    EXPECT_TRUE(post_open == baseline) << "repair changed the validated prefix";
  } else {
    ASSERT_TRUE(status.ok()) << status.ToString();
    ASSERT_NO_FATAL_FAILURE(read_wal(post_open));
    EXPECT_TRUE(post_open == crashed) << "Open changed existing WAL bytes";
    if (scenario.complete) {
      EXPECT_GT(crashed_size, baseline_size);
    } else {
      EXPECT_TRUE(crashed == baseline)
          << "checkpoint changed the acknowledged WAL";
    }
  }

  // The expected prefix comes from the messages and controlled syscall
  // boundary, independently of the engine's WAL parser.
  if (scenario.complete) prior.Apply(plan[2].mutations);
  if (acknowledged[2]) {
    EXPECT_TRUE(scenario.complete);
  }
  ExpectState(*recovered, prior);
  const auto recovered_sequence = DBTestAccess::Committed(*recovered);
  unsigned sync_acks = 0;
  unsigned async_acks = 0;
  for (std::size_t i = 0; i < acknowledged.size(); ++i) {
    if (acknowledged[i]) {
      if (plan[i].sync)
        ++sync_acks;
      else
        ++async_acks;
    }
  }
  const std::vector<Mutation> next{{true, "parent-append", "after-crash"}};
  ASSERT_TRUE(
      recovered->Put({true}, Slice(next[0].key), Slice(next[0].value)).ok());
  prior.Apply(next);
  recovered.reset();
  options.paranoid_checks = true;
  ASSERT_TRUE(DB::Open(options, database, &recovered).ok());
  ExpectState(*recovered, prior);
  std::cout << "scenario=" << scenario.name << " sync_acks=" << sync_acks
            << " async_acks=" << async_acks << " inflight="
            << (event == Event::kFailed ? "uncertain"
                : event == Event::kAck  ? "acknowledged"
                                        : "unacknowledged")
            << " recovered_seq=" << recovered_sequence
            << " append_reopen_seq=" << DBTestAccess::Committed(*recovered)
            << " repaired=" << scenario.torn << '\n';
}

INSTANTIATE_TEST_SUITE_P(SingleWal, ProcessCrashTest,
                         ::testing::ValuesIn(kScenarios),
                         [](const auto& parameter) {
                           return parameter.param.name;
                         });

}  // namespace
}  // namespace lsmkv::test::crash
