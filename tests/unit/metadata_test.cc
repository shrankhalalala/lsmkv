#include <algorithm>
#include <array>
#include <filesystem>
#include <initializer_list>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "fuzz/temp_directory.h"
#include "gtest/gtest.h"
#include "metadata/publisher.h"

namespace lsmkv::metadata {
namespace {

constexpr char kDir[] = "/db";
constexpr char kManifest[] = "/db/MANIFEST-000002";
constexpr char kCurrent[] = "/db/CURRENT";
constexpr char kGuard[] = "/db/CURRENT.guard";
const Version kInitial{0, 1, 0, 0, 3, {}};
const Root kBootstrap{1, 2, 84, 1, 0, 0};

std::string Hex(const char* text) {
  std::istringstream stream(text);
  std::string bytes;
  unsigned next;
  while (stream >> std::hex >> next) bytes.push_back(static_cast<char>(next));
  return bytes;
}

void Fixed(std::string& bytes, std::uint64_t n, unsigned width = 8) {
  for (unsigned i = 0; i < width; ++i) {
    bytes.push_back(static_cast<char>(n & 255));
    n >>= 8;
  }
}

void Varint(std::string& bytes, std::size_t n) {
  while (n >= 128) {
    bytes.push_back(static_cast<char>((n & 127) | 128));
    n >>= 7;
  }
  bytes.push_back(static_cast<char>(n));
}

std::uint32_t Checksum(const std::string& bytes) {
  std::uint32_t crc = UINT32_MAX;
  for (const char byte : bytes) {
    crc ^= static_cast<unsigned char>(byte);
    for (int bit = 0; bit != 8; ++bit)
      crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78U : 0);
  }
  crc ^= UINT32_MAX;
  return ((crc >> 15) | (crc << 17)) + 0xa282ead8U;
}

std::string Envelope(const Root& r, bool guard = false, unsigned version = 1,
                     unsigned reserved = 0) {
  std::string bytes = guard ? "LSMKVGRD" : "LSMKVCUR";
  Fixed(bytes, version, 4);
  Fixed(bytes, reserved, 4);
  for (auto val :
       {r.publication, r.manifest, r.extent, r.active, r.durable, r.wal_end})
    Fixed(bytes, val);
  Fixed(bytes, Checksum(bytes), 4);
  return bytes;
}

std::string Fields(char tag, std::initializer_list<std::uint64_t> values) {
  std::string bytes(1, tag);
  for (const auto value : values) Fixed(bytes, value);
  return bytes;
}

std::string Snapshot(const Version& v, unsigned version = 1,
                     std::uint64_t count = UINT64_MAX) {
  std::string bytes("\1LSMKVMAN", 9);
  Fixed(bytes, version, 4);
  bytes += Fields(0, {v.flushed, v.active, v.sealed, v.through, v.next,
                      count == UINT64_MAX ? v.tables.size() : count})
               .substr(1);
  return bytes;
}

std::string Key(std::string user, SequenceNumber seq, unsigned type = 1) {
  Fixed(user, (seq << 8) | type);
  return user;
}

TableFile Descriptor(FileId id, const std::string& key, SequenceNumber seq,
                     SequenceNumber first = 1, SequenceNumber last = 2) {
  return {id, 98, first, last, 1, seq, seq, Key(key, seq), Key(key, seq)};
}

std::string DescriptorBytes(char tag, const TableFile& t) {
  auto bytes =
      Fields(tag, {t.file, t.size, t.first, t.last, t.entries, t.min, t.max});
  for (const auto* key : {&t.smallest, &t.largest}) {
    Varint(bytes, key->size());
    bytes += *key;
  }
  return bytes;
}

// Independent M1 physical framing of logical manifest records.
void Frame(std::string& output, const std::string& bytes) {
  constexpr std::size_t block = 32768;
  constexpr std::size_t header = 7;
  std::size_t done = 0;
  bool first = true;
  do {
    auto room = block - output.size() % block;
    if (room < header) {
      output.append(room, '\0');
      room = block;
    }
    const auto count = std::min(room - header, bytes.size() - done);
    const bool final = done + count == bytes.size();
    const auto type =
        static_cast<char>(first ? (final ? 1 : 2) : (final ? 4 : 3));
    const auto payload = bytes.substr(done, count);
    Fixed(output, Checksum(type + payload), 4);
    Fixed(output, count, 2);
    output.push_back(type);
    output += payload;
    done += count;
    first = false;
  } while (done < bytes.size());
}

std::string InitialManifest() {
  std::string bytes;
  Frame(bytes, Snapshot(kInitial));
  Frame(bytes, Fields(3, {0}));
  return bytes;
}

void Write(Env& env, const std::string& path, const std::string& bytes) {
  std::unique_ptr<WritableFile> file;
  ASSERT_TRUE(
      env.NewWritableFile(path, WriteMode::kCreateOrTruncate, file).ok());
  ASSERT_TRUE(file->Append(Slice(bytes)).ok());
  ASSERT_TRUE(file->Close().ok());
}

std::string Read(Env& env, const std::string& path) {
  std::unique_ptr<RandomAccessFile> file;
  if (!env.NewRandomAccessFile(path, file).ok()) return {};
  std::uint64_t size = 0;
  EXPECT_TRUE(file->Size(size).ok());
  std::string bytes(static_cast<std::size_t>(size), '\0');
  std::size_t actual = 0;
  EXPECT_TRUE(file->ReadAt(0, bytes.data(), bytes.size(), actual).ok());
  EXPECT_EQ(actual, bytes.size());
  EXPECT_TRUE(file->Close().ok());
  return bytes;
}

void Skeleton(Env& env) {
  ASSERT_TRUE(env.CreateDir(kDir).ok());
  Write(env, "/db/LOCK", {});
  Write(env, "/db/000001.log", {});
}

void RootPair(Env& env, const Root& root, const Root& guard) {
  Write(env, kCurrent, Envelope(root));
  Write(env, kGuard, Envelope(guard, true));
}

TEST(MetadataTest, TypedNamesAndOrphanReservations) {
  for (const auto& entry : std::array<NumberedFile, 5>{
           {{FileKind::kWal, 1},
            {FileKind::kTable, 999999},
            {FileKind::kTableTemp, 1000000},
            {FileKind::kManifest, 2},
            {FileKind::kManifestTemp, UINT64_MAX - 1}}}) {
    std::string name;
    ASSERT_TRUE(FileName(entry.kind, entry.id, name).ok());
    NumberedFile decoded{};
    ASSERT_TRUE(ParseName(name, decoded));
    EXPECT_EQ(decoded.kind, entry.kind);
    EXPECT_EQ(decoded.id, entry.id);
  }
  for (auto name :
       {"000000.sst", "1.log", "0000001.log", "+00001.log", " 00001.sst",
        "MANIFEST-18446744073709551615", "MANIFEST-18446744073709551616",
        "000005.log.tmp", "000001.sst.tmp.tmp", "MANIFEST-000004.sst"}) {
    NumberedFile ignored{};
    EXPECT_FALSE(ParseName(name, ignored)) << name;
  }
  FileNumbers numbers(3);
  numbers.Observe("000019.sst.tmp");
  numbers.Observe("MANIFEST-000008");
  numbers.Observe("99999999.log.tmp");
  EXPECT_EQ(numbers.floor(), 20U);
  FileId id = 0;
  ASSERT_TRUE(numbers.Reserve(id).ok());
  EXPECT_EQ(id, 20U);
  numbers.Observe("18446744073709551613.log");
  ASSERT_TRUE(numbers.Reserve(id).ok());
  EXPECT_EQ(id, UINT64_MAX - 1);
  EXPECT_TRUE(numbers.Reserve(id).IsResourceExhausted());
  EXPECT_EQ(id, UINT64_MAX - 1);
}

TEST(MetadataTest, RootGoldenBoundsAndEverySingleBit) {
  const auto current =
      Hex("4c 53 4d 4b 56 43 55 52 01 00 00 00 00 00 00 00 "
          "01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00 "
          "54 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 "
          "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 35 2d 76 b8");
  const auto guard =
      Hex("4c 53 4d 4b 56 47 52 44 01 00 00 00 00 00 00 00 "
          "01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00 "
          "54 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 "
          "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 91 c3 68 44");
  EXPECT_EQ(Envelope(kBootstrap), current);
  EXPECT_EQ(Envelope(kBootstrap, true), guard);
  for (auto kind : {RootKind::kCurrent, RootKind::kGuard}) {
    const bool is_guard = kind == RootKind::kGuard;
    const auto& golden = is_guard ? guard : current;
    std::string actual;
    ASSERT_TRUE(EncodeRoot(kind, kBootstrap, actual).ok());
    EXPECT_EQ(actual, golden);
    Root decoded;
    ASSERT_TRUE(DecodeRoot(kind, Slice(golden), decoded).ok());
    EXPECT_TRUE(decoded == kBootstrap);
    for (std::size_t bit = 0; bit < golden.size() * 8; ++bit) {
      auto changed = golden;
      changed[bit / 8] ^= static_cast<char>(1U << (bit % 8));
      EXPECT_TRUE(DecodeRoot(kind, Slice(changed), decoded).IsCorruption())
          << bit;
      EXPECT_TRUE(decoded == kBootstrap);
    }
    EXPECT_TRUE(
        DecodeRoot(kind, Slice(golden.data(), 67), decoded).IsCorruption());
    EXPECT_TRUE(DecodeRoot(kind, Slice(std::string_view(golden + 'x')), decoded)
                    .IsCorruption());
    EXPECT_TRUE(
        DecodeRoot(
            kind, Slice(std::string_view(Envelope(kBootstrap, is_guard, 1, 1))),
            decoded)
            .IsCorruption());
    EXPECT_TRUE(
        DecodeRoot(kind,
                   Slice(std::string_view(Envelope(kBootstrap, is_guard, 2))),
                   decoded)
            .IsNotSupported());
  }
  const Root max{UINT64_MAX,     UINT64_MAX - 1,     kMaxOffset,
                 UINT64_MAX - 2, kMaxSequenceNumber, kMaxOffset};
  std::string bytes;
  ASSERT_TRUE(EncodeRoot(RootKind::kCurrent, max, bytes).ok());
  EXPECT_EQ(bytes, Envelope(max));
  Root decoded;
  ASSERT_TRUE(DecodeRoot(RootKind::kCurrent,
                         Slice(std::string_view(Envelope(max))), decoded)
                  .ok());
  EXPECT_TRUE(max == decoded);
  auto previous = UINT64_MAX;
  EXPECT_TRUE(NextPublication(previous, previous).IsResourceExhausted());
  EXPECT_EQ(previous, UINT64_MAX);
  for (const auto& bad :
       {Root{0, 2, 84, 1, 0, 0}, Root{1, 2, 0, 1, 0, 0},
        Root{1, 2, 84, 2, 0, 0}, Root{1, UINT64_MAX, 84, 1, 0, 0},
        Root{1, 2, kMaxOffset + 1, 1, 0, 0},
        Root{1, 2, 84, 1, kMaxSequenceNumber + 1, 0},
        Root{1, 2, 84, 1, 0, 1}}) {
    EXPECT_TRUE(DecodeRoot(RootKind::kCurrent,
                           Slice(std::string_view(Envelope(bad))), decoded)
                    .IsCorruption());
    EXPECT_TRUE(EncodeRoot(RootKind::kCurrent, bad, bytes).IsInvalidArgument());
    EXPECT_EQ(bytes, Envelope(max));
  }
}

TEST(MetadataTest, AllSevenLogicalRecordsAgainstIndependentBytes) {
  const auto table =
      Descriptor(UINT64_MAX - 1, std::string("\0\xff", 2), kMaxSequenceNumber,
                 kMaxSequenceNumber, kMaxSequenceNumber);
  const std::array<std::pair<Record, std::string>, 7> fixtures{{
      {SnapshotBegin{0, 1, 0, 0, 3, 0}, Snapshot(kInitial)},
      {SnapshotTable{table}, DescriptorBytes(2, table)},
      {SnapshotEnd{1}, Fields(3, {1})},
      {Rotate{1, UINT64_MAX - 1, kMaxSequenceNumber, UINT64_MAX},
       Fields(4, {1, UINT64_MAX - 1, kMaxSequenceNumber, UINT64_MAX})},
      {FlushBegin{1, 3, 2, 6, 2}, Fields(5, {1, 3, 2, 6, 2})},
      {FlushTable{table}, DescriptorBytes(6, table)},
      {FlushCommit{1, 2, 2}, Fields(7, {1, 2, 2})},
  }};
  for (const auto& [record, expected] : fixtures) {
    std::string bytes;
    ASSERT_TRUE(EncodeRecord(record, bytes).ok());
    EXPECT_EQ(bytes, expected);
    Record decoded;
    ASSERT_TRUE(DecodeRecord(Slice(expected), decoded).ok());
    EXPECT_EQ(decoded.index(), record.index());
    ASSERT_TRUE(EncodeRecord(decoded, bytes).ok());
    EXPECT_EQ(bytes, expected);
    for (std::size_t cut = 0; cut < expected.size(); ++cut)
      EXPECT_TRUE(
          DecodeRecord(Slice(expected.data(), cut), decoded).IsCorruption());
    EXPECT_TRUE(DecodeRecord(Slice(std::string_view(expected + '\0')), decoded)
                    .IsCorruption());
  }
  Record ignored;
  EXPECT_TRUE(
      DecodeRecord(Slice(std::string_view(Snapshot(kInitial, 2))), ignored)
          .IsNotSupported());
  EXPECT_TRUE(DecodeRecord(Slice("\x08", 1), ignored).IsCorruption());
  auto overlong = DescriptorBytes(2, table);
  overlong[57] |= static_cast<char>(0x80);
  overlong.insert(58, 1, '\0');
  EXPECT_TRUE(DecodeRecord(Slice(overlong), ignored).IsCorruption());
}

TEST(MetadataTest, FramedSequenceAndCommittedExtent) {
  auto env = NewMemEnv();
  Skeleton(*env);
  const auto snapshot = InitialManifest();
  ASSERT_EQ(snapshot.size(), 84U);
  auto manifest = snapshot;
  Frame(manifest, Fields(4, {1, 3, 2, 4}));
  const auto rotate_end = manifest.size();
  Frame(manifest, Fields(5, {1, 3, 2, 6, 2}));
  Frame(manifest, DescriptorBytes(6, Descriptor(4, "a", 2)));
  Frame(manifest, DescriptorBytes(6, Descriptor(5, "a", 1)));
  Frame(manifest, Fields(7, {1, 2, 2}));
  const auto flush_end = manifest.size();
  Frame(manifest, Fields(4, {3, 6, 5, 7}));
  Write(*env, kManifest, manifest + "damaged unpublished suffix");
  Root flush{3, 2, flush_end, 3, 2, 0};
  RootPair(*env, flush, flush);
  Authority authority;
  ASSERT_TRUE(ReadAuthority(*env, kDir, authority).ok());
  ASSERT_EQ(authority.version->tables.size(), 2U);
  EXPECT_EQ(authority.version->tables[0].smallest, Key("a", 2));
  EXPECT_EQ(authority.version->tables[1].smallest, Key("a", 1));
  EXPECT_EQ(authority.version->flushed, 2U);
  EXPECT_EQ(authority.version->sealed, 0U);
  EXPECT_EQ(authority.version->next, 6U);
  auto preserved = authority.version;
  for (std::size_t cut = 0; cut != flush_end; ++cut) {
    Write(*env, kManifest, manifest.substr(0, cut));
    EXPECT_TRUE(ReadAuthority(*env, kDir, authority).IsCorruption()) << cut;
    EXPECT_EQ(authority.version, preserved);
  }
  Write(*env, kManifest, manifest);
  for (auto end = snapshot.size() + 1; end < flush_end; ++end) {
    if (end == rotate_end) continue;
    flush.extent = end;
    RootPair(*env, flush, flush);
    EXPECT_TRUE(ReadAuthority(*env, kDir, authority).IsCorruption()) << end;
  }
  RootPair(*env, kBootstrap, kBootstrap);
  ASSERT_TRUE(ReadAuthority(*env, kDir, authority).ok());
  EXPECT_TRUE(authority.version->tables.empty());
  EXPECT_EQ(authority.version->active, 1U);
}

TEST(MetadataTest, FragmentedKeysAndRoleCapBeforeAssembly) {
  auto env = NewMemEnv();
  auto version = kInitial;
  version.flushed = 1;
  version.next = 4;
  version.tables.push_back(
      Descriptor(3, std::string(kMaxUserKeySize, 'k'), 1, 1, 1));
  std::string manifest;
  Frame(manifest, Snapshot(version));
  Frame(manifest, DescriptorBytes(2, version.tables.front()));
  Frame(manifest, Fields(3, {1}));
  Write(*env, "/log", manifest);
  std::unique_ptr<RandomAccessFile> file;
  ASSERT_TRUE(env->NewRandomAccessFile("/log", file).ok());
  const Root root{1, 2, manifest.size(), 1, 1, 0};
  ReplayResult replay;
  ASSERT_TRUE(Replay(*file, root, nullptr, replay).ok());
  EXPECT_EQ(replay.version->tables, version.tables);
  for (const auto cut : {32768U, 32769U, 65535U, 65536U, 65537U}) {
    auto limited = root;
    limited.extent = cut;
    EXPECT_TRUE(Replay(*file, limited, nullptr, replay).IsCorruption()) << cut;
  }
  manifest.clear();
  Frame(manifest, std::string(kMaxManifestRecord + 1, 'x'));
  Write(*env, "/oversize", manifest);
  ASSERT_TRUE(env->NewRandomAccessFile("/oversize", file).ok());
  const Root oversize{1, 2, manifest.size(), 1, 0, 0};
  const auto failed = Replay(*file, oversize, nullptr, replay);
  EXPECT_TRUE(failed.IsCorruption());
  EXPECT_NE(failed.message().find("exceeds limit"), std::string_view::npos);
}

TEST(MetadataTest, SemanticsAndRejectedCandidatesPreservePins) {
  VersionPin initial;
  ASSERT_TRUE(PrepareSnapshot(2, kInitial, initial).ok());
  VersionPin pin = initial;
  for (auto bad :
       {Rotate{2, 3, 2, 4}, Rotate{1, 2, 2, 4}, Rotate{1, 3, 0, 4},
        Rotate{1, 3, kMaxSequenceNumber + 1, 4}, Rotate{1, 4, 2, 4}}) {
    EXPECT_TRUE(PrepareEdit(*initial, bad, pin).IsInvalidArgument());
    EXPECT_EQ(pin, initial);
  }
  ASSERT_TRUE(PrepareEdit(*initial, Rotate{1, 3, 2, 4}, pin).ok());
  const auto sealed = pin;
  const Flush good{1, 3, 2, 6, {Descriptor(4, "a", 2), Descriptor(5, "b", 1)}};
  for (unsigned mode = 0; mode != 9; ++mode) {
    auto bad = good;
    switch (mode) {
      case 0:
        bad.sealed = 2;
        break;
      case 1:
        bad.active = 2;
        break;
      case 2:
        bad.through = 3;
        break;
      case 3:
        bad.next = 4;
        break;
      case 4:
        bad.tables.pop_back();
        break;
      case 5:
        bad.tables.back().file = 4;
        break;
      case 6:
        bad.tables.back() = Descriptor(5, "a", 2);
        break;
      case 7:
        std::swap(bad.tables.front(), bad.tables.back());
        break;
      case 8:
        bad.tables.back().largest = Key("c", 3);
        break;
    }
    EXPECT_TRUE(PrepareEdit(*sealed, bad, pin).IsInvalidArgument()) << mode;
    EXPECT_EQ(pin, sealed);
  }
  ASSERT_TRUE(PrepareEdit(*sealed, good, pin).ok());
  EXPECT_EQ(pin->flushed, 2U);
  EXPECT_TRUE(sealed->tables.empty());
  EXPECT_EQ(sealed->sealed, 1U);
  auto bad_snapshot = *pin;
  bad_snapshot.tables.back().file = bad_snapshot.active;
  EXPECT_TRUE(PrepareSnapshot(2, bad_snapshot, pin).IsInvalidArgument());
  EXPECT_EQ(pin->tables, good.tables);
  auto env = NewMemEnv();
  auto manifest = InitialManifest();
  Frame(manifest, Fields(4, {1, 3, 2, 4}));
  Frame(manifest, Fields(5, {1, 3, 2, 6, 2}));
  Frame(manifest, DescriptorBytes(6, good.tables[0]));
  Frame(manifest, DescriptorBytes(6, good.tables[1]));
  Frame(manifest, Fields(7, {2, 2, 2}));  // CRC-valid, wrong sealed identifier.
  Write(*env, "/bad", manifest);
  std::unique_ptr<RandomAccessFile> file;
  ASSERT_TRUE(env->NewRandomAccessFile("/bad", file).ok());
  ReplayResult replay{pin, 0, 0, EditKind::kSnapshot};
  EXPECT_TRUE(
      Replay(*file, Root{3, 2, manifest.size(), 3, 2, 0}, nullptr, replay)
          .IsCorruption());
  EXPECT_EQ(replay.version, pin);
}

class RecordingEnv final : public Env {
 public:
  std::unique_ptr<Env> mem = NewMemEnv();
  std::vector<std::string> operations;
  std::size_t fail = 0;
  bool after = false;
  bool short_append = false;
  bool empty_append = false;
  bool throw_failure = false;
  bool throw_before_reads = false;
  unsigned handles = 0;
  const Publisher* observed_publisher = nullptr;
  Authority previous;

