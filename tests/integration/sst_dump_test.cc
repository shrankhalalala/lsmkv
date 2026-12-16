#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "fuzz/temp_directory.h"
#include "gtest/gtest.h"
#include "table/table_builder.h"

extern char** environ;

namespace lsmkv {
namespace {

std::string Read(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  EXPECT_TRUE(input.is_open()) << path;
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

std::string Minimum() {
  std::istringstream hex(
      "00 08 00 01 01 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 4e d0 00 e7 "
      "00 08 02 01 01 00 00 00 00 00 00 00 13 00 00 00 00 01 00 00 00 00 60 c9 "
      "2d 99 "
      "18 15 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00"
      " 00 00 00 00 00 00 00 00 01 00 00 00 26 f4 91 fe 4c 53 4d 4b 56 53 53 "
      "54");
  std::string bytes;
  unsigned byte;
  while (hex >> std::hex >> byte) bytes.push_back(static_cast<char>(byte));
  return bytes;
}

void Fixed(std::string& out, std::uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) {
    out.push_back(static_cast<char>(value & 255));
    value >>= 8;
  }
}

std::uint32_t MaskedCrc(const std::string& bytes) {
  std::uint32_t crc = UINT32_MAX;
  for (char byte : bytes) {
    crc ^= static_cast<unsigned char>(byte);
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78U : 0U);
    }
  }
  crc ^= UINT32_MAX;
  return ((crc >> 15) | (crc << 17)) + 0xa282ead8U;
}

std::string Frame(std::string payload) {
  payload.push_back(0);
  Fixed(payload, MaskedCrc(payload), 4);
  return payload;
}

// Small independently encoded v1 fixture. All fields below fit single-byte
// varints and each entry is a restart.
void Entry(std::string& bytes, char key, const std::string& value,
           std::uint64_t tag = 257) {
  bytes.append("\x00\x09", 2);
  bytes.push_back(static_cast<char>(value.size()));
  bytes.push_back(key);
  Fixed(bytes, tag, 8);
  bytes += value;
}

std::string Data(char key, std::uint64_t tag = 257) {
  std::string bytes;
  Entry(bytes, key, {}, tag);
  Fixed(bytes, 0, 4);
  Fixed(bytes, 1, 4);
  return Frame(bytes);
}

std::string TableBytes(const std::string& data, const std::string& index) {
  std::string footer;
  footer.push_back(static_cast<char>(data.size()));
  footer.push_back(static_cast<char>(index.size()));
  footer.resize(32, 0);
  Fixed(footer, 1, 4);
  Fixed(footer, MaskedCrc(footer + "LSMKVSST"), 4);
  return data + Frame(index) + footer + "LSMKVSST";
}

std::string TwoBlocks(char first, char last, char separator,
                      char second_offset) {
  std::string index;
  Entry(index, separator, std::string("\0\x14", 2));
  Entry(index, last, std::string{second_offset, '\x14'});
  Fixed(index, 0, 4);
  Fixed(index, 14, 4);
  Fixed(index, 2, 4);
  return TableBytes(Data(first) + Data(last), index);
}

struct Result {
  int status = -1;
  std::string out;
  std::string err;
};

class SstDumpTest : public ::testing::Test {
 protected:
  std::filesystem::path Path(std::string_view name) const {
    return std::filesystem::path(files_.path()) / name;
  }

  std::string Write(std::string_view name, const std::string& bytes) {
    const auto path = Path(name);
    std::ofstream output(path, std::ios::binary);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    EXPECT_TRUE(output.good());
    return path.string();
  }

  std::set<std::string> Names() const {
    std::set<std::string> names;
    for (const auto& entry :
         std::filesystem::directory_iterator(files_.path())) {
      names.insert(entry.path().filename().string());
    }
    return names;
  }

