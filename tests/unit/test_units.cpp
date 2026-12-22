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
 * The public unit (documentation/design.md section 3): lengths in the caller's own unit, as doubles, laid
 * out at a scale of the paragraph's own. What a caller can rely on: a width that comes out, given back,
 * breaks nowhere new, at any size; a line that fits exactly fits at any scale of the same text; a tiny
 * span does not cost the paragraph its range; a long line is not refused; nothing that is not a length
 * gets in.
 */

#include "test_helpers.h"
#include "sfnt_builder.h"

#include <ghoti.io/font/blob.h>
#include <ghoti.io/layout-inline/layout.h>

#include "../../src/layout/engine.h"
extern "C" {
#include "../../src/layout/layout_internal.h"
}

#include <gtest/gtest.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace {

/** A font of @p upem units per em mapping A to F with awkward advances, and the space. */
struct Font {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;

  explicit Font(uint16_t upem) {
    const std::vector<uint32_t> chars = {'A', 'B', 'C', 'D', 'E', 'F', ' '};
    // Advances in thousandths of an em, scaled to upem: nothing here is a round fraction of the em.
    const int thousandths[] = {437, 512, 633, 371, 589, 466, 251};
    std::vector<glayinlinetest::Segment4> segments;
    std::vector<std::pair<uint32_t, uint16_t>> order;
    for (size_t i = 0; i < chars.size(); ++i) {
      order.push_back({chars[i], static_cast<uint16_t>(i + 1)});
    }
    std::sort(order.begin(), order.end());
    for (const auto & o : order) {
      segments.push_back({static_cast<uint16_t>(o.first), static_cast<uint16_t>(o.first),
          static_cast<int16_t>(o.second - o.first), {}});
    }
    segments.push_back({0xFFFF, 0xFFFF, 1, {}});
    const uint16_t glyphs = static_cast<uint16_t>(chars.size() + 1);
    std::vector<std::pair<uint16_t, int16_t>> metrics(glyphs, {static_cast<uint16_t>(upem / 2), 0});
    for (size_t i = 0; i < chars.size(); ++i) {
      metrics[i + 1].first = static_cast<uint16_t>(thousandths[i] * upem / 1000);
    }
    std::vector<glayinlinetest::Table> tables = {
        {GFNT_TAG('h', 'e', 'a', 'd'), glayinlinetest::build_head(upem, 0)},
        {GFNT_TAG('h', 'h', 'e', 'a'),
            glayinlinetest::build_hhea(static_cast<int16_t>(upem * 4 / 5), static_cast<int16_t>(-(upem / 5)), 0, glyphs)},
        {GFNT_TAG('h', 'm', 't', 'x'), glayinlinetest::build_hmtx(metrics)},
        {GFNT_TAG('m', 'a', 'x', 'p'), glayinlinetest::build_maxp(glyphs)},
        {GFNT_TAG('c', 'm', 'a', 'p'),
            glayinlinetest::build_cmap({{3, 1, glayinlinetest::build_cmap_format4(segments)}})},
    };
    bytes = glayinlinetest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, tables);
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr, nullptr, &blob,
                  nullptr), GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

const char kText[] = "ABC DEF ACE BAD FED CAB DAB BED FAD ACE CAFE BEAD DEAF FACE";

/** A paragraph of @p text in one or more spans, and its layout. */
struct Para {
  const GFNT_Face * faces[1] = {nullptr};
  std::vector<GLAYINLINE_TextSpan> spans;
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};
  GLAYINLINE_Result created = GLAYINLINE_ERR_INTERNAL;

  Para(const Font & font, const std::string & text, double size) {
    faces[0] = font.face;
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = size;
    spans.push_back(span);
    created = glayinline_paragraph_create(text.data(), text.size(), spans.data(), spans.size(), nullptr, nullptr,
        &p, nullptr);
  }
  Para(const Font & font, const std::string & text, std::vector<std::pair<size_t, double>> runs) {
    faces[0] = font.face;
    for (const auto & r : runs) {
      GLAYINLINE_TextSpan span{};
      span.length = r.first;
      span.style.faces = faces;
      span.style.face_count = 1;
      span.style.size = r.second;
      spans.push_back(span);
    }
    created = glayinline_paragraph_create(text.data(), text.size(), spans.data(), spans.size(), nullptr, nullptr,
        &p, nullptr);
  }
  ~Para() {
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
  GLAYINLINE_Result lay(double width) {
    glayinline_layout_free(&layout);
    return glayinline_paragraph_layout(p, width, &layout, nullptr);
  }
  std::vector<size_t> starts() const {
    std::vector<size_t> out;
    for (size_t i = 0; i < layout.line_count; i++) {
      out.push_back(layout.lines[i].start);
    }
    return out;
  }
  double widest() const {
    double w = 0;
    for (size_t i = 0; i < layout.line_count; i++) {
      w = layout.lines[i].extent > w ? layout.lines[i].extent : w;
    }
    return w;
  }
};

}  // namespace