  void CheckBeforeInstallation() const {
    if (!observed_publisher) return;
    EXPECT_TRUE(observed_publisher->authority().root == previous.root);
    EXPECT_EQ(observed_publisher->authority().version, previous.version);
  }

  Status Fault() {
    if (throw_failure) {
      throw std::system_error(std::make_error_code(std::errc::io_error));
    }
    return Status::IOError("injected");
  }

  template <class Operation>
  Status Mutate(std::string event, Operation operation) {
    CheckBeforeInstallation();
    operations.push_back(std::move(event));
    const auto failing = fail == operations.size();
    if (failing && !after) return Fault();
    auto status = operation();
    CheckBeforeInstallation();
    return status.ok() && failing ? Fault() : status;
  }

  class Writer final : public WritableFile {
   public:
    Writer(RecordingEnv& env, std::string path,
           std::unique_ptr<WritableFile> file)
        : env_(env), path_(std::move(path)), file_(std::move(file)) {
      ++env_.handles;
    }
    ~Writer() override { --env_.handles; }
    Status Append(Slice bytes) override {
      return env_.Mutate("append " + path_, [&] {
        if (env_.empty_append) return Status::OK();
        if (env_.short_append)
          return file_->Append(Slice(bytes.data(), bytes.size() / 2));
        return file_->Append(bytes);
      });
    }
    Status ReadAt(std::uint64_t off, char* dst, std::size_t count,
                  std::size_t& read) const override {
      return file_->ReadAt(off, dst, count, read);
    }
    Status Size(std::uint64_t& size) const override {
      return file_->Size(size);
    }
    Status Sync() override {
      return env_.Mutate("sync " + path_, [&] { return file_->Sync(); });
    }
    Status Close() override {
      return env_.Mutate("close " + path_, [&] { return file_->Close(); });
    }
    Status Truncate(std::uint64_t) override {
      ADD_FAILURE();
      return Status::IOError();
    }

