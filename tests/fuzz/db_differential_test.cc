#include <sys/resource.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "db/db_impl.h"
#include "lsmkv/db.h"
#include "reference_model.h"
#include "temp_directory.h"
#include "workload_stream.h"

namespace lsmkv::test {
namespace {

using Clock = std::chrono::steady_clock;
using Count = std::uint64_t;

struct Settings {
  Count tier = 10000;
  Count limit = 0;
  Count seed = 1103;
};

Count Number(std::string_view text) {
  Count value = 0;
  const auto result =
      std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    throw std::invalid_argument("expected unsigned decimal integer");
  }
  return value;
}

Settings Arguments(int argc, char** argv) {
  Settings settings;
  for (int i = 1; i < argc; ++i) {
    const std::string_view option(argv[i]);
    if (++i == argc) throw std::invalid_argument("missing option value");
    const std::string_view value(argv[i]);
    if (option == "--tier") {
      if (value == "10k")
        settings.tier = 10000;
      else if (value == "100k")
        settings.tier = 100000;
      else if (value == "1m")
        settings.tier = 1000000;
      else
        throw std::invalid_argument("tier must be 10k, 100k or 1m");
    } else if (option == "--ops") {
      settings.limit = Number(value);
      if (settings.limit == 0)
        throw std::invalid_argument("ops must be positive");
    } else if (option == "--seed") {
      settings.seed = Number(value);
    } else {
      throw std::invalid_argument("unknown option");
    }
  }
  if (settings.limit == 0) settings.limit = settings.tier;
  if (settings.limit > settings.tier)
    throw std::invalid_argument("ops exceeds tier");
  return settings;
}

std::string Hex(std::string_view value) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string result;
  for (std::size_t i = 0; i < std::min(value.size(), std::size_t{16}); ++i) {
    const auto b = static_cast<unsigned char>(value[i]);
    result += digits[b >> 4];
    result += digits[b & 15U];
  }
  if (value.size() > 16) result += "...";
  return result + "(len=" + std::to_string(value.size()) + ")";
}

std::string BoundedText(std::string_view text) {
  constexpr std::size_t limit = 240;
  std::string result(text.substr(0, limit));
  for (char& byte : result) {
    const auto unsigned_byte = static_cast<unsigned char>(byte);
    if (unsigned_byte < 32 || unsigned_byte > 126) byte = '?';
  }
  if (text.size() > limit) result += "...";
  return result;
}

std::string Context(Settings settings) {
  return "seed=" + std::to_string(settings.seed) +
         " tier=" + std::to_string(settings.tier) +
         " requested_ops=" + std::to_string(settings.limit);
}

class WorkloadFailure : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct Stats {
  void CountCall(OperationKind kind, bool sync) {
    ++operations;
    switch (kind) {
      case OperationKind::kPut:
        ++puts;
        break;
      case OperationKind::kDelete:
        ++deletes;
        break;
      case OperationKind::kGet:
        ++gets;
        return;
      case OperationKind::kBatch:
        ++batches;
        break;
      case OperationKind::kEmptyBatch:
        ++empty;
        break;
    }
    if (sync)
      ++sync_writes;
    else
      ++nonsync_writes;
  }

  Count operations = 0, puts = 0, deletes = 0, gets = 0, batches = 0, empty = 0;
  Count put_mutations = 0, delete_mutations = 0;
  Count batch_mutations = 0, batch_puts = 0, repeated_batch_keys = 0;
  Count sync_writes = 0, nonsync_writes = 0;
  Count overwrites = 0, deletes_missing = 0, reinsertions = 0;
  Count found_gets = 0, reopens = 0, verification_gets = 0;
  std::array<Count, 3> value_lengths{};
  std::array<Count, 13> key_lengths{};  // Empty plus lengths 5–16.
};

class Workload {
 public:
  Workload(Settings settings, const std::string& directory)
      : settings_(settings),
        stream_(settings.seed, settings.limit),
        directory_(directory) {}

  void Run() try {
    const auto start = Clock::now();
    auto status = DBTestAccess::OpenM1({}, directory_, &db_);
    if (!status.ok()) Fail("initial open", "OK", status.ToString());
    for (index_ = 1; index_ <= settings_.limit; ++index_) {
      kind_ = "generate";
      GeneratedOperation operation;
      if (!stream_.Next(operation)) Fail("generator count", "operation", "EOF");
      Step(operation);
      ExpectSequence();
      if (index_ % (settings_.tier == 1000000 ? 200000 : settings_.tier / 4) ==
              0 &&
          index_ < settings_.limit) {
        Reopen();
      } else if (index_ % 10000 == 0) {
        for (Count i = 0; i < 16; ++i) {
          Check(BinaryKey('H', (index_ + i * 19) % 256));
          Check(BinaryKey('M', i));
        }
      }
    }
    index_ = settings_.limit;
    kind_ = "final check";
    CheckAccounting();
    CheckUniverse();
    Reopen();
    const auto elapsed = Seconds(start);
    kind_ = "measure";
    const auto wal_size =
        std::filesystem::file_size(directory_ + "/000001.log");
    struct rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage) != 0) {
      throw std::system_error(errno, std::generic_category(), "getrusage");
    }
    const auto peak_bytes = static_cast<Count>(usage.ru_maxrss)
