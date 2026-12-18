#include <memory>
#include <string_view>

#include "db/db_impl.h"
#include "lsmkv/db.h"
#include "lsmkv/env.h"

int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--db") {
    std::unique_ptr<lsmkv::DB> db;
    lsmkv::Options options;
    options.create_if_missing = false;
    const auto status = lsmkv::DBTestAccess::OpenM1(options, argv[2], &db);
    if (status.ok()) return 0;
    return status.IsIOError() ? 10 : 11;
  }
  if (argc != 2) return 11;
  std::unique_ptr<lsmkv::FileLock> lock;
  const auto status = lsmkv::Env::Default()->LockFile(argv[1], lock);
  if (status.ok()) return 0;
  return status.IsIOError() ? 10 : 11;
}