   private:
    RecordingEnv& env_;
    std::string path_;
    std::unique_ptr<WritableFile> file_;
  };

  Status NewWritableFile(const std::string& path, WriteMode mode,
                         std::unique_ptr<WritableFile>& out) override {
    std::unique_ptr<WritableFile> file;
    auto status = Mutate(
        (mode == WriteMode::kAppendExisting ? "open " : "create ") + path,
        [&] { return mem->NewWritableFile(path, mode, file); });
    if (status.ok())
      out = std::make_unique<Writer>(*this, path, std::move(file));
    return status;
  }
  Status NewRandomAccessFile(const std::string& path,
                             std::unique_ptr<RandomAccessFile>& out) override {
    return mem->NewRandomAccessFile(path, out);
  }
  Status CreateDir(const std::string& path) override {
    return mem->CreateDir(path);
  }
  Status SyncDir(const std::string& path) override {
    return Mutate("dir " + path, [&] { return mem->SyncDir(path); });
  }
  Status Rename(const std::string& from, const std::string& to) override {
    return Mutate("rename " + from, [&] { return mem->Rename(from, to); });
  }
  Status DeleteFile(const std::string& path) override {
    return Mutate("delete " + path, [&] { return mem->DeleteFile(path); });
  }
  Status GetChildren(const std::string& path,
                     std::vector<std::string>& out) override {
    if (throw_before_reads)
      throw std::system_error(std::make_error_code(std::errc::io_error));
    return mem->GetChildren(path, out);
  }
  Status LockFile(const std::string& path, std::unique_ptr<FileLock>& out,
                  bool* created) override {
    return mem->LockFile(path, out, created);
  }
};

const std::vector<std::string> kRootOperations{
    "create /db/CURRENT.tmp",       "append /db/CURRENT.tmp",
    "sync /db/CURRENT.tmp",         "close /db/CURRENT.tmp",
    "rename /db/CURRENT.tmp",       "dir /db",
    "create /db/CURRENT.guard.tmp", "append /db/CURRENT.guard.tmp",
    "sync /db/CURRENT.guard.tmp",   "close /db/CURRENT.guard.tmp",
    "rename /db/CURRENT.guard.tmp", "dir /db"};

void Bootstrap(RecordingEnv& env, std::unique_ptr<Publisher>& out) {
  Skeleton(*env.mem);
  ASSERT_TRUE(Publisher::Open(env, kDir, out).ok());
  ASSERT_TRUE(out->PublishSnapshot(2, kInitial, 0, 0).ok());
}

TEST(MetadataTest, PublicationOrderSuccessionAndReopen) {
  RecordingEnv env;
  std::unique_ptr<Publisher> pub;
  Bootstrap(env, pub);
  auto expected = std::vector<std::string>{"dir /db/..",
                                           "create /db/MANIFEST-000002.tmp",
                                           "append /db/MANIFEST-000002.tmp",
                                           "append /db/MANIFEST-000002.tmp",
                                           "append /db/MANIFEST-000002.tmp",
                                           "append /db/MANIFEST-000002.tmp",
                                           "sync /db/MANIFEST-000002.tmp",
                                           "close /db/MANIFEST-000002.tmp",
                                           "rename /db/MANIFEST-000002.tmp",
                                           "dir /db"};
  expected.insert(expected.end(), kRootOperations.begin(),
                  kRootOperations.end());
  EXPECT_EQ(env.operations, expected);
  EXPECT_EQ(Read(*env.mem, kManifest), InitialManifest());
  EXPECT_EQ(Read(*env.mem, kCurrent), Envelope(kBootstrap));
  EXPECT_EQ(Read(*env.mem, kGuard), Envelope(kBootstrap, true));
  ASSERT_EQ(env.handles, 0U);

  const auto original = pub->authority().version;
  env.operations.clear();
  EXPECT_TRUE(pub->PublishFence(0, 25).IsInvalidArgument());
  EXPECT_TRUE(env.operations.empty());
  ASSERT_TRUE(pub->PublishFence(1, 25).ok());
  EXPECT_EQ(env.operations, kRootOperations);
  EXPECT_EQ(pub->authority().version, original);

  env.operations.clear();
  ASSERT_TRUE(pub->PublishRotate({1, 3, 2, 4}).ok());
  expected = {"open /db/MANIFEST-000002", "append /db/MANIFEST-000002",
              "append /db/MANIFEST-000002", "sync /db/MANIFEST-000002",
              "close /db/MANIFEST-000002"};
  expected.insert(expected.end(), kRootOperations.begin(),
                  kRootOperations.end());
  EXPECT_EQ(env.operations, expected);
  const auto rotated = pub->authority();
  EXPECT_EQ(rotated.version->sealed, 1U);
  EXPECT_EQ(rotated.root.durable, 2U);
  EXPECT_EQ(rotated.root.wal_end, 0U);
  EXPECT_EQ(original->active, 1U);

  env.operations.clear();
  const Flush flush{1, 3, 2, 6, {Descriptor(4, "a", 2), Descriptor(5, "b", 1)}};
  ASSERT_TRUE(pub->PublishFlush(flush).ok());
  EXPECT_EQ(std::count(env.operations.begin(), env.operations.end(),
                       "sync /db/MANIFEST-000002"),
            1);
  EXPECT_EQ(std::count(env.operations.begin(), env.operations.end(), "dir /db"),
            2);
  auto bytes = InitialManifest();
  Frame(bytes, Fields(4, {1, 3, 2, 4}));
  Frame(bytes, Fields(5, {1, 3, 2, 6, 2}));
  Frame(bytes, DescriptorBytes(6, flush.tables[0]));
  Frame(bytes, DescriptorBytes(6, flush.tables[1]));
  Frame(bytes, Fields(7, {1, 2, 2}));
  EXPECT_EQ(Read(*env.mem, kManifest), bytes);
  ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
  EXPECT_EQ(pub->authority().version->tables, flush.tables);

  Write(*env.mem, "/db/000050.sst.tmp", "orphan");
  FileNumbers observed(pub->authority().version->next);
  ASSERT_TRUE(pub->ObserveFileNumbers(observed).ok());
  FileId id = 0;
  ASSERT_TRUE(observed.Reserve(id).ok());
  EXPECT_EQ(id, 51U);
  auto snapshot = *pub->authority().version;
  snapshot.next = observed.floor();
  env.operations.clear();
  EXPECT_TRUE(pub->PublishSnapshot(6, snapshot, 2, 0).IsInvalidArgument());
  EXPECT_TRUE(env.operations.empty());
  ASSERT_TRUE(pub->PublishSnapshot(id, snapshot, 3, 30).ok());
  expected = {"create /db/MANIFEST-000051.tmp"};
  expected.insert(expected.end(), 8, "append /db/MANIFEST-000051.tmp");
  expected.insert(
      expected.end(),
      {"sync /db/MANIFEST-000051.tmp", "close /db/MANIFEST-000051.tmp",
       "rename /db/MANIFEST-000051.tmp", "dir /db"});
  expected.insert(expected.end(), kRootOperations.begin(),
                  kRootOperations.end());
  EXPECT_EQ(env.operations, expected);
  EXPECT_EQ(Read(*env.mem, kManifest), bytes);
  EXPECT_EQ(Read(*env.mem, "/db/000050.sst.tmp"), "orphan");
  EXPECT_EQ(pub->authority().root.manifest, 51U);
  EXPECT_EQ(pub->authority().version->next, 52U);
}

TEST(MetadataTest, RootFreshnessAndPendingSuccessors) {
  RecordingEnv env;
  std::unique_ptr<Publisher> pub;
  Bootstrap(env, pub);
  ASSERT_TRUE(pub->PublishFence(1, 24).ok());
  const auto settled = pub->authority().root;
  Authority view = pub->authority();
  for (const auto& pair : std::array<std::pair<Root, Root>, 6>{
           {{kBootstrap, settled},
            {settled, kBootstrap},
            {Root{2, 2, 84, 1, 2, 24}, settled},
            {Root{4, 2, 84, 1, 2, 30}, settled},
            {Root{3, 2, 84, 1, 2, 24}, settled},
            {Root{3, 2, 84, 1, 0, 0}, settled}}}) {
    RootPair(*env.mem, pair.first, pair.second);
    auto status = ReadAuthority(env, kDir, view);
    if (pair.first == settled && pair.second == kBootstrap) {
      ASSERT_TRUE(status.ok());
      EXPECT_EQ(view.state, RootState::kPending);
    } else {
      EXPECT_TRUE(status.IsCorruption()) << status.ToString();
    }
    EXPECT_TRUE(view.root == settled);
  }
  RootPair(*env.mem, settled, settled);
  ASSERT_TRUE(pub->PublishRotate({1, 3, 2, 4}).ok());
  const auto rotated = pub->authority().root;
  RootPair(*env.mem, rotated, settled);
  ASSERT_TRUE(ReadAuthority(env, kDir, view).ok());
  EXPECT_EQ(view.state, RootState::kPending);
  const Flush flush{1, 3, 2, 6, {Descriptor(4, "a", 2), Descriptor(5, "b", 1)}};
  ASSERT_TRUE(pub->PublishFlush(flush).ok());
  const auto flushed = pub->authority().root;
  RootPair(*env.mem, flushed, rotated);
  ASSERT_TRUE(ReadAuthority(env, kDir, view).ok());
  EXPECT_EQ(view.state, RootState::kPending);
  auto forged_guard = settled;
  forged_guard.publication = flushed.publication - 1;
  RootPair(*env.mem, flushed, forged_guard);
  EXPECT_TRUE(
      ReadAuthority(env, kDir, view).IsCorruption());  // Two edits after E.
  auto interior_guard = rotated;
  --interior_guard.extent;
  RootPair(*env.mem, flushed, interior_guard);
  EXPECT_TRUE(ReadAuthority(env, kDir, view).IsCorruption());
  RootPair(*env.mem, flushed, flushed);
  ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
  EXPECT_TRUE(pub->PublishFence(3, 27).IsInvalidArgument());
  auto refreshed = *pub->authority().version;
  refreshed.next = 7;
  ASSERT_TRUE(pub->PublishSnapshot(6, refreshed, 2, 0).ok());
  RootPair(*env.mem, pub->authority().root, flushed);
  ASSERT_TRUE(ReadAuthority(env, kDir, view).ok());
  EXPECT_EQ(view.state, RootState::kPending);
  ASSERT_TRUE(env.mem->DeleteFile(kCurrent).ok());
  EXPECT_TRUE(ReadAuthority(env, kDir, view).IsCorruption());
  ASSERT_TRUE(env.mem->DeleteFile(kGuard).ok());
  Write(*env.mem, "/db/CURRENT.guard.tmp", "surviving stage");
  EXPECT_TRUE(ReadAuthority(env, kDir, view).IsCorruption());
  Write(*env.mem, kGuard, Envelope(kBootstrap, true, 2));
  EXPECT_TRUE(ReadAuthority(env, kDir, view).IsCorruption());
  const Root false_initial{1, 2, 85, 1, 0, 0};
  RootPair(*env.mem, false_initial, false_initial);
  EXPECT_TRUE(ReadAuthority(env, kDir, view).IsCorruption());
}

TEST(MetadataTest, FailedRootOperationsPreservePreviousVersionAndCanReopen) {
  // Fault before and after each of 12 mutating root operations.
  for (std::size_t step = 1; step <= kRootOperations.size(); ++step) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message() << step << "/" << after);
      RecordingEnv env;
      std::unique_ptr<Publisher> pub;
      Bootstrap(env, pub);
      const auto previous = pub->authority().version;
      env.operations.clear();
      env.fail = step;
      env.after = after;
      EXPECT_TRUE(pub->PublishFence(2, 30).IsIOError());
      EXPECT_TRUE(pub->terminal().IsIOError());
      EXPECT_TRUE(pub->authority().root == kBootstrap);
      EXPECT_EQ(pub->authority().version, previous);
      EXPECT_EQ(env.handles, 0U);
      ASSERT_EQ(env.operations.size(), step);
      EXPECT_TRUE(std::equal(env.operations.begin(), env.operations.end(),
                             kRootOperations.begin()));
      EXPECT_TRUE(pub->PublishFence(2, 30).IsIOError());
      EXPECT_TRUE(pub->ClearRootStaging().IsIOError());
      EXPECT_EQ(env.operations.size(), step);
      EXPECT_EQ(Read(*env.mem, kManifest), InitialManifest());

