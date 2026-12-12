#include "lsmkv/status.h"

#include <utility>

namespace lsmkv {

Status::Status(Code code, std::string_view message) : Status(code) {
  if (!message.empty()) {
    message_.assign(message);
  }
}

Status::Status(Status&& other) noexcept
    : message_(std::move(other.message_)),
      code_(std::exchange(other.code_, Code::kOk)) {
  other.message_.clear();
}

Status& Status::operator=(Status&& other) noexcept {
  if (this != &other) {
    message_ = std::move(other.message_);
    code_ = std::exchange(other.code_, Code::kOk);
    other.message_.clear();
  }
  return *this;
}

Status Status::OK() noexcept { return Status(); }

Status Status::NotFound(std::string_view message) {
  return Status(Code::kNotFound, message);
}

Status Status::Corruption(std::string_view message) {
  return Status(Code::kCorruption, message);
}

Status Status::InvalidArgument(std::string_view message) {
  return Status(Code::kInvalidArgument, message);
}

Status Status::IOError(std::string_view message) {
  return Status(Code::kIOError, message);
}

Status Status::NotSupported(std::string_view message) {
  return Status(Code::kNotSupported, message);
}

Status Status::ResourceExhausted() noexcept {
  return Status(Code::kResourceExhausted);
}

Status Status::ResourceExhausted(std::string_view message) {
  return Status(Code::kResourceExhausted, message);
}

std::string_view Status::CodeName(Code code) noexcept {
  switch (code) {
    case Code::kOk:
      return "OK";
    case Code::kNotFound:
      return "NotFound";
    case Code::kCorruption:
      return "Corruption";
    case Code::kInvalidArgument:
      return "InvalidArgument";
    case Code::kIOError:
      return "IOError";
    case Code::kNotSupported:
      return "NotSupported";
    case Code::kResourceExhausted:
      return "ResourceExhausted";
  }
  return "Unknown";
}

std::string Status::ToString() const {
  std::string result(CodeName(code_));
  if (!message_.empty()) {
    result.append(": ").append(message_);
  }
  return result;
}

}  // namespace lsmkv
