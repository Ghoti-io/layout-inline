/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Layout Inline.
 *
 * Ghoti.io Layout Inline is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version 3
 * as published by the Free Software Foundation.
 *
 * Ghoti.io Layout Inline is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The first-letter text of css-pseudo-4 ("Finding the First Letter"): the pattern, the white space of each value of
 * `white-space-collapse`, and what waits for a text after.
 */

#include <ghoti.io/layout-inline/layout.h>

#include <gtest/gtest.h>

#include <string>

namespace {

using Ws = GLAYINLINE_WhiteSpaceCollapse;
constexpr Ws kCollapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
constexpr Ws kDiscard = GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD;
constexpr Ws kPreserve = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
constexpr Ws kBreaks = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
constexpr Ws kSpaces = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES;
constexpr Ws kBreakSpaces = GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES;

// "before[text]" for the first-letter text, "before(text" for punctuation that waits, "blank" or "none".
std::string find(const std::string & s, Ws ws = kCollapse, bool after = false, bool dutch = false) {
  size_t start = 99, end = 99;
  const GLAYINLINE_FirstLetter found = glayinline_first_letter(s.data(), s.size(), ws, after, dutch, &start, &end);
  if (found == GLAYINLINE_FIRST_LETTER_BLANK || found == GLAYINLINE_FIRST_LETTER_NONE) {
    EXPECT_EQ(start, 0u);
    EXPECT_EQ(end, 0u);
    return found == GLAYINLINE_FIRST_LETTER_BLANK ? "blank" : "none";
  }
  EXPECT_LT(start, end);
  EXPECT_LE(end, s.size());
  if (found == GLAYINLINE_FIRST_LETTER_PUNCTUATION) {
    EXPECT_EQ(end, s.size());
    return s.substr(0, start) + "(" + s.substr(start);
  }
  return s.substr(0, start) + "[" + s.substr(start, end - start) + "]";
}

} // namespace

TEST(FirstLetter, PunctuationAndSpaces) {
  const struct {
    const char * text;
    const char * found;
  } cases[] = {
      {"XY", "[X]"},
      {"1.X", "[1.]"},
      {"$X", "[$]"},
      // After the letter: punctuation of any script, but opening punctuation and dashes.
      {"X\u00BB YY", "[X\u00BB]"},
      {"X\u00AB YY", "[X\u00AB]"},
      {"X\u3002YY", "[X\u3002]"},
      {"X\u203FYY", "[X\u203F]"},
      {"X\u00BB\uFF08YY", "[X\u00BB]"},
      {"X(YY", "[X]"},
      {"X\u2014YY", "[X]"},
      // A typographic space between, where punctuation follows it; not a word separator, U+3000 or a line feed.
      {"X\u2003.YY", "[X\u2003.]"},
      {"X\u2003YY", "[X]"},
      {"X .YY", "[X]"},
      {"X\u00A0.YY", "[X]"},
      {"X\u3000.YY", "[X]"},
      {"X\n.YY", "[X]"},
      // Before the letter: any punctuation, and any space among it but U+3000.
      {"\u2014XY", "[\u2014X]"},
      {"\u201C\u2003XY", "[\u201C\u2003X]"},
      {"\u201C\u00A0XY", "[\u201C\u00A0X]"},
      {"\u201C\n\tXY", "[\u201C\n\tX]"},
      {"\u201C\r\nXY", "[\u201C\r\nX]"},
      {"\u201C\u3000XY", "none"},
      // Spaces before any punctuation, but for U+3000 and what collapses away.
      {"\u3000XY", "\u3000[X]"},
      {"\u3000\u00A0XY", "\u3000[\u00A0X]"},
      {"\u00A0\u3000XY", "\u00A0\u3000[X]"},
      {" \r\n\t\u00A0XY", " \r\n\t[\u00A0X]"},
      {"\u00A0 X.Y", "[\u00A0 X.]"},
      {"\u2003(\u00A0X)Y", "[\u2003(\u00A0X)]"},
      // A unit is a grapheme cluster, classed by its first character.
      {"e\u0301.Y", "[e\u0301.]"},
      {"X.\u0301Y", "[X.\u0301]"},
      {"\u0301XY", "none"},
      {"\u200BXY", "none"},
      // Nothing to find yet.
      {"", "blank"},
      {" \n\t", "blank"},
      {"\u00A0", "blank"},
      {" (\u00A0", " ((\u00A0"},
      {"((", "((("},
  };
  for (const auto & k : cases) {
    EXPECT_EQ(find(k.text), k.found) << k.text;
    EXPECT_EQ(find(k.text, kDiscard), k.found) << k.text;
  }
}