  Result Run(const std::vector<std::string>& arguments,
             bool broken_pipe = false) {
    const auto stdout_path = std::filesystem::path(logs_.path()) / "stdout";
    const auto stderr_path = std::filesystem::path(logs_.path()) / "stderr";
    posix_spawn_file_actions_t actions;
    const auto init = ::posix_spawn_file_actions_init(&actions);
    EXPECT_EQ(init, 0);
    if (init != 0) return {};
    int pipe[2]{-1, -1};
    int error = 0;
    if (broken_pipe) {
      if (::pipe(pipe) == 0) {
        ::close(pipe[0]);
        error = ::posix_spawn_file_actions_adddup2(&actions, pipe[1],
                                                   STDOUT_FILENO);
        if (error == 0)
          error = ::posix_spawn_file_actions_addclose(&actions, pipe[1]);
      } else {
        error = errno;
      }
    } else {
      error = ::posix_spawn_file_actions_addopen(
          &actions, STDOUT_FILENO, stdout_path.c_str(),
          O_CREAT | O_WRONLY | O_TRUNC, 0600);
    }
    if (error == 0) {
      error = ::posix_spawn_file_actions_addopen(
          &actions, STDERR_FILENO, stderr_path.c_str(),
          O_CREAT | O_WRONLY | O_TRUNC, 0600);
    }

    std::vector<std::string> owned{LSMKV_SST_DUMP};
    owned.insert(owned.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& argument : owned) argv.push_back(argument.data());
    argv.push_back(nullptr);
    pid_t child = -1;
    if (error == 0) {
      error = ::posix_spawn(&child, argv[0], &actions, nullptr, argv.data(),
                            environ);
    }
    ::posix_spawn_file_actions_destroy(&actions);
    if (pipe[1] >= 0) ::close(pipe[1]);
    EXPECT_EQ(error, 0);
    if (error != 0) return {};
    int status = 0;
    pid_t waited;
    do {
      waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    EXPECT_EQ(waited, child);
    EXPECT_TRUE(WIFEXITED(status));
    return {waited == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1,
            broken_pipe ? std::string{} : Read(stdout_path), Read(stderr_path)};
  }

  test::TempDirectory files_;
  test::TempDirectory logs_;
};

TEST_F(SstDumpTest, HelpAndUsage) {
  const auto help = Run({"--help"});
  EXPECT_EQ(help.status, 0);
  EXPECT_EQ(help.out,
            "Usage: sst_dump --verify FILE\n       sst_dump --help\n");
  EXPECT_TRUE(help.err.empty());
  for (const auto& args :
       std::vector<std::vector<std::string>>{{},
                                             {"--verify"},
                                             {"file"},
                                             {"--dump", "file"},
                                             {"--verify", "--another"},
                                             {"--verify", ""},
                                             {"--help", "extra"},
                                             {"--verify", "file", "extra"}}) {
    const auto result = Run(args);
    EXPECT_EQ(result.status, 2);
    EXPECT_TRUE(result.out.empty());
    EXPECT_EQ(result.err, help.out);
  }
  EXPECT_TRUE(Names().empty());
}

TEST_F(SstDumpTest, PublishedGoldenRepeatAndReadOnly) {
  const auto golden = Minimum();
  ASSERT_EQ(golden.size(), 98U);
  const auto path = Write("table with spaces.sst", golden);
  const auto guard = Write("CURRENT.guard", "preserve guard");
  const auto before = Names();
  for (int run = 0; run < 2; ++run) {
    const auto result = Run({"--verify", path});
    EXPECT_EQ(result.status, 0);
    EXPECT_TRUE(result.err.empty());
    EXPECT_EQ(result.out,
              "format=LSMKVSST\nversion=1\nfile_bytes=98\ndata_blocks=1\n"
              "entries=1\nmin_sequence=1\nmax_sequence=1\n"
              "smallest_user_key=0x\nsmallest_sequence=1\nsmallest_type=value\n"
              "largest_user_key=0x\nlargest_sequence=1\nlargest_type=value\n");
    EXPECT_EQ(Read(path), golden);
    EXPECT_EQ(Read(guard), "preserve guard");
    EXPECT_EQ(Names(), before);
  }
}

TEST_F(SstDumpTest, OpenFailuresEscapePaths) {
  const auto result = Run({"--verify", Path("missing\n\t\x1b").string()});
  EXPECT_EQ(result.status, 1);
  EXPECT_TRUE(result.out.empty());
  EXPECT_NE(result.err.find("open"), std::string::npos);
  EXPECT_NE(result.err.find("NotFound"), std::string::npos);
  EXPECT_NE(result.err.find("missing\\x0a\\x09\\x1b"), std::string::npos);
  EXPECT_EQ(result.err.find('\x1b'), std::string::npos);
  EXPECT_EQ(result.err.find('\n'), result.err.size() - 1);

  const auto directory = Run({"--verify", files_.path()});
  EXPECT_EQ(directory.status, 1);
  EXPECT_TRUE(directory.out.empty());
  EXPECT_FALSE(directory.err.empty());

  if (::geteuid() != 0) {
    const auto path = Write("private.sst", Minimum());
    ASSERT_EQ(::chmod(path.c_str(), 0), 0);
    const auto denied = Run({"--verify", path});
    EXPECT_EQ(denied.status, 1);
    EXPECT_TRUE(denied.out.empty());
    EXPECT_NE(denied.err.find("IOError"), std::string::npos);
    EXPECT_TRUE(denied.err.find("Permission denied") != std::string::npos ||
                denied.err.find("errno=13") != std::string::npos);
    ASSERT_EQ(::chmod(path.c_str(), 0600), 0);
    EXPECT_EQ(Read(path), Minimum());
  }
}

TEST_F(SstDumpTest, CorruptionAndUnsupportedFormatsPreserveFiles) {
  const auto golden = Minimum();
  std::vector<std::string> inputs{"", golden.substr(0, golden.size() - 1)};
  for (const auto offset : {3U, 20U, 25U, 47U, 97U}) {
    auto damaged = golden;
    damaged[offset] ^= 1;
    inputs.push_back(damaged);
  }
  auto invalid_handle = golden;
  invalid_handle[35] = 1;
  auto index = invalid_handle.substr(24, 21);
  invalid_handle.replace(24, 26, Frame(index));
  inputs.push_back(invalid_handle);
  inputs.push_back(TwoBlocks('d', 'b', 'a', '\x19'));
  inputs.push_back(TwoBlocks('b', 'd', 'a', '\x19'));
  inputs.push_back(TwoBlocks('a', 'd', 'a', '\x18'));
  auto structural = golden;
  structural.replace(0, 24, Frame(std::string(19, '\0')));
  inputs.push_back(structural);
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    SCOPED_TRACE(i);
    const auto path = Write("corrupt.sst", inputs[i]);
    const auto before = Names();
    const auto result = Run({"--verify", path});
    EXPECT_EQ(result.status, 1);
    EXPECT_TRUE(result.out.empty());
    EXPECT_NE(result.err.find("Corruption"), std::string::npos);
    EXPECT_EQ(Read(path), inputs[i]);
    EXPECT_EQ(Names(), before);
  }
  auto prefix = golden.substr(50, 36);
  prefix[32] = 2;
  std::string version = golden.substr(0, 50) + prefix;
  Fixed(version, MaskedCrc(prefix + "LSMKVSST"), 4);
  version += "LSMKVSST";
  const auto path = Write("future.sst", version);
  const auto before = Names();
  const auto result = Run({"--verify", path});
  EXPECT_EQ(result.status, 1);
  EXPECT_TRUE(result.out.empty());
  EXPECT_NE(result.err.find("NotSupported"), std::string::npos);
  EXPECT_EQ(Read(path), version);
  EXPECT_EQ(Names(), before);
}

