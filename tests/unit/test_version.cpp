/**
 * @file
 *
 * The version the library reports.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <gtest/gtest.h>

#include <ghoti.io/layout-inline/layout-inline.h>

#include <string>

TEST(Version, LinkedLibraryMatchesTheHeaders) {
  EXPECT_STREQ(glayinline_version_string(), GLAYINLINE_VERSION_STRING);
  EXPECT_EQ(glayinline_version_number(), GLAYINLINE_VERSION_NUMBER);
}

TEST(Version, NumberPacksOneBytePerComponent) {
  EXPECT_EQ(GLAYINLINE_MAKE_VERSION(1, 2, 3), 0x010203u);
  EXPECT_EQ(glayinline_version_number(),
      GLAYINLINE_MAKE_VERSION(GLAYINLINE_VERSION_MAJOR,
          GLAYINLINE_VERSION_MINOR, GLAYINLINE_VERSION_PATCH));
}

TEST(Version, StringBeginsWithTheNumericComponents) {
  const std::string numbers = std::to_string(GLAYINLINE_VERSION_MAJOR) + "." +
      std::to_string(GLAYINLINE_VERSION_MINOR) + "." +
      std::to_string(GLAYINLINE_VERSION_PATCH);
  EXPECT_EQ(std::string(glayinline_version_string()).rfind(numbers, 0), 0u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
