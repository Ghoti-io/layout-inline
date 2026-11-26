/**
 * @file
 *
 * Result strings.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <gtest/gtest.h>

#include <ghoti.io/layout-inline/layout-inline.h>

#include <set>
#include <string>

TEST(ResultString, EveryResultHasItsOwnDescription) {
  std::set<std::string> seen;
  const std::string unknown = glayinline_result_string(GLAYINLINE_RESULT_COUNT);
  for (int i = GLAYINLINE_OK; i < GLAYINLINE_RESULT_COUNT; i++) {
    const char * text = glayinline_result_string((GLAYINLINE_Result)i);
    ASSERT_NE(text, nullptr) << i;
    EXPECT_STRNE(text, "") << i;
    EXPECT_NE(text, unknown) << i;
    EXPECT_TRUE(seen.insert(text).second) << i << " repeats " << text;
  }
}

TEST(ResultString, ValuesOutsideTheEnumAreDescribedAsUnknown) {
  EXPECT_STREQ(
      glayinline_result_string(GLAYINLINE_RESULT_COUNT), "Unknown error");
  EXPECT_STREQ(glayinline_result_string(
                   (GLAYINLINE_Result)(GLAYINLINE_RESULT_COUNT + 1)),
      "Unknown error");
}

TEST(ResultString, SuccessIsZero) {
  EXPECT_EQ(GLAYINLINE_OK, 0);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
