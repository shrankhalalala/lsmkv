#include "memtable/skiplist.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "concurrent_readers.h"

namespace lsmkv {
namespace {

struct Bytewise {
  int Compare(Slice left, Slice right) const noexcept {
    return left.compare(right);
  }
};

using List = SkipList<Bytewise>;

std::string Key(int value) { return std::to_string(10000 + value); }

TEST(SkipListTest, EmptyAndSingletonBoundaries) {
  Arena arena;
  List list(arena);
  EXPECT_EQ(list.First(), nullptr);
  EXPECT_EQ(list.Last(), nullptr);
  EXPECT_EQ(list.LowerBound(Slice("b")), nullptr);
  EXPECT_EQ(list.Predecessor(Slice("b")), nullptr);
  EXPECT_FALSE(list.Contains(Slice("b")));
  EXPECT_EQ(arena.MemoryUsage(), 0U);

  ASSERT_TRUE(list.Insert(Slice("b"), Slice("payload")));
  const auto* node = list.First();
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->key(), Slice("b"));
  EXPECT_EQ(node->record(), Slice("payload"));
  EXPECT_EQ(node, list.Last());
  EXPECT_EQ(node, list.LowerBound(Slice("a")));
  EXPECT_EQ(node, list.LowerBound(Slice("b")));
  EXPECT_EQ(list.LowerBound(Slice("c")), nullptr);
  EXPECT_EQ(list.Predecessor(Slice("a")), nullptr);
  EXPECT_EQ(list.Predecessor(Slice("b")), nullptr);
  EXPECT_EQ(list.Predecessor(Slice("c")), node);
  EXPECT_EQ(node->Next(), nullptr);

  EXPECT_FALSE(list.Insert(Slice("b"), Slice("replacement")));
  EXPECT_EQ(list.First(), node);
  EXPECT_EQ(node->record(), Slice("payload"));
  EXPECT_EQ(arena.MemoryUsage(), Arena::kBlockSize);
}

TEST(SkipListTest, AscendingDescendingAndSeededInsertionsMatchSet) {
  constexpr int kCount = 300;
  std::vector<std::string> keys;
  for (int i = 0; i < kCount * 2; ++i) {
    keys.push_back(Key(i));
  }
  std::vector<int> order(kCount);
  std::iota(order.begin(), order.end(), 0);
  for (int mode = 0; mode < 3; ++mode) {
    if (mode == 1) {
      std::reverse(order.begin(), order.end());
    } else if (mode == 2) {
      std::mt19937 random(71233);
      std::shuffle(order.begin(), order.end(), random);
    }
    Arena arena;
    List list(arena);
    std::set<std::string> model;
    for (int i : order) {
      const auto& key = keys[static_cast<std::size_t>(i * 2)];
      ASSERT_TRUE(list.Insert(Slice(key)));
      model.insert(key);
    }
    for (const auto& target : keys) {
      SCOPED_TRACE(target);
      EXPECT_EQ(list.Contains(Slice(target)), model.count(target) != 0);
      const auto bound = model.lower_bound(target);
      const auto* node = list.LowerBound(Slice(target));
      if (bound == model.end()) {
        EXPECT_EQ(node, nullptr);
      } else {
        ASSERT_NE(node, nullptr);
        EXPECT_EQ(node->key(), Slice(*bound));
      }
      const auto* prior = list.Predecessor(Slice(target));
      if (bound == model.begin()) {
        EXPECT_EQ(prior, nullptr);
      } else {
        ASSERT_NE(prior, nullptr);
        EXPECT_EQ(prior->key(), Slice(*std::prev(bound)));
      }
    }
    ASSERT_NE(list.Last(), nullptr);
    EXPECT_EQ(list.Last()->key(), Slice(*model.rbegin()));
    const auto* node = list.First();
    for (const auto& expected : model) {
      ASSERT_NE(node, nullptr);
      EXPECT_EQ(node->key(), Slice(expected));
      node = node->Next();
    }
    EXPECT_EQ(node, nullptr);
  }
}

TEST(SkipListTest, HonorsComparatorOrder) {
  struct Reverse {
    int Compare(Slice a, Slice b) const noexcept { return b.compare(a); }
  };
  Arena arena;
  SkipList<Reverse> list(arena);
  ASSERT_TRUE(list.Insert(Slice("a")));
  ASSERT_TRUE(list.Insert(Slice("c")));
  ASSERT_TRUE(list.Insert(Slice("b")));
  ASSERT_NE(list.First(), nullptr);
  EXPECT_EQ(list.First()->key(), Slice("c"));
  ASSERT_NE(list.LowerBound(Slice("ba")), nullptr);
  EXPECT_EQ(list.LowerBound(Slice("ba"))->key(), Slice("b"));
  EXPECT_EQ(list.Last()->key(), Slice("a"));
}

TEST(SkipListTest, HeightsAreBoundedSeededAndGeometric) {
  using Heights = SkipListHeightGenerator;
  static_assert(Heights::FromBits(0) == 12);
  static_assert(Heights::FromBits(1) == 1);
  static_assert(Heights::FromBits(16) == 3);
  Heights a(80423);
  Heights b(80423);
  std::array<int, Heights::kMaxHeight + 1> count{};
  for (int i = 0; i < 8192; ++i) {
    const auto height = a.Next();
    ASSERT_GE(height, 1U);
    ASSERT_LE(height, Heights::kMaxHeight);
    EXPECT_EQ(height, b.Next());
    ++count[height];
  }
  const auto promoted = 8192 - count[1];
  EXPECT_GT(promoted, 1750);
  EXPECT_LT(promoted, 2350);
  EXPECT_GT(promoted - count[2], 350);
  EXPECT_LT(promoted - count[2], 680);
}

TEST(SkipListTest, ArenaBackedNodesAreAlignedAndStable) {
  std::vector<std::string> keys;
  for (int i = 0; i < 200; ++i) {
    keys.push_back(Key(i));
  }
  Arena arena;
  arena.Allocate(3);
  List list(arena);
  ASSERT_TRUE(list.Insert(Slice(keys.front())));
  const auto* saved = list.First();
  ASSERT_NE(saved, nullptr);
  for (std::size_t i = 1; i < keys.size(); ++i) {
    ASSERT_TRUE(list.Insert(Slice(keys[i])));
  }
  EXPECT_EQ(list.First(), saved);
  EXPECT_GT(arena.MemoryUsage(), Arena::kBlockSize);
  for (const auto* node = saved; node; node = node->Next()) {
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(node) % alignof(List::Node), 0U);
  }
  EXPECT_EQ(saved->key(), Slice(keys.front()));
}