TEST(FirstLetter, WhiteSpaceThatIsKept) {
  const struct {
    const char * text;
    const char * preserve; // and break-spaces
    const char * breaks;
    const char * spaces;
  } cases[] = {
      {"  XY", "[  X]", "  [X]", "[  X]"},
      {"\tXY", "[\tX]", "\t[X]", "[\tX]"},
      {"\rXY", "[\rX]", "\r[X]", "[\rX]"},
      // A segment break that is kept ends the line without a letter, after a carriage return too.
      {" \nXY", "none", "none", "[ \nX]"},
      {"\r\nXY", "none", "none", "[\r\nX]"},
      {"\u00A0\nXY", "none", "none", "[\u00A0\nX]"},
      {"(\nXY", "none", "none", "[(\nX]"},
      // A tab that is kept is no space after punctuation; one that is made a space is.
      {"(\tXY", "none", "[(\tX]", "[(\tX]"},
      {"( XY", "[( X]", "[( X]", "[( X]"},
      {"\n", "none", "none", "blank"},
      {"X\t.Y", "[X]", "[X]", "[X]"},
  };
  for (const auto & k : cases) {
    EXPECT_EQ(find(k.text, kPreserve), k.preserve) << k.text;
    EXPECT_EQ(find(k.text, kBreakSpaces), k.preserve) << k.text;
    EXPECT_EQ(find(k.text, kBreaks), k.breaks) << k.text;
    EXPECT_EQ(find(k.text, kSpaces), k.spaces) << k.text;
  }
}

TEST(FirstLetter, AfterPunctuationThatWaits) {
  EXPECT_EQ(find("X.Y", kCollapse, true), "[X.]");
  EXPECT_EQ(find(" X", kCollapse, true), "[ X]");
  EXPECT_EQ(find(".", kCollapse, true), "(.");
  EXPECT_EQ(find(" ", kCollapse, true), "( ");
  EXPECT_EQ(find("\u3000X", kCollapse, true), "none");
  EXPECT_EQ(find("\nX", kPreserve, true), "none");
}

TEST(FirstLetter, DutchIj) {
  const struct {
    const char * text;
    const char * found;
  } cases[] = {
      {"IJs", "[IJ]"},
      {"ij. X", "[ij.]"},
      {"(IJ)s", "[(IJ)]"},
      {"\u00EDj\u0301s", "[\u00EDj\u0301]"},
      {"\u00CDJ\u0301S", "[\u00CDJ\u0301]"},
      {"Ijs", "[I]"},
      {"iJs", "[i]"},
      {"Is", "[I]"},
      {"I", "[I]"},
  };
  for (const auto & k : cases) {
    EXPECT_EQ(find(k.text, kCollapse, false, true), k.found) << k.text;
  }
  EXPECT_EQ(find("IJs"), "[I]");
}

TEST(FirstLetter, IllFormedTextAndNoText) {
  size_t start = 9, end = 9;
  EXPECT_EQ(glayinline_first_letter(nullptr, 0, kCollapse, false, false, &start, &end), GLAYINLINE_FIRST_LETTER_BLANK);
  EXPECT_EQ(start + end, 0u);
  EXPECT_EQ(find("\xC3"), "none");
  EXPECT_EQ(find("(\xE2\x80"), "none");
  EXPECT_EQ(find("X\xFF."), "[X]");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
