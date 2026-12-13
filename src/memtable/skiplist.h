#ifndef LSMKV_MEMTABLE_SKIPLIST_H_
#define LSMKV_MEMTABLE_SKIPLIST_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <random>
#include <type_traits>
#include <utility>

#include "lsmkv/slice.h"
#include "util/arena.h"

namespace lsmkv {

class SkipListHeightGenerator {
 public:
  static constexpr std::size_t kMaxHeight = 12;
  static constexpr std::uint32_t kDefaultSeed = 0x4c534dU;

  explicit SkipListHeightGenerator(std::uint32_t seed) : engine_(seed) {}

  std::size_t Next() { return FromBits(static_cast<std::uint32_t>(engine_())); }

  static constexpr std::size_t FromBits(std::uint32_t bits) noexcept {
    std::size_t height = 1;
    while (height < kMaxHeight && (bits & 3U) == 0) {
      ++height;
      bits >>= 2;
    }
    return height;
  }

 private:
  std::mt19937 engine_;
};

// One externally serialized writer and concurrent readers. Safely publish
// the list itself, and keep it, the arena, and all borrowed bytes alive until
// readers finish. The owned comparator's const Compare must be thread-safe,
// nonthrowing and consistent. Nodes are never erased.
template <typename Comparator>
class SkipList {
 public:
  static constexpr std::size_t kMaxHeight = SkipListHeightGenerator::kMaxHeight;

  class Node {
   public:
    Slice key() const noexcept { return key_; }
    Slice record() const noexcept { return record_; }
    const Node* Next() const noexcept { return NextAt(0); }

   private:
    friend class SkipList;

    explicit Node(Slice key, Slice record) noexcept
        : key_(key), record_(record) {
      for (auto& link : next_) {
        std::atomic_init(&link, static_cast<Node*>(nullptr));
      }
    }

    Node* NextAt(std::size_t level) const noexcept {
      return next_[level].load(std::memory_order_acquire);
    }

    const Slice key_;
    const Slice record_;
    std::array<std::atomic<Node*>, kMaxHeight> next_;
  };

  explicit SkipList(Arena& arena, Comparator comparator = {},
                    std::uint32_t seed = SkipListHeightGenerator::kDefaultSeed)
      : arena_(arena),
        comparator_(std::move(comparator)),
        heights_(seed),
        head_(Slice{}, Slice{}) {}

  SkipList(const SkipList&) = delete;
  SkipList& operator=(const SkipList&) = delete;

  // Borrows immutable key and record bytes. Rejects duplicates. Allocation
  // failure propagates without publishing a node.
  [[nodiscard]] bool Insert(Slice key, Slice record = {}) {
    Predecessors predecessors{};
    const auto position = Find(key, &predecessors);
    if (position.next && comparator_.Compare(position.next->key_, key) == 0) {
      return false;
    }

    const auto height = heights_.Next();
    const auto old_height = ActiveHeight();
    for (std::size_t level = old_height; level < height; ++level) {
      predecessors[level] = &head_;
    }
    auto* node = ::new (arena_.AllocateAligned(sizeof(Node))) Node(key, record);
    for (std::size_t level = 0; level < height; ++level) {
      node->next_[level].store(predecessors[level]->NextAt(level),
                               std::memory_order_relaxed);
    }
    // Publish bottom first. Level zero is the insertion linearization point.
    for (std::size_t level = 0; level < height; ++level) {
      predecessors[level]->next_[level].store(node, std::memory_order_release);
    }
    // Height is a starting-level hint. All head links exist from construction.
    if (height > old_height) {
      height_.store(height, std::memory_order_relaxed);
    }
    return true;
  }

  const Node* LowerBound(Slice target) const noexcept {
    return Find(target, nullptr).next;
  }

  bool Contains(Slice target) const noexcept {
    const auto* node = LowerBound(target);
    return node && comparator_.Compare(node->key_, target) == 0;
  }

  const Node* Predecessor(Slice target) const noexcept {
    const auto position = Find(target, nullptr);
    return position.previous == &head_ ? nullptr : position.previous;
  }

  const Node* First() const noexcept { return head_.NextAt(0); }

  std::size_t ActiveHeight() const noexcept {
    return height_.load(std::memory_order_relaxed);
  }

  const Node* Last() const noexcept {
    const auto* node = &head_;
    for (auto level = ActiveHeight(); level != 0;) {
      --level;
      while (const auto* next = node->NextAt(level)) {
        node = next;
      }
    }
    return node == &head_ ? nullptr : node;
  }

 private:
  static_assert(alignof(Node) <= alignof(std::max_align_t));
  static_assert(std::is_trivially_destructible_v<Node>);
  using Predecessors = std::array<Node*, kMaxHeight>;

  struct Position {
    const Node* previous;
    Node* next;
  };

  Position Find(Slice target, Predecessors* predecessors) const noexcept {
    const auto* current = &head_;
    auto level = ActiveHeight() - 1;
    for (;;) {
      auto* next = current->NextAt(level);
      if (next && comparator_.Compare(next->key_, target) < 0) {
        current = next;
        continue;
      }
      if (predecessors) {
        // Only Insert requests predecessors, and it operates on a mutable
        // list. Readers never cast away const or write through this pointer.
        (*predecessors)[level] = const_cast<Node*>(current);
      }
      if (level == 0) {
        // Return the exact successor that passed the comparison. A second
        // load could observe a concurrent insertion smaller than target.
        return {current, next};
      }
      --level;
    }
  }

  Arena& arena_;
  const Comparator comparator_;
  SkipListHeightGenerator heights_;
  Node head_;
  std::atomic<std::size_t> height_{1};
};

}  // namespace lsmkv

#endif  // LSMKV_MEMTABLE_SKIPLIST_H_
