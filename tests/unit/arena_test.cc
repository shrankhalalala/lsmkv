#include "util/arena.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <random>
#include <type_traits>
#include <vector>

namespace lsmkv {
namespace {

static_assert(!std::is_copy_constructible_v<Arena>);
static_assert(!std::is_copy_assignable_v<Arena>);
static_assert(!std::is_move_constructible_v<Arena>);
static_assert(!std::is_move_assignable_v<Arena>);
static_assert(std::is_nothrow_destructible_v<Arena>);
static_assert(Arena::kBlockSize == 4096);
static_assert(Arena::kLargeThreshold == 1024);

constexpr std::size_t kAlignment = alignof(std::max_align_t);

TEST(ArenaTest, EmptyAndZeroRequestsDoNotReserveStorage) {
  Arena arena;
  EXPECT_EQ(arena.MemoryUsage(), 0U);
  EXPECT_EQ(arena.Allocate(0), nullptr);
  EXPECT_EQ(arena.AllocateAligned(0), nullptr);
  EXPECT_EQ(arena.MemoryUsage(), 0U);

  auto* first = arena.Allocate(1);
  ASSERT_NE(first, nullptr);
  *first = 0xa5;
  EXPECT_EQ(arena.AllocateAligned(0), nullptr);
  EXPECT_EQ(arena.Allocate(0), nullptr);
  EXPECT_EQ(arena.Allocate(1), first + 1);
  EXPECT_EQ(*first, 0xa5);
  EXPECT_EQ(arena.MemoryUsage(), Arena::kBlockSize);
}

TEST(ArenaTest, ConsecutiveSmallAllocationsExactlyFillABlock) {
  Arena arena;
  auto* base = arena.Allocate(Arena::kLargeThreshold);
  std::fill_n(base, Arena::kLargeThreshold, 1);
  for (std::size_t index = 1; index < 4; ++index) {
    auto* region = arena.Allocate(Arena::kLargeThreshold);
    EXPECT_EQ(region, base + index * Arena::kLargeThreshold);
    std::fill_n(region, Arena::kLargeThreshold,
                static_cast<unsigned char>(index + 1));
  }
  EXPECT_EQ(arena.MemoryUsage(), Arena::kBlockSize);
  auto* next = arena.Allocate(1);
  *next = 0x6f;
  EXPECT_EQ(arena.MemoryUsage(), 2 * Arena::kBlockSize);
  for (std::size_t index = 0; index < Arena::kBlockSize; ++index) {
    ASSERT_EQ(base[index], index / Arena::kLargeThreshold + 1);
  }
  EXPECT_EQ(*next, 0x6f);
}

TEST(ArenaTest, DedicatedBlocksPreserveTheActiveBlockAndAreCounted) {
  Arena arena;
  const auto next_large = Arena::kLargeThreshold + 1;
  auto* first = arena.Allocate(7);
  auto* dedicated = arena.Allocate(next_large);
  auto* aligned = arena.AllocateAligned(2 * Arena::kBlockSize);
  EXPECT_EQ(arena.MemoryUsage(), 3 * Arena::kBlockSize + next_large);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(aligned) % kAlignment, 0U);
  EXPECT_EQ(arena.Allocate(7), first + 7);
  std::fill_n(dedicated, next_large, 0x12);
  std::fill_n(aligned, 2 * Arena::kBlockSize, 0x34);
  EXPECT_EQ(arena.MemoryUsage(), 3 * Arena::kBlockSize + next_large);
  EXPECT_EQ(dedicated[next_large - 1], 0x12);
  EXPECT_EQ(aligned[2 * Arena::kBlockSize - 1], 0x34);
}

TEST(ArenaTest, AlignsVariedSizesAfterUnalignedAllocations) {
  Arena arena;
  for (std::size_t size = 1; size <= 2 * kAlignment; ++size) {
    auto* byte = arena.Allocate(1);
    *byte = 0x5a;
    auto* aligned = arena.AllocateAligned(size);
    const auto address = reinterpret_cast<std::uintptr_t>(aligned);
    ASSERT_EQ(address % kAlignment, 0U);
    std::fill_n(aligned, size, 0x47);
    ASSERT_EQ(*byte, 0x5a);
  }
}

TEST(ArenaTest, RollsOverWhenPaddingUsesTheLastAvailableBytes) {
  Arena arena;
  auto* base = arena.AllocateAligned(1);
  for (std::size_t i = 0; i < 3; ++i) {
    arena.Allocate(Arena::kLargeThreshold);
  }
  auto* fill = arena.Allocate(Arena::kLargeThreshold - 2);
  EXPECT_EQ(fill + Arena::kLargeThreshold - 2, base + Arena::kBlockSize - 1);
  EXPECT_EQ(arena.MemoryUsage(), Arena::kBlockSize);
  auto* next = arena.AllocateAligned(1);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(next) % kAlignment, 0U);
  EXPECT_EQ(arena.MemoryUsage(), 2 * Arena::kBlockSize);
}

