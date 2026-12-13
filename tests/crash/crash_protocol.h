#ifndef LSMKV_TESTS_CRASH_CRASH_PROTOCOL_H_
#define LSMKV_TESTS_CRASH_CRASH_PROTOCOL_H_

#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>

#include "../support/replay_fixture.h"

namespace lsmkv::test::crash {

enum class Point {
  kBeforePrepare,
  kDuringPrepare,
  kAfterPrepare,
  kBeforeHeader,
  kPartialHeader,
  kAfterHeader,
  kPartialPayload,
  kFragmented,
  kCompleteAppend,
  kBeforeSync,
  kAfterSync,
  kFragmentedAfterSync,
  kPartialLink,
  kBeforeCommit,
  kAfterCommit,
  kAfterAck,
  kFailedComplete,
};

struct Scenario {
  Point point;
  const char* name;
  bool torn = false;
  bool complete = false;
};

inline constexpr std::array<Scenario, 17> kScenarios{{
    {Point::kBeforePrepare, "BeforePrepare"},
    {Point::kDuringPrepare, "DuringPrepare"},
    {Point::kAfterPrepare, "AfterPrepare"},
    {Point::kBeforeHeader, "BeforeHeader"},
    {Point::kPartialHeader, "PartialHeader", true},
    {Point::kAfterHeader, "AfterHeader", true},
    {Point::kPartialPayload, "PartialPayload", true},
    {Point::kFragmented, "Fragmented", true},
    {Point::kCompleteAppend, "CompleteAppend", false, true},
    {Point::kBeforeSync, "BeforeSync", false, true},
    {Point::kAfterSync, "AfterSync", false, true},
    {Point::kFragmentedAfterSync, "FragmentedAfterSync", false, true},
    {Point::kPartialLink, "PartialLink", false, true},
    {Point::kBeforeCommit, "BeforeCommit", false, true},
    {Point::kAfterCommit, "AfterCommit", false, true},
    {Point::kAfterAck, "AfterAck", false, true},
    {Point::kFailedComplete, "FailedComplete", false, true},
}};

inline constexpr bool IsFragmented(Point point) noexcept {
  return point == Point::kFragmented || point == Point::kFragmentedAfterSync;
}

// Fixed-size events carry the batch ID and the underlying WAL sync outcome.
// The Ready event carries the initialization result.
enum class SyncResult : std::uint8_t { kNone, kSucceeded, kFailed, kMultiple };

enum class Event : std::uint8_t {
  kReady,
  kSubmit,
  kAck,
  kParked,
  kFailed,
  kError
};
using Message = std::array<std::uint8_t, 3>;

inline Message MakeMessage(Event event, std::uint8_t id,
                           SyncResult sync = SyncResult::kNone) noexcept {
  return {static_cast<std::uint8_t>(event), id,
          static_cast<std::uint8_t>(sync)};
}

inline bool SuppressSigpipe(int fd) noexcept {
#if defined(__APPLE__)
  const int enabled = 1;
  return ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled,
                      sizeof(enabled)) == 0;
#else
  (void)fd;
  return true;
#endif
}

inline bool Send(int fd, Message message) noexcept {
#if defined(__APPLE__)
  constexpr int flags = 0;
#else
  constexpr int flags = MSG_NOSIGNAL;
#endif
  std::size_t sent = 0;
  while (sent < message.size()) {
    const auto n =
        ::send(fd, message.data() + sent, message.size() - sent, flags);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

}  // namespace lsmkv::test::crash

#endif  // LSMKV_TESTS_CRASH_CRASH_PROTOCOL_H_
