#ifndef LSMKV_TESTS_CRASH_M2_FIXTURE_H_
#define LSMKV_TESTS_CRASH_M2_FIXTURE_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../fuzz/reference_model.h"
#include "db/db_impl.h"
#include "db/m2_db.h"
#include "lsmkv/db.h"

namespace lsmkv::test::crash::m2fixture {

inline constexpr unsigned kFirst = 2;
inline constexpr unsigned kAsync = 4;
inline constexpr unsigned kFull = 6;
inline constexpr std::size_t kLargeBytes = 54U << 20;

inline std::vector<Mutation> Batch(unsigned batch) {
  if (batch == 1)
    return {{true, "key", "old"}, {true, "sentinel", std::string("\0\xff", 2)}};
  if (batch == 2) return {{true, "key", "middle"}, {true, "async", ""}};
  return {{false, "key", {}}, {true, "later", std::string(70U << 10, 'z')}};
}

inline WriteBatch Encode(const std::vector<Mutation>& group) {
  WriteBatch result;
  for (const auto& m : group) {
    if (m.put)
      result.Put(Slice(m.key), Slice(m.value));
    else
      result.Delete(Slice(m.key));
  }
  return result;
}

inline Status CheckHistory(const m2::RecoveredDB& db, unsigned expected) {
  if (db.committed() != expected)
    return Status::Corruption("unexpected recovered sequence " +
                              std::to_string(db.committed()));
  const std::vector<std::string> keys{"key", "sentinel", "async", "later",
                                      "missing"};
  std::vector<Mutation> history;
  for (unsigned batch = 1; batch <= 3; ++batch) {
    const auto changes = Batch(batch);
    history.insert(history.end(), changes.begin(), changes.end());
  }
  ReferenceModel model;
  for (unsigned sequence = 0; sequence <= expected; ++sequence) {
    if (sequence != 0) model.ApplyOne(history.at(sequence - 1));
    for (const auto& key : keys) {
      const auto* want = model.Get(key);
      std::string result = "untouched";
      const auto status = db.GetAt(Slice(key), sequence, result);
      if (want ? (!status.ok() || result != *want)
               : (!status.IsNotFound() || result != "untouched"))
        return Status::Corruption("history mismatch at " +
                                  std::to_string(sequence) + " on " + key);
    }
  }
  return Status::OK();
}

inline std::string LargeValue(unsigned version) {
  std::string bytes(kLargeBytes, static_cast<char>(version));
  bytes.front() = 'W';
  bytes.back() = 'Z';
  return bytes;
}

inline Status CheckLargeHistory(const m2::RecoveredDB& db) {
  if (db.committed() != 5) return Status::Corruption("large sequence mismatch");
  for (unsigned i = 1; i <= 5; ++i) {
    std::string actual;
    const auto status = db.GetAt(Slice("large"), i, actual);
    if (!status.ok() || actual != LargeValue(i))
      return Status::Corruption("wide history mismatch");
  }
  return Status::OK();
}

inline Status Legacy(const std::string& path) {
  std::unique_ptr<DB> db;
  auto status = DBTestAccess::OpenM1({}, path, &db);
  for (unsigned i = 1; status.ok() && i <= 3; ++i) {
    auto batch = Encode(Batch(i));
    status = db->Write({true}, &batch);
  }
  return status;
}

}  // namespace lsmkv::test::crash::m2fixture
#endif