#if !defined(__APPLE__)
                            * 1024U
#endif
        ;
    std::cout << "seed=" << settings_.seed << " tier=" << settings_.tier
              << " ops=" << stats_.operations << " puts=" << stats_.puts
              << " deletes=" << stats_.deletes << " gets=" << stats_.gets
              << " found_gets=" << stats_.found_gets
              << " batches=" << stats_.batches
              << " empty_batches=" << stats_.empty
              << " batch_mutations=" << stats_.batch_mutations
              << " batch_puts=" << stats_.batch_puts
              << " put_mutations=" << stats_.put_mutations
              << " delete_mutations=" << stats_.delete_mutations
              << " mutations=" << stats_.put_mutations + stats_.delete_mutations
              << " repeated_batch_keys=" << stats_.repeated_batch_keys
              << " overwrites=" << stats_.overwrites
              << " deletes_missing=" << stats_.deletes_missing
              << " reinsertions=" << stats_.reinsertions
              << " reopens=" << stats_.reopens
              << " sync_writes=" << stats_.sync_writes
              << " nonsync_writes=" << stats_.nonsync_writes
              << " keys=" << model_.Known().size()
              << " verification_gets=" << stats_.verification_gets
              << " wal_bytes=" << wal_size << " peak_rss_bytes=" << peak_bytes
              << " elapsed_s=" << elapsed
              << " final_reopen_s=" << reopen_seconds_;
    for (const auto count : stats_.value_lengths)
      std::cout << " value_band=" << count;
    for (const auto count : stats_.key_lengths)
      std::cout << " key_band=" << count;
    std::cout << '\n';
  } catch (const WorkloadFailure&) {
    throw;
  } catch (const std::exception& error) {
    Fail("unexpected exception", "success", error.what());
  } catch (...) {
    Fail("unexpected exception", "success", "non-standard exception");
  }

 private:
  static double Seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
  }

  [[noreturn]] void Fail(std::string_view what, std::string_view expected,
                         std::string_view actual, std::string_view key = {},
                         std::optional<std::size_t> batch_index = {},
                         const std::string* expected_value = nullptr,
                         const std::string* actual_value = nullptr) const {
    std::ostringstream out;
    out << Context(settings_) << " op=" << index_ << " kind=" << kind_
        << " batch_index="
        << (batch_index ? std::to_string(*batch_index) : "n/a")
        << " key=" << Hex(key) << " check=" << what
        << " expected=" << BoundedText(expected)
        << " actual=" << BoundedText(actual)
        << " expected_value=" << (expected_value ? Hex(*expected_value) : "n/a")
        << " actual_value=" << (actual_value ? Hex(*actual_value) : "n/a")
        << " expected_seq=" << model_.Sequence() << " observed_seq="
        << (db_ ? std::to_string(DBTestAccess::Committed(*db_)) : "unavailable")
        << " last_reopen=" << last_reopen_;
    for (const auto& entry : trace_) out << "\n  " << entry;
    throw WorkloadFailure(out.str());
  }

  void Remember(std::string summary) {
    if (trace_.size() == 8) trace_.pop_front();
    trace_.push_back(std::to_string(index_) + " " + std::string(kind_) + " " +
                     summary);
  }

  void ExpectSequence() const {
    const auto actual = DBTestAccess::Committed(*db_);
    if (actual != model_.Sequence()) {
      Fail("watermark", std::to_string(model_.Sequence()),
           std::to_string(actual));
    }
  }

  void CheckAccounting() {
    GeneratedOperation extra;
    if (stream_.Next(extra)) Fail("generator count", "EOF", "operation");
    const auto categories = stats_.puts + stats_.deletes + stats_.gets +
                            stats_.batches + stats_.empty;
    if (stats_.operations != settings_.limit || categories != settings_.limit) {
      Fail("generated call count", std::to_string(settings_.limit),
           std::to_string(stats_.operations) +
               " / categories=" + std::to_string(categories));
    }
    const auto writes = categories - stats_.gets;
    if (stats_.sync_writes + stats_.nonsync_writes != writes) {
      Fail("write call count", std::to_string(writes),
           std::to_string(stats_.sync_writes + stats_.nonsync_writes));
    }
    if (stats_.put_mutations != stats_.puts + stats_.batch_puts ||
        stats_.delete_mutations !=
            stats_.deletes + stats_.batch_mutations - stats_.batch_puts ||
        stats_.put_mutations + stats_.delete_mutations != model_.Sequence()) {
      Fail("mutation count", std::to_string(model_.Sequence()),
           std::to_string(stats_.put_mutations + stats_.delete_mutations));
    }
  }

  bool Check(const std::string& key,
             std::optional<std::size_t> batch_index = {},
             bool generated_read = false) {
    const auto* wanted = model_.Get(key);
    const std::string sentinel("keep\0\xff", 6);
    auto got = sentinel;
    if (!generated_read) ++stats_.verification_gets;
    const auto status = db_->Get({}, Slice(key), &got);
    if (wanted ? (!status.ok() || got != *wanted)
               : (!status.IsNotFound() || got != sentinel)) {
      Fail("Get status/value", wanted ? "OK" : "NotFound", status.ToString(),
           key, batch_index, wanted ? wanted : &sentinel, &got);
    }
    return wanted != nullptr;
  }

  void CheckUniverse() {
    ExpectSequence();
    for (const auto& key : model_.Known()) Check(key);
    Check(BinaryKey('M', 5000));
  }

  void Reopen() {
    kind_ = "reopen";
    db_.reset();
    Options options;
    options.create_if_missing = false;
    const auto started = Clock::now();
    const auto status = DBTestAccess::OpenM1(options, directory_, &db_);
    reopen_seconds_ = Seconds(started);
    if (!status.ok()) Fail("reopen", "OK", status.ToString());
    CheckUniverse();
    ++stats_.reopens;
    last_reopen_ = index_;
  }

  void ObserveMutation(const Mutation& op) {
    ++stats_.key_lengths[op.key.empty() ? 0 : op.key.size() - 4];
    const auto* prior = model_.Get(op.key);
    if (op.put) {
      ++stats_.put_mutations;
      if (prior) ++stats_.overwrites;
      if (deleted_.erase(op.key)) ++stats_.reinsertions;
      ++stats_.value_lengths[op.value.empty()        ? 0
                             : op.value.size() <= 32 ? 1
                                                     : 2];
    } else {
      ++stats_.delete_mutations;
      if (!prior) ++stats_.deletes_missing;
      deleted_.insert(op.key);
    }
  }

  void Step(const GeneratedOperation& operation) {
    const WriteOptions write_options{};  // All generated writes use sync=false.
    const auto kind = operation.kind;
    kind_ = OperationName(kind);
    stats_.CountCall(kind, write_options.sync);
    if (kind == OperationKind::kGet) {
      Remember(Hex(operation.key));
      model_.Remember(operation.key);
      if (Check(operation.key, {}, true)) ++stats_.found_gets;
      return;
    }

    const auto& mutations = operation.mutations;
    std::string summary;
    for (std::size_t i = 0; i < mutations.size(); ++i) {
      const auto& op = mutations[i];
      summary += " #" + std::to_string(i) + (op.put ? " Put " : " Delete ") +
                 Hex(op.key);
      if (op.put) summary += " " + Hex(op.value);
    }
    Remember(std::move(summary));

    Status actual;
    if (kind == OperationKind::kPut) {
      actual = db_->Put(write_options, Slice(mutations.front().key),
                        Slice(mutations.front().value));
    } else if (kind == OperationKind::kDelete) {
      actual = db_->Delete(write_options, Slice(mutations.front().key));
    } else {
      WriteBatch batch;
      stats_.batch_mutations += mutations.size();
      for (auto it = mutations.begin(); it != mutations.end(); ++it) {
        if (std::any_of(mutations.begin(), it, [&](const Mutation& prior) {
              return prior.key == it->key;
            })) {
          ++stats_.repeated_batch_keys;
        }
        if (it->put) {
          ++stats_.batch_puts;
          batch.Put(Slice(it->key), Slice(it->value));
        } else {
          batch.Delete(Slice(it->key));
        }
      }
      actual = db_->Write(write_options, &batch);
    }
    if (!actual.ok()) {
      Fail("write status", "OK", actual.ToString(),
           mutations.empty() ? std::string_view{} : mutations.front().key);
    }
    for (const auto& op : mutations) {
      ObserveMutation(op);
      model_.ApplyOne(op);
    }
    for (std::size_t i = 0; i < mutations.size(); ++i) {
      if (kind == OperationKind::kBatch)
        Check(mutations[i].key, i);
      else
        Check(mutations[i].key);
    }
  }

  Settings settings_;
  WorkloadStream stream_;
  std::string directory_;
  std::unique_ptr<DB> db_;
  ReferenceModel model_;
  std::set<std::string, BinaryLess> deleted_;
  Stats stats_;
  Count index_ = 0;
  Count last_reopen_ = 0;
  double reopen_seconds_ = 0;
  std::string_view kind_ = "open";
  std::deque<std::string> trace_;
};

void Execute(Settings settings) try {
  const TempDirectory directory;
  Workload(settings, directory.path() + "/db").Run();
} catch (const WorkloadFailure&) {
  throw;
} catch (const std::exception& error) {
  throw WorkloadFailure(Context(settings) +
                        " op=0 kind=setup last_reopen=0 expected_seq=0 "
                        "observed_seq=unavailable actual=" +
                        BoundedText(error.what()));
} catch (...) {
  throw WorkloadFailure(
      Context(settings) +
      " op=0 kind=setup last_reopen=0 actual=non-standard exception");
}

}  // namespace
}  // namespace lsmkv::test

int main(int argc, char** argv) try {
  const auto settings = lsmkv::test::Arguments(argc, argv);
  lsmkv::test::Execute(settings);
  return 0;
} catch (const std::exception& error) {
  std::cerr << "Differential failure: " << error.what() << '\n';
  return 1;
}
