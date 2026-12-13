#include "util/arena.h"

#include <limits>
#include <new>
#include <utility>

namespace lsmkv {

static_assert(Arena::kLargeThreshold >= sizeof(std::max_align_t));

// Blocks are unsigned-char arrays so placement new can create objects in
// their storage. Every block is large enough for fundamental alignment.
unsigned char* Arena::NewBlock(std::size_t capacity) {
  if (capacity > std::numeric_limits<std::size_t>::max() - reserved_bytes_ ||
      capacity > static_cast<std::size_t>(
                     std::numeric_limits<std::ptrdiff_t>::max()) ||
      blocks_.size() == blocks_.max_size()) {
    throw std::bad_alloc();
  }

  // Keep local ownership until recording the block succeeds.
  std::unique_ptr<unsigned char[]> block(new unsigned char[capacity]);
  auto* base = block.get();
  blocks_.push_back(std::move(block));
  reserved_bytes_ += capacity;
  return base;
}

unsigned char* Arena::Allocate(std::size_t bytes) {
  return AllocateImpl(bytes, 1);
}

unsigned char* Arena::AllocateAligned(std::size_t bytes) {
  return AllocateImpl(bytes, alignof(std::max_align_t));
}

unsigned char* Arena::AllocateImpl(std::size_t bytes, std::size_t alignment) {
  if (bytes == 0) {
    return nullptr;
  }
  if (bytes > kLargeThreshold) {
    return NewBlock(bytes);  // Preserve the active small block.
  }

  void* aligned = next_;
  std::size_t available = remaining_;
  if (bytes > available ||
      std::align(alignment, bytes, aligned, available) == nullptr) {
    aligned = NewBlock(kBlockSize);
    available = kBlockSize;
  }

  // std::align subtracts the padding from available. Subtract the payload
  // here, where it is known to fit. A full block leaves a one-past pointer.
  auto* result = static_cast<unsigned char*>(aligned);
  next_ = result + bytes;
  remaining_ = available - bytes;
  return result;
}

}  // namespace lsmkv
