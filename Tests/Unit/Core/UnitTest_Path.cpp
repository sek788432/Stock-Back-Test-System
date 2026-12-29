#include "Bte/Core/Path.h"

#include <gtest/gtest.h>

#include <filesystem>

namespace {

TEST(PathTest, encodesEmptyAndAsciiNativePaths) {
  EXPECT_TRUE(bte::core::pathUtf8({}).empty());
  EXPECT_EQ(bte::core::pathUtf8(std::filesystem::path{"Space Name"}),
            "Space Name");
}

TEST(PathTest, encodesNonAsciiNativePathsAsUtf8) {
  const auto path = std::filesystem::path{u"\u6e2c\u8a66"};
  EXPECT_EQ(bte::core::pathUtf8(path), "\xe6\xb8\xac\xe8\xa9\xa6");
}

} // namespace