TEST(ArenaTest, PlacementNewStartsLifetimeOfObjectWithAtomicMember) {
  struct Node {
    std::atomic<Node*> next{nullptr};
    int* destroyed;
    ~Node() { ++*destroyed; }
  };

  int destroyed = 0;
  {
    Arena arena;
    auto* node =
        ::new (arena.AllocateAligned(sizeof(Node))) Node{nullptr, &destroyed};
    EXPECT_EQ(node->next.load(std::memory_order_relaxed), nullptr);
    node->next.store(node, std::memory_order_relaxed);
    EXPECT_EQ(node->next.load(std::memory_order_relaxed), node);
    node->~Node();
    EXPECT_EQ(destroyed, 1);
  }
  EXPECT_EQ(destroyed, 1);
}

TEST(ArenaTest, RejectsOversizeAndAccountingOverflowWithoutChangingState) {
  Arena arena;
  const auto max_span =
      static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
  EXPECT_THROW(arena.Allocate(max_span + 1), std::bad_alloc);
  EXPECT_EQ(arena.MemoryUsage(), 0U);
  auto* first = arena.Allocate(1);
  *first = 0x25;
  const auto overflow =
      std::numeric_limits<std::size_t>::max() - arena.MemoryUsage() + 1;
  EXPECT_THROW(arena.AllocateAligned(overflow), std::bad_alloc);
  EXPECT_EQ(arena.MemoryUsage(), Arena::kBlockSize);
  EXPECT_EQ(arena.Allocate(1), first + 1);
  EXPECT_EQ(*first, 0x25);
}

TEST(ArenaTest, SeededMixedAllocationsRemainDisjointAndPreserveBytes) {
  struct Region {
    unsigned char* data;
    std::size_t size;
    unsigned char pattern;
  };

  Arena arena;
  std::mt19937_64 random(0x4152454e41ULL);
  std::vector<Region> regions;
  for (std::size_t i = 0; i < 1200; ++i) {
    const std::size_t size =
        1 + static_cast<std::size_t>(random() % (i % 13 == 0 ? 8192 : 1024));
    const bool aligned = (random() & 1U) != 0;
    auto* data = aligned ? arena.AllocateAligned(size) : arena.Allocate(size);
    if (aligned) {
      ASSERT_EQ(reinterpret_cast<std::uintptr_t>(data) % kAlignment, 0U);
    }
    const auto pattern = static_cast<unsigned char>(random());
    std::fill_n(data, size, pattern);
    regions.push_back({data, size, pattern});
  }

  // Sort integer addresses to check all intervals without relational
  // comparisons or pointer subtraction across different blocks.
  std::sort(regions.begin(), regions.end(),
            [](const Region& a, const Region& b) {
              return reinterpret_cast<std::uintptr_t>(a.data) <
                     reinterpret_cast<std::uintptr_t>(b.data);
            });
  for (std::size_t i = 0; i < regions.size(); ++i) {
    const auto& region = regions[i];
    SCOPED_TRACE(i);
    EXPECT_TRUE(std::all_of(region.data, region.data + region.size,
                            [expected = region.pattern](unsigned char b) {
                              return b == expected;
                            }));
    if (i != 0) {
      const auto& previous = regions[i - 1];
      EXPECT_GE(reinterpret_cast<std::uintptr_t>(region.data) -
                    reinterpret_cast<std::uintptr_t>(previous.data),
                previous.size);
    }
  }
  EXPECT_GT(arena.MemoryUsage(), 2 * Arena::kBlockSize);
}

}  // namespace
}  // namespace lsmkv
