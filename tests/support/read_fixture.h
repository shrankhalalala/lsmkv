#ifndef LSMKV_TESTS_SUPPORT_READ_FIXTURE_H_
#define LSMKV_TESTS_SUPPORT_READ_FIXTURE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "lsmkv/env.h"

namespace lsmkv::test {

// The caller supplies a bound derived from its own fixture. Snapshot bytes
// without interpreting WAL contents, and leave output alone on an I/O error.
inline Status ReadFixtureBytes(Env& env, const std::string& path,
                               std::size_t maximum, std::string& output) {
  std::unique_ptr<RandomAccessFile> file;
  auto status = env.NewRandomAccessFile(path, file);
  if (!status.ok()) return status;
  std::uint64_t size = 0;
  status = file->Size(size);
  if (!status.ok()) return status;
  if (size > maximum)
    return Status::InvalidArgument("fixture exceeds read bound");
  std::string bytes(static_cast<std::size_t>(size), '\0');
  std::size_t read = 0;
  status = file->ReadAt(0, bytes.data(), bytes.size(), read);
  if (!status.ok()) return status;
  if (read != bytes.size()) return Status::IOError("short fixture read");
  status = file->Close();
  if (!status.ok()) return status;
  output.swap(bytes);
  return Status::OK();
}

}  // namespace lsmkv::test

#endif  // LSMKV_TESTS_SUPPORT_READ_FIXTURE_H_