TEST_F(SstDumpTest, ValidMultipleBlocksAndLaterUnreadCorruption) {
  const auto bytes = TwoBlocks('a', 'd', 'b', '\x19');
  const auto good = Write("valid.sst", bytes);
  const auto result = Run({"--verify", good});
  EXPECT_EQ(result.status, 0);
  EXPECT_TRUE(result.err.empty());
  EXPECT_NE(result.out.find("data_blocks=2\nentries=2\n"), std::string::npos);
  auto bad = bytes;
  bad[29] ^= 1;
  const auto path = Write("second block damage.sst", bad);
  const auto before = Names();
  const auto failed = Run({"--verify", path});
  EXPECT_EQ(failed.status, 1);
  EXPECT_TRUE(failed.out.empty());
  EXPECT_NE(failed.err.find("verify"), std::string::npos);
  EXPECT_NE(failed.err.find("Corruption"), std::string::npos);
  EXPECT_EQ(Read(path), bad);
  EXPECT_EQ(Read(good), bytes);
  EXPECT_EQ(Names(), before);
}

TEST_F(SstDumpTest, BinaryHistoryAndMaximumSizes) {
  using namespace table;
  const auto path = Path("max entry.sst").string();
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(Env::Default()
                  ->NewWritableFile(path, WriteMode::kCreateExclusive, file)
                  .ok());
  std::unique_ptr<TableBuilder> builder;
  ASSERT_TRUE(TableBuilder::Create(*file, {4096, 16}, builder).ok());
  const std::string controls("\0\n\r\t\\\"\x1b\xff", 8);
  std::string largest(kMaxUserKeySize, '\xff');
  TableAddResult added{};
  InternalKey key;
  for (SequenceNumber seq = 64; seq > 0; --seq) {
    const std::string user = controls + std::string(128, 'a');
    ASSERT_TRUE(
        key.Assign(Slice(user), seq,
                   seq == 64 ? ValueType::kTypeDeletion : ValueType::kTypeValue)
            .ok());
    const std::string value = seq == 64 ? "" : controls + std::string(128, 'x');
    ASSERT_TRUE(builder->Add(key.Encode(), Slice(value), added).ok());
    ASSERT_EQ(added, TableAddResult::kAdded);
  }
  ASSERT_TRUE(
      key.Assign(Slice(largest), kMaxSequenceNumber, ValueType::kTypeValue)
          .ok());
  {
    const std::string value(kMaxDataValueSize, '\x1b');
    ASSERT_TRUE(builder->Add(key.Encode(), Slice(value), added).ok());
    ASSERT_EQ(added, TableAddResult::kAdded);
  }
  TableProperties properties;
  ASSERT_TRUE(builder->Finish(properties).ok());
  ASSERT_TRUE(file->Close().ok());
  const auto before = Names();
  const auto result = Run({"--verify", path});
  EXPECT_EQ(result.status, 0);
  EXPECT_TRUE(result.err.empty());
  EXPECT_NE(result.out.find(
                "entries=65\nmin_sequence=1\nmax_sequence=72057594037927935\n"),
            std::string::npos);
  EXPECT_NE(result.out.find("smallest_user_key=0x000a0d095c221bff"),
            std::string::npos);
  EXPECT_NE(result.out.find("smallest_sequence=64\nsmallest_type=deletion\n"),
            std::string::npos);
  EXPECT_NE(result.out.find("largest_user_key=0x" +
                            std::string(2 * kMaxUserKeySize, 'f') + '\n'),
            std::string::npos);
  for (const char c : result.out) {
    EXPECT_TRUE(c == '\n' || (c >= 0x20 && c <= 0x7e));
  }
  EXPECT_EQ(Names(), before);
  EXPECT_EQ(std::filesystem::file_size(path), properties.file_size);
}

