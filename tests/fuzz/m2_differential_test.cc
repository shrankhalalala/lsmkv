#include <sys/resource.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#include "db/db_impl.h"
#include "db/m2_db.h"
#include "reference_model.h"
#include "table/table.h"
#include "temp_directory.h"
#include "workload_stream.h"

namespace lsmkv::test {
namespace {

using Clock = std::chrono::steady_clock;
using Count = std::uint64_t;
using Stage = m2::LifecycleHooks::Stage;

double Milliseconds(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start)
      .count();
}

Count Number(std::string_view text) {
  Count result = 0;
  const auto parsed =
      std::from_chars(text.data(), text.data() + text.size(), result);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
    throw std::invalid_argument("expected an unsigned decimal integer");
  return result;
}

struct StoreEvents {
  std::atomic<Count> rotations{0}, flushes{0}, stalls{0};
  std::atomic<Count> active_hits{0}, sealed_hits{0}, table_hits{0};
  // The only writer of these fields is the joined flush worker.
  Clock::time_point flush_start;
  double flush_ms = 0;

  static void Observe(void* context, Stage stage, std::size_t) noexcept {
    auto& events = *static_cast<StoreEvents*>(context);
    switch (stage) {
      case Stage::kRotated:
        ++events.rotations;
        break;
      case Stage::kBeforeBuild:
        events.flush_start = Clock::now();
        break;
      case Stage::kInstalled:
        events.flush_ms += Milliseconds(events.flush_start);
        ++events.flushes;
        break;
      case Stage::kWaiting:
        ++events.stalls;
        break;
      case Stage::kReadActive:
        ++events.active_hits;
        break;
      case Stage::kReadSealed:
        ++events.sealed_hits;
        break;
      case Stage::kReadTable:
        ++events.table_hits;
        break;
      default:
        break;
    }
  }
};

template <bool kPublic>
class Differential {
 public:
  Differential(Count seed, Count operations, const std::string& directory)
      : seed_(seed), operations_(operations), directory_(directory) {
    options_.write_buffer_size = operations <= 10000 ? 96U << 10 : 8U << 20;
  }

