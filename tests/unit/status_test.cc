#include "lsmkv/status.h"

#include <gtest/gtest.h>

#include <array>
#include <string>
#include <type_traits>
#include <utility>

namespace lsmkv {
namespace {

struct ErrorCase {
  const char* name;
  Status (*make)(std::string_view);
  bool (Status::*is_category)() const noexcept;
};

constexpr std::array kErrors{
    ErrorCase{"NotFound", Status::NotFound, &Status::IsNotFound},
    ErrorCase{"Corruption", Status::Corruption, &Status::IsCorruption},
    ErrorCase{"InvalidArgument", Status::InvalidArgument,
              &Status::IsInvalidArgument},
    ErrorCase{"IOError", Status::IOError, &Status::IsIOError},
    ErrorCase{"NotSupported", Status::NotSupported, &Status::IsNotSupported},
    ErrorCase{"ResourceExhausted", Status::ResourceExhausted,
              &Status::IsResourceExhausted},
};

static_assert(std::is_nothrow_default_constructible_v<Status>);
static_assert(std::is_nothrow_move_constructible_v<Status>);
static_assert(std::is_nothrow_move_assignable_v<Status>);
static_assert(noexcept(Status::ResourceExhausted()));

template <typename T, typename = void>
constexpr bool kCanBorrowMessage = false;

template <typename T>
constexpr bool
    kCanBorrowMessage<T, std::void_t<decltype(std::declval<T>().message())>> =
        true;

static_assert(kCanBorrowMessage<Status&>);
static_assert(kCanBorrowMessage<const Status&>);
static_assert(!kCanBorrowMessage<Status&&>);
static_assert(!kCanBorrowMessage<const Status&&>);

TEST(StatusTest, DefaultAndExplicitSuccess) {
  for (const Status& status : {Status(), Status::OK()}) {
    EXPECT_TRUE(status.ok());
    EXPECT_TRUE(status.message().empty());
    EXPECT_EQ(status.ToString(), "OK");
    for (const auto& error : kErrors) {
      EXPECT_FALSE((status.*error.is_category)());
    }
  }
}

TEST(StatusTest, EveryErrorHasDistinctClassificationAndFormatting) {
  for (const auto& error : kErrors) {
    SCOPED_TRACE(error.name);
    const Status blank = error.make({});
    const Status detailed = error.make("diagnostic");
    EXPECT_FALSE(blank.ok());
    EXPECT_FALSE(detailed.ok());
    EXPECT_TRUE(blank.message().empty());
    EXPECT_EQ(blank.ToString(), error.name);
    EXPECT_EQ(detailed.message(), "diagnostic");
    EXPECT_EQ(detailed.ToString(), std::string(error.name) + ": diagnostic");
    for (const auto& category : kErrors) {
      EXPECT_EQ((detailed.*category.is_category)(), &category == &error);
    }
  }
  const Status resource_exhausted = Status::ResourceExhausted();
  EXPECT_TRUE(resource_exhausted.IsResourceExhausted());
  EXPECT_TRUE(resource_exhausted.message().empty());
  EXPECT_EQ(Status::IOError("sync").ToString(), "IOError: sync");
}

TEST(StatusTest, OwnsAndCopiesDiagnosticBytes) {
  std::string temporary(256, 'x');
  temporary[12] = '\0';
  const std::string expected = temporary;
  Status original = Status::Corruption(temporary);
  temporary.assign("overwritten");
  const Status copied(original);
  Status assigned = Status::NotFound("old");
  assigned = original;
  const auto& same = assigned;
  assigned = same;
  original = Status::OK();

  EXPECT_TRUE(copied.IsCorruption());
  EXPECT_TRUE(assigned.IsCorruption());
  EXPECT_EQ(copied.message(), expected);
  EXPECT_EQ(assigned.ToString(), "Corruption: " + expected);
}

TEST(StatusTest, MoveResetsSourceToReusableSuccess) {
  Status source = Status::IOError(std::string(192, 'x'));
  Status moved(std::move(source));
  EXPECT_TRUE(moved.IsIOError());
  EXPECT_EQ(moved.message(), std::string(192, 'x'));
  EXPECT_TRUE(source.ok());
  EXPECT_TRUE(source.message().empty());

  source = Status::NotSupported("feature");
  moved = std::move(source);
  EXPECT_TRUE(moved.IsNotSupported());
  EXPECT_EQ(moved.message(), "feature");
  EXPECT_EQ(source.ToString(), "OK");

  auto& same = moved;
  moved = std::move(same);
  EXPECT_EQ(moved.ToString(), "NotSupported: feature");
  moved = Status::OK();
  EXPECT_EQ(moved.ToString(), "OK");
}

}  // namespace
}  // namespace lsmkv