TEST_F(SstDumpTest, InteriorSequenceExtremaAcrossBlocks) {
  constexpr std::uint64_t max_value_tag = UINT64_MAX - 254;
  // Each record occupies a 25-byte framed data block. The two b versions
  // contribute both sequence extrema without being table boundaries.
  const auto data = Data('a', 9U << 8) + Data('b', max_value_tag) +
                    Data('b', 257) + Data('z', 7U << 8);
  std::string index;
  Entry(index, 'a', std::string("\0\x14", 2), 9U << 8);
  Entry(index, 'b', std::string("\x19\x14", 2), max_value_tag);
  Entry(index, 'b', std::string("\x32\x14", 2));
  Entry(index, 'z', std::string("\x4b\x14", 2), 7U << 8);
  for (unsigned offset : {0U, 14U, 28U, 42U}) Fixed(index, offset, 4);
  Fixed(index, 4, 4);
  const auto bytes = TableBytes(data, index);
  const auto path = Write("interior extrema.sst", bytes);
  const auto result = Run({"--verify", path});
  ASSERT_EQ(result.status, 0) << result.err;
  EXPECT_TRUE(result.err.empty());
  EXPECT_EQ(
      result.out,
      "format=LSMKVSST\nversion=1\nfile_bytes=229\ndata_blocks=4\n"
      "entries=4\nmin_sequence=1\nmax_sequence=72057594037927935\n"
      "smallest_user_key=0x61\nsmallest_sequence=9\nsmallest_type=deletion\n"
      "largest_user_key=0x7a\nlargest_sequence=7\nlargest_type=deletion\n");
}

TEST_F(SstDumpTest, BrokenOutputPipeFails) {
  const auto bytes = Minimum();
  const auto path = Write("table.sst", bytes);
  const auto before = Names();
  for (const auto& args :
       std::vector<std::vector<std::string>>{{"--help"}, {"--verify", path}}) {
    const auto result = Run(args, true);
    EXPECT_EQ(result.status, 1);
    EXPECT_NE(result.err.find("failed to write standard output"),
              std::string::npos);
  }
  EXPECT_EQ(Read(path), bytes);
  EXPECT_EQ(Names(), before);
}

}  // namespace
}  // namespace lsmkv