TEST(Units, AWidthThatComesOutBreaksNowhereNewGivenBack) {
  for (uint16_t upem : {1000, 2048}) {
    Font font(upem);
    for (double size : {0.3, 13.37, 1e-3, 1e5}) {
      Para para(font, kText, size);
      ASSERT_EQ(para.created, GLAYINLINE_OK) << upem << " " << size;
      // The max-content width, given back, is one line.
      double max = 0;
      ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
      ASSERT_EQ(para.lay(max), GLAYINLINE_OK);
      EXPECT_EQ(para.layout.line_count, 1u) << upem << " " << size;
      EXPECT_EQ(para.layout.lines[0].extent, max) << upem << " " << size;
      // A wrapped layout's widest line, given back, breaks in the same places.
      ASSERT_EQ(para.lay(size * 9.3), GLAYINLINE_OK);
      ASSERT_GT(para.layout.line_count, 2u) << upem << " " << size;
      const std::vector<size_t> breaks = para.starts();
      const double widest = para.widest();
      ASSERT_EQ(para.lay(widest), GLAYINLINE_OK);
      EXPECT_EQ(para.starts(), breaks) << upem << " " << size;
      // And each line's own width, given back, holds that line.
      for (size_t i = 0; i < para.layout.line_count; i++) {
        const std::string line(kText + para.layout.lines[i].start, kText + para.layout.lines[i].end);
        std::string trimmed = line;
        while (!trimmed.empty() && trimmed.back() == ' ') {
          trimmed.pop_back();
        }
        Para one(font, trimmed, size);
        ASSERT_EQ(one.created, GLAYINLINE_OK);
        ASSERT_EQ(one.lay(para.layout.lines[i].extent), GLAYINLINE_OK);
        EXPECT_EQ(one.layout.line_count, 1u) << upem << " " << size << " line " << i;
      }
    }
  }
}

TEST(Units, ALineThatFitsExactlyFitsAtEveryScale) {
  // "ABC DEF" laid out in exactly the sum of its advances is one line, and in one step of the grid less it
  // is two, at every size and for both units per em: at 2048, a scale with the em at 1024 26.6 units would
  // halve the odd advances and round them.
  for (uint16_t upem : {1000, 2048}) {
  Font font(upem);
  for (double size : {0.3, 1.0, 13.37, 16.0, 1e-3, 1e5}) {
    Para para(font, "ABC DEF", size);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    // The advances in font units, as the font has them (2048's are the thousandths scaled and truncated).
    double units = 0;
    for (int t : {437, 512, 633, 251, 371, 589, 466}) {
      units += t * upem / 1000;
    }
    const double exact = units / upem * size;
    ASSERT_EQ(para.lay(exact), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.line_count, 1u) << size;
    ASSERT_EQ(para.lay(exact - glayinline_paragraph_resolution(para.p)), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.line_count, 2u) << size;
  }
  }
}

TEST(Units, TheSameTextAtAnotherScaleBreaksTheSameAndScales) {
  Font font(2048);
  Para small(font, kText, 16.0);
  Para large(font, kText, 16.0 * 3.7);
  ASSERT_EQ(small.lay(150.0), GLAYINLINE_OK);
  ASSERT_EQ(large.lay(150.0 * 3.7), GLAYINLINE_OK);
  EXPECT_EQ(small.starts(), large.starts());
  ASSERT_EQ(small.layout.line_count, large.layout.line_count);
  for (size_t i = 0; i < small.layout.line_count; i++) {
    EXPECT_NEAR(large.layout.lines[i].extent, small.layout.lines[i].extent * 3.7,
        glayinline_paragraph_resolution(large.p) * 4) << i;
  }
}

TEST(Units, ATinySpanAmongLargerTextCostsNothingButItsOwnAdvance) {
  // 0.001 beside 16: the scale is bounded by the largest em, so the tiny span rounds on the paragraph's grid
  // rather than shrinking its range; the breaks are those of the text without it.
  // The text is long enough that a scale putting the tiny span's em at 16 px would not hold it.
  Font font(1000);
  std::string text;
  for (int i = 0; i < 40; i++) {
    text += i ? " " : "";
    text += kText;
  }
  const std::string with = text + "A";
  Para tiny(font, with, {{text.size(), 16.0}, {1, 0.001}});
  Para plain(font, text, 16.0);
  ASSERT_EQ(tiny.created, GLAYINLINE_OK);
  ASSERT_EQ(tiny.lay(150.0), GLAYINLINE_OK);
  ASSERT_EQ(plain.lay(150.0), GLAYINLINE_OK);
  EXPECT_EQ(tiny.starts(), plain.starts());
  double max_tiny = 0, max_plain = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(tiny.p, &max_tiny), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(plain.p, &max_plain), GLAYINLINE_OK);
  EXPECT_NEAR(max_tiny, max_plain, 0.437 * 0.001 + glayinline_paragraph_resolution(tiny.p));
}

TEST(Units, ALongUnwrappedLineIsNotRefused) {
  // 140,000 characters on one line at 16 px: about 1.04 million px, twice what 26.6 holds at an internal
  // em of 1024 px (2^31 / 64 / 1024 = 32,768 ems, 524,288 px at 16 px).
  Font font(2048);
  std::string text;
  for (int i = 0; i < 20000; i++) {
    text += "ABC DEF";
  }
  Para para(font, text, 16.0);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  double max = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  EXPECT_GT(max, 1e6);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 1u);
}

TEST(Units, NothingThatIsNotALengthGetsIn) {
  Font font(1000);
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  for (double size : {nan, inf, -inf, -1.0}) {   // a size of 0 is valid: it draws nothing
    Para para(font, "ABC", size);
    EXPECT_EQ(para.created, GLAYINLINE_ERR_INVALID) << size;
    EXPECT_EQ(para.p, nullptr);
  }
  Para para(font, "ABC DEF", 16.0);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  for (double width : {nan, -inf, -1.0}) {
    EXPECT_EQ(para.lay(width), GLAYINLINE_ERR_INVALID) << width;
  }
  EXPECT_EQ(para.lay(1e300), GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.lay(0.0), GLAYINLINE_OK);
  // A spacing that is not a number, an infinite one, and a negative tab width.
  GLAYINLINE_TextSpan span{};
  const GFNT_Face * faces[] = {font.face};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 16.0;
  span.style.letter_spacing = nan;
  GLAYINLINE_Paragraph * p = nullptr;
  EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID);
  span.style.letter_spacing = 0;
  span.style.word_spacing = inf;
  EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID);
  span.style.word_spacing = 0;
  GLAYINLINE_ParagraphOptions o{};
  o.tab_width = -1;
  EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, &o, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(p, nullptr);
}

