#include "../fuzz/temp_directory.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <type_traits>

namespace lsmkv::test {
namespace {

TEST(TempDirectoryTest, CleanupIsIdempotentAndOnlyRemovesOwnedFiles) {
  static_assert(std::is_nothrow_destructible_v<TempDirectory>);
  static_assert(!std::is_copy_constructible_v<TempDirectory>);
  static_assert(!std::is_move_constructible_v<TempDirectory>);

  TempDirectory fixture;
  TempDirectory sibling;
  const auto marker = fixture.path() + "/database";
  {
    std::ofstream file(marker);
    ASSERT_TRUE(file.good());
    file << "fixture bytes";
    file.close();
    ASSERT_TRUE(file.good());
  }

  EXPECT_TRUE(std::filesystem::exists(marker));
  EXPECT_FALSE(fixture.Cleanup());
  EXPECT_FALSE(std::filesystem::exists(fixture.path()));
  EXPECT_TRUE(std::filesystem::is_directory(sibling.path()));
  EXPECT_FALSE(fixture.Cleanup());
}

TEST(TempDirectoryTest, PreservedFixtureSurvivesScopeExit) {
  std::string owned_path;
  {
    TempDirectory fixture;
    owned_path = fixture.path();
    fixture.Preserve();
    EXPECT_FALSE(fixture.Cleanup());
    EXPECT_TRUE(std::filesystem::is_directory(owned_path));
  }
  EXPECT_TRUE(std::filesystem::is_directory(owned_path));
  std::error_code error;
  EXPECT_EQ(std::filesystem::remove_all(owned_path, error), 1U);
  EXPECT_FALSE(error);
}

}  // namespace
}  // namespace lsmkv::test
