#ifndef LSMKV_TESTS_SUPPORT_REPLAY_FIXTURE_H_
#define LSMKV_TESTS_SUPPORT_REPLAY_FIXTURE_H_

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "../fuzz/reference_model.h"

namespace lsmkv::test::crash {

struct PlannedBatch {
  std::uint8_t id;
  bool sync;
  std::vector<Mutation> mutations;
};

inline std::array<PlannedBatch, 4> Plan(bool fragmented) {
  const auto size = fragmented ? 80U * 1024U : 9U;
  return {{
      {1,
       true,
       {{true, "base", "durable"},
        {true, "erase", "predecessor"},
        {true, "order", "first"},
        {true, "delete-order", "first"},
        {true, "sync-marker", std::string("s\0\xfe", 3)}}},
      {2,
       false,
       {{true, "async", std::string("a\0\xff", 3)},
        {true, "order", "second"},
        {false, "delete-order", {}}}},
      {3,
       true,
       {{true, "base", "replacement"},
        {false, "erase", {}},
        {true, std::string("n\0\xff", 3), std::string(size, '\xe4')},
        {true, "empty", {}}}},
      {4, true, {{true, "never-submitted", "impossible"}}},
  }};
}

}  // namespace lsmkv::test::crash

#endif  // LSMKV_TESTS_SUPPORT_REPLAY_FIXTURE_H_
