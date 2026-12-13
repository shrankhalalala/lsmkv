#include "lsmkv/slice.h"

#include <gtest/gtest.h>

#include <array>
#include <string>
#include <string_view>
#include <type_traits>

namespace lsmkv {
namespace {

static_assert(std::is_constructible_v<Slice, const std::string&>);
static_assert(std::is_constructible_v<Slice, std::string_view>);
static_assert(!std::is_constructible_v<Slice, std::string&&>);
static_assert(!std::is_constructible_v<Slice, const std::string&&>);

TEST(SliceTest, EmptyViewsAreInterchangeable) {
  Slice default_slice;
  const std::string empty_string;
  const Slice empty_view(std::string_view{});
  EXPECT_EQ(default_slice.data(), nullptr);
  EXPECT_EQ(default_slice.size(), 0U);
  EXPECT_TRUE(default_slice.empty());
  EXPECT_EQ(default_slice, Slice(nullptr, 0));
  EXPECT_EQ(default_slice, Slice(empty_string));
  EXPECT_EQ(default_slice, empty_view);
  EXPECT_EQ(default_slice, Slice(""));
  default_slice.remove_prefix(0);
  EXPECT_TRUE(default_slice.ToString().empty());
  EXPECT_LT(default_slice.compare(Slice("x")), 0);
  EXPECT_GT(Slice("x").compare(default_slice), 0);
}

TEST(SliceTest, ConstructsFromStringAndStringView) {
  const std::string input = "ascii";
  const Slice from_string(input);
  const Slice from_view(std::string_view(input.data() + 1, 3));
  EXPECT_EQ(from_string.data(), input.data());
  EXPECT_EQ(from_string.size(), 5U);
  EXPECT_EQ(from_string[2], 'c');
  EXPECT_EQ(from_string, Slice("ascii"));
  EXPECT_EQ(from_view, Slice("sci"));
}

TEST(SliceTest, PreservesEmbeddedNullsAndHighBytes) {
  const std::string bytes("\x7f\0\x80\xff", 4);
  const Slice binary(bytes.data(), bytes.size());
  ASSERT_EQ(binary.size(), 4U);
  EXPECT_EQ(binary[1], 0U);
  EXPECT_EQ(binary[2], 128U);
  EXPECT_EQ(binary[3], 255U);
  EXPECT_EQ(binary.ToString(), bytes);
  EXPECT_EQ(binary, Slice(std::string_view(bytes)));
  EXPECT_NE(binary, Slice(bytes.c_str()));
}

TEST(SliceTest, ComparesUnsignedBytesLexicographically) {
  const std::array ordered{Slice(),         Slice("\0", 1), Slice("a"),
                           Slice("a\0", 2), Slice("ab"),    Slice("b"),
                           Slice("\x7f"),   Slice("\x80"),  Slice("\xff")};
  for (std::size_t left = 0; left < ordered.size(); ++left) {
    for (std::size_t right = 0; right < ordered.size(); ++right) {
      SCOPED_TRACE(left);
      SCOPED_TRACE(right);
      if (left < right) {
        EXPECT_LT(ordered[left].compare(ordered[right]), 0);
        EXPECT_GT(ordered[right].compare(ordered[left]), 0);
      }
      EXPECT_EQ(ordered[left] == ordered[right], left == right);
      EXPECT_EQ(ordered[left] != ordered[right], left != right);
    }
  }
}

TEST(SliceTest, PrefixRemovalRebindsOnlyTheView) {
  std::string bytes("a\0b", 3);
  Slice view(bytes);
  view.remove_prefix(0);
  EXPECT_EQ(view.data(), bytes.data());
  view.remove_prefix(1);
  EXPECT_EQ(view.data(), bytes.data() + 1);
  EXPECT_EQ(view, Slice("\0b", 2));
  view.remove_prefix(view.size());
  EXPECT_EQ(view.data(), bytes.data() + bytes.size());
  EXPECT_TRUE(view.empty());
  EXPECT_EQ(view, Slice());
  EXPECT_EQ(bytes, std::string("a\0b", 3));
}

TEST(SliceTest, BorrowsStableStorageAndCopiesOnlyOnConversion) {
  char bytes[] = {'a', 'b'};
  const Slice view(bytes, sizeof(bytes));
  const std::string copy = view.ToString();
  bytes[0] = 'z';
  EXPECT_EQ(view.ToString(), "zb");
  EXPECT_EQ(copy, "ab");
}

}  // namespace
}  // namespace lsmkv
