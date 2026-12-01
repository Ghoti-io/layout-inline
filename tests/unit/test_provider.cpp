/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Layout Inline.
 *
 * Ghoti.io Layout Inline is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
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
 * A paragraph that draws on font's fallback through a ::GFNT_FontProvider: the provider font's
 * provider.h answers from a scanned set fills in a character the span's own faces lack.
 */

#include "test_helpers.h"
#include "font_tree.h"
#include "sixty_fourths.h"

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/provider.h>
#include <ghoti.io/layout-inline/layout.h>

#include <gtest/gtest.h>

namespace {

/** A face mapping the given characters (each its own range), labelled. */
Spec face(const char * family, const char * label, std::vector<uint32_t> chars) {
  Spec s;
  s.family = family;
  s.label = label;
  s.maps.clear();
  for (uint32_t c : chars) {
    s.maps.push_back({c, c});
  }
  return s;
}

struct Fallback {
  GFNT_FontFallback * f = nullptr;
  ~Fallback() { gfnt_fontfallback_free(f); }
  GFNT_Result make(const GFNT_FontSet * set) {
    return gfnt_fontfallback_create(set, nullptr, nullptr, &f, nullptr);
  }
};

}  // namespace

TEST(FallbackProvider, ParagraphLayoutDrawsACharacterTheSpansFacesLackWithTheSetsFace) {
  Fonts fonts;
  fonts.add(face("Primary", "primary", {'A'}));
  fonts.add(face("Backup", "backup", {'B'}));
  const GFNT_FontSet * set = fonts.scan();
  Fallback fb;
  ASSERT_EQ(fb.make(set), GFNT_OK);
  // The span's own face: the set's "Primary", opened by the caller.
  const GFNT_FontRecord * prim = nullptr;
  for (size_t i = 0; i < gfnt_fontset_count(set); ++i) {
    if (std::string(gfnt_fontset_at(set, i)->family) == "Primary") {
      prim = gfnt_fontset_at(set, i);
    }
  }
  ASSERT_NE(prim, nullptr);
  GFNT_Blob * blob = nullptr;
  GFNT_Face * primary = nullptr;
  ASSERT_EQ(gfnt_blob_create_file(prim->path, nullptr, nullptr, &blob, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_load(blob, prim->index, nullptr, nullptr, &primary, nullptr), GFNT_OK);

  GLAYINLINE_ParagraphOptions options{};
  options.font_provider = gfnt_fontfallback_provider(fb.f);
  const GFNT_Face * faces[1] = {primary};
  const std::string text = "AB";
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 16 * 64;
  GLAYINLINE_Paragraph * paragraph = nullptr;
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &options, nullptr,
                &paragraph, nullptr), GLAYINLINE_OK);
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr),
      GLAYINLINE_OK);
  bool backup_run = false;
  for (size_t i = 0; i < layout.lines[0].run_count; ++i) {
    const GLAYINLINE_LineRun & run = layout.lines[0].runs[i];
    if (run.fallback) {
      backup_run = true;
      EXPECT_NE(run.face, primary);
      EXPECT_EQ(run.start, 1u);
      EXPECT_NE(run.glyphs[0].glyph, 0u) << "drawn with a face that maps B";
    }
  }
  EXPECT_TRUE(backup_run);
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(paragraph);
  gfnt_face_free(primary);
  gfnt_blob_destroy(blob);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
