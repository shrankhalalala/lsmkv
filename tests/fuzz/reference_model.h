#ifndef LSMKV_TESTS_FUZZ_REFERENCE_MODEL_H_
#define LSMKV_TESTS_FUZZ_REFERENCE_MODEL_H_

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace lsmkv::test {

struct Mutation {
  bool put;
  std::string key;
  std::string value;
};

struct BinaryLess {
  bool operator()(const std::string& lhs, const std::string& rhs) const {
    return std::lexicographical_compare(
        lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
        [](unsigned char a, unsigned char b) { return a < b; });
  }
};

// Owning logical state. This header has no dependency on any engine type.
class ReferenceModel {
 public:
  void Remember(const std::string& key) { known_.insert(key); }

  void Apply(const std::vector<Mutation>& batch) {
    for (const auto& op : batch) ApplyOne(op);
  }

  void ApplyOne(const Mutation& op) {
    Remember(op.key);
    if (op.put) {
      live_.insert_or_assign(op.key, op.value);
    } else {
      live_.erase(op.key);
    }
    ++sequence_;
  }

  const std::string* Get(const std::string& key) const {
    const auto found = live_.find(key);
    return found == live_.end() ? nullptr : &found->second;
  }

  const std::set<std::string, BinaryLess>& Known() const { return known_; }
  std::uint64_t Sequence() const { return sequence_; }

 private:
  std::map<std::string, std::string, BinaryLess> live_;
  std::set<std::string, BinaryLess> known_;
  std::uint64_t sequence_ = 0;
};

}  // namespace lsmkv::test

#endif  // LSMKV_TESTS_FUZZ_REFERENCE_MODEL_H_