      Authority recovered;
      ASSERT_TRUE(ReadAuthority(env, kDir, recovered).ok());
      const bool new_current = step > 5 || (step == 5 && after);
      const bool new_guard = step > 11 || (step == 11 && after);
      EXPECT_EQ(recovered.root.publication, new_current ? 2U : 1U);
      EXPECT_EQ(recovered.state, new_current && !new_guard
                                     ? RootState::kPending
                                     : RootState::kSettled);
      if (recovered.state == RootState::kPending) {
        env.fail = 0;
        env.operations.clear();
        ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
        ASSERT_TRUE(pub->SettlePending().ok());
        ASSERT_GE(env.operations.size(), 8U);
        EXPECT_EQ(env.operations[0], "dir /db");
        EXPECT_EQ(env.operations[1], "dir /db/..");
        EXPECT_EQ(env.operations.back(), "dir /db");
        ASSERT_TRUE(ReadAuthority(env, kDir, recovered).ok());
        EXPECT_EQ(recovered.state, RootState::kSettled);
      }
      if (step == 6) {
        // Model the alternate namespace after power loss at CURRENT SyncDir.
        RootPair(*env.mem, kBootstrap, kBootstrap);
        ASSERT_TRUE(ReadAuthority(env, kDir, recovered).ok());
        EXPECT_EQ(recovered.state, RootState::kSettled);
        EXPECT_TRUE(recovered.root == kBootstrap);
      }
      if (step == 12) {
        // The last guard rename may disappear despite visible success in RAM.
        const Root next{2, 2, 84, 1, 2, 30};
        RootPair(*env.mem, next, kBootstrap);
        ASSERT_TRUE(ReadAuthority(env, kDir, recovered).ok());
        EXPECT_EQ(recovered.state, RootState::kPending);
        EXPECT_TRUE(recovered.root == next);
      }
    }
  }
}

