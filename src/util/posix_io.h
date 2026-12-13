#ifndef LSMKV_UTIL_POSIX_IO_H_
#define LSMKV_UTIL_POSIX_IO_H_

#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include "lsmkv/slice.h"
#include "lsmkv/status.h"

namespace lsmkv::posix {

Status IOError(std::string_view operation, int error);
Status PathError(std::string_view operation, int error);

template <typename Call, typename Failure = int>
auto RetryOnEintr(Call call, Failure failure = -1) {
  auto result = call();
  while (result == failure && errno == EINTR) {
    result = call();
  }
  return result;
}

inline constexpr auto kMaxIoSize =
    static_cast<std::size_t>(std::numeric_limits<ssize_t>::max());
inline constexpr auto kMaxOffset =
    static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());

template <typename Write>
Status WriteAll(Slice bytes, Write write) {
  while (!bytes.empty()) {
    const auto count = std::min(bytes.size(), kMaxIoSize);
    const auto written =
        RetryOnEintr([&] { return write(bytes.data(), count); });
    if (written < 0) {
      return IOError("write", errno);
    }
    if (written == 0) {
      return Status::IOError("write made no progress");
    }
    bytes.remove_prefix(static_cast<std::size_t>(written));
  }
  return Status::OK();
}

template <typename Read>
Status ReadAt(std::uint64_t offset, char* scratch, std::size_t size,
              std::size_t& bytes_read, Read read) {
  if (offset > kMaxOffset || size > kMaxOffset - offset ||
      (size != 0 && scratch == nullptr)) {
    return Status::InvalidArgument();
  }
  std::size_t done = 0;
  while (done < size) {
    const auto count = std::min(size - done, kMaxIoSize);
    const auto result = RetryOnEintr([&] {
      return read(scratch + done, count, static_cast<off_t>(offset + done));
    });
    if (result < 0) {
      return IOError("pread", errno);
    }
    if (result == 0) {
      break;
    }
    done += static_cast<std::size_t>(result);
  }
  bytes_read = done;
  return Status::OK();
}

}  // namespace lsmkv::posix

#endif  // LSMKV_UTIL_POSIX_IO_H_
