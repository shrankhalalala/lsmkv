#ifndef LSMKV_TESTS_FUZZ_WORKLOAD_STREAM_H_
#define LSMKV_TESTS_FUZZ_WORKLOAD_STREAM_H_

#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "reference_model.h"

namespace lsmkv::test {

enum class OperationKind { kPut, kDelete, kGet, kBatch, kEmptyBatch };

inline constexpr std::string_view OperationName(OperationKind kind) noexcept {
  switch (kind) {
    case OperationKind::kPut:
      return "put";
    case OperationKind::kDelete:
      return "delete";
    case OperationKind::kGet:
      return "get";
    case OperationKind::kBatch:
      return "batch";
    case OperationKind::kEmptyBatch:
      return "empty_batch";
  }
  return "unknown";
}

struct GeneratedOperation {
  OperationKind kind = OperationKind::kGet;
  std::string key;  // Used by Get. Writes carry their keys in mutations.
  std::vector<Mutation> mutations;
};

// Include a family and four little-endian ID bytes in each nonempty key.
// The padding exercises varying key lengths without changing key identity.
inline std::string BinaryKey(char family, std::uint64_t id) {
  std::string result(1, family);
  for (unsigned shift = 0; shift < 32; shift += 8) {
    result.push_back('\0');
    reinterpret_cast<unsigned char&>(result.back()) =
        static_cast<unsigned char>((id >> shift) & 0xffU);
  }
  result.append(static_cast<std::size_t>(id % 12), '\xff');
  return result;
}

// The limit only controls termination. No checkpoint or oracle consumes RNG
// draws. Keep this stream independent of the DB API and reference state.
class WorkloadStream {
 public:
  WorkloadStream(std::uint64_t seed, std::uint64_t limit)
      : random_(seed), remaining_(limit) {}

  bool Next(GeneratedOperation& output) {
    if (remaining_ == 0) return false;
    GeneratedOperation operation;
    const auto choice = Draw(100);
    if (choice < 50) {
      const bool put = choice < 35;
      operation.kind = put ? OperationKind::kPut : OperationKind::kDelete;
      operation.mutations.push_back(Change(put, ChooseKey()));
    } else if (choice < 84) {
      operation.kind = OperationKind::kGet;
      operation.key = ChooseKey(true);
    } else if (choice == 99) {
      operation.kind = OperationKind::kEmptyBatch;
    } else {
      operation.kind = OperationKind::kBatch;
      const auto size = 3 + Draw(5);
      operation.mutations.reserve(static_cast<std::size_t>(size));
      for (std::uint64_t i = 0; i < size; ++i) {
        const bool repeat = i != 0 && Draw(100) < 35;
        auto key = repeat ? operation.mutations.front().key : ChooseKey();
        operation.mutations.push_back(Change(Draw(100) < 68, std::move(key)));
      }
    }
    output = std::move(operation);
    --remaining_;
    return true;
  }

 private:
  std::uint64_t Draw(std::uint64_t bound) { return random_() % bound; }

  std::string ChooseKey(bool get = false) {
    const auto rank = Draw(100);
    if (rank < 3) return {};
    if (rank < 66) return BinaryKey('H', Draw(256));
    if (rank < 94) return BinaryKey('C', Draw(8192));
    if (get) return BinaryKey('M', Draw(2048));  // Never used for mutations.
    return BinaryKey('U', unique_++);
  }

  std::string Value() {
    const auto rank = Draw(100);
    const auto size = rank < 12 ? 0 : rank < 92 ? 1 + Draw(32) : 33 + Draw(64);
    std::string value(static_cast<std::size_t>(size), '\0');
    for (char& byte : value) {
      reinterpret_cast<unsigned char&>(byte) =
          static_cast<unsigned char>(Draw(256));
    }
    return value;
  }

  Mutation Change(bool put, std::string key) {
    return {put, std::move(key), put ? Value() : std::string{}};
  }

  std::mt19937_64 random_;
  std::uint64_t remaining_;
  std::uint64_t unique_ = 0;
};

}  // namespace lsmkv::test

#endif  // LSMKV_TESTS_FUZZ_WORKLOAD_STREAM_H_
