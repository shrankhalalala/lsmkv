#include <gtest/gtest.h>

TEST(BuildSmokeTest, CompilesWithCpp17) { EXPECT_EQ(__cplusplus, 201703L); }
