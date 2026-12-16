#ifndef LSMKV_METADATA_FORMAT_H_
#define LSMKV_METADATA_FORMAT_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

#include "db/internal_key.h"

namespace lsmkv::metadata {

using FileId = std::uint64_t;
inline constexpr FileId kExhaustedFileFloor = UINT64_MAX;
inline constexpr std::uint64_t kMaxOffset = INT64_MAX;
inline constexpr std::size_t kRootSize = 68;
inline constexpr std::size_t kMaxManifestRecord = 256U << 10;
inline constexpr std::uint64_t kBootstrapExtent = 84;

enum class FileKind { kWal, kTable, kTableTemp, kManifest, kManifestTemp };
struct NumberedFile {
  FileKind kind;
  FileId id;
};

bool ValidFileId(FileId id) noexcept;
bool ParseName(std::string_view name, NumberedFile& output) noexcept;
Status FileName(FileKind kind, FileId id, std::string& output);

// Holds the reserved high-water mark, including unpublished canonical names.
// The caller persists floor() before removing any observed numbered artifact.
class FileNumbers {
 public:
  explicit FileNumbers(FileId floor) : floor_(floor) {}
  void RaiseFloor(FileId floor) noexcept;
  void Observe(std::string_view name) noexcept;
  Status Reserve(FileId& output);
  FileId floor() const noexcept { return floor_; }

 private:
  FileId floor_;
};

struct Root {
  std::uint64_t publication = 0;
  FileId manifest = 0;
  std::uint64_t extent = 0;
  FileId active = 0;
  SequenceNumber durable = 0;
  std::uint64_t wal_end = 0;
};

enum class RootKind { kCurrent, kGuard };
bool operator==(const Root& a, const Root& b) noexcept;
Status EncodeRoot(RootKind kind, const Root& root, std::string& output);
Status DecodeRoot(RootKind kind, Slice bytes, Root& output);
Status NextPublication(std::uint64_t previous, std::uint64_t& output);

struct TableFile {
  FileId file = 0;
  std::uint64_t size = 0;
  SequenceNumber first = 0;
  SequenceNumber last = 0;
  std::uint64_t entries = 0;
  SequenceNumber min = 0;
  SequenceNumber max = 0;
  std::string smallest;
  std::string largest;
};
bool operator==(const TableFile& a, const TableFile& b) noexcept;
bool ValidTable(const TableFile& table);

struct SnapshotBegin {
  SequenceNumber flushed;
  FileId active;
  FileId sealed;
  SequenceNumber through;
  FileId next;
  std::uint64_t count;
};
struct SnapshotTable {
  TableFile table;
};
struct SnapshotEnd {
  std::uint64_t count;
};
struct Rotate {
  FileId old_active;
  FileId new_active;
  SequenceNumber through;
  FileId next;
};
struct FlushBegin {
  FileId sealed;
  FileId active;
  SequenceNumber through;
  FileId next;
  std::uint64_t count;
};
struct FlushTable {
  TableFile table;
};
struct FlushCommit {
  FileId sealed;
  SequenceNumber through;
  std::uint64_t count;
};
using Record = std::variant<SnapshotBegin, SnapshotTable, SnapshotEnd, Rotate,
                            FlushBegin, FlushTable, FlushCommit>;

// Logical records include the tag. Physical framing is shared with WAL.
Status EncodeRecord(const Record& record, std::string& output);
Status DecodeRecord(Slice bytes, Record& output);
// Internal streaming encoders reuse scratch; allocation errors propagate.
Status EncodeRecordInto(const Record& record, std::string& scratch);
Status EncodeDescriptorInto(bool flush, const TableFile& table,
                            std::string& scratch);

}  // namespace lsmkv::metadata

#endif