TEST(MetadataTest, ManifestFaultsNeverPublishUncommittedBytes) {
  for (std::size_t step = 1; step <= 5; ++step) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message() << step << "/" << after);
      RecordingEnv env;
      std::unique_ptr<Publisher> pub;
      Bootstrap(env, pub);
      env.operations.clear();
      env.fail = step;
      env.after = after;
      EXPECT_TRUE(pub->PublishRotate({1, 3, 2, 4}).IsIOError());
      ASSERT_EQ(env.operations.size(), step);
      EXPECT_EQ(env.handles, 0U);
      EXPECT_EQ(Read(*env.mem, kCurrent), Envelope(kBootstrap));
      Authority recovered;
      ASSERT_TRUE(ReadAuthority(env, kDir, recovered).ok());
      EXPECT_EQ(recovered.version->sealed, 0U);
      EXPECT_EQ(Read(*env.mem, kManifest).substr(0, 84), InitialManifest());
    }
  }
  for (bool short_write : {false, true}) {
    RecordingEnv env;
    std::unique_ptr<Publisher> pub;
    Bootstrap(env, pub);
    env.empty_append = !short_write;
    env.short_append = short_write;
    env.operations.clear();
    EXPECT_TRUE(pub->PublishFence(1, 24).IsIOError());
    EXPECT_EQ(env.operations.size(), 2U);
    EXPECT_EQ(Read(*env.mem, kCurrent), Envelope(kBootstrap));
  }
  RecordingEnv env;
  std::unique_ptr<Publisher> pub;
  Bootstrap(env, pub);
  auto manifest = InitialManifest();
  Frame(manifest, Fields(4, {1, 3, 2, 4}));
  Write(*env.mem, kManifest, manifest);
  env.operations.clear();
  EXPECT_TRUE(pub->PublishRotate({1, 3, 2, 4}).IsIOError());
  EXPECT_EQ(env.operations,
            (std::vector<std::string>{"open /db/MANIFEST-000002"}));
  EXPECT_EQ(Read(*env.mem, kManifest), manifest);
}

