#ifndef LSMKV_UTIL_ARENA_H_
#define LSMKV_UTIL_ARENA_H_

#include <cstddef>
#include <memory>
#include <vector>

namespace lsmkv {

// Owns stable raw storage in blocks. Serialize allocations and MemoryUsage()
// externally. Readers may access initialized, safely published objects while
// the arena lives. Callers construct objects and run any required destructors.
class Arena {
 public:
  static constexpr std::size_t kBlockSize = 4096;
  static constexpr std::size_t kLargeThreshold = kBlockSize / 4;

  Arena() = default;
  ~Arena() = default;
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  Arena(Arena&&) = delete;
  Arena& operator=(Arena&&) = delete;

  // Both calls return nullptr for zero bytes and throw std::bad_alloc on
  // failure, preserving the arena state. Allocate guarantees byte alignment.
  // AllocateAligned supports alignof(std::max_align_t), including after
  // unaligned requests. Extended alignment is outside the contract.
  unsigned char* Allocate(std::size_t bytes);
  unsigned char* AllocateAligned(std::size_t bytes);

  // Sum of owned block capacities, including padding and unused space.
  // Excludes bookkeeping, underlying allocator overhead, and RSS.
  std::size_t MemoryUsage() const noexcept { return reserved_bytes_; }

 private:
  unsigned char* AllocateImpl(std::size_t bytes, std::size_t alignment);
  unsigned char* NewBlock(std::size_t capacity);

  std::vector<std::unique_ptr<unsigned char[]>> blocks_;
  unsigned char* next_ = nullptr;
  std::size_t remaining_ = 0;
  std::size_t reserved_bytes_ = 0;
};

}  // namespace lsmkv

#endif  // LSMKV_UTIL_ARENA_H_
