#include <signal.h>

#include <array>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>

#include "db/internal_key.h"
#include "lsmkv/env.h"
#include "table/table.h"

namespace {

constexpr char kUsage[] =
    "Usage: sst_dump --verify FILE\n"
    "       sst_dump --help\n";
constexpr char kHex[] = "0123456789abcdef";

void WritePath(std::ostream& out, std::string_view path) {
  out.put('"');
  for (const char byte : path) {
    const auto value = static_cast<unsigned char>(byte);
    if (value >= 0x20 && value <= 0x7e && byte != '"' && byte != '\\') {
      out.put(byte);
    } else {
      out << "\\x" << kHex[value >> 4] << kHex[value & 0xf];
    }
  }
  out.put('"');
}

void WriteHex(std::ostream& out, lsmkv::Slice bytes) {
  out << "0x";
  std::array<char, 512> buffer{};
  std::size_t used = 0;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const auto byte = bytes[i];
    buffer[used++] = kHex[byte >> 4];
    buffer[used++] = kHex[byte & 0xf];
    if (used == buffer.size()) {
      out.write(buffer.data(), static_cast<std::streamsize>(used));
      if (!out) return;
      used = 0;
    }
  }
  if (used != 0) out.write(buffer.data(), static_cast<std::streamsize>(used));
}

void WriteBoundary(std::string_view name, const lsmkv::ParsedInternalKey& key) {
  std::cout << name << "_user_key=";
  WriteHex(std::cout, key.user_key);
  std::cout << '\n'
            << name << "_sequence=" << key.sequence << '\n'
            << name << "_type="
            << (key.type == lsmkv::ValueType::kTypeDeletion ? "deletion"
                                                            : "value")
            << '\n';
}

int Error(std::string_view stage, std::string_view path,
          const lsmkv::Status& status) {
  std::cerr << "sst_dump: " << stage << ' ';
  WritePath(std::cerr, path);
  std::cerr << ": " << status.ToString() << '\n';
  return 1;
}

int CheckOutput() {
  if (std::cout.flush()) return 0;
  std::cerr << "sst_dump: failed to write standard output\n";
  return 1;
}

int Verify(const char* path) {
  std::shared_ptr<const lsmkv::table::Table> table;
  auto status = lsmkv::table::Table::Open(*lsmkv::Env::Default(), path, table);
  if (!status.ok()) return Error("open", path, status);

  lsmkv::table::TableProperties properties;
  status = table->Verify(properties);
  if (!status.ok()) return Error("verify", path, status);

  lsmkv::ParsedInternalKey smallest;
  lsmkv::ParsedInternalKey largest;
  status = lsmkv::ParseInternalKey(lsmkv::Slice(properties.smallest), smallest);
  if (!status.ok()) return Error("decode smallest key", path, status);
  status = lsmkv::ParseInternalKey(lsmkv::Slice(properties.largest), largest);
  if (!status.ok()) return Error("decode largest key", path, status);

  std::cout << "format=LSMKVSST\nversion=1\n"
            << "file_bytes=" << properties.file_size << '\n'
            << "data_blocks=" << properties.data_blocks << '\n'
            << "entries=" << properties.entries << '\n'
            << "min_sequence=" << properties.min_sequence << '\n'
            << "max_sequence=" << properties.max_sequence << '\n';
  WriteBoundary("smallest", smallest);
  WriteBoundary("largest", largest);
  return CheckOutput();
}

}  // namespace

int main(int argc, char** argv) try {
  // Report a closed output pipe through the same status as other write errors.
  struct sigaction ignore{};
  ignore.sa_handler = SIG_IGN;
  if (sigemptyset(&ignore.sa_mask) != 0 ||
      ::sigaction(SIGPIPE, &ignore, nullptr) != 0) {
    std::cerr << "sst_dump: failed to configure output error handling\n";
    return 1;
  }

  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    std::cout << kUsage;
    return CheckOutput();
  }
  if (argc != 3 || std::string_view(argv[1]) != "--verify" ||
      argv[2][0] == '\0' || argv[2][0] == '-') {
    std::cerr << kUsage;
    return 2;
  }
  return Verify(argv[2]);
} catch (const std::bad_alloc&) {
  std::cerr << "sst_dump: ResourceExhausted\n";
  return 1;
} catch (const std::length_error&) {
  std::cerr << "sst_dump: ResourceExhausted\n";
  return 1;
}