TEST(MetadataTest, BootstrapFaultsAndExactReuse) {
  // Failure in each numbered snapshot or initial namespace operation, before
  // CURRENT.
  for (std::size_t step = 1; step <= 10; ++step) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message() << step << "/" << after);
      RecordingEnv env;
      Skeleton(*env.mem);
      std::unique_ptr<Publisher> pub;
      ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
      env.fail = step;
      env.after = after;
      EXPECT_TRUE(pub->PublishSnapshot(2, kInitial, 0, 0).IsIOError());
      EXPECT_EQ(env.handles, 0U);
      EXPECT_EQ(env.operations.size(), step);
      EXPECT_TRUE(Read(*env.mem, kCurrent).empty());
      Authority recovered;
      ASSERT_TRUE(ReadAuthority(env, kDir, recovered).ok());
      EXPECT_EQ(recovered.state, RootState::kAbsent);
      env.fail = 0;
      ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
      ASSERT_TRUE(pub->ClearRootStaging().ok());
      ASSERT_TRUE(pub->PublishSnapshot(2, kInitial, 0, 0).ok());
      EXPECT_EQ(Read(*env.mem, kManifest), InitialManifest());
    }
  }
  RecordingEnv env;
  Skeleton(*env.mem);
  Write(*env.mem, kManifest, InitialManifest() + "unpublished");
  std::unique_ptr<Publisher> pub;
  ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
  EXPECT_TRUE(pub->PublishSnapshot(2, kInitial, 0, 0).IsCorruption());
  EXPECT_TRUE(env.operations.empty());
  Write(*env.mem, kManifest, InitialManifest());
  Write(*env.mem, kCurrent, Envelope(kBootstrap));
  Write(*env.mem, "/db/CURRENT.guard.tmp", "abandoned");
  ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
  EXPECT_EQ(pub->authority().state, RootState::kBootstrapPending);
  ASSERT_TRUE(pub->SettlePending().ok());
  EXPECT_EQ(Read(*env.mem, kGuard), Envelope(kBootstrap, true));
}