TEST(SkipListTest, ConcurrentSearchAndTraversal) {
  constexpr int kCount = 1024;
  std::vector<std::string> keys;
  for (int i = 0; i <= kCount * 2; ++i) {
    keys.push_back(Key(i));
  }
  Arena arena;
  List list(arena, {}, 97723);
  ASSERT_TRUE(list.Insert(Slice(keys.front()), Slice("immutable")));
  const auto* saved = list.First();
  ASSERT_NE(saved, nullptr);
  const auto initial_height = list.ActiveHeight();
  std::atomic<int> inserted{0};
  std::atomic<bool> saw_promotion{false};
  {
    test::ConcurrentReaders readers([&](std::size_t reader) {
      const auto bound = inserted.load(std::memory_order_acquire);
      const Slice known(keys[static_cast<std::size_t>(bound * 2)]);
      EXPECT_TRUE(list.Contains(known));
      EXPECT_EQ(saved->record(), Slice("immutable"));

      const Slice target(keys[reader * 2 + 1]);
      if (const auto* node = list.LowerBound(target)) {
        EXPECT_GE(node->key().compare(target), 0);
      }
      if (const auto* node = list.Predecessor(target)) {
        EXPECT_LT(node->key().compare(target), 0);
      }
      Slice previous;
      const auto* node = list.First();
      for (int i = 0; node && i < 40; ++i, node = node->Next()) {
        EXPECT_LT(previous.compare(node->key()), 0);
        if (node != saved) {
          EXPECT_EQ(node->key(), node->record());
        }
        previous = node->key();
      }
      const auto height = list.ActiveHeight();
      EXPECT_GE(height, initial_height);
      if (height > initial_height) {
        saw_promotion.store(true, std::memory_order_relaxed);
      }
    });
    readers.Checkpoint();
    for (int i = 1; i <= kCount; ++i) {
      const Slice key(keys[static_cast<std::size_t>(i * 2)]);
      ASSERT_TRUE(list.Insert(key, key));
      inserted.store(i, std::memory_order_release);
      if (i % 32 == 0) {
        readers.Checkpoint();
      }
    }
  }
  EXPECT_GT(list.ActiveHeight(), initial_height);
  EXPECT_TRUE(saw_promotion.load(std::memory_order_relaxed));
  ASSERT_NE(list.Last(), nullptr);
  EXPECT_EQ(list.Last()->key(), Slice(keys.back()));
}

}  // namespace
}  // namespace lsmkv
