#include "table/table_format.h"

#include <algorithm>
#include <new>
#include <stdexcept>

#include "util/coding.h"
#include "util/crc32c.h"

namespace lsmkv::table {
namespace {

constexpr char kMagic[] = "LSMKVSST";
constexpr std::size_t kHandleBytes = 32;
constexpr std::size_t kChecksumOffset = 36;
constexpr std::size_t kMagicOffset = 40;
constexpr std::uint32_t kVersion = 1;

std::uint32_t FooterChecksum(Slice prefix, Slice magic) noexcept {
  return crc32c::Mask(crc32c::Extend(crc32c::Value(prefix), magic));
}

}  // namespace

Status EncodeTableFooter(BlockHandle index, std::string& output) try {
  if (index.size == 0) return Status::InvalidArgument();
  std::string bytes;
  auto status = EncodeBlockHandle(index, bytes);
  if (!status.ok()) return status;
  // Two zero bytes encode the absent filter. Pad the rest with zeros.
  bytes.resize(kHandleBytes, '\0');
  coding::PutFixed32(bytes, kVersion);
  coding::PutFixed32(bytes, FooterChecksum(Slice(bytes), Slice(kMagic)));
  bytes.append(kMagic);
  output.swap(bytes);
  return Status::OK();
} catch (const std::bad_alloc&) {
  return Status::ResourceExhausted();
} catch (const std::length_error&) {
  return Status::ResourceExhausted();
}

Status DecodeTableFooter(Slice bytes, TableFooter& output) {
  if (bytes.size() != kTableFooterSize) return Status::Corruption();
  const Slice magic(bytes.data() + kMagicOffset,
                    kTableFooterSize - kMagicOffset);
  Slice fields(bytes.data() + kHandleBytes, kMagicOffset - kHandleBytes);
  std::uint32_t version = 0;
  std::uint32_t crc = 0;
  if (magic != Slice(kMagic) || !coding::ConsumeFixed32(fields, version) ||
      !coding::ConsumeFixed32(fields, crc) ||
      crc != FooterChecksum(Slice(bytes.data(), kChecksumOffset), magic)) {
    return Status::Corruption();
  }
  if (version != kVersion) return Status::NotSupported();

  TableFooter footer{};
  Slice handles(bytes.data(), kHandleBytes);
  if (!ConsumeBlockHandle(handles, footer.index).ok() ||
      footer.index.size == 0 ||
      !ConsumeBlockHandle(handles, footer.filter).ok() ||
      !std::all_of(handles.data(), handles.data() + handles.size(),
                   [](char byte) { return byte == 0; })) {
    return Status::Corruption();
  }
  output = footer;
  return Status::OK();
}

bool BlockExtentFits(BlockHandle handle, std::uint64_t limit,
                     std::uint64_t max_payload) noexcept {
  return handle.size > 0 && handle.size <= max_payload &&
         handle.offset <= limit && kBlockTrailerSize <= limit - handle.offset &&
         handle.size <= limit - handle.offset - kBlockTrailerSize;
}

}  // namespace lsmkv::table