TEST(MetadataTest, PublicationAndObservedNumberExhaustionDoNotMutate) {
  RecordingEnv env;
  std::unique_ptr<Publisher> pub;
  Bootstrap(env, pub);
  auto max = kBootstrap;
  max.publication = UINT64_MAX;
  RootPair(*env.mem, max, max);
  ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
  env.operations.clear();
  EXPECT_TRUE(pub->PublishFence(1, 24).IsResourceExhausted());
  EXPECT_TRUE(pub->PublishRotate({1, 3, 2, 4}).IsResourceExhausted());
  Write(*env.mem, "/db/CURRENT.tmp", "unsettled staging evidence");
  EXPECT_TRUE(pub->ClearRootStaging().IsResourceExhausted());
  EXPECT_EQ(Read(*env.mem, "/db/CURRENT.tmp"), "unsettled staging evidence");
  EXPECT_TRUE(env.operations.empty());
  RootPair(*env.mem, kBootstrap, kBootstrap);
  ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
  Write(*env.mem, "/db/18446744073709551614.sst.tmp", "orphan");
  auto snapshot = kInitial;
  snapshot.next = 4;
  EXPECT_TRUE(pub->PublishSnapshot(3, snapshot, 0, 0).IsResourceExhausted());
  EXPECT_TRUE(pub->ClearRootStaging().IsResourceExhausted());
  EXPECT_EQ(Read(*env.mem, "/db/CURRENT.tmp"), "unsettled staging evidence");
  EXPECT_TRUE(env.operations.empty());
}

TEST(MetadataTest, EnvExceptionsLatchOnlyAfterPersistenceBegins) {
  RecordingEnv env;
  std::unique_ptr<Publisher> pub;
  Bootstrap(env, pub);
  ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
  env.operations.clear();
  env.throw_before_reads = true;
  EXPECT_TRUE(pub->ClearRootStaging().IsIOError());
  EXPECT_TRUE(pub->terminal().ok());
  EXPECT_TRUE(env.operations.empty());
  env.throw_before_reads = false;
  auto snapshot = *pub->authority().version;
  snapshot.next = 4;
  ASSERT_TRUE(pub->PublishSnapshot(3, snapshot, 0, 0).ok());
  const auto old = pub->authority();
  env.operations.clear();
  env.fail = 5;
  env.after = true;
  env.throw_failure = true;
  EXPECT_TRUE(pub->PublishFence(1, 24).IsIOError());
  EXPECT_TRUE(pub->terminal().IsIOError());
  EXPECT_EQ(pub->terminal().message(),
            std::make_error_code(std::errc::io_error).message());
  EXPECT_TRUE(pub->authority().root == old.root);
  EXPECT_EQ(pub->authority().version, old.version);
  EXPECT_EQ(env.handles, 0U);
  EXPECT_TRUE(pub->PublishFence(2, 48).IsIOError());
  EXPECT_TRUE(pub->ClearRootStaging().IsIOError());
  EXPECT_EQ(env.operations.size(), 5U);
  Authority recovered;
  ASSERT_TRUE(ReadAuthority(env, kDir, recovered).ok());
  EXPECT_EQ(recovered.state, RootState::kPending);
  EXPECT_EQ(recovered.root.publication, old.root.publication + 1);
}

TEST(MetadataTest, FlushFaultsPreserveStagesAndAtomicAuthority) {
  constexpr std::size_t manifest_operations = 11;
  const Flush flush{1, 3, 2, 6, {Descriptor(4, "a", 2), Descriptor(5, "b", 1)}};
  std::vector<std::string> trace{"open /db/MANIFEST-000002"};
  trace.insert(trace.end(), 8, "append /db/MANIFEST-000002");
  trace.insert(trace.end(),
               {"sync /db/MANIFEST-000002", "close /db/MANIFEST-000002"});
  trace.insert(trace.end(), kRootOperations.begin(), kRootOperations.end());
  for (std::size_t step = 0; step <= trace.size(); ++step) {
    for (bool after : {false, true}) {
      if (step == 0 && after) continue;
      SCOPED_TRACE(::testing::Message() << step << "/" << after);
      RecordingEnv env;
      std::unique_ptr<Publisher> pub;
      Bootstrap(env, pub);
      Write(*env.mem, "/db/000003.log", "active dependency");
      Write(*env.mem, "/db/000004.sst", "first output");
      Write(*env.mem, "/db/000005.sst", "second output");
      ASSERT_TRUE(pub->PublishRotate({1, 3, 2, 4}).ok());
      const auto old = pub->authority();
      const auto old_bytes = Read(*env.mem, kManifest);
      env.operations.clear();
      env.observed_publisher = pub.get();
      env.previous = old;
      env.fail = step;
      env.after = after;
      const auto status = pub->PublishFlush(flush);
      env.observed_publisher = nullptr;
      ASSERT_EQ(env.handles, 0U);
      if (step == 0) {
        ASSERT_TRUE(status.ok());
        EXPECT_EQ(env.operations, trace);
        EXPECT_EQ(pub->authority().version->tables, flush.tables);
      } else {
        ASSERT_TRUE(status.IsIOError());
        EXPECT_EQ(pub->terminal().message(), "injected");
        EXPECT_TRUE(pub->authority().root == old.root);
        EXPECT_EQ(pub->authority().version, old.version);
        ASSERT_EQ(env.operations.size(), step);
        EXPECT_TRUE(std::equal(env.operations.begin(), env.operations.end(),
                               trace.begin()));
        EXPECT_TRUE(pub->PublishFlush(flush).IsIOError());
        EXPECT_TRUE(pub->ClearRootStaging().IsIOError());
        EXPECT_EQ(env.operations.size(), step);
      }
      EXPECT_EQ(old.version->sealed, 1U);
      EXPECT_TRUE(old.version->tables.empty());
      EXPECT_EQ(Read(*env.mem, kManifest).substr(0, old_bytes.size()),
                old_bytes);
      EXPECT_EQ(Read(*env.mem, "/db/000003.log"), "active dependency");
      EXPECT_EQ(Read(*env.mem, "/db/000004.sst"), "first output");
      EXPECT_EQ(Read(*env.mem, "/db/000005.sst"), "second output");
      std::vector<std::string> names;
      ASSERT_TRUE(env.mem->GetChildren(kDir, names).ok());
      const auto effected = step == 0 ? trace.size() : step - (after ? 0 : 1);
      const auto replaced_current = effected >= manifest_operations + 5;
      const auto replaced_guard = effected >= manifest_operations + 11;
      EXPECT_EQ(
          std::find(names.begin(), names.end(), "CURRENT.tmp") != names.end(),
          effected >= manifest_operations + 1 && !replaced_current);
      EXPECT_EQ(std::find(names.begin(), names.end(), "CURRENT.guard.tmp") !=
                    names.end(),
                effected >= manifest_operations + 7 && !replaced_guard);
      Authority reopened;
      ASSERT_TRUE(ReadAuthority(env, kDir, reopened).ok());
      EXPECT_EQ(reopened.root.publication, replaced_current ? 3U : 2U);
      EXPECT_EQ(reopened.state, replaced_current && !replaced_guard
                                    ? RootState::kPending
                                    : RootState::kSettled);
      EXPECT_EQ(reopened.version->tables,
                replaced_current ? flush.tables : old.version->tables);
      EXPECT_EQ(reopened.version->sealed, replaced_current ? 0U : 1U);
    }
  }
}