  void Run() {
    const auto started = Clock::now();
    Open();
    WorkloadStream stream(seed_, operations_);
    GeneratedOperation op;
    const auto interval = operations_ / 5;
    while (stream.Next(op)) {
      ++index_;
      kind_ = OperationName(op.kind);
      if (op.kind == OperationKind::kGet) {
        model_.Remember(op.key);
        Check(op.key);
      } else {
        const WriteOptions options{!op.mutations.empty() &&
                                   nonempty_writes_++ % 8191 == 0};
        const auto before = Clock::now();
        const auto actual = Write(op, options);
        const auto elapsed = Milliseconds(before);
        Require(actual, "write");
        if (options.sync) {
          ++sync_writes_;
          sync_ms_ += elapsed;
        } else {
          ++async_writes_;
          async_ms_ += elapsed;
        }
        model_.Apply(op.mutations);
        for (const auto& mutation : op.mutations) Check(mutation.key);
      }
      if (Live().committed() != model_.Sequence()) Fail("sequence");
      if (index_ % interval == 0 && index_ != operations_) Reopen();
    }
    Reopen();
    const auto authority = Live().authority();
    const auto& tables = authority.version->tables;
    Count flushes = 0;
    Count rotations = 0;
    if constexpr (kPublic) {
      SequenceNumber previous = 0;
      for (const auto& table : tables) {
        if (table.first != previous) ++flushes;
        previous = table.first;
      }
      rotations = flushes + (authority.version->sealed != 0 ? 1 : 0);
    } else {
      rotations = events_.rotations;
      flushes = events_.flushes;
      if (!events_.active_hits || !events_.table_hits)
        Fail("required private read-source coverage");
    }
    if (rotations < 2 || flushes < 2 || tables.empty() || !sync_writes_ ||
        !async_writes_)
      Fail("required lifecycle and read-source coverage");
    Count table_bytes = 0;
    for (const auto& descriptor : tables) {
      std::string name;
      Require(FileName(metadata::FileKind::kTable, descriptor.file, name),
              "SST name");
      std::shared_ptr<const table::Table> table;
      Require(table::Table::Open(*options_.env, directory_ + "/" + name, table),
              "table open");
      table::TableProperties inspected;
      Require(table->Verify(inspected), "table verify");
      if (inspected.file_size != descriptor.size ||
          inspected.entries != descriptor.entries ||
          inspected.min_sequence != descriptor.min ||
          inspected.max_sequence != descriptor.max ||
          inspected.smallest != descriptor.smallest ||
          inspected.largest != descriptor.largest)
        Fail("SST descriptor mismatch");
      table_bytes += inspected.file_size;
    }
    Count wal_bytes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
      metadata::NumberedFile name;
      if (metadata::ParseName(entry.path().filename().string(), name) &&
          name.kind == metadata::FileKind::kWal)
        wal_bytes += entry.file_size();
    }
    Close();
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) Fail("getrusage");
    auto peak_rss = static_cast<Count>(usage.ru_maxrss);
#if !defined(__APPLE__)
    peak_rss *= 1024;
#endif
    if (peak_rss > 1500ULL * 1024 * 1024) Fail("RSS budget exceeded");
    std::cout << (kPublic ? "public_m2" : "private_m2") << " seed=" << seed_
              << " calls=" << index_ << " mutations=" << model_.Sequence()
              << " reopens=" << reopens_ << " rotations=" << rotations
              << " flushes=" << flushes << " tables=" << tables.size()
              << " table_bytes=" << table_bytes << " wal_bytes=" << wal_bytes
              << " peak_rss_bytes=" << peak_rss << " reads=" << reads_
              << " sync_writes=" << sync_writes_
              << " async_writes=" << async_writes_ << " read_ms=" << read_ms_
              << " sync_write_ms=" << sync_ms_
              << " async_write_ms=" << async_ms_ << " open_ms=" << open_ms_
              << " elapsed_ms=" << Milliseconds(started);
    if constexpr (!kPublic) {
      std::cout << " waits=" << events_.stalls
                << " active_hits=" << events_.active_hits
                << " sealed_hits=" << events_.sealed_hits
                << " table_hits=" << events_.table_hits
                << " flush_ms=" << events_.flush_ms;
    }
    std::cout << '\n';
  }

 private:
  [[noreturn]] void Fail(const std::string& message) const {
    throw std::runtime_error("seed=" + std::to_string(seed_) +
                             " op=" + std::to_string(index_) +
                             " kind=" + std::string(kind_) + " " + message);
  }

  void Require(const Status& status, const char* operation) const {
    if (!status.ok()) Fail(std::string(operation) + " " + status.ToString());
  }

  void Open() {
    const auto before = Clock::now();
    if constexpr (kPublic) {
      Require(DB::Open(options_, directory_, &db_), "public open");
    } else {
      Require(
          m2::RecoveredDB::OpenLive(options_, directory_, db_,
                                    {StoreEvents::Observe, nullptr, &events_}),
          "open");
    }
    open_ms_ += Milliseconds(before);
    options_.create_if_missing = false;
  }

  void Reopen() {
    kind_ = "reopen";
    Close();
    Open();
    ++reopens_;
    if (Live().committed() != model_.Sequence()) Fail("recovered sequence");
    for (const auto& key : model_.Known()) Check(key);
  }

  void Check(const std::string& key) {
    const auto* expected = model_.Get(key);
    std::string actual = "untouched";
    const auto before = Clock::now();
    Status status;
    if constexpr (kPublic) {
      status = db_->Get({}, Slice(key), &actual);
    } else {
      status = db_->Get({}, Slice(key), actual);
    }
    read_ms_ += Milliseconds(before);
    ++reads_;
    if (expected ? (!status.ok() || *expected != actual)
                 : (!status.IsNotFound() || actual != "untouched"))
      Fail("read disagreement, " + status.ToString());
  }

  Status Write(const GeneratedOperation& op, const WriteOptions& options) {
    if (op.kind == OperationKind::kPut) {
      const auto& mutation = op.mutations.front();
      return db_->Put(options, Slice(mutation.key), Slice(mutation.value));
    }
    if (op.kind == OperationKind::kDelete)
      return db_->Delete(options, Slice(op.mutations.front().key));
    WriteBatch batch;
    for (const auto& mutation : op.mutations) {
      if (mutation.put)
        batch.Put(Slice(mutation.key), Slice(mutation.value));
      else
        batch.Delete(Slice(mutation.key));
    }
    if constexpr (kPublic) {
      return db_->Write(options, &batch);
    } else {
      return db_->Write(options, batch);
    }
  }

  const m2::RecoveredDB& Live() const {
    if constexpr (kPublic) {
      return DBTestAccess::LiveM2(*db_);
    } else {
      return *db_;
    }
  }

  void Close() {
    if constexpr (kPublic) {
      db_.reset();
    } else {
      Require(db_->Close(), "close");
    }
  }

  Count seed_, operations_;
  std::string directory_;
  Options options_;
  ReferenceModel model_;
  StoreEvents events_;
  std::unique_ptr<std::conditional_t<kPublic, DB, m2::RecoveredDB>> db_;
  std::string_view kind_ = "open";
  Count index_ = 0, reopens_ = 0, reads_ = 0, sync_writes_ = 0,
        async_writes_ = 0;
  Count nonempty_writes_ = 0;
  double open_ms_ = 0, read_ms_ = 0, sync_ms_ = 0, async_ms_ = 0;
};

}  // namespace
}  // namespace lsmkv::test

int main(int argc, char** argv) try {
  const bool public_path = argc > 1 && std::string_view(argv[1]) == "--public";
  const int offset = public_path ? 1 : 0;
  if (argc != 3 + offset && argc != 4 + offset)
    throw std::invalid_argument(
        "usage: lsmkv_m2_differential [--public] SEED OPS [DB_PATH]");
  const auto seed = lsmkv::test::Number(argv[1 + offset]);
  const auto operations = lsmkv::test::Number(argv[2 + offset]);
  if (operations < 10000 || operations > 1000000)
    throw std::invalid_argument("OPS must be between 10000 and 1000000");
  const lsmkv::test::TempDirectory temp;
  const std::string path =
      argc == 4 + offset ? argv[3 + offset] : temp.path() + "/db";
  if (public_path) {
    lsmkv::test::Differential<true>(seed, operations, path).Run();
  } else {
    lsmkv::test::Differential<false>(seed, operations, path).Run();
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << "M2 differential failure: " << error.what() << '\n';
  return 1;
}
