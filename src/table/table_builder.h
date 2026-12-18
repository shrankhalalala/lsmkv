#ifndef LSMKV_TABLE_TABLE_BUILDER_H_
#define LSMKV_TABLE_TABLE_BUILDER_H_

#include <memory>
#include <string>

#include "lsmkv/env.h"
#include "table/block_builder.h"
#include "table/table_format.h"

namespace lsmkv::table {

struct TableOptions {
  std::size_t block_size = 4096;
  std::uint32_t restart_interval = 16;
};

enum class TableAddResult { kAdded, kFull };

// The caller supplies and owns an empty, exclusively used append handle.
// The caller also owns sync, close and cleanup, including on failure.
class TableBuilder {
 public:
  [[nodiscard]] static Status Create(WritableFile& file, TableOptions options,
                                     std::unique_ptr<TableBuilder>& output);

  // On kFull the entry was not consumed. Finish this file and retry the same
  // entry in a fresh builder. Any error is terminal. Outputs survive failure.
  [[nodiscard]] Status Add(Slice key, Slice value, TableAddResult& result);
  [[nodiscard]] Status Finish(TableProperties& output);

 private:
  TableBuilder(WritableFile& file, TableOptions options);
  Status AppendBlock(Slice payload);
  Status FlushData(Slice separator);
  Status Fail(Status status);

  WritableFile& file_;
  std::size_t target_;
  BlockBuilder data_;
  BlockBuilder index_;
  std::uint64_t offset_ = 0;
  TableProperties properties_;
  Status failure_;
  bool full_ = false;
  bool finished_ = false;
};

}  // namespace lsmkv::table
#endif  // LSMKV_TABLE_TABLE_BUILDER_H_