TEST(MetadataTest, SnapshotVersionIsOnlyRecognizedAtManifestStart) {
  auto env = NewMemEnv();
  std::unique_ptr<RandomAccessFile> file;
  std::string bytes;
  Frame(bytes, Snapshot(kInitial, 2));
  Write(*env, "/future", bytes);
  ASSERT_TRUE(env->NewRandomAccessFile("/future", file).ok());
  ReplayResult replay;
  EXPECT_TRUE(Replay(*file, Root{2, 2, bytes.size(), 1, 0, 0}, nullptr, replay)
                  .IsNotSupported());
  bytes = InitialManifest() + bytes;
  Write(*env, "/interleaved", bytes);
  ASSERT_TRUE(env->NewRandomAccessFile("/interleaved", file).ok());
  EXPECT_TRUE(Replay(*file, Root{2, 2, bytes.size(), 1, 0, 0}, nullptr, replay)
                  .IsCorruption());
}

TEST(MetadataTest, PosixNonregularCurrentDoesNotFollowLink) {
  test::TempDirectory directory;
  auto& env = *Env::Default();
  const auto prefix = directory.path() + "/";
  Write(env, prefix + "candidate", Envelope(kBootstrap));
  std::filesystem::create_symlink(prefix + "candidate", prefix + "CURRENT");
  Authority view;
  EXPECT_TRUE(ReadAuthority(env, directory.path(), view).IsCorruption());
  EXPECT_EQ(Read(env, prefix + "candidate"), Envelope(kBootstrap));
}

TEST(MetadataTest, FailedGuardSettlementCanBeReopenedAgain) {
  std::vector<std::string> trace{"dir /db", "dir /db/..",
                                 "delete /db/CURRENT.guard.tmp"};
  trace.insert(trace.end(), kRootOperations.begin() + 6, kRootOperations.end());
  for (std::size_t step = 1; step <= 9; ++step) {
    for (bool after : {false, true}) {
      SCOPED_TRACE(::testing::Message() << step << "/" << after);
      RecordingEnv env;
      Skeleton(*env.mem);
      Write(*env.mem, kManifest, InitialManifest());
      const Root next{2, 2, 84, 1, 1, 24};
      RootPair(*env.mem, next, kBootstrap);
      Write(*env.mem, "/db/CURRENT.guard.tmp", "stale stage");
      std::unique_ptr<Publisher> pub;
      ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
      env.fail = step;
      env.after = after;
      EXPECT_TRUE(pub->SettlePending().IsIOError());
      EXPECT_TRUE(pub->terminal().IsIOError());
      ASSERT_EQ(env.operations.size(), step);
      EXPECT_TRUE(std::equal(env.operations.begin(), env.operations.end(),
                             trace.begin()));
      EXPECT_EQ(env.handles, 0U);
      EXPECT_EQ(Read(*env.mem, kCurrent), Envelope(next));
      env.fail = 0;
      ASSERT_TRUE(Publisher::Open(env, kDir, pub).ok());
      if (pub->authority().state == RootState::kPending) {
        ASSERT_TRUE(pub->SettlePending().ok());
      }
      ASSERT_EQ(pub->authority().state, RootState::kSettled);
      EXPECT_TRUE(pub->PublishFence(2, 50).IsInvalidArgument());
      auto refresh = *pub->authority().version;
      refresh.next = 4;
      ASSERT_TRUE(pub->PublishSnapshot(3, refresh, 1, 24).ok());
      EXPECT_EQ(pub->authority().root.publication, 3U);
    }
  }
}

TEST(MetadataTest, ReplayNeverReadsAnUnpublishedSuffix) {
  class PrefixFile final : public RandomAccessFile {
   public:
    Status ReadAt(std::uint64_t offset, char* dst, std::size_t count,
                  std::size_t& read) const override {
      if (offset != 0 || count != prefix.size()) {
        ADD_FAILURE() << "Read crossed committed extent";
        return Status::IOError();
      }
      ++reads;
      if (fail) return Status::IOError("read failed");
      read = count - (short_read ? 1 : 0);
      prefix.copy(dst, read);
      return Status::OK();
    }
    Status Size(std::uint64_t& size) const override {
      size = kMaxOffset;
      return Status::OK();
    }
    Status Close() override { return Status::OK(); }
    std::string prefix = InitialManifest();
    mutable int reads = 0;
    bool fail = false;
    bool short_read = false;
  } file;
  ReplayResult replay;
  ASSERT_TRUE(Replay(file, kBootstrap, nullptr, replay).ok());
  EXPECT_EQ(file.reads, 1);
  const auto prior = replay.version;
  file.fail = true;
  EXPECT_TRUE(Replay(file, kBootstrap, nullptr, replay).IsIOError());
  file.fail = false;
  file.short_read = true;
  EXPECT_TRUE(Replay(file, kBootstrap, nullptr, replay).IsIOError());
  file.short_read = false;
  file.prefix[3] ^= 1;
  EXPECT_TRUE(Replay(file, kBootstrap, nullptr, replay).IsCorruption());
  EXPECT_EQ(replay.version, prior);
}

TEST(MetadataTest, PosixBootstrapAndRefreshWithRealBarriers) {
  test::TempDirectory directory;
  auto& env = *Env::Default();
  const auto dir = directory.path();
  std::unique_ptr<FileLock> lock;
  ASSERT_TRUE(env.LockFile(dir + "/LOCK", lock).ok());
  std::unique_ptr<WritableFile> wal;
  ASSERT_TRUE(
      env.NewWritableFile(dir + "/000001.log", WriteMode::kCreateExclusive, wal)
          .ok());
  ASSERT_TRUE(wal->Sync().ok());
  ASSERT_TRUE(wal->Close().ok());
  ASSERT_TRUE(env.SyncDir(dir).ok());
  std::unique_ptr<Publisher> pub;
  ASSERT_TRUE(Publisher::Open(env, dir, pub).ok());
  const auto created = pub->PublishSnapshot(2, kInitial, 0, 0);
  ASSERT_TRUE(created.ok()) << created.ToString();
  ASSERT_TRUE(Publisher::Open(env, dir, pub).ok());
  auto fresh = *pub->authority().version;
  fresh.next = 4;
  const auto refreshed = pub->PublishSnapshot(3, fresh, 0, 0);
  ASSERT_TRUE(refreshed.ok()) << refreshed.ToString();
  EXPECT_EQ(Read(env, dir + "/MANIFEST-000002"), InitialManifest());
  Authority reopened;
  ASSERT_TRUE(ReadAuthority(env, dir, reopened).ok());
  EXPECT_EQ(reopened.root.publication, 2U);
  EXPECT_EQ(reopened.root.manifest, 3U);
}

}  // namespace
}  // namespace lsmkv::metadata
