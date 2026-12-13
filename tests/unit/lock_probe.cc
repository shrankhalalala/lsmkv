#include <memory>

#include "lsmkv/env.h"

int main(int argc, char** argv) {
  if (argc != 2) return 11;
  std::unique_ptr<lsmkv::FileLock> lock;
  const auto status = lsmkv::Env::Default()->LockFile(argv[1], lock);
  if (status.ok()) return 0;
  return status.IsIOError() ? 10 : 11;
}