TEST(Units, HalfLeadingRoundsToWholeCssPixelsWhateverTheInternalScale) {
  // 16 px text in a 19 px line: 3 px of leading, half of it 1.5, rounded down to 1 CSS pixel as
  // Chromium does, so the baseline is 0.8 em + 1 px below the line's top. The internal em here is 2000
  // 26.6 units (upem 1000 doubled to reach 16 px), so "whole pixels" of the engine's own would be 1.024 CSS
  // pixels; and with the caller's unit a quarter pixel the answer must be the same 1 px, in quarters.
  Font font(1000);
  for (double unit : {1.0, 0.25, 1.0 / 64}) {
    const GFNT_Face * faces[1] = {font.face};
    GLAYINLINE_TextSpan span{};
    span.length = 7;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = 16.0 / unit;
    span.style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
    span.style.line_height.value = 19.0 / unit;
    GLAYINLINE_ParagraphOptions options{};
    options.css_px_per_unit = unit;
    GLAYINLINE_Paragraph * p = nullptr;
    ASSERT_EQ(glayinline_paragraph_create("ABC DEF", 7, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.line_count, 1u);
    EXPECT_NEAR((layout.lines[0].baseline - layout.lines[0].box.y) * unit, 12.8 + 1.0,
        glayinline_paragraph_resolution(p) * unit) << unit;
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
}

TEST(Units, HalfLeadingRoundsToWholeDevicePixelsAtTheDisplaysRatio) {
  // 13 px text in a 30 px line: 17 px of leading minus the 13 px of the font is 8.5 px a side. At a ratio of 1 it is
  // rounded down to 8 CSS pixels; at 2 a device pixel is half a CSS pixel and the 8.5 stands; at 1.25 a step is
  // 0.8 px and 8.5 is 10 steps and a bit, so 8.0; and at 1.5 a step is 2/3 px, 12 steps, 8.0.
  struct Row { double ratio; double half; };
  const Row rows[] = {{0, 8.0}, {1, 8.0}, {2, 8.5}, {1.25, 8.0}, {1.5, 8.0}, {4, 8.5}, {3, 8.0 + 1.0 / 3}};
  Font font(1000);
  for (const Row & row : rows) {
    const GFNT_Face * faces[1] = {font.face};
    GLAYINLINE_TextSpan span{};
    span.length = 3;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = 13.0;
    span.style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
    span.style.line_height.value = 30.0;
    GLAYINLINE_ParagraphOptions options{};
    options.device_pixel_ratio = row.ratio;
    GLAYINLINE_Paragraph * p = nullptr;
    ASSERT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.line_count, 1u);
    EXPECT_NEAR(layout.lines[0].baseline - layout.lines[0].box.y, 0.8 * 13 + row.half, 0.02) << row.ratio;
    EXPECT_NEAR(layout.lines[0].box.height, 30.0, 0.02) << "the line keeps its height " << row.ratio;
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
}

/** One line of "ABC" in a face of ascent 0.8 em and descent 0.2, laid out with @p style's size, step and line height. */
struct OneLine {
  Font font{1000};
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle style{};
  GLAYINLINE_ParagraphOptions options{};
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};

  OneLine(double size, double step, double line_height = -1, double ratio = 1,
      GLAYINLINE_WritingMode mode = GLAYINLINE_WRITING_HORIZONTAL_TB) {
    style.faces = faces;
    style.face_count = 1;
    style.size = size;
    style.metrics_step = step;
    if (line_height >= 0) {
      style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, line_height};
    }
    GLAYINLINE_TextSpan span{};
    span.length = 3;
    span.style = style;
    options.device_pixel_ratio = ratio;
    options.writing_mode = mode;
    options.strut = true;
    EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    EXPECT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    EXPECT_EQ(layout.line_count, 1u);
  }
  ~OneLine() {
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
  const GLAYINLINE_Line & line() const { return layout.lines[0]; }
  double over() const { return line().baseline - line().box.y; }
};

TEST(Units, AMetricGoesToTheNearestStepAndUpFromHalfway) {
  EXPECT_EQ(glayinline_metric_on_grid(9.6, 1), 10);
  EXPECT_EQ(glayinline_metric_on_grid(2.4, 1), 2);
  EXPECT_EQ(glayinline_metric_on_grid(2.5, 1), 3);
  EXPECT_EQ(glayinline_metric_on_grid(-2.5, 1), -2);
  EXPECT_EQ(glayinline_metric_on_grid(-2.6, 1), -3);
  EXPECT_EQ(glayinline_metric_on_grid(2.4, 0.5), 2.5);
  EXPECT_EQ(glayinline_metric_on_grid(2.4, 0), 2.4);
  EXPECT_EQ(glayinline_metric_on_grid(2.4, -1), 2.4);
  EXPECT_EQ(glayinline_metric_on_grid(2.4, std::numeric_limits<double>::infinity()), 2.4);
  EXPECT_TRUE(std::isnan(glayinline_metric_on_grid(std::nan(""), 1)));
}

TEST(Units, AscentAndDescentAreExactOrOnTheStepGiven) {
  // As Chromium 156 and 159 set Ahem with these metrics by @font-face overrides, at ratios of 1 and 2.
  struct Row { double size, step, ascent, descent; };
  const Row rows[] = {{12, 0, 9.6, 2.4}, {12, 1, 10, 2}, {12.5, 1, 10, 3}, {12, 0.5, 9.5, 2.5}, {12.5, 0.5, 10, 2.5}, {1, 1, 1, 0}};
  for (const Row & row : rows) {
    OneLine l(row.size, row.step);
    const double close = glayinline_paragraph_resolution(l.p) * 1.01;
    ASSERT_EQ(l.line().run_count, 1u);
    EXPECT_NEAR(l.line().runs[0].ascent, row.ascent, close) << row.size << " " << row.step;
    EXPECT_NEAR(l.line().runs[0].descent, row.descent, close) << row.size << " " << row.step;
    EXPECT_NEAR(l.line().box.height, row.ascent + row.descent, 2 * close) << row.size << " " << row.step;
    EXPECT_NEAR(l.over(), row.ascent, close) << row.size << " " << row.step;
  }
}

/** The over half of @p leading, both in device pixels: whole 1/64 of it toward zero, then whole pixels at or below that. */
static double over_half(double leading) {
  return std::floor(std::trunc(leading * 64 / 2 + (leading < 0 ? -1e-4 : 1e-4)) / 64);
}

TEST(Units, HalfLeadingIsTheWholePixelsAtOrBelowHalfTheRestOfTheLine) {
  // Ascent and descent on whole pixels, then the over half of what the line height leaves rounded down, a negative one
  // away from zero (Chromium 156 and 159).
  struct Row { double size, line_height, ratio, over; };
  const Row rows[] = {{12.5, 20, 1, 10 + 3}, {12, 11.5, 1, 10 - 1}, {12, 12, 1, 10}, {12, 9, 1, 10 - 2}, {12, 11.5, 2, 9.5 - 0.5},
      {12, 11, 2, 9.5 - 0.5}};
  for (const Row & row : rows) {
    OneLine l(row.size, 1 / row.ratio, row.line_height, row.ratio);
    EXPECT_NEAR(l.over(), row.over, 0.01) << row.size << "/" << row.line_height << " at " << row.ratio;
    EXPECT_NEAR(l.line().box.height, row.line_height, 0.01) << "the line keeps its height";
  }
}

TEST(Units, ABoxesBaselineIsTheExactSumOfWhatIsOverIt) {
  // A raised inline box's own baseline, and that of the text in it, stand on the line's baseline less what raises the box.
  constexpr double px = 1.0 / 64;
  size_t between = 0;
  for (int i = 0; i < 20; i++) {
    const double size = (584 + 67 * i) * px, raise = 37 * px;
    SCOPED_TRACE(size);
    Font font(1000);
    const GFNT_Face * faces[1] = {font.face};
    GLAYINLINE_TextSpan spans[2]{};
    GLAYINLINE_TextSpan & span = spans[0];
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = size;
    span.style.metrics_step = 1;
    span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 50};
    spans[1] = span;
    GLAYINLINE_InlineBox box{};
    box.start = 1;
    box.end = 2;
    box.style = span.style;
    box.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
    box.style.baseline_shift_value = raise;
    GLAYINLINE_ParagraphOptions options{};
    options.device_pixel_ratio = 1;
    options.strut = true;
    options.boxes = &box;
    options.box_count = 1;
    GLAYINLINE_Paragraph * p = nullptr;
    ASSERT_EQ(glayinline_paragraph_create("AB", 2, spans, 2, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    const double steps = raise / glayinline_paragraph_resolution(p);
    between += std::fabs(steps - std::round(steps)) > 0.01;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.line_count, 1u);
    const GLAYINLINE_Line & line = layout.lines[0];
    ASSERT_EQ(line.box_count, 1u);
    ASSERT_EQ(line.run_count, 2u);
    EXPECT_EQ(line.boxes[0].baseline, line.baseline - raise);
    EXPECT_EQ(line.runs[1].glyphs[0].pen_y, line.baseline - raise);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
  EXPECT_GT(between, 0u) << "a raise that is a whole number of steps shows nothing";
}

TEST(Units, AMultipleShortByItsPrecisionStillReachesItsWholePixel) {
  // 1.3 in single precision is 1.29999995: under 200 px text it leaves 29.999995 px on each side, and that is 30.
  OneLine l(200, 1);
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style = l.style;
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_MULTIPLE, static_cast<double>(1.3f)};
  GLAYINLINE_ParagraphOptions options{};
  options.device_pixel_ratio = 1;
  options.strut = true;
  GLAYINLINE_Paragraph * p = nullptr;
  ASSERT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(layout.lines[0].baseline - layout.lines[0].box.y, 160 + 30, 1e-4);
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(p);
}

TEST(Units, ALineHeightThatIsAMultipleIsOfTheSizeAsItIsGiven) {
  for (int i = 0; i < 40; i++) {
    const double size = 9.13 + 1.03 * i;
    SCOPED_TRACE(size);
    Font font(1000);
    const GFNT_Face * faces[1] = {font.face};
    // The largest size of a paragraph is a whole number of its steps, so a larger span puts this one between two.
    GLAYINLINE_TextSpan spans[2]{};
    GLAYINLINE_TextSpan & span = spans[1];
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = size;
    span.style.metrics_step = 1;
    span.style.line_height = {GLAYINLINE_LINE_HEIGHT_MULTIPLE, 40};
    spans[0] = span;
    spans[0].style.size = 71.3;
    spans[0].style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 1};
    GLAYINLINE_ParagraphOptions options{};
    options.device_pixel_ratio = 1;
    options.strut = true;
    GLAYINLINE_Paragraph * p = nullptr;
    ASSERT_EQ(glayinline_paragraph_create("AB", 2, spans, 2, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    EXPECT_NEAR(layout.lines[0].box.height, 40 * size, 1e-6);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
}

TEST(Units, HalfLeadingIsCutToWholeSixtyFourthsBeforeItIsRoundedDown) {
  // A line 1/64 px lower than its text leaves -1/128 px over it, which a browser holds as nothing; 2/64 px less leave -1/64,
  // and that is a pixel. The same past every whole pixel below zero, and none of it above (Chromium 159 at ratios 1 and 2;
  // Firefox 162 puts the first two alike and rounds the rest its own way).
  for (const double ratio : {1.0, 2.0}) {
    for (int whole = -3; whole <= 3; whole++) {
      for (int k = -3; k <= 3; k++) {
        const double leading = 2 * whole + k / 64.0;   // in device pixels
        const double over = whole - (whole <= 0 ? k < -1 : k < 0);
        EXPECT_EQ(over_half(leading), over) << leading;
        OneLine l(20 / ratio, 1 / ratio, (20 + leading) / ratio, ratio);
        EXPECT_NEAR(l.over(), (16 + over) / ratio, 1e-9) << leading << " device px of leading at " << ratio;
      }
    }
  }
}

TEST(Units, ABaselineIsTheExactSumOfWhatIsOverIt) {
  // A line's text is on whole device pixels (ascent, descent and half-leading) and its line height and the shifts in it on
  // the caller's 1/64 px, none of which is a whole number of the engine's units at these sizes. Their sum comes out as it
  // is, to the last bit where 1/64 px holds a device pixel, so a baseline on half a device pixel is on the half: a caller
  // that rounds it once has the pixel the browsers have, and not the one before it.
  const double px = 1.0 / 64;
  size_t between = 0;
  for (const double ratio : {1.0, 1.5, 2.0}) {
    for (const GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL,
             GLAYINLINE_WRITING_VERTICAL_LR, GLAYINLINE_WRITING_SIDEWAYS_RL, GLAYINLINE_WRITING_SIDEWAYS_LR}) {
      for (int i = 0; i < 40; i++) {
        const double size = (584 + 67 * i) * px;
        const double height = (584 + 90 * i) * px;
        SCOPED_TRACE(::testing::Message() << size << "/" << height << " at " << ratio << " mode " << mode);
        const double step = 1 / ratio;
        const double ascent = glayinline_metric_on_grid(0.8 * size, step), descent = glayinline_metric_on_grid(0.2 * size, step);
        const double half = over_half((height - ascent - descent) * ratio) / ratio;
        const double raise = 37 * px;
        Font font(1000);
        const GFNT_Face * faces[1] = {font.face};
        GLAYINLINE_TextSpan spans[2]{};
        for (GLAYINLINE_TextSpan & span : spans) {
          span.length = 1;
          span.style.faces = faces;
          span.style.face_count = 1;
          span.style.size = size;
          span.style.metrics_step = step;
          span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, height};
          span.style.dominant_baseline = GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
        }
        spans[1].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
        spans[1].style.baseline_shift_value = raise;
        GLAYINLINE_ParagraphOptions options{};
        options.device_pixel_ratio = ratio;
        options.writing_mode = mode;
        options.text_orientation = GLAYINLINE_ORIENT_SIDEWAYS;
        options.dominant_baseline = GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
        options.strut = true;
        GLAYINLINE_Paragraph * p = nullptr;
        ASSERT_EQ(glayinline_paragraph_create("AB", 2, spans, 2, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
        const double steps = ascent / glayinline_paragraph_resolution(p);
        between += std::fabs(steps - std::round(steps)) > 0.01;
        GLAYINLINE_Layout layout{};
        ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
        ASSERT_EQ(layout.line_count, 1u);
        const GLAYINLINE_Line & line = layout.lines[0];
        ASSERT_EQ(line.run_count, 2u);
        const bool vertical = mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
        const bool over_far = vertical && mode != GLAYINLINE_WRITING_SIDEWAYS_LR;
        const double lo = vertical ? line.box.x : line.box.y, thick = vertical ? line.box.width : line.box.height;
        const auto over = [&](double at) { return over_far ? lo + thick - at : at - lo; };
        const double close = ratio == 1.5 ? 1e-6 : 0;   // two thirds of a pixel are no double
        EXPECT_NEAR(thick, height + raise, close);
        EXPECT_NEAR(over(line.baseline), ascent + half + raise, close);
        for (size_t k = 0; k < 2; k++) {
          const GLAYINLINE_LineRun & run = line.runs[k];
          ASSERT_EQ(run.glyph_count, 1u);
          const double up = run.span == 1 ? raise : 0;
          EXPECT_NEAR(over(vertical ? run.glyphs[0].pen_x : run.glyphs[0].pen_y), ascent + half + raise - up, close) << run.span;
          EXPECT_NEAR(run.ascent, ascent, close);
          EXPECT_NEAR(run.descent, descent, close);
        }
        glayinline_layout_free(&layout);
        glayinline_paragraph_free(p);
      }
    }
  }
  EXPECT_GT(between, 300u) << "sizes at which a device pixel is no whole number of the engine's units";
}

TEST(Units, APlaceFarDownAFlowIsStillTheExactSum) {
  // Lines whose height is no whole number of the engine's units: what each is off by adds up, and must not reach the places that
  // come out.
  struct Told {
    double height;
    size_t asked = 0, off = 0;
  };
  const size_t lines = 100;
  std::string text;
  for (size_t i = 0; i < lines; i++) {
    text += "A\n";
  }
  for (const double size : {9.171875, 17.546875, 30.0}) {
    Told told;
    told.height = size + 5 + 37 / 64.0;
    Font font(1000);
    const GFNT_Face * faces[1] = {font.face};
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = size;
    span.style.metrics_step = 1;
    span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, told.height};
    GLAYINLINE_ParagraphOptions options{};
    options.device_pixel_ratio = 1;
    GLAYINLINE_Paragraph * p = nullptr;
    ASSERT_EQ(glayinline_paragraph_create(text.data(), text.size(), &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    GLAYINLINE_FlowOptions flow{};
    flow.ctx = &told;
    flow.block_limit = HUGE_VAL;
    flow.boxes = [](void * ctx, double top, double height, GLAYINLINE_Segment * segments, size_t, size_t * count, double *) {
      Told & t = *static_cast<Told *>(ctx);
      if (height > 0) {
        t.off += t.asked < 100 && top != static_cast<double>(t.asked) * t.height;
        t.asked++;
      }
      segments[0] = {0, 100};
      *count = 1;
      return GLAYINLINE_OK;
    };
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout_boxes(p, &flow, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_GE(layout.line_count, lines);
    EXPECT_GE(told.asked, lines);
    EXPECT_EQ(told.off, 0u) << "places told at " << size;
    size_t off = 0;
    for (size_t i = 0; i < lines; i++) {
      const double top = static_cast<double>(i) * told.height;
      off += layout.lines[i].box.y != top || layout.lines[i].baseline != top + layout.lines[0].baseline;
    }
    EXPECT_EQ(off, 0u) << "lines at " << size;
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
}

TEST(Units, ALengthThatIsNoWholeSixtyFourthComesOutAsItWentIn) {
  // Places are on a binary grid, so that the difference of two is exact; one much finer than any use of a place, so that a caller
  // who counts in tenths does not see it.
  for (const double height : {40.3, 95.168, 66.4, 56.9}) {
    for (const double size : {10.0, 16.0, 20.0}) {
      Font font(1000);
      const GFNT_Face * faces[1] = {font.face};
      GLAYINLINE_TextSpan span{};
      span.length = 1;
      span.style.faces = faces;
      span.style.face_count = 1;
      span.style.size = size;
      span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, height};
      GLAYINLINE_Paragraph * p = nullptr;
      ASSERT_EQ(glayinline_paragraph_create("A", 1, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_OK);
      GLAYINLINE_Layout layout{};
      ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
      EXPECT_NEAR(layout.lines[0].box.height, height, 1e-9) << size;
      glayinline_layout_free(&layout);
      glayinline_paragraph_free(p);
    }
  }
}

TEST(Units, AFlowTellsItsCallerExactPlaces) {
  // Lines one under another are where the heights over them add up to, however many, and so is what a flow's callbacks are
  // told: a caller holds these against lengths of its own, in 1/64 px, and one a part of a step over is the next 1/64 px.
  struct Told {
    double height, sum = 0, jump;
    size_t asked = 0, ended = 0;
  };
  const double px = 1.0 / 64;
  size_t between = 0;
  for (const GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_LR}) {
    for (int i = 0; i < 40; i++) {
      Told told;
      told.height = (321 + 7 * i) * px;
      told.jump = 13 * px;
      SCOPED_TRACE(::testing::Message() << told.height << " mode " << mode);
      Font font(1000);
      const GFNT_Face * faces[1] = {font.face};
      GLAYINLINE_TextSpan span{};
      span.length = 24;
      span.style.faces = faces;
      span.style.face_count = 1;
      span.style.size = 16;
      span.style.metrics_step = 1;
      span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, told.height};
      GLAYINLINE_ParagraphOptions options{};
      options.device_pixel_ratio = 1;
      options.writing_mode = mode;
      options.text_orientation = GLAYINLINE_ORIENT_SIDEWAYS;
      options.dominant_baseline = GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
      options.strut = true;
      GLAYINLINE_Paragraph * p = nullptr;
      ASSERT_EQ(glayinline_paragraph_create("A\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\nA\n", 24, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
      const double steps = told.height / glayinline_paragraph_resolution(p);
      between += std::fabs(steps - std::round(steps)) > 0.01;
      GLAYINLINE_FlowOptions flow{};
      flow.ctx = &told;
      flow.block_limit = HUGE_VAL;
      flow.boxes = [](void * ctx, double top, double height, GLAYINLINE_Segment * segments, size_t, size_t * count, double *) {
        Told & t = *static_cast<Told *>(ctx);
        EXPECT_EQ(top, t.sum);
        EXPECT_TRUE(height == 0 || height == t.height) << height;
        t.asked += height == t.height;
        segments[0] = {0, 100};
        *count = 1;
        return GLAYINLINE_OK;
      };
      flow.on_event = [](void * ctx, const GLAYINLINE_FlowEvent * event, GLAYINLINE_FlowAnswer * answer) {
        Told & t = *static_cast<Told *>(ctx);
        if (event->kind == GLAYINLINE_FLOW_EVENT_LINE_END) {
          t.sum += t.height;
          EXPECT_EQ(event->top, t.sum) << "line " << t.ended;
          if (t.ended++ == 5) {
            t.sum += t.jump;   // the caller's own place for the next line is kept as well
            answer->next_top = t.sum;
          }
        }
        return GLAYINLINE_OK;
      };
      GLAYINLINE_Layout layout{};
      ASSERT_EQ(glayinline_paragraph_layout_boxes(p, &flow, &layout, nullptr), GLAYINLINE_OK);
      EXPECT_GE(layout.line_count, 12u);
      EXPECT_GE(told.asked, 12u);
      for (size_t k = 0; k < layout.line_count; k++) {
        const GLAYINLINE_Rect & box = layout.lines[k].box;
        EXPECT_EQ(mode == GLAYINLINE_WRITING_HORIZONTAL_TB ? box.y : box.x, static_cast<double>(k) * told.height + (k > 5 ? told.jump : 0)) << k;
        EXPECT_EQ(mode == GLAYINLINE_WRITING_HORIZONTAL_TB ? box.height : box.width, told.height) << k;
      }
      glayinline_layout_free(&layout);
      glayinline_paragraph_free(p);
    }
  }
  EXPECT_GT(between, 60u) << "heights that are no whole number of the engine's units";
}

TEST(Units, ARubyStandsOnItsBaseExactly) {
  // A ruby annotation of half the size: its box ends where the base's content area begins, wherever that is raised to, and
  // its text is its own descent over that.
  const double px = 1.0 / 64;
  for (const GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL,
           GLAYINLINE_WRITING_VERTICAL_LR}) {
    for (int i = 0; i < 40; i++) {
      const double size = (584 + 67 * i) * px, raise = i % 3 * 37 * px;
      SCOPED_TRACE(::testing::Message() << size << " raised " << raise << " mode " << mode);
      const double ascent = glayinline_metric_on_grid(0.8 * size, 1);
      Font font(1000);
      const GFNT_Face * faces[1] = {font.face};
      GLAYINLINE_TextSpan span{};
      span.length = 1;
      span.style.faces = faces;
      span.style.face_count = 1;
      span.style.size = size;
      span.style.metrics_step = 1;
      span.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
      span.style.baseline_shift_value = raise;
      GLAYINLINE_Annotation ruby{};
      ruby.base_end = 1;
      ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
      ruby.position = GLAYINLINE_ANNOTATION_OVER;
      ruby.style = span.style;
      ruby.style.size = size / 2;
      ruby.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_NONE;
      ruby.style.baseline_shift_value = 0;
      ruby.text = "B";
      ruby.text_length = 1;
      const double own = glayinline_metric_on_grid(0.4 * size, 1), under = glayinline_metric_on_grid(0.1 * size, 1);
      GLAYINLINE_ParagraphOptions options{};
      options.annotations = &ruby;
      options.annotation_count = 1;
      options.device_pixel_ratio = 1;
      options.writing_mode = mode;
      options.text_orientation = GLAYINLINE_ORIENT_SIDEWAYS;
      options.strut = true;
      GLAYINLINE_Paragraph * p = nullptr;
      ASSERT_EQ(glayinline_paragraph_create("A", 1, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
      GLAYINLINE_Layout layout{};
      ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
      const GLAYINLINE_Line & line = layout.lines[0];
      ASSERT_EQ(line.annotation_count, 1u);
      const GLAYINLINE_LineAnnotation & a = line.annotations[0];
      ASSERT_EQ(a.run_count, 1u);
      const bool vertical = mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
      const auto over = [&](double at) { return vertical ? at - line.baseline : line.baseline - at; };
      EXPECT_EQ(over(vertical ? a.box.x : a.box.y + a.box.height), ascent + raise);
      EXPECT_EQ(vertical ? a.box.width : a.box.height, own + under);
      EXPECT_EQ(over(vertical ? a.runs[0].glyphs[0].pen_x : a.runs[0].glyphs[0].pen_y), ascent + raise + under);
      glayinline_layout_free(&layout);
      glayinline_paragraph_free(p);
    }
  }
}

TEST(Units, AnInterCharacterRubyStandsBesideItsBaseExactly) {
  // The column beside its base is as high as the base's content area, and its text, aligned to the start, begins at the top.
  const double px = 1.0 / 64;
  for (int i = 0; i < 40; i++) {
    const double size = (584 + 67 * i) * px;
    SCOPED_TRACE(size);
    const double ascent = glayinline_metric_on_grid(0.8 * size, 1), descent = glayinline_metric_on_grid(0.2 * size, 1);
    Font font(1000);
    const GFNT_Face * faces[1] = {font.face};
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = size;
    span.style.metrics_step = 1;
    GLAYINLINE_Annotation ruby{};
    ruby.base_end = 1;
    ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
    ruby.position = GLAYINLINE_ANNOTATION_INTER_CHARACTER;
    ruby.align = GLAYINLINE_ANNOTATION_ALIGN_START;
    ruby.style = span.style;
    ruby.style.size = size / 4;
    ruby.text = "B";
    ruby.text_length = 1;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = &ruby;
    options.annotation_count = 1;
    options.device_pixel_ratio = 1;
    options.strut = true;
    GLAYINLINE_Paragraph * p = nullptr;
    ASSERT_EQ(glayinline_paragraph_create("A", 1, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = layout.lines[0];
    ASSERT_EQ(line.annotation_count, 1u);
    const GLAYINLINE_LineAnnotation & a = line.annotations[0];
    ASSERT_EQ(a.run_count, 1u);
    EXPECT_EQ(a.box.y, line.baseline - ascent);
    EXPECT_EQ(a.box.height, ascent + descent);
    EXPECT_EQ(a.runs[0].glyphs[0].pen_y, a.box.y);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
}

TEST(Units, ACentralBaselineBetweenRoundedMetricsIsOnAWholePixel) {
  // Ascent 10 and descent 3 at 12.5 px: halfway is 3.5 px above the alphabetic baseline, and 3 is used, so 7 px of the
  // content area are over the column's central baseline and 6 under it (Chromium 156 and 159).
  OneLine l(12.5, 1, -1, 1, GLAYINLINE_WRITING_VERTICAL_RL);
  EXPECT_NEAR(l.layout.dominant_baseline_height, 3, 0.01);
  EXPECT_NEAR(l.line().box.width, 13, 0.01);
  EXPECT_NEAR(l.line().ascent, 7, 0.01);
  EXPECT_NEAR(l.line().descent, 6, 0.01);
}

TEST(Units, TextBoxTrimAndInitialLettersMeasureTheMetricsOfTheParagraph) {
  OneLine l(12.5, 1, 20);
  double start = 0, end = 0;
  ASSERT_EQ(glayinline_text_box_trim(&l.layout, &l.style, GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &start, &end, nullptr),
      GLAYINLINE_OK);
  EXPECT_NEAR(start, 3, 0.01);
  EXPECT_NEAR(end, 4, 0.01);
  double over = 0, under = 0;
  ASSERT_EQ(glayinline_initial_letter_alignment_points(&l.style, GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING, 20, 13, 1, &over, &under,
                nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(over, 13 - (10 + 3.5), 1e-9);
  EXPECT_NEAR(under, 13 + 3 + 3.5, 1e-9);
  GLAYINLINE_InitialLetterFrame frame{};
  frame.body_baseline = GLAYINLINE_DOMINANT_BASELINE_CENTRAL;
  ASSERT_EQ(glayinline_initial_letter_alignment_points_framed(&frame, &l.style, GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING, 20, 13, 1,
                &over, &under, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(over, 13 - (10 + 3.5 - 3), 1e-9);
}

TEST(Units, AnInitialLetterIsPlacedByTheMetricsItIsSetWith) {
  // A two-line letter in 20 px text whose lines are 20 px apart: capitals of 0.8 em make it 45 px, of ascent 36 and descent 9,
  // whose middle is 13.5 px above its alphabetic baseline and 13 on whole pixels. The body's is 6 px.
  OneLine l(20, 1);
  GLAYINLINE_InitialLetterFrame frame{};
  frame.body_baseline = GLAYINLINE_DOMINANT_BASELINE_CENTRAL;
  frame.letter_baseline = GLAYINLINE_DOMINANT_BASELINE_CENTRAL;
  GLAYINLINE_InitialLetterBox box{};
  ASSERT_EQ(glayinline_initial_letter_box_framed(&frame, &l.style, &l.style, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, 20, 10, 2, 2,
                &box, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(box.size, 45, 1e-9);
  EXPECT_NEAR(box.baseline, 10 + 20 + 6 - 13, 1e-9);
}

TEST(Units, ARubyBasesEmBoxIsHalvedOnTheStep) {
  // At 12.5 px: 10 and 2.5 px are the em exactly, and 10 and 3 on whole pixels are half a pixel over it, of which the whole
  // pixel below its half, -1, is over the text. The annotation stands on that edge.
  for (const double step : {0.0, 1.0}) {
    OneLine l(12.5, step);
    GLAYINLINE_Annotation ruby{};
    ruby.base_start = 0;
    ruby.base_end = 1;
    ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
    ruby.position = GLAYINLINE_ANNOTATION_OVER;
    ruby.style = l.style;
    ruby.text = "B";
    ruby.text_length = 1;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = &ruby;
    options.annotation_count = 1;
    options.ruby_em_leading = true;
    options.device_pixel_ratio = 1;
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style = l.style;
    GLAYINLINE_Paragraph * p = nullptr;
    ASSERT_EQ(glayinline_paragraph_create("A", 1, &span, 1, &options, nullptr, &p, nullptr), GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].annotation_count, 1u);
    const GLAYINLINE_Rect box = layout.lines[0].annotations[0].box;
    EXPECT_NEAR(layout.lines[0].baseline - (box.y + box.height), step > 0 ? 9 : 10, 1.0 / 64) << step;
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
}

TEST(Units, AMetricsStepThatIsNotALengthIsRefused) {
  Font font(1000);
  const GFNT_Face * faces[] = {font.face};
  for (double bad : {-1.0, std::nan(""), std::numeric_limits<double>::infinity()}) {
    GLAYINLINE_TextSpan span{};
    span.length = 3;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = 12;
    span.style.metrics_step = bad;
    GLAYINLINE_Paragraph * p = nullptr;
    EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID) << bad;
    EXPECT_EQ(p, nullptr);
  }
}

TEST(Units, ADevicePixelRatioThatIsNotAPositiveNumberIsRefused) {
  Font font(1000);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 16.0;
  GLAYINLINE_ParagraphOptions o{};
  for (double bad : {-1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
    o.device_pixel_ratio = bad;
    GLAYINLINE_Paragraph * p = nullptr;
    EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, &o, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID) << bad;
    EXPECT_EQ(p, nullptr);
  }
}

TEST(Units, ACssPixelSizeThatIsNotAPositiveNumberIsRefused) {
  Font font(1000);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 16.0;
  GLAYINLINE_ParagraphOptions o{};
  for (double bad : {-1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
    o.css_px_per_unit = bad;
    GLAYINLINE_Paragraph * p = nullptr;
    EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, &o, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID)
        << bad;
    EXPECT_EQ(p, nullptr);
  }
}

TEST(Units, APhraseBoundaryIsReadFromTheLinesFirstCharacter) {
  // The same position scores differently once what is before it is on an earlier line.
  const std::vector<uint32_t> cps{0x653F, 0x5E9C, 0x306F, 0x3001, 0x6765, 0x5E74, 0x5EA6, 0x306E, 0x4E88, 0x7B97, 0x6848, 0x306B, 0x3064, 0x3044, 0x3066, 0x3001, 0x4E0E, 0x515A, 0x3068, 0x306E, 0x5354, 0x8B70, 0x3092, 0x9032, 0x3081, 0x3066, 0x3044, 0x308B, 0x3002};
  size_t differ = 0;
  for (size_t boundary = 2; boundary < cps.size(); boundary++) {
    differ += glayinline_phrase_japanese_boundary_score(cps.data(), cps.size(), 0, boundary)
        != glayinline_phrase_japanese_boundary_score(cps.data(), cps.size(), boundary - 1, boundary);
  }
  EXPECT_GT(differ, 0u);
  EXPECT_EQ(glayinline_phrase_japanese_boundary_score(cps.data(), cps.size(), 3, 3), INT32_MIN);
  EXPECT_EQ(glayinline_phrase_japanese_boundary_score(cps.data(), cps.size(), 0, cps.size()), INT32_MIN);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
