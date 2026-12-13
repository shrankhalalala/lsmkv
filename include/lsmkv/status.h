#ifndef LSMKV_STATUS_H_
#define LSMKV_STATUS_H_

#include <string>
#include <string_view>

namespace lsmkv {

// An owned error category and optional diagnostic. OK and message-free errors
// are allocation-free. Copying and constructing a nonempty diagnostic, and
// formatting with ToString(), can throw std::bad_alloc or std::length_error.
class Status {
 public:
  Status() noexcept = default;
  Status(const Status&) = default;
  Status& operator=(const Status&) = default;

  // Moving resets the source to OK. Self move-assignment preserves the value.
  Status(Status&& other) noexcept;
  Status& operator=(Status&& other) noexcept;

  static Status OK() noexcept;
  static Status NotFound(std::string_view message = {});
  static Status Corruption(std::string_view message = {});
  static Status InvalidArgument(std::string_view message = {});
  static Status IOError(std::string_view message = {});
  static Status NotSupported(std::string_view message = {});
  static Status ResourceExhausted() noexcept;
  static Status ResourceExhausted(std::string_view message);

  bool ok() const noexcept { return code_ == Code::kOk; }
  bool IsNotFound() const noexcept { return code_ == Code::kNotFound; }
  bool IsCorruption() const noexcept { return code_ == Code::kCorruption; }
  bool IsInvalidArgument() const noexcept {
    return code_ == Code::kInvalidArgument;
  }
  bool IsIOError() const noexcept { return code_ == Code::kIOError; }
  bool IsNotSupported() const noexcept { return code_ == Code::kNotSupported; }
  bool IsResourceExhausted() const noexcept {
    return code_ == Code::kResourceExhausted;
  }

  // Borrows from an lvalue Status until that Status is changed or destroyed.
  std::string_view message() const& noexcept { return message_; }
  std::string_view message() const&& = delete;
  std::string ToString() const;

 private:
  enum class Code {
    kOk,
    kNotFound,
    kCorruption,
    kInvalidArgument,
    kIOError,
    kNotSupported,
    kResourceExhausted,
  };

  explicit Status(Code code) noexcept : code_(code) {}
  Status(Code code, std::string_view message);
  static std::string_view CodeName(Code code) noexcept;

  // Copy the potentially throwing member before changing the category.
  std::string message_;
  Code code_ = Code::kOk;
};

}  // namespace lsmkv

#endif  // LSMKV_STATUS_H_
