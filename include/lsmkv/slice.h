#ifndef LSMKV_SLICE_H_
#define LSMKV_SLICE_H_

#include <cassert>
#include <cstddef>
#include <string>
#include <string_view>

namespace lsmkv {

// A borrowed view. The caller keeps the bytes alive and their address stable
// for as long as the view is used, and synchronizes any writes to those bytes.
class Slice {
 public:
  constexpr Slice() noexcept = default;

  // A nonzero size requires a valid byte range. nullptr is valid for size 0.
  constexpr Slice(const char* data, std::size_t size) noexcept
      : view_(CheckedView(data, size)) {}

  // Requires a non-null, NUL-terminated string. Use a sized view for binary
  // data.
  explicit constexpr Slice(const char* text) noexcept : view_(text) {}
  explicit constexpr Slice(std::string_view view) noexcept : view_(view) {}
  explicit Slice(const std::string& text) noexcept : view_(text) {}
  Slice(std::string&&) = delete;
  Slice(const std::string&&) = delete;

  constexpr const char* data() const noexcept { return view_.data(); }
  constexpr std::size_t size() const noexcept { return view_.size(); }
  constexpr bool empty() const noexcept { return view_.empty(); }

  // Requires index < size().
  constexpr unsigned char operator[](std::size_t index) const noexcept {
    assert(index < size());
    return static_cast<unsigned char>(view_[index]);
  }

  // Requires count <= size().
  constexpr void remove_prefix(std::size_t count) noexcept {
    assert(count <= size());
    if (count != 0) {
      view_.remove_prefix(count);
    }
  }

  std::string ToString() const {
    return empty() ? std::string{} : std::string(data(), size());
  }

  // Compares unsigned bytes. The return sign indicates the ordering.
  constexpr int compare(Slice other) const noexcept {
    // Handle empty ranges without passing a null byte pointer to a comparison.
    if (empty()) {
      return other.empty() ? 0 : -1;
    }
    if (other.empty()) {
      return 1;
    }
    return view_.compare(other.view_);
  }

  friend constexpr bool operator==(Slice left, Slice right) noexcept {
    return left.size() == right.size() && left.compare(right) == 0;
  }
  friend constexpr bool operator!=(Slice left, Slice right) noexcept {
    return !(left == right);
  }

 private:
  static constexpr std::string_view CheckedView(const char* data,
                                                std::size_t size) noexcept {
    assert(data != nullptr || size == 0);
    return data == nullptr ? std::string_view{} : std::string_view(data, size);
  }

  std::string_view view_;
};

}  // namespace lsmkv

#endif  // LSMKV_SLICE_H_
