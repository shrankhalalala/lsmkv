#include "metadata/format.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "table/table_format.h"
#include "util/coding.h"
#include "util/crc32c.h"
#include "util/posix_io.h"

namespace lsmkv::metadata {
namespace {

using coding::ConsumeFixed32;
using coding::ConsumeFixed64;
using coding::PutFixed32;
using coding::PutFixed64;

constexpr std::uint32_t kKeyMax = kMaxUserKeySize + kInternalKeyTrailerSize;

struct NamePattern {
  FileKind kind;
  std::string_view prefix;
  std::string_view suffix;
};
constexpr NamePattern kNames[] = {
    {FileKind::kWal, "", ".log"},
    {FileKind::kTable, "", ".sst"},
    {FileKind::kTableTemp, "", ".sst.tmp"},
    {FileKind::kManifest, "MANIFEST-", ""},
    {FileKind::kManifestTemp, "MANIFEST-", ".tmp"},
};

bool ValidRoot(const Root& r) noexcept {
  constexpr auto limit = std::min(kMaxOffset, posix::kMaxOffset);
  return r.publication != 0 && ValidFileId(r.manifest) &&
         ValidFileId(r.active) && r.active != r.manifest && r.extent != 0 &&
         r.extent <= limit && r.wal_end <= limit &&
         r.durable <= kMaxSequenceNumber && (r.wal_end == 0 || r.durable != 0);
}

std::string_view Magic(RootKind kind) {
  return kind == RootKind::kCurrent ? "LSMKVCUR" : "LSMKVGRD";
}

template <typename... Field>
bool Consume(Slice& input, Field&... fields) {
  return (ConsumeFixed64(input, fields) && ...);
}

template <typename... Field>
void Put(std::string& output, Field... fields) {
  (PutFixed64(output, fields), ...);
}

void PutTable(std::string& bytes, const TableFile& t) {
  Put(bytes, t.file, t.size, t.first, t.last, t.entries, t.min, t.max);
  coding::PutLengthPrefixedSlice(bytes, Slice(t.smallest), kKeyMax);
  coding::PutLengthPrefixedSlice(bytes, Slice(t.largest), kKeyMax);
}

bool ReadTable(Slice& bytes, TableFile& t) {
  Slice smallest, largest;
  if (!Consume(bytes, t.file, t.size, t.first, t.last, t.entries, t.min,
               t.max) ||
      !coding::ConsumeLengthPrefixedSlice(bytes, kKeyMax, smallest) ||
      !coding::ConsumeLengthPrefixedSlice(bytes, kKeyMax, largest) ||
      !bytes.empty()) {
    return false;
  }
  t.smallest = smallest.ToString();
  t.largest = largest.ToString();
  return ValidTable(t);
}

}  // namespace

bool ValidFileId(FileId id) noexcept {
  return id != 0 && id != kExhaustedFileFloor;
}

bool ParseName(std::string_view name, NumberedFile& output) noexcept {
  for (const auto& pattern : kNames) {
    const auto overhead = pattern.prefix.size() + pattern.suffix.size();
    if (name.size() < overhead + 6 ||
        name.substr(0, pattern.prefix.size()) != pattern.prefix ||
        name.substr(name.size() - pattern.suffix.size()) != pattern.suffix) {
      continue;
    }
    const auto digits =
        name.substr(pattern.prefix.size(), name.size() - overhead);
    if (digits.size() > 20 || (digits.size() > 6 && digits.front() == '0'))
      continue;
    FileId id = 0;
    bool valid = true;
    for (const auto ch : digits) {
      if (ch < '0' || ch > '9' ||
          id > (kExhaustedFileFloor - 1 - static_cast<unsigned>(ch - '0')) /
                   10) {
        valid = false;
        break;
      }
      id = id * 10 + static_cast<unsigned>(ch - '0');
    }
    if (valid && ValidFileId(id)) {
      output = {pattern.kind, id};
      return true;
    }
  }
  return false;
}

Status FileName(FileKind kind, FileId id, std::string& output) try {
  if (!ValidFileId(id)) return Status::InvalidArgument();
  for (const auto& pattern : kNames) {
    if (pattern.kind != kind) continue;
    std::string name(pattern.prefix);
    const auto digits = std::to_string(id);
    if (digits.size() < 6) name.append(6 - digits.size(), '0');
    name.append(digits).append(pattern.suffix);
    output.swap(name);
    return Status::OK();
  }
  return Status::InvalidArgument();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
}

void FileNumbers::Observe(std::string_view name) noexcept {
  NumberedFile parsed{};
  if (ParseName(name, parsed)) RaiseFloor(parsed.id + 1);
}

void FileNumbers::RaiseFloor(FileId floor) noexcept {
  floor_ = std::max(floor_, floor);
}

Status FileNumbers::Reserve(FileId& output) {
  if (floor_ == 0) return Status::InvalidArgument();
  if (floor_ == kExhaustedFileFloor) return Status::ResourceExhausted();
  output = floor_++;
  return Status::OK();
}

bool operator==(const Root& a, const Root& b) noexcept {
  return std::tie(a.publication, a.manifest, a.extent, a.active, a.durable,
                  a.wal_end) == std::tie(b.publication, b.manifest, b.extent,
                                         b.active, b.durable, b.wal_end);
}

Status EncodeRoot(RootKind kind, const Root& r, std::string& output) try {
  if (!ValidRoot(r)) return Status::InvalidArgument();
  std::string bytes(Magic(kind));
  PutFixed32(bytes, 1);
  PutFixed32(bytes, 0);
  Put(bytes, r.publication, r.manifest, r.extent, r.active, r.durable,
      r.wal_end);
  PutFixed32(bytes, crc32c::Mask(crc32c::Value(Slice(bytes))));
  output.swap(bytes);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
}

Status DecodeRoot(RootKind kind, Slice bytes, Root& output) {
  if (bytes.size() != kRootSize || Slice(bytes.data(), 8) != Slice(Magic(kind)))
    return Status::Corruption("invalid root envelope");
  Slice payload(bytes.data(), 64);
  bytes.remove_prefix(64);
  std::uint32_t crc = 0;
  if (!ConsumeFixed32(bytes, crc) ||
      crc != crc32c::Mask(crc32c::Value(payload)))
    return Status::Corruption("root checksum mismatch");
  payload.remove_prefix(8);
  std::uint32_t version = 0, reserved = 0;
  ConsumeFixed32(payload, version);
  if (version != 1) return Status::NotSupported("root version");
  Root r;
  if (!ConsumeFixed32(payload, reserved) || reserved != 0 ||
      !Consume(payload, r.publication, r.manifest, r.extent, r.active,
               r.durable, r.wal_end) ||
      !ValidRoot(r)) {
    return Status::Corruption("invalid root fields");
  }
  output = r;
  return Status::OK();
}

Status NextPublication(std::uint64_t previous, std::uint64_t& output) {
  if (previous == UINT64_MAX) return Status::ResourceExhausted();
  output = previous + 1;
  return Status::OK();
}

bool operator==(const TableFile& a, const TableFile& b) noexcept {
  return std::tie(a.file, a.size, a.first, a.last, a.entries, a.min, a.max,
                  a.smallest, a.largest) ==
         std::tie(b.file, b.size, b.first, b.last, b.entries, b.min, b.max,
                  b.smallest, b.largest);
}

bool ValidTable(const TableFile& t) {
  if (!ValidFileId(t.file) || t.size == 0 || t.size > table::kMaxTableSize ||
      t.first == 0 || t.first > t.min || t.min > t.max || t.max > t.last ||
      t.last > kMaxSequenceNumber || t.entries == 0 ||
      t.entries > t.last - t.first + 1)
    return false;
  ParsedInternalKey low, high;
  if (!ParseInternalKey(Slice(t.smallest), low).ok() ||
      !ParseInternalKey(Slice(t.largest), high).ok() || low.sequence < t.min ||
      low.sequence > t.max || high.sequence < t.min || high.sequence > t.max) {
    return false;
  }
  const auto order =
      InternalKeyComparator{}.Compare(Slice(t.smallest), Slice(t.largest));
  return t.entries == 1 ? order == 0 : order < 0;
}

Status EncodeDescriptorInto(bool flush, const TableFile& table,
                            std::string& scratch) {
  if (!ValidTable(table)) return Status::InvalidArgument();
  scratch.assign(1, flush ? char{6} : char{2});
  PutTable(scratch, table);
  return Status::OK();
}

Status EncodeRecordInto(const Record& record, std::string& scratch) {
  if (const auto* t = std::get_if<SnapshotTable>(&record))
    return EncodeDescriptorInto(false, t->table, scratch);
  if (const auto* t = std::get_if<FlushTable>(&record))
    return EncodeDescriptorInto(true, t->table, scratch);
  scratch.assign(1, static_cast<char>(record.index() + 1));
  if (const auto* r = std::get_if<SnapshotBegin>(&record)) {
    scratch.append("LSMKVMAN");
    PutFixed32(scratch, 1);
    Put(scratch, r->flushed, r->active, r->sealed, r->through, r->next,
        r->count);
  } else if (const auto* end = std::get_if<SnapshotEnd>(&record)) {
    Put(scratch, end->count);
  } else if (const auto* rotate = std::get_if<Rotate>(&record)) {
    Put(scratch, rotate->old_active, rotate->new_active, rotate->through,
        rotate->next);
  } else if (const auto* begin = std::get_if<FlushBegin>(&record)) {
    Put(scratch, begin->sealed, begin->active, begin->through, begin->next,
        begin->count);
  } else {
    const auto& commit = std::get<FlushCommit>(record);
    Put(scratch, commit.sealed, commit.through, commit.count);
  }
  return Status::OK();
}

Status EncodeRecord(const Record& record, std::string& output) try {
  std::string bytes;
  const auto status = EncodeRecordInto(record, bytes);
  if (status.ok()) output.swap(bytes);
  return status;
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status DecodeRecord(Slice bytes, Record& output) try {
  if (bytes.empty() || bytes.size() > kMaxManifestRecord)
    return Status::Corruption();
  auto tag = bytes[0];
  bytes.remove_prefix(1);
  Record result;
  bool valid = false;
  switch (tag) {
    case 1: {
      if (bytes.size() < 12 || Slice(bytes.data(), 8) != Slice("LSMKVMAN", 8))
        return Status::Corruption("manifest magic");
      bytes.remove_prefix(8);
      std::uint32_t version = 0;
      ConsumeFixed32(bytes, version);
      if (version != 1) return Status::NotSupported("manifest version");
      SnapshotBegin r{};
      valid = Consume(bytes, r.flushed, r.active, r.sealed, r.through, r.next,
                      r.count);
      result = r;
      break;
    }
    case 2: {
      SnapshotTable r;
      valid = ReadTable(bytes, r.table);
      result = std::move(r);
      break;
    }
    case 3: {
      SnapshotEnd r{};
      valid = Consume(bytes, r.count);
      result = r;
      break;
    }
    case 4: {
      Rotate r{};
      valid = Consume(bytes, r.old_active, r.new_active, r.through, r.next);
      result = r;
      break;
    }
    case 5: {
      FlushBegin r{};
      valid = Consume(bytes, r.sealed, r.active, r.through, r.next, r.count);
      result = r;
      break;
    }
    case 6: {
      FlushTable r;
      valid = ReadTable(bytes, r.table);
      result = std::move(r);
      break;
    }
    case 7: {
      FlushCommit r{};
      valid = Consume(bytes, r.sealed, r.through, r.count);
      result = r;
      break;
    }
  }
  if (!valid || !bytes.empty())
    return Status::Corruption("invalid manifest record");
  output = std::move(result);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

}  // namespace lsmkv::metadata
