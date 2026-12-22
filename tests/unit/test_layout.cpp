/**
 * @file
 *
 * Paragraph layout on a font made for the purpose: every letter 500 units wide,
 * the space 250, ascent 800, descent 200, so each expectation is arithmetic that
 * can be done by hand. At 10 pixels (640 in 26.6) a letter is 320 wide, a space
 * 160, the ascent 512 and the descent 128.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "test_helpers.h"
#include "sfnt_builder.h"
#include "failing_allocator.h"
#include "sixty_fourths.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <memory>
#include <map>
#include <set>
#include <tuple>
#include <string>
#include <utility>
#include <vector>

#include <ghoti.io/font/outline.h>
#include <ghoti.io/unicode/char.h>
#include <ghoti.io/layout-inline/layout.h>

#include "../../src/layout/engine.h"

namespace {

constexpr double kSize = 10 * 64;
constexpr double kLetter = 320;
constexpr double kSpace = 160;

// A length the caller gives is rounded to the paragraph's grid (glayinline_paragraph_resolution), and
// what comes back is on it: equal to within one step of the grid.
#define EXPECT_ON_GRID(actual, expected, paragraph) \
  EXPECT_NEAR((actual), (expected), glayinline_paragraph_resolution(paragraph))

void snapshot_layout(const std::string & text, double width, const GLAYINLINE_Layout & layout) {
  const char * path = std::getenv("GHOTI_UNIT_LAYOUT_SNAPSHOT");
  if (!path || !*path) return;
  std::ofstream out(path, std::ios::app | std::ios::binary);   // the same bytes on every host
  if (!out) return;
  out << std::setprecision(17);
  out << "{\"text\":\"";
  for (unsigned char c : text) out << "0123456789abcdef"[c >> 4] << "0123456789abcdef"[c & 15];
  out << "\",\"width\":" << width << ",\"result\":{\"w\":" << layout.width
      << ",\"h\":" << layout.height << ",\"truncated\":" << (layout.truncated ? "true" : "false")
      << ",\"mode\":" << static_cast<int>(layout.writing_mode) << ",\"ink\":["
      << layout.ink.x << ',' << layout.ink.y << ',' << layout.ink.width << ',' << layout.ink.height
      << "],\"lines\":[";
  for (size_t i = 0; i < layout.line_count; ++i) {
    const GLAYINLINE_Line & line = layout.lines[i];
    if (i) out << ',';
    out << "{\"s\":" << line.start << ",\"e\":" << line.end << ",\"offset\":"
        << line.offset << ",\"extent\":" << line.extent << ",\"baseline\":" << line.baseline
        << ",\"ascent\":" << line.ascent << ",\"descent\":" << line.descent
        << ",\"justified\":" << (line.justified ? "true" : "false")
        << ",\"truncated\":" << (line.truncated ? "true" : "false") << ",\"box\":["
        << line.box.x << ',' << line.box.y << ',' << line.box.width << ',' << line.box.height
        << "],\"ink\":[" << line.ink.x << ',' << line.ink.y << ',' << line.ink.width << ','
        << line.ink.height << "],\"runs\":[";
    for (size_t j = 0; j < line.run_count; ++j) {
      const GLAYINLINE_LineRun & run = line.runs[j];
      if (j) out << ',';
      out << "{\"span\":" << run.span << ",\"face_index\":" << run.face_index
          << ",\"fallback\":" << (run.fallback ? "true" : "false")
          << ",\"ellipsis\":" << (run.ellipsis ? "true" : "false")
          << ",\"hyphen\":" << (run.hyphen ? "true" : "false") << ",\"level\":"
          << static_cast<unsigned>(run.level) << ",\"orientation\":"
          << static_cast<int>(run.orientation) << ",\"start\":" << run.start << ",\"end\":"
          << run.end << ",\"pos\":" << run.pos << ",\"advance\":" << run.advance
          << ",\"glyphs\":[";
      for (size_t k = 0; k < run.glyph_count; ++k) {
        const GLAYINLINE_PlacedGlyph & glyph = run.glyphs[k];
        if (k) out << ',';
        out << '[' << glyph.glyph << ',' << glyph.cluster << ',' << glyph.pen_x << ','
            << glyph.pen_y << ',' << glyph.x << ',' << glyph.y << ',' << glyph.advance << ']';
      }
      out << "]}";
    }
    out << "]}";
  }
  out << "]}}\n";
}

/** A font whose glyph n (from 1) is the n-th code point of `chars`. */
struct Font {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;

  explicit Font(const std::vector<uint32_t> & chars, bool outlines = false,
      int16_t x_height = 0, int16_t line_gap = 0,
      const std::map<uint32_t, uint16_t> & widths = {},
      const std::vector<glayinlinetest::Table> & more = {},
      const std::vector<uint8_t> & variation_sequences = {},
      int16_t ascender = 800, int16_t descender = -200) {
    std::vector<glayinlinetest::Segment4> segments;
    std::vector<std::pair<uint32_t, uint16_t>> order;
    for (size_t i = 0; i < chars.size(); ++i) {
      order.push_back({chars[i], static_cast<uint16_t>(i + 1)});
    }
    std::sort(order.begin(), order.end());
    // Format 4 maps the Basic Multilingual Plane; a face with characters beyond it takes format 12 for all of them.
    std::vector<glayinlinetest::Group12> groups;
    for (const auto & o : order) {
      groups.push_back({o.first, o.first, o.second});
      if (o.first > 0xFFFF) continue;
      segments.push_back({static_cast<uint16_t>(o.first),
          static_cast<uint16_t>(o.first),
          static_cast<int16_t>(o.second - o.first), {}});
    }
    segments.push_back({0xFFFF, 0xFFFF, 1, {}});
    std::vector<glayinlinetest::CmapRecord> cmaps = {{3, 1, glayinlinetest::build_cmap_format4(segments)}};
    if (!order.empty() && order.back().first > 0xFFFF) {
      cmaps.push_back({3, 10, glayinlinetest::build_cmap_format12(groups)});
    }
    // A format 14 subtable, given whole, is the Unicode platform's: its record sorts first.
    if (!variation_sequences.empty()) {
      cmaps.insert(cmaps.begin(), {0, 5, variation_sequences});
    }
    const uint16_t glyphs = static_cast<uint16_t>(chars.size() + 1);
    // The glyphs that have outlines are squares from x = 50, so their left side
    // bearing is 50: a glyph is placed with its origin (xMin less the bearing) at
    // zero, and a bearing that contradicts the outline would move the ink.
    std::vector<std::pair<uint16_t, int16_t>> metrics(glyphs,
        {500, static_cast<int16_t>(outlines ? 50 : 0)});
    metrics[0].second = 0;
    for (size_t i = 0; i < chars.size(); ++i) {
      if (chars[i] == ' ') {
        metrics[i + 1].first = 250;
        metrics[i + 1].second = 0;
      }
    }
    for (size_t i = 0; i < chars.size(); ++i) {
      auto w = widths.find(chars[i]);
      if (w != widths.end()) {
        metrics[i + 1].first = w->second;
      }
    }
    std::vector<glayinlinetest::Table> extra;
    uint16_t loca_format = 0;
    if (outlines) {
      std::vector<std::vector<uint8_t>> shapes;
      shapes.push_back({});
      for (uint32_t c : chars) {
        shapes.push_back(c == ' ' ? std::vector<uint8_t>{}
            : glayinlinetest::build_glyf_glyph({{{50, 0, true}, {50, 700, true},
                                           {450, 700, true}, {450, 0, true}}}));
      }
      std::vector<uint8_t> glyf, loca;
      bool long_form = false;
      glayinlinetest::build_glyf_and_loca(shapes, &glyf, &loca, &long_form);
      loca_format = long_form ? 1 : 0;
      extra.push_back({GFNT_TAG('g', 'l', 'y', 'f'), glyf});
      extra.push_back({GFNT_TAG('l', 'o', 'c', 'a'), loca});
    }
    std::vector<glayinlinetest::Table> tables = {
        {GFNT_TAG('h', 'e', 'a', 'd'), glayinlinetest::build_head(1000, loca_format)},
        {GFNT_TAG('h', 'h', 'e', 'a'), glayinlinetest::build_hhea(ascender, descender, line_gap, glyphs)},
        {GFNT_TAG('h', 'm', 't', 'x'), glayinlinetest::build_hmtx(metrics)},
        {GFNT_TAG('m', 'a', 'x', 'p'), glayinlinetest::build_maxp(glyphs)},
        {GFNT_TAG('c', 'm', 'a', 'p'),
            glayinlinetest::build_cmap(cmaps)},
    };
    if (x_height > 0) {
      glayinlinetest::Os2Spec os2;
      os2.version = 2;
      os2.x_height = x_height;
      tables.push_back({GFNT_TAG('O', 'S', '/', '2'), glayinlinetest::build_os2(os2)});
    }
    tables.insert(tables.end(), extra.begin(), extra.end());
    tables.insert(tables.end(), more.begin(), more.end());
    bytes = glayinlinetest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, tables);
    GFNT_Error error;
    gfnt_error_clear(&error);
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(),
                  GFNT_BLOB_BORROWED, nullptr, nullptr, &blob, &error), GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, &error), GFNT_OK);
  }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

std::vector<uint32_t> latin() {
  return {'A', 'B', 'C', 'D', 'E', 'F', ' '};
}

std::vector<uint32_t> latin_and_hebrew() {
  return {'A', 'B', 'C', 'D', 'E', 'F', ' ', 0x5D0, 0x5D1, 0x5D2};
}

struct Para {
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};
  const GFNT_Face * faces[2] = {nullptr, nullptr};
  std::vector<GLAYINLINE_TextSpan> spans;
  GLAYINLINE_Result created = GLAYINLINE_ERR_INTERNAL;
  std::string text;

  Para(const std::string & text, std::vector<const GFNT_Face *> list,
      const GLAYINLINE_ParagraphOptions & options = {}, double size = kSize)
      : text(text) {
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    for (size_t i = 0; i < list.size() && i < 2; ++i) {
      faces[i] = list[i];
    }
    span.style.faces = faces;
    span.style.face_count = list.size();
    span.style.size = size;
    spans.push_back(span);
    created = glayinlinetest::create_in_64ths(text.data(), text.size(), spans.data(),
        spans.size(), &options, nullptr, &p, nullptr);
  }
  Para(const std::string & text, std::vector<GLAYINLINE_TextSpan> given,
      const GLAYINLINE_ParagraphOptions & options = {})
      : spans(std::move(given)), text(text) {
    created = glayinlinetest::create_in_64ths(text.data(), text.size(), spans.data(),
        spans.size(), &options, nullptr, &p, nullptr);
  }
  GLAYINLINE_Result lay(double width) {
    glayinline_layout_free(&layout);
    GLAYINLINE_Result result = glayinline_paragraph_layout(p, width, &layout, nullptr);
    if (result == GLAYINLINE_OK) snapshot_layout(text, width, layout);
    return result;
  }
  ~Para() {
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
  Para(const Para &) = delete;
  Para & operator=(const Para &) = delete;
};

struct FlowBands {
  size_t calls = 0;
  bool offset = true;
  double width = 800;
  bool zero_width = false;
  bool retry_by_height = false;
  bool shrink_by_height = false;
  bool clear = false;
  bool clear_on_height = false;
  bool saw_clear_retry = false;
  GLAYINLINE_Result result = GLAYINLINE_OK;
  bool invalid = false;
};

GLAYINLINE_Result flow_band(void * context, double top, double height,
    GLAYINLINE_Band * out) {
  auto & bands = *static_cast<FlowBands *>(context);
  ++bands.calls;
  if (bands.invalid) {
    out->start = 0;
    out->width = -1;
    out->next_top = 0;
    return GLAYINLINE_OK;
  }
  out->start = bands.offset ? (top == 0 ? 64 : 128) : 0;
  out->width = bands.width;
  if (bands.zero_width) out->width = 0;
  out->next_top = 0;
  if (bands.retry_by_height && height > 0) out->width = 320;
  if (bands.shrink_by_height && height > 0 && out->width > 0) out->width--;
  if (bands.clear_on_height && top == 1000 && height == 0) bands.saw_clear_retry = true;
  if (bands.clear_on_height && top < 1000 && height > 0) {
    out->width = 1000;
    out->next_top = 1000;
  }
  if (bands.clear && top < 1000) {
    out->width = 400;
    out->next_top = 1000;
  }
  return bands.result;
}

GLAYINLINE_Result negative_start_band(void *, double, double, GLAYINLINE_Band * out) {
  *out = {-128, 800, 0};
  return GLAYINLINE_OK;
}

TEST(Layout, ALineOfLettersIsPlacedFromTheLeftOnTheBaseline) {
  Font font(latin());
  Para para("ABC", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 1u);
  const GLAYINLINE_Line & line = l.lines[0];
  EXPECT_EQ(line.extent, 3 * kLetter);
  EXPECT_EQ(line.ascent, 512);
  EXPECT_EQ(line.descent, 128);
  EXPECT_EQ(line.baseline, 512);
  EXPECT_EQ(line.box.height, 640);
  EXPECT_EQ(l.height, 640);
  EXPECT_EQ(l.width, 3 * kLetter);
  EXPECT_EQ(line.start, 0u);
  EXPECT_EQ(line.end, 3u);
  ASSERT_EQ(line.run_count, 1u);
  const GLAYINLINE_LineRun & run = line.runs[0];
  EXPECT_EQ(run.face, font.face);
  EXPECT_FALSE(run.fallback);
  ASSERT_EQ(run.glyph_count, 3u);
  for (size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(run.glyphs[i].glyph, i + 1);
    EXPECT_EQ(run.glyphs[i].cluster, i);
    EXPECT_EQ(run.glyphs[i].pen_x, static_cast<double>(i) * kLetter);
    EXPECT_EQ(run.glyphs[i].y, 512);
  }
}

TEST(Layout, UppercaseExpansionKeepsSourceByteClusters) {
  Font font({'A', 'S'});
  const GFNT_Face * faces[] = {font.face};
  const std::string text = "a\xC3\x9F";  // aß → ASS
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_UPPERCASE;
  GLAYINLINE_Paragraph * paragraph = nullptr;
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr,
                nullptr, &paragraph, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 1u);
  EXPECT_EQ(layout.lines[0].start, 0u);
  EXPECT_EQ(layout.lines[0].end, text.size());
  ASSERT_EQ(layout.lines[0].run_count, 1u);
  const GLAYINLINE_LineRun & run = layout.lines[0].runs[0];
  ASSERT_EQ(run.glyph_count, 3u);
  EXPECT_EQ(run.glyphs[0].glyph, 1u);
  EXPECT_EQ(run.glyphs[0].cluster, 0u);
  EXPECT_EQ(run.glyphs[1].glyph, 2u);
  EXPECT_EQ(run.glyphs[1].cluster, 1u);
  EXPECT_EQ(run.glyphs[2].glyph, 2u);
  EXPECT_EQ(run.glyphs[2].cluster, 1u);
  GLAYINLINE_Rect rects[2]{};
  size_t rect_count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(paragraph, &layout, 1, text.size(), rects, 2,
                &rect_count), GLAYINLINE_OK);
  ASSERT_EQ(rect_count, 1u);
  EXPECT_EQ(rects[0].width, 2 * kLetter)
      << "the transformed expansion must remain selectable as its source character";
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(paragraph);
}

TEST(Layout, LowercaseUsesContextAndLanguageTailoring) {
  {
    Font font({0x03BF, 0x03C2});
    const GFNT_Face * faces[] = {font.face};
    const std::string text = "\xCE\x9F\xCE\xA3";  // ΟΣ → ος (final sigma)
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_LOWERCASE;
    GLAYINLINE_Paragraph * paragraph = nullptr;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr,
                  nullptr, &paragraph, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].runs[0].glyph_count, 2u);
    EXPECT_EQ(layout.lines[0].runs[0].glyphs[1].glyph, 2u);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
  {
    Font font({0x0131});
    const GFNT_Face * faces[] = {font.face};
    const std::string text = "I";
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_LOWERCASE;
    span.style.case_tailoring = GLAYINLINE_CASE_TAILORING_TURKIC;
    GLAYINLINE_Paragraph * paragraph = nullptr;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr,
                  nullptr, &paragraph, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].runs[0].glyph_count, 1u);
    EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].glyph, 1u);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
}

TEST(Layout, FullWidthAndFullSizeKanaTransformations) {
  {
    Font font({0xff21});
    const GFNT_Face * faces[] = {font.face};
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_FULL_WIDTH;
    GLAYINLINE_Paragraph * paragraph = nullptr;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].runs[0].glyph_count, 1u);
    EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].glyph, 1u);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
  {
    Font font({0xff21});
    const GFNT_Face * faces[] = {font.face};
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.text_transform = static_cast<GLAYINLINE_TextTransform>(
        GLAYINLINE_TEXT_TRANSFORM_UPPERCASE | GLAYINLINE_TEXT_TRANSFORM_FULL_WIDTH);
    GLAYINLINE_Paragraph * paragraph = nullptr;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinlinetest::create_in_64ths("a", 1, &span, 1, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].runs[0].glyph_count, 1u);
    EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].glyph, 1u);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
  {
    Font font({0x30ab});
    const GFNT_Face * faces[] = {font.face};
    const std::string text = "\xef\xbd\xb6";  // U+FF76 halfwidth KA
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_FULL_WIDTH;
    GLAYINLINE_Paragraph * paragraph = nullptr;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr,
                  nullptr, &paragraph, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].runs[0].glyph_count, 1u);
    EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].glyph, 1u);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
  {
    Font font({0xff71});
    const GFNT_Face * faces[] = {font.face};
    const std::string text = "\xef\xbd\xa7";  // U+FF67 halfwidth small A
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_FULL_SIZE_KANA;
    GLAYINLINE_Paragraph * paragraph = nullptr;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr,
                  nullptr, &paragraph, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].runs[0].glyph_count, 1u);
    EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].glyph, 1u);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
}

TEST(LayoutTransform, MathAutoSetsALoneCharacterInItsMathematicalItalic) {
  // MathML Core's math-auto: "x" alone is U+1D465 and "h" U+210E; "xx" is unchanged, a span (text node) at a time.
  Font font({0x1D465, 'x', 0x210E, 'h', ' '});
  auto glyphs = [&](std::vector<std::string> pieces, unsigned transform) {
    static const GFNT_Face * faces[1];
    faces[0] = font.face;
    std::string text;
    std::vector<GLAYINLINE_TextSpan> spans;
    for (const auto & piece : pieces) {
      GLAYINLINE_TextSpan span{};
      span.length = piece.size();
      span.style.faces = faces;
      span.style.face_count = 1;
      span.style.size = kSize;
      span.style.text_transform = static_cast<GLAYINLINE_TextTransform>(transform);
      spans.push_back(span);
      text += piece;
    }
    Para para(text, spans);
    std::vector<uint32_t> out;
    if (para.created != GLAYINLINE_OK) return std::vector<uint32_t>{99};
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    for (size_t r = 0; r < para.layout.lines[0].run_count; r++) {
      for (size_t g = 0; g < para.layout.lines[0].runs[r].glyph_count; g++) {
        out.push_back(para.layout.lines[0].runs[r].glyphs[g].glyph);
      }
    }
    return out;
  };
  const unsigned math = GLAYINLINE_TEXT_TRANSFORM_MATH_AUTO;
  EXPECT_EQ(glyphs({"x"}, math), (std::vector<uint32_t>{1}));
  EXPECT_EQ(glyphs({"h"}, math), (std::vector<uint32_t>{3}));
  EXPECT_EQ(glyphs({"x"}, 0), (std::vector<uint32_t>{2}));
  EXPECT_EQ(glyphs({"xx"}, math), (std::vector<uint32_t>{2, 2})) << "two characters are a name, not a variable";
  EXPECT_EQ(glyphs({"x", " ", "hh", "h"}, math), (std::vector<uint32_t>{1, 5, 4, 4, 3}));
  EXPECT_EQ(glyphs({"x"}, math | GLAYINLINE_TEXT_TRANSFORM_UPPERCASE), (std::vector<uint32_t>{99}))
      << "math-auto combines with nothing";
}

namespace {

/** A `cmap` format 14 subtable: one selector, its non-default glyphs. */
std::vector<uint8_t> variation_subtable(uint32_t selector, const std::vector<std::pair<uint32_t, uint16_t>> & glyphs) {
  std::vector<uint8_t> out;
  auto u24 = [&](uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
  };
  auto u32 = [&](uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    u24(v & 0xFFFFFF);
  };
  const uint32_t length = 10 + 11 + 4 + 5 * static_cast<uint32_t>(glyphs.size());
  out = {0, 14};
  u32(length);
  u32(1);
  u24(selector);
  u32(0);    // no default sequences
  u32(21);   // the non-default ones follow the record
  u32(static_cast<uint32_t>(glyphs.size()));
  for (const auto & g : glyphs) {
    u24(g.first);
    out.push_back(static_cast<uint8_t>(g.second >> 8));
    out.push_back(static_cast<uint8_t>(g.second));
  }
  return out;
}

/** A `GSUB` or `GPOS` table with one feature, under @p script, of one lookup of one subtable. */
std::vector<uint8_t> one_lookup(GFNT_Tag feature, uint16_t type, const std::vector<uint8_t> & subtable,
    GFNT_Tag script = GFNT_TAG('D', 'F', 'L', 'T')) {
  std::vector<uint8_t> out;
  auto u16 = [&](uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
  };
  auto tag = [&](GFNT_Tag t) {
    u16(t >> 16);
    u16(t & 0xFFFF);
  };
  u16(1), u16(0), u16(10), u16(30), u16(44);                         // header: scripts, features, lookups
  u16(1), tag(script), u16(8);                                       // the script list
  u16(4), u16(0);                                                    // the script: its default language system
  u16(0), u16(0xFFFF), u16(1), u16(0);                               // which has feature 0
  u16(1), tag(feature), u16(8);                                      // the feature list
  u16(0), u16(1), u16(0);                                            // the feature: lookup 0
  u16(1), u16(4);                                                    // the lookup list
  u16(type), u16(0), u16(1), u16(8);                                 // the lookup
  out.insert(out.end(), subtable.begin(), subtable.end());
  return out;
}

/** A `GPOS` table that kerns one pair under `kern`. */
std::vector<uint8_t> one_kern(uint16_t first, uint16_t second, int16_t x_advance,
    GFNT_Tag script = GFNT_TAG('D', 'F', 'L', 'T')) {
  const uint16_t words[] = {1, 18, 4, 0, 1, 12,                      // pair adjustment format 1: x advance of the first
      1, second, static_cast<uint16_t>(x_advance),                    // its one pair set
      1, 1, first};                                                  // its coverage
  std::vector<uint8_t> subtable;
  for (uint16_t w : words) {
    subtable.push_back(static_cast<uint8_t>(w >> 8));
    subtable.push_back(static_cast<uint8_t>(w));
  }
  return one_lookup(GFNT_TAG('k', 'e', 'r', 'n'), 2, subtable, script);
}

/** A `GSUB` table with one feature, under the default script, of one single substitution. */
std::vector<uint8_t> single_substitution(GFNT_Tag feature, uint16_t from, uint16_t to) {
  std::vector<uint8_t> out;
  auto u16 = [&](uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
  };
  auto tag = [&](GFNT_Tag t) {
    u16(t >> 16);
    u16(t & 0xFFFF);
  };
  u16(1), u16(0), u16(10), u16(30), u16(44);                         // header: scripts, features, lookups
  u16(1), tag(GFNT_TAG('D', 'F', 'L', 'T')), u16(8);                 // the script list
  u16(4), u16(0);                                                    // the script: its default language system
  u16(0), u16(0xFFFF), u16(1), u16(0);                               // which has feature 0
  u16(1), tag(feature), u16(8);                                      // the feature list
  u16(0), u16(1), u16(0);                                            // the feature: lookup 0
  u16(1), u16(4);                                                    // the lookup list
  u16(1), u16(0), u16(1), u16(8);                                    // the lookup: single substitution
  u16(2), u16(8), u16(1), u16(to);                                   // format 2, one glyph
  u16(1), u16(1), u16(from);                                         // its coverage
  return out;
}

/** The glyphs of a one-line paragraph of one span over @p faces, each with the face that shaped it. */
std::vector<std::pair<uint32_t, const GFNT_Face *>> presented(const std::string & text,
    std::vector<const GFNT_Face *> faces, GLAYINLINE_FontVariantEmoji value, std::vector<uint32_t> * clusters = nullptr,
    const std::vector<GFNT_ShapeFeature> & features = {}) {
  static std::vector<const GFNT_Face *> held;
  static std::vector<GFNT_ShapeFeature> held_features;
  held = faces;
  held_features = features;
  GLAYINLINE_TextSpan span{};
  span.style.features = held_features.empty() ? nullptr : held_features.data();
  span.style.feature_count = held_features.size();
  span.length = text.size();
  span.style.faces = held.data();
  span.style.face_count = held.size();
  span.style.size = kSize;
  span.style.font_variant_emoji = value;
  Para para(text, {span});
  std::vector<std::pair<uint32_t, const GFNT_Face *>> out;
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  if (para.created != GLAYINLINE_OK) return out;
  EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  for (size_t r = 0; r < para.layout.lines[0].run_count; r++) {
    const auto & run = para.layout.lines[0].runs[r];
    for (size_t g = 0; g < run.glyph_count; g++) {
      out.push_back({run.glyphs[g].glyph, run.face});
      if (clusters) clusters->push_back(run.glyphs[g].cluster);
    }
  }
  return out;
}

}  // namespace

TEST(LayoutFaceFeatures, EachFaceOfAListTakesItsOwn) {
  // Two faces, each of whose `ss01` turns its first glyph into its second.
  const std::vector<glayinlinetest::Table> gsub = {
      {GFNT_TAG('G', 'S', 'U', 'B'), single_substitution(GFNT_TAG('s', 's', '0', '1'), 1, 2)}};
  Font a({'a', 'c'}, false, 0, 0, {}, gsub), b({'b', 'd'}, false, 0, 0, {}, gsub);
  const GFNT_Face * faces[2] = {a.face, b.face};
  const GFNT_ShapeFeature on{GFNT_TAG('s', 's', '0', '1'), 1, 0, GFNT_SHAPE_END};
  const GFNT_ShapeFeature * first[2] = {&on, nullptr};
  const GFNT_ShapeFeature * second[2] = {nullptr, &on};
  const size_t first_counts[2] = {1, 0}, second_counts[2] = {0, 1};

  GLAYINLINE_TextSpan span{};
  span.length = 2;
  span.style.faces = faces;
  span.style.face_count = 2;
  span.style.size = kSize;
  span.style.features = &on;   // given per face, the span's own list is not used
  span.style.feature_count = 1;
  auto glyphs = [&](const std::string & text, const std::vector<GLAYINLINE_TextSpan> & spans,
                    GLAYINLINE_ParagraphOptions o = {}, double width = GLAYINLINE_UNBOUNDED) {
    Para para(text, spans, o);
    std::vector<uint32_t> out;
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    if (para.created != GLAYINLINE_OK) return out;
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    for (size_t i = 0; i < para.layout.line_count; i++) {
      for (size_t r = 0; r < para.layout.lines[i].run_count; r++) {
        const GLAYINLINE_LineRun & run = para.layout.lines[i].runs[r];
        for (size_t g = 0; g < run.glyph_count; g++) out.push_back(run.glyphs[g].glyph);
      }
    }
    return out;
  };
  using Ids = std::vector<uint32_t>;

  span.style.face_features = first;
  span.style.face_feature_counts = first_counts;
  EXPECT_EQ(glyphs("ab", {span}), (Ids{2, 1}));
  GLAYINLINE_TextSpan other = span;
  other.style.face_features = second;
  other.style.face_feature_counts = second_counts;
  EXPECT_EQ(glyphs("ab", {other}), (Ids{1, 2}));

  // Two spans whose lists differ are not shaped as one item.
  GLAYINLINE_TextSpan left = span, right = other;
  left.length = right.length = 1;
  EXPECT_EQ(glyphs("aa", {left, right}), (Ids{2, 1}));

  // The edges of a line, shaped again, take the list of the face that shaped them.
  // The pair is kerned, so the text cannot be cut there without shaping each side on its own.
  Font kerned({'a', 'c'}, false, 0, 0, {},
      {gsub[0], {GFNT_TAG('G', 'P', 'O', 'S'), one_kern(2, 2, -100)}});
  const GFNT_Face * kerned_faces[2] = {kerned.face, b.face};
  GLAYINLINE_TextSpan cut = span;
  cut.style.faces = kerned_faces;
  cut.style.features = nullptr;
  cut.style.feature_count = 0;
  GLAYINLINE_ParagraphOptions anywhere{};
  anywhere.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  EXPECT_EQ(glyphs("aa", {cut}, anywhere, 1), (Ids{2, 2}));

  // A feature's range follows the text a transform changes the length of: the sharp s becomes "SS".
  Font upper({'S', 'A'}, false, 0, 0, {},
      {{GFNT_TAG('G', 'S', 'U', 'B'), single_substitution(GFNT_TAG('s', 's', '0', '1'), 2, 1)}});
  const GFNT_Face * one[1] = {upper.face};
  const GFNT_ShapeFeature on_a{GFNT_TAG('s', 's', '0', '1'), 1, 1, 2};
  const GFNT_ShapeFeature * ranged[1] = {&on_a};
  const size_t ranged_count[1] = {1};
  GLAYINLINE_TextSpan sharp = span;
  sharp.length = 3;
  sharp.style.faces = one;
  sharp.style.face_count = 1;
  sharp.style.features = nullptr;
  sharp.style.feature_count = 0;
  sharp.style.face_features = ranged;
  sharp.style.face_feature_counts = ranged_count;
  sharp.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_UPPERCASE;
  EXPECT_EQ(glyphs("\xC3\x9F" "a", {sharp}), (Ids{1, 1, 1}));

  // As does a range of the span's own list.
  GLAYINLINE_TextSpan common = sharp;
  common.style.face_features = nullptr;
  common.style.face_feature_counts = nullptr;
  common.style.features = &on_a;
  common.style.feature_count = 1;
  EXPECT_EQ(glyphs("\xC3\x9F" "a", {common}), (Ids{1, 1, 1}));

  // With font-variant-emoji the text has selectors added to it, past which the ranges move.
  Font featured({'#', 'a', 'b', 'Z'}, false, 0, 0, {},
      {{GFNT_TAG('G', 'S', 'U', 'B'), single_substitution(GFNT_TAG('s', 's', '0', '1'), 2, 3)}},
      variation_subtable(0xFE0F, {{'#', 4}}));
  const GFNT_Face * emoji_faces[1] = {featured.face};
  const GFNT_ShapeFeature on_first_a{GFNT_TAG('s', 's', '0', '1'), 1, 1, 2};
  const GFNT_ShapeFeature * emoji_list[1] = {&on_first_a};
  GLAYINLINE_TextSpan emoji = sharp;
  emoji.style.faces = emoji_faces;
  emoji.style.face_features = emoji_list;
  emoji.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_NONE;
  emoji.style.font_variant_emoji = GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI;
  EXPECT_EQ(glyphs("#aa", {emoji}), (Ids{4, 3, 2}));

  GLAYINLINE_TextSpan bad = span;
  bad.style.face_feature_counts = nullptr;
  Para refused("ab", {bad});
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID);
  const size_t too_many[2] = {1, 1};
  bad.style.face_feature_counts = too_many;
  Para missing("ab", {bad});
  EXPECT_EQ(missing.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutEmojiVariant, AValueShapesAParticipatingCharacterAsIfItsSelectorFollowedIt) {
  // '#' (text by default) and U+231A WATCH (emoji by default) take glyphs 4 and 5 after U+FE0F; 'a' is not one.
  Font font({'a', '#', 0x231A, 'Z', 'Y'}, false, 0, 0, {}, {}, variation_subtable(0xFE0F, {{'#', 4}, {0x231A, 5}}));
  const std::string text = "a#\xE2\x8C\x9A";
  auto ids = [&](GLAYINLINE_FontVariantEmoji value, std::vector<uint32_t> * clusters = nullptr) {
    std::vector<uint32_t> out;
    for (const auto & g : presented(text, {font.face}, value, clusters)) out.push_back(g.first);
    return out;
  };
  EXPECT_EQ(ids(GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL), (std::vector<uint32_t>{1, 2, 3}));
  EXPECT_EQ(ids(GLAYINLINE_FONT_VARIANT_EMOJI_TEXT), (std::vector<uint32_t>{1, 2, 3}));
  std::vector<uint32_t> clusters;
  EXPECT_EQ(ids(GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI, &clusters), (std::vector<uint32_t>{1, 4, 5}));
  EXPECT_EQ(clusters, (std::vector<uint32_t>{0, 1, 2})) << "the selector is not in the text: no glyph, no index";
  EXPECT_EQ(ids(GLAYINLINE_FONT_VARIANT_EMOJI_UNICODE), (std::vector<uint32_t>{1, 2, 5})) << "by Emoji_Presentation";
  // A face with a space glyph draws a selector as that space (font keeps it, so the clusters stay): the selector
  // the value adds is still not in the text, so it has no glyph.
  Font spaced({'#', ' '});
  EXPECT_EQ(presented("#", {spaced.face}, GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI).size(), 1u);
  EXPECT_EQ(presented("#\xEF\xB8\x8F", {spaced.face}, GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL).size(), 2u)
      << "control: the text's own selector is drawn as the space";
  // A feature on part of the span stays on its characters: 'b' (glyph 3) for 'a' under ss01, on the first 'a'.
  Font featured({'#', 'a', 'b', 'Z'}, false, 0, 0, {},
      {{GFNT_TAG('G', 'S', 'U', 'B'), single_substitution(GFNT_TAG('s', 's', '0', '1'), 2, 3)}},
      variation_subtable(0xFE0F, {{'#', 4}}));
  GFNT_ShapeFeature on_a{};
  on_a.tag = GFNT_TAG('s', 's', '0', '1');
  on_a.value = 1;
  on_a.start = 1;
  on_a.end = 2;
  for (const auto value : {GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL, GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI}) {
    std::vector<uint32_t> got;
    for (const auto & g : presented("#aa", {featured.face}, value, nullptr, {on_a})) got.push_back(g.first);
    EXPECT_EQ(got, (std::vector<uint32_t>{value == GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI ? 4u : 1u, 3u, 2u})) << value;
  }
  // The selector is asked of the face that draws the character, not of the first in the list.
  Font missing({'x'});
  std::vector<uint32_t> drawn;
  for (const auto & g : presented("#", {missing.face, featured.face}, GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI)) {
    drawn.push_back(g.first);
  }
  EXPECT_EQ(drawn, (std::vector<uint32_t>{4}));
  // A line break inside a kerned pair shapes the edge of the line again, with the value: '#' stays the variant.
  Font kerned({'#', 'a', 'V'}, false, 0, 0, {}, {{GFNT_TAG('G', 'P', 'O', 'S'), one_kern(3, 2, -100)}},
      variation_subtable(0xFE0F, {{'#', 3}}));
  {
    static const GFNT_Face * one_face[1];
    one_face[0] = kerned.face;
    GLAYINLINE_TextSpan span{};
    span.length = 2;
    span.style.faces = one_face;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.font_variant_emoji = GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI;
    GLAYINLINE_ParagraphOptions o{};
    o.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
    Para broken("#a", {span}, o);
    ASSERT_EQ(broken.created, GLAYINLINE_OK);
    ASSERT_EQ(broken.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(broken.layout.lines[0].runs[0].glyph_count, 2u);
    EXPECT_LT(broken.layout.lines[0].runs[0].glyphs[0].advance, kLetter) << "the pair is kerned";
    ASSERT_EQ(broken.lay(kLetter * 1.5), GLAYINLINE_OK);
    ASSERT_EQ(broken.layout.line_count, 2u);
    ASSERT_EQ(broken.layout.lines[0].runs[0].glyph_count, 1u);
    EXPECT_EQ(broken.layout.lines[0].runs[0].glyphs[0].glyph, 3u);
    EXPECT_EQ(broken.layout.lines[0].runs[0].glyphs[0].advance, kLetter) << "shaped again: no pair to kern";
  }
  // A selector in the text wins over the value.
  std::vector<uint32_t> out;
  for (const auto & g : presented("a#\xEF\xB8\x8F", {font.face}, GLAYINLINE_FONT_VARIANT_EMOJI_TEXT)) {
    out.push_back(g.first);
  }
  ASSERT_FALSE(out.empty());
  EXPECT_EQ(out[1], 4u);
  static const GFNT_Face * one[1];
  one[0] = font.face;
  GLAYINLINE_TextSpan bad{};
  bad.length = 1;
  bad.style.faces = one;
  bad.style.face_count = 1;
  bad.style.size = kSize;
  bad.style.font_variant_emoji = static_cast<GLAYINLINE_FontVariantEmoji>(GLAYINLINE_FONT_VARIANT_EMOJI_UNICODE + 1);
  Para refused("a", {bad});
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutEmojiVariant, AClusterAskingForAPresentationTakesAFaceThatDrawsInIt) {
  const uint8_t bitmap_data[] = {0, 3, 0, 0};   // a CBDT header: the face draws in color
  Font plain({'a', '#'});
  Font color({'a', '#'}, false, 0, 0, {},
      {{GFNT_TAG('C', 'B', 'D', 'T'), std::vector<uint8_t>(bitmap_data, bitmap_data + 4)}});
  auto faces = [&](const std::string & text, std::vector<const GFNT_Face *> list, GLAYINLINE_FontVariantEmoji value) {
    std::vector<const GFNT_Face *> out;
    for (const auto & g : presented(text, list, value)) out.push_back(g.second);
    return out;
  };
  const GFNT_Face * p = plain.face;
  const GFNT_Face * c = color.face;
  EXPECT_EQ(faces("a#a", {p, c}, GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL), (std::vector<const GFNT_Face *>{p, p, p}));
  EXPECT_EQ(faces("a#a", {p, c}, GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI), (std::vector<const GFNT_Face *>{p, c, p}))
      << "only the participating character changes face";
  EXPECT_EQ(faces("a#a", {c, p}, GLAYINLINE_FONT_VARIANT_EMOJI_TEXT), (std::vector<const GFNT_Face *>{c, p, c}));
  EXPECT_EQ(faces("a#a", {c, p}, GLAYINLINE_FONT_VARIANT_EMOJI_UNICODE), (std::vector<const GFNT_Face *>{c, p, c}))
      << "'#' has no Emoji_Presentation";
  // The implied selector is asked of the face that draws the character, in the order its presentation puts them.
  Font other({'x'});
  Font sequenced({'a', '#', 'V'}, false, 0, 0, {},
      {{GFNT_TAG('C', 'B', 'D', 'T'), std::vector<uint8_t>(bitmap_data, bitmap_data + 4)}},
      variation_subtable(0xFE0F, {{'#', 3}}));
  std::vector<uint32_t> ids;
  for (const auto & g : presented("#", {other.face, sequenced.face}, GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI)) {
    ids.push_back(g.first);
  }
  EXPECT_EQ(ids, (std::vector<uint32_t>{3})) << "the second face draws it";
  ids.clear();
  for (const auto & g : presented("#", {p, sequenced.face}, GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI)) {
    ids.push_back(g.first);
  }
  EXPECT_EQ(ids, (std::vector<uint32_t>{3})) << "emoji puts the color face first";
  const auto explicit_emoji = faces("a#\xEF\xB8\x8F" "a", {p, c}, GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL);
  ASSERT_GE(explicit_emoji.size(), 3u);
  EXPECT_EQ(explicit_emoji.front(), p);
  EXPECT_EQ(explicit_emoji[1], c) << "a selector in the text asks under normal too";
  EXPECT_EQ(explicit_emoji.back(), p);
}


namespace {

struct PresentationAsked {
  const GFNT_Face * emoji = nullptr;
  std::vector<std::pair<uint32_t, GLAYINLINE_Presentation>> asked;
};

const GFNT_Face * present(void * ctx, uint32_t cp, GFNT_Tag, GFNT_Tag, const GFNT_Face *,
    GLAYINLINE_Presentation presentation) {
  auto * a = static_cast<PresentationAsked *>(ctx);
  a->asked.push_back({cp, presentation});
  return presentation == GLAYINLINE_PRESENTATION_EMOJI ? a->emoji : nullptr;
}

}  // namespace

TEST(LayoutEmojiVariant, APresentationProviderGivesAFaceInThePresentationTheSpansFacesLack) {
  const uint8_t bitmap_data[] = {0, 3, 0, 0};
  Font plain({'a', '#'});
  Font color({'#'}, false, 0, 0, {},
      {{GFNT_TAG('C', 'B', 'D', 'T'), std::vector<uint8_t>(bitmap_data, bitmap_data + 4)}});
  static const GFNT_Face * own[1];
  own[0] = plain.face;
  auto lay = [&](GLAYINLINE_FontVariantEmoji value, PresentationAsked & asked, bool with_provider) {
    asked.emoji = color.face;
    GLAYINLINE_TextSpan span{};
    span.length = 3;
    span.style.faces = own;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.font_variant_emoji = value;
    GLAYINLINE_ParagraphOptions o{};
    if (with_provider) {
      o.presentation_provider.ctx = &asked;
      o.presentation_provider.face_for = present;
    }
    Para para("a#a", {span}, o);
    std::vector<const GFNT_Face *> out;
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    if (para.created != GLAYINLINE_OK) return out;
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    for (size_t r = 0; r < para.layout.lines[0].run_count; r++) {
      for (size_t g = 0; g < para.layout.lines[0].runs[r].glyph_count; g++) out.push_back(para.layout.lines[0].runs[r].face);
    }
    return out;
  };
  const GFNT_Face * p = plain.face;
  const GFNT_Face * c = color.face;
  PresentationAsked emoji, normal, text, none;
  EXPECT_EQ(lay(GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI, emoji, true), (std::vector<const GFNT_Face *>{p, c, p}));
  EXPECT_EQ(emoji.asked, (std::vector<std::pair<uint32_t, GLAYINLINE_Presentation>>{{'#', GLAYINLINE_PRESENTATION_EMOJI}}))
      << "asked once, about the character that asks; 'a' is no participating character";
  EXPECT_EQ(lay(GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL, normal, true), (std::vector<const GFNT_Face *>{p, p, p}));
  EXPECT_TRUE(normal.asked.empty());
  EXPECT_EQ(lay(GLAYINLINE_FONT_VARIANT_EMOJI_TEXT, text, true), (std::vector<const GFNT_Face *>{p, p, p}));
  EXPECT_TRUE(text.asked.empty()) << "the span's face draws '#' as text already";
  EXPECT_EQ(lay(GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI, none, false), (std::vector<const GFNT_Face *>{p, p, p}))
      << "control: no provider, no emoji face";
}
TEST(LayoutAnnotation, RubyWidensItsBaseAndProducesASeparatePaintTrack) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "ABC";
  ruby.text_length = 3;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  ruby.group_break = true;
  GLAYINLINE_Annotation nested{};
  nested.base_start = 0;
  nested.base_end = 1;
  nested.kind = GLAYINLINE_ANNOTATION_RUBY;
  nested.position = GLAYINLINE_ANNOTATION_UNDER;
  nested.style = ruby.style;
  nested.text = "B";   // not its base's own text, which would hide it
  nested.text_length = 1;
  ruby.children = &nested;
  ruby.child_count = 1;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;
  Para para("AB", {font.face}, options);

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  double minimum = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, 3 * kLetter);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.extent, 3 * kLetter);
  ASSERT_EQ(line.annotation_count, 1u);
  const GLAYINLINE_LineAnnotation & output = line.annotations[0];
  EXPECT_EQ(output.kind, GLAYINLINE_ANNOTATION_RUBY);
  EXPECT_EQ(output.base_start, 0u);
  EXPECT_EQ(output.base_end, 2u);
  EXPECT_EQ(output.box.width, 3 * kLetter);
  ASSERT_EQ(output.child_count, 1u);
  EXPECT_EQ(output.children[0].kind, GLAYINLINE_ANNOTATION_RUBY);
  ASSERT_EQ(output.run_count, 1u);
  ASSERT_EQ(output.runs[0].glyph_count, 3u);
  EXPECT_EQ(output.runs[0].start, 0u);
  EXPECT_EQ(output.runs[0].end, 3u);
  EXPECT_LT(output.box.y + output.box.height, line.baseline);
  GLAYINLINE_Hit hit{};
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout,
      output.box.x + output.box.width / 2, output.box.y + output.box.height / 2, &hit), GLAYINLINE_OK);
  EXPECT_GE(hit.offset, output.base_start);
  EXPECT_LE(hit.offset, output.base_end);
  EXPECT_EQ(hit.offset, 2u);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout,
      output.children[0].box.x + output.children[0].box.width / 2,
      output.children[0].box.y + output.children[0].box.height / 2, &hit), GLAYINLINE_OK);
  EXPECT_LE(hit.offset, 2u);
  GLAYINLINE_Rect range{};
  size_t range_count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 2, &range, 1, &range_count), GLAYINLINE_OK);
  ASSERT_EQ(range_count, 1u);
  EXPECT_GT(range.y, output.box.y);
  EXPECT_EQ(range.y, output.box.y + output.box.height);
}

TEST(LayoutAnnotation, RubyGroupBreakingIsControlledByTheDescriptor) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 3;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  // css-ruby-1 "Breaking Within Bases": the annotation must have a soft wrap opportunity within it too; it is
  // divided there, the pieces about in proportion to the base's ("ab " over "A ", "c" over "B").
  ruby.text = "ab c";
  ruby.text_length = 4;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;

  Para breakable("A B", {font.face}, options);
  ASSERT_EQ(breakable.created, GLAYINLINE_OK);
  ASSERT_EQ(breakable.lay(kLetter), GLAYINLINE_OK);
  EXPECT_EQ(breakable.layout.line_count, 2u);
  ASSERT_EQ(breakable.layout.lines[0].annotation_count, 1u);
  ASSERT_EQ(breakable.layout.lines[1].annotation_count, 1u);
  EXPECT_EQ(breakable.layout.lines[0].annotations[0].base_start, 0u);
  EXPECT_EQ(breakable.layout.lines[0].annotations[0].base_end, 2u);
  EXPECT_EQ(breakable.layout.lines[1].annotations[0].base_start, 2u);
  EXPECT_EQ(breakable.layout.lines[1].annotations[0].base_end, 3u);
  ASSERT_EQ(breakable.layout.lines[0].annotations[0].run_count, 2u);   // "ab", then the space
  EXPECT_EQ(breakable.layout.lines[0].annotations[0].runs[0].glyph_count, 2u);
  EXPECT_EQ(breakable.layout.lines[0].annotations[0].runs[1].glyph_count, 1u);
  EXPECT_EQ(breakable.layout.lines[1].annotations[0].runs[0].glyph_count, 1u);

  ruby.text = "abc";   // no opportunity in it: the base is not broken within either
  ruby.text_length = 3;
  Para unbreakable("A B", {font.face}, options);
  ASSERT_EQ(unbreakable.created, GLAYINLINE_OK);
  ASSERT_EQ(unbreakable.lay(kLetter), GLAYINLINE_OK);
  EXPECT_EQ(unbreakable.layout.line_count, 1u);

  ruby.group_break = true;
  Para grouped("A B", {font.face}, options);
  ASSERT_EQ(grouped.created, GLAYINLINE_OK);
  ASSERT_EQ(grouped.lay(kLetter), GLAYINLINE_OK);
  ASSERT_EQ(grouped.layout.line_count, 1u);
  EXPECT_GT(grouped.layout.lines[0].extent, kLetter);
}

TEST(LayoutAnnotation, MergeConcatenatesAdjacentCompatibleRubyRecords) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby[2]{};
  for (size_t i = 0; i < 2; i++) {
    ruby[i].base_start = i;
    ruby[i].base_end = i + 1;
    ruby[i].kind = GLAYINLINE_ANNOTATION_RUBY;
    ruby[i].position = GLAYINLINE_ANNOTATION_OVER;
    ruby[i].style.faces = faces;
    ruby[i].style.face_count = 1;
    ruby[i].style.size = kSize;
    ruby[i].align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
    ruby[i].merge = true;
    ruby[i].group_break = true;
  }
  ruby[0].text = "x";
  ruby[0].text_length = 1;
  ruby[1].text = "y";
  ruby[1].text_length = 1;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = ruby;
  options.annotation_count = 2;
  Para para("AB", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
  const GLAYINLINE_LineAnnotation & merged = para.layout.lines[0].annotations[0];
  EXPECT_EQ(merged.base_start, 0u);
  EXPECT_EQ(merged.base_end, 2u);
  ASSERT_EQ(merged.run_count, 1u);
  EXPECT_EQ(merged.runs[0].glyph_count, 2u);
}

TEST(LayoutAnnotation, RubyThatDiffersInAnyStyleFieldIsNotMerged) {
  // Merged ruby is shaped as one text with one style, so two records merge only when every field of their
  // styles agrees, and a record that asks to merge with no neighbour it can merge with is refused. Each case
  // changes one field of the second record's style, which must leave the pair unmergeable.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const GFNT_Face * other_faces[] = {font.face};
  const GFNT_ShapeFeature liga{GFNT_TAG('l', 'i', 'g', 'a'), 0, 0, SIZE_MAX};
  const GFNT_Variation somewhere{nullptr, 0, GFNT_DELTA_ROUND_HALF_UP};
  const GFNT_Variation * each_somewhere[1] = {&somewhere};
  const GFNT_ShapeFeature * each_liga[1] = {&liga};
  const size_t each_one[1] = {1};
  using Change = std::function<void(GLAYINLINE_TextStyle &)>;
  const std::vector<std::pair<const char *, Change>> changes = {
      {"faces", [&](GLAYINLINE_TextStyle & s) { s.faces = other_faces; }},
      {"size", [](GLAYINLINE_TextStyle & s) { s.size = kSize + 64; }},
      {"language", [](GLAYINLINE_TextStyle & s) { s.language = GFNT_TAG('T', 'R', 'K', ' '); }},
      {"content_language", [](GLAYINLINE_TextStyle & s) { s.content_language = GLAYINLINE_CONTENT_LANGUAGE_JAPANESE; }},
      {"features", [&](GLAYINLINE_TextStyle & s) { s.features = &liga; s.feature_count = 1; }},
      {"face_features", [&](GLAYINLINE_TextStyle & s) { s.face_features = each_liga; s.face_feature_counts = each_one; }},
      {"variation", [&](GLAYINLINE_TextStyle & s) { s.variation = &somewhere; }},
      {"face_variations", [&](GLAYINLINE_TextStyle & s) { s.face_variations = each_somewhere; }},
      {"line_metrics", [](GLAYINLINE_TextStyle & s) { s.line_metrics = GFNT_LINE_METRICS_HHEA; }},
      {"metrics_step", [](GLAYINLINE_TextStyle & s) { s.metrics_step = 64; }},
      {"letter_spacing", [](GLAYINLINE_TextStyle & s) { s.letter_spacing = 64; }},
      {"word_spacing", [](GLAYINLINE_TextStyle & s) { s.word_spacing = 64; }},
      {"line_height", [](GLAYINLINE_TextStyle & s) { s.line_height = {GLAYINLINE_LINE_HEIGHT_MULTIPLE, 2}; }},
      {"alignment", [](GLAYINLINE_TextStyle & s) { s.alignment = GLAYINLINE_ALIGNMENT_MIDDLE; }},
      {"baseline_shift", [](GLAYINLINE_TextStyle & s) { s.baseline_shift = GLAYINLINE_BASELINE_SHIFT_SUPER; }},
      {"text_transform", [](GLAYINLINE_TextStyle & s) { s.text_transform = GLAYINLINE_TEXT_TRANSFORM_UPPERCASE; }},
      {"case_tailoring", [](GLAYINLINE_TextStyle & s) {
         s.text_transform = GLAYINLINE_TEXT_TRANSFORM_UPPERCASE;
         s.case_tailoring = GLAYINLINE_CASE_TAILORING_TURKIC; }},
      {"caps", [](GLAYINLINE_TextStyle & s) { s.caps = GFNT_CAPS_SMALL; }},
      {"position", [](GLAYINLINE_TextStyle & s) { s.position = GFNT_POSITION_SUPER; }},
      {"forbid_synthesis", [](GLAYINLINE_TextStyle & s) { s.forbid_synthesis = GFNT_SYNTHESIS_NO_SMALL_CAPS; }},
      {"size_adjust", [](GLAYINLINE_TextStyle & s) { s.size_adjust = {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0.5, false}; }},
      {"text_orientation", [](GLAYINLINE_TextStyle & s) { s.text_orientation = GLAYINLINE_SPAN_ORIENT_UPRIGHT; }},
  };
  for (const auto & change : changes) {
    GLAYINLINE_Annotation ruby[2]{};
    for (size_t i = 0; i < 2; i++) {
      ruby[i].base_start = i;
      ruby[i].base_end = i + 1;
      ruby[i].kind = GLAYINLINE_ANNOTATION_RUBY;
      ruby[i].position = GLAYINLINE_ANNOTATION_OVER;
      ruby[i].style.faces = faces;
      ruby[i].style.face_count = 1;
      ruby[i].style.size = kSize;
      ruby[i].align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
      ruby[i].merge = true;
      ruby[i].group_break = true;
      ruby[i].text = i ? "y" : "x";
      ruby[i].text_length = 1;
    }
    if (std::string(change.first) == "case_tailoring") {
      ruby[0].style.text_transform = GLAYINLINE_TEXT_TRANSFORM_UPPERCASE;   // only the tailoring differs
    }
    change.second(ruby[1].style);
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = ruby;
    options.annotation_count = 2;
    Para para("AB", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << change.first;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << change.first;
    EXPECT_EQ(para.layout.lines[0].annotation_count, 2u) << change.first << " differs, and they merged";
  }
}

TEST(LayoutAnnotation, EmphasisAddsOneMarkPerEligibleCluster) {
  Font font({'A', 'B', 'C', 'D', 'E', 'F', ' ', 0x2022}, true);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation emphasis{};
  emphasis.base_start = 0;
  emphasis.base_end = 5;
  emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  emphasis.position = GLAYINLINE_ANNOTATION_OVER;
  emphasis.style.faces = faces;
  emphasis.style.face_count = 1;
  emphasis.style.size = 2 * kSize;
  emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
  emphasis.filled = true;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &emphasis;
  options.annotation_count = 1;
  Para para("A B C", {font.face}, options);
  Para plain("A B C", {font.face});

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(plain.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 3u);
  EXPECT_GT(line.ascent, 512);
  EXPECT_EQ(line.annotations[0].base_start, 0u);
  EXPECT_EQ(line.annotations[1].base_start, 2u);
  EXPECT_EQ(line.annotations[2].base_start, 4u);
  EXPECT_EQ(line.annotations[0].kind, GLAYINLINE_ANNOTATION_EMPHASIS);
  EXPECT_EQ(para.layout.ink.x, line.ink.x);
  EXPECT_EQ(para.layout.ink.y, line.ink.y);
  EXPECT_EQ(para.layout.ink.width, line.ink.width);
  EXPECT_EQ(para.layout.ink.height, line.ink.height);
  EXPECT_GT(para.layout.ink.height, plain.layout.ink.height)
      << "larger emphasis glyphs must contribute to aggregate ink bounds";
}

TEST(LayoutAnnotation, EmphasisMarksAreTheCharactersTheSpecificationNamesForEachShapeAndFill) {
  // CSS Text Decoration 4, `text-emphasis-style`: a face holding only the named character shapes the mark, so a wrong
  // character has no glyph and the mark is the face's missing glyph.
  struct Row {
    GLAYINLINE_EmphasisMarkKind kind;
    bool filled;
    uint32_t cp;
  };
  const Row rows[] = {{GLAYINLINE_EMPHASIS_MARK_DOT, true, 0x2022u}, {GLAYINLINE_EMPHASIS_MARK_DOT, false, 0x25E6u},
      {GLAYINLINE_EMPHASIS_MARK_CIRCLE, true, 0x25CFu}, {GLAYINLINE_EMPHASIS_MARK_CIRCLE, false, 0x25CBu},
      {GLAYINLINE_EMPHASIS_MARK_DOUBLE_CIRCLE, true, 0x25C9u}, {GLAYINLINE_EMPHASIS_MARK_DOUBLE_CIRCLE, false, 0x25CEu},
      {GLAYINLINE_EMPHASIS_MARK_TRIANGLE, true, 0x25B2u}, {GLAYINLINE_EMPHASIS_MARK_TRIANGLE, false, 0x25B3u},
      {GLAYINLINE_EMPHASIS_MARK_SESAME, true, 0xFE45u}, {GLAYINLINE_EMPHASIS_MARK_SESAME, false, 0xFE46u}};
  for (const Row & row : rows) {
    Font font({'A', row.cp}, true);
    const GFNT_Face * faces[] = {font.face};
    GLAYINLINE_Annotation emphasis{};
    emphasis.base_start = 0;
    emphasis.base_end = 1;
    emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
    emphasis.position = GLAYINLINE_ANNOTATION_OVER;
    emphasis.style.faces = faces;
    emphasis.style.face_count = 1;
    emphasis.style.size = 2 * kSize;
    emphasis.mark_kind = row.kind;
    emphasis.filled = row.filled;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = &emphasis;
    options.annotation_count = 1;
    Para para("A", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << std::hex << row.cp;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << std::hex << row.cp;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.annotation_count, 1u) << std::hex << row.cp;
    ASSERT_GE(line.annotations[0].run_count, 1u) << std::hex << row.cp;
    ASSERT_GE(line.annotations[0].runs[0].glyph_count, 1u) << std::hex << row.cp;
    EXPECT_NE(line.annotations[0].runs[0].glyphs[0].glyph, 0u) << "the mark is not U+" << std::hex << row.cp;
  }
}

TEST(LayoutAnnotation, EmphasisSkipsSeparatorsPunctuationAndControlsButNotTheSymbolsCSSLists) {
  // CSS Text Decoration 4, `text-emphasis-style`.
  auto marks = [](std::initializer_list<uint32_t> unit) {
    std::vector<uint32_t> v(unit);
    return glayinline_emphasis_marks_unit(v.data(), v.size());
  };
  EXPECT_TRUE(marks({'A'}));
  EXPECT_TRUE(marks({0x4E00}));
  EXPECT_TRUE(marks({'1'}));
  EXPECT_TRUE(marks({'+'}));           // a symbol (Sm), not punctuation
  EXPECT_FALSE(marks({' '}));
  EXPECT_FALSE(marks({0x3000}));       // ideographic space
  EXPECT_TRUE(marks({' ', 0x0301}));   // a space a combining character rests on
  EXPECT_FALSE(marks({','}));
  EXPECT_FALSE(marks({0x3002}));       // ideographic full stop
  EXPECT_FALSE(marks({0x300C}));       // a corner bracket (Ps)
  EXPECT_TRUE(marks({'#'}));
  EXPECT_TRUE(marks({0xFF03}));        // fullwidth number sign: NFKD '#'
  EXPECT_TRUE(marks({0x00A7}));
  EXPECT_TRUE(marks({0x303D}));
  EXPECT_FALSE(marks({'\t'}));
  EXPECT_FALSE(marks({0x200B}));       // zero width space (Cf)
  EXPECT_FALSE(marks({0x0378}));       // unassigned
  EXPECT_FALSE(glayinline_emphasis_marks_unit(nullptr, 0));
}

TEST(LayoutAnnotation, EmphasisSkipTakesEachKindOfCharacterOutOrBackIn) {
  // CSS Text Decoration 4, `text-emphasis-skip`.
  auto marks = [](std::initializer_list<uint32_t> unit, unsigned skip) {
    std::vector<uint32_t> v(unit);
    return glayinline_emphasis_marks_unit_skipping(v.data(), v.size(), skip);
  };
  const unsigned spaces = GLAYINLINE_EMPHASIS_SKIP_SPACES, punctuation = GLAYINLINE_EMPHASIS_SKIP_PUNCTUATION,
                 symbols = GLAYINLINE_EMPHASIS_SKIP_SYMBOLS, narrow = GLAYINLINE_EMPHASIS_SKIP_NARROW;
  for (uint32_t cp : {uint32_t{'A'}, uint32_t{' '}, uint32_t{','}, uint32_t{'+'}, uint32_t{'#'}, uint32_t{0x4E00},
           uint32_t{0x3000}, uint32_t{0x3002}, uint32_t{'\t'}, uint32_t{0x200B}}) {
    EXPECT_EQ(marks({cp}, 0), marks({cp}, spaces | punctuation)) << "0 is the initial value " << cp;
    EXPECT_EQ(marks({cp}, 0), glayinline_emphasis_marks_unit(&cp, 1)) << cp;
  }
  EXPECT_TRUE(marks({' '}, punctuation));
  EXPECT_TRUE(marks({0x3000}, symbols));
  EXPECT_FALSE(marks({' '}, spaces));
  EXPECT_TRUE(marks({' ', 0x0301}, spaces));
  EXPECT_TRUE(marks({','}, spaces));
  EXPECT_FALSE(marks({','}, punctuation));
  EXPECT_TRUE(marks({','}, symbols));
  EXPECT_TRUE(marks({'+'}, punctuation));
  EXPECT_FALSE(marks({'+'}, symbols));
  EXPECT_FALSE(marks({'#'}, symbols)) << "a listed Po counts as a symbol";
  EXPECT_TRUE(marks({'#'}, punctuation));
  EXPECT_FALSE(marks({'A'}, narrow));
  EXPECT_TRUE(marks({0x4E00}, narrow));
  EXPECT_TRUE(marks({0xFF21}, narrow)) << "fullwidth A";
  EXPECT_TRUE(marks({0x3002}, narrow));
  EXPECT_FALSE(marks({'\t'}, narrow)) << "a control is skipped whatever the value";
  EXPECT_FALSE(marks({0x200B}, spaces));
  EXPECT_FALSE(marks({'A'}, 16)) << "not a value";
}

TEST(LayoutAnnotation, AnEmphasisAnnotationSkipsWhatItsSkipSays) {
  Font font({'A', ',', ' ', 0x2022}, true);
  const GFNT_Face * faces[] = {font.face};
  auto count = [&](unsigned skip) {
    GLAYINLINE_Annotation emphasis{};
    emphasis.base_start = 0;
    emphasis.base_end = 4;
    emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
    emphasis.position = GLAYINLINE_ANNOTATION_OVER;
    emphasis.style.faces = faces;
    emphasis.style.face_count = 1;
    emphasis.style.size = kSize;
    emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
    emphasis.filled = true;
    emphasis.emphasis_skip = skip;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = &emphasis;
    options.annotation_count = 1;
    Para para("A, A", {font.face}, options);
    if (para.created != GLAYINLINE_OK) return size_t{99};
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    return para.layout.lines[0].annotation_count;
  };
  EXPECT_EQ(count(0), 2u);
  EXPECT_EQ(count(GLAYINLINE_EMPHASIS_SKIP_SPACES), 3u) << "the comma too";
  EXPECT_EQ(count(GLAYINLINE_EMPHASIS_SKIP_PUNCTUATION), 3u) << "the space too";
  EXPECT_EQ(count(GLAYINLINE_EMPHASIS_SKIP_NARROW), 0u);
  EXPECT_EQ(count(GLAYINLINE_EMPHASIS_SKIP_SYMBOLS), 4u) << "every character, the space too";
  EXPECT_EQ(count(16), 99u) << "refused";
}

TEST(LayoutAnnotation, ASpaceACombiningMarkRestsOnTakesItsEmphasisMark) {
  // The initial skip marks a space with a combining mark on it; the line's records hold it too.
  Font font({'A', ' ', 0x0301, 0x2022}, true);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation emphasis{};
  const std::string text = "A \xCC\x81" "A";
  emphasis.base_start = 0;
  emphasis.base_end = text.size();
  emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  emphasis.position = GLAYINLINE_ANNOTATION_OVER;
  emphasis.style.faces = faces;
  emphasis.style.face_count = 1;
  emphasis.style.size = kSize;
  emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
  emphasis.filled = true;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &emphasis;
  options.annotation_count = 1;
  Para para(text, {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].annotation_count, 3u);
}

TEST(LayoutAnnotation, AParagraphsEmphasisMarksNoPunctuation) {
  Font font({'A', 'B', ',', '#', ' ', 0x2022}, true);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation emphasis{};
  emphasis.base_start = 0;
  emphasis.base_end = 5;
  emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  emphasis.position = GLAYINLINE_ANNOTATION_OVER;
  emphasis.style.faces = faces;
  emphasis.style.face_count = 1;
  emphasis.style.size = kSize;
  emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
  emphasis.filled = true;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &emphasis;
  options.annotation_count = 1;
  Para para("A, B#", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 3u);  // A, B and #: not the comma or the space
  EXPECT_EQ(line.annotations[0].base_start, 0u);
  EXPECT_EQ(line.annotations[1].base_start, 3u);
  EXPECT_EQ(line.annotations[2].base_start, 4u);
}

TEST(LayoutAnnotation, DefaultEmphasisSelectsMarkPerVerticalScriptCluster) {
  Font font({'A', 0x4E00, 0x2022, 0xFE45});
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation emphasis{};
  emphasis.base_start = 0;
  emphasis.base_end = 4;
  emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  emphasis.position = GLAYINLINE_ANNOTATION_OVER;
  emphasis.style.faces = faces;
  emphasis.style.face_count = 1;
  emphasis.style.size = kSize;
  emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_DEFAULT;
  GLAYINLINE_ParagraphOptions options{};
  options.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
  options.annotations = &emphasis;
  options.annotation_count = 1;
  Para para("A中", {font.face}, options);

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 2u);
  ASSERT_EQ(line.annotations[0].run_count, 1u);
  ASSERT_EQ(line.annotations[1].run_count, 1u);
  ASSERT_EQ(line.annotations[0].runs[0].glyph_count, 1u);
  ASSERT_EQ(line.annotations[1].runs[0].glyph_count, 1u);
  EXPECT_EQ(line.annotations[0].runs[0].glyphs[0].glyph, 3u)
      << "the Latin cluster must use the configured filled dot glyph";
  EXPECT_EQ(line.annotations[1].runs[0].glyphs[0].glyph, 4u)
      << "the vertical CJK cluster must use the configured filled sesame glyph";
}

TEST(LayoutAnnotation, TheOpenDefaultEmphasisIsTheOpenShapeOfTheScriptsDefault) {
  // `text-emphasis-style: open` alone is the open form of the default shape: a hollow circle for Latin, and in vertical text a
  // hollow sesame for a CJK character, as the filled default is a dot or a sesame.
  Font font({'A', 0x4E00, 0x2022, 0xFE45, 0x25E6, 0xFE46});
  const GFNT_Face * faces[] = {font.face};
  for (bool open : {false, true}) {
    GLAYINLINE_Annotation emphasis{};
    emphasis.base_start = 0;
    emphasis.base_end = 4;
    emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
    emphasis.position = GLAYINLINE_ANNOTATION_OVER;
    emphasis.style.faces = faces;
    emphasis.style.face_count = 1;
    emphasis.style.size = kSize;
    emphasis.mark_kind = open ? GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN : GLAYINLINE_EMPHASIS_MARK_DEFAULT;
    GLAYINLINE_ParagraphOptions options{};
    options.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
    options.annotations = &emphasis;
    options.annotation_count = 1;
    Para para("A中", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << open;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.annotation_count, 2u);
    EXPECT_EQ(line.annotations[0].runs[0].glyphs[0].glyph, open ? 5u : 3u) << "the Latin cluster's " << (open ? "open dot" : "dot");
    EXPECT_EQ(line.annotations[1].runs[0].glyphs[0].glyph, open ? 6u : 4u) << "the CJK cluster's " << (open ? "open sesame" : "sesame");
  }
  GLAYINLINE_Annotation ruby{};
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.mark_kind = GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;
  Para refused("A", {font.face}, options);
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID) << "an open default is an emphasis mark's";
  ruby.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  ruby.mark_kind = static_cast<GLAYINLINE_EmphasisMarkKind>(GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN + 1);
  Para past("A", {font.face}, options);
  EXPECT_EQ(past.created, GLAYINLINE_ERR_INVALID);
}

// css-inline-3 leaves how high a font makes the content area to the implementation, and both browsers hold a ruby's to the em
// box: an annotation of the same face and size stands one em from its base's baseline where the face's ascent and descent add up
// to the em or more (here 1.5 em: Lato's are 1.2). Without ruby_em_leading it stands further out, at the content area's edge.
TEST(LayoutAnnotation, RubyEmLeadingSetsTheAnnotationAndItsBaseByTheEmBox) {
  Font font({'A', 'B'}, false, 0, 0, {}, {}, {}, 1000, -500);
  const GFNT_Face * faces[] = {font.face};
  for (const bool under : {false, true}) {
    double height[2] = {0, 0}, gap[2] = {0, 0};
    for (const bool em : {false, true}) {
      GLAYINLINE_Annotation ruby{};
      ruby.base_start = 0;
      ruby.base_end = 2;
      ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
      ruby.position = under ? GLAYINLINE_ANNOTATION_UNDER : GLAYINLINE_ANNOTATION_OVER;
      ruby.style.faces = faces;
      ruby.style.face_count = 1;
      ruby.style.size = kSize;
      ruby.text = "BA";
      ruby.text_length = 2;
      GLAYINLINE_ParagraphOptions options{};
      options.annotations = &ruby;
      options.annotation_count = 1;
      options.ruby_em_leading = em;
      Para para("AB", {font.face}, options);
      ASSERT_EQ(para.created, GLAYINLINE_OK) << under << em;
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      const GLAYINLINE_Line & line = para.layout.lines[0];
      ASSERT_EQ(line.annotation_count, 1u);
      const GLAYINLINE_Rect box = line.annotations[0].box;
      height[em] = box.height;
      /* From the base's baseline to the near edge of the annotation's line. */
      gap[em] = under ? box.y - line.baseline : line.baseline - (box.y + box.height);
    }
    EXPECT_NEAR(height[0], 1.5 * kSize, 1) << "the content area: 1.5 em, as the face's ascent and descent add up";
    EXPECT_NEAR(gap[0], under ? 0.5 * kSize : kSize, 1) << "to the face's descent below, its ascent above";
    EXPECT_NEAR(height[1], kSize, 1) << "the em box";
    EXPECT_NEAR(gap[1], under ? 0.25 * kSize : 0.75 * kSize, 1)
        << "the base's em box: its ascent and descent half-leaded by minus a quarter em each";
  }
}

// css-ruby-1, "Styling Ruby Boxes": `line-height` "does not apply" to ruby annotations, and the containers are stacked "without
// any intervening space". So where a face's ascent and descent add up to less than the em (here a quarter em each) nothing is
// added to reach it: the annotation stands on the content area, over and under, whatever its line-height, whether its text is
// in a box of its own or not, and in a box aligned to the line's top, which is measured apart. Ruby and marks alike.
TEST(LayoutAnnotation, RubyEmLeadingAddsNothingToAFaceShorterThanTheEm) {
  Font font({'A', 'B'}, false, 0, 0, {}, {}, {}, 250, -250);
  const GFNT_Face * faces[] = {font.face};
  for (const bool under : {false, true})
    for (const bool marks : {false, true})
      for (const bool boxed_text : {false, true})
        for (const bool top : {false, true}) {
          if (marks && boxed_text) continue;
          SCOPED_TRACE(testing::Message() << "under " << under << " marks " << marks << " boxed " << boxed_text << " top " << top);
          double line_height[2] = {0, 0};
          for (const bool em : {false, true}) {
            GLAYINLINE_TextStyle style{};
            style.faces = faces;
            style.face_count = 1;
            style.size = kSize;
            GLAYINLINE_InlineBox outer{};
            outer.start = 1;
            outer.end = 2;
            outer.style = style;
            outer.style.baseline_shift = top ? GLAYINLINE_BASELINE_SHIFT_TOP : GLAYINLINE_BASELINE_SHIFT_NONE;
            GLAYINLINE_InlineBox inner{};
            inner.start = 0;
            inner.end = 1;
            inner.style = style;
            GLAYINLINE_Annotation ruby{};
            ruby.base_start = 1;
            ruby.base_end = 2;
            ruby.kind = marks ? GLAYINLINE_ANNOTATION_EMPHASIS : GLAYINLINE_ANNOTATION_RUBY;
            if (marks) ruby.mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
            ruby.position = under ? GLAYINLINE_ANNOTATION_UNDER : GLAYINLINE_ANNOTATION_OVER;
            ruby.style = style;
            ruby.text = "B";
            ruby.text_length = 1;
            if (boxed_text) {
              ruby.boxes = &inner;
              ruby.box_count = 1;
            }
            if (em) {
              /* Not applied; without the option the caller's own is, so the plain run has none. */
              ruby.style.line_height.kind = GLAYINLINE_LINE_HEIGHT_MULTIPLE;
              ruby.style.line_height.value = 3;
              inner.style.line_height = ruby.style.line_height;
            }
            GLAYINLINE_ParagraphOptions options{};
            options.boxes = &outer;
            options.box_count = 1;
            options.annotations = &ruby;
            options.annotation_count = 1;
            options.ruby_em_leading = em;
            GLAYINLINE_TextSpan before{}, base{};
            before.length = base.length = 1;
            before.style = base.style = style;
            Para para("BA", {before, base}, options);
            ASSERT_EQ(para.created, GLAYINLINE_OK);
            ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
            const GLAYINLINE_Line & line = para.layout.lines[0];
            ASSERT_EQ(line.annotation_count, 1u);
            const GLAYINLINE_Rect box = line.annotations[0].box;
            EXPECT_NEAR(box.height, 0.5 * kSize, 1) << em << ": the content area";
            if (!top) {
              EXPECT_NEAR(under ? box.y - line.baseline : line.baseline - (box.y + box.height), 0.25 * kSize, 1)
                  << em << ": at the base's content area";
            }
            line_height[em] = line.box.height;
          }
          EXPECT_NEAR(line_height[1], line_height[0], 1) << "the line has room for the same";
        }
}

// Each box is held to its own em: over a base whose face is short, an annotation of a tall one is the em box, and stands on
// the base's content area.
TEST(LayoutAnnotation, RubyEmLeadingMeasuresTheBaseAndTheAnnotationEachByItsFace) {
  Font low({'A', 'B'}, false, 0, 0, {}, {}, {}, 250, -250);
  Font tall({'A', 'B'}, false, 0, 0, {}, {}, {}, 1000, -500);
  const GFNT_Face * faces[] = {tall.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "BA";
  ruby.text_length = 2;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;
  options.ruby_em_leading = true;
  Para para("AB", {low.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 1u);
  const GLAYINLINE_Rect box = line.annotations[0].box;
  EXPECT_NEAR(box.height, kSize, 1);
  EXPECT_NEAR(line.baseline - (box.y + box.height), 0.25 * kSize, 1);
}

// CSS Text Decoration 4 sets emphasis marks "as if they were ruby", so a mark stands where one-character ruby would.
TEST(LayoutAnnotation, RubyEmLeadingSetsAnEmphasisMarkByTheEmBoxToo) {
  Font font({'A', 'B'}, false, 0, 0, {}, {}, {}, 1000, -500);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation mark{};
  mark.base_start = 0;
  mark.base_end = 2;
  mark.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  mark.mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
  mark.style.faces = faces;
  mark.style.face_count = 1;
  mark.style.size = kSize;
  mark.text = "B";
  mark.text_length = 1;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &mark;
  options.annotation_count = 1;
  options.ruby_em_leading = true;
  Para para("AB", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 2u);
  const GLAYINLINE_Rect box = line.annotations[0].box;
  EXPECT_NEAR(box.height, kSize, 1);
  EXPECT_NEAR(line.baseline - (box.y + box.height), 0.75 * kSize, 1);
}

// An annotation whose text is in a box of its own (an `rt` given as one) sets that box by the em box too: the box's strut
// would otherwise hold the annotation's line at the content area.
TEST(LayoutAnnotation, RubyEmLeadingReachesTheBoxesOfTheAnnotation) {
  Font font({'A', 'B'}, false, 0, 0, {}, {}, {}, 1000, -500);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineBox box{};
  box.start = 0;
  box.end = 2;
  box.style.faces = faces;
  box.style.face_count = 1;
  box.style.size = kSize;
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "BA";
  ruby.text_length = 2;
  ruby.boxes = &box;
  ruby.box_count = 1;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;
  options.ruby_em_leading = true;
  Para para("AB", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
  EXPECT_NEAR(para.layout.lines[0].annotations[0].box.height, kSize, 1);
}

// An atomic inline is its margin box: it has no ascent or descent of a face to half-lead to the font size, so the em measure
// must leave the annotation over one where it stands without the option (an object shorter than the font's em, as an
// inline-block is).
TEST(LayoutAnnotation, RubyEmLeadingLeavesTheBaseOfAnAtomicInlineAlone) {
  Font font({'A', 'B'}, false, 0, 0, {}, {}, {}, 1000, -500);
  const GFNT_Face * faces[] = {font.face};
  double gap[2] = {0, 0};
  for (const bool em : {false, true}) {
    GLAYINLINE_InlineObject object{};
    object.advance = kSize;
    object.ascent = kSize / 2;
    object.descent = 0;
    GLAYINLINE_TextSpan span{};
    span.length = 3;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.inline_object = &object;
    GLAYINLINE_Annotation ruby{};
    ruby.base_start = 0;
    ruby.base_end = 3;
    ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
    ruby.position = GLAYINLINE_ANNOTATION_OVER;
    ruby.style.faces = faces;
    ruby.style.face_count = 1;
    ruby.style.size = kSize;
    ruby.text = "B";
    ruby.text_length = 1;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = &ruby;
    options.annotation_count = 1;
    options.ruby_em_leading = em;
    const std::string text = "\xEF\xBF\xBC";
    GLAYINLINE_Paragraph * paragraph = nullptr;
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &options, nullptr, &paragraph, nullptr),
        GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.line_count, 1u);
    ASSERT_EQ(layout.lines[0].annotation_count, 1u);
    const GLAYINLINE_Rect box = layout.lines[0].annotations[0].box;
    gap[em] = layout.lines[0].baseline - (box.y + box.height);
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
  EXPECT_NEAR(gap[1], gap[0], 1) << "the object's margin box is the base either way";
  EXPECT_NEAR(gap[0], kSize / 2, 1) << "the annotation stands on the object's top edge";
}

TEST(LayoutAnnotation, RubyAutoOverhangStaysWithinTheRenderedLine) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "ABC";
  ruby.text_length = 3;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  ruby.overhang = GLAYINLINE_RUBY_OVERHANG_AUTO;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;
  Para para("AB C", {font.face}, options);

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(7 * kLetter / 2), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_GE(para.layout.lines[0].annotation_count, 1u);   // emphasis has one per character
  const GLAYINLINE_Rect ruby_box = para.layout.lines[0].annotations[0].box;
  const GLAYINLINE_Rect line_box = para.layout.lines[0].box;
  EXPECT_GE(ruby_box.x, line_box.x);
  EXPECT_LE(ruby_box.x + ruby_box.width, line_box.x + line_box.width);
}

TEST(LayoutAnnotation, RubyAutoOverhangReclaimsAdvanceAndPullsFollowingTextUp) {
  Font font({0x4E00, 0x4E8C});
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 3;
  ruby.base_end = 6;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "二二";
  ruby.text_length = 6;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  ruby.overhang = GLAYINLINE_RUBY_OVERHANG_AUTO;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;
  Para para("二一二", {font.face}, options);

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u) << "half a letter hangs over each neighbor, so no room is added";
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.extent, 3 * kLetter);
  ASSERT_EQ(line.run_count, 1u);
  ASSERT_EQ(line.runs[0].glyph_count, 3u);
  for (size_t g = 0; g < 3; ++g) EXPECT_EQ(line.runs[0].glyphs[g].x, g * kLetter) << g;
  ASSERT_EQ(line.annotation_count, 1u);
  EXPECT_EQ(line.annotations[0].box.x, kLetter / 2) << "centered over its base";
  EXPECT_EQ(line.annotations[0].box.width, 2 * kLetter);

  // At the line's start there is nothing to hang over, and the base is centered in the ruby's width.
  ruby.base_start = 0;
  ruby.base_end = 3;
  Para first("一二", {font.face}, options);
  ASSERT_EQ(first.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & start = first.layout.lines[0];
  EXPECT_EQ(start.extent, 2.5 * kLetter);
  EXPECT_EQ(start.runs[0].glyphs[0].x, kLetter / 2);
  EXPECT_EQ(start.runs[0].glyphs[0].space_before, kLetter / 2);
  EXPECT_EQ(start.runs[0].glyphs[1].x, 1.5 * kLetter);
  EXPECT_EQ(start.annotations[0].box.x, 0);
}

TEST(LayoutAnnotation, RubyAutoOverhangReclaimsAdvanceFromVisualLeftInRtl) {
  Font font({0x05D0, 0x05D1});
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "אב";
  ruby.text_length = 4;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  ruby.overhang = GLAYINLINE_RUBY_OVERHANG_AUTO;
  GLAYINLINE_ParagraphOptions options{};
  options.direction = GFNT_BIDI_RTL;
  options.annotations = &ruby;
  options.annotation_count = 1;
  Para para("אב", {font.face}, options);

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(2.5 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.end, 4u);
  EXPECT_EQ(line.extent, 2.5 * kLetter);
  ASSERT_EQ(line.run_count, 1u);
  ASSERT_EQ(line.runs[0].glyph_count, 2u);
  const GLAYINLINE_PlacedGlyph * base_glyph = nullptr;
  const GLAYINLINE_PlacedGlyph * following_glyph = nullptr;
  for (size_t i = 0; i < line.runs[0].glyph_count; i++) {
    const GLAYINLINE_PlacedGlyph & glyph = line.runs[0].glyphs[i];
    if (glyph.cluster == 0) base_glyph = &glyph;
    else if (glyph.cluster == 2) following_glyph = &glyph;
  }
  ASSERT_NE(base_glyph, nullptr);
  ASSERT_NE(following_glyph, nullptr);
  EXPECT_DOUBLE_EQ(following_glyph->pen_x + following_glyph->advance, base_glyph->pen_x);
  EXPECT_EQ(following_glyph->pen_x, 0);
  EXPECT_EQ(base_glyph->x, kLetter) << "the room the left side gave back, and none lost on the right";
  EXPECT_EQ(base_glyph->space_after, kLetter / 2);
  ASSERT_EQ(line.annotation_count, 1u);
  EXPECT_EQ(line.annotations[0].box.x, kLetter / 2);
  EXPECT_EQ(line.annotations[0].box.width, 2 * kLetter);
}

TEST(LayoutAnnotation, RubyDoesNotHangAcrossADirectionBoundary) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 4;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "אבאב";
  ruby.text_length = 8;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  ruby.overhang = GLAYINLINE_RUBY_OVERHANG_AUTO;
  GLAYINLINE_ParagraphOptions options{};
  options.direction = GFNT_BIDI_RTL;
  options.annotations = &ruby;
  options.annotation_count = 1;
  // The LTR A is at another embedding level than the Hebrew base: what is logically next need not be beside it.
  Para para("אבAג", {font.face}, options);

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_GE(line.run_count, 2u);
  ASSERT_EQ(line.annotation_count, 1u);
  EXPECT_EQ(line.extent, 6 * kLetter);

  const GLAYINLINE_PlacedGlyph * a_glyph = nullptr;
  const GLAYINLINE_PlacedGlyph * base_edge_glyph = nullptr;
  for (size_t ri = 0; ri < line.run_count; ri++) {
    for (size_t gi = 0; gi < line.runs[ri].glyph_count; gi++) {
      const GLAYINLINE_PlacedGlyph & glyph = line.runs[ri].glyphs[gi];
      if (glyph.cluster == 4) a_glyph = &glyph;
      if (glyph.cluster == 2) base_edge_glyph = &glyph;
    }
  }
  ASSERT_NE(a_glyph, nullptr);
  ASSERT_NE(base_edge_glyph, nullptr);
  EXPECT_EQ(line.annotations[0].box.x, a_glyph->pen_x + a_glyph->advance);
  EXPECT_EQ(line.annotations[0].box.width, 4 * kLetter);
  EXPECT_EQ(base_edge_glyph->x, line.annotations[0].box.x + kLetter) << "the base is centered under it";
}

TEST(LayoutAnnotation, RubyAutoOverhangReservesTabAdvanceWithoutRejectingLayout) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 1;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "AB";
  ruby.text_length = 2;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  ruby.overhang = GLAYINLINE_RUBY_OVERHANG_AUTO;
  GLAYINLINE_ParagraphOptions options{};
  options.tab_width = kLetter;
  options.annotations = &ruby;
  options.annotation_count = 1;
  Para para("A\tB", {font.face}, options);

  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1600), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].end, 3u);
  EXPECT_EQ(para.layout.lines[0].extent, 3 * kLetter);
}

TEST(LayoutAnnotation, RejectsRangesInsideUtf8AndOverlappingSiblings) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 1;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "A";
  ruby.text_length = 1;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = &ruby;
  options.annotation_count = 1;
  Para split("éA", {font.face}, options);
  EXPECT_EQ(split.created, GLAYINLINE_ERR_INVALID);

  GLAYINLINE_Annotation siblings[2] = {ruby, ruby};
  siblings[0].base_start = 0;
  siblings[0].base_end = 2;
  siblings[1].base_start = 1;
  siblings[1].base_end = 3;
  options.annotations = siblings;
  options.annotation_count = 2;
  Para overlap("ABC", {font.face}, options);
  EXPECT_EQ(overlap.created, GLAYINLINE_ERR_INVALID);

  siblings[0] = ruby;
  siblings[0].base_start = 0;
  siblings[0].base_end = 1;
  siblings[0].merge = true;
  options.annotations = siblings;
  options.annotation_count = 1;
  Para lone_merge("ABC", {font.face}, options);
  EXPECT_EQ(lone_merge.created, GLAYINLINE_OK) << "a level of one merges with nothing";

  siblings[0].merge = false;
  siblings[0].position = GLAYINLINE_ANNOTATION_INTER_CHARACTER;   // ruby's only: no emphasis mark is inter-character
  siblings[0].kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  siblings[0].mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
  Para unsupported_position("ABC", {font.face}, options);
  EXPECT_EQ(unsupported_position.created, GLAYINLINE_ERR_INVALID);
  siblings[0].kind = GLAYINLINE_ANNOTATION_RUBY;
  siblings[0].mark_kind = GLAYINLINE_EMPHASIS_MARK_DEFAULT;

  GLAYINLINE_Annotation child = ruby;
  child.base_start = 0;
  child.base_end = 3;
  child.text = "A";
  child.text_length = 1;
  GLAYINLINE_Annotation grandchild = child;
  grandchild.base_start = 0;
  grandchild.base_end = 1;
  grandchild.text = "B";
  grandchild.position = GLAYINLINE_ANNOTATION_UNDER;
  child.children = &grandchild;
  child.child_count = 1;
  siblings[0].merge = false;
  siblings[0].position = GLAYINLINE_ANNOTATION_OVER;
  siblings[0].group_break = false;
  siblings[0].base_start = 0;
  siblings[0].base_end = 3;
  siblings[0].text = "AB C";   // broken after "AB ", in proportion to the base's "A " of "A B"
  siblings[0].text_length = 4;
  child.base_start = 3;          // over the "C", on the second line
  child.base_end = 4;
  siblings[0].children = &child;
  siblings[0].child_count = 1;
  Para breakable_nested("A B", {font.face}, options);
  ASSERT_EQ(breakable_nested.created, GLAYINLINE_OK);
  grandchild.text = nullptr;
  child.children = nullptr;
  child.text = nullptr;
  siblings[0].children = nullptr;
  siblings[0].style.faces = nullptr;
  ASSERT_EQ(breakable_nested.lay(kLetter), GLAYINLINE_OK);
  ASSERT_EQ(breakable_nested.layout.line_count, 2u);
  ASSERT_EQ(breakable_nested.layout.lines[0].annotation_count, 1u);
  EXPECT_EQ(breakable_nested.layout.lines[0].annotations[0].child_count, 0u);
  ASSERT_EQ(breakable_nested.layout.lines[1].annotation_count, 1u);
  ASSERT_EQ(breakable_nested.layout.lines[1].annotations[0].child_count, 1u);
  EXPECT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].base_start, 3u) << "in the whole annotation text";
  EXPECT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].base_end, 4u);
  ASSERT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].run_count, 1u);
  ASSERT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].runs[0].glyph_count, 1u);
  EXPECT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].runs[0].glyphs[0].glyph, 1u);
  ASSERT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].child_count, 1u);
  EXPECT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].children[0].base_start, 0u);
  EXPECT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].children[0].base_end, 1u);
  ASSERT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].children[0].run_count, 1u);
  ASSERT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].children[0].runs[0].glyph_count, 1u);
  EXPECT_EQ(breakable_nested.layout.lines[1].annotations[0].children[0].children[0].runs[0].glyphs[0].glyph, 2u);
}

TEST(LayoutAnnotation, DoubleSidedRubyAndVerticalTracksUseOppositeSides) {
  Font font({0x65e5, 0x672c, 0x306b, 0x307b, 0x3093, 0x006e, 0x0069, 0x0068, 0x006f});
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation tracks[3]{};
  for (size_t i = 0; i < 3; i++) {
    tracks[i].base_start = 0;
    tracks[i].base_end = 6;
    tracks[i].kind = GLAYINLINE_ANNOTATION_RUBY;
    tracks[i].position = i == 1 ? GLAYINLINE_ANNOTATION_UNDER : GLAYINLINE_ANNOTATION_OVER;
    tracks[i].style.faces = faces;
    tracks[i].style.face_count = 1;
    tracks[i].style.size = kSize;
    tracks[i].text = i == 1 ? "nihon" : i == 2 ? "に" : "にほん";
    tracks[i].text_length = i == 1 ? 5 : i == 2 ? 3 : 9;
    tracks[i].align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
    tracks[i].group_break = true;
  }

  GLAYINLINE_ParagraphOptions options{};
  options.annotations = tracks;
  options.annotation_count = 3;
  Para horizontal("日本", {font.face}, options);
  ASSERT_EQ(horizontal.created, GLAYINLINE_OK);
  ASSERT_EQ(horizontal.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(horizontal.layout.lines[0].annotation_count, 3u);
  GLAYINLINE_Rect base{};
  size_t rect_count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(horizontal.p, &horizontal.layout, 0, 6,
      &base, 1, &rect_count), GLAYINLINE_OK);
  ASSERT_EQ(rect_count, 1u);
  EXPECT_LE(horizontal.layout.lines[0].annotations[0].box.y
      + horizontal.layout.lines[0].annotations[0].box.height, base.y);
  EXPECT_GE(horizontal.layout.lines[0].annotations[1].box.y, base.y + base.height);
  EXPECT_LE(horizontal.layout.lines[0].annotations[2].box.y
      + horizontal.layout.lines[0].annotations[2].box.height,
      horizontal.layout.lines[0].annotations[0].box.y);

  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_WRITING_VERTICAL_LR}) {
    options.writing_mode = mode;
    Para vertical("日本", {font.face}, options);
    ASSERT_EQ(vertical.created, GLAYINLINE_OK);
    ASSERT_EQ(vertical.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(vertical.layout.lines[0].annotation_count, 3u);
    rect_count = 0;
    ASSERT_EQ(glayinline_layout_range_rects(vertical.p, &vertical.layout, 0, 6,
        &base, 1, &rect_count), GLAYINLINE_OK);
    ASSERT_EQ(rect_count, 1u);
    EXPECT_GE(vertical.layout.lines[0].annotations[2].box.x,
        base.x + base.width);
    EXPECT_LE(vertical.layout.lines[0].annotations[1].box.x
        + vertical.layout.lines[0].annotations[1].box.width, base.x);
    EXPECT_LE(vertical.layout.lines[0].annotations[0].box.x
        + vertical.layout.lines[0].annotations[0].box.width,
        vertical.layout.lines[0].annotations[2].box.x);
  }
}

TEST(LayoutAnnotation, WrappedSameSideRubyStacksOnlyEmittedFragments) {
  Font font({0x65e5, 0x672c, 0x8a9e, 0x306b, 0x307b, 0x3093});
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation tracks[2]{};
  for (auto & track : tracks) {
    track.base_start = 0;
    track.base_end = 9;
    track.kind = GLAYINLINE_ANNOTATION_RUBY;
    track.position = GLAYINLINE_ANNOTATION_OVER;
    track.style.faces = faces;
    track.style.face_count = 1;
    track.style.size = kSize;
    track.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
    track.group_break = false;
  }
  tracks[0].text = "にほん";
  tracks[0].text_length = 9;
  tracks[1].text = "日本";
  tracks[1].text_length = 6;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = tracks;
  options.annotation_count = 2;
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB,
          GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_WRITING_VERTICAL_LR}) {
    options.writing_mode = mode;
    Para para("日本語", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(kLetter), GLAYINLINE_OK);
    // Each level is divided at the opportunity nearest the base's share: に, ほ and ん over 日, 本 and 語 one by one;
    // 日本, two over three, at a third and two thirds of its text, nearest to 1 both: 日 over 日, and 本 over 語.
    ASSERT_EQ(para.layout.line_count, 3u);
    ASSERT_EQ(para.layout.lines[0].annotation_count, 2u);
    ASSERT_EQ(para.layout.lines[1].annotation_count, 1u);
    ASSERT_EQ(para.layout.lines[2].annotation_count, 2u);
    for (size_t li = 0; li < 3; li += 2) {
      const GLAYINLINE_Rect first = para.layout.lines[li].annotations[0].box;
      const GLAYINLINE_Rect second = para.layout.lines[li].annotations[1].box;
      if (mode == GLAYINLINE_WRITING_HORIZONTAL_TB) {
        EXPECT_TRUE(first.y + first.height <= second.y
            || second.y + second.height <= first.y);
      }
      else {
        EXPECT_TRUE(first.x + first.width <= second.x
            || second.x + second.width <= first.x);
      }
    }
  }
}

/** The first line of "日本語" with these marks over or under its characters, at a line height multiple. */
static GLAYINLINE_Line markedLine(const Font & font, const std::vector<std::pair<size_t, uint32_t>> & marks,
    double line_height, GLAYINLINE_Layout * layout, GLAYINLINE_Paragraph ** paragraph, bool also_under = false) {
  static const GFNT_Face * faces[1];
  faces[0] = font.face;
  const std::string text = "日本語";
  std::vector<GLAYINLINE_Annotation> tracks;
  for (const auto & [at, kind] : marks) {
    GLAYINLINE_Annotation track{};
    track.base_start = at * 3;
    track.base_end = at * 3 + 3;
    track.kind = static_cast<GLAYINLINE_AnnotationKind>(kind);
    track.position = GLAYINLINE_ANNOTATION_OVER;
    track.style.faces = faces;
    track.style.face_count = 1;
    track.style.size = kSize / 2;
    if (kind == GLAYINLINE_ANNOTATION_RUBY) {
      track.text = "本";   // over 日 or 語: a ruby of its base's own text would be hidden
      track.text_length = 3;
    }
    else {
      track.mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
      track.text = "日";
      track.text_length = 3;
    }
    tracks.push_back(track);
    if (also_under) {
      track.position = GLAYINLINE_ANNOTATION_UNDER;
      tracks.push_back(track);
    }
  }
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  if (line_height) span.style.line_height = {GLAYINLINE_LINE_HEIGHT_MULTIPLE, line_height};
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = tracks.data();
  options.annotation_count = tracks.size();
  EXPECT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &options, nullptr,
      paragraph, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(glayinline_paragraph_layout(*paragraph, GLAYINLINE_UNBOUNDED, layout, nullptr), GLAYINLINE_OK);
  return layout->line_count ? layout->lines[0] : GLAYINLINE_Line{};
}

TEST(LayoutAnnotation, MarksGrowALineByTheFurthestOneAndOnlyPastItsHalfLeading) {
  Font font({0x65e5, 0x672c, 0x8a9e});
  const uint32_t ruby = GLAYINLINE_ANNOTATION_RUBY, emphasis = GLAYINLINE_ANNOTATION_EMPHASIS;
  struct Laid {
    GLAYINLINE_Layout layout{};
    GLAYINLINE_Paragraph * paragraph = nullptr;
    GLAYINLINE_Line line{};
    Laid(const Font & f, const std::vector<std::pair<size_t, uint32_t>> & marks, double height,
        bool also_under = false) {
      line = markedLine(f, marks, height, &layout, &paragraph, also_under);
    }
    ~Laid() {
      glayinline_layout_free(&layout);
      glayinline_paragraph_free(paragraph);
    }
  };
  Laid plain(font, {}, 0), one(font, {{0, ruby}}, 0), two(font, {{0, ruby}, {2, ruby}}, 0);
  Laid marks(font, {{0, emphasis}, {2, emphasis}}, 0), stacked(font, {{0, ruby}, {0, emphasis}}, 0);
  ASSERT_EQ(one.line.annotation_count, 1u);
  const GFNT_F26Dot6 track = one.line.annotations[0].box.height;
  ASSERT_GT(track, 0);
  EXPECT_EQ(one.line.box.height, plain.line.box.height + track);
  EXPECT_EQ(two.line.box.height, one.line.box.height);
  EXPECT_EQ(marks.line.box.height, one.line.box.height);
  EXPECT_EQ(stacked.line.box.height, plain.line.box.height + 2 * track);
  ASSERT_EQ(stacked.line.annotation_count, 2u);
  EXPECT_EQ(stacked.line.annotations[1].box.y + stacked.line.annotations[1].box.height,
      stacked.line.annotations[0].box.y) << "the emphasis mark stands outside the ruby";

  Laid tall_plain(font, {}, 4), tall(font, {{0, ruby}}, 4);
  EXPECT_EQ(tall.line.box.height, tall_plain.line.box.height) << "the half-leading holds the ruby";
  ASSERT_EQ(tall.line.annotation_count, 1u);
  EXPECT_EQ(tall.line.baseline - (tall.line.annotations[0].box.y + track),
      one.line.baseline - (one.line.annotations[0].box.y + track))
      << "the ruby stays against its base, not against the top of the line";

  // CSS Ruby 3.6: no growth while the line is as tall as the base and its ruby together, although the ruby then
  // stands above the line box.
  const double content = plain.line.box.height;
  const double roomy = (content + 1.5 * track) / kSize, tight = (content + 0.5 * track) / kSize;
  Laid between(font, {{0, ruby}}, roomy), short_of(font, {{0, ruby}}, tight);
  EXPECT_NEAR(between.line.box.height, content + 1.5 * track, 1);
  EXPECT_LT(between.line.annotations[0].box.y, between.line.box.y);
  EXPECT_NEAR(short_of.line.box.height, content + track, 1);
  // With ruby on both sides it is the two together that must fit.
  Laid both(font, {{0, ruby}}, roomy, true);
  EXPECT_NEAR(both.line.box.height, content + 2 * track, 1);
  // Emphasis marks affect the line height as ruby does (CSS Text Decoration 4).
  Laid dotted(font, {{0, emphasis}}, roomy), dotted_tight(font, {{0, emphasis}}, tight);
  Laid dotted_both(font, {{0, emphasis}}, roomy, true);
  EXPECT_EQ(dotted.line.box.height, between.line.box.height);
  EXPECT_EQ(dotted_tight.line.box.height, short_of.line.box.height);
  EXPECT_EQ(dotted_both.line.box.height, both.line.box.height);
  // A line height below the content area leaves the base past both sides of the line, and lines alike would overlap
  // by that too: the line grows to the base and its marks together, on the marks' side.
  const double below = (content - track) / kSize;
  Laid low_plain(font, {}, below), low(font, {{0, ruby}}, below), low_dotted(font, {{0, emphasis}}, below);
  Laid low_both(font, {{0, ruby}}, below, true);
  ASSERT_LT(low_plain.line.box.height, content - track / 2);
  EXPECT_NEAR(low.line.box.height, content + track, 1);
  EXPECT_NEAR(low_dotted.line.box.height, content + track, 1);
  EXPECT_NEAR(low_both.line.box.height, content + 2 * track, 1);
  EXPECT_NEAR(low.line.box.y + low.line.box.height - low.line.baseline,
      low_plain.line.box.y + low_plain.line.box.height - low_plain.line.baseline, 1)
      << "the far side keeps its own edge";
}

TEST(LayoutFlow, FullWidthBandMatchesTheExistingLayout) {
  Font font(latin());
  Para para("AB CD EF", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Layout legacy{};
  GLAYINLINE_Layout flow{};
  ASSERT_EQ(glayinline_paragraph_layout(para.p, 800, &legacy, nullptr), GLAYINLINE_OK);
  FlowBands context;
  context.offset = false;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(flow.line_count, legacy.line_count);
  EXPECT_EQ(flow.width, 800);
  EXPECT_EQ(flow.height, legacy.height);
  for (size_t li = 0; li < flow.line_count; ++li) {
    const GLAYINLINE_Line & actual = flow.lines[li];
    const GLAYINLINE_Line & expected = legacy.lines[li];
    EXPECT_EQ(actual.start, expected.start);
    EXPECT_EQ(actual.end, expected.end);
    EXPECT_EQ(actual.extent, expected.extent);
    EXPECT_EQ(actual.baseline, expected.baseline);
    EXPECT_EQ(actual.box.height, expected.box.height);
    ASSERT_EQ(actual.run_count, expected.run_count);
    ASSERT_EQ(actual.runs[0].glyph_count, expected.runs[0].glyph_count);
    for (size_t g = 0; g < actual.runs[0].glyph_count; ++g) {
      EXPECT_EQ(actual.runs[0].glyphs[g].pen_x, expected.runs[0].glyphs[g].pen_x);
      EXPECT_EQ(actual.runs[0].glyphs[g].pen_y, expected.runs[0].glyphs[g].pen_y);
    }
  }
  glayinline_layout_free(&flow);
  glayinline_layout_free(&legacy);
}

TEST(LayoutFlow, TextWrapBalanceUsesRepeatSafeCallbackBands) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions balance_options{};
  balance_options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  const double width = 6 * kLetter + 2 * kSpace;
  Para greedy("AB AB AB AB", {font.face});
  Para balanced("AB AB AB AB", {font.face}, balance_options);
  GLAYINLINE_Layout flow{};
  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, width, &greedy.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(balanced.p, width, &balanced.layout, nullptr), GLAYINLINE_OK);
  FlowBands context;
  context.offset = false;
  context.width = width;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};

  ASSERT_EQ(glayinline_paragraph_layout_flow(balanced.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(flow.line_count, balanced.layout.line_count);
  ASSERT_EQ(flow.line_count, greedy.layout.line_count);
  EXPECT_NE(flow.lines[0].end, greedy.layout.lines[0].end);
  for (size_t i = 0; i < flow.line_count; i++) {
    EXPECT_EQ(flow.lines[i].start, balanced.layout.lines[i].start);
    EXPECT_EQ(flow.lines[i].end, balanced.layout.lines[i].end);
    EXPECT_EQ(flow.lines[i].extent, balanced.layout.lines[i].extent);
  }
  glayinline_layout_free(&flow);
}

TEST(LayoutFlow, TextWrapBalanceKeepsForcedBreakGroupsIndependent) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  const double width = 6 * kLetter + 2 * kSpace;
  Para greedy("AB AB AB AB\nAB AB AB AB", {font.face});
  Para balanced("AB AB AB AB\nAB AB AB AB", {font.face}, options);
  GLAYINLINE_Layout flow{};
  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, width, &greedy.layout, nullptr), GLAYINLINE_OK);
  FlowBands context;
  context.offset = false;
  context.width = width;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};

  ASSERT_EQ(glayinline_paragraph_layout_flow(balanced.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(flow.line_count, greedy.layout.line_count);
  ASSERT_EQ(flow.line_count, 4u);
  EXPECT_NE(flow.lines[0].end, greedy.layout.lines[0].end);
  EXPECT_NE(flow.lines[2].end, greedy.layout.lines[2].end);
  EXPECT_EQ(flow.lines[2].start, 12u);
  glayinline_layout_free(&flow);
}

TEST(LayoutFlow, TextWrapBalanceRetriesHypotheticalLinesAtNextTop) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para("A AB AB AB", {font.face}, options);
  GLAYINLINE_Layout flow{};
  FlowBands context;
  context.offset = false;
  context.width = 2240;
  context.clear_on_height = true;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};

  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
  EXPECT_TRUE(context.saw_clear_retry);
  glayinline_layout_free(&flow);
}

TEST(LayoutFlow, TextWrapPrettyUsesRepeatSafeCallbackBands) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_PRETTY;
  const double width = 6 * kLetter + 2 * kSpace;
  Para greedy("AB AB AB AB", {font.face});
  Para pretty("AB AB AB AB", {font.face}, options);
  GLAYINLINE_Layout flow{};
  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, width, &greedy.layout, nullptr), GLAYINLINE_OK);
  FlowBands context;
  context.offset = false;
  context.width = width;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};

  ASSERT_EQ(glayinline_paragraph_layout_flow(pretty.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(flow.line_count, greedy.layout.line_count);
  EXPECT_NE(flow.lines[0].end, greedy.layout.lines[0].end);
  glayinline_layout_free(&flow);
}

TEST(LayoutFlow, AvoidShortLastLineUsesRepeatSafeCallbackBands) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  const double width = 6 * kLetter + 2 * kSpace;
  Para para("AB AB AB AB", {font.face}, options);
  GLAYINLINE_Layout flow{};
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  FlowBands context;
  context.offset = false;
  context.width = width;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};

  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(flow.line_count, 2u);
  EXPECT_EQ(flow.lines[0].end, 6u);
  EXPECT_EQ(flow.lines[1].start, 6u);
  EXPECT_EQ(flow.lines[1].extent, 4 * kLetter + kSpace);
  glayinline_layout_free(&flow);
}

TEST(LayoutFlow, AvoidShortLastLineBoundsSpeculativeRetries) {
  constexpr size_t word_count = 1000;
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  std::string text;
  text.reserve(word_count * 3);
  for (size_t i = 0; i < word_count; i++) {
    if (i) text.push_back(' ');
    text += "AB";
  }
  Para para(text, {font.face}, options);
  GLAYINLINE_Layout flow{};
  FlowBands context;
  context.offset = false;
  context.width = static_cast<double>(800 * (word_count - 1));
  context.shrink_by_height = true;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};

  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(flow.line_count, 2u);
  EXPECT_LE(context.calls, 520u);
  glayinline_layout_free(&flow);
}

TEST(LayoutFlow, BandOffsetMovesLineBoxAndGlyphs) {
  Font font(latin());
  Para para("AB CD", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  FlowBands context;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].box.x, 64);
  EXPECT_EQ(para.layout.lines[1].box.x, 128);
  EXPECT_EQ(para.layout.lines[0].runs[0].glyphs[0].pen_x, 64);
  EXPECT_EQ(para.layout.lines[1].runs[0].glyphs[0].pen_x, 128);
  GLAYINLINE_Hit hit{};
  GLAYINLINE_Caret caret{};
  EXPECT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 70, 10, &hit), GLAYINLINE_OK);
  EXPECT_EQ(glayinline_layout_caret(para.p, &para.layout, hit.offset, hit.affinity, &caret), GLAYINLINE_OK);
  size_t rect_count = 0;
  EXPECT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 2, nullptr, 0, &rect_count), GLAYINLINE_OK);
  EXPECT_GT(rect_count, 0u);
}

TEST(LayoutFlow, NegativeBandStartFlowsThroughPlacementAndInteractionGeometry) {
  Font font(latin());
  Para para("AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_LineConstraint constraint{nullptr, negative_start_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.box.x, -128);
  ASSERT_GT(line.run_count, 0u);
  ASSERT_GT(line.runs[0].glyph_count, 0u);
  EXPECT_EQ(line.runs[0].glyphs[0].pen_x, -128);
  GLAYINLINE_Hit hit{};
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, -100, line.baseline, &hit), GLAYINLINE_OK);
  EXPECT_EQ(hit.offset, 0u);
  GLAYINLINE_Caret caret{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 0, GLAYINLINE_AFFINITY_DOWNSTREAM, &caret),
      GLAYINLINE_OK);
  EXPECT_EQ(caret.x, -128);
  GLAYINLINE_Rect rect{};
  size_t rect_count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 1, &rect, 1, &rect_count),
      GLAYINLINE_OK);
  ASSERT_EQ(rect_count, 1u);
  EXPECT_EQ(rect.x, -128);
}

TEST(LayoutFlow, RebreaksWhenMeasuredHeightChangesTheBand) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  Para para("AB CD EF", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  FlowBands context;
  context.retry_by_height = true;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 1u);
}

TEST(LayoutFlow, ClearsAnUnbreakableStretchToTheNextBand) {
  Font font(latin());
  Para para("AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  FlowBands context;
  context.clear = true;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].box.y, 1000);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter);
}

TEST(LayoutFlow, FirstAndHangingIndentsChangeTheBandsAndBreaks) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions first{};
  first.text_indent = 200;
  Para para("A B C D E", {font.face}, first);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  FlowBands context;
  context.offset = false;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].box.x, 200);
  EXPECT_EQ(para.layout.lines[0].box.width, 600);
  EXPECT_EQ(para.layout.lines[1].box.x, 0);
  GLAYINLINE_ParagraphOptions fixed_first{};
  fixed_first.text_indent = 200;
  Para fixed("A B C D E", {font.face}, fixed_first);
  ASSERT_EQ(fixed.lay(800), GLAYINLINE_OK);
  ASSERT_GE(fixed.layout.line_count, 2u);
  EXPECT_EQ(fixed.layout.lines[0].box.x, 200);
  EXPECT_EQ(fixed.layout.lines[0].box.width, 600);
  EXPECT_EQ(fixed.layout.lines[1].box.x, 0);

  GLAYINLINE_ParagraphOptions hanging{};
  hanging.text_indent = 200;
  hanging.hanging_indent = true;
  Para hung("A B C D E", {font.face}, hanging);
  ASSERT_EQ(hung.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout_flow(hung.p, &constraint, &hung.layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(hung.layout.line_count, 2u);
  EXPECT_EQ(hung.layout.lines[0].box.x, 0);
  EXPECT_EQ(hung.layout.lines[1].box.x, 200);
  EXPECT_EQ(hung.layout.lines[1].box.width, 600);
}

TEST(LayoutFlow, EachLineIndentsTheLinesAfterForcedBreaksUnderAConstraintToo) {
  // The same paragraph laid out under a constraint of the same width gives the lines, and their indents, that
  // plain layout does, with each of the wrap styles (balance re-measures the lines it considers).
  Font font(latin());
  const std::string text = "AB AB AB AB AB\nAB AB AB AB AB AB";

  for (const double width : {5 * kLetter, 6 * kLetter + 2 * kSpace, 8 * kLetter, 10 * kLetter})
  for (const auto style : {GLAYINLINE_TEXT_WRAP_AUTO, GLAYINLINE_TEXT_WRAP_BALANCE, GLAYINLINE_TEXT_WRAP_PRETTY}) {
    GLAYINLINE_ParagraphOptions each{};
    each.text_indent = 2 * kLetter;
    each.indent_each_line = true;
    each.text_wrap_style = style;
    Para para(text, {font.face}, each);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(width), GLAYINLINE_OK);
    FlowBands context;
    context.offset = false;
    context.width = width;
    GLAYINLINE_LineConstraint constraint{&context, flow_band};
    GLAYINLINE_Layout flow{};
    ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(flow.line_count, para.layout.line_count) << "wrap style " << style;
    ASSERT_GE(flow.line_count, 3u);
    for (size_t i = 0; i < flow.line_count; ++i) {
      const bool after_break = flow.lines[i].start == 0 || text[flow.lines[i].start - 1] == '\n';

      EXPECT_EQ(flow.lines[i].start, para.layout.lines[i].start) << "wrap style " << style << ", line " << i;
      EXPECT_EQ(flow.lines[i].box.x, after_break ? 2 * kLetter : 0) << "wrap style " << style << ", line " << i;
      EXPECT_EQ(para.layout.lines[i].box.x, flow.lines[i].box.x) << "wrap style " << style << ", line " << i;
    }
    glayinline_layout_free(&flow);
  }
}

TEST(LayoutFlow, TheIndentOfARightToLeftParagraphIsFromItsRightEdge) {
  // text-indent is from the start edge, which in a right-to-left paragraph is the right one: the first
  // line's band keeps its left edge and loses the indent at its right, and a start-aligned line ends
  // there. A negative indent pushes that edge out instead; a hanging one moves the later lines.
  Font font(latin());
  for (double indent : {200.0, -100.0}) {
    GLAYINLINE_ParagraphOptions options{};
    options.direction = GFNT_BIDI_RTL;
    options.text_indent = indent;
    Para para("A B C D E", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(800), GLAYINLINE_OK);
    ASSERT_GE(para.layout.line_count, 2u);
    const GLAYINLINE_Line & first = para.layout.lines[0];
    EXPECT_EQ(first.box.x, 0) << indent;
    EXPECT_ON_GRID(first.box.width, 800 - indent, para.p) << indent;
    EXPECT_ON_GRID(first.offset + first.extent, 800 - indent, para.p) << indent;
    const GLAYINLINE_Line & second = para.layout.lines[1];
    EXPECT_EQ(second.box.x, 0) << indent;
    EXPECT_ON_GRID(second.offset + second.extent, 800, para.p) << indent;
  }
  GLAYINLINE_ParagraphOptions hanging{};
  hanging.direction = GFNT_BIDI_RTL;
  hanging.text_indent = 200;
  hanging.hanging_indent = true;
  Para hung("A B C D E", {font.face}, hanging);
  ASSERT_EQ(hung.lay(800), GLAYINLINE_OK);
  ASSERT_GE(hung.layout.line_count, 2u);
  EXPECT_EQ(hung.layout.lines[0].offset + hung.layout.lines[0].extent, 800);
  EXPECT_EQ(hung.layout.lines[1].box.x, 0);
  EXPECT_EQ(hung.layout.lines[1].offset + hung.layout.lines[1].extent, 600);
}

TEST(LayoutFlow, ZeroWidthWithoutALaterBandOverflowsOneStretch) {
  Font font(latin());
  Para para("AB CD", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  FlowBands context;
  context.zero_width = true;
  context.offset = false;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 3u); // The trailing space hangs on the line.
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter);
}

TEST(LayoutFlow, VerticalBandsUseTheAlongLineAxis) {
  Font font(latin());
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_WRITING_VERTICAL_LR,
           GLAYINLINE_WRITING_SIDEWAYS_RL, GLAYINLINE_WRITING_SIDEWAYS_LR}) {
    GLAYINLINE_ParagraphOptions options{};
    options.writing_mode = mode;
    Para para("AB", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    FlowBands context;
    GLAYINLINE_LineConstraint constraint{&context, flow_band};
    ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 1u);
    EXPECT_EQ(para.layout.lines[0].box.height, 800);
    const GLAYINLINE_PlacedGlyph & glyph = para.layout.lines[0].runs[0].glyphs[0];
    EXPECT_GE(glyph.pen_y, para.layout.lines[0].box.y);
    EXPECT_LE(glyph.pen_y, para.layout.lines[0].box.y + para.layout.lines[0].box.height);
  }
}

TEST(LayoutFlow, PropagatesCallbackErrorsAndRejectsInvalidBands) {
  Font font(latin());
  Para para("AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Layout layout{};
  FlowBands context;
  context.result = GLAYINLINE_ERR_OOM;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  EXPECT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &layout, nullptr), GLAYINLINE_ERR_OOM);
  EXPECT_EQ(layout.lines, nullptr);
  context.result = GLAYINLINE_OK;
  context.invalid = true;
  EXPECT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &layout, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(layout.lines, nullptr);
}

TEST(LayoutFlow, BuiltInExclusionsSupportRectanglesCirclesAndPolygons) {
  GLAYINLINE_Exclusion exclusion{};
  GLAYINLINE_Exclusions exclusions{&exclusion, 1, 0, 300};
  GLAYINLINE_Band band{};

  exclusion.shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  exclusion.side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  exclusion.margin = 5;
  exclusion.geometry.rectangle = {10, 10, 20, 30};
  ASSERT_EQ(glayinline_exclusions_band(&exclusions, 15, 10, &band), GLAYINLINE_OK);
  EXPECT_EQ(band.start, 35);
  EXPECT_EQ(band.width, 265);
  EXPECT_EQ(band.next_top, 45);

  exclusion = {};
  exclusion.shape = GLAYINLINE_EXCLUSION_CIRCLE;
  exclusion.side = GLAYINLINE_EXCLUSION_TEXT_LEFT;
  exclusion.geometry.circle = {{100, 50}, 20};
  ASSERT_EQ(glayinline_exclusions_band(&exclusions, 50, 0, &band), GLAYINLINE_OK);
  EXPECT_EQ(band.start, 0);
  EXPECT_EQ(band.width, 80);

  const GLAYINLINE_FlowPoint points[] = {{0, 0}, {100, 0}, {50, 100}};
  exclusion = {};
  exclusion.shape = GLAYINLINE_EXCLUSION_POLYGON;
  exclusion.side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  exclusion.geometry.polygon = {points, 3};
  ASSERT_EQ(glayinline_exclusions_band(&exclusions, 50, 0, &band), GLAYINLINE_OK);
  EXPECT_EQ(band.start, 75);
  EXPECT_EQ(band.width, 225);
  EXPECT_EQ(band.next_top, 100);
}

TEST(LayoutFlow, BuiltInExclusionsRechecksAtNearestBlockerBoundary) {
  GLAYINLINE_Exclusion items[2]{};
  items[0].shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  items[0].side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  items[0].geometry.rectangle = {10, 10, 20, 10};
  items[1].shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  items[1].side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  items[1].geometry.rectangle = {30, 10, 20, 30};
  GLAYINLINE_Exclusions exclusions{items, 2, 0, 300};
  GLAYINLINE_Band band{};

  ASSERT_EQ(glayinline_exclusions_band(&exclusions, 12, 2, &band), GLAYINLINE_OK);
  EXPECT_EQ(band.start, 50);
  EXPECT_EQ(band.next_top, 20);
  ASSERT_EQ(glayinline_exclusions_band(&exclusions, band.next_top, 10, &band), GLAYINLINE_OK);
  EXPECT_EQ(band.start, 50);
  EXPECT_EQ(band.next_top, 40);
}

TEST(LayoutFlow, ParagraphClearsSuccessiveTooNarrowExclusionBands) {
  GLAYINLINE_Exclusion items[2]{};
  items[0].shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  items[0].side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  items[0].geometry.rectangle = {0, 0, 750, 800};
  items[1].shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  items[1].side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  items[1].geometry.rectangle = {0, 800, 750, 800};
  GLAYINLINE_Exclusions exclusions{items, 2, 0, 1000};
  GLAYINLINE_LineConstraint constraint{&exclusions, glayinline_exclusions_band};
  Font font(latin());
  Para para("AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].box.y, 1600);
  EXPECT_EQ(para.layout.lines[0].start, 0u);
  EXPECT_EQ(para.layout.lines[0].end, 2u);
}

TEST(LayoutColumns, BalanceSplitsWholeLinesAcrossEqualColumns) {
  Font font(latin());
  Para para("A\nB\nC\nD", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 1280;
  options.count = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  EXPECT_TRUE(columns.complete);
  EXPECT_EQ(columns.next_byte, 7u);
  EXPECT_EQ(columns.column_count, 2u);
  ASSERT_EQ(columns.layout.line_count, 4u);
  ASSERT_NE(columns.column_line_starts, nullptr);
  EXPECT_EQ(columns.column_line_starts[0], 0u);
  EXPECT_EQ(columns.column_line_starts[1], 2u);
  EXPECT_EQ(columns.column_line_starts[2], 4u);
  EXPECT_EQ(columns.layout.lines[0].box.x, 0);
  EXPECT_EQ(columns.layout.lines[0].box.y, 0);
  EXPECT_EQ(columns.layout.lines[1].box.y, 640);
  EXPECT_EQ(columns.layout.lines[2].box.x, 640);
  EXPECT_EQ(columns.layout.lines[2].box.y, 0);
  EXPECT_EQ(columns.layout.width, 1280);
  EXPECT_EQ(columns.layout.height, 1280);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, BalanceMinimizesUnequalLineBoxHeights) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan spans[4]{};
  const size_t lengths[] = {2, 2, 2, 1};
  const double heights[] = {10 * 64, 30 * 64, 10 * 64, 30 * 64};
  for (size_t i = 0; i < 4; i++) {
    spans[i].length = lengths[i];
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = kSize;
    spans[i].style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
    spans[i].style.line_height.value = heights[i];
  }
  Para para("A\nB\nC\nD", {spans[0], spans[1], spans[2], spans[3]});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 100 * 64;
  options.count = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(columns.complete);
  ASSERT_EQ(columns.layout.line_count, 4u);
  EXPECT_EQ(columns.column_line_starts[1], 2u);
  EXPECT_EQ(columns.column_line_starts[2], 4u);
  EXPECT_EQ(columns.layout.lines[0].box.height, 10 * 64);
  EXPECT_EQ(columns.layout.lines[1].box.height, 30 * 64);
  EXPECT_EQ(columns.layout.lines[2].box.height, 10 * 64);
  EXPECT_EQ(columns.layout.lines[3].box.height, 30 * 64);
  glayinline_column_layout_free(&columns);

  const double minimax_heights[] = {40 * 64, 10 * 64, 10 * 64, 10 * 64};
  for (size_t i = 0; i < 4; i++) spans[i].style.line_height.value = minimax_heights[i];
  Para minimax("A\nB\nC\nD", {spans[0], spans[1], spans[2], spans[3]});
  ASSERT_EQ(minimax.created, GLAYINLINE_OK);
  options.orphans = 1;
  options.widows = 1;
  options.block_extent = 100 * 64;
  ASSERT_EQ(glayinline_paragraph_layout_columns(minimax.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(columns.complete);
  ASSERT_EQ(columns.column_line_starts[1], 1u);
  ASSERT_EQ(columns.column_line_starts[2], 4u);
  EXPECT_EQ(columns.layout.lines[0].box.height, 40 * 64);
  EXPECT_EQ(columns.layout.lines[1].box.height + columns.layout.lines[2].box.height
      + columns.layout.lines[3].box.height, 30 * 64);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, HorizontalRtlProgressesFromTheRightmostColumn) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions paragraph_options{};
  paragraph_options.direction = GFNT_BIDI_RTL;
  Para para("A\nB\nC\nD", {font.face}, paragraph_options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 1280;
  options.inline_gap = 64;
  options.count = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(columns.complete);
  ASSERT_EQ(columns.layout.line_count, 4u);
  EXPECT_EQ(columns.layout.lines[0].box.x, 704);
  EXPECT_EQ(columns.layout.lines[1].box.x, 704);
  EXPECT_EQ(columns.layout.lines[2].box.x, 0);
  EXPECT_EQ(columns.layout.lines[3].box.x, 0);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, BalanceDoesNotTreatOversizedLineProgressAsAValidSmallerExtent) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 2 * kSize;
  Para para("A\nB", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 640;
  options.count = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(columns.complete);
  ASSERT_EQ(columns.layout.line_count, 2u);
  EXPECT_GT(columns.layout.lines[0].box.height, options.block_extent);
  EXPECT_GT(columns.layout.lines[1].box.height, options.block_extent);
  EXPECT_EQ(columns.column_line_starts[1], 1u);
  EXPECT_EQ(columns.column_line_starts[2], 2u);
  glayinline_column_layout_free(&columns);

  /* Balance may choose a smaller extent only when every line box fits that
   * extent. Overflow=error continues to judge against the configured extent. */
  options.overflow = GLAYINLINE_COLUMN_OVERFLOW_ERROR;
  EXPECT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(columns.layout.line_count, 0u);
}

TEST(LayoutColumns, BalanceKeepsConfiguredExtentWhenContentNeedsContinuation) {
  Font font(latin());
  Para para("A\nB\nC\nD\nE", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 640;
  options.count = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  EXPECT_FALSE(columns.complete);
  ASSERT_EQ(columns.layout.line_count, 2u);
  EXPECT_EQ(columns.column_line_starts[0], 0u);
  EXPECT_EQ(columns.column_line_starts[1], 1u);
  EXPECT_EQ(columns.column_line_starts[2], 2u);
  EXPECT_EQ(columns.next_byte, 4u);
  EXPECT_EQ(columns.layout.height, options.block_extent);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, NestedRubyCoordinatesShiftWithTheirSecondColumnBase) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 2;
  ruby.base_end = 3;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "A";
  ruby.text_length = 1;
  ruby.group_break = true;
  GLAYINLINE_Annotation nested{};
  nested.base_start = 0;
  nested.base_end = 1;
  nested.kind = GLAYINLINE_ANNOTATION_RUBY;
  nested.position = GLAYINLINE_ANNOTATION_UNDER;
  nested.style = ruby.style;
  nested.text = "B";
  nested.text_length = 1;
  ruby.children = &nested;
  ruby.child_count = 1;
  GLAYINLINE_ParagraphOptions paragraph_options{};
  paragraph_options.annotations = &ruby;
  paragraph_options.annotation_count = 1;
  Para para("A\nB", {font.face}, paragraph_options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);

  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 3 * 640;
  options.count = 2;
  options.fill = GLAYINLINE_COLUMN_FILL_AUTO;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(columns.complete);
  ASSERT_EQ(columns.column_line_starts[1], 1u);
  const GLAYINLINE_Line & line = columns.layout.lines[1];
  ASSERT_EQ(line.annotation_count, 1u);
  const GLAYINLINE_LineAnnotation & top = line.annotations[0];
  ASSERT_EQ(top.child_count, 1u);
  ASSERT_EQ(top.run_count, 1u);
  ASSERT_EQ(top.runs[0].glyph_count, 1u);
  const GLAYINLINE_LineAnnotation & child = top.children[0];
  ASSERT_EQ(child.run_count, 1u);
  ASSERT_EQ(child.runs[0].glyph_count, 1u);
  EXPECT_EQ(top.box.x, options.inline_size);
  EXPECT_EQ(top.runs[0].pos, options.inline_size);
  EXPECT_EQ(top.runs[0].glyphs[0].x, options.inline_size);
  EXPECT_EQ(child.box.x, options.inline_size);
  EXPECT_EQ(child.runs[0].pos, options.inline_size);
  EXPECT_EQ(child.runs[0].glyphs[0].x, options.inline_size);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, AutoReportsTheFirstByteThatDidNotFit) {
  Font font(latin());
  Para para("A\nB\nC\nD", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 640;
  options.count = 2;
  options.fill = GLAYINLINE_COLUMN_FILL_AUTO;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  EXPECT_FALSE(columns.complete);
  EXPECT_EQ(columns.next_byte, 4u);
  ASSERT_EQ(columns.layout.line_count, 2u);
  EXPECT_EQ(columns.column_line_starts[1], 1u);
  EXPECT_EQ(columns.column_line_starts[2], 2u);
  EXPECT_EQ(columns.layout.lines[1].box.x, 640);
  EXPECT_EQ(columns.layout.lines[1].box.y, 0);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, AutoHonorsWidowsWhenAWholeLineCanMove) {
  Font font(latin());
  Para para("A\nB\nC\nD", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 3 * 640;
  options.count = 2;
  options.fill = GLAYINLINE_COLUMN_FILL_AUTO;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(columns.complete);
  EXPECT_EQ(columns.column_line_starts[1], 2u);
  EXPECT_EQ(columns.column_line_starts[2], 4u);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, AutoHonorsConfiguredOrphansAndWidows) {
  Font font(latin());
  Para para("A\nB\nC\nD\nE", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 3 * 640;
  options.count = 2;
  options.fill = GLAYINLINE_COLUMN_FILL_AUTO;
  options.orphans = 3;
  options.widows = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(columns.complete);
  EXPECT_EQ(columns.column_line_starts[1], 3u);
  EXPECT_EQ(columns.column_line_starts[2], 5u);
  glayinline_column_layout_free(&columns);

  Para impossible("A\nB\nC\nD", {font.face});
  ASSERT_EQ(impossible.created, GLAYINLINE_OK);
  options.block_extent = 3 * 640;
  GLAYINLINE_ColumnLayout conflict{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(impossible.p, &options, &conflict, nullptr), GLAYINLINE_OK);
  ASSERT_TRUE(conflict.complete);
  EXPECT_EQ(conflict.column_line_starts[1], 3u)
      << "preserve the configured orphan count when four lines cannot satisfy 3/2";
  EXPECT_EQ(conflict.column_line_starts[2], 4u);
  glayinline_column_layout_free(&conflict);
}

TEST(LayoutColumns, TheColumnStartsAreFreedWithTheLayout) {
  Font font(latin());
  glayinlinetest::FailingAllocator counting(static_cast<size_t>(-1));
  const std::string text = "AB CD EF";
  GLAYINLINE_TextSpan span{};
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_Paragraph * p = nullptr;

  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr, counting.get(), &p, nullptr),
      GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 1000;
  options.block_extent = 100000;
  options.count = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(p, &options, &columns, nullptr), GLAYINLINE_OK);
  glayinline_column_layout_free(&columns);
  glayinline_paragraph_free(p);
  EXPECT_EQ(counting.live(), 0u) << "a block was left behind";
}

TEST(LayoutColumns, OversizedFirstLineMakesProgressUnlessConfiguredToError) {
  Font font(latin());
  Para para("A", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 100;
  options.count = 1;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  EXPECT_TRUE(columns.complete);
  ASSERT_EQ(columns.layout.line_count, 1u);
  EXPECT_GT(columns.layout.lines[0].box.height, options.block_extent);
  glayinline_column_layout_free(&columns);
  options.overflow = GLAYINLINE_COLUMN_OVERFLOW_ERROR;
  EXPECT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(columns.layout.line_count, 0u);
}

TEST(LayoutColumns, OverflowErrorIgnoresLinesThatWillNotBePlaced) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan spans[2]{};
  spans[0].length = 2;
  spans[0].style.faces = faces;
  spans[0].style.face_count = 1;
  spans[0].style.size = kSize;
  spans[1].length = 1;
  spans[1].style.faces = faces;
  spans[1].style.face_count = 1;
  spans[1].style.size = 30 * 64;
  Para para("A\nB", {spans[0], spans[1]});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 640;
  options.count = 1;
  options.fill = GLAYINLINE_COLUMN_FILL_AUTO;
  options.overflow = GLAYINLINE_COLUMN_OVERFLOW_ERROR;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  EXPECT_FALSE(columns.complete);
  ASSERT_EQ(columns.layout.line_count, 1u);
  EXPECT_EQ(columns.next_byte, 2u);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, MaxLinesIsAllowedUnlessItActuallyTruncates) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions paragraph_options{};
  paragraph_options.max_lines = 4;
  Para fits("A", {font.face}, paragraph_options);
  ASSERT_EQ(fits.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 640;
  options.count = 1;
  GLAYINLINE_ColumnLayout columns{};
  EXPECT_EQ(glayinline_paragraph_layout_columns(fits.p, &options, &columns, nullptr), GLAYINLINE_OK);
  glayinline_column_layout_free(&columns);

  paragraph_options.max_lines = 1;
  Para truncates("A\nB", {font.face}, paragraph_options);
  ASSERT_EQ(truncates.created, GLAYINLINE_OK);
  EXPECT_EQ(glayinline_paragraph_layout_columns(truncates.p, &options, &columns, nullptr),
      GLAYINLINE_ERR_INVALID);
}

TEST(LayoutColumns, RejectsUnknownPoliciesWithoutWritingOutput) {
  Font font(latin());
  Para para("A", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 640;
  options.count = 1;
  options.fill = static_cast<GLAYINLINE_ColumnFill>(-1);
  GLAYINLINE_ColumnLayout output{};
  output.next_byte = 123;
  EXPECT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &output, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(output.next_byte, 123u);
  options.fill = GLAYINLINE_COLUMN_FILL_BALANCE;
  options.overflow = static_cast<GLAYINLINE_ColumnOverflow>(-1);
  EXPECT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &output, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(output.next_byte, 123u);
}

TEST(LayoutColumns, VerticalWritingKeepsInlineProgressionAcrossFragments) {
  Font font({0x4E00, 0x4E8C, 0x4E09, 0x56DB});
  GLAYINLINE_ParagraphOptions paragraph_options{};
  paragraph_options.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
  Para para("一二三四", {font.face}, paragraph_options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 640;
  options.count = 4;
  options.fill = GLAYINLINE_COLUMN_FILL_AUTO;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  EXPECT_TRUE(columns.complete);
  ASSERT_EQ(columns.layout.line_count, 4u);
  EXPECT_EQ(columns.column_line_starts[1], 1u);
  EXPECT_EQ(columns.column_line_starts[4], 4u);
  EXPECT_EQ(columns.layout.lines[1].box.y - columns.layout.lines[0].box.y, 640);
  EXPECT_EQ(columns.layout.width, 640);
  EXPECT_EQ(columns.layout.height, 640);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutColumns, VerticalRlRestartsBlockPositionsInEachInlineFragment) {
  Font font({0x4E00, 0x4E8C, 0x4E09, 0x56DB});
  GLAYINLINE_ParagraphOptions paragraph_options{};
  paragraph_options.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
  Para para("一\n二\n三\n四", {font.face}, paragraph_options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 40 * 64;
  options.block_extent = 40 * 64;
  options.count = 2;
  options.fill = GLAYINLINE_COLUMN_FILL_BALANCE;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(columns.layout.line_count, 4u);
  ASSERT_EQ(columns.column_line_starts[1], 2u);
  EXPECT_GT(columns.layout.lines[0].box.x, columns.layout.lines[1].box.x);
  EXPECT_EQ(columns.layout.lines[0].box.y / 64, 0);
  EXPECT_EQ(columns.layout.lines[1].box.y / 64, 0);
  EXPECT_EQ(columns.layout.lines[2].box.x, columns.layout.lines[0].box.x);
  EXPECT_EQ(columns.layout.lines[3].box.x, columns.layout.lines[1].box.x);
  EXPECT_EQ(columns.layout.lines[2].box.y / 64, 40);
  EXPECT_EQ(columns.layout.lines[3].box.y / 64, 40);
  glayinline_column_layout_free(&columns);
}

TEST(LayoutFlow, BuiltInExclusionsClearAtTheirExactBottomEdge) {
  GLAYINLINE_Exclusion item{};
  item.shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  item.side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  item.geometry.rectangle = {10, 10, 20, 10};
  GLAYINLINE_Exclusions exclusions{&item, 1, 0, 300};
  GLAYINLINE_Band band{};

  ASSERT_EQ(glayinline_exclusions_band(&exclusions, 20, 4, &band), GLAYINLINE_OK);
  EXPECT_EQ(band.start, 0);
  EXPECT_EQ(band.width, 300);
  EXPECT_EQ(band.next_top, 20);
}

TEST(LayoutFlow, ExclusionsOutsideContainerDoNotTriggerClearing) {
  GLAYINLINE_Exclusion items[2]{};
  items[0].shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  items[0].side = GLAYINLINE_EXCLUSION_TEXT_RIGHT;
  items[0].geometry.rectangle = {0, 10, 10, 30};
  items[1].shape = GLAYINLINE_EXCLUSION_RECTANGLE;
  items[1].side = GLAYINLINE_EXCLUSION_TEXT_LEFT;
  items[1].geometry.rectangle = {400, 10, 20, 30};
  GLAYINLINE_Exclusions exclusions{items, 2, 20, 300};
  GLAYINLINE_Band band{};

  ASSERT_EQ(glayinline_exclusions_band(&exclusions, 15, 10, &band), GLAYINLINE_OK);
  EXPECT_EQ(band.start, 20);
  EXPECT_EQ(band.width, 300);
  EXPECT_EQ(band.next_top, 15);
}

TEST(LayoutFlow, BuiltInExclusionsRejectInvalidGeometry) {
  GLAYINLINE_Exclusion exclusion{};
  exclusion.shape = GLAYINLINE_EXCLUSION_CIRCLE;
  exclusion.geometry.circle.radius = -1;
  GLAYINLINE_Exclusions exclusions{&exclusion, 1, 0, 300};
  GLAYINLINE_Band band{};
  EXPECT_EQ(glayinline_exclusions_band(&exclusions, 0, 10, &band), GLAYINLINE_ERR_INVALID);
}

TEST(LayoutLineBox, AFaceWhoseMetricsCannotBeReadIsReportedNotZeroed) {
  // A paragraph used to take a failed metrics read for zero ascent and descent (or a guessed x-height) and lay
  // out silently. It is font's error, with font's diagnostic: an OS/2 table cut short (corrupt), and the
  // `typo` metrics asked of a face with no OS/2 at all (unsupported).
  struct Case {
    bool cut_os2;
    GFNT_LineMetricsPolicy policy;
    GLAYINLINE_Result want;
    GFNT_Result font_result;
  };
  for (const Case c : {Case{true, GFNT_LINE_METRICS_FONT, GLAYINLINE_ERR_CORRUPT, GFNT_ERR_CORRUPT},
           Case{false, GFNT_LINE_METRICS_TYPO, GLAYINLINE_ERR_UNSUPPORTED, GFNT_ERR_UNSUPPORTED}}) {
    const std::vector<glayinlinetest::Segment4> segments = {{'A', 'A', static_cast<int16_t>(1 - 'A'), {}},
        {0xFFFF, 0xFFFF, 1, {}}};
    std::vector<glayinlinetest::Table> tables = {
        {GFNT_TAG('h', 'e', 'a', 'd'), glayinlinetest::build_head(1000, 0)},
        {GFNT_TAG('h', 'h', 'e', 'a'), glayinlinetest::build_hhea(800, -200, 0, 2)},
        {GFNT_TAG('h', 'm', 't', 'x'), glayinlinetest::build_hmtx({{500, 0}, {600, 0}})},
        {GFNT_TAG('m', 'a', 'x', 'p'), glayinlinetest::build_maxp(2)},
        {GFNT_TAG('c', 'm', 'a', 'p'),
            glayinlinetest::build_cmap({{3, 1, glayinlinetest::build_cmap_format4(segments)}})},
    };
    if (c.cut_os2) {
      tables.push_back({GFNT_TAG('O', 'S', '/', '2'), {0x00, 0x04, 0x01, 0xF4, 0x01, 0x90}});
    }
    const std::vector<uint8_t> bytes = glayinlinetest::build_sfnt(GFNT_FLAVOUR_TRUETYPE, tables);
    GFNT_Blob * blob = nullptr;
    GFNT_Face * face = nullptr;
    ASSERT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr, nullptr, &blob,
                  nullptr), GFNT_OK);
    ASSERT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
    const GFNT_Face * faces[1] = {face};
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.line_metrics = c.policy;
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Error error{};
    EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, nullptr, nullptr, &p, &error), c.want);
    EXPECT_EQ(error.font.result, c.font_result);
    EXPECT_EQ(error.font.table, GFNT_TAG('O', 'S', '/', '2'));
    glayinline_paragraph_free(p);
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
}

TEST(LayoutLineBox, ExplicitLengthLineHeightCentersLeadingAroundTheBaseline) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 1;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 20 * 64;
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 20 * 64 + 3};
  Para para("A", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, nullptr), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_ON_GRID(line.box.height, 20 * 64 + 3, para.p);
  EXPECT_DOUBLE_EQ(line.ascent + line.descent, line.box.height);
  EXPECT_EQ(line.ascent, 16 * 64);
  EXPECT_ON_GRID(line.descent, 4 * 64 + 3, para.p);
  EXPECT_EQ(line.runs[0].glyphs[0].y, line.baseline);
}

TEST(LayoutLineBox, MultipleLineHeightUsesFontSizeDespiteLineGap) {
  Font font(latin(), false, 0, 300);
  const GFNT_Face * faces[] = {font.face};
  GFNT_LineMetrics metrics{};
  ASSERT_EQ(gfnt_face_line_metrics(font.face, GFNT_LINE_METRICS_FONT, nullptr,
              &metrics, nullptr), GLAYINLINE_OK);
  ASSERT_GT(metrics.line_gap, 0);
  GLAYINLINE_TextSpan span{};
  span.length = 1;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 20 * 64;
  span.style.line_metrics = GFNT_LINE_METRICS_FONT;
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_MULTIPLE, 1.5};
  Para para("A", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].box.height, 30 * 64);
}

TEST(LayoutLineBox, StrutContributesToSmallAndEmptyLines) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan large{}, small{};
  large.length = 1;
  large.style.faces = faces;
  large.style.face_count = 1;
  large.style.size = 20 * 64;
  large.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 60 * 64};
  small = large;
  small.length = 4;
  small.style.size = 10 * 64;
  small.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 10 * 64};
  GLAYINLINE_ParagraphOptions options{};
  options.strut = true;
  Para para("A\n\nB\n", {large, small}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, nullptr), GLAYINLINE_OK);
  GLAYINLINE_ParagraphOptions no_strut{};
  Para without("A\n\nB\n", {large, small}, no_strut);
  ASSERT_EQ(without.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(without.p, GLAYINLINE_UNBOUNDED, &without.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 4u);
  EXPECT_EQ(para.layout.lines[1].box.height, 60 * 64);
  EXPECT_EQ(para.layout.lines[2].box.height, 60 * 64);
  EXPECT_EQ(para.layout.lines[3].box.height, 60 * 64);
  EXPECT_GT(para.layout.lines[1].box.height, without.layout.lines[1].box.height);
  EXPECT_GT(para.layout.lines[2].box.height, without.layout.lines[2].box.height);
  EXPECT_GT(para.layout.lines[3].box.height, without.layout.lines[3].box.height);
  const GLAYINLINE_PlacedGlyph * strut_glyph = nullptr, * plain_glyph = nullptr;
  for (size_t r = 0; r < para.layout.lines[2].run_count; r++) {
    for (size_t g = 0; g < para.layout.lines[2].runs[r].glyph_count; g++) {
      if (para.layout.lines[2].runs[r].glyphs[g].cluster == 3) {
        strut_glyph = &para.layout.lines[2].runs[r].glyphs[g];
      }
    }
  }
  for (size_t r = 0; r < without.layout.lines[2].run_count; r++) {
    for (size_t g = 0; g < without.layout.lines[2].runs[r].glyph_count; g++) {
      if (without.layout.lines[2].runs[r].glyphs[g].cluster == 3) {
        plain_glyph = &without.layout.lines[2].runs[r].glyphs[g];
      }
    }
  }
  ASSERT_NE(strut_glyph, nullptr);
  ASSERT_NE(plain_glyph, nullptr);
  EXPECT_NE(strut_glyph->y, plain_glyph->y);
}

TEST(LayoutLineBox, TopAndBottomAlignmentUnionMixedSizeInlineBoxes) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan small{}, large{};
  small.length = large.length = 1;
  small.style.faces = large.style.faces = faces;
  small.style.face_count = large.style.face_count = 1;
  small.style.size = 10 * 64;
  large.style.size = 20 * 64;
  for (const auto & [align, expected_shift] : {
           std::pair{GLAYINLINE_BASELINE_SHIFT_TOP, 8 * 64},
           std::pair{GLAYINLINE_BASELINE_SHIFT_BOTTOM, -2 * 64}}) {
    large.style.baseline_shift = align;
    Para para("AB", {small, large});
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, nullptr), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.run_count, 2u);
    EXPECT_EQ(line.box.height, 20 * 64);
    EXPECT_EQ(line.runs[1].glyphs[0].y - line.runs[0].glyphs[0].y, expected_shift);
  }
}

TEST(LayoutLineBox, MiddleUsesOs2XHeightRatherThanParentAscent) {
  Font font(latin(), false, 300);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan baseline{}, middle{};
  baseline.length = middle.length = 1;
  baseline.style.faces = middle.style.faces = faces;
  baseline.style.face_count = middle.style.face_count = 1;
  baseline.style.size = middle.style.size = 20 * 64;
  middle.style.alignment = GLAYINLINE_ALIGNMENT_MIDDLE;
  Para para("AB", {baseline, middle});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.lines[0].run_count, 2u);
  EXPECT_EQ(para.layout.lines[0].runs[1].glyphs[0].y
      - para.layout.lines[0].runs[0].glyphs[0].y, 3 * 64);
}

TEST(LayoutLineBox, AlignmentAndBaselineShiftApplyTogether) {
  Font font(latin(), false, 300);
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan first{}, second{};
  first.length = second.length = 1;
  first.style.faces = second.style.faces = faces;
  first.style.face_count = second.style.face_count = 1;
  first.style.size = 20 * 64;
  second.style.size = 16 * 64;
  /* The second glyph's offset from the first, under one alignment and one shift. */
  auto offset = [&](GLAYINLINE_Alignment alignment, GLAYINLINE_BaselineShift shift, double value) {
    second.style.alignment = alignment;
    second.style.baseline_shift = shift;
    second.style.baseline_shift_value = value;
    Para para("AB", {first, second});
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, nullptr), GLAYINLINE_OK);
    return para.layout.lines[0].runs[1].glyphs[0].y - para.layout.lines[0].runs[0].glyphs[0].y;
  };
  for (GLAYINLINE_Alignment alignment : {GLAYINLINE_ALIGNMENT_TEXT_TOP, GLAYINLINE_ALIGNMENT_TEXT_BOTTOM,
           GLAYINLINE_ALIGNMENT_MIDDLE}) {
    SCOPED_TRACE(alignment);
    const double alone = offset(alignment, GLAYINLINE_BASELINE_SHIFT_NONE, 0);
    EXPECT_NE(alone, 0) << "the alignment must move the glyph for the sum to show anything";
    // Positive raises, and y grows downward.
    EXPECT_EQ(offset(alignment, GLAYINLINE_BASELINE_SHIFT_LENGTH, 5 * 64), alone - 5 * 64);
    // top is against the line box: the alignment is not used.
    EXPECT_EQ(offset(alignment, GLAYINLINE_BASELINE_SHIFT_TOP, 0),
        offset(GLAYINLINE_ALIGNMENT_BASELINE, GLAYINLINE_BASELINE_SHIFT_TOP, 0));
  }
}

TEST(LayoutLineBox, BaselineShiftMovesGlyphsAcrossTheLineAxisInEveryWritingMode) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan base{}, raised{};
  base.length = raised.length = 1;
  base.style.faces = raised.style.faces = faces;
  base.style.face_count = raised.style.face_count = 1;
  base.style.size = raised.style.size = kSize;
  raised.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  raised.style.baseline_shift_value = 64;
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL,
           GLAYINLINE_WRITING_VERTICAL_LR, GLAYINLINE_WRITING_SIDEWAYS_RL, GLAYINLINE_WRITING_SIDEWAYS_LR}) {
    GLAYINLINE_ParagraphOptions options{};
    options.writing_mode = mode;
    Para para("AB", {base, raised}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, nullptr), GLAYINLINE_OK);
    const GLAYINLINE_PlacedGlyph & a = para.layout.lines[0].runs[0].glyphs[0];
    const GLAYINLINE_PlacedGlyph & b = para.layout.lines[0].runs[1].glyphs[0];
    if (mode == GLAYINLINE_WRITING_HORIZONTAL_TB) EXPECT_EQ(std::abs(a.y - b.y), 64);
    else EXPECT_EQ(std::abs(b.pen_x - a.pen_x), 64);
  }
}

TEST(LayoutLineBox, RangeRectPreservesNegativeDescentFromLargeBaselineShift) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan raised{};
  raised.length = 2;
  raised.style.faces = faces;
  raised.style.face_count = 1;
  raised.style.size = kSize;
  raised.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  raised.style.baseline_shift_value = 30 * 64;
  Para para("AB", {raised});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_LT(para.layout.lines[0].descent, 0);

  GLAYINLINE_Rect rect{};
  size_t count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 2, &rect, 1, &count), GLAYINLINE_OK);
  ASSERT_EQ(count, 1u);
  EXPECT_EQ(rect.y, para.layout.lines[0].box.y);
  EXPECT_EQ(rect.height, para.layout.lines[0].box.height);
}

TEST(LayoutLineBox, RangeRectPreservesNegativeAscentFromLargeBaselineShift) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan lowered{};
  lowered.length = 2;
  lowered.style.faces = faces;
  lowered.style.face_count = 1;
  lowered.style.size = kSize;
  lowered.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  lowered.style.baseline_shift_value = -30 * 64;
  Para para("AB", {lowered});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_LT(para.layout.lines[0].ascent, 0);

  GLAYINLINE_Rect rect{};
  size_t count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 2, &rect, 1, &count), GLAYINLINE_OK);
  ASSERT_EQ(count, 1u);
  EXPECT_EQ(rect.y, para.layout.lines[0].box.y);
  EXPECT_EQ(rect.height, para.layout.lines[0].box.height);
}

TEST(LayoutLineBox, InvalidSelectorsAreRejectedAtParagraphCreation) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 1;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.line_height.kind = static_cast<GLAYINLINE_LineHeightKind>(99);
  GLAYINLINE_Paragraph * paragraph = nullptr;
  EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, nullptr, nullptr, &paragraph, nullptr),
      GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(paragraph, nullptr);
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, -1};
  EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, nullptr, nullptr, &paragraph, nullptr),
      GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(paragraph, nullptr);
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_NORMAL, 0};
  span.style.baseline_shift = static_cast<GLAYINLINE_BaselineShift>(99);
  EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, nullptr, nullptr, &paragraph, nullptr),
      GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(paragraph, nullptr);
}

TEST(LayoutLineBox, ComputedMetricsOutsidePublicRangeAreRejected) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan spans[2]{};
  spans[0].length = spans[1].length = 1;
  spans[0].style.faces = spans[1].style.faces = faces;
  spans[0].style.face_count = spans[1].style.face_count = 1;
  spans[0].style.size = spans[1].style.size = kSize;
  // A multiple past what the engine holds, and a span so much larger than the other that the smaller one
  // is nothing on the paragraph's grid: both outside the range, refused as limits.
  spans[1].style.line_height = {GLAYINLINE_LINE_HEIGHT_MULTIPLE, 1e9};
  spans[1].style.size = 65537;
  GLAYINLINE_Paragraph * paragraph = nullptr;
  EXPECT_EQ(glayinlinetest::create_in_64ths("AB", 2, spans, 2, nullptr, nullptr, &paragraph, nullptr),
      GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(paragraph, nullptr);

  paragraph = nullptr;
  spans[1].style.line_height = {GLAYINLINE_LINE_HEIGHT_NORMAL, 0};
  spans[1].style.size = 1e300;
  EXPECT_EQ(glayinlinetest::create_in_64ths("AB", 2, spans, 2, nullptr, nullptr, &paragraph, nullptr),
      GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(paragraph, nullptr);
}

TEST(LayoutInlineObject, OneReplacementCharacterBecomesAnAtomicCallerOwnedRun) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  int identity = 7;
  GLAYINLINE_InlineObject object{};
  object.advance = 900;
  object.ascent = 640;
  object.descent = 128;
  object.user = &identity;
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.inline_object = &object;
  const std::string text = "\xEF\xBF\xBC";
  GLAYINLINE_Paragraph * paragraph = nullptr;
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_OK);
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout(paragraph, 1200, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 1u);
  ASSERT_EQ(layout.lines[0].run_count, 1u);
  const GLAYINLINE_LineRun & run = layout.lines[0].runs[0];
  const double baseline_y = run.glyphs[0].y;
  EXPECT_EQ(run.face, nullptr);
  EXPECT_EQ(run.object, &identity);
  ASSERT_EQ(run.glyph_count, 1u);
  EXPECT_EQ(run.glyphs[0].glyph, GFNT_GLYPH_NONE);
  EXPECT_ON_GRID(run.glyphs[0].advance, 900, paragraph);
  EXPECT_ON_GRID(run.advance, 900, paragraph);
  EXPECT_EQ(layout.lines[0].ascent, object.ascent);
  EXPECT_EQ(layout.lines[0].descent, object.descent);
  EXPECT_EQ(layout.ink.width, 0);
  double min_content = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(paragraph, &min_content), GLAYINLINE_OK);
  EXPECT_ON_GRID(min_content, object.advance, paragraph);
  GLAYINLINE_Hit hit{};
  ASSERT_EQ(glayinline_layout_hit_test(paragraph, &layout, 400, 300, &hit), GLAYINLINE_OK);
  EXPECT_TRUE(hit.offset == 0 || hit.offset == text.size());
  GLAYINLINE_Rect rect{};
  size_t count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(paragraph, &layout, 0, text.size(), &rect, 1, &count),
      GLAYINLINE_OK);
  ASSERT_EQ(count, 1u);
  EXPECT_ON_GRID(rect.width, object.advance, paragraph);
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(paragraph);

  object.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  object.baseline_shift_value = 64;
  paragraph = nullptr;
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_OK);
  layout = {};
  ASSERT_EQ(glayinline_paragraph_layout(paragraph, 1200, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.lines[0].run_count, 1u);
  EXPECT_EQ(layout.lines[0].baseline, baseline_y + 64);
  EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].y, baseline_y);
  EXPECT_EQ(layout.lines[0].ascent, object.ascent + 64);
  EXPECT_EQ(layout.lines[0].descent, object.descent - 64);
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(paragraph);
}

TEST(LayoutInlineObject, ItsLineHeightAddsNoLeadingButAPercentageShiftIsOfIt) {
  // CSS 2 10.8.1: an atomic inline's layout bounds are its margin box, whatever its line-height; css-inline-3 4.2: a
  // percentage vertical-align is of its own line-height all the same.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = 900;
  object.ascent = 640;
  object.descent = 128;
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 2000};
  span.style.inline_object = &object;
  const std::string text = "\xEF\xBF\xBC";
  for (bool shifted : {false, true}) {
    object.baseline_shift = shifted ? GLAYINLINE_BASELINE_SHIFT_PERCENTAGE : GLAYINLINE_BASELINE_SHIFT_NONE;
    object.baseline_shift_value = shifted ? 0.5 : 0;
    GLAYINLINE_Paragraph * paragraph = nullptr;
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr, nullptr, &paragraph,
                  nullptr), GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, 1200, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.line_count, 1u);
    EXPECT_EQ(layout.lines[0].ascent, object.ascent + (shifted ? 1000 : 0)) << shifted;
    EXPECT_EQ(layout.lines[0].descent, object.descent - (shifted ? 1000 : 0)) << shifted;
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
}

TEST(LayoutInlineObject, InvalidDescriptorOrRangeIsRejected) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = -1;
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.inline_object = &object;
  const std::string marker = "\xEF\xBF\xBC";
  GLAYINLINE_Paragraph * paragraph = nullptr;
  EXPECT_EQ(glayinlinetest::create_in_64ths(marker.data(), marker.size(), &span, 1, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_ERR_INVALID);
  object.advance = 10;
  const std::string wrong = "A";
  span.length = wrong.size();
  EXPECT_EQ(glayinlinetest::create_in_64ths(wrong.data(), wrong.size(), &span, 1, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_ERR_INVALID);
}

TEST(LayoutInlineObject, RejectsAccumulatedAdvanceOutsideCoordinateRange) {
  // Each advance alone is inside the range the paragraph's grid holds (half of 26.6's), and three of them
  // together are not: the engine refuses the sum where it makes it, and nothing wraps.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject objects[3]{};
  GLAYINLINE_TextSpan spans[3]{};
  const std::string text = "\xEF\xBF\xBC\xEF\xBF\xBC\xEF\xBF\xBC";
  for (size_t i = 0; i < 3; i++) {
    objects[i].advance = 1;
    objects[i].ascent = 32;
    spans[i].length = 3;
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = kSize;
    spans[i].style.inline_object = &objects[i];
  }
  GLAYINLINE_Paragraph * paragraph = nullptr;
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), spans, 3, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_OK);
  const double step = glayinline_paragraph_resolution(paragraph);
  glayinline_paragraph_free(paragraph);
  for (size_t i = 0; i < 3; i++) {
    objects[i].advance = 0.9 * (INT32_MAX / 2) * step;
  }
  paragraph = nullptr;
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), spans, 3, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_OK);
  double width = 0;
  EXPECT_EQ(glayinline_paragraph_max_content(paragraph, &width), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_paragraph_min_content(paragraph, &width), GLAYINLINE_ERR_INVALID);
  GLAYINLINE_Layout layout{};
  EXPECT_EQ(glayinline_paragraph_layout(paragraph, GLAYINLINE_UNBOUNDED, &layout, nullptr),
      GLAYINLINE_ERR_INVALID);
  glayinline_layout_free(&layout);
  // One past half of 26.6's range on its own is refused where it comes in.
  for (size_t i = 0; i < 3; i++) {
    objects[i].advance = (INT32_MAX / 2 + 2) * step;
  }
  GLAYINLINE_Paragraph * big = nullptr;
  EXPECT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), spans, 3, nullptr, nullptr, &big, nullptr),
      GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(big, nullptr);
  glayinline_paragraph_free(paragraph);
}

TEST(LayoutInlineObject, ReplacementCharacterWithoutDescriptorStaysText) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  const std::string marker = "\xEF\xBF\xBC";
  GLAYINLINE_Paragraph * paragraph = nullptr;
  ASSERT_EQ(glayinlinetest::create_in_64ths(marker.data(), marker.size(), &span, 1, nullptr, nullptr,
                  &paragraph, nullptr), GLAYINLINE_OK);
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout(paragraph, 1000, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.lines[0].run_count, 1u);
  EXPECT_NE(layout.lines[0].runs[0].face, nullptr);
  EXPECT_EQ(layout.lines[0].runs[0].object, nullptr);
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(paragraph);
}

TEST(LayoutInlineObject, PlacedInEveryWritingModeAndKeepsBaseByteGeometry) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = 480;
  object.ascent = 320;
  object.descent = 160;
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.inline_object = &object;
  const std::string text = "\xEF\xBF\xBC";
  const GLAYINLINE_WritingMode modes[] = {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL,
      GLAYINLINE_WRITING_VERTICAL_LR, GLAYINLINE_WRITING_SIDEWAYS_RL, GLAYINLINE_WRITING_SIDEWAYS_LR};
  for (GLAYINLINE_WritingMode mode : modes) {
    GLAYINLINE_ParagraphOptions options{};
    options.writing_mode = mode;
    GLAYINLINE_Paragraph * paragraph = nullptr;
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &options, nullptr,
                    &paragraph, nullptr), GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout(paragraph, 1000, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(layout.lines[0].run_count, 1u);
    EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].advance, object.advance);
    if (mode == GLAYINLINE_WRITING_HORIZONTAL_TB) {
      EXPECT_EQ(layout.lines[0].ascent, object.ascent);
      EXPECT_EQ(layout.lines[0].descent, object.descent);
    }
    GLAYINLINE_Rect rect{};
    size_t count = 0;
    ASSERT_EQ(glayinline_layout_range_rects(paragraph, &layout, 0, text.size(), &rect, 1, &count),
        GLAYINLINE_OK);
    ASSERT_EQ(count, 1u);
    if (mode == GLAYINLINE_WRITING_HORIZONTAL_TB) {
      EXPECT_ON_GRID(rect.width, object.advance, paragraph);
      EXPECT_EQ(rect.height, object.ascent + object.descent);
      EXPECT_EQ(rect.y, layout.lines[0].box.y);
      EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].y, layout.lines[0].baseline);
    }
    else {
      EXPECT_EQ(rect.height, object.advance);
      EXPECT_EQ(rect.width, object.ascent + object.descent);
      EXPECT_EQ(rect.x, layout.lines[0].box.x);
      EXPECT_EQ(rect.y, layout.lines[0].runs[0].pos);
      EXPECT_EQ(layout.lines[0].runs[0].glyphs[0].x, layout.lines[0].baseline);
    }
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(paragraph);
  }
}

TEST(LayoutInlineObject, BreakBeforeOverridesWordJoinerIndependently) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = 400;
  object.ascent = 320;
  object.descent = 160;
  object.break_before = true;
  object.break_after = false;
  const std::string word_joiner = "\xE2\x81\xA0";
  const std::string text = std::string("A") + word_joiner + "\xEF\xBF\xBC" + word_joiner + "B";
  GLAYINLINE_TextSpan spans[5]{};
  spans[0].length = spans[4].length = 1;
  spans[1].length = spans[3].length = 3;
  spans[2].length = 3;
  for (GLAYINLINE_TextSpan & span : spans) {
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  spans[2].style.inline_object = &object;
  Para para(text, {spans[0], spans[1], spans[2], spans[3], spans[4]});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(para.p, 350, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].start, 0u);
  EXPECT_EQ(para.layout.lines[0].end, 4u);
  EXPECT_EQ(para.layout.lines[1].start, 4u);
}

TEST(LayoutInlineObject, BreakAfterCreatesAnOpportunityIndependently)
{
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = 400;
  object.ascent = 320;
  object.descent = 160;
  object.break_after = true;
  const std::string word_joiner = "\xE2\x81\xA0";
  const std::string text = std::string("A") + word_joiner + "\xEF\xBF\xBC" + word_joiner + "B";
  GLAYINLINE_TextSpan spans[5]{};
  spans[0].length = spans[4].length = 1;
  spans[1].length = spans[3].length = 3;
  spans[2].length = 3;
  for (GLAYINLINE_TextSpan & span : spans) {
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  spans[2].style.inline_object = &object;
  Para para(text, {spans[0], spans[1], spans[2], spans[3], spans[4]});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(para.p, 350, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].start, 0u);
  EXPECT_EQ(para.layout.lines[0].end, 7u);
  EXPECT_EQ(para.layout.lines[1].start, 7u);
}

TEST(LayoutInlineObject, GapAfterObjectJustifiesOnlyInterCharacter) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = 400;
  object.ascent = 320;
  object.descent = 160;
  const std::string text = std::string("\xEF\xBF\xBC") + "A";
  GLAYINLINE_TextSpan spans[2]{};
  spans[0].length = 3;
  spans[1].length = 1;
  for (GLAYINLINE_TextSpan & span : spans) {
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  spans[0].style.inline_object = &object;
  for (GLAYINLINE_Justify justify : {GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_JUSTIFY_INTER_CHARACTER}) {
    GLAYINLINE_ParagraphOptions options{};
    options.align = GLAYINLINE_ALIGN_JUSTIFY;
    options.justify = justify;
    options.justify_last = true;
    Para para(text, {spans[0], spans[1]}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(para.p, 1200, &para.layout, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 1u);
    EXPECT_EQ(para.layout.lines[0].justified, justify == GLAYINLINE_JUSTIFY_INTER_CHARACTER);
    if (justify == GLAYINLINE_JUSTIFY_INTER_CHARACTER) {
      EXPECT_GT(para.layout.lines[0].runs[0].advance, object.advance);
    }
  }
}

TEST(Layout, LinesBreakAfterSpacesAndTheSpacesHang) {
  Font font(latin());
  Para para("AB CD EF", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  // Letters 320, space 160: "AB " is 800 with the space, 640 without.
  ASSERT_EQ(para.lay(900), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 3u);
  const size_t starts[] = {0, 3, 6}, ends[] = {3, 6, 8};
  for (size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(l.lines[i].start, starts[i]) << i;
    EXPECT_EQ(l.lines[i].end, ends[i]) << i;
    EXPECT_EQ(l.lines[i].extent, 2 * kLetter) << i;
    EXPECT_EQ(l.lines[i].box.y, static_cast<double>(i) * 640) << i;
  }
  EXPECT_EQ(l.height, 3 * 640);
  EXPECT_ON_GRID(l.width, 900, para.p);
}

TEST(Layout, AWordWiderThanTheLineOverflowsRatherThanSplits) {
  Font font(latin());
  Para para("ABCDEF", {font.face});
  ASSERT_EQ(para.lay(500), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].extent, 6 * kLetter);
}

TEST(Layout, AWordTooWideIsBrokenAtTheNextOpportunity) {
  Font font(latin());
  Para para("ABCDEF AB", {font.face});
  ASSERT_EQ(para.lay(500), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 7u);
  EXPECT_EQ(para.layout.lines[0].extent, 6 * kLetter);
  EXPECT_EQ(para.layout.lines[1].extent, 2 * kLetter);
}

TEST(Layout, ANewlineEndsALineAndATrailingOneStartsAnEmptyLine) {
  Font font(latin());
  Para para("AB\nC\n", {font.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].end, 3u);
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter);
  EXPECT_EQ(l.lines[1].start, 3u);
  EXPECT_EQ(l.lines[1].extent, kLetter);
  EXPECT_EQ(l.lines[2].start, 5u);
  EXPECT_EQ(l.lines[2].run_count, 0u);
  EXPECT_EQ(l.lines[2].box.height, 640);
  EXPECT_EQ(l.height, 3 * 640);
}

TEST(Layout, AnEmptyParagraphIsOneLineOfTheFirstFacesHeight) {
  Font font(latin());
  Para para("", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].run_count, 0u);
  EXPECT_EQ(para.layout.lines[0].box.height, 640);
}

TEST(Layout, ALineIsAlignedInTheWidthItWasLaidOutTo) {
  Font font(latin());
  struct Case { GLAYINLINE_Align align; double x; };
  for (const Case & c : {Case{GLAYINLINE_ALIGN_START, 0}, Case{GLAYINLINE_ALIGN_LEFT, 0},
           Case{GLAYINLINE_ALIGN_CENTER, 180}, Case{GLAYINLINE_ALIGN_RIGHT, 360},
           Case{GLAYINLINE_ALIGN_END, 360}}) {
    GLAYINLINE_ParagraphOptions o{};
    o.align = c.align;
    Para para("AB", {font.face}, o);
    ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_ON_GRID(line.offset, c.x, para.p) << c.align;
    EXPECT_EQ(line.runs[0].pos, line.offset) << c.align;
    EXPECT_EQ(line.runs[0].glyphs[0].pen_x, line.offset) << c.align;
    EXPECT_DOUBLE_EQ(line.runs[0].glyphs[1].pen_x, line.offset + kLetter) << c.align;
  }
}

TEST(Layout, ARightToLeftParagraphIsInVisualOrderAndStartsOnTheRight) {
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_AUTO;
  Para para("\xD7\x90\xD7\x91", {font.face}, o);   // alef bet
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 1u);
  const GLAYINLINE_LineRun & run = line.runs[0];
  EXPECT_EQ(run.level, 1);
  ASSERT_EQ(run.glyph_count, 2u);
  // Visual order is bet, alef: the later letter is on the left.
  EXPECT_EQ(run.glyphs[0].cluster, 2u);
  EXPECT_EQ(run.glyphs[1].cluster, 0u);
  // START in a right-to-left paragraph is the right edge.
  EXPECT_EQ(line.offset, 1000 - 2 * kLetter);
  EXPECT_EQ(run.glyphs[0].pen_x, 1000 - 2 * kLetter);
}

TEST(Layout, MixedTextIsReorderedByLevelRuns) {
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  // A, space, alef, bet, space, B: the Hebrew pair reads right to left inside.
  Para para("A \xD7\x90\xD7\x91 B", {font.face}, o);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_GE(line.run_count, 3u);
  size_t rtl = 0;
  for (size_t i = 0; i < line.run_count; ++i) {
    if (line.runs[i].level & 1) {
      ++rtl;
      EXPECT_EQ(line.runs[i].glyph_count, 2u);
      EXPECT_EQ(line.runs[i].glyphs[0].cluster, 4u);   // bet comes first
    }
  }
  EXPECT_EQ(rtl, 1u);
  // Runs tile the line without a gap.
  double at = 0;
  for (size_t i = 0; i < line.run_count; ++i) {
    EXPECT_EQ(line.runs[i].pos, at) << i;
    at += line.runs[i].advance;
  }
  EXPECT_EQ(at, 4 * kLetter + 2 * kSpace);
}

TEST(Layout, ALineTakesTheTallestSpansMetrics) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan a{}, b{};
  a.length = 2;
  a.style.faces = faces;
  a.style.face_count = 1;
  a.style.size = 10 * 64;
  b = a;
  b.length = 2;
  b.style.size = 20 * 64;
  Para para("ABCD", {a, b});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.ascent, 1024);
  EXPECT_EQ(line.descent, 256);
  EXPECT_EQ(line.extent, 2 * 320 + 2 * 640);
  ASSERT_EQ(line.run_count, 2u);
  EXPECT_EQ(line.runs[0].span, 0u);
  EXPECT_EQ(line.runs[1].span, 1u);
  EXPECT_EQ(line.runs[1].glyphs[0].advance, 640);
  EXPECT_EQ(line.runs[1].glyphs[0].y, line.baseline);
}

TEST(Layout, ACharacterTheFirstFaceLacksComesFromTheNextAndIsFlagged) {
  Font first({'A'});
  Font second({'B'});
  Para para("AB", std::vector<const GFNT_Face *>{first.face, second.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 2u);
  EXPECT_EQ(line.runs[0].face, first.face);
  EXPECT_FALSE(line.runs[0].fallback);
  EXPECT_EQ(line.runs[1].face, second.face);
  EXPECT_TRUE(line.runs[1].fallback);
  EXPECT_EQ(line.runs[1].face_index, 1u);
  EXPECT_EQ(line.runs[1].pos, kLetter);
  EXPECT_EQ(line.runs[1].start, 1u);
  EXPECT_EQ(line.runs[1].end, 2u);
}

TEST(Layout, ALayoutAtAnotherWidthNeedsNoNewParagraph) {
  Font font(latin());
  Para para("AB CD", {font.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 1u);
  ASSERT_EQ(para.lay(700), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 2u);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 1u);
}

TEST(Layout, BadArgumentsAreRefused) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 2;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  GLAYINLINE_Paragraph * p = nullptr;
  // The span does not cover the text.
  EXPECT_EQ(glayinlinetest::create_in_64ths("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr),
      GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(p, nullptr);
  span.length = 3;
  span.style.size = -1;   // a size of 0 is valid (it draws nothing); a negative one is not
  EXPECT_EQ(glayinlinetest::create_in_64ths("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr),
      GLAYINLINE_ERR_INVALID);
  span.style.size = kSize;
  span.style.faces = nullptr;
  EXPECT_EQ(glayinlinetest::create_in_64ths("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr),
      GLAYINLINE_ERR_INVALID);
  span.style.faces = faces;
  EXPECT_EQ(glayinlinetest::create_in_64ths("ABC", 3, nullptr, 0, nullptr, nullptr, &p, nullptr),
      GLAYINLINE_ERR_INVALID);
  // A span boundary inside a two-byte character.
  GLAYINLINE_TextSpan two[2] = {span, span};
  two[0].length = 1;
  two[1].length = 1;
  EXPECT_EQ(glayinlinetest::create_in_64ths("\xD7\x90", 2, two, 2, nullptr, nullptr, &p,
                nullptr), GLAYINLINE_ERR_INVALID);
  GLAYINLINE_ParagraphOptions bad{};
  bad.align = static_cast<GLAYINLINE_Align>(99);
  span.length = 3;
  EXPECT_EQ(glayinlinetest::create_in_64ths("ABC", 3, &span, 1, &bad, nullptr, &p, nullptr),
      GLAYINLINE_ERR_INVALID);
  bad = {};
  bad.text_wrap_style = static_cast<GLAYINLINE_TextWrapStyle>(99);
  EXPECT_EQ(glayinlinetest::create_in_64ths("ABC", 3, &span, 1, &bad, nullptr, &p, nullptr),
      GLAYINLINE_ERR_INVALID);
  GLAYINLINE_Layout layout{};
  EXPECT_EQ(glayinline_paragraph_layout(nullptr, 100, &layout, nullptr), GLAYINLINE_ERR_INVALID);
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(nullptr);
}

TEST(Layout, AnIllFormedByteIsOneReplacementCharacter) {
  Font font(latin());
  Para para("A\xFF" "B", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].runs[0].glyph_count, 3u);
  EXPECT_EQ(para.layout.lines[0].end, 3u);
}

TEST(Layout, EveryAllocationFailureIsReportedAndNothingLeaks) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  const std::string text = "AB CD \xD7\x90\xD7\x91 EF\nAB";
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  size_t requests = 0;
  {
    glayinlinetest::FailingAllocator counting(static_cast<size_t>(-1));
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr,
                  counting.get(), &p, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(p, 700, &l, nullptr), GLAYINLINE_OK);
    requests = counting.requests();
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(counting.live(), 0u);
  }
  ASSERT_GT(requests, 10u);
  for (size_t fail = 0; fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    GLAYINLINE_Result r = glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1,
        nullptr, failing.get(), &p, nullptr);
    if (r == GLAYINLINE_OK) {
      r = glayinline_paragraph_layout(p, 700, &l, nullptr);
    }
    EXPECT_TRUE(r == GLAYINLINE_OK || r == GLAYINLINE_ERR_OOM) << "request " << fail << ": " << r;
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>

namespace {
// An allocator whose every block starts on a page with an unreadable page just before it, so that a read before the
// start of any array the layout makes stops the process, as Valgrind reports it, with no tool in the way.
struct GuardPages {
  std::map<void *, size_t> maps;   // the block -> the mapping's size
  static void * get(void * ctx, size_t size) {
    GuardPages * g = static_cast<GuardPages *>(ctx);
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const size_t body = (size + page - 1) / page * page + page;   // at least one page, so a zero size works
    void * base = mmap(nullptr, body + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (base == MAP_FAILED) return nullptr;
    mprotect(base, page, PROT_NONE);
    void * block = static_cast<char *>(base) + page;
    g->maps[block] = body + page;
    return block;
  }
  static void * calloc_(void * ctx, size_t n, size_t size) {
    if (size && n > SIZE_MAX / size) return nullptr;
    return get(ctx, n * size);   // fresh pages are zero
  }
  static void * realloc_(void * ctx, void * ptr, size_t size) {
    GuardPages * g = static_cast<GuardPages *>(ctx);
    void * fresh = get(ctx, size);

    if (fresh && ptr) {
      const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
      const size_t old = g->maps[ptr] - page;

      memcpy(fresh, ptr, old < size ? old : size);
      free_(ctx, ptr);
    }
    return fresh;
  }
  static void free_(void * ctx, void * ptr) {
    GuardPages * g = static_cast<GuardPages *>(ctx);

    if (!ptr) return;
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    munmap(static_cast<char *>(ptr) - page, g->maps[ptr]);
    g->maps.erase(ptr);
  }
  static void * malloc_(void * ctx, size_t size) { return get(ctx, size); }
};
}  // namespace

static void lay_on_guard_pages() {
  GuardPages guard;
  GLAYINLINE_Allocator a{&guard, GuardPages::malloc_, GuardPages::calloc_, GuardPages::realloc_, GuardPages::free_};
  Font font(latin());
  GLAYINLINE_TextSpan span{};
  const std::string text = "AB CD";
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout l{};

  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  if (glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr, &a, &p, nullptr) != GLAYINLINE_OK
      || glayinline_paragraph_layout(p, 700, &l, nullptr) != GLAYINLINE_OK) {
    _exit(2);
  }
  glayinline_layout_free(&l);
  glayinline_paragraph_free(p);
  _exit(0);
}

TEST(LayoutMemory, NothingReadsBeforeTheStartOfAnArrayTheLayoutMade) {
  // The first unit of a line has no unit before it, and its width must not be compared with one.
  EXPECT_EXIT(lay_on_guard_pages(), ::testing::ExitedWithCode(0), "");
}
#endif

// A finite width beyond the range of the paragraph's grid, at least the paragraph's max-content, is laid out as the
// range's end is and each line moved by what the real width adds to its alignment.
TEST(LayoutRange, AFiniteWidthBeyondTheRangeAlignsFromTheRealWidth) {
  Font font(latin());
  const double wide = 1e12;

  for (const auto & c : {std::make_pair(GLAYINLINE_ALIGN_START, 0.0), std::make_pair(GLAYINLINE_ALIGN_CENTER, 0.5),
           std::make_pair(GLAYINLINE_ALIGN_END, 1.0)}) {
    GLAYINLINE_ParagraphOptions options{};
    options.align = c.first;
    Para para("AB\nCD", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(wide), GLAYINLINE_OK) << "align " << c.first;
    const GLAYINLINE_Layout & l = para.layout;
    ASSERT_EQ(l.line_count, 2u);
    EXPECT_EQ(l.width, wide);
    for (size_t i = 0; i < 2; ++i) {
      const double extent = l.lines[i].extent;
      EXPECT_NEAR(l.lines[i].offset, c.second * (wide - extent), 1e-3 * wide * 1e-9 + 1) << "line " << i;
      EXPECT_EQ(l.lines[i].box.width, wide);
      ASSERT_GE(l.lines[i].run_count, 1u);
      EXPECT_NEAR(l.lines[i].runs[0].pos, l.lines[i].offset, 1.0);
      EXPECT_NEAR(l.lines[i].runs[0].glyphs[0].pen_x, l.lines[i].offset, 1.0);
    }
    // The same text at the width the grid holds gives the same lines, so the line breaks are the ones of any wide width.
    Para narrow("AB\nCD", {font.face}, options);
    ASSERT_EQ(narrow.lay(1e6), GLAYINLINE_OK);
    EXPECT_EQ(narrow.layout.line_count, 2u);
  }
}

TEST(LayoutRange, AJustifiedLineBeyondTheRangeIsRefusedAndAWidthBelowTheContentIsNotAccepted) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.align = GLAYINLINE_ALIGN_JUSTIFY;
  options.align_last = GLAYINLINE_ALIGN_LAST_JUSTIFY;
  Para para("AB CD", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  EXPECT_EQ(para.lay(1e12), GLAYINLINE_ERR_LIMIT) << "a justified line would move every glyph by its own share";
  GLAYINLINE_ParagraphOptions plain{};
  Para flat("AB CD", {font.face}, plain);
  EXPECT_EQ(flat.lay(-1), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(flat.lay(1e12), GLAYINLINE_OK);
  EXPECT_EQ(flat.lay(1e300), GLAYINLINE_ERR_LIMIT) << "past 2^52 steps";
}

TEST(LayoutContent, MinIsTheWidestUnbreakableStretchAndMaxIsTheWidestLine) {
  Font font(latin());
  Para para("AB CDE F", {font.face});
  double min = 0, max = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  EXPECT_EQ(min, 3 * kLetter);
  EXPECT_EQ(max, 6 * kLetter + 2 * kSpace);
  Para lines("AB\nCDE", {font.face});
  ASSERT_EQ(glayinline_paragraph_max_content(lines.p, &max), GLAYINLINE_OK);
  EXPECT_EQ(max, 3 * kLetter);
  EXPECT_EQ(glayinline_paragraph_min_content(nullptr, &min), GLAYINLINE_ERR_INVALID);
}

TEST(LayoutContent, OverflowWrapCreatesEmergencyBreaksWithSpecifiedMinContent) {
  Font font(latin());
  double anywhere_min = 0, break_word_min = 0;
  GLAYINLINE_ParagraphOptions anywhere{};
  anywhere.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
  GLAYINLINE_ParagraphOptions break_word{};
  break_word.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD;
  Para wrap_anywhere("ABCD", {font.face}, anywhere);
  Para wrap_word("ABCD", {font.face}, break_word);

  ASSERT_EQ(glayinline_paragraph_min_content(wrap_anywhere.p, &anywhere_min), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_min_content(wrap_word.p, &break_word_min), GLAYINLINE_OK);
  EXPECT_EQ(anywhere_min, kLetter);
  EXPECT_EQ(break_word_min, 4 * kLetter);
  ASSERT_EQ(wrap_anywhere.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(wrap_word.lay(2 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(wrap_anywhere.layout.line_count, 2u);
  EXPECT_EQ(wrap_word.layout.line_count, 2u);
}

TEST(LayoutContent, WordBreakBreakAllTurnsLetterBoundariesIntoOrdinaryBreaks) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.word_break = GLAYINLINE_WORD_BREAK_BREAK_ALL;
  Para para("ABCD", {font.face}, options);
  double minimum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, kLetter);
  ASSERT_EQ(para.lay(2 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 2u);
}

TEST(LayoutContent, WordBreakBreakWordAliasesAnywhereIncludingMinContent) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.word_break = GLAYINLINE_WORD_BREAK_BREAK_WORD;
  Para para("ABCD", {font.face}, options);
  double minimum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, kLetter);
  ASSERT_EQ(para.lay(2 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 2u);
}

TEST(LayoutContent, WordBreakBreakWordOverridesOverflowWrapForMinContent) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD;
  options.word_break = GLAYINLINE_WORD_BREAK_BREAK_WORD;
  Para para("ABCD", {font.face}, options);
  double minimum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, kLetter);
}

TEST(LayoutContent, WordBreakBreakWordKeepsAnAllowedSpaceOpportunity) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.word_break = GLAYINLINE_WORD_BREAK_BREAK_WORD;
  Para para("AB CD", {font.face}, options);

  ASSERT_EQ(para.lay(2 * kLetter + kSpace), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 3u);
  EXPECT_EQ(para.layout.lines[1].start, 3u);
}

TEST(LayoutContent, AutoPhraseWithoutLanguageUsesNormalBreaking) {
  const std::string text = "今日は図書館で本を借りてから、友達と公園へ行く予定です。";
  std::vector<uint32_t> chars = {
      0x4ECA, 0x65E5, 0x306F, 0x56F3, 0x66F8, 0x9928, 0x3067, 0x672C, 0x3092,
      0x501F, 0x308A, 0x3066, 0x304B, 0x3089, 0x3001, 0x53CB, 0x9054, 0x3068,
      0x516C, 0x5712, 0x3078, 0x884C, 0x304F, 0x4E88, 0x5B9A, 0x3067, 0x3059, 0x3002};
  Font font(chars);
  GLAYINLINE_ParagraphOptions normal_options{};
  GLAYINLINE_ParagraphOptions phrase_options{};
  phrase_options.word_break = GLAYINLINE_WORD_BREAK_AUTO_PHRASE;
  const GFNT_Face * japanese_faces[] = {font.face};
  GLAYINLINE_TextSpan japanese_span{};
  japanese_span.length = text.size();
  japanese_span.style.faces = japanese_faces;
  japanese_span.style.face_count = 1;
  japanese_span.style.size = kSize;
  japanese_span.style.content_language = GLAYINLINE_CONTENT_LANGUAGE_JAPANESE;
  Para normal(text, {font.face}, normal_options);
  Para phrase_without_language(text, {font.face}, phrase_options);
  Para phrase_with_language(text, {japanese_span}, phrase_options);

  ASSERT_EQ(normal.created, GLAYINLINE_OK);
  ASSERT_EQ(phrase_without_language.created, GLAYINLINE_OK);
  ASSERT_EQ(phrase_with_language.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(normal.p, 4 * kLetter, &normal.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(phrase_without_language.p, 4 * kLetter,
      &phrase_without_language.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(phrase_with_language.p, 4 * kLetter,
      &phrase_with_language.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(normal.layout.line_count, phrase_without_language.layout.line_count);
  for (size_t i = 0; i < normal.layout.line_count; i++) {
    EXPECT_EQ(normal.layout.lines[i].start, phrase_without_language.layout.lines[i].start);
    EXPECT_EQ(normal.layout.lines[i].end, phrase_without_language.layout.lines[i].end);
  }
  EXPECT_NE(normal.layout.line_count, phrase_with_language.layout.line_count);
}

TEST(LayoutContent, AutoPhraseEndsJapaneseLinesWhereChromiumDoes) {
  // The line ends pinned Chromium 154 gives this sentence, which the model was not trained on, at two letters a
  // line. Normal breaking differs: it would end a line after the 24th character, not the 23rd.
  const std::string text = "政府は、来年度の予算案について、与党との協議を進めている。";
  Font font(std::vector<uint32_t>{0x653F, 0x5E9C, 0x306F, 0x3001, 0x6765, 0x5E74, 0x5EA6, 0x306E, 0x4E88, 0x7B97, 0x6848, 0x306B, 0x3064, 0x3044, 0x3066, 0x3001, 0x4E0E, 0x515A, 0x3068, 0x306E, 0x5354, 0x8B70, 0x3092, 0x9032, 0x3081, 0x3066, 0x3044, 0x308B, 0x3002});
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.content_language = GLAYINLINE_CONTENT_LANGUAGE_JAPANESE;
  GLAYINLINE_ParagraphOptions options{};
  options.word_break = GLAYINLINE_WORD_BREAK_AUTO_PHRASE;
  const struct {
    int letters;
    std::vector<size_t> ends;  // in characters, every one of which is three bytes
  } cases[] = {
      {2, {2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 23, 25, 27, 29}},
  };
  for (const auto & c : cases) {
    Para para(text, {span}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(para.p, c.letters * kLetter, &para.layout, nullptr), GLAYINLINE_OK);
    std::vector<size_t> ends;
    for (size_t i = 0; i < para.layout.line_count; i++) ends.push_back(para.layout.lines[i].end / 3);
    EXPECT_EQ(ends, c.ends) << c.letters << " letters";
  }
}

TEST(LayoutContent, TextWrapBalanceKeepsLineCountWithinForcedBreakGroups) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para("AB AB AB AB\nAB AB AB AB", {font.face}, options);
  Para greedy("AB AB AB AB\nAB AB AB AB", {font.face});
  const double width = 6 * kLetter + 2 * kSpace;

  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, width, &greedy.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(greedy.layout.line_count, 4u);
  EXPECT_EQ(greedy.layout.lines[0].start, 0u);
  EXPECT_EQ(greedy.layout.lines[0].end, 9u);
  EXPECT_EQ(greedy.layout.lines[1].start, 9u);
  EXPECT_EQ(greedy.layout.lines[2].start, 12u);
  EXPECT_EQ(greedy.layout.lines[2].end, 21u);
  EXPECT_EQ(greedy.layout.lines[3].start, 21u);

  ASSERT_EQ(glayinline_paragraph_layout(para.p, width,
      &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 4u);
  EXPECT_EQ(para.layout.lines[0].start, 0u);
  EXPECT_EQ(para.layout.lines[0].end, 6u);
  EXPECT_EQ(para.layout.lines[1].start, 6u);
  EXPECT_EQ(para.layout.lines[1].end, 12u);
  EXPECT_EQ(para.layout.lines[2].start, 12u);
  EXPECT_EQ(para.layout.lines[2].end, 18u);
  EXPECT_EQ(para.layout.lines[3].start, 18u);
  EXPECT_EQ(para.layout.lines[3].end, 23u);
}

TEST(LayoutContent, TextWrapPrettyUsesTheDocumentedBalancedPolicy) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_PRETTY;
  const double width = 6 * kLetter + 2 * kSpace;
  Para automatic("AB AB AB AB", {font.face});
  Para pretty("AB AB AB AB", {font.face}, options);

  ASSERT_EQ(glayinline_paragraph_layout(automatic.p, width, &automatic.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(pretty.p, width, &pretty.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(automatic.layout.line_count, 2u);
  ASSERT_EQ(pretty.layout.line_count, 2u);
  EXPECT_EQ(automatic.layout.lines[0].end, 9u);
  EXPECT_EQ(pretty.layout.lines[0].start, 0u);
  EXPECT_EQ(pretty.layout.lines[0].end, 6u);
  EXPECT_EQ(pretty.layout.lines[1].start, 6u);
  EXPECT_EQ(pretty.layout.lines[1].end, 11u);
}

TEST(LayoutContent, TextWrapAddedPoliciesKeepShortAndUnboundedParagraphsValid) {
  Font font(latin());
  const GLAYINLINE_TextWrapStyle styles[] = {
      GLAYINLINE_TEXT_WRAP_PRETTY, GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE};
  for (const GLAYINLINE_TextWrapStyle style : styles) {
    GLAYINLINE_ParagraphOptions options{};
    options.text_wrap_style = style;
    Para short_text("AB", {font.face}, options);
    Para wrapped("AB AB AB AB\nAB AB AB AB", {font.face}, options);
    ASSERT_EQ(short_text.created, GLAYINLINE_OK);
    ASSERT_EQ(wrapped.created, GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(short_text.p, 20 * kLetter,
        &short_text.layout, nullptr), GLAYINLINE_OK);
    EXPECT_EQ(short_text.layout.line_count, 1u);
    ASSERT_EQ(glayinline_paragraph_layout(wrapped.p, 6 * kLetter + 2 * kSpace,
        &wrapped.layout, nullptr), GLAYINLINE_OK);
    EXPECT_EQ(wrapped.layout.line_count, 4u);
    glayinline_layout_free(&wrapped.layout); /* an out layout is written, not released: the first one is the caller's */
    ASSERT_EQ(glayinline_paragraph_layout(wrapped.p, GLAYINLINE_UNBOUNDED,
        &wrapped.layout, nullptr), GLAYINLINE_OK);
    EXPECT_EQ(wrapped.layout.line_count, 2u);
  }
}

TEST(LayoutContent, TextWrapAvoidShortLastLineMovesBreakWhenTheLastLineIsShort) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  const double width = 6 * kLetter + 2 * kSpace;
  Para greedy("AB AB AB AB", {font.face});
  Para avoiding("AB AB AB AB", {font.face}, options);

  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, width, &greedy.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(avoiding.p, width, &avoiding.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(greedy.layout.line_count, 2u);
  ASSERT_EQ(avoiding.layout.line_count, greedy.layout.line_count);
  EXPECT_EQ(greedy.layout.lines[0].end, 9u);
  EXPECT_EQ(avoiding.layout.lines[0].end, 6u);
  EXPECT_EQ(avoiding.layout.lines[1].start, 6u);
}

TEST(LayoutContent, TextWrapAvoidShortLastLineHandlesForcedBreakGroupsIndependently) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  const double width = 6 * kLetter + 2 * kSpace;
  Para para("AB AB AB AB\nAB AB AB AB", {font.face}, options);

  ASSERT_EQ(glayinline_paragraph_layout(para.p, width, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 4u);
  EXPECT_EQ(para.layout.lines[0].start, 0u);
  EXPECT_EQ(para.layout.lines[0].end, 6u);
  EXPECT_EQ(para.layout.lines[1].start, 6u);
  EXPECT_EQ(para.layout.lines[1].end, 12u);
  EXPECT_EQ(para.layout.lines[2].start, 12u);
  EXPECT_EQ(para.layout.lines[2].end, 18u);
  EXPECT_EQ(para.layout.lines[3].start, 18u);
  EXPECT_EQ(para.layout.lines[3].end, 23u);
}

TEST(LayoutContent, TextWrapAvoidShortLastLineLeavesNoWordBoundaryMovesAlone) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  options.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
  options.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  GLAYINLINE_ParagraphOptions greedy_options = options;
  greedy_options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AUTO;
  Para greedy("ABABA", {font.face}, greedy_options);
  Para avoiding("ABABA", {font.face}, options);

  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, 2 * kLetter, &greedy.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(avoiding.p, 2 * kLetter,
      &avoiding.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(avoiding.layout.line_count, greedy.layout.line_count);
  for (size_t i = 0; i < greedy.layout.line_count; i++) {
    EXPECT_EQ(avoiding.layout.lines[i].start, greedy.layout.lines[i].start);
    EXPECT_EQ(avoiding.layout.lines[i].end, greedy.layout.lines[i].end);
  }
}

TEST(LayoutContent, TextWrapAvoidShortLastLineLeavesAnUnmovableWordAlone) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  Para greedy("ABCDEFG H", {font.face});
  Para avoiding("ABCDEFG H", {font.face}, options);

  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, 5 * kLetter, &greedy.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(avoiding.p, 5 * kLetter,
      &avoiding.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(greedy.layout.line_count, 2u);
  ASSERT_EQ(avoiding.layout.line_count, greedy.layout.line_count);
  EXPECT_EQ(greedy.layout.lines[0].end, 8u);
  EXPECT_EQ(avoiding.layout.lines[0].end, 8u);
  EXPECT_EQ(avoiding.layout.lines[1].start, 8u);
}

TEST(LayoutTabs, TextWrapAvoidShortLastLineReflowsAroundPositionedTabs) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions greedy_options{};
  greedy_options.tab_width = 800;
  GLAYINLINE_ParagraphOptions avoiding_options = greedy_options;
  avoiding_options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  const double width = 2000;
  const std::string text = "AB\tAB AB AB AB AB AB";
  Para greedy(text, {font.face}, greedy_options);
  Para avoiding(text, {font.face}, avoiding_options);

  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, width, &greedy.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(avoiding.p, width, &avoiding.layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(greedy.layout.line_count, 2u);
  ASSERT_EQ(avoiding.layout.line_count, greedy.layout.line_count);
  EXPECT_LT(greedy.layout.lines[greedy.layout.line_count - 1].extent, width / 3);
  EXPECT_LT(avoiding.layout.lines[avoiding.layout.line_count - 1].start,
      greedy.layout.lines[greedy.layout.line_count - 1].start);
  EXPECT_GT(avoiding.layout.lines[avoiding.layout.line_count - 1].extent,
      greedy.layout.lines[greedy.layout.line_count - 1].extent);
  for (size_t i = 0; i < avoiding.layout.line_count; i++) {
    EXPECT_LE(avoiding.layout.lines[i].extent, width);
  }
}

TEST(LayoutTabs, TextWrapBalanceMeasuresTabStopsAtEachCandidatePosition) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  options.tab_width = 800;
  options.tabs_from_container = true;
  const double width = 2000;
  Para para("AB\tAB AB AB AB AB", {font.face}, options);

  ASSERT_EQ(glayinline_paragraph_layout(para.p, width, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  for (size_t i = 0; i < para.layout.line_count; i++) {
    EXPECT_LE(para.layout.lines[i].extent, width);
  }
}

TEST(LayoutAnnotation, TextWrapAvoidShortLastLineReflowsAnnotatedText) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "A";
  ruby.text_length = 1;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  GLAYINLINE_ParagraphOptions greedy_options{};
  greedy_options.annotations = &ruby;
  greedy_options.annotation_count = 1;
  GLAYINLINE_ParagraphOptions avoiding_options = greedy_options;
  avoiding_options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
  const double width = 6 * kLetter + 2 * kSpace;
  Para greedy("AB AB AB AB", {font.face}, greedy_options);
  Para avoiding("AB AB AB AB", {font.face}, avoiding_options);

  ASSERT_EQ(glayinline_paragraph_layout(greedy.p, width, &greedy.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(avoiding.p, width, &avoiding.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(greedy.layout.line_count, 2u);
  ASSERT_EQ(avoiding.layout.line_count, greedy.layout.line_count);
  EXPECT_LT(greedy.layout.lines[1].extent, width / 3);
  EXPECT_LT(avoiding.layout.lines[avoiding.layout.line_count - 1].start,
      greedy.layout.lines[greedy.layout.line_count - 1].start);
  EXPECT_GT(avoiding.layout.lines[avoiding.layout.line_count - 1].extent,
      greedy.layout.lines[greedy.layout.line_count - 1].extent);
  for (size_t i = 0; i < avoiding.layout.line_count; i++) {
    EXPECT_LE(avoiding.layout.lines[i].extent, width);
  }
}

TEST(LayoutAnnotation, TextWrapBalanceMeasuresRubyReservedAdvance) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 2;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style.faces = faces;
  ruby.style.face_count = 1;
  ruby.style.size = kSize;
  ruby.text = "ABCD";
  ruby.text_length = 4;
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  options.annotations = &ruby;
  options.annotation_count = 1;
  const double width = 6 * kLetter + 2 * kSpace;
  Para para("AB AB AB AB", {font.face}, options);

  ASSERT_EQ(glayinline_paragraph_layout(para.p, width, &para.layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  for (size_t i = 0; i < para.layout.line_count; i++) {
    EXPECT_LE(para.layout.lines[i].extent, width);
  }
}

TEST(LayoutContent, WhiteSpacePreKeepsSoftLineBreaksAndTrailingSpaces) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  options.no_wrap = true;
  options.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
  options.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  Para para("AB  \nC", {font.face}, options);
  double minimum = 0, maximum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, 2 * kLetter + 2 * kSpace);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(maximum, 2 * kLetter + 2 * kSpace);
  ASSERT_EQ(para.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter + 2 * kSpace);
}

TEST(LayoutContent, WhiteSpacePreSuppressesOrdinarySpaceWrapping) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  options.no_wrap = true;
  Para para("AB CD", {font.face}, options);

  ASSERT_EQ(para.lay(2 * kLetter + kSpace), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].end, 5u);
  EXPECT_EQ(para.layout.lines[0].extent, 4 * kLetter + kSpace);
}

TEST(LayoutContent, WhiteSpaceBreakSpacesWrapsAndCountsEachPreservedSpace) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES;
  Para para("AB  CD", {font.face}, options);
  double minimum = 0, maximum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, 2 * kLetter + kSpace);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(maximum, 4 * kLetter + 2 * kSpace);
  ASSERT_EQ(para.lay(2 * kLetter + kSpace), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 3u);
  EXPECT_EQ(para.layout.lines[1].start, 3u);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter + kSpace);
  EXPECT_EQ(para.layout.lines[1].extent, 2 * kLetter + kSpace);
}

TEST(LayoutContent, WhiteSpaceBreakSpacesCountsTrailingSpaceBeforeHardBreak) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES;
  Para para("AB  \nA", {font.face}, options);

  ASSERT_EQ(para.lay(2 * kLetter + kSpace), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 3u);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter + kSpace);
  EXPECT_EQ(para.layout.lines[1].extent, kSpace);
  EXPECT_EQ(para.layout.lines[2].extent, kLetter);
}

/** The lines `text` takes in `width` under one white-space choice, as the source bytes each line starts at. */
static std::vector<size_t> line_starts_under(const char * text, int width, GLAYINLINE_WhiteSpaceCollapse collapse,
    bool no_wrap) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = collapse;
  o.no_wrap = no_wrap;
  Para para(text, {font.face}, o);
  std::vector<size_t> starts;
  EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
  for (size_t i = 0; i < para.layout.line_count; i++) {
    starts.push_back(para.layout.lines[i].start);
  }
  return starts;
}

TEST(LayoutContent, WhiteSpaceEveryCollapseModeCanForbidWrapping) {
  const std::vector<size_t> one{0}, two{0, 3};
  for (int mode = 0; mode <= GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES; mode++) {
    const auto collapse = (GLAYINLINE_WhiteSpaceCollapse)mode;
    SCOPED_TRACE(mode);
    EXPECT_EQ(line_starts_under("AB AB AB", 1, collapse, true), one);
  }
  // A forced break still ends a line where segment breaks are kept.
  EXPECT_EQ(line_starts_under("AB\nAB AB", 1, GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS, true), two);
  EXPECT_EQ(line_starts_under("AB\nAB AB", 1, GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES, true), two);
  EXPECT_EQ(line_starts_under("AB\nAB AB", 1, GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES, true), one);
  EXPECT_EQ(line_starts_under("AB\nAB AB", 1, GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD, true), one);
}

TEST(LayoutContent, WhiteSpaceDiscardDropsSpacesAndTheirBreakOpportunities) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD;
  Para discarded(" A B \t\nA B ", {font.face}, o);
  Para joined("ABAB", {font.face}, GLAYINLINE_ParagraphOptions{});
  ASSERT_EQ(discarded.lay(100000), GLAYINLINE_OK);
  ASSERT_EQ(joined.lay(100000), GLAYINLINE_OK);
  EXPECT_EQ(discarded.layout.lines[0].extent, joined.layout.lines[0].extent);
  // No line breaks where a space was dropped: the four letters stay together however narrow the room.
  ASSERT_EQ(discarded.lay(1), GLAYINLINE_OK);
  EXPECT_EQ(discarded.layout.line_count, 1u);
  // Between ideographs the text itself gives the break, with or without the space that was there.
  EXPECT_EQ(line_starts_under("\xE6\x97\xA5 \xE6\x97\xA5", 1, GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD, false).size(), 2u);
}

TEST(LayoutContent, WhiteSpacePreserveSpacesTurnsTabsAndSegmentBreaksIntoSpaces) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES;
  Para spaces("AB\t\n\r\nAB", {font.face}, o);
  Para written("AB   AB", {font.face}, o);   // the tab, the line feed and the CR LF pair: three spaces
  ASSERT_EQ(spaces.lay(100000), GLAYINLINE_OK);
  ASSERT_EQ(written.lay(100000), GLAYINLINE_OK);
  EXPECT_EQ(spaces.layout.line_count, 1u);
  EXPECT_EQ(spaces.layout.lines[0].extent, written.layout.lines[0].extent);
}

TEST(LayoutContent, WhiteSpaceNowrapMinContentIsTheWholeLine) {
  Font font(latin());
  for (int mode = 0; mode <= GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES; mode++) {
    SCOPED_TRACE(mode);
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = (GLAYINLINE_WhiteSpaceCollapse)mode;
    o.no_wrap = true;
    Para para("AB AB AB", {font.face}, o);
    double min = 0, max = 0;
    ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
    EXPECT_EQ(min, max);
  }
}

TEST(LayoutContent, WhiteSpaceNormalCollapsesAndWrapsWhitespace) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  Para para(" A   B ", {font.face}, options);
  double minimum = 0, maximum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, kLetter);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(maximum, 2 * kLetter + kSpace);
  ASSERT_EQ(para.lay(2 * kLetter + kSpace), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter + kSpace);
}

TEST(LayoutContent, WhiteSpaceNowrapCollapsesAndKeepsOneLine) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  options.no_wrap = true;
  Para para("A   AB\nB", {font.face}, options);
  double minimum = 0, maximum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(maximum, 4 * kLetter + 2 * kSpace);
  EXPECT_EQ(minimum, maximum) << "nothing wraps, so the narrowest the text can be is all of it";
  ASSERT_EQ(para.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].extent, maximum);
}

TEST(LayoutContent, WhiteSpacePreLineCollapsesSpacesAndPreservesBreaks) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  Para para("A   B\n C", {font.face}, options);
  double minimum = 0, maximum = 0;

  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &minimum), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, kLetter);
  EXPECT_EQ(maximum, 2 * kLetter + kSpace);
  ASSERT_EQ(para.lay(maximum), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].extent, maximum);
  EXPECT_EQ(para.layout.lines[1].extent, kLetter);
}

TEST(LayoutContent, WhiteSpacePreKeepsConsecutiveAndTrailingHardBreaks) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  options.no_wrap = true;
  options.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
  Para para("A\n\nB\n", {font.face}, options);

  ASSERT_EQ(para.lay(kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 4u);
  EXPECT_EQ(para.layout.lines[1].extent, 0);
  EXPECT_EQ(para.layout.lines[3].run_count, 0u);
}

TEST(LayoutContent, NoLineIsWiderThanTheMaxOrNarrowerThanItsMinimumAllows) {
  Font font(latin());
  Para para("AB CDE F ABCDEF AB C\nDE FABC D", {font.face});
  double min = 0, max = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  for (double width = 0; width <= max + 200; width += 37) {
    ASSERT_EQ(para.lay(width), GLAYINLINE_OK);
    for (size_t i = 0; i < para.layout.line_count; ++i) {
      const double w = para.layout.lines[i].extent;
      EXPECT_LE(w, std::max(width, min)) << "width " << width << " line " << i;
      EXPECT_LE(w, max) << "width " << width;
    }
  }
  ASSERT_EQ(para.lay(min), GLAYINLINE_OK);
  for (size_t i = 0; i < para.layout.line_count; ++i) {
    EXPECT_LE(para.layout.lines[i].extent, min);
  }
  ASSERT_EQ(para.lay(max), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 2u);
}

TEST(LayoutHit, APointIsTheNearerEdgeOfTheCharacterUnderIt) {
  Font font(latin());
  Para para("ABC", {font.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_Hit h{};
  struct Case { double x; size_t offset; GLAYINLINE_Affinity affinity; };
  for (const Case & c : {Case{-50, 0, GLAYINLINE_AFFINITY_DOWNSTREAM},
           Case{0, 0, GLAYINLINE_AFFINITY_DOWNSTREAM},
           Case{100, 0, GLAYINLINE_AFFINITY_DOWNSTREAM},
           Case{200, 1, GLAYINLINE_AFFINITY_UPSTREAM},
           Case{330, 1, GLAYINLINE_AFFINITY_DOWNSTREAM},
           Case{630, 2, GLAYINLINE_AFFINITY_UPSTREAM},
           Case{900, 3, GLAYINLINE_AFFINITY_UPSTREAM},
           Case{10000, 3, GLAYINLINE_AFFINITY_UPSTREAM}}) {
    ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, c.x, 10, &h), GLAYINLINE_OK);
    EXPECT_EQ(h.offset, c.offset) << c.x;
    EXPECT_EQ(h.affinity, c.affinity) << c.x;
    EXPECT_EQ(h.line, 0u);
  }
  // Above and below the lines is the first and the last.
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 0, -500, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.line, 0u);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 0, 99999, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.line, 0u);
}

TEST(LayoutHit, TheLineIsTheOneUnderThePoint) {
  Font font(latin());
  Para para("AB CD EF", {font.face});
  ASSERT_EQ(para.lay(900), GLAYINLINE_OK);
  GLAYINLINE_Hit h{};
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 10, 640 + 10, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.line, 1u);
  EXPECT_EQ(h.offset, 3u);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 10, 99999, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.line, 2u);
  EXPECT_EQ(h.offset, 6u);
}

TEST(LayoutHit, NothingLandsAfterANewline) {
  Font font(latin());
  Para para("AB\nC", {font.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_Hit h{};
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 5000, 10, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.offset, 2u);
  EXPECT_EQ(h.line, 0u);
  GLAYINLINE_Caret c{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 3, GLAYINLINE_AFFINITY_DOWNSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.line, 1u);
  EXPECT_EQ(c.x, 0);
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 2, GLAYINLINE_AFFINITY_DOWNSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.line, 0u);
  EXPECT_EQ(c.x, 2 * kLetter);
}

TEST(LayoutCaret, ASoftBreakHasTwoPlacesAndTheAffinityChoosesOne) {
  Font font(latin());
  Para para("AB CD", {font.face});
  ASSERT_EQ(para.lay(700), GLAYINLINE_OK);
  GLAYINLINE_Caret c{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 3, GLAYINLINE_AFFINITY_DOWNSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.line, 1u);
  EXPECT_EQ(c.x, 0);
  EXPECT_EQ(c.y, 640);
  EXPECT_EQ(c.length, 640);
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 3, GLAYINLINE_AFFINITY_UPSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.line, 0u);
  EXPECT_EQ(c.x, 2 * kLetter + kSpace);
  // The end of the text, and past it.
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 5, GLAYINLINE_AFFINITY_DOWNSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.line, 1u);
  EXPECT_EQ(c.x, 2 * kLetter);
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 99, GLAYINLINE_AFFINITY_UPSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.x, 2 * kLetter);
  EXPECT_EQ(glayinline_layout_caret(para.p, &para.layout, 0, GLAYINLINE_Affinity(7), &c),
      GLAYINLINE_ERR_INVALID);
}

TEST(LayoutCaret, AnEmptyParagraphHasACaretAtItsAlignedStart) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_RIGHT;
  Para para("", {font.face}, o);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  GLAYINLINE_Caret c{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 0, GLAYINLINE_AFFINITY_DOWNSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.line, 0u);
  EXPECT_EQ(c.length, 640);
}

TEST(LayoutHit, RightToLeftTextIsHitFromTheRight) {
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  Para para("\xD7\x90\xD7\x91", {font.face}, o);   // alef bet
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  // bet occupies [360, 680) and alef [680, 1000).
  GLAYINLINE_Hit h{};
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 990, 5, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.offset, 0u);
  EXPECT_EQ(h.affinity, GLAYINLINE_AFFINITY_DOWNSTREAM);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 700, 5, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.offset, 2u);
  EXPECT_EQ(h.affinity, GLAYINLINE_AFFINITY_UPSTREAM);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 370, 5, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.offset, 4u);
  EXPECT_EQ(h.affinity, GLAYINLINE_AFFINITY_UPSTREAM);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, 5, 5, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.offset, 4u);
  GLAYINLINE_Caret c{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 0, GLAYINLINE_AFFINITY_DOWNSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.x, 1000);
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 4, GLAYINLINE_AFFINITY_UPSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.x, 360);
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 2, GLAYINLINE_AFFINITY_UPSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_EQ(c.x, 680);
}

TEST(LayoutRects, ARangeIsOneRectangleWhereItIsContiguous) {
  Font font(latin());
  Para para("ABCD", {font.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_Rect r[4];
  size_t n = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 1, 3, r, 4, &n), GLAYINLINE_OK);
  ASSERT_EQ(n, 1u);
  EXPECT_EQ(r[0].x, kLetter);
  EXPECT_EQ(r[0].width, 2 * kLetter);
  EXPECT_EQ(r[0].y, 0);
  EXPECT_EQ(r[0].height, 640);
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 2, 2, r, 4, &n), GLAYINLINE_OK);
  EXPECT_EQ(n, 0u);
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 99, nullptr, 0, &n),
      GLAYINLINE_OK);
  EXPECT_EQ(n, 1u);
}

TEST(LayoutRects, ARangeAcrossLinesGivesARectanglePerLine) {
  Font font(latin());
  Para para("AB CD", {font.face});
  ASSERT_EQ(para.lay(700), GLAYINLINE_OK);
  GLAYINLINE_Rect r[4];
  size_t n = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 1, 4, r, 4, &n), GLAYINLINE_OK);
  ASSERT_EQ(n, 2u);
  EXPECT_EQ(r[0].x, kLetter);
  EXPECT_EQ(r[0].width, kLetter + kSpace);
  EXPECT_EQ(r[0].y, 0);
  EXPECT_EQ(r[1].x, 0);
  EXPECT_EQ(r[1].width, kLetter);
  EXPECT_EQ(r[1].y, 640);
}

TEST(LayoutRects, ABidirectionalRangeCanBeTwoSeparateRectangles) {
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  // A, space, then alef and bet read right to left: bet is on the left of alef.
  Para para("A \xD7\x90\xD7\x91 B", {font.face}, o);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_Rect r[4];
  size_t n = 0;
  // The bytes of "A ", and alef: the space is at [320, 480), bet at [480, 800)
  // and alef at [800, 1120).
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 4, r, 4, &n), GLAYINLINE_OK);
  ASSERT_EQ(n, 2u);
  EXPECT_EQ(r[0].x, 0);
  EXPECT_EQ(r[0].width, kLetter + kSpace);
  EXPECT_EQ(r[1].x, kLetter + kSpace + kLetter);
  EXPECT_EQ(r[1].width, kLetter);
}

TEST(LayoutJustify, SpacesGrowSoAFullLineFillsTheWidth) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  Para para("AB CD EF", {font.face}, o);
  ASSERT_EQ(para.lay(1500), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & l0 = para.layout.lines[0];
  EXPECT_TRUE(l0.justified);
  EXPECT_ON_GRID(l0.extent, 1500, para.p);
  EXPECT_EQ(l0.offset, 0);
  const GLAYINLINE_LineRun & run = l0.runs[0];
  ASSERT_GE(run.glyph_count, 5u);
  EXPECT_ON_GRID(run.glyphs[2].advance, kSpace + 60, para.p);    // the one space that counts
  EXPECT_ON_GRID(run.glyphs[3].pen_x, 2 * kLetter + kSpace + 60, para.p);
  EXPECT_EQ(run.glyphs[5].advance, kSpace);         // the hanging one is left
  const GLAYINLINE_Line & l1 = para.layout.lines[1];
  EXPECT_FALSE(l1.justified);
  EXPECT_EQ(l1.extent, 2 * kLetter);
}

TEST(LayoutJustify, RubyTakesAutosOpportunitiesButNoneAtASpaceOrBetweenBopomofo) {
  // 日本 ㄅㄆ日 set justified wider than it is: which glyphs widen.
  Font font({0x65e5, 0x672c, 0x3105, 0x3106, 0x20});
  const std::string text = "日本 \xE3\x84\x85\xE3\x84\x86日";
  auto widened = [&](GLAYINLINE_Justify justify) {
    GLAYINLINE_ParagraphOptions o{};
    o.align = GLAYINLINE_ALIGN_JUSTIFY;
    o.align_last = GLAYINLINE_ALIGN_LAST_JUSTIFY;
    o.justify = justify;
    Para plain(text, {font.face}), set(text, {font.face}, o);
    EXPECT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(set.lay(plain.layout.lines[0].extent + 6 * kSize), GLAYINLINE_OK);
    auto room = [](const GLAYINLINE_Line & line) {
      std::vector<double> r;
      for (size_t k = 0; k < line.run_count; k++) {
        for (size_t i = 0; i < line.runs[k].glyph_count; i++) {
          const auto & g = line.runs[k].glyphs[i];
          r.push_back(g.advance + g.space_before + g.space_after);
        }
      }
      return r;
    };
    const std::vector<double> a = room(plain.layout.lines[0]), b = room(set.layout.lines[0]);
    std::vector<bool> out;
    EXPECT_EQ(a.size(), b.size());
    for (size_t i = 0; i < a.size() && i < b.size(); i++) out.push_back(b[i] > a[i]);
    return out;
  };
  EXPECT_EQ(widened(GLAYINLINE_JUSTIFY_AUTO), (std::vector<bool>{true, true, true, true, true, false}));
  EXPECT_EQ(widened(GLAYINLINE_JUSTIFY_RUBY), (std::vector<bool>{true, true, false, false, true, false}))
      << "after the ideographs and before one, but not at the space or between ㄅ and ㄆ";
}

TEST(LayoutJustify, ALineEndingInANewlineOrWithNoSpaceIsLeftAlone) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  Para hard("AB CD\nEF", {font.face}, o);
  ASSERT_EQ(hard.lay(1500), GLAYINLINE_OK);
  EXPECT_FALSE(hard.layout.lines[0].justified);
  EXPECT_EQ(hard.layout.lines[0].extent, 2 * 640 + kSpace);
  Para word("ABCD EF", {font.face}, o);
  ASSERT_EQ(word.lay(1400), GLAYINLINE_OK);
  ASSERT_EQ(word.layout.line_count, 2u);
  EXPECT_FALSE(word.layout.lines[0].justified);   // only a hanging space
  Para unbounded("AB CD", {font.face}, o);
  ASSERT_EQ(unbounded.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_FALSE(unbounded.layout.lines[0].justified);
}

TEST(LayoutJustify, WhiteSpacePreAndAlignLastJustifyIncludeTrailingSpaces) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  options.no_wrap = true;
  options.align = GLAYINLINE_ALIGN_JUSTIFY;
  options.align_last = GLAYINLINE_ALIGN_LAST_JUSTIFY;
  Para para("AB  \nCD  \nEF", {font.face}, options);
  const double width = 200 * 64;

  ASSERT_EQ(para.lay(width), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 3u);
  EXPECT_TRUE(para.layout.lines[0].justified);
  EXPECT_EQ(para.layout.lines[0].extent, width);
  EXPECT_TRUE(para.layout.lines[1].justified);
  EXPECT_EQ(para.layout.lines[1].extent, width);
  EXPECT_FALSE(para.layout.lines[2].justified);
  EXPECT_EQ(para.layout.lines[2].extent, 2 * kLetter);
}

TEST(LayoutJustify, TheRemainderIsSharedOutOneUnitAtATime) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  Para para("A B C D E", {font.face}, o);
  // Letters 320 and spaces 160: "A B C" is 1280 and D would make 1760.
  ASSERT_EQ(para.lay(1441), GLAYINLINE_OK);
  const GLAYINLINE_Line & l = para.layout.lines[0];
  EXPECT_TRUE(l.justified);
  // 161 over two spaces, on the paragraph's grid: the first takes the one step the halves cannot share.
  const double step = glayinline_paragraph_resolution(para.p);
  const double first = l.runs[0].glyphs[1].advance - kSpace, second = l.runs[0].glyphs[3].advance - kSpace;
  EXPECT_ON_GRID(l.extent, 1441, para.p);
  EXPECT_NEAR(first - second, step, step * 1e-9);
  EXPECT_NEAR(first + second, l.extent - 1280, step * 1e-9);
}

std::vector<uint32_t> latin_ellipsis() {
  return {'A', 'B', 'C', 'D', 'E', 'F', ' ', 0x2026};
}

GLAYINLINE_ParagraphOptions truncating(size_t lines, const char * mark = "\xE2\x80\xA6") {
  GLAYINLINE_ParagraphOptions o{};
  o.max_lines = lines;
  o.ellipsis = mark;
  return o;
}

TEST(LayoutTruncate, TheLastLineIsCutToMakeRoomForTheMark) {
  Font font(latin_ellipsis());
  Para para("AB CD EF", {font.face}, truncating(1));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(900), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 1u);
  EXPECT_TRUE(l.truncated);
  const GLAYINLINE_Line & line = l.lines[0];
  EXPECT_TRUE(line.truncated);
  // Room for 580 beside a 320 mark: one letter, then the mark.
  EXPECT_EQ(line.extent, 2 * kLetter);
  EXPECT_EQ(line.end, 1u);
  ASSERT_EQ(line.run_count, 2u);
  EXPECT_FALSE(line.runs[0].ellipsis);
  EXPECT_TRUE(line.runs[1].ellipsis);
  EXPECT_EQ(line.runs[1].pos, kLetter);
  EXPECT_EQ(line.runs[1].glyph_count, 1u);
  EXPECT_EQ(line.runs[1].glyphs[0].glyph, 8u);
  EXPECT_EQ(line.runs[1].start, line.runs[1].end);
}

TEST(LayoutTruncate, NothingIsCutWhenTheTextFits) {
  Font font(latin_ellipsis());
  Para para("AB CD", {font.face}, truncating(2));
  ASSERT_EQ(para.lay(700), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 2u);
  EXPECT_FALSE(para.layout.truncated);
  EXPECT_FALSE(para.layout.lines[1].truncated);
  Para two("AB CD EF", {font.face}, truncating(2));
  ASSERT_EQ(two.lay(700), GLAYINLINE_OK);
  ASSERT_EQ(two.layout.line_count, 2u);
  EXPECT_TRUE(two.layout.truncated);
  EXPECT_FALSE(two.layout.lines[0].truncated);
  EXPECT_TRUE(two.layout.lines[1].truncated);
}

TEST(LayoutTruncate, AWordTooWideForItsLineIsCutToo) {
  Font font(latin_ellipsis());
  Para para("ABCDEF", {font.face}, truncating(1));
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_TRUE(line.truncated);
  EXPECT_EQ(line.end, 2u);               // 680 of room: two letters
  EXPECT_EQ(line.extent, 3 * kLetter);
}

TEST(LayoutTruncate, WithoutAMarkTheLinesAreSimplyCut) {
  Font font(latin_ellipsis());
  Para para("AB CD EF", {font.face}, truncating(1, nullptr));
  ASSERT_EQ(para.lay(900), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_TRUE(para.layout.truncated);
  EXPECT_FALSE(para.layout.lines[0].truncated);
  EXPECT_EQ(para.layout.lines[0].run_count, 2u);   // the word and its hanging space
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter);
}

static GLAYINLINE_ParagraphOptions overflowing() {
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  o.no_wrap = true;
  o.ellipsis = "\xE2\x80\xA6";
  o.overflow_ellipsis = true;
  return o;
}

TEST(LayoutTruncate, TextOverflowEllipsisCutsEveryLineThatOverflowsAndOnlyThose) {
  Font font(latin_ellipsis());
  // Three lines that cannot break: the first fits in 1000, the others are wider. Room for the mark leaves 680: two letters.
  Para para("AB\nABCDEF\nABC DEF", {font.face}, overflowing());
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_TRUE(l.truncated);
  EXPECT_FALSE(l.lines[0].truncated) << "it fits";
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter);
  ASSERT_TRUE(l.lines[1].truncated);
  EXPECT_EQ(l.lines[1].start, 3u);
  EXPECT_EQ(l.lines[1].end, 5u) << "AB is what shows";
  EXPECT_EQ(l.lines[1].extent, 3 * kLetter);
  ASSERT_GE(l.lines[1].run_count, 2u);
  EXPECT_TRUE(l.lines[1].runs[l.lines[1].run_count - 1].ellipsis);
  ASSERT_TRUE(l.lines[2].truncated);
  EXPECT_EQ(l.lines[2].start, 10u);
  EXPECT_EQ(l.lines[2].end, 12u);
  EXPECT_EQ(l.lines[2].extent, 3 * kLetter);
  EXPECT_TRUE(l.lines[2].runs[l.lines[2].run_count - 1].ellipsis);
}

TEST(LayoutTruncate, TextOverflowEllipsisNeedsAMarkAWidthAndTheOption) {
  Font font(latin_ellipsis());
  GLAYINLINE_ParagraphOptions none = overflowing();
  none.overflow_ellipsis = false;
  Para off("ABCDEF", {font.face}, none);
  ASSERT_EQ(off.lay(1000), GLAYINLINE_OK);
  EXPECT_FALSE(off.layout.lines[0].truncated) << "no option";
  EXPECT_FALSE(off.layout.truncated);
  EXPECT_EQ(off.layout.lines[0].extent, 6 * kLetter);
  GLAYINLINE_ParagraphOptions nomark = overflowing();
  nomark.ellipsis = nullptr;
  Para bare("ABCDEF", {font.face}, nomark);
  ASSERT_EQ(bare.lay(1000), GLAYINLINE_OK);
  EXPECT_FALSE(bare.layout.lines[0].truncated) << "no mark";
  EXPECT_EQ(bare.layout.lines[0].extent, 6 * kLetter);
  Para wide("ABCDEF", {font.face}, overflowing());
  ASSERT_EQ(wide.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_FALSE(wide.layout.lines[0].truncated) << "no width to overflow";
  ASSERT_EQ(wide.lay(6 * kLetter), GLAYINLINE_OK);
  EXPECT_FALSE(wide.layout.lines[0].truncated) << "exactly as wide as the room fits";
  ASSERT_EQ(wide.lay(6 * kLetter - 1), GLAYINLINE_OK);
  EXPECT_TRUE(wide.layout.lines[0].truncated) << "a hair wider does not";
}

TEST(LayoutTruncate, TextOverflowEllipsisAndALineLimitWorkTogether) {
  Font font(latin_ellipsis());
  GLAYINLINE_ParagraphOptions o = overflowing();
  o.max_lines = 2;
  Para para("ABCDEF\nAB\nAB", {font.face}, o);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 2u);
  EXPECT_TRUE(l.lines[0].truncated) << "overflows";
  EXPECT_TRUE(l.lines[1].truncated) << "text follows the last line";
  EXPECT_TRUE(l.truncated);
}

TEST(LayoutTruncate, TheMarkOfARightToLeftParagraphIsOnTheLeft) {
  std::vector<uint32_t> chars = latin_and_hebrew();
  chars.push_back(0x2026);
  Font font(chars);
  GLAYINLINE_ParagraphOptions o = truncating(1);
  o.direction = GFNT_BIDI_RTL;
  Para para("\xD7\x90\xD7\x91 \xD7\x92\xD7\x90", {font.face}, o);
  ASSERT_EQ(para.lay(900), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_TRUE(line.truncated);
  ASSERT_GE(line.run_count, 2u);
  EXPECT_TRUE(line.runs[0].ellipsis);
  EXPECT_EQ(line.runs[0].pos, line.offset);
}

TEST(LayoutTruncate, EveryAllocationFailureWhileJustifyingAndTruncatingIsReported) {
  Font font(latin_ellipsis());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  const std::string text = "AB CD EF AB CD EF";
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  GLAYINLINE_ParagraphOptions o = truncating(2);
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  size_t requests = 0;
  {
    glayinlinetest::FailingAllocator counting(static_cast<size_t>(-1));
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o,
                  counting.get(), &p, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(p, 700, &l, nullptr), GLAYINLINE_OK);
    EXPECT_TRUE(l.truncated);
    requests = counting.requests();
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(counting.live(), 0u);
  }
  for (size_t fail = 0; fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    GLAYINLINE_Result r = glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o,
        failing.get(), &p, nullptr);
    if (r == GLAYINLINE_OK) {
      r = glayinline_paragraph_layout(p, 700, &l, nullptr);
    }
    EXPECT_TRUE(r == GLAYINLINE_OK || r == GLAYINLINE_ERR_OOM) << "request " << fail;
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

GLAYINLINE_TextSpan plain_span(const Font & font, size_t length, double size = kSize) {
  static const GFNT_Face * faces[1];
  faces[0] = font.face;
  GLAYINLINE_TextSpan span{};
  span.length = length;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = size;
  return span;
}

/** What font itself gives for @p text in @p font at @p px CSS pixels with these capitals and position. */
GFNT_ShapedRun font_shapes(const Font & font, const std::u32string & text, GFNT_ShapeCaps caps,
    GFNT_ShapePosition position, double px, GFNT_FaceRuns * keep) {
  const GFNT_Face * faces[1] = {font.face};
  GFNT_ShapeOptions so{};
  so.caps = caps;
  so.position = position;
  so.font_size_px = static_cast<GFNT_F26Dot6>(px * 64);
  std::vector<uint32_t> cps(text.begin(), text.end());
  EXPECT_EQ(gfnt_faces_shape(faces, 1, cps.data(), cps.size(), &so, nullptr, keep, nullptr), GFNT_OK);
  EXPECT_EQ(keep->count, 1u);
  return keep->runs[0].run;
}

/** A committed fixture font, loaded from tests/data/fonts. */
struct FileFont {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  explicit FileFont(const char * name) {
    std::ifstream in(glayinlinetest::data(std::string("fonts/") + name), std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    EXPECT_FALSE(bytes.empty()) << name;
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr, nullptr, &blob,
                  nullptr), GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  }
  FileFont(const FileFont &) = delete;
  FileFont & operator=(const FileFont &) = delete;
  ~FileFont() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

TEST(LayoutVariation, EachFaceOfAListIsUsedAtItsOwnLocation) {
  // The first face has only "A" and no axes, so "B" is the second's, a variable face whose weight changes its
  // advance (HVAR), its outline (gvar) and its line metrics (MVAR). Given a location for the second face, B is
  // shaped, inked and measured there, and its run says so; given each face's own default, B is at it even when
  // the span's location is the heavy one. A location is in one face's coordinates, so the span's alone, given
  // to a list with a face that has no axes, is refused with font's diagnostic.
  Font plain({'A'}, true);
  FileFont variable("variable-hvar.ttf");
  const GFNT_Face * faces[2] = {plain.face, variable.face};
  GFNT_F16Dot16 user[2] = {900 << 16, 100 << 16};
  GFNT_F2Dot14 normal[2] = {0, 0};
  ASSERT_EQ(gfnt_face_normalize(variable.face, user, 2, normal, 2, nullptr), GFNT_OK);
  const GFNT_Variation heavy{normal, 2, GFNT_DELTA_ROUND_HALF_UP};
  // What font says of B at the two locations.
  uint32_t b_glyph = 0;
  ASSERT_EQ(gfnt_face_glyph_for_codepoint(variable.face, 'B', &b_glyph, nullptr), GFNT_OK);
  auto advance_at = [&](const GFNT_Variation * v) {
    const uint32_t b = 'B';
    GFNT_ShapeOptions so{};
    so.variation = v;
    GFNT_ShapedRun run{};
    EXPECT_EQ(gfnt_face_shape(variable.face, &b, 1, &so, nullptr, &run, nullptr), GFNT_OK);
    const double a = run.count ? run.glyphs[0].x_advance * kSize / 1000.0 : 0;
    gfnt_shaped_run_free(&run);
    return a;
  };
  auto ascent_at = [&](const GFNT_Variation * v) {
    GFNT_LineMetrics m{};
    EXPECT_EQ(gfnt_face_line_metrics(variable.face, GFNT_LINE_METRICS_FONT, v, &m, nullptr), GFNT_OK);
    return m.ascent * kSize / 1000.0;
  };
  ASSERT_NE(advance_at(&heavy), advance_at(nullptr)) << "the fixture's weight must move B's advance";
  ASSERT_NE(ascent_at(&heavy), ascent_at(nullptr)) << "and its ascent";

  struct Case {
    const char * name;
    const GFNT_Variation * span;
    std::vector<const GFNT_Variation *> each;
    const GFNT_Variation * want;
  };
  for (const Case & c : {Case{"the second face's own", nullptr, {nullptr, &heavy}, &heavy},
           Case{"each face's default, over the span's", &heavy, {nullptr, nullptr}, nullptr}}) {
    GLAYINLINE_TextSpan span{};
    span.length = 2;
    span.style.faces = faces;
    span.style.face_count = 2;
    span.style.size = kSize;
    span.style.variation = c.span;
    span.style.face_variations = c.each.empty() ? nullptr : c.each.data();
    Para para("AB", {span});
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.name;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << c.name;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.run_count, 2u) << c.name;
    const GLAYINLINE_LineRun & b = line.runs[1];
    EXPECT_EQ(b.face_index, 1u) << c.name;
    EXPECT_EQ(b.variation, c.want) << c.name;
    EXPECT_EQ(line.runs[0].variation, c.each[0]) << c.name;
    EXPECT_ON_GRID(b.glyphs[0].advance, advance_at(c.want), para.p) << c.name;
    EXPECT_GE(line.ascent, ascent_at(c.want) - glayinline_paragraph_resolution(para.p)) << c.name;
    EXPECT_ON_GRID(b.ascent, ascent_at(c.want), para.p) << c.name << ": the run's own ascent, at its location";
    // The ink: B's outline at the location, placed at its pen.
    GFNT_Outline * outline = nullptr;
    GFNT_Box box{};
    ASSERT_EQ(gfnt_face_glyph_outline(variable.face, b_glyph, c.want, nullptr, &outline, nullptr), GFNT_OK);
    ASSERT_EQ(gfnt_outline_bounds(outline, &box), GFNT_OK);
    gfnt_outline_destroy(outline);
    const double right = b.glyphs[0].x + box.x_max / 64.0 * kSize / 1000.0;
    EXPECT_NEAR(line.ink.x + line.ink.width, right, 2 * glayinline_paragraph_resolution(para.p)) << c.name;
  }
  GLAYINLINE_TextSpan span{};
  span.length = 2;
  span.style.faces = faces;
  span.style.face_count = 2;
  span.style.size = kSize;
  span.style.variation = &heavy;
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Error error{};
  EXPECT_EQ(glayinlinetest::create_in_64ths("AB", 2, &span, 1, nullptr, nullptr, &p, &error), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(error.font.result, GFNT_ERR_INVALID);
  glayinline_paragraph_free(p);
}

TEST(LayoutSizeAdjust, EachFaceIsSizedByItsOwnMetric) {
  // font-size-adjust: ex-height 0.25. A's face has an x-height of 0.5 em and B's 0.4, so A is set at half the
  // span's size and B at 0.625 of it, each by its own metric (CSS Fonts 5 and Firefox; Chromium sizes every
  // face by the first's). from-font takes the first face's 0.5: A keeps the span's size and B is 1.25 of it.
  // The run's line metrics are its face's at that size.
  Font a_face({'A'}, true, 500);
  Font b_face({'B'}, true, 400);
  const GFNT_Face * faces[2] = {a_face.face, b_face.face};
  struct Case {
    const char * name;
    GLAYINLINE_SizeAdjust adjust;
    double a, b;
  };
  for (const Case & c : {Case{"ex-height 0.25", {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0.25, false}, 0.5, 0.625},
           Case{"from-font", {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0, true}, 1.0, 1.25},
           Case{"none", {GLAYINLINE_SIZE_ADJUST_NONE, 0, false}, 1.0, 1.0}}) {
    GLAYINLINE_TextSpan span{};
    span.length = 2;
    span.style.faces = faces;
    span.style.face_count = 2;
    span.style.size = kSize;
    span.style.size_adjust = c.adjust;
    Para para("AB", {span});
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.name;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << c.name;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.run_count, 2u) << c.name;
    EXPECT_ON_GRID(line.runs[0].size, c.a * kSize, para.p) << c.name;
    EXPECT_ON_GRID(line.runs[1].size, c.b * kSize, para.p) << c.name;
    EXPECT_ON_GRID(line.runs[0].glyphs[0].advance, 0.5 * c.a * kSize, para.p) << c.name;
    EXPECT_ON_GRID(line.runs[1].glyphs[0].advance, 0.5 * c.b * kSize, para.p) << c.name;
    // Both faces ascend 0.8 em and descend 0.2: each run's at its own size, the line's the larger run's.
    EXPECT_ON_GRID(line.runs[0].ascent, 0.8 * c.a * kSize, para.p) << c.name;
    EXPECT_ON_GRID(line.runs[1].ascent, 0.8 * c.b * kSize, para.p) << c.name;
    EXPECT_ON_GRID(line.runs[1].descent, 0.2 * c.b * kSize, para.p) << c.name;
    EXPECT_ON_GRID(line.ascent, 0.8 * std::max(c.a, c.b) * kSize, para.p) << c.name;
  }
}

TEST(LayoutSizeAdjust, AMissingMetricTakesCssValuesFallback) {
  // A face with no OS/2 has neither an x-height nor a cap height, and this one has no "0" and no U+6C34:
  // CSS Values 4's fallbacks are 0.5 em for ex and ch, the ascent (0.8 em) for cap, and 1 em for ic. Each
  // value below is half of that, so the face is set at half the span's size.
  Font face({'A'}, true);
  const std::vector<std::pair<GLAYINLINE_SizeAdjustMetric, double>> metrics = {
      {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0.25}, {GLAYINLINE_SIZE_ADJUST_CAP_HEIGHT, 0.4},
      {GLAYINLINE_SIZE_ADJUST_CH_WIDTH, 0.25}, {GLAYINLINE_SIZE_ADJUST_IC_WIDTH, 0.5},
      {GLAYINLINE_SIZE_ADJUST_IC_HEIGHT, 0.5}};
  for (const auto & m : metrics) {
    GLAYINLINE_TextSpan span = plain_span(face, 1);
    span.style.size_adjust = {m.first, m.second, false};
    Para para("A", {span});
    ASSERT_EQ(para.created, GLAYINLINE_OK) << m.first;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << m.first;
    EXPECT_ON_GRID(para.layout.lines[0].runs[0].size, kSize / 2, para.p) << m.first;
  }
}

TEST(LayoutSizeAdjust, AVariableFacesXHeightIsReadAtItsLocation) {
  // variable-hvar.ttf's x-height is 520 at its default and moves with the weight (MVAR xhgt): at wght=900
  // the face is sized by the x-height there, which font reports for the location.
  FileFont variable("variable-hvar.ttf");
  GFNT_F16Dot16 user[2] = {900 << 16, 100 << 16};
  GFNT_F2Dot14 normal[2] = {0, 0};
  ASSERT_EQ(gfnt_face_normalize(variable.face, user, 2, normal, 2, nullptr), GFNT_OK);
  const GFNT_Variation heavy{normal, 2, GFNT_DELTA_ROUND_HALF_UP};
  int32_t x_height = 0;
  ASSERT_EQ(gfnt_face_mvar_value(variable.face, GFNT_TAG('x', 'h', 'g', 't'), 520, &heavy, &x_height, nullptr),
      GFNT_OK);
  ASSERT_NE(x_height, 520) << "the weight must move the x-height for this to say anything";
  for (const GFNT_Variation * at : {static_cast<const GFNT_Variation *>(nullptr), &heavy}) {
    const GFNT_Face * faces[1] = {variable.face};
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.variation = at;
    span.style.size_adjust = {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0.26, false};
    Para para("B", {span});
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const double own = (at ? x_height : 520) / 1000.0;
    EXPECT_ON_GRID(para.layout.lines[0].runs[0].size, kSize * 0.26 / own, para.p) << (at ? "heavy" : "default");
  }
}

TEST(LayoutSizeAdjust, AnAspectThatIsNotANumberOrIsNegativeIsRefused) {
  // An aspect of 0 is valid (it sets the text at size 0, tested with LayoutSizeZero); from-font ignores the
  // value; an unknown metric is refused.
  Font face({'A'}, true);
  const std::vector<std::pair<GLAYINLINE_SizeAdjust, GLAYINLINE_Result>> cases = {
      {{GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0, false}, GLAYINLINE_OK},
      {{GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, -0.5, false}, GLAYINLINE_ERR_INVALID},
      {{GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, std::nan(""), false}, GLAYINLINE_ERR_INVALID},
      {{GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, INFINITY, false}, GLAYINLINE_ERR_INVALID},
      {{static_cast<GLAYINLINE_SizeAdjustMetric>(GLAYINLINE_SIZE_ADJUST_IC_HEIGHT + 1), 0.5, false},
       GLAYINLINE_ERR_INVALID},
      {{GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, -1, true}, GLAYINLINE_OK},
  };
  for (const auto & c : cases) {
    GLAYINLINE_TextSpan span = plain_span(face, 1);
    span.style.size_adjust = c.first;
    Para para("A", {span});
    EXPECT_EQ(para.created, c.second) << c.first.metric << " " << c.first.value << " " << c.first.from_font;
  }
}

TEST(LayoutCaps, SyntheticSmallCapitalsComeOutAsFontShapesThem) {
  // The face has no smcp, so small-caps makes the lowercase letter a synthetic capital: font scales its
  // advance (0.7 here, the face having no x-height), and the layout carries the flag and the run's scale,
  // and draws its ink at that scale.
  Font font({'a', 'A', ' '}, true);
  GFNT_FaceRuns direct{};
  const GFNT_ShapedRun run = font_shapes(font, U"aA", GFNT_CAPS_SMALL, GFNT_POSITION_NORMAL, kSize / 64, &direct);
  ASSERT_GT(run.small_caps_scale, 0);
  ASSERT_EQ(run.count, 2u);
  GLAYINLINE_TextSpan span = plain_span(font, 2);
  span.style.caps = GFNT_CAPS_SMALL;
  Para para("aA", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_LineRun & got = para.layout.lines[0].runs[0];
  ASSERT_EQ(got.glyph_count, 2u);
  EXPECT_EQ(got.small_caps_scale, run.small_caps_scale / 16384.0);
  EXPECT_EQ(got.position_scale, 0);
  for (size_t g = 0; g < 2; g++) {
    EXPECT_EQ(got.glyphs[g].glyph, run.glyphs[g].glyph) << g;
    EXPECT_EQ(got.glyphs[g].synthetic, run.glyphs[g].synthetic) << g;
    EXPECT_ON_GRID(got.glyphs[g].advance, run.glyphs[g].x_advance * kSize / 1000, para.p) << g;
  }
  EXPECT_EQ(got.glyphs[0].synthetic, GFNT_SYNTHETIC_SMALL_CAP);
  EXPECT_EQ(got.glyphs[1].synthetic, 0);
  gfnt_face_runs_free(&direct);
  // The ink: the capital's square is 700 units tall, the synthetic one 0.7 of that.
  GLAYINLINE_TextSpan one = plain_span(font, 1);
  one.style.caps = GFNT_CAPS_SMALL;
  Para synthetic("a", {one});
  ASSERT_EQ(synthetic.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_NEAR(synthetic.layout.lines[0].ink.height, 700 * kSize / 1000 * run.small_caps_scale / 16384.0, 1.0);

  // font-synthesis-small-caps: none leaves the letter as it is.
  span.style.forbid_synthesis = GFNT_SYNTHESIS_NO_SMALL_CAPS;
  Para plain("aA", {span});
  ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(plain.layout.lines[0].runs[0].glyphs[0].synthetic, 0);
  EXPECT_EQ(plain.layout.lines[0].runs[0].small_caps_scale, 0);
  EXPECT_EQ(plain.layout.lines[0].runs[0].glyphs[0].advance, kLetter);
}

TEST(LayoutCaps, ASyntheticPositionIsScaledByTheSizeInCssPixels) {
  // font reduces a synthetic superscript to 0.82 at 20 CSS pixels and less, and to two thirds at 45 and more:
  // the size it is told is the span's in CSS pixels, whatever unit the caller works in and whatever internal
  // scale the paragraph is laid out at.
  Font font(latin(), true);
  for (double px : {16.0, 50.0}) {
    GFNT_FaceRuns direct{};
    const GFNT_ShapedRun run = font_shapes(font, U"AB", GFNT_CAPS_NORMAL, GFNT_POSITION_SUPER, px, &direct);
    ASSERT_GT(run.position_scale, 0);
    for (double unit : {1.0 / 64, 1.0}) {
      GLAYINLINE_TextSpan span = plain_span(font, 2, px / unit);
      span.style.position = GFNT_POSITION_SUPER;
      GLAYINLINE_ParagraphOptions options{};
      options.css_px_per_unit = unit;
      Para para("AB", {span}, options);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      const GLAYINLINE_LineRun & got = para.layout.lines[0].runs[0];
      EXPECT_EQ(got.position_scale, run.position_scale / 16384.0) << px << " px, unit " << unit;
      EXPECT_EQ(got.glyphs[0].synthetic, GFNT_SYNTHETIC_POSITION);
      // An ellipsis is shaped apart, with the span's style: it is a superscript too.
      options.max_lines = 1;
      options.ellipsis = "A";
      Para cut("AB AB AB", {plain_span(font, 8, px / unit)}, options);
      cut.spans[0].style.position = GFNT_POSITION_SUPER;
      glayinline_paragraph_free(cut.p);
      cut.p = nullptr;
      ASSERT_EQ(glayinlinetest::create_in_64ths("AB AB AB", 8, cut.spans.data(), 1, &options, nullptr, &cut.p,
                    nullptr), GLAYINLINE_OK);
      ASSERT_EQ(cut.lay(1.5 * px / unit), GLAYINLINE_OK);
      ASSERT_TRUE(cut.layout.truncated);
      const GLAYINLINE_Line & line = cut.layout.lines[0];
      const GLAYINLINE_LineRun * mark = nullptr;
      for (size_t k = 0; k < line.run_count; k++) {
        if (line.runs[k].ellipsis) mark = &line.runs[k];
      }
      ASSERT_NE(mark, nullptr);
      EXPECT_EQ(mark->position_scale, run.position_scale / 16384.0) << "the ellipsis's run";
      EXPECT_EQ(mark->glyphs[0].synthetic, GFNT_SYNTHETIC_POSITION);
    }
    gfnt_face_runs_free(&direct);
  }
}

TEST(LayoutCaps, AnUnknownCapsPositionOrSynthesisValueIsRefused) {
  Font font(latin());
  for (int k = 0; k < 3; k++) {
    GLAYINLINE_TextSpan span = plain_span(font, 2);
    if (k == 0) span.style.caps = static_cast<GFNT_ShapeCaps>(GFNT_CAPS_TITLING + 1);
    if (k == 1) span.style.position = static_cast<GFNT_ShapePosition>(GFNT_POSITION_SUPER + 1);
    if (k == 2) span.style.forbid_synthesis = 4;
    Para para("AB", {span});
    EXPECT_EQ(para.created, GLAYINLINE_ERR_INVALID) << k;
  }
}

TEST(LayoutSpacing, EachCharacterIsFollowedByTheExtraSpace) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 3);
  span.style.letter_spacing = 64;
  Para para("ABC", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[0];
  EXPECT_EQ(run.glyphs[1].pen_x, kLetter + 64);
  EXPECT_EQ(run.glyphs[2].pen_x, 2 * (kLetter + 64));
  EXPECT_EQ(para.layout.lines[0].extent, 3 * (kLetter + 64));
  span.style.letter_spacing = -32;
  Para tight("ABC", {span});
  ASSERT_EQ(tight.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(tight.layout.lines[0].extent, 3 * (kLetter - 32));
}

TEST(LayoutSpacing, NegativeSpacingLargerThanTheAdvanceMovesThePenBack) {
  // CSS allows negative letter-spacing with no lower bound, and leaves the limit to the implementation.
  // Here, as in Chromium: past a glyph's advance the pen goes back, each character's rectangle runs from
  // where the pen ends to where it began, and text that measures less than nothing is a line of width 0.
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 3);
  span.style.letter_spacing = -2 * kLetter;
  Para para("ABC", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Error error{};
  ASSERT_EQ(glayinline_paragraph_layout(para.p, GLAYINLINE_UNBOUNDED, &para.layout, &error), GLAYINLINE_OK)
      << (error.message ? error.message : "no diagnostic");
  const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[0];
  ASSERT_EQ(run.glyph_count, 3u);
  for (size_t g = 0; g < 3; g++) {
    EXPECT_EQ(run.glyphs[g].pen_x, -static_cast<double>(g) * kLetter) << g;
    EXPECT_EQ(run.glyphs[g].advance, -kLetter) << g;
  }
  EXPECT_EQ(para.layout.lines[0].extent, 0);
  double min = -1, max = -1;
  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  EXPECT_EQ(min, 0);
  EXPECT_EQ(max, 0);
  GLAYINLINE_Rect rect{};
  size_t count = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 1, 2, &rect, 1, &count), GLAYINLINE_OK);
  ASSERT_EQ(count, 1u);
  EXPECT_EQ(rect.x, -2 * kLetter) << "B's rectangle runs back from its pen";
  EXPECT_EQ(rect.width, kLetter);
  GLAYINLINE_Caret caret{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 1, GLAYINLINE_AFFINITY_DOWNSTREAM, &caret), GLAYINLINE_OK);
  EXPECT_EQ(caret.x, -kLetter) << "the caret before B is at B's pen";
  // B occupies -640 to -320 and begins on the right, at its pen: a point nearer the pen hits its start.
  GLAYINLINE_Hit hit{};
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, -1.25 * kLetter, 1, &hit), GLAYINLINE_OK);
  EXPECT_EQ(hit.offset, 1u);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, -1.75 * kLetter, 1, &hit), GLAYINLINE_OK);
  EXPECT_EQ(hit.offset, 2u);

  // A line of width 0 is aligned as an empty one: centred, it starts at the middle.
  GLAYINLINE_ParagraphOptions centred{};
  centred.align = GLAYINLINE_ALIGN_CENTER;
  Para middle("ABC", {span}, centred);
  ASSERT_EQ(middle.lay(10 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(middle.layout.lines[0].offset, 5 * kLetter);
  EXPECT_EQ(middle.layout.lines[0].runs[0].glyphs[0].pen_x, 5 * kLetter);
}

TEST(LayoutSpacing, NegativeWordSpacingCountsInTheRunningWidth) {
  // With word-spacing -3 letters a space takes the pen back 720: "AB AB AB" runs to 640, -80, 560, -160 and
  // 480. Lines break where the running width passes the room, so the whole text fits in 640, and that is
  // its max-content width (no less: the first word alone needs it).
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 8);
  span.style.word_spacing = -3 * kLetter;
  Para para("AB AB AB", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  double max = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  EXPECT_EQ(max, 2 * kLetter);
  ASSERT_EQ(para.lay(max), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 1u);
  ASSERT_EQ(para.lay(max - 1), GLAYINLINE_OK);
  EXPECT_GT(para.layout.line_count, 1u);

  // A space that hangs at the end of a line takes no room back: zero wide at its pen.
  GLAYINLINE_TextSpan wide = plain_span(font, 7);
  wide.style.word_spacing = -3 * kLetter;
  Para broken("AB ABAB", {wide});
  ASSERT_EQ(broken.lay(700), GLAYINLINE_OK);
  ASSERT_EQ(broken.layout.line_count, 2u);
  const GLAYINLINE_LineRun & first = broken.layout.lines[0].runs[broken.layout.lines[0].run_count - 1];
  const GLAYINLINE_PlacedGlyph & space = first.glyphs[first.glyph_count - 1];
  EXPECT_EQ(space.cluster, 2u);
  EXPECT_EQ(space.advance, 0);
  EXPECT_EQ(space.pen_x, 2 * kLetter);
}

TEST(LayoutSpacing, AGlyphsOwnAdvanceIsKeptApartFromWhatTheLayoutAdds) {
  // natural_advance is the shaper's; space_before and space_after are what the layout adds; the three make
  // the advance. Letter-spacing (64) follows every letter and word-spacing (32) the space too; justification
  // adds its room after the spaces; a tab's own advance is the way to its stop; a space collapsed at the end
  // of a line is not there.
  Font font(latin());
  auto check_sum = [](const GLAYINLINE_Layout & layout, double resolution) {
    for (size_t i = 0; i < layout.line_count; i++) {
      for (size_t k = 0; k < layout.lines[i].run_count; k++) {
        for (size_t g = 0; g < layout.lines[i].runs[k].glyph_count; g++) {
          const GLAYINLINE_PlacedGlyph & glyph = layout.lines[i].runs[k].glyphs[g];
          EXPECT_NEAR(glyph.space_before + glyph.natural_advance + glyph.space_after, glyph.advance, resolution);
        }
      }
    }
  };
  GLAYINLINE_TextSpan span = plain_span(font, 4);
  span.style.letter_spacing = 64;
  span.style.word_spacing = 32;
  Para spaced("AB C", {span});
  ASSERT_EQ(spaced.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_LineRun & run = spaced.layout.lines[0].runs[0];
  ASSERT_EQ(run.glyph_count, 4u);
  for (size_t g = 0; g < 4; g++) {
    const bool space = g == 2;
    EXPECT_EQ(run.glyphs[g].natural_advance, space ? 160 : kLetter) << g;
    EXPECT_EQ(run.glyphs[g].space_before, 0) << g;
    EXPECT_EQ(run.glyphs[g].space_after, space ? 64 + 32 : 64) << g;
  }
  check_sum(spaced.layout, glayinline_paragraph_resolution(spaced.p));

  GLAYINLINE_ParagraphOptions justified{};
  justified.align = GLAYINLINE_ALIGN_JUSTIFY;
  Para wide("A B C D", {font.face}, justified);
  ASSERT_EQ(wide.lay(1500), GLAYINLINE_OK);   // "A B C" is 1280 of it
  ASSERT_GE(wide.layout.line_count, 2u);
  double room = 0;
  for (size_t k = 0; k < wide.layout.lines[0].run_count; k++) {
    for (size_t g = 0; g < wide.layout.lines[0].runs[k].glyph_count; g++) {
      const GLAYINLINE_PlacedGlyph & glyph = wide.layout.lines[0].runs[k].glyphs[g];
      EXPECT_EQ(glyph.natural_advance, glyph.cluster % 2 ? 160 : kLetter) << glyph.cluster;
      room += glyph.space_before + glyph.space_after;
    }
  }
  EXPECT_GT(room, 0) << "justification's room is apart from the glyphs' own";
  check_sum(wide.layout, glayinline_paragraph_resolution(wide.p));
  // Between the characters of right-to-left text the room is before each letter, in the order the glyphs
  // are drawn.
  Font hebrew(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions rtl = justified;
  rtl.direction = GFNT_BIDI_RTL;
  rtl.justify = GLAYINLINE_JUSTIFY_INTER_CHARACTER;
  Para backwards("\xD7\x90 \xD7\x91 \xD7\x92 \xD7\x90", {hebrew.face}, rtl);
  ASSERT_EQ(backwards.lay(1500), GLAYINLINE_OK);
  ASSERT_GE(backwards.layout.line_count, 2u);
  double before = 0;
  for (size_t k = 0; k < backwards.layout.lines[0].run_count; k++) {
    for (size_t g = 0; g < backwards.layout.lines[0].runs[k].glyph_count; g++) {
      const GLAYINLINE_PlacedGlyph & glyph = backwards.layout.lines[0].runs[k].glyphs[g];
      if (glyph.space_before > 0) {
        const bool space = glyph.cluster == 2 || glyph.cluster == 5 || glyph.cluster == 8;
        EXPECT_EQ(glyph.natural_advance, space ? 160 : kLetter) << "its own advance, " << glyph.cluster;
        EXPECT_EQ(glyph.space_after, 0);
      }
      before += glyph.space_before;
    }
  }
  EXPECT_GT(before, 0);
  check_sum(backwards.layout, glayinline_paragraph_resolution(backwards.p));

  GLAYINLINE_ParagraphOptions tabbed{};
  tabbed.tab_width = 4 * kLetter;
  Para tab("A\tB", {font.face}, tabbed);
  ASSERT_EQ(tab.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_PlacedGlyph & t = tab.layout.lines[0].runs[0].glyphs[1];
  EXPECT_EQ(t.natural_advance, 3 * kLetter) << "the tab's own advance is the way to its stop";
  EXPECT_EQ(t.space_after, 0);

  GLAYINLINE_ParagraphOptions collapsing{};
  collapsing.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  Para collapsed("AB CD", {font.face}, collapsing);
  ASSERT_EQ(collapsed.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(collapsed.layout.line_count, 2u);
  const GLAYINLINE_Line & first = collapsed.layout.lines[0];
  const GLAYINLINE_LineRun & last = first.runs[first.run_count - 1];
  const GLAYINLINE_PlacedGlyph & space = last.glyphs[last.glyph_count - 1];
  EXPECT_EQ(space.cluster, 2u);
  EXPECT_EQ(space.advance, 0);
  EXPECT_EQ(space.natural_advance, 0) << "a collapsed space is not there";
  check_sum(collapsed.layout, glayinline_paragraph_resolution(collapsed.p));
}

TEST(LayoutLineBox, EachRunHasItsOwnAscentAndDescent) {
  // A run at twice the size has twice the ascent (0.8 em) and descent (0.2 em) of the other, whatever the
  // line's; an inline object's run has the object's.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = 300;
  object.ascent = 250;
  object.descent = 70;
  std::vector<GLAYINLINE_TextSpan> spans(3);
  for (size_t i = 0; i < 3; i++) {
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = i == 1 ? 2 * kSize : kSize;
  }
  spans[0].length = 1;
  spans[1].length = 1;
  spans[2].length = 3;
  spans[2].style.inline_object = &object;
  Para para("AB\xEF\xBF\xBC", spans);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 3u);
  EXPECT_EQ(line.runs[0].ascent, 0.8 * kSize);
  EXPECT_EQ(line.runs[0].descent, 0.2 * kSize);
  EXPECT_EQ(line.runs[1].ascent, 1.6 * kSize);
  EXPECT_EQ(line.runs[1].descent, 0.4 * kSize);
  EXPECT_EQ(line.runs[2].object, nullptr) << "no user pointer was given";
  EXPECT_ON_GRID(line.runs[2].ascent, 250, para.p);
  EXPECT_ON_GRID(line.runs[2].descent, 70, para.p);
}

TEST(LayoutSpacing, ItCountsInTheLineBreakingToo) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 5);
  span.style.letter_spacing = 80;
  Para para("AB CD", {span});
  // With the spacing "AB" is 800, the space 240 and "CD" 800.
  double max = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  EXPECT_EQ(max, 800 + 240 + 800);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 2u);
}

TEST(LayoutSpacing, WordSpacingIsAppliedToSpaceBeforeBreakingAndMeasurement) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 3);
  Para ordinary("A B", {span});
  ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
  double ordinary_max = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(ordinary.p, &ordinary_max), GLAYINLINE_OK);
  ASSERT_EQ(ordinary.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);

  span.style.word_spacing = 64;
  Para spaced("A B", {span});
  ASSERT_EQ(spaced.created, GLAYINLINE_OK);
  double spaced_max = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(spaced.p, &spaced_max), GLAYINLINE_OK);
  ASSERT_EQ(spaced.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(spaced_max, ordinary_max + 64);
  EXPECT_EQ(spaced.layout.lines[0].extent, ordinary.layout.lines[0].extent + 64);
  EXPECT_EQ(spaced.layout.lines[0].runs[0].glyphs[2].pen_x,
      ordinary.layout.lines[0].runs[0].glyphs[2].pen_x + 64);

  span.style.word_spacing = -32;
  Para tight("A B", {span});
  ASSERT_EQ(tight.created, GLAYINLINE_OK);
  double tight_max = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(tight.p, &tight_max), GLAYINLINE_OK);
  ASSERT_EQ(tight.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(tight_max, ordinary_max - 32);
  EXPECT_EQ(tight.layout.lines[0].extent, ordinary.layout.lines[0].extent - 32);
}

TEST(LayoutSpacing, WordSpacingGoesToTheWordSeparatorCharactersOfCssText) {
  // CSS Text 3 lists the space, the no-break space, the Ethiopic word space and three Aegean and Phoenician
  // separators. Chromium and Firefox space the first two only (the other characters here are probed as not spaced
  // in both); the specification's list is followed. Other spaces, an em space and the ideographic space among them,
  // take none in either.
  Font font(latin());
  const std::vector<std::pair<std::string, int>> cases = {
      {" ", 1}, {"\u00a0", 1}, {"\u1361", 1}, {"\U00010100", 1}, {"\U00010101", 1}, {"\U0001039F", 1},
      {"\U0001091F", 1}, {"\u3000", 0}, {"\u2003", 0}, {"\u202f", 0}, {"\u200b", 0}, {"B", 0},
  };

  for (const auto & [separator, spaced] : cases) {
    const std::string text = "A" + separator + "A";
    GLAYINLINE_TextSpan span = plain_span(font, text.size());
    Para ordinary(text, {span});
    span.style.word_spacing = 64;
    Para wide(text, {span});
    ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
    ASSERT_EQ(wide.created, GLAYINLINE_OK);
    ASSERT_EQ(ordinary.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(wide.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(wide.layout.lines[0].extent, ordinary.layout.lines[0].extent + spaced * 64) << "the separator of "
        << separator.size() << " bytes starting " << std::hex << static_cast<unsigned>(static_cast<uint8_t>(separator[0]));
  }
}

TEST(LayoutSpacing, TextAutospaceIsAddedOnlyWhenThePairStaysOnTheLine) {
  Font font({0x6C34, 0x65E5, 'A', '1'});
  GLAYINLINE_ParagraphOptions normal_options{};
  Para normal("日A", {font.face}, normal_options);
  ASSERT_EQ(normal.created, GLAYINLINE_OK);
  double minimum = 0, maximum = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(normal.p, &minimum), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(normal.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(minimum, kLetter);
  EXPECT_EQ(maximum, 2 * kLetter + kLetter / 8);
  ASSERT_EQ(normal.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(normal.layout.lines[0].run_count, 2u);
  EXPECT_EQ(normal.layout.lines[0].extent, maximum);
  EXPECT_EQ(normal.layout.lines[0].runs[0].glyphs[0].advance, kLetter + kLetter / 8);
  EXPECT_EQ(normal.layout.lines[0].runs[1].glyphs[0].pen_x, kLetter + kLetter / 8);

  ASSERT_EQ(normal.lay(kLetter), GLAYINLINE_OK);
  ASSERT_EQ(normal.layout.line_count, 2u);
  EXPECT_EQ(normal.layout.lines[0].extent, kLetter);
  EXPECT_EQ(normal.layout.lines[0].runs[0].glyphs[0].advance, kLetter);

  GLAYINLINE_ParagraphOptions disabled_options{};
  disabled_options.text_autospace = GLAYINLINE_TEXT_AUTOSPACE_NONE;
  Para disabled("日A", {font.face}, disabled_options);
  ASSERT_EQ(disabled.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(disabled.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(maximum, 2 * kLetter);
  ASSERT_EQ(disabled.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(disabled.layout.lines[0].extent, 2 * kLetter);
}

// Pinned CSS Text 4, text-autospace-size: the gap is 0.125 ic, and ic is the advance of U+6C34, not of the ideograph
// beside it; a face without it gives 1em.
TEST(LayoutSpacing, TextAutospaceGapIsAnEighthOfTheWaterAdvance) {
  Font wide({0x65E5, 'A', 0x6C34}, false, 0, 0, {{0x6C34, 800}});
  Para p("日A", {wide.face});
  ASSERT_EQ(p.created, GLAYINLINE_OK);
  double width = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(p.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + 64);  // 800/1000 em = 512; 512/8

  Font none({0x65E5, 'A'});
  Para q("日A", {none.face});
  ASSERT_EQ(q.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(q.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kSize / 8);  // no U+6C34: 1em

  // The first face that maps it decides, not the first face.
  Font water_only({0x6C34}, false, 0, 0, {{0x6C34, 1000}});
  Para r("日A", std::vector<const GFNT_Face *>{none.face, water_only.face});
  ASSERT_EQ(r.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(r.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kSize / 8);
}

// ---- the spacing properties per span, and at the boundary between two ----

static double spans_max_width(const std::string & text, const std::vector<GLAYINLINE_TextSpan> & spans,
    const GLAYINLINE_ParagraphOptions & options = {}) {
  Para para(text, spans, options);
  double width = -1;

  EXPECT_EQ(para.created, GLAYINLINE_OK);
  EXPECT_EQ(glayinline_paragraph_max_content(para.p, &width), GLAYINLINE_OK);
  return width;
}

static GLAYINLINE_TextSpacingValues autospace_value(GLAYINLINE_TextAutospace v) {
  GLAYINLINE_TextSpacingValues s{};
  s.text_autospace_set = true;
  s.text_autospace = v;
  return s;
}

static GLAYINLINE_TextSpacingValues trim_value(GLAYINLINE_TextSpacingTrim v) {
  GLAYINLINE_TextSpacingValues s{};
  s.text_spacing_trim_set = true;
  s.text_spacing_trim = v;
  return s;
}

// Between two sibling spans the boundary is in their common ancestor, whose values the later span carries as the
// values at its start; the spans' own values are for the boundaries inside their text.
TEST(LayoutSpacing, ABoundaryBetweenSiblingsTakesTheValuesOfTheirAncestor) {
  Font font({0x6C34, 0x65E5, 'A'});
  const auto none = autospace_value(GLAYINLINE_TEXT_AUTOSPACE_NONE), normal = autospace_value(GLAYINLINE_TEXT_AUTOSPACE_NORMAL);
  GLAYINLINE_TextSpan a = plain_span(font, 3), b = plain_span(font, 1);

  // The ancestor spaces; both spans, said to space nothing, leave the boundary to it.
  a.style.spacing = none;
  b.style.spacing = none;
  b.style.start_boundary = normal;
  EXPECT_EQ(spans_max_width("日A", {a, b}), 2 * kLetter + kLetter / 8);
  // The ancestor does not, though both spans space.
  a.style.spacing = normal;
  b.style.spacing = normal;
  b.style.start_boundary = none;
  EXPECT_EQ(spans_max_width("日A", {a, b}), 2 * kLetter);
}

// The boundary between a parent's text and a child span lies in the parent: the child's own values are for its text.
// What it pins is that the later (child) span's own values do not decide the boundary: planting that break fails both
// cases. It cannot tell the parent's own values from the boundary's, which are the same element's, so the sibling test
// is the one that pins the boundary's values against the earlier span's own.
TEST(LayoutSpacing, ABoundaryBesideAChildSpanTakesTheParentAndTheChildKeepsItsOwnInside) {
  Font font({0x6C34, 0x65E5, 'A'});
  const auto none = autospace_value(GLAYINLINE_TEXT_AUTOSPACE_NONE), normal = autospace_value(GLAYINLINE_TEXT_AUTOSPACE_NORMAL);
  GLAYINLINE_TextSpan parent = plain_span(font, 3), child = plain_span(font, 4);

  // "日" in the parent, "A日" in the child, which spaces nothing in its own text: the gap after 日 is the parent's, and
  // there is none between A and 日.
  child.style.spacing = none;
  child.style.start_boundary = normal;
  EXPECT_EQ(spans_max_width("日A日", {parent, child}), 3 * kLetter + kLetter / 8);
  // And the other way: the parent spaces nothing, the child spaces.
  parent.style.spacing = none;
  child.style.spacing = normal;
  child.style.start_boundary = none;
  EXPECT_EQ(spans_max_width("日A日", {parent, child}), 3 * kLetter + kLetter / 8) << "only the gap inside the child";
}

TEST(LayoutSpacing, ASpacingValueNotGivenIsTheParagraphsAndTheStartBoundaryDefaultsToIt) {
  Font font({0x6C34, 0x65E5, 'A'});
  GLAYINLINE_ParagraphOptions off{};
  off.text_autospace = GLAYINLINE_TEXT_AUTOSPACE_NONE;
  GLAYINLINE_TextSpan a = plain_span(font, 3), b = plain_span(font, 4);

  EXPECT_EQ(spans_max_width("日A日", {a, b}, off), 3 * kLetter) << "nothing given: the paragraph's none";
  // The second span gives its own: a gap inside it, none at its start, where the paragraph's value stands.
  b.style.spacing = autospace_value(GLAYINLINE_TEXT_AUTOSPACE_NORMAL);
  EXPECT_EQ(spans_max_width("日A日", {a, b}, off), 3 * kLetter + kLetter / 8);
  // And its start boundary given too.
  b.style.start_boundary = autospace_value(GLAYINLINE_TEXT_AUTOSPACE_NORMAL);
  EXPECT_EQ(spans_max_width("日A日", {a, b}, off), 3 * kLetter + 2 * (kLetter / 8));
  // A given size is the span's own, and a boundary's size is the boundary's.
  b.style.spacing.text_autospace_size_set = true;
  b.style.spacing.text_autospace_size = 0.25;
  EXPECT_EQ(spans_max_width("日A日", {a, b}, off), 3 * kLetter + kLetter / 8 + kLetter / 4);
}

TEST(LayoutSpacing, TextSpacingTrimAtABoundaryFollowsTheSameRule) {
  Font font({0x6C34, 0x65E5, 0x300C});
  GLAYINLINE_TextSpan a = plain_span(font, 3), b = plain_span(font, 6);

  // 「 | 「日: the pair collapses under normal.
  EXPECT_EQ(spans_max_width("「「日", {a, b}), 3 * kLetter - kLetter / 2);
  // The span's own value is for its own text: the boundary is not in it.
  b.style.spacing = trim_value(GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL);
  EXPECT_EQ(spans_max_width("「「日", {a, b}), 3 * kLetter - kLetter / 2);
  // The ancestor's value, at the boundary, is what stops it.
  b.style.start_boundary = trim_value(GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL);
  EXPECT_EQ(spans_max_width("「「日", {a, b}), 3 * kLetter);
  // And a pair inside one span follows that span's own value.
  GLAYINLINE_TextSpan c = plain_span(font, 9);
  c.style.spacing = trim_value(GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL);
  EXPECT_EQ(spans_max_width("「「日", {c}), 3 * kLetter);
}

TEST(LayoutSpacing, ASpacingValueThatIsNotOneIsRefused) {
  Font font({0x6C34, 0x65E5, 'A'});
  GLAYINLINE_TextSpan a = plain_span(font, 3);
  GLAYINLINE_TextStyle * styles[2] = {&a.style, &a.style};
  GLAYINLINE_TextSpacingValues * values[2] = {&a.style.spacing, &a.style.start_boundary};

  (void)styles;
  for (GLAYINLINE_TextSpacingValues * v : values) {
    *v = GLAYINLINE_TextSpacingValues{};
    v->text_autospace_set = true;
    v->text_autospace = static_cast<GLAYINLINE_TextAutospace>(99);
    Para bad("日", {a}, {});
    EXPECT_EQ(bad.created, GLAYINLINE_ERR_INVALID);
    *v = GLAYINLINE_TextSpacingValues{};
    v->text_autospace_size_set = true;
    v->text_autospace_size = -1;
    Para negative("日", {a}, {});
    EXPECT_EQ(negative.created, GLAYINLINE_ERR_INVALID);
    *v = GLAYINLINE_TextSpacingValues{};
  }
}

TEST(LayoutSpacing, TextAutospaceCanSelectTheLetterAndNumberClasses) {
  Font font({0x6C34, 0x65E5, 'A', '1'});
  GLAYINLINE_ParagraphOptions alpha_options{};
  alpha_options.text_autospace = GLAYINLINE_TEXT_AUTOSPACE_ALPHA;
  double width = 0;
  Para alpha("日A", {font.face}, alpha_options);
  ASSERT_EQ(alpha.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(alpha.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kLetter / 8);
  Para alpha_number("日1", {font.face}, alpha_options);
  ASSERT_EQ(alpha_number.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(alpha_number.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter);

  GLAYINLINE_ParagraphOptions numeric_options{};
  numeric_options.text_autospace = GLAYINLINE_TEXT_AUTOSPACE_NUMERIC;
  Para numeric("日1", {font.face}, numeric_options);
  ASSERT_EQ(numeric.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(numeric.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kLetter / 8);
  Para numeric_alpha("日A", {font.face}, numeric_options);
  ASSERT_EQ(numeric_alpha.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(numeric_alpha.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter);
}

TEST(LayoutSpacing, TextSpacingTrimCollapsesAdjacentPunctuationAndHonorsSpaceAll) {
  Font font({0x6C34, 0x65E5, 0x300C, 0x300D});
  double width = 0;

  Para normal("「「日」」", {font.face});
  ASSERT_EQ(normal.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(normal.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 4 * kLetter);
  ASSERT_EQ(normal.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(normal.layout.line_count, 1u);
  const GLAYINLINE_LineRun & normal_run = normal.layout.lines[0].runs[0];
  ASSERT_EQ(normal_run.glyph_count, 5u);
  EXPECT_EQ(normal_run.glyphs[0].advance, kLetter);
  EXPECT_EQ(normal_run.glyphs[1].advance, kLetter / 2);
  EXPECT_EQ(normal_run.glyphs[2].advance, kLetter);
  EXPECT_EQ(normal_run.glyphs[3].advance, kLetter / 2);
  EXPECT_EQ(normal_run.glyphs[4].advance, kLetter);

  GLAYINLINE_ParagraphOptions options{};
  options.text_spacing_trim = GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL;
  Para all("「「日」」", {font.face}, options);
  ASSERT_EQ(all.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(all.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 5 * kLetter);
  ASSERT_EQ(all.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(all.layout.line_count, 1u);
  EXPECT_EQ(all.layout.lines[0].extent, 5 * kLetter);
}

namespace {
double max_width(const std::string & text, const GFNT_Face * face, GLAYINLINE_TextSpacingTrim trim) {
  GLAYINLINE_ParagraphOptions options{};
  options.text_spacing_trim = trim;
  Para para(text, {face}, options);
  double width = -1;
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  EXPECT_EQ(glayinline_paragraph_max_content(para.p, &width), GLAYINLINE_OK);
  return width;
}

double line_extent(const std::string & text, const GFNT_Face * face, GLAYINLINE_TextSpacingTrim trim,
    double available, size_t line) {
  GLAYINLINE_ParagraphOptions options{};
  options.text_spacing_trim = trim;
  Para para(text, {face}, options);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  EXPECT_EQ(para.lay(available), GLAYINLINE_OK);
  EXPECT_GT(para.layout.line_count, line);
  return para.layout.line_count > line ? para.layout.lines[line].extent : -1;
}
}  // namespace

// Pinned CSS Text 4, text-spacing-trim: trim-both trims a closing mark at the end of every line, fit or not, and an opening mark at
// the start of every one; marks inside a line are left to the adjacent-pair rules.
TEST(LayoutSpacing, TextSpacingTrimBothTrimsEveryLineEndAndStart) {
  Font font({0x6C34, 0x65E5, 0x300C, 0x300D});
  const auto normal = GLAYINLINE_TEXT_SPACING_TRIM_NORMAL, both = GLAYINLINE_TEXT_SPACING_TRIM_TRIM_BOTH;
  const GFNT_Face * f = font.face;

  EXPECT_EQ(max_width("日」", f, normal), 2 * kLetter);
  EXPECT_EQ(max_width("日」", f, both), 2 * kLetter - kLetter / 2);
  EXPECT_EQ(line_extent("日」", f, both, GLAYINLINE_UNBOUNDED, 0), 2 * kLetter - kLetter / 2);
  EXPECT_EQ(line_extent("日」", f, normal, GLAYINLINE_UNBOUNDED, 0), 2 * kLetter);
  // The start of the line, and the end of a line that a forced break ends.
  EXPECT_EQ(max_width("「日", f, both), 2 * kLetter - kLetter / 2);
  EXPECT_EQ(line_extent("日」\n日", f, both, GLAYINLINE_UNBOUNDED, 0), 2 * kLetter - kLetter / 2);
  EXPECT_EQ(line_extent("日」\n日", f, normal, GLAYINLINE_UNBOUNDED, 0), 2 * kLetter);
  // A closing mark inside the line is not at a line end.
  EXPECT_EQ(max_width("日」日", f, both), 3 * kLetter);
  // A mark that ends a wrapped line is trimmed, and is what lets it fit.
  EXPECT_EQ(line_extent("日」日", f, both, 2 * kLetter - kLetter / 2, 0), 2 * kLetter - kLetter / 2);
  EXPECT_EQ(line_extent("日」日", f, both, 2 * kLetter - kLetter / 2, 1), kLetter);
  // The adjacent-pair rule still applies, as under normal.
  EXPECT_EQ(max_width("「「日", f, both), 3 * kLetter - kLetter);
}

// `trim-all`: every opening, closing and middle-dot mark is half-width, wherever it is and whatever is
// beside it.
TEST(LayoutSpacing, TextSpacingTrimAllTrimsEveryMarkWhereverItIs) {
  Font font({0x6C34, 0x65E5, 0x300C, 0x300D, 0x30FB});
  const auto normal = GLAYINLINE_TEXT_SPACING_TRIM_NORMAL, all = GLAYINLINE_TEXT_SPACING_TRIM_TRIM_ALL;
  const GFNT_Face * f = font.face;

  EXPECT_EQ(max_width("日」日「日", f, normal), 5 * kLetter);
  EXPECT_EQ(max_width("日」日「日", f, all), 5 * kLetter - kLetter);
  EXPECT_EQ(max_width("日・日", f, normal), 3 * kLetter);
  EXPECT_EQ(max_width("日・日", f, all), 3 * kLetter - kLetter / 2);
  // Not a mark beside a mark only: two opening marks lose half each, not one.
  EXPECT_EQ(max_width("「「日", f, normal), 3 * kLetter - kLetter / 2);
  EXPECT_EQ(max_width("「「日", f, all), 3 * kLetter - kLetter);
  // The same figure from the laid-out line, and no second trim at the line end.
  EXPECT_EQ(line_extent("日」", f, all, GLAYINLINE_UNBOUNDED, 0), 2 * kLetter - kLetter / 2);
}

namespace {
double positions_width(const std::string & text, const GFNT_Face * face, GLAYINLINE_TrimStart start,
    GLAYINLINE_TrimAdjacent adjacent, GLAYINLINE_TrimEnd end, double available, bool laid) {
  GLAYINLINE_ParagraphOptions options{};
  options.text_spacing_trim = GLAYINLINE_TEXT_SPACING_TRIM_POSITIONS;
  options.text_spacing_trim_start = start;
  options.text_spacing_trim_adjacent = adjacent;
  options.text_spacing_trim_end = end;
  Para para(text, {face}, options);
  double width = -1;
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  if (!laid) {
    EXPECT_EQ(glayinline_paragraph_max_content(para.p, &width), GLAYINLINE_OK);
    return width;
  }
  EXPECT_EQ(para.lay(available), GLAYINLINE_OK);
  return para.layout.line_count ? para.layout.lines[0].extent : -1;
}
}  // namespace

// CSS Text 4 (pinned ED), text-spacing-trim: the value is a keyword for each of three positions.
TEST(LayoutSpacing, TextSpacingTrimPositionsAreIndependent) {
  Font font({0x6C34, 0x65E5, 0x300C, 0x300D});
  const GFNT_Face * f = font.face;
  const auto S = GLAYINLINE_TRIM_START_SPACE, T = GLAYINLINE_TRIM_START_TRIM;
  const auto AT = GLAYINLINE_TRIM_ADJACENT_TRIM, AS = GLAYINLINE_TRIM_ADJACENT_SPACE;
  const auto EA = GLAYINLINE_TRIM_END_ALLOW, ET = GLAYINLINE_TRIM_END_TRIM, ES = GLAYINLINE_TRIM_END_SPACE;

  // adjacent: trim or space, with the start and end positions held where they are
  EXPECT_EQ(positions_width("「「日", f, S, AT, EA, 0, false), 3 * kLetter - kLetter / 2);
  EXPECT_EQ(positions_width("「「日", f, S, AS, EA, 0, false), 3 * kLetter);
  EXPECT_EQ(positions_width("日」」", f, S, AT, EA, 0, false), 3 * kLetter - kLetter / 2);
  EXPECT_EQ(positions_width("日」」", f, S, AS, EA, 0, false), 3 * kLetter);
  // start: only the start position moves the opening mark of the first line
  EXPECT_EQ(positions_width("「日", f, S, AT, EA, 0, false), 2 * kLetter);
  EXPECT_EQ(positions_width("「日", f, T, AT, EA, 0, false), 2 * kLetter - kLetter / 2);
  // end: a closing mark that ends the line, with room to spare, is trimmed only by trim-end
  EXPECT_EQ(positions_width("日」", f, S, AT, EA, GLAYINLINE_UNBOUNDED, true), 2 * kLetter);
  EXPECT_EQ(positions_width("日」", f, S, AT, ET, GLAYINLINE_UNBOUNDED, true), 2 * kLetter - kLetter / 2);
  EXPECT_EQ(positions_width("日」", f, S, AT, ES, GLAYINLINE_UNBOUNDED, true), 2 * kLetter);
  // and when it does not fit: allow-end trims it to fit, space-end never does
  EXPECT_EQ(positions_width("日」", f, S, AT, EA, 2 * kLetter - kLetter / 2, true), 2 * kLetter - kLetter / 2);
  EXPECT_EQ(positions_width("日」", f, S, AT, ES, 2 * kLetter - kLetter / 2, true), 2 * kLetter);
  // The single keywords are the same positions: space-all is space-start space-adjacent space-end.
  EXPECT_EQ(positions_width("「「日」", f, S, AS, ES, 0, false), 4 * kLetter);
  EXPECT_EQ(max_width("「「日」", f, GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL), 4 * kLetter);
}

// CSS Text 4 (pinned ED), text-autospace-size: the gap is that multiple of 1ic, initially 0.125.
TEST(LayoutSpacing, TextAutospaceSizeIsAMultipleOfIc) {
  Font font({0x6C34, 0x65E5, 'A'});
  double width = 0;
  GLAYINLINE_ParagraphOptions options{};

  options.text_autospace_size_set = true;
  options.text_autospace_size = 0.25;
  Para quarter("日A", {font.face}, options);
  ASSERT_EQ(quarter.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(quarter.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kLetter / 4);
  options.text_autospace_size = 0;   // set, and zero: no gap
  Para none("日A", {font.face}, options);
  ASSERT_EQ(none.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(none.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter);
  options.text_autospace_size_set = false;   // not set: the initial 0.125, whatever the field holds
  options.text_autospace_size = 0.5;
  Para initial("日A", {font.face}, options);
  ASSERT_EQ(initial.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(initial.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kLetter / 8);
  options.text_autospace_size_set = true;
  options.text_autospace_size = -1;
  Para bad("日A", {font.face}, options);
  EXPECT_NE(bad.created, GLAYINLINE_OK);
}

// CSS Text 4 (pinned ED), fullwidth-ambiguous: the colon and dot marks are closing or middle-dot by language.
TEST(LayoutSpacing, FullwidthColonAndDotClassFollowTheLanguage) {
  Font font({0x6C34, 0x300D, 0xFF1A, 0x3001});
  const auto cases = {
      std::make_tuple(GLAYINLINE_CONTENT_LANGUAGE_UNSPECIFIED, true, true),
      std::make_tuple(GLAYINLINE_CONTENT_LANGUAGE_CHINESE_SIMPLIFIED, true, true),
      std::make_tuple(GLAYINLINE_CONTENT_LANGUAGE_CHINESE_TRADITIONAL, false, false),
      std::make_tuple(GLAYINLINE_CONTENT_LANGUAGE_KOREAN, false, true),
      std::make_tuple(GLAYINLINE_CONTENT_LANGUAGE_JAPANESE, false, true),
  };
  for (const auto & c : cases) {
    for (int dot = 0; dot < 2; ++dot) {
      GLAYINLINE_TextSpan span = plain_span(font, std::string(dot ? "、」" : "：」").size());
      span.style.content_language = std::get<0>(c);
      Para para(dot ? "、」" : "：」", {span});
      double width = 0;
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(glayinline_paragraph_max_content(para.p, &width), GLAYINLINE_OK);
      // A closing mark before a closing mark is trimmed; a middle dot before one is not.
      const bool closing = dot ? std::get<2>(c) : std::get<1>(c);
      EXPECT_EQ(width, closing ? 2 * kLetter - kLetter / 2 : 2 * kLetter)
          << "language " << std::get<0>(c) << (dot ? " dot" : " colon");
    }
  }
}

TEST(LayoutSpacing, TextAutospaceReplaceMakesTheSpaceTheGap) {
  Font font({0x6C34, 0x65E5, 'A', ' '});
  GLAYINLINE_ParagraphOptions insert{};
  GLAYINLINE_ParagraphOptions replace{};
  replace.text_autospace_replace = true;
  double width = 0;

  Para kept("日 A", {font.face}, insert);
  ASSERT_EQ(kept.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(kept.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kSpace);       // insert: a space stops the autospace

  Para replaced("日 A", {font.face}, replace);
  ASSERT_EQ(replaced.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(replaced.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kLetter / 8);  // the space is the gap
  ASSERT_EQ(replaced.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(replaced.layout.lines[0].extent, 2 * kLetter + kLetter / 8);

  // Not between an ideograph and a letter: untouched.
  Para plain("A A", {font.face}, replace);
  ASSERT_EQ(plain.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(plain.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kSpace);
  // Two spaces are not "a space (U+0020)": the pair is left alone, as under insert.
  Para twice("日  A", {font.face}, replace);
  ASSERT_EQ(twice.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(twice.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + 2 * kSpace);
  // The ideograph-numeric-only mode does not space a letter, so nothing is replaced there.
  GLAYINLINE_ParagraphOptions numeric = replace;
  numeric.text_autospace = GLAYINLINE_TEXT_AUTOSPACE_NUMERIC;
  Para not_numeric("日 A", {font.face}, numeric);
  ASSERT_EQ(not_numeric.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(not_numeric.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter + kSpace);
}

TEST(LayoutSpacing, TextSpacingTrimStartAppliesAtParagraphAndForcedLineStarts) {
  Font font({0x6C34, 0x65E5, 0x300C});
  GLAYINLINE_ParagraphOptions trim_options{};
  trim_options.text_spacing_trim = GLAYINLINE_TEXT_SPACING_TRIM_TRIM_START;
  Para trim("日\n「日", {font.face}, trim_options);
  ASSERT_EQ(trim.created, GLAYINLINE_OK);
  ASSERT_EQ(trim.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(trim.layout.line_count, 2u);
  ASSERT_EQ(trim.layout.lines[1].runs[0].glyph_count, 2u);
  EXPECT_EQ(trim.layout.lines[1].runs[0].glyphs[0].advance, kLetter / 2);
  EXPECT_EQ(trim.layout.lines[1].runs[0].glyphs[1].pen_x, kLetter / 2);

  GLAYINLINE_ParagraphOptions first_options{};
  first_options.text_spacing_trim = GLAYINLINE_TEXT_SPACING_TRIM_SPACE_FIRST;
  Para first("日\n「日", {font.face}, first_options);
  ASSERT_EQ(first.created, GLAYINLINE_OK);
  ASSERT_EQ(first.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(first.layout.line_count, 2u);
  EXPECT_EQ(first.layout.lines[1].runs[0].glyphs[0].advance, kLetter);
}

TEST(LayoutSpacing, TextSpacingTrimSpaceFirstKeepsForcedBreaksButTrimsWrappedStarts) {
  Font font({0x6C34, 0x65E5, 0x300C});
  GLAYINLINE_ParagraphOptions first_options{};
  first_options.text_spacing_trim = GLAYINLINE_TEXT_SPACING_TRIM_SPACE_FIRST;
  Para first("日日「日", {font.face}, first_options);
  ASSERT_EQ(first.created, GLAYINLINE_OK);
  ASSERT_EQ(first.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(first.layout.line_count, 2u);
  ASSERT_EQ(first.layout.lines[1].runs[0].glyph_count, 2u);
  EXPECT_EQ(first.layout.lines[1].runs[0].glyphs[0].advance, kLetter / 2);

  Para normal("日日「日", {font.face});
  ASSERT_EQ(normal.created, GLAYINLINE_OK);
  ASSERT_EQ(normal.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(normal.layout.line_count, 2u);
  EXPECT_EQ(normal.layout.lines[1].runs[0].glyphs[0].advance, kLetter);
}

TEST(LayoutSpacing, TextSpacingTrimNormalUsesHalfWidthClosingMarkOnlyToFit) {
  Font font({0x6C34, 0x65E5, 0x300D});
  const std::string text = "日日日」";
  Para normal(text, {font.face});
  ASSERT_EQ(normal.created, GLAYINLINE_OK);
  double maximum = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(normal.p, &maximum), GLAYINLINE_OK);
  EXPECT_EQ(maximum, 4 * kLetter);
  ASSERT_EQ(normal.lay(3 * kLetter + kLetter / 2), GLAYINLINE_OK);
  ASSERT_EQ(normal.layout.line_count, 1u);
  EXPECT_EQ(normal.layout.lines[0].extent, 3 * kLetter + kLetter / 2);
  ASSERT_EQ(normal.layout.lines[0].runs[0].glyph_count, 4u);
  EXPECT_EQ(normal.layout.lines[0].runs[0].glyphs[3].advance, kLetter / 2);

  GLAYINLINE_ParagraphOptions all_options{};
  all_options.text_spacing_trim = GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL;
  Para all(text, {font.face}, all_options);
  ASSERT_EQ(all.created, GLAYINLINE_OK);
  ASSERT_EQ(all.lay(3 * kLetter + kLetter / 2), GLAYINLINE_OK);
  EXPECT_EQ(all.layout.line_count, 2u);
}

TEST(LayoutSpacing, TextSpacingTrimUsesJapaneseColonClass) {
  Font font({0x6C34, 0x300D, 0xFF1A});
  const std::string text = "日：」";
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.content_language = GLAYINLINE_CONTENT_LANGUAGE_JAPANESE;
  Para japanese(text, {span});
  ASSERT_EQ(japanese.created, GLAYINLINE_OK);
  ASSERT_EQ(japanese.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(japanese.layout.line_count, 1u);
  EXPECT_EQ(japanese.layout.lines[0].extent, 3 * kLetter);

  span.style.content_language = GLAYINLINE_CONTENT_LANGUAGE_UNSPECIFIED;
  Para unspecified(text, {span});
  ASSERT_EQ(unspecified.created, GLAYINLINE_OK);
  ASSERT_EQ(unspecified.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(unspecified.layout.line_count, 1u);
  EXPECT_EQ(unspecified.layout.lines[0].extent, 5 * kLetter / 2);
}

TEST(LayoutSpacing, TextSpacingTrimKeepsACombiningMarkClusterPlaceable) {
  Font font({0x6C34, 0x65E5, 0x300D, 0x0301});
  const std::string text = "日日」\xCC\x81";
  Para para(text, {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Error error{};
  GLAYINLINE_Result result = glayinline_paragraph_layout(para.p, 2 * kLetter + kLetter / 2,
      &para.layout, &error);
  ASSERT_EQ(result, GLAYINLINE_OK) << (error.message ? error.message : "no diagnostic");
  snapshot_layout(text, 2 * kLetter + kLetter / 2, para.layout);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter + kLetter / 2);
}

TEST(LayoutDecoration, SkipInkClearanceIsACssPixel) {
  // An underline clears ink by its thickness or one CSS pixel, whichever is more, so a 0.1 px line and a
  // 1 px line leave the same gaps. The paragraph's internal em is not 64 units to the CSS pixel here (10 px
  // text is laid out at an em of at least 16), so a clearance of one of the engine's own pixels would give
  // the thin line different gaps from the 1 px one.
  Font font(latin(), true);
  Para para("A B", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  std::vector<std::vector<double>> edges;
  for (double thickness : {0.1 * 64, 1.0 * 64}) {
    GLAYINLINE_DecorationLayout skipped{};
    ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(),
                  GLAYINLINE_DECORATION_UNDERLINE, -2 * 64, thickness,
                  GLAYINLINE_DECORATION_SKIP_INK_ALL, &skipped, nullptr), GLAYINLINE_OK);
    std::vector<double> e;
    for (size_t i = 0; i < skipped.segment_count; i++) {
      e.push_back(skipped.segments[i].box.x);
      e.push_back(skipped.segments[i].box.x + skipped.segments[i].box.width);
    }
    edges.push_back(e);
    glayinline_decoration_layout_free(&skipped);
  }
  // Unskipped, the underline is one segment over the whole line, 0 to 5/2 letters.
  ASSERT_FALSE(edges[1].size() == 2 && edges[1][0] == 0 && edges[1][1] == 5 * kLetter / 2)
      << "ink must move an edge of the underline for this to say anything";
  ASSERT_EQ(edges[0].size(), edges[1].size());
  for (size_t i = 0; i < edges[0].size(); i++) {
    EXPECT_ON_GRID(edges[0][i], edges[1][i], para.p) << i;
  }
}

TEST(LayoutDecoration, AThinLineUnderVeryLargeTextIsNotRefused) {
  // Text this large is laid out scaled down, and a 1 px thickness is then less than half a unit of it.
  Font font(latin(), true);
  Para para("A", {font.face}, {}, 1e30);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_DecorationLayout line{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(), GLAYINLINE_DECORATION_UNDERLINE,
                0, 64, GLAYINLINE_DECORATION_SKIP_INK_NONE, &line, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(line.segment_count, 1u);
  glayinline_decoration_layout_free(&line);
}

TEST(LayoutDecoration, ResolvesRangesAndSkipsGlyphInk) {
  Font font(latin(), true);
  Para para("A B", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);

  GLAYINLINE_DecorationLayout continuous{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(),
                GLAYINLINE_DECORATION_UNDERLINE, -2 * 64, 64,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &continuous, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(continuous.segment_count, 1u);
  EXPECT_EQ(continuous.segments[0].line, 0u);
  EXPECT_EQ(continuous.segments[0].box.x, 0);
  EXPECT_EQ(continuous.segments[0].box.y, para.layout.lines[0].baseline - 2 * 64);
  EXPECT_EQ(continuous.segments[0].box.width, 5 * kLetter / 2);
  EXPECT_EQ(continuous.segments[0].box.height, 64);

  GLAYINLINE_DecorationLayout skipped{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(),
                GLAYINLINE_DECORATION_UNDERLINE, -2 * 64, 64,
                GLAYINLINE_DECORATION_SKIP_INK_ALL, &skipped, nullptr), GLAYINLINE_OK);
  ASSERT_GT(skipped.segment_count, 0u);
  double skipped_width = 0;
  for (size_t i = 0; i < skipped.segment_count; i++) {
    skipped_width += skipped.segments[i].box.width;
  }
  EXPECT_LT(skipped_width, continuous.segments[0].box.width);

  GLAYINLINE_DecorationLayout strike{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(),
                GLAYINLINE_DECORATION_LINE_THROUGH, -2 * 64, 64,
                GLAYINLINE_DECORATION_SKIP_INK_ALL, &strike, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(strike.segment_count, 1u);
  EXPECT_EQ(strike.segments[0].box.width, continuous.segments[0].box.width);

  GLAYINLINE_DecorationLayout range{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 2, 3,
                GLAYINLINE_DECORATION_OVERLINE, -8 * 64, 64,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &range, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(range.segment_count, 1u);
  EXPECT_EQ(range.segments[0].box.x, 3 * kLetter / 2);
  EXPECT_EQ(range.segments[0].box.width, kLetter);

  GLAYINLINE_DecorationLayout space_range{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 1, 2,
                GLAYINLINE_DECORATION_UNDERLINE, -2 * 64, 64,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &space_range, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(space_range.segment_count, 1u);
  EXPECT_EQ(space_range.segments[0].box.x, kLetter);
  EXPECT_EQ(space_range.segments[0].box.width, kSpace);

  glayinline_decoration_layout_free(&continuous);
  glayinline_decoration_layout_free(&skipped);
  glayinline_decoration_layout_free(&strike);
  glayinline_decoration_layout_free(&range);
  glayinline_decoration_layout_free(&space_range);
}

TEST(LayoutDecoration, RejectsMismatchedLayoutsAndInvalidRanges) {
  Font font({0x65E5, 'A'});
  Para para("日A", {font.face});
  Para other("日A", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(other.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(other.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_DecorationLayout result{};

  EXPECT_EQ(glayinline_paragraph_decoration_layout(para.p, &other.layout, 0, 2,
                GLAYINLINE_DECORATION_UNDERLINE, 0, 64,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &result, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 1, 4,
                GLAYINLINE_DECORATION_UNDERLINE, 0, 64,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &result, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, 2,
                GLAYINLINE_DECORATION_UNDERLINE, 0, 0,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &result, nullptr), GLAYINLINE_ERR_INVALID);

  GLAYINLINE_DecorationLayout japanese{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, 3,
                GLAYINLINE_DECORATION_UNDERLINE, 0, 64,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &japanese, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(japanese.segment_count, 1u);
  double japanese_advance = 0;
  for (size_t ri = 0; ri < para.layout.lines[0].run_count; ri++) {
    for (size_t gi = 0; gi < para.layout.lines[0].runs[ri].glyph_count; gi++) {
      const GLAYINLINE_PlacedGlyph & glyph = para.layout.lines[0].runs[ri].glyphs[gi];
      if (glyph.cluster == 0) japanese_advance = glyph.advance;
    }
  }
  ASSERT_GT(japanese_advance, 0);
  EXPECT_EQ(japanese.segments[0].box.x, 0);
  EXPECT_EQ(japanese.segments[0].box.width, japanese_advance);
  glayinline_decoration_layout_free(&japanese);
}

TEST(LayoutDecoration, MapsVerticalAndSidewaysInkToTheInlineAxis) {
  Font font(latin(), true);
  for (const auto & mode : {std::pair{GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_ORIENT_UPRIGHT},
           std::pair{GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_ORIENT_SIDEWAYS},
           std::pair{GLAYINLINE_WRITING_SIDEWAYS_LR, GLAYINLINE_ORIENT_MIXED}}) {
    GLAYINLINE_ParagraphOptions options{};
    options.writing_mode = mode.first;
    options.text_orientation = mode.second;
    Para para("AB", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 1u);
    // A band that crosses the glyphs: past the axis, or in a sideways column past the alphabetic baseline toward the
    // glyphs' tops, which are to its left in sideways-lr.
    const double offset = mode.first == GLAYINLINE_WRITING_SIDEWAYS_LR ? -128 : 64;

    GLAYINLINE_DecorationLayout continuous{};
    ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(),
                  GLAYINLINE_DECORATION_UNDERLINE, offset, 64,
                  GLAYINLINE_DECORATION_SKIP_INK_NONE, &continuous, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(continuous.segment_count, 1u);
    EXPECT_EQ(continuous.segments[0].box.x, para.layout.lines[0].baseline + offset);
    EXPECT_EQ(continuous.segments[0].box.width, 64);
    EXPECT_GT(continuous.segments[0].box.height, 0);

    GLAYINLINE_DecorationLayout skipped{};
    ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(),
                  GLAYINLINE_DECORATION_UNDERLINE, offset, 64,
                  GLAYINLINE_DECORATION_SKIP_INK_ALL, &skipped, nullptr), GLAYINLINE_OK);
    double visible = 0;
    for (size_t i = 0; i < skipped.segment_count; i++) {
      EXPECT_EQ(skipped.segments[i].box.x, para.layout.lines[0].baseline + offset);
      EXPECT_EQ(skipped.segments[i].box.width, 64);
      visible += skipped.segments[i].box.height;
    }
    EXPECT_LT(visible, continuous.segments[0].box.height);
    glayinline_decoration_layout_free(&continuous);
    glayinline_decoration_layout_free(&skipped);
  }
}

TEST(LayoutDecoration, ALineReadUpwardHasItsGlyphsBelowTheirPens) {
  Font font(latin(), true);
  GLAYINLINE_ParagraphOptions options{};
  options.writing_mode = GLAYINLINE_WRITING_SIDEWAYS_LR;
  Para para("AB", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_PlacedGlyph a = para.layout.lines[0].runs[0].glyphs[0];
  ASSERT_EQ(a.cluster, 0u);
  GLAYINLINE_DecorationLayout under{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, 1, GLAYINLINE_DECORATION_UNDERLINE, -128,
                64, GLAYINLINE_DECORATION_SKIP_INK_NONE, &under, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(under.segment_count, 1u);
  EXPECT_EQ(under.segments[0].box.y, a.pen_y - a.advance);
  EXPECT_EQ(under.segments[0].box.height, a.advance);
  glayinline_decoration_layout_free(&under);
}

TEST(LayoutDecoration, KeepsBidiRangeSegmentsDisjoint) {
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions options{};
  options.direction = GFNT_BIDI_LTR;
  Para para("ABאב", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);

  const GLAYINLINE_PlacedGlyph * alef = nullptr, * bet = nullptr;
  for (size_t ri = 0; ri < para.layout.lines[0].run_count; ri++) {
    const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[ri];
    for (size_t gi = 0; gi < run.glyph_count; gi++) {
      const GLAYINLINE_PlacedGlyph & glyph = run.glyphs[gi];
      if (glyph.cluster == 2) alef = &glyph;
      if (glyph.cluster == 4) bet = &glyph;
    }
  }
  ASSERT_NE(alef, nullptr);
  ASSERT_NE(bet, nullptr);
  EXPECT_LT(bet->pen_x, alef->pen_x);

  GLAYINLINE_DecorationLayout selected{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, 4,
                GLAYINLINE_DECORATION_UNDERLINE, 0, 64,
                GLAYINLINE_DECORATION_SKIP_INK_NONE, &selected, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(selected.segment_count, 2u);
  EXPECT_EQ(selected.segments[0].box.x, 0);
  EXPECT_EQ(selected.segments[0].box.width, 2 * kLetter);
  EXPECT_EQ(selected.segments[1].box.x, alef->pen_x);
  EXPECT_EQ(selected.segments[1].box.width, alef->advance);
  EXPECT_EQ(selected.segments[0].box.x + selected.segments[0].box.width, bet->pen_x);
  EXPECT_EQ(bet->pen_x + bet->advance, selected.segments[1].box.x);
  glayinline_decoration_layout_free(&selected);
}

TEST(LayoutDecoration, ResetsGlyphInkStateBetweenLines) {
  Font font(latin(), true);
  Para para("ABX A B", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);

  GLAYINLINE_DecorationLayout skipped{};
  ASSERT_EQ(glayinline_paragraph_decoration_layout(para.p, &para.layout, 0, para.text.size(),
                GLAYINLINE_DECORATION_UNDERLINE, -2 * 64, 64,
                GLAYINLINE_DECORATION_SKIP_INK_ALL, &skipped, nullptr), GLAYINLINE_OK);
  double second_line_visible = 0;
  for (size_t i = 0; i < skipped.segment_count; i++) {
    if (skipped.segments[i].line == 1) {
      second_line_visible += skipped.segments[i].box.width;
    }
  }
  EXPECT_GT(second_line_visible, 0);
  glayinline_decoration_layout_free(&skipped);
}

TEST(LayoutTabs, ATabGoesToTheNextStopFromTheStartOfTheLine) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.tab_width = 1000;
  Para para("A\tB\t\tC", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[0];
  ASSERT_EQ(run.glyph_count, 6u);
  EXPECT_EQ(run.glyphs[1].advance, 680);     // 320 to 1000
  EXPECT_EQ(run.glyphs[2].pen_x, 1000);      // B
  EXPECT_EQ(run.glyphs[3].advance, 1000 - 320);
  EXPECT_EQ(run.glyphs[4].advance, 1000);    // a tab on a stop goes a whole width
  EXPECT_EQ(run.glyphs[5].pen_x, 3000);
  double max = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  EXPECT_EQ(max, 3000 + kLetter);
}

TEST(LayoutTabs, TheDefaultStopIsEightSpacesAndALineBreaksAfterATab) {
  Font font(latin());
  Para para("A\tB", {font.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].runs[0].glyphs[2].pen_x, 8 * kSpace);
  GLAYINLINE_ParagraphOptions o{};
  o.tab_width = 1000;
  Para wrap("AB\tCD", {font.face}, o);
  ASSERT_EQ(wrap.lay(700), GLAYINLINE_OK);
  ASSERT_EQ(wrap.layout.line_count, 2u);
  EXPECT_EQ(wrap.layout.lines[0].extent, 1000);
  EXPECT_EQ(wrap.layout.lines[1].start, 3u);
}

TEST(LayoutTabs, StopsRestartOnEachLine) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.tab_width = 1000;
  Para para("A\tB\nC\tD", {font.face}, o);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[1].runs[0].glyphs[2].pen_x, 1000);
}

TEST(LayoutTabs, ContainerOriginIncludesTheFirstLineIndent) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.tab_width = 1000;
  options.text_indent = 200;
  Para line_origin("A\tB", {font.face}, options);
  ASSERT_EQ(line_origin.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const auto line_tab = line_origin.layout.lines[0].runs[0].glyphs[1].advance;

  options.tabs_from_container = true;
  Para container_origin("A\tB", {font.face}, options);
  ASSERT_EQ(container_origin.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const auto container_tab = container_origin.layout.lines[0].runs[0].glyphs[1].advance;
  EXPECT_EQ(line_tab, 680);
  EXPECT_EQ(container_tab, 480);
}

TEST(LayoutInk, TheInkBoxIsTheOutlinesAtTheirPlacedPositions) {
  Font font(latin(), true);
  Para para("A B", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  // The square spans x 50..450 and y 0..700 of 1000 units: at 10 pixels, 32..288
  // across and 448 high above the baseline at 512.
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.ink.x, 32);
  EXPECT_EQ(line.ink.y, 512 - 448);
  EXPECT_EQ(line.ink.width, (320 + 160 + 288) - 32);
  EXPECT_EQ(line.ink.height, 448);
  EXPECT_EQ(para.layout.ink.x, line.ink.x);
  EXPECT_EQ(para.layout.ink.width, line.ink.width);
  // The typographic box is wider and taller: the two boxes differ.
  EXPECT_LT(para.layout.ink.height, para.layout.height);
}

TEST(LayoutInk, AlignmentMovesTheInkAndSpacesHaveNone) {
  Font font(latin(), true);
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_RIGHT;
  Para para("A \nB", {font.face}, o);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].ink.x, 1000 - 320 + 32);
  EXPECT_EQ(para.layout.lines[0].ink.width, 256);
  EXPECT_EQ(para.layout.lines[1].ink.y, 640 + 64);
  EXPECT_EQ(para.layout.ink.y, 64);
  EXPECT_EQ(para.layout.ink.height, 640 + 448);
}

TEST(LayoutInk, AFaceWithNoOutlinesHasNoInk) {
  Font font(latin());
  Para para("AB", {font.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.ink.width, 0);
  EXPECT_EQ(para.layout.ink.height, 0);
  EXPECT_EQ(para.layout.lines[0].ink.width, 0);
}

struct Asked {
  const GFNT_Face * answer = nullptr;
  std::vector<uint32_t> codepoints;
  std::vector<const GFNT_Face *> primaries;
};

const GFNT_Face * provide(void * ctx, uint32_t cp, GFNT_Tag, GFNT_Tag,
    const GFNT_Face * primary) {
  Asked * a = static_cast<Asked *>(ctx);
  a->codepoints.push_back(cp);
  a->primaries.push_back(primary);
  return a->answer;
}

TEST(LayoutProvider, AFaceTheProviderAddsIsAtTheSpansLocation) {
  // The list's one face is given its own location (its default); B is in no face of it, and the provider
  // answers with a variable face, which the per-face list has no entry for: it is shaped at the span's
  // location, and font is given a location for every face it shapes with.
  Font first({'A'}, true);
  FileFont variable("variable-hvar.ttf");
  GFNT_F16Dot16 user[2] = {900 << 16, 100 << 16};
  GFNT_F2Dot14 normal[2] = {0, 0};
  ASSERT_EQ(gfnt_face_normalize(variable.face, user, 2, normal, 2, nullptr), GFNT_OK);
  const GFNT_Variation heavy{normal, 2, GFNT_DELTA_ROUND_HALF_UP};
  const GFNT_Variation * own[1] = {nullptr};
  const GFNT_Face * faces[1] = {first.face};
  Asked asked;
  asked.answer = variable.face;
  GLAYINLINE_ParagraphOptions o{};
  o.font_provider.ctx = &asked;
  o.font_provider.font_for = provide;
  GLAYINLINE_TextSpan span{};
  span.length = 2;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.variation = &heavy;
  span.style.face_variations = own;
  Para para("AB", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 2u);
  EXPECT_EQ(line.runs[0].variation, nullptr);
  EXPECT_EQ(line.runs[1].face, variable.face);
  EXPECT_EQ(line.runs[1].variation, &heavy);
  const uint32_t b = 'B';
  GFNT_ShapeOptions so{};
  so.variation = &heavy;
  GFNT_ShapedRun run{};
  ASSERT_EQ(gfnt_face_shape(variable.face, &b, 1, &so, nullptr, &run, nullptr), GFNT_OK);
  EXPECT_ON_GRID(line.runs[1].glyphs[0].advance, run.glyphs[0].x_advance * kSize / 1000.0, para.p);
  gfnt_shaped_run_free(&run);
}

TEST(LayoutProvider, ACharacterNoFaceHasIsAskedAboutAndItsFaceUsed) {
  Font first({'A'});
  Font second({'B'});
  Asked asked;
  asked.answer = second.face;
  GLAYINLINE_ParagraphOptions o{};
  o.font_provider.ctx = &asked;
  o.font_provider.font_for = provide;
  Para para("A B", {first.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  // The space is not asked about; B is, once, with the span's first face as the one to match.
  ASSERT_EQ(asked.codepoints.size(), 1u);
  EXPECT_EQ(asked.codepoints[0], uint32_t('B'));
  ASSERT_EQ(asked.primaries.size(), 1u);
  EXPECT_EQ(asked.primaries[0], first.face);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  bool found = false;
  for (size_t i = 0; i < line.run_count; ++i) {
    if (line.runs[i].face == second.face) {
      found = true;
      EXPECT_TRUE(line.runs[i].fallback);
      EXPECT_EQ(line.runs[i].face_index, 1u);
      EXPECT_EQ(line.runs[i].start, 2u);
      EXPECT_EQ(line.runs[i].glyphs[0].glyph, 1u);
    }
  }
  EXPECT_TRUE(found);
}

TEST(LayoutProvider, ARefusalLeavesTheFirstFacesNotdefAndTheListIsNotAskedForWhatItHas) {
  Font first({'A'});
  Asked asked;   // answers NULL
  GLAYINLINE_ParagraphOptions o{};
  o.font_provider.ctx = &asked;
  o.font_provider.font_for = provide;
  Para para("AAB", {first.face}, o);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(asked.codepoints.size(), 1u);
  const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[0];
  EXPECT_EQ(run.face, first.face);
  EXPECT_EQ(run.glyphs[2].glyph, 0u);
}

TEST(LayoutProvider, EveryAllocationFailureWithInkTabsAndAProviderIsReported) {
  Font first({'A', 'B', ' '}, true);
  Font second({'C'}, true);
  Asked asked;
  asked.answer = second.face;
  GLAYINLINE_ParagraphOptions o{};
  o.font_provider.ctx = &asked;
  o.font_provider.font_for = provide;
  const GFNT_Face * faces[1] = {first.face};
  GLAYINLINE_TextSpan span{};
  const std::string text = "AB\tC AB C\tAB";
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.letter_spacing = 16;
  size_t requests = 0;
  {
    glayinlinetest::FailingAllocator counting(static_cast<size_t>(-1));
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o,
                  counting.get(), &p, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(p, 900, &l, nullptr), GLAYINLINE_OK);
    EXPECT_GT(l.ink.width, 0);
    requests = counting.requests();
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(counting.live(), 0u);
  }
  for (size_t fail = 0; fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    GLAYINLINE_Result r = glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o,
        failing.get(), &p, nullptr);
    if (r == GLAYINLINE_OK) {
      r = glayinline_paragraph_layout(p, 900, &l, nullptr);
    }
    EXPECT_TRUE(r == GLAYINLINE_OK || r == GLAYINLINE_ERR_OOM) << "request " << fail << ": " << r;
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

/** The fixture with the `f i` ligature, opened from the data directory. */
struct Fixture {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  Fixture() {
    std::ifstream in(glayinlinetest::data("fonts/layout-gsub.ttf"), std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    GFNT_Error error;
    gfnt_error_clear(&error);
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(),
                  GFNT_BLOB_BORROWED, nullptr, nullptr, &blob, &error), GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, &error), GFNT_OK);
  }
  ~Fixture() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

/** The glyphs of the first line, as (cluster, advance) in the order laid out. */
static std::vector<std::pair<uint32_t, double>> line_glyphs(const GLAYINLINE_Layout & layout) {
  std::vector<std::pair<uint32_t, double>> out;

  for (size_t k = 0; k < layout.lines[0].run_count; k++) {
    const GLAYINLINE_LineRun & run = layout.lines[0].runs[k];

    for (size_t g = 0; g < run.glyph_count; g++) {
      out.emplace_back(run.glyphs[g].cluster, run.glyphs[g].advance);
    }
  }
  return out;
}

/** Two spans "f" and "i" in the ligature fixture; @p change edits the second. */
template <typename Edit>
static std::vector<std::pair<uint32_t, double>> fi_in_two_spans(Fixture & font, Edit change) {
  const GFNT_Face * faces[1] = {font.face};
  std::vector<GLAYINLINE_TextSpan> spans(2);

  for (auto & span : spans) {
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  change(spans[1].style);
  Para para("fi", spans);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  return line_glyphs(para.layout);
}

TEST(LayoutSpanShaping, SpansThatDifferOnlyInWhatTheShaperDoesNotReadAreShapedTogether) {
  // CSS Text 3: a ligature is not broken by the edge of an inline box whose font is the same. Each edit
  // changes a property the layout reads after shaping, never one that shaping reads.
  Fixture font;
  const std::vector<std::pair<const char *, std::function<void(GLAYINLINE_TextStyle &)>>> edits = {
      {"letter_spacing", [](GLAYINLINE_TextStyle & s) { s.letter_spacing = 16; }},
      {"word_spacing", [](GLAYINLINE_TextStyle & s) { s.word_spacing = 16; }},
      {"line_height", [](GLAYINLINE_TextStyle & s) { s.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH; s.line_height.value = 3 * kSize; }},
      {"alignment", [](GLAYINLINE_TextStyle & s) { s.alignment = GLAYINLINE_ALIGNMENT_MIDDLE; }},
      {"baseline_shift", [](GLAYINLINE_TextStyle & s) { s.baseline_shift = GLAYINLINE_BASELINE_SHIFT_SUPER; }},
  };

  for (const auto & [name, edit] : edits) {
    const auto glyphs = fi_in_two_spans(font, edit);

    EXPECT_EQ(glyphs.size(), 1u) << name << ": the `f i` ligature forms across the span edge";
    if (!glyphs.empty()) {
      EXPECT_EQ(glyphs[0].first, 0u) << name << ": and it stays with the span it starts in";
    }
  }
}

TEST(LayoutSpanShaping, AGlyphThatCoversTwoSpansTakesTheSpacingOfTheSpanItStartsIn) {
  Fixture font;
  const GFNT_Face * faces[1] = {font.face};
  std::vector<GLAYINLINE_TextSpan> spans(2);

  for (auto & span : spans) {
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  spans[0].style.letter_spacing = 5;
  spans[1].style.letter_spacing = 40;
  Para para("fi", spans);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 1u);
  ASSERT_EQ(line.runs[0].glyph_count, 1u);
  EXPECT_NEAR(line.runs[0].glyphs[0].advance - line.runs[0].glyphs[0].natural_advance, 5, 0.25)
      << "the ligature starts in the first span, so it has that span's letter-spacing and not the second's";
}

/** "A", "B", "C" in three spans of the Latin fixture; @p change edits the middle one. */
template <typename Edit>
static GLAYINLINE_Result lay_abc_with_middle(Font & font, Edit change, GLAYINLINE_Layout * out, size_t which = 1) {
  const GFNT_Face * faces[1] = {font.face};
  std::vector<GLAYINLINE_TextSpan> spans(3);

  for (auto & span : spans) {
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  change(spans[which].style);
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Result r = glayinlinetest::create_in_64ths("ABC", 3, spans.data(), spans.size(), nullptr, nullptr, &p,
      nullptr);

  if (r == GLAYINLINE_OK) {
    r = glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, out, nullptr);
  }
  glayinline_paragraph_free(p);
  return r;
}

TEST(LayoutSizeZero, TextAtSizeZeroTakesNoRoomButKeepsItsSpacingAndItsLineHeight) {
  // Chromium and Firefox agree: `font-size: 0` and `font-size-adjust: 0` give glyphs no advance, the letter-spacing
  // still adds, and a line-height given as a length still counts while `normal` adds nothing.
  Font font(latin());
  GLAYINLINE_Layout l{};

  ASSERT_EQ(lay_abc_with_middle(font, [](GLAYINLINE_TextStyle & s) { s.size = 0; }, &l), GLAYINLINE_OK);
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter);
  EXPECT_EQ(l.lines[0].ascent, 512);
  EXPECT_EQ(l.lines[0].descent, 128);
  double middle = -1;
  for (size_t k = 0; k < l.lines[0].run_count; k++) {
    if (l.lines[0].runs[k].span == 1) {
      middle = l.lines[0].runs[k].size;
      ASSERT_EQ(l.lines[0].runs[k].glyph_count, 1u);
      EXPECT_EQ(l.lines[0].runs[k].glyphs[0].advance, 0);
      EXPECT_EQ(l.lines[0].runs[k].ascent, 0);
    }
  }
  EXPECT_EQ(middle, 0) << "the run reports the size it was set at";
  glayinline_layout_free(&l);

  ASSERT_EQ(lay_abc_with_middle(font, [](GLAYINLINE_TextStyle & s) { s.size = 0; s.letter_spacing = 64; }, &l),
      GLAYINLINE_OK);
  EXPECT_NEAR(l.lines[0].extent, 2 * kLetter + 64, 0.5);
  glayinline_layout_free(&l);

  ASSERT_EQ(lay_abc_with_middle(font, [](GLAYINLINE_TextStyle & s) {
    s.size = 0;
    s.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
    s.line_height.value = 5 * kSize;
  }, &l), GLAYINLINE_OK);
  EXPECT_NEAR(l.lines[0].box.height, 5 * kSize, 0.5) << "the line is as tall as that line-height asks";
  glayinline_layout_free(&l);

  ASSERT_EQ(lay_abc_with_middle(font, [](GLAYINLINE_TextStyle & s) {
    s.size_adjust.metric = GLAYINLINE_SIZE_ADJUST_EX_HEIGHT;
    s.size_adjust.value = 0;
  }, &l), GLAYINLINE_OK);
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter) << "`font-size-adjust: 0` is size 0";
  glayinline_layout_free(&l);

  // Size 0 stays size 0 under an aspect, and a paragraph whose first span is at size 0 is scaled by the spans that
  // have a size.
  ASSERT_EQ(lay_abc_with_middle(font, [](GLAYINLINE_TextStyle & s) {
    s.size = 0;
    s.size_adjust.metric = GLAYINLINE_SIZE_ADJUST_EX_HEIGHT;
    s.size_adjust.value = 0.5;
  }, &l), GLAYINLINE_OK);
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter);
  glayinline_layout_free(&l);
  ASSERT_EQ(lay_abc_with_middle(font, [](GLAYINLINE_TextStyle & s) { s.size = 0; }, &l, 0), GLAYINLINE_OK);
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter);
  glayinline_layout_free(&l);
}

TEST(LayoutIndent, EachLineIndentsTheLinesAfterForcedBreaksAndHangingInvertsIt) {
  // Chromium 154 and Firefox 153.4 agree: `each-line` indents the first line and each line after a forced break
  // (not the lines a long one wraps to), and `hanging` indents all the others instead.
  Font font(latin());
  const std::string text = "AAAA BBBB CCCC\nDDDD EEEE FFFF GGGG\nHHHH";
  const double indent = 2 * kLetter;

  for (int mode = 0; mode < 4; ++mode) {
    const bool each = (mode & 1) != 0, hanging = (mode & 2) != 0;
    GLAYINLINE_ParagraphOptions options{};
    options.text_indent = indent;
    options.indent_each_line = each;
    options.hanging_indent = hanging;
    GLAYINLINE_TextSpan span = plain_span(font, text.size());
    Para para(text, {span}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(8 * kLetter), GLAYINLINE_OK);
    ASSERT_GE(para.layout.line_count, 5u) << "the text wraps, so some lines are soft-wrapped";
    for (size_t i = 0; i < para.layout.line_count; ++i) {
      const GLAYINLINE_Line & line = para.layout.lines[i];
      const bool first = each ? (line.start == 0 || text[line.start - 1] == '\n') : i == 0;
      const bool indented = hanging ? !first : first;

      EXPECT_EQ(line.offset, indented ? indent : 0) << "each-line " << each << ", hanging " << hanging << ", line " << i;
    }
  }
}

TEST(LayoutHang, OnlyTheSpaceAndTheIdeographicSpaceHangAtTheEndOfALine) {
  // Right-aligned text ending in each space separator, in Chromium 154 and Firefox 153.4: the space and U+3000 hang
  // (the text ends at the edge), and an em, en or thin space, or a no-break one, does not.
  Font font(latin());
  const std::vector<std::pair<std::string, bool>> cases = {
      {" ", true}, {"\u3000", true}, {"\u2003", false}, {"\u2002", false}, {"\u2009", false},
      {"\u00a0", false}, {"\u202f", false}, {"\u2007", false},
  };
  GLAYINLINE_ParagraphOptions options{};
  options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;

  for (const auto & [space, hangs] : cases) {
    const std::string text = "AAA" + space;   // the separator ends the line, and the paragraph
    GLAYINLINE_TextSpan span = plain_span(font, text.size());
    Para para(text, {span}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    bool any_hanging = false;

    for (size_t k = 0; k < line.run_count; k++) {
      any_hanging = any_hanging || line.runs[k].hanging;
    }
    EXPECT_EQ(any_hanging, hangs) << "the separator of " << space.size() << " bytes starting "
        << std::hex << static_cast<unsigned>(static_cast<uint8_t>(space[0]));
    if (hangs) {
      EXPECT_EQ(line.extent, 3 * kLetter) << "a hanging space is not in the extent";
    }
  }
}

TEST(LayoutStrut, TheStrutTakesTheRootsStyleAndNotTheFirstSpansWhenOneIsGiven) {
  // The strut of a text element is its own inline box, on every line, whatever its first span is. With
  // `strut_style` the root's style says it; without, the first span's does.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle root{};

  root.faces = faces;
  root.face_count = 1;
  root.size = 2 * kSize;
  GLAYINLINE_ParagraphOptions options{};
  options.strut = true;
  {
    Para para("A", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.lines[0].ascent, 512) << "the first span's strut";
    EXPECT_EQ(para.layout.lines[0].descent, 128);
  }
  options.strut_style = &root;
  {
    Para para("A", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.lines[0].ascent, 1024) << "the root's strut is twice as tall";
    EXPECT_EQ(para.layout.lines[0].descent, 256);
    EXPECT_EQ(para.layout.lines[0].box.height, 1280);
  }
  {
    // No strut asked for: the style given alone changes nothing.
    options.strut = false;
    Para para("A", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.lines[0].ascent, 512);
  }
  {
    // An empty text takes its line from the strut style too.
    options.strut = true;
    Para para("", {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 1u);
    EXPECT_EQ(para.layout.lines[0].ascent, 1024);
  }
  {
    // A style with no face, a negative size, or an inline object is refused.
    GLAYINLINE_TextStyle bad = root;
    GLAYINLINE_ParagraphOptions refused{};
    GLAYINLINE_TextSpan span = plain_span(font, 1);
    GLAYINLINE_Paragraph * p = nullptr;

    refused.strut = true;
    refused.strut_style = &bad;
    bad.size = -1;
    EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, &refused, nullptr, &p, nullptr),
        GLAYINLINE_ERR_INVALID);
    bad = root;
    bad.faces = nullptr;
    EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, &refused, nullptr, &p, nullptr),
        GLAYINLINE_ERR_INVALID);
  }
}

TEST(LayoutSizeZero, ANegativeSizeIsRefusedAndASizeOfZeroEverywhereIsLaidOut) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  GLAYINLINE_Paragraph * p = nullptr;

  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = -1;
  EXPECT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID);
  span.style.size = 0;
  ASSERT_EQ(glayinline_paragraph_create("ABC", 3, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_OK);
  GLAYINLINE_Layout l{};
  ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &l, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(l.lines[0].extent, 0);
  glayinline_layout_free(&l);
  glayinline_paragraph_free(p);
}

TEST(LayoutSpanShaping, SpansThatDifferInAShapingInputAreShapedApart) {
  Fixture font;
  const std::vector<std::pair<const char *, std::function<void(GLAYINLINE_TextStyle &)>>> edits = {
      {"size", [](GLAYINLINE_TextStyle & s) { s.size = kSize + 64; }},
      {"language", [](GLAYINLINE_TextStyle & s) { s.language = GFNT_TAG('T', 'R', 'K', ' '); }},
      {"caps", [](GLAYINLINE_TextStyle & s) { s.caps = GFNT_CAPS_SMALL; }},
  };

  for (const auto & [name, edit] : edits) {
    EXPECT_EQ(fi_in_two_spans(font, edit).size(), 2u) << name;
  }
}

TEST(LayoutHit, ALigatureIsDividedBetweenItsCharacters) {
  Fixture font;
  Para para("fi", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 1u);
  ASSERT_EQ(line.runs[0].glyph_count, 1u) << "the fixture ligates f i";
  const double width = line.runs[0].glyphs[0].advance;
  GLAYINLINE_Caret c{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 1, GLAYINLINE_AFFINITY_DOWNSTREAM, &c),
      GLAYINLINE_OK);
  EXPECT_GT(c.x, 0);
  EXPECT_LT(c.x, width);
  GLAYINLINE_Hit h{};
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, c.x - 1, 1, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.offset, 1u);
  EXPECT_EQ(h.affinity, GLAYINLINE_AFFINITY_UPSTREAM);
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &para.layout, c.x + 1, 1, &h), GLAYINLINE_OK);
  EXPECT_EQ(h.offset, 1u);
  EXPECT_EQ(h.affinity, GLAYINLINE_AFFINITY_DOWNSTREAM);
  GLAYINLINE_Rect r[2];
  size_t n = 0;
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 1, 2, r, 2, &n), GLAYINLINE_OK);
  ASSERT_EQ(n, 1u);
  EXPECT_EQ(r[0].x, c.x);
  EXPECT_EQ(r[0].x + r[0].width, width);
}

// --- hyphenation ---------------------------------------------------------------------------

/** A..F, a space, a soft hyphen and the two hyphens (glyphs 1..6, 7, 8, 9 and 10). */
std::vector<uint32_t> latin_hyphens() {
  return {'A', 'B', 'C', 'D', 'E', 'F', ' ', 0xAD, '-', 0x2010};
}

std::vector<uint32_t> latin_hyphen_ascii_only() {
  return {'A', 'B', 'C', 'D', 'E', 'F', ' ', 0xAD, '-'};
}

GLAYINLINE_ParagraphOptions hyphenating(GLAYINLINE_Hyphens how) {
  GLAYINLINE_ParagraphOptions o{};
  o.hyphens = how;
  return o;
}

/** Marks the byte offsets it is given, in every word it is asked about of at least four bytes. */
struct Points {
  std::vector<size_t> at;
  std::vector<std::string> asked;
  std::vector<GFNT_Tag> languages;
  GLAYINLINE_Result result = GLAYINLINE_OK;
};

GLAYINLINE_Result mark_points(void * ctx, const char * word, size_t length, GFNT_Tag language,
    uint8_t * allowed) {
  Points * points = static_cast<Points *>(ctx);

  points->asked.push_back(std::string(word, length));
  points->languages.push_back(language);
  if (points->result != GLAYINLINE_OK) {
    return points->result;
  }
  for (size_t k : points->at) {
    if (k < length) {
      allowed[k] = 1;
    }
  }
  return GLAYINLINE_OK;
}

TEST(LayoutHyphen, ALineThatBreaksAtASoftHyphenEndsInAHyphenThatTakesRoom) {
  Font font(latin_hyphen_ascii_only());
  Para para("ABC\xC2\xAD" "DEF", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1300), GLAYINLINE_OK);   // "ABC" and a hyphen are 4 x 320.
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 2u);
  const GLAYINLINE_Line & first = l.lines[0];
  EXPECT_EQ(first.extent, 4 * kLetter) << "the soft hyphen has no width and the hyphen has one";
  EXPECT_EQ(first.end, 5u) << "the soft hyphen is two bytes and stays on the line";
  EXPECT_EQ(l.lines[1].start, 5u);
  EXPECT_EQ(l.lines[1].extent, 3 * kLetter);
  ASSERT_EQ(first.run_count, 2u);
  EXPECT_FALSE(first.runs[0].hyphen);
  EXPECT_FALSE(first.runs[0].ellipsis);
  EXPECT_TRUE(first.runs[1].hyphen);
  EXPECT_EQ(first.runs[1].start, first.runs[1].end) << "it stands for no text";
  ASSERT_EQ(first.runs[1].glyph_count, 1u);
  EXPECT_EQ(first.runs[1].glyphs[0].glyph, 9u) << "U+002D, as the face has no U+2010";
  EXPECT_EQ(first.runs[1].pos, 3 * kLetter);
  for (size_t i = 0; i < l.lines[1].run_count; ++i) {
    EXPECT_FALSE(l.lines[1].runs[i].hyphen);
  }
}

TEST(LayoutHyphen, ASoftHyphenWhoseHyphenDoesNotFitIsSkippedWhenAnEarlierPlaceToBreakHas) {
  // Chromium 154: in a box of 7 characters, "xx aaaa-cccc" is not broken at the soft hyphen (the hyphen would be the
  // eighth); the line ends after the space and the word goes down, to break at its soft hyphen where the hyphen fits.
  Font font(latin_hyphen_ascii_only());
  Para para("AB CDE\xC2\xAD" "FGHIJ", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(2000), GLAYINLINE_OK);   // "AB CDE" is 1760 and the hyphen would make 2080.
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].end, 3u) << "after the space";
  EXPECT_EQ(l.lines[1].start, 3u);
  EXPECT_EQ(l.lines[1].end, 8u) << "the word broken at its soft hyphen, as it fits with its hyphen on the next line";
  EXPECT_EQ(l.lines[1].extent, 4 * kLetter);
  EXPECT_EQ(l.lines[2].start, 8u);
}

TEST(LayoutHyphen, ASoftHyphenWhoseHyphenDoesNotFitIsTakenWhenItIsTheOnlyPlaceToBreak) {
  // Chromium 154: with no earlier place to break, "aaaa-" in a box of 4 characters breaks at the soft hyphen and the
  // hyphen overflows, rather than the whole word overflowing.
  Font font(latin_hyphen_ascii_only());
  Para para("CDE\xC2\xAD" "FGH", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1100), GLAYINLINE_OK);   // "CDE" is 960 and the hyphen would make 1280.
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 2u);
  EXPECT_EQ(l.lines[0].end, 5u);
  EXPECT_EQ(l.lines[0].extent, 4 * kLetter);
  EXPECT_EQ(l.lines[1].start, 5u);
}

/** Each line's end and whether it ends in a hyphen. */
static std::vector<std::pair<size_t, bool>> hyphen_lines(const GLAYINLINE_Layout & l) {
  std::vector<std::pair<size_t, bool>> out;
  for (size_t i = 0; i < l.line_count; ++i) {
    bool hyphen = false;
    for (size_t r = 0; r < l.lines[i].run_count; ++r) hyphen = hyphen || l.lines[i].runs[r].hyphen;
    out.push_back({l.lines[i].end, hyphen});
  }
  return out;
}

TEST(LayoutHyphen, HyphenateLimitLinesBoundsTheSuccessiveHyphenatedLines) {
  // "ABC-DEF-GHI-JKL" with soft hyphens (two bytes each), four letters a line: three hyphenated lines with no limit.
  Font font(latin_hyphen_ascii_only());
  const std::string text = "ABC\xC2\xAD" "DEF\xC2\xAD" "GHI\xC2\xAD" "JKL";
  using Lines = std::vector<std::pair<size_t, bool>>;
  auto lay = [&](bool given, size_t limit) {
    GLAYINLINE_ParagraphOptions o{};
    o.hyphenate_limit_lines = limit;
    o.hyphenate_limit_lines_given = given;
    Para para(text, {font.face}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(1300), GLAYINLINE_OK);
    return hyphen_lines(para.layout);
  };
  EXPECT_EQ(lay(false, 0), (Lines{{5, true}, {10, true}, {15, true}, {18, false}}));
  EXPECT_EQ(lay(true, 3), (Lines{{5, true}, {10, true}, {15, true}, {18, false}}));
  // Past the limit no point ends a line, which runs on (overflowing) to the next place it may end: here the text's end.
  EXPECT_EQ(lay(true, 2), (Lines{{5, true}, {10, true}, {18, false}}));
  EXPECT_EQ(lay(true, 1), (Lines{{5, true}, {18, false}}));
  EXPECT_EQ(lay(true, 0), (Lines{{18, false}}));
  // Balanced, the same: the most even lines that keep the limit.
  GLAYINLINE_ParagraphOptions balanced{};
  balanced.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  balanced.hyphenate_limit_lines_given = true;
  balanced.hyphenate_limit_lines = 1;
  Para para(text, {font.face}, balanced);
  ASSERT_EQ(para.lay(1300), GLAYINLINE_OK);
  EXPECT_EQ(hyphen_lines(para.layout), (Lines{{5, true}, {18, false}}));
  // "AAA B-BBBBB" in seven letters balances as "AAA B-" and "BBBBB", which a limit of none forbids: 3 and 6.
  const std::string even = "AAA B\xC2\xAD" "BBBBB";
  balanced.hyphenate_limit_lines_given = false;
  Para free_para(even, {font.face}, balanced);
  ASSERT_EQ(free_para.lay(2270), GLAYINLINE_OK);
  EXPECT_EQ(hyphen_lines(free_para.layout), (Lines{{7, true}, {12, false}}));
  balanced.hyphenate_limit_lines_given = true;
  balanced.hyphenate_limit_lines = 0;
  Para none(even, {font.face}, balanced);
  ASSERT_EQ(none.lay(2270), GLAYINLINE_OK);
  EXPECT_EQ(hyphen_lines(none.layout), (Lines{{4, false}, {12, false}}));
}

TEST(LayoutHyphen, HyphenateLimitZoneKeepsAWordWholeWhereTheLineIsFullEnough) {
  // "AB CD-EFG" in 1950: "AB CD-" is six letters (1920), and the line broken after the space leaves 1310 unfilled.
  Font font(latin_hyphen_ascii_only());
  const std::string text = "AB CD\xC2\xAD" "EFG";
  using Lines = std::vector<std::pair<size_t, bool>>;
  auto lay = [&](double zone, double fraction) {
    GLAYINLINE_ParagraphOptions o{};
    o.hyphenate_limit_zone = zone;
    o.hyphenate_limit_zone_fraction = fraction;
    Para para(text, {font.face}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(1950), GLAYINLINE_OK);
    return hyphen_lines(para.layout);
  };
  const Lines hyphenated{{7, true}, {10, false}}, whole{{3, false}, {10, false}};
  EXPECT_EQ(lay(0, 0), hyphenated);
  EXPECT_EQ(lay(1300, 0), hyphenated) << "1310 unfilled is more than the zone";
  EXPECT_EQ(lay(1310, 0), whole) << "no more than the zone";
  EXPECT_EQ(lay(0, 0.7), whole) << "70% of the line is 1365";
  EXPECT_EQ(lay(0, 0.6), hyphenated) << "60% is 1170";
  EXPECT_EQ(lay(10, 0.67), whole) << "a length and a percentage together: 10 + 1306.5";
  EXPECT_EQ(lay(10, 0.66), hyphenated) << "10 + 1287";
  {
    // min(1310, 80%) and min(1300, 80%): the callback is told the line's width and gives the zone.
    struct Min {
      double cap;
      std::vector<double> widths;
      static double of(void * ctx, double width) {
        Min * m = static_cast<Min *>(ctx);
        m->widths.push_back(width);
        return std::min(m->cap, 0.8 * width);
      }
    };
    for (auto [cap, expected] : {std::pair<double, Lines>{1310, whole}, {1300, hyphenated}}) {
      Min min{cap, {}};
      GLAYINLINE_ParagraphOptions o{};
      o.hyphenate_limit_zone_of = Min::of;
      o.hyphenate_limit_zone_ctx = &min;
      o.hyphenate_limit_zone = 100000;   // replaced by the callback
      Para para(text, {font.face}, o);
      ASSERT_EQ(para.lay(1950), GLAYINLINE_OK);
      EXPECT_EQ(hyphen_lines(para.layout), expected) << cap;
      ASSERT_FALSE(min.widths.empty());
      EXPECT_EQ(min.widths[0], 1950);
    }
  }
  GLAYINLINE_ParagraphOptions bad{};
  bad.hyphenate_limit_zone = -1;
  Para refused(text, {font.face}, bad);
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID);
  bad.hyphenate_limit_zone = 0;
  bad.hyphenate_limit_zone_fraction = -0.5;
  Para refused_fraction(text, {font.face}, bad);
  EXPECT_EQ(refused_fraction.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutHyphen, BalanceKeepsTheZoneAndTheLineLimitsInItsOwnChoice) {
  // "AAAA B-BBB CC" in 2750: greedy is "AAAA BBBB " (2720) and "CC"; balance takes "AAAA B-" (2080) and "BBB CC"
  // (1760) over "AAAA " (1280) and "BBBB CC" (2080). The line "AAAA " leaves 1470 unfilled.
  Font font(latin_hyphen_ascii_only());
  const std::string text = "AAAA B\xC2\xAD" "BBB CC";
  using Lines = std::vector<std::pair<size_t, bool>>;
  const Lines hyphenated{{8, true}, {14, false}}, whole{{5, false}, {14, false}};
  auto lay = [&](GLAYINLINE_ParagraphOptions o, bool flow) {
    o.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
    Para para(text, {font.face}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    if (!flow) {
      EXPECT_EQ(para.lay(2750), GLAYINLINE_OK);
      return hyphen_lines(para.layout);
    }
    FlowBands context;
    context.offset = false;
    context.width = 2750;
    GLAYINLINE_LineConstraint constraint{&context, flow_band};
    GLAYINLINE_Layout l{};
    EXPECT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &l, nullptr), GLAYINLINE_OK);
    auto out = hyphen_lines(l);
    glayinline_layout_free(&l);
    return out;
  };
  for (bool flow : {false, true}) {
    GLAYINLINE_ParagraphOptions o{};
    EXPECT_EQ(lay(o, flow), hyphenated) << flow;
    o.hyphenate_limit_zone = 1460;
    EXPECT_EQ(lay(o, flow), hyphenated) << "1470 unfilled is more than the zone " << flow;
    o.hyphenate_limit_zone = 1470;
    EXPECT_EQ(lay(o, flow), whole) << "the next most even lines, not the greedy ones " << flow;
    GLAYINLINE_ParagraphOptions none{};
    none.hyphenate_limit_lines_given = true;
    EXPECT_EQ(lay(none, flow), whole) << flow;
    GLAYINLINE_ParagraphOptions last{};
    last.hyphenate_limit_last = GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS;
    EXPECT_EQ(lay(last, flow), whole) << flow;
  }
}

TEST(LayoutHyphen, AFlowTooLongToSearchKeepsTheLineLimitInItsDynamicProgram) {
  // Ten lines of hyphenatable words are more than the depth-first search's budget, so the balanced lines of the flow
  // are found by its dynamic program, which must carry the run of hyphenated lines itself: a choice that broke the
  // limit is refused after, and the greedy lines kept.
  Font font(latin_hyphen_ascii_only());
  std::string text;
  for (int i = 0; i < 46; i++) text += i % 3 ? "AB\xC2\xAD" "AB " : "ABA ";
  text.pop_back();
  const double width = 6 * kLetter * 4;
  auto lay = [&](GLAYINLINE_TextWrapStyle style, size_t limit) {
    GLAYINLINE_ParagraphOptions o{};
    o.text_wrap_style = style;
    o.hyphenate_limit_lines_given = true;
    o.hyphenate_limit_lines = limit;
    Para para(text, {font.face}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    FlowBands context;
    context.offset = false;
    context.width = width;
    GLAYINLINE_LineConstraint constraint{&context, flow_band};
    GLAYINLINE_Layout l{};
    EXPECT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &l, nullptr), GLAYINLINE_OK);
    auto out = hyphen_lines(l);
    glayinline_layout_free(&l);
    return out;
  };
  for (size_t limit : {0, 1}) {
    const auto greedy = lay(GLAYINLINE_TEXT_WRAP_AUTO, limit);
    const auto balanced = lay(GLAYINLINE_TEXT_WRAP_BALANCE, limit);
    ASSERT_LE(greedy.size(), 10u);
    ASSERT_GE(greedy.size(), 8u);
    EXPECT_NE(balanced, greedy) << "balanced, not the greedy lines kept, under a limit of " << limit;
    size_t run = 0, longest = 0;
    for (const auto & line : balanced) {
      run = line.second ? run + 1 : 0;
      longest = std::max(longest, run);
    }
    EXPECT_LE(longest, limit);
    if (limit) {
      EXPECT_EQ(longest, limit) << "the limit binds: the balanced lines would hyphenate more in a row";
    }
  }
}

TEST(LayoutHyphen, HyphenateLimitLastAlwaysKeepsTheLastFullLineWhole) {
  Font font(latin_hyphen_ascii_only());
  using Lines = std::vector<std::pair<size_t, bool>>;
  auto lay = [&](const std::string & text, GLAYINLINE_HyphenateLimitLast last, double width) {
    GLAYINLINE_ParagraphOptions o{};
    o.hyphenate_limit_last = last;
    Para para(text, {font.face}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    return hyphen_lines(para.layout);
  };
  // "AB CD-" ends the last full line, "EFG" being the last: under `always` the word goes down whole.
  const std::string short_text = "AB CD\xC2\xAD" "EFG";
  EXPECT_EQ(lay(short_text, GLAYINLINE_HYPHENATE_LIMIT_LAST_NONE, 1950), (Lines{{7, true}, {10, false}}));
  EXPECT_EQ(lay(short_text, GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS, 1950), (Lines{{3, false}, {10, false}}));
  // Only the last full line: an earlier one keeps its point.
  const std::string longer = "AB CD\xC2\xAD" "EFG HI JK\xC2\xAD" "LM";
  EXPECT_EQ(lay(longer, GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS, 1950),
      (Lines{{7, true}, {14, false}, {20, false}}));
  // A paragraph laid whole ends in no column: `column`, `page` and `spread` keep its points.
  EXPECT_EQ(lay(short_text, GLAYINLINE_HYPHENATE_LIMIT_LAST_COLUMN, 1950), (Lines{{7, true}, {10, false}}));
  // A rest that only hyphenation points divide is one line: "ABC-DEF-GHI" keeps none of its points.
  const std::string word = "ABC\xC2\xAD" "DEF\xC2\xAD" "GHI";
  EXPECT_EQ(lay(word, GLAYINLINE_HYPHENATE_LIMIT_LAST_NONE, 1300), (Lines{{5, true}, {10, true}, {13, false}}));
  EXPECT_EQ(lay(word, GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS, 1300), (Lines{{13, false}}));
  GLAYINLINE_ParagraphOptions bad{};
  bad.hyphenate_limit_last = static_cast<GLAYINLINE_HyphenateLimitLast>(GLAYINLINE_HYPHENATE_LIMIT_LAST_SPREAD + 1);
  Para refused(short_text, {font.face}, bad);
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutHyphen, TheHyphenIsU2010FromTheFirstFaceOfTheListThatHasItElseU002D) {
  // The pinned CSS Text 4 (hyphenate-character) leaves the font open ("an appropriate string based on the content language's typographic
  // conventions"; a soft hyphen's is "styled according to the properties applied to it"), so the whole family list
  // is looked through, as vector does: the first face has U+002D only, the second has U+2010 too.
  Font plain(latin_hyphen_ascii_only());
  Font fuller(latin_hyphens());
  Para para("ABC\xC2\xAD" "DEF", std::vector<const GFNT_Face *>{plain.face, fuller.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1300), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & first = para.layout.lines[0];
  ASSERT_EQ(first.run_count, 2u);
  ASSERT_TRUE(first.runs[1].hyphen);
  ASSERT_EQ(first.runs[1].glyph_count, 1u);
  EXPECT_EQ(first.runs[1].glyphs[0].glyph, 10u) << "U+2010 in the second face";
  EXPECT_EQ(first.runs[1].face, fuller.face);
  EXPECT_EQ(first.runs[1].face_index, 1u);
  EXPECT_TRUE(first.runs[1].fallback);
  // With no U+2010 anywhere, U+002D from the first face that has it: the second face here.
  Font none(latin());
  Font ascii(latin_hyphen_ascii_only());
  Para hyphen("ABC\xC2\xAD" "DEF", std::vector<const GFNT_Face *>{none.face, ascii.face});
  ASSERT_EQ(hyphen.created, GLAYINLINE_OK);
  ASSERT_EQ(hyphen.lay(1300), GLAYINLINE_OK);
  ASSERT_EQ(hyphen.layout.line_count, 2u);
  const GLAYINLINE_LineRun & mark = hyphen.layout.lines[0].runs[hyphen.layout.lines[0].run_count - 1];
  ASSERT_TRUE(mark.hyphen);
  EXPECT_EQ(mark.face, ascii.face);
  EXPECT_EQ(mark.glyphs[0].glyph, 9u);
}


TEST(LayoutHyphen, AHyphenateCharacterStringIsWhatTheLineShowsAndTakesItsRoom) {
  // CSS Text 4 hyphenate-character: <string> is shown at the end of a line broken at a hyphenation opportunity.
  Font font(latin_hyphens());
  GLAYINLINE_TextSpan span = plain_span(font, 8);
  span.style.hyphenate_character = "-\xE2\x80\x90";   // U+002D U+2010
  Para para("ABC\xC2\xAD" "DEF", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1700), GLAYINLINE_OK);   // "ABC" and the two characters are 5 x 320.
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & first = para.layout.lines[0];
  EXPECT_EQ(first.end, 5u);
  EXPECT_EQ(first.extent, 5 * kLetter);
  const GLAYINLINE_LineRun & mark = first.runs[first.run_count - 1];
  ASSERT_TRUE(mark.hyphen);
  ASSERT_EQ(mark.glyph_count, 2u);
  EXPECT_EQ(mark.glyphs[0].glyph, 9u);
  EXPECT_EQ(mark.glyphs[1].glyph, 10u);
  // Too narrow for the string, and the only place to break: taken, the string overflowing, as for any hyphen.
  ASSERT_EQ(para.lay(1500), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].end, 5u);
  EXPECT_EQ(para.layout.lines[0].extent, 5 * kLetter);
}

TEST(LayoutHyphen, AnEmptyHyphenateCharacterShowsNothingAndTheLineStillBreaks) {
  Font font(latin_hyphens());
  GLAYINLINE_TextSpan span = plain_span(font, 8);
  span.style.hyphenate_character = "";
  Para para("ABC\xC2\xAD" "DEF", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);   // "ABC" alone fits.
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & first = para.layout.lines[0];
  EXPECT_EQ(first.end, 5u) << "broken at the soft hyphen";
  EXPECT_EQ(first.extent, 3 * kLetter);
  for (size_t i = 0; i < first.run_count; ++i) {
    if (first.runs[i].hyphen) {
      EXPECT_EQ(first.runs[i].glyph_count, 0u);
    }
  }
}

TEST(LayoutHyphen, AHyphenateCharacterIsSetWithTheFirstFaceThatHasAllOfIt) {
  Font none(latin());
  Font hyphens(latin_hyphens());
  std::vector<const GFNT_Face *> list = {none.face, hyphens.face};
  GLAYINLINE_TextSpan span{};
  span.length = 8;
  span.style.faces = list.data();
  span.style.face_count = 2;
  span.style.size = kSize;
  span.style.hyphenate_character = "A-";   // the first face has A, not -
  Para para("ABC\xC2\xAD" "DEF", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1700), GLAYINLINE_OK);
  const GLAYINLINE_Line & first = para.layout.lines[0];
  const GLAYINLINE_LineRun & mark = first.runs[first.run_count - 1];
  ASSERT_TRUE(mark.hyphen);
  EXPECT_EQ(mark.face, hyphens.face);
  ASSERT_EQ(mark.glyph_count, 2u);
  EXPECT_EQ(mark.glyphs[1].glyph, 9u);
}

TEST(LayoutHyphen, AHyphenateCharacterOfMoreThanEightCharactersOrIllFormedIsRefused) {
  Font font(latin_hyphens());
  struct Case { const char * text; GLAYINLINE_Result result; };
  for (const Case & c : {Case{"--------", GLAYINLINE_OK}, Case{"---------", GLAYINLINE_ERR_INVALID},
           Case{"-\xC3", GLAYINLINE_ERR_INVALID}, Case{"\xED\xA0\x80", GLAYINLINE_ERR_INVALID}}) {
    GLAYINLINE_TextSpan span = plain_span(font, 8);
    span.style.hyphenate_character = c.text;
    Para para("ABC\xC2\xAD" "DEF", {span});
    EXPECT_EQ(para.created, c.result) << c.text;
  }
}

TEST(LayoutHyphen, MinContentNeverCountsAHyphenAtTheEndOfTheTextAndNeverExceedsMaxContent) {
  Font font(latin_hyphen_ascii_only());
  // The soft hyphen after C is the last character: there is no line after it to break to.
  Para para("ABC\xC2\xAD", {font.face}, hyphenating(GLAYINLINE_HYPHENS_MANUAL));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  double min = 0, max = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  EXPECT_EQ(max, 3 * kLetter);
  EXPECT_EQ(min, 3 * kLetter) << "no hyphen is shown there";
  // A tab at the start of a stretch is a full stop wide there, and the way to the next stop only
  // in the unbroken line; the narrowest width that does not overflow cannot be more than that.
  Font tabbed({'A', 'B', ' ', '\t'});
  Para tab("AB \tA", {tabbed.face});
  ASSERT_EQ(tab.created, GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_min_content(tab.p, &min), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(tab.p, &max), GLAYINLINE_OK);
  EXPECT_LE(min, max);
}

TEST(LayoutHyphen, ThirtyLinesThatEndInAHyphenHaveRoomForTheirHyphenGlyphs) {
  Font font(latin_hyphen_ascii_only());
  // More hyphen glyphs than the layout once had room for beyond the text's own: found by the layout
  // fuzzer, as an out-of-bounds write that only a sanitizer sees.
  std::string text;
  for (int i = 0; i < 40; ++i) {
    text += "A\xC2\xAD";
  }
  Para para(text, {font.face}, hyphenating(GLAYINLINE_HYPHENS_MANUAL));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(kLetter + kLetter / 2), GLAYINLINE_OK);
  size_t hyphens = 0;
  for (size_t i = 0; i < para.layout.line_count; ++i) {
    for (size_t k = 0; k < para.layout.lines[i].run_count; ++k) {
      hyphens += para.layout.lines[i].runs[k].hyphen ? para.layout.lines[i].runs[k].glyph_count : 0u;
    }
  }
  EXPECT_EQ(hyphens, para.layout.line_count - 1);
  EXPECT_GE(para.layout.line_count, 30u);
}

TEST(LayoutHyphen, TheHyphenIsU2010WhenTheFaceHasIt) {
  Font font(latin_hyphens());
  Para para("ABC\xC2\xAD" "DEF", {font.face});
  ASSERT_EQ(para.lay(1300), GLAYINLINE_OK);
  const GLAYINLINE_Line & first = para.layout.lines[0];
  ASSERT_EQ(first.run_count, 2u);
  EXPECT_EQ(first.runs[1].glyphs[0].glyph, 10u);
}

TEST(LayoutHyphen, ASoftHyphenThatIsNotBrokenAtIsInvisible) {
  Font font(latin_hyphen_ascii_only());
  Para para("ABC\xC2\xAD" "DEF", {font.face});
  ASSERT_EQ(para.lay(2000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].extent, 6 * kLetter);
  for (size_t i = 0; i < para.layout.lines[0].run_count; ++i) {
    EXPECT_FALSE(para.layout.lines[0].runs[i].hyphen);
  }
}

TEST(LayoutHyphen, TheHyphenCountsTowardTheWidthSoALaterPointIsNotTakenWhenItDoesNotFit) {
  // A B (soft) C D (soft) E F: with room for 1000, "AB-" is 960 and "ABCD-" is 1600.
  Font font(latin_hyphen_ascii_only());
  Para para("AB\xC2\xAD" "CD\xC2\xAD" "EF", {font.face});
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].extent, 3 * kLetter);
  EXPECT_EQ(l.lines[1].extent, 3 * kLetter);
  EXPECT_EQ(l.lines[2].extent, 2 * kLetter);
  EXPECT_TRUE(l.lines[0].runs[l.lines[0].run_count - 1].hyphen);
  EXPECT_TRUE(l.lines[1].runs[l.lines[1].run_count - 1].hyphen);
  EXPECT_FALSE(l.lines[2].runs[l.lines[2].run_count - 1].hyphen);
  // Room for 960 exactly takes the hyphen; one less would still break there, as the only point.
  ASSERT_EQ(para.lay(960), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 3u);
}

TEST(LayoutHyphen, WhenTheHyphenWouldNotFitTheLineBreaksAtAnEarlierPlaceThatDoes) {
  // "AB CD" soft "EF": the hyphen after "AB CD" would end at 1440 + 320, past 1500, though "AB CD"
  // fits; so the line breaks at the space, and "CDEF" goes whole on the next.
  Font font(latin_hyphen_ascii_only());
  Para para("AB CD\xC2\xAD" "EF", {font.face});
  ASSERT_EQ(para.lay(1500), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 2u);
  EXPECT_FALSE(l.lines[0].runs[l.lines[0].run_count - 1].hyphen);
  EXPECT_EQ(l.lines[1].start, 3u);
}

TEST(LayoutHyphen, HyphensNoneMakesASoftHyphenNoPlaceToBreak) {
  Font font(latin_hyphen_ascii_only());
  Para para("ABC\xC2\xAD" "DEF", {font.face}, hyphenating(GLAYINLINE_HYPHENS_NONE));
  ASSERT_EQ(para.lay(1300), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].extent, 6 * kLetter);
}

// CSS Inline 3 `vertical-align: center`: the middle of the aligned subtree on the middle of the line box.
TEST(LayoutBaselineShift, CenterPutsAMiddleOnTheLinesMiddle) {
  Font font(latin());
  int identity = 0;
  auto lay = [&](double object_height, GLAYINLINE_BaselineShift shift, GLAYINLINE_Line * out, double * object_y) {
    GLAYINLINE_InlineObject object{};
    object.advance = kLetter;
    object.ascent = object_height;
    object.descent = 0;
    object.user = &identity;
    object.baseline_shift = shift;
    GLAYINLINE_TextSpan text = plain_span(font, 1), mark = plain_span(font, 3);
    mark.style.inline_object = &object;
    Para para("A\xEF\xBF\xBC", {text, mark});
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    *out = para.layout.lines[0];
    *object_y = para.layout.lines[0].runs[1].glyphs[0].y;
  };
  GLAYINLINE_Line plain, small, tall;
  double plain_y, small_y, tall_y;
  lay(64, GLAYINLINE_BASELINE_SHIFT_NONE, &plain, &plain_y);
  lay(64, GLAYINLINE_BASELINE_SHIFT_CENTER, &small, &small_y);
  // The line's height is the text's; the object's middle (32 up from its baseline) is on the line box's.
  EXPECT_EQ(small.box.height, plain.box.height);
  EXPECT_EQ(small_y - 32, small.box.y + small.box.height / 2);
  // One taller than the line grows it alike on both sides.
  lay(2 * kSize, GLAYINLINE_BASELINE_SHIFT_CENTER, &tall, &tall_y);
  EXPECT_EQ(tall.box.height, 2 * kSize);
  EXPECT_EQ(tall_y - kSize, tall.box.y + tall.box.height / 2);
  EXPECT_EQ(tall.baseline - plain.baseline, (2 * kSize - plain.box.height) / 2);
}

TEST(LayoutHyphen, AHyphenationKeyIsWhatTheHyphenatorIsToldInPlaceOfTheLanguageSystem) {
  Font font(latin_hyphen_ascii_only());
  Points points;
  points.at = {2};
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenator.ctx = &points;
  o.hyphenator.points = mark_points;
  GLAYINLINE_TextSpan a = plain_span(font, 5), b = plain_span(font, 4);
  a.style.language = b.style.language = GFNT_TAG('E', 'N', 'G', ' ');
  b.style.hyphenation_key = 7;
  Para para("ABCD EFGH", {a, b}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  EXPECT_EQ(points.asked, (std::vector<std::string>{"ABCD", "EFGH"}));
  EXPECT_EQ(points.languages, (std::vector<GFNT_Tag>{GFNT_TAG('E', 'N', 'G', ' '), 7u}));
}

TEST(LayoutHyphen, AHyphenatorsPointsAreUsedOnlyWhenAsked) {
  Font font(latin_hyphen_ascii_only());
  Points points;
  points.at = {2, 4};
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenator.ctx = &points;
  o.hyphenator.points = mark_points;
  Para para("ABCDEF", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(points.asked.size(), 1u);
  EXPECT_EQ(points.asked[0], "ABCDEF");
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].end, 2u);
  EXPECT_EQ(l.lines[1].end, 4u);
  EXPECT_TRUE(l.lines[0].runs[l.lines[0].run_count - 1].hyphen);
  EXPECT_TRUE(l.lines[1].runs[l.lines[1].run_count - 1].hyphen);
  // The same hyphenator under the default is not consulted, and the word does not split.
  points.asked.clear();
  GLAYINLINE_ParagraphOptions manual = o;
  manual.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  Para off("ABCDEF", {font.face}, manual);
  ASSERT_EQ(off.created, GLAYINLINE_OK);
  EXPECT_TRUE(points.asked.empty());
  ASSERT_EQ(off.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(off.layout.line_count, 1u);
}

TEST(LayoutHyphen, HyphenateLimitCharsLimitsTheHyphenatorsPointsAndNotSoftHyphens) {
  Font font(latin_hyphen_ascii_only());
  Points points;
  points.at = {1, 2, 3, 4, 5, 6, 7};
  auto end_of_first_line = [&](size_t word, size_t before, size_t after, double width, size_t * asked) {
    GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
    o.hyphenator.ctx = &points;
    o.hyphenator.points = mark_points;
    o.hyphenate_limit_word = word;
    o.hyphenate_limit_before = before;
    o.hyphenate_limit_after = after;
    points.asked.clear();
    Para para("ABCDEFGH", {font.face}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    if (asked) *asked = points.asked.size();
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    return para.layout.lines[0].end;
  };
  size_t asked = 0;

  // Room for six letters and the hyphen: the line breaks after the sixth, two letters before the end.
  EXPECT_EQ(end_of_first_line(0, 0, 0, 7 * kLetter, &asked), 6u);
  EXPECT_EQ(asked, 1u);
  EXPECT_EQ(end_of_first_line(0, 0, 2, 7 * kLetter, nullptr), 6u) << "two after it is allowed";
  EXPECT_EQ(end_of_first_line(0, 0, 3, 7 * kLetter, nullptr), 5u) << "three after it is not, so it breaks a letter earlier";
  EXPECT_EQ(end_of_first_line(0, 0, 8, 7 * kLetter, nullptr), 8u) << "no place is allowed, and the word stays whole";
  // Room for one letter and the hyphen: the first point is after one letter, which two before it do not allow.
  EXPECT_EQ(end_of_first_line(0, 0, 0, 2 * kLetter, nullptr), 1u);
  EXPECT_EQ(end_of_first_line(0, 2, 0, 2 * kLetter, nullptr), 2u) << "the first allowed point is after two letters";
  EXPECT_EQ(end_of_first_line(0, 3, 0, 2 * kLetter, nullptr), 3u);
  // A word shorter than the limit is not hyphenated, and the hyphenator is not asked about it.
  EXPECT_EQ(end_of_first_line(8, 0, 0, 7 * kLetter, &asked), 6u);
  EXPECT_EQ(asked, 1u) << "eight letters meet a limit of eight";
  EXPECT_EQ(end_of_first_line(9, 0, 0, 7 * kLetter, &asked), 8u);
  EXPECT_EQ(asked, 0u) << "and not a limit of nine";
  // A character is a grapheme cluster: "A" with a combining acute and six more letters are seven.
  for (size_t word : {7u, 8u}) {
    GLAYINLINE_ParagraphOptions marked = hyphenating(GLAYINLINE_HYPHENS_AUTO);
    marked.hyphenator.ctx = &points;
    marked.hyphenator.points = mark_points;
    marked.hyphenate_limit_word = word;
    points.asked.clear();
    Para combining("A\xCC\x81" "BCDEFG", {font.face}, marked);
    ASSERT_EQ(combining.created, GLAYINLINE_OK);
    EXPECT_EQ(points.asked.size(), word == 7 ? 1u : 0u) << "limit " << word;
  }
  // A soft hyphen is a place to break whatever the limits say.
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenate_limit_word = 20;
  o.hyphenate_limit_before = 5;
  o.hyphenate_limit_after = 5;
  Para soft("AB\xC2\xAD" "CD", {font.face}, o);
  ASSERT_EQ(soft.lay(3 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(soft.layout.line_count, 2u);
}

TEST(LayoutHyphen, TheHyphenatorIsAskedAboutWordsOfLettersWithTheSpansLanguageOnly) {
  Font font(latin_hyphen_ascii_only());
  Points points;
  points.at = {2};
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenator.ctx = &points;
  o.hyphenator.points = mark_points;
  GLAYINLINE_TextSpan a{}, b{};
  const GFNT_Face * faces[1] = {font.face};
  a.style.faces = faces;
  a.style.face_count = 1;
  a.style.size = kSize;
  a.style.language = GFNT_TAG('E', 'N', 'G', ' ');
  b = a;
  b.style.language = GFNT_TAG('D', 'E', 'U', ' ');
  // "ABCD" in English, "EF" and a soft-hyphened word and a one-letter word in German.
  const std::string text = "ABCD EF A AB\xC2\xAD" "CD";
  a.length = 4;
  b.length = text.size() - 4;
  Para para(text, std::vector<GLAYINLINE_TextSpan>{a, b}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(points.asked.size(), 2u) << "not the one-letter word or the one with a soft hyphen";
  EXPECT_EQ(points.asked[0], "ABCD");
  EXPECT_EQ(points.languages[0], a.style.language);
  EXPECT_EQ(points.asked[1], "EF");
  EXPECT_EQ(points.languages[1], b.style.language);
}

TEST(LayoutHyphen, AFailingHyphenatorEndsTheParagraphWithItsError) {
  Font font(latin_hyphen_ascii_only());
  Points points;
  points.result = GLAYINLINE_ERR_LIMIT;
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenator.ctx = &points;
  o.hyphenator.points = mark_points;
  Para para("ABCDEF", {font.face}, o);
  EXPECT_EQ(para.created, GLAYINLINE_ERR_LIMIT);
}

TEST(LayoutHyphen, MinContentIsTheWidestStretchBetweenPointsHyphenIncluded) {
  Font font(latin_hyphen_ascii_only());
  Points points;
  points.at = {2, 4};
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenator.ctx = &points;
  o.hyphenator.points = mark_points;
  Para auto_para("ABCDEF", {font.face}, o);
  Para plain("ABCDEF", {font.face});
  double narrow = 0, whole = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(auto_para.p, &narrow), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_min_content(plain.p, &whole), GLAYINLINE_OK);
  EXPECT_EQ(narrow, 3 * kLetter) << "AB, a hyphen";
  EXPECT_EQ(whole, 6 * kLetter);
}

TEST(LayoutHyphen, ALastLineThatTheLimitCutShowsTheMarkAndNotAHyphen) {
  Font font({'A', 'B', 'C', 'D', 'E', 'F', ' ', 0xAD, '-', 0x2026});
  GLAYINLINE_ParagraphOptions o = truncating(1);
  Para para("AB\xC2\xAD" "CDEF", {font.face}, o);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_TRUE(line.truncated);
  for (size_t i = 0; i < line.run_count; ++i) {
    EXPECT_FALSE(line.runs[i].hyphen);
  }
  EXPECT_TRUE(line.runs[line.run_count - 1].ellipsis);
}

TEST(LayoutHyphen, AHyphenatedLineIsJustifiedAsAnyOtherAndAHitOnItsHyphenLandsAtTheLineEnd) {
  Font font(latin_hyphen_ascii_only());
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_MANUAL);
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  Para para("A B CD\xC2\xAD" "EFGH", {font.face}, o);
  ASSERT_EQ(para.lay(2000), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_GE(l.line_count, 2u);
  const GLAYINLINE_Line & first = l.lines[0];
  ASSERT_TRUE(first.runs[first.run_count - 1].hyphen);
  EXPECT_TRUE(first.justified);
  EXPECT_EQ(first.extent, 2000) << "the spaces took up the slack, hyphen and all";
  GLAYINLINE_Hit hit{};
  const GLAYINLINE_LineRun & hy = first.runs[first.run_count - 1];
  ASSERT_EQ(glayinline_layout_hit_test(para.p, &l, hy.pos + hy.advance / 2, first.box.y + 10, &hit), GLAYINLINE_OK);
  EXPECT_EQ(hit.line, 0u);
  EXPECT_EQ(hit.offset, first.end);
  GLAYINLINE_Caret caret{};
  ASSERT_EQ(glayinline_layout_caret(para.p, &l, first.end, GLAYINLINE_AFFINITY_UPSTREAM, &caret), GLAYINLINE_OK);
  EXPECT_EQ(caret.line, 0u);
  EXPECT_EQ(caret.x, hy.pos) << "an upstream caret at the break stands before the hyphen";
}

TEST(LayoutHyphen, EveryAllocationFailureWhileHyphenatingIsReportedAndNothingLeaks) {
  Font font(latin_hyphen_ascii_only());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  const std::string text = "ABCDEF AB\xC2\xAD" "CDEF ABCDEF";
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  Points points;
  points.at = {2, 4};
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenator.ctx = &points;
  o.hyphenator.points = mark_points;
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  size_t requests = 0;
  {
    glayinlinetest::FailingAllocator counting(static_cast<size_t>(-1));
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o,
                  counting.get(), &p, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_layout(p, 1000, &l, nullptr), GLAYINLINE_OK);
    EXPECT_GT(l.line_count, 3u);
    requests = counting.requests();
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(counting.live(), 0u);
  }
  for (size_t fail = 0; fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    GLAYINLINE_Result r = glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o,
        failing.get(), &p, nullptr);
    if (r == GLAYINLINE_OK) {
      r = glayinline_paragraph_layout(p, 1000, &l, nullptr);
    }
    EXPECT_TRUE(r == GLAYINLINE_OK || r == GLAYINLINE_ERR_OOM) << "request " << fail;
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

TEST(LayoutHyphen, WhenNoPointHasRoomForItsHyphenTheEarliestIsTakenAndOverflows) {
  // Two soft hyphens in a row after one letter: neither has room for a hyphen in 500, and the
  // line is the shortest that has a place to end, so the first of them.
  Font font(latin_hyphen_ascii_only());
  Para para("A\xC2\xAD\xC2\xAD" "BCD", {font.face});
  ASSERT_EQ(para.lay(500), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_GE(l.line_count, 2u);
  EXPECT_EQ(l.lines[0].end, 3u);
  EXPECT_TRUE(l.lines[0].runs[l.lines[0].run_count - 1].hyphen);
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter);
}

TEST(LayoutHyphen, AnOptionOutOfRangeIsRefused) {
  Font font(latin_hyphen_ascii_only());
  GLAYINLINE_ParagraphOptions o{};
  o.hyphens = static_cast<GLAYINLINE_Hyphens>(7);
  Para para("AB", {font.face}, o);
  EXPECT_EQ(para.created, GLAYINLINE_ERR_INVALID);
}

}  // namespace

// ---- unicode-bidi and direction on a span (CSS Writing Modes 3, 2.2) ----

/** The bidirectional level of each cluster of the first line, by the byte it starts at. */
static std::map<uint32_t, int> cluster_levels(const GLAYINLINE_Layout & layout) {
  std::map<uint32_t, int> out;

  for (size_t k = 0; k < layout.lines[0].run_count; k++) {
    const GLAYINLINE_LineRun & run = layout.lines[0].runs[k];

    for (size_t g = 0; g < run.glyph_count; g++) {
      out[run.glyphs[g].cluster] = run.level;
    }
  }
  return out;
}

/** The clusters of the first line in the order they are drawn, left to right. */
static std::vector<uint32_t> visual_clusters(const GLAYINLINE_Layout & layout) {
  std::vector<uint32_t> out;

  for (size_t k = 0; k < layout.lines[0].run_count; k++) {
    const GLAYINLINE_LineRun & run = layout.lines[0].runs[k];

    for (size_t g = 0; g < run.glyph_count; g++) {
      out.push_back(run.glyphs[g].cluster);
    }
  }
  return out;
}

/** The text cut into spans of the given lengths, the span at `at` carrying the bidi style. */
static std::vector<GLAYINLINE_TextSpan> bidi_spans(const GFNT_Face * const * faces,
    std::vector<size_t> lengths, size_t at, GLAYINLINE_UnicodeBidi ub, GLAYINLINE_SpanDirection dir) {
  std::vector<GLAYINLINE_TextSpan> spans(lengths.size());

  for (size_t i = 0; i < lengths.size(); i++) {
    spans[i].length = lengths[i];
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = kSize;
  }
  spans[at].style.unicode_bidi = ub;
  spans[at].style.direction = dir;
  return spans;
}

TEST(LayoutBidiSpan, AnOverrideReversesLatinLettersAndAnEmbeddingDoesNot) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;

  {
    Para para("ABCDEF", bidi_spans(faces, {2, 2, 2}, 1, GLAYINLINE_UNICODE_BIDI_OVERRIDE,
        GLAYINLINE_SPAN_DIRECTION_RTL), o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{0, 1, 3, 2, 4, 5}));
    EXPECT_EQ(cluster_levels(para.layout)[2], 1);
    EXPECT_EQ(cluster_levels(para.layout)[0], 0);
  }
  {
    Para para("ABCDEF", bidi_spans(faces, {2, 2, 2}, 1, GLAYINLINE_UNICODE_BIDI_EMBED,
        GLAYINLINE_SPAN_DIRECTION_RTL), o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    // Latin letters inside a right-to-left embedding stay in reading order, at level 2.
    EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{0, 1, 2, 3, 4, 5}));
    EXPECT_EQ(cluster_levels(para.layout)[2], 2);
  }
  {
    // The default `normal` has no effect, whatever the direction says.
    Para para("ABCDEF", bidi_spans(faces, {2, 2, 2}, 1, GLAYINLINE_UNICODE_BIDI_NORMAL,
        GLAYINLINE_SPAN_DIRECTION_RTL), o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{0, 1, 2, 3, 4, 5}));
  }
}

TEST(LayoutBidiSpan, AnLtrOverrideKeepsHebrewInTheOrderItIsWritten) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  // A, alef bet gimel (6 bytes), B.
  Para para("A\xD7\x90\xD7\x91\xD7\x92" "B", bidi_spans(faces, {1, 6, 1}, 1,
      GLAYINLINE_UNICODE_BIDI_OVERRIDE, GLAYINLINE_SPAN_DIRECTION_LTR), o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{0, 1, 3, 5, 7}));
}

TEST(LayoutBidiSpan, AnIsolateKeepsTheNeutralsInsideItAndOutsideApart) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  // A, then alef bet and a space, then B. The space ends the Hebrew: without the isolate it sits between a
  // right-to-left and a left-to-right letter and takes the paragraph's direction; inside the isolate it
  // is at the end of the isolate and takes the isolate's.
  const std::string text = "A\xD7\x90\xD7\x91 B";
  {
    Para para(text, bidi_spans(faces, {1, 5, 1}, 1, GLAYINLINE_UNICODE_BIDI_ISOLATE,
        GLAYINLINE_SPAN_DIRECTION_RTL), o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(cluster_levels(para.layout)[5], 1) << "the space is in the isolate";
    EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{0, 5, 3, 1, 6}));
  }
  {
    Para para(text, bidi_spans(faces, {1, 5, 1}, 1, GLAYINLINE_UNICODE_BIDI_NORMAL,
        GLAYINLINE_SPAN_DIRECTION_RTL), o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(cluster_levels(para.layout)[5], 0);
  }
}

TEST(LayoutBidiSpan, AnIsolatesContentIsNotOrderedWithTheHigherLevelTextBesideIt) {
  // A right-to-left paragraph: "ABCD" at level 2, then an isolate holding "E" (level 4 inside its initiator's level
  // 1). The initiator stands between them at level 1 (UAX #9 X5a-X6a, BD13), so reordering reverses "ABCD" and "E"
  // apart, and the isolate comes before "ABCD" visually, as text that follows it in a right-to-left line does.
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  Para para("ABCDE", bidi_spans(faces, {4, 1}, 1, GLAYINLINE_UNICODE_BIDI_ISOLATE, GLAYINLINE_SPAN_DIRECTION_PARAGRAPH), o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(cluster_levels(para.layout)[0], 2);
  EXPECT_EQ(cluster_levels(para.layout)[4], 4);
  EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{4, 0, 1, 2, 3}));
  // An embedding is not an isolate: its controls are removed (X9), and the two runs are reversed as one.
  Para embedded("ABCDE", bidi_spans(faces, {4, 1}, 1, GLAYINLINE_UNICODE_BIDI_EMBED, GLAYINLINE_SPAN_DIRECTION_RTL), o);
  ASSERT_EQ(embedded.created, GLAYINLINE_OK);
  ASSERT_EQ(embedded.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(cluster_levels(embedded.layout)[4], 4);
  EXPECT_EQ(visual_clusters(embedded.layout), (std::vector<uint32_t>{0, 1, 2, 3, 4}));
}

TEST(LayoutBidiSpan, AnIsolateOverrideIsAnOverrideThatDoesNotLeak) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  Para para("ABCDEF", bidi_spans(faces, {2, 2, 2}, 1, GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE,
      GLAYINLINE_SPAN_DIRECTION_RTL), o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{0, 1, 3, 2, 4, 5}));
}

TEST(LayoutBidiSpan, PlaintextTakesItsDirectionFromItsFirstStrongCharacter) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  // The plaintext span is alef bet, a space and C: a right-to-left stretch, in which the Latin C is level 2.
  const std::string text = "A\xD7\x90\xD7\x91 C";
  Para para(text, bidi_spans(faces, {1, 6, 0}, 1, GLAYINLINE_UNICODE_BIDI_PLAINTEXT,
      GLAYINLINE_SPAN_DIRECTION_PARAGRAPH), o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(cluster_levels(para.layout)[1], 1);
  EXPECT_EQ(cluster_levels(para.layout)[6], 2);
  EXPECT_EQ(cluster_levels(para.layout)[0], 0);
}

TEST(LayoutBidiSpan, ASpanThatFollowsTheParagraphFollowsItsResolvedDirection) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_AUTO;
  // The paragraph starts with Hebrew, so it is right to left and the embedding with no direction of its own is
  // too: its embedding is RLE, the next odd level above 1 is 3, and Latin letters there are at level 4. A
  // left-to-right embedding (LRE, level 2) would leave them at 2.
  Para para("\xD7\x90" "AB", bidi_spans(faces, {2, 2}, 1, GLAYINLINE_UNICODE_BIDI_EMBED,
      GLAYINLINE_SPAN_DIRECTION_PARAGRAPH), o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(cluster_levels(para.layout)[2], 4);
}

TEST(LayoutBidiSpan, AnUnknownUnicodeBidiOrDirectionIsRefused) {
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  Para bad_bidi("AB", bidi_spans(faces, {2}, 0, (GLAYINLINE_UnicodeBidi)(GLAYINLINE_UNICODE_BIDI_PLAINTEXT + 1), GLAYINLINE_SPAN_DIRECTION_LTR), o);
  EXPECT_EQ(bad_bidi.created, GLAYINLINE_ERR_INVALID);
  Para bad_dir("AB", bidi_spans(faces, {2}, 0, GLAYINLINE_UNICODE_BIDI_EMBED, (GLAYINLINE_SpanDirection)(GLAYINLINE_SPAN_DIRECTION_RTL + 1)), o);
  EXPECT_EQ(bad_dir.created, GLAYINLINE_ERR_INVALID);
}

// ---- reshaping at a line break (the font's unsafe-to-break flag) ----

static std::vector<uint32_t> direct_glyphs(Fixture & font, const std::string & text,
    const std::vector<GFNT_ShapeFeature> & features) {
  std::vector<uint32_t> cps;
  for (unsigned char c : text) cps.push_back(c);
  GFNT_ShapeOptions o{};
  GFNT_ShapedRun run{};
  std::vector<uint32_t> out;

  o.features = features.empty() ? nullptr : features.data();
  o.feature_count = features.size();
  EXPECT_EQ(gfnt_face_shape(font.face, cps.data(), cps.size(), &o, nullptr, &run, nullptr), GFNT_OK);
  for (size_t i = 0; i < run.count; i++) out.push_back(run.glyphs[i].glyph);
  gfnt_shaped_run_free(&run);
  return out;
}

static std::vector<std::vector<uint32_t>> glyphs_by_line(const GLAYINLINE_Layout & layout) {
  std::vector<std::vector<uint32_t>> out;

  for (size_t l = 0; l < layout.line_count; l++) {
    out.emplace_back();
    for (size_t k = 0; k < layout.lines[l].run_count; k++) {
      for (size_t g = 0; g < layout.lines[l].runs[k].glyph_count; g++) {
        out.back().push_back(layout.lines[l].runs[k].glyphs[g].glyph);
      }
    }
  }
  return out;
}

// layout-gsub.ttf: a, b, c are glyphs 2, 3, 4.
constexpr uint32_t kGlyphA = 2, kGlyphB = 3, kGlyphC = 4;
constexpr double px(int n) { return n * 64.0; }

static GFNT_ShapeFeature feature_on(const char * t) {
  GFNT_ShapeFeature f{};
  f.tag = GFNT_TAG(t[0], t[1], t[2], t[3]);
  f.value = 1;
  f.end = GFNT_SHAPE_END;
  return f;
}

/** "abc" under the `ss03` context of the ligature fixture, broken after every letter (emergency breaks). */
struct ContextParagraph {
  Fixture font;
  const GFNT_Face * faces[1];
  std::vector<GFNT_ShapeFeature> features{feature_on("ss03")};
  GLAYINLINE_TextSpan span{};
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};
  GLAYINLINE_Result created = GLAYINLINE_ERR_INTERNAL;

  explicit ContextParagraph(const std::string & text, GLAYINLINE_ParagraphOptions o = {}, double spacing = 0) {
    faces[0] = font.face;
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.features = features.data();
    span.style.feature_count = features.size();
    span.style.letter_spacing = spacing;
    o.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
    created = glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o, nullptr, &p, nullptr);
  }
  GLAYINLINE_Result lay(double width) {
    glayinline_layout_free(&layout);
    return glayinline_paragraph_layout(p, width, &layout, nullptr);
  }
  ~ContextParagraph() {
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
};

TEST(LayoutReshape, ALineBrokenInsideAContextTakesTheGlyphsItsTextShapesToAlone) {
  ContextParagraph para("abc");
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const auto whole = glyphs_by_line(para.layout);
  ASSERT_EQ(whole.size(), 1u);
  // Whole, the context rewrites the run (ss03: a, b, c become six glyphs).
  EXPECT_EQ(whole[0], direct_glyphs(para.font, "abc", para.features));
  EXPECT_NE(whole[0], (std::vector<uint32_t>{kGlyphA, kGlyphB, kGlyphC}));

  ASSERT_EQ(para.lay(px(6)), GLAYINLINE_OK) << "one letter to a line";
  const auto lines = glyphs_by_line(para.layout);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[0], direct_glyphs(para.font, "a", para.features));
  EXPECT_EQ(lines[1], direct_glyphs(para.font, "b", para.features)) << "no context left on this line";
  EXPECT_EQ(lines[2], direct_glyphs(para.font, "c", para.features));
}


TEST(LayoutReshape, AFailedAllocationWhileALineIsShapedAgainLeaksNothing) {
  // Each line cuts a context, so each is shaped again, and the requests that does are failed in turn with the rest.
  ContextParagraph para("abc");
  GLAYINLINE_ParagraphOptions o{};
  o.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  GLAYINLINE_InlineBox box{};
  box.end = 3;
  box.style = para.span.style;
  o.boxes = &box;
  o.box_count = 1;
  size_t requests = SIZE_MAX;
  for (size_t fail = SIZE_MAX; fail == SIZE_MAX || fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    GLAYINLINE_Result r = glayinlinetest::create_in_64ths("abc", 3, &para.span, 1, &o, failing.get(), &p, nullptr);
    if (r == GLAYINLINE_OK) {
      r = glayinline_paragraph_layout(p, px(6), &l, nullptr);
    }
    if (fail == SIZE_MAX) {
      EXPECT_EQ(r, GLAYINLINE_OK);
      EXPECT_EQ(l.line_count, 3u);
      requests = failing.requests();
    }
    EXPECT_TRUE(r == GLAYINLINE_OK || r == GLAYINLINE_ERR_OOM) << "request " << fail << ": " << r;
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

/** arabic-join.ttf, whose letters have isolated, initial, medial and final forms. */
struct ArabicFixture {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  ArabicFixture() {
    std::ifstream in(glayinlinetest::data("fonts/arabic-join.ttf"), std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr, nullptr, &blob,
                  nullptr), GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  }
  ~ArabicFixture() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

static std::vector<uint32_t> arabic_direct(const ArabicFixture & font, const std::vector<uint32_t> & text) {
  GFNT_ShapeOptions o{};
  GFNT_ShapedRun run{};
  std::vector<uint32_t> out;

  o.direction = GFNT_DIRECTION_RTL;
  o.script = GFNT_TAG('a', 'r', 'a', 'b');
  EXPECT_EQ(gfnt_face_shape(font.face, text.data(), text.size(), &o, nullptr, &run, nullptr), GFNT_OK);
  for (size_t i = 0; i < run.count; i++) out.push_back(run.glyphs[i].glyph);
  gfnt_shaped_run_free(&run);
  return out;
}

/** Arabic letters (two bytes each in UTF-8) laid out in RTL with emergency breaks; each line against its own text shaped alone. */
static void expect_lines_shape_alone(const std::vector<uint32_t> & letters, double width, size_t min_lines) {
  ArabicFixture font;
  const GFNT_Face * faces[1] = {font.face};
  std::string text;
  GLAYINLINE_TextSpan span{};
  GLAYINLINE_ParagraphOptions o{};
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};

  for (uint32_t cp : letters) {
    text += static_cast<char>(0xC0 | (cp >> 6));
    text += static_cast<char>(0x80 | (cp & 0x3F));
  }
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  o.direction = GFNT_BIDI_RTL;
  o.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o, nullptr, &p, nullptr),
      GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(p, width, &layout, nullptr), GLAYINLINE_OK);
  const auto lines = glyphs_by_line(layout);
  size_t at = 0;

  ASSERT_GE(lines.size(), min_lines);
  for (size_t l = 0; l < lines.size(); l++) {
    const size_t count = (layout.lines[l].end - layout.lines[l].start) / 2;
    const std::vector<uint32_t> own(letters.begin() + at, letters.begin() + at + count);

    EXPECT_EQ(lines[l], arabic_direct(font, own)) << "line " << l << " of " << lines.size();
    for (size_t k = 0; k < layout.lines[l].run_count; k++) {
      for (size_t g = 0; g < layout.lines[l].runs[k].glyph_count; g++) {
        const size_t cluster = layout.lines[l].runs[k].glyphs[g].cluster;

        EXPECT_GE(cluster, layout.lines[l].start);
        EXPECT_LT(cluster, layout.lines[l].end);
      }
    }
    at += count;
  }
  EXPECT_EQ(at, letters.size());
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(p);
}

constexpr uint32_t kBeh = 0x628, kSeen = 0x633, kMeem = 0x645, kAlef = 0x627;

TEST(LayoutReshape, AnArabicWordBrokenBetweenItsLettersTakesTheFormsTheLinesHave) {
  // Beh seen meem is joined, initial, medial, final; one to a line, each is isolated.
  expect_lines_shape_alone({kBeh, kSeen, kMeem}, px(6), 3);
}

TEST(LayoutReshape, EveryLineOfALongWordIsShapedAsTheTextItHolds) {
  // Three letters to a line at most: the middle lines are cut at both ends.
  expect_lines_shape_alone({kBeh, kSeen, kMeem, kBeh, kSeen, kMeem, kBeh, kSeen}, px(11), 3);
}

TEST(LayoutReshape, AStretchAtTheStartOfALineLeavesTheUnitsAfterItAsTheyWere) {
  // Seen joins to the alef after it, so the cut between them is unsafe, and the alef does not join on, so the cut
  // after it is safe: the second line is [alef] reshaped, then [beh alef] as the paragraph had them.
  expect_lines_shape_alone({kBeh, kAlef, kSeen, kAlef, kBeh, kAlef}, px(11), 2);
}

TEST(LayoutReshape, AStretchOfCommonCharactersIsShapedAsTheScriptOfItsRun) {
  // A tatweel and a fatha are Common: alone they would be itemised as no script, and shaped by another shaper.
  expect_lines_shape_alone({kSeen, 0x640, 0x64E}, px(4), 2);
}

TEST(LayoutReshape, TheFeaturesOfTheSpanAreAppliedToTheStretchesShapedAgain) {
  // ss01 maps a to b, c to d: on a line of its own each letter must still take it.
  ContextParagraph para("abc");
  para.features.push_back(feature_on("ss01"));
  glayinline_paragraph_free(para.p);
  para.p = nullptr;
  para.span.style.features = para.features.data();
  para.span.style.feature_count = para.features.size();
  GLAYINLINE_ParagraphOptions o{};
  o.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  ASSERT_EQ(glayinlinetest::create_in_64ths("abc", 3, &para.span, 1, &o, nullptr, &para.p, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(para.lay(px(6)), GLAYINLINE_OK);
  const auto lines = glyphs_by_line(para.layout);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[0], direct_glyphs(para.font, "a", para.features));
  EXPECT_EQ(lines[1], direct_glyphs(para.font, "b", para.features));
  EXPECT_EQ(lines[2], direct_glyphs(para.font, "c", para.features));
  EXPECT_NE(lines[0], direct_glyphs(para.font, "a", {feature_on("ss03")})) << "the feature did something";
}

TEST(LayoutReshape, ATruncatedLineIsShapedAsTheTextThatIsLeftOfIt) {
  // The text after the cut is dropped, so nothing reads across it any more.
  GLAYINLINE_ParagraphOptions o{};
  o.max_lines = 1;
  o.ellipsis = "x";
  ContextParagraph para("abc", o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(px(20)), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  ASSERT_TRUE(para.layout.lines[0].truncated);
  std::vector<uint32_t> text_glyphs;
  for (size_t k = 0; k < para.layout.lines[0].run_count; k++) {
    const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[k];
    for (size_t g = 0; g < run.glyph_count && !run.ellipsis; g++) text_glyphs.push_back(run.glyphs[g].glyph);
  }
  EXPECT_EQ(text_glyphs, direct_glyphs(para.font, "a", para.features));
}

TEST(LayoutReshape, AJustifiedLineWithAReshapedEdgeFillsItsWidth) {
  ArabicFixture font;
  const GFNT_Face * faces[1] = {font.face};
  // seen beh, a space, seen beh meem seen: the line ends inside the second word, at a cut that reshapes it.
  const std::string text = "\xD8\xB3\xD8\xA8 \xD8\xB3\xD8\xA8\xD9\x85\xD8\xB3";
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  o.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o, nullptr, &p, nullptr),
      GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(p, px(14), &layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(layout.line_count, 2u);
  EXPECT_TRUE(layout.lines[0].justified);
  EXPECT_NEAR(layout.lines[0].extent, px(14), 1.0) << "the slack counts the reshaped glyphs, not the old ones";
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(p);
}

TEST(LayoutReshape, AJustifiedLineWhoseEdgeChangesWidthStillFillsItsRoom) {
  // The `ss03` context makes a, b, c six glyphs; cut after the second word's first letter, that letter is one
  // glyph again and the line is narrower than the paragraph measured it, so the slack must be taken from that.
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  ContextParagraph para("abc abc", o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const double whole = para.layout.lines[0].extent;
  const double room = whole * 0.8;
  ASSERT_EQ(para.lay(room), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_TRUE(para.layout.lines[0].justified);
  EXPECT_NEAR(para.layout.lines[0].extent, room, 1.0);
}

TEST(LayoutReshape, AnEdgeWhereJustificationWouldSpaceEveryCharacterIsLeftAsTheParagraphShapedIt) {
  // Spacing between every character puts room on glyphs that a reshaped stretch does not carry the flags of, so
  // such a line is not reshaped: its first line keeps the form the letter had in the word.
  ArabicFixture font;
  const GFNT_Face * faces[1] = {font.face};
  const std::string text = "\xD8\xA8\xD8\xB3\xD9\x85";
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  o.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  o.justify = GLAYINLINE_JUSTIFY_INTER_CHARACTER;
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o, nullptr, &p, nullptr),
      GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout(p, px(6), &layout, nullptr), GLAYINLINE_OK);
  const auto lines = glyphs_by_line(layout);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_NE(lines[0], arabic_direct(font, {kBeh})) << "not reshaped, so not the isolated form";
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(p);
}

TEST(LayoutReshape, AReshapedLineKeepsTheSpansLetterSpacingAndTakesItsNewWidth) {
  ContextParagraph para("abc", {}, px(2));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(px(8)), GLAYINLINE_OK) << "one letter and its spacing to a line";
  ASSERT_EQ(para.layout.line_count, 3u);
  // The middle line is "b" alone: the font's advances for it, at the size, and the spacing once.
  GFNT_ShapeOptions o{};
  GFNT_ShapedRun run{};
  const std::vector<uint32_t> text = {'b'};
  double units = 0;

  o.features = para.features.data();
  o.feature_count = para.features.size();
  ASSERT_EQ(gfnt_face_shape(para.font.face, text.data(), 1, &o, nullptr, &run, nullptr), GFNT_OK);
  for (size_t i = 0; i < run.count; i++) units += run.glyphs[i].x_advance;
  gfnt_shaped_run_free(&run);
  EXPECT_NEAR(para.layout.lines[1].extent, units * kSize / 1000.0 + px(2), 1.0);
  size_t glyphs = 0;
  for (size_t k = 0; k < para.layout.lines[1].run_count; k++) glyphs += para.layout.lines[1].runs[k].glyph_count;
  EXPECT_GT(glyphs, 0u);
}

TEST(LayoutEmergency, AClusterThatDoesNotFitStillGetsALineOfItsOwn) {
  // Chromium 154 and Firefox 153.4: with `overflow-wrap: anywhere` or `break-word` a line is cut after one cluster
  // when not even one fits, so "ABCD" in half a letter is four lines (`repro/layout-trailing/probe2.py`).
  Font font(latin());
  for (auto wrap : {GLAYINLINE_OVERFLOW_WRAP_ANYWHERE, GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD}) {
    GLAYINLINE_ParagraphOptions o{};
    o.overflow_wrap = wrap;
    Para para("ABCD", {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(kLetter / 2), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 4u) << wrap;
    for (size_t l = 0; l < 4; ++l) {
      EXPECT_EQ(para.layout.lines[l].start, l) << wrap;
      EXPECT_EQ(para.layout.lines[l].end, l + 1) << wrap;
    }
  }
  // A word after a space: the first word still breaks by cluster, the second after it.
  GLAYINLINE_ParagraphOptions o{};
  o.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
  Para two("AB CD", {font.face}, o);
  ASSERT_EQ(two.lay(kLetter / 2), GLAYINLINE_OK);
  EXPECT_EQ(two.layout.line_count, 4u);
  // And with room for one letter and a bit, still one to a line.
  Para room("ABCD", {font.face}, o);
  ASSERT_EQ(room.lay(kLetter * 3 / 2), GLAYINLINE_OK);
  EXPECT_EQ(room.layout.line_count, 4u);
  // The default is unchanged: the word overflows whole.
  Para plain("ABCD", {font.face});
  ASSERT_EQ(plain.lay(kLetter / 2), GLAYINLINE_OK);
  EXPECT_EQ(plain.layout.line_count, 1u);
}

/** The lines a text takes in a column narrower than any letter, with the breaking properties given. */
static size_t narrow_lines(const std::string & text, GLAYINLINE_WordBreak word_break, GLAYINLINE_LineBreak line_break) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.word_break = word_break;
  o.line_break = line_break;
  Para para(text, {font.face}, o);
  EXPECT_EQ(para.created, GLAYINLINE_OK) << text;
  EXPECT_EQ(para.lay(1), GLAYINLINE_OK) << text;
  return para.layout.line_count;
}

TEST(LayoutWordBreak, EveryTextBothBrowsersBreakTheSameBreaksTheSameHere) {
  // `repro/layout-trailing/probe2.py` with g22.json: lines in a 1px column, `word-break: break-all`, `keep-all`, and
  // `line-break: anywhere`, over letters, digits, CJK, Hangul, Thai, Arabic, Hebrew, punctuation, marks and emoji. The
  // two browsers differ on some (Firefox does not break between punctuation under break-all, Chromium does);
  // those are left out (-1), and Thai under keep-all is too, as these paragraphs are given no dictionary.
  // text, break-all, keep-all, line-break: anywhere with keep-all; -1 where the two browsers differ
  static const struct { const char * text; int break_all, keep_all, anywhere; } rows[] = {
      {"%1%", -1, 1, 3},
      {"(ab)", 2, 1, 4},
      {"1.5", -1, 1, 3},
      {"123", 3, 1, 3},
      {"a'b", 1, 1, 3},
      {"a,b", -1, 1, 3},
      {"a-b", -1, 2, 3},
      {"a.b.c", -1, 1, 5},
      {"a/b", 2, -1, 3},
      {"a1b2", 4, 1, 4},
      {"a_b", 3, 1, 3},
      {"abc", 3, 1, 3},
      {"ab\342\200\246", 2, 1, 3},
      {"a\302\240b", 1, 1, 3},
      {"a\342\200\224b", 3, 3, 3},
      {"e\314\201e\314\201", 2, 1, 2},
      {"\316\261\316\262\316\263", 3, 1, 3},
      {"\320\260\320\261\320\262", 3, 1, 3},
      {"\327\251\327\234\327\225\327\235", -1, 1, 4},
      {"\330\271\330\261\330\250\331\212", 4, 1, 4},
      {"\340\244\225\340\245\215\340\244\267\340\244\277", -1, 1, 1},
      {"\340\270\201\340\270\202\340\270\203", 3, -1, 3},
      {"\340\271\204\340\270\227\340\270\242\340\271\204\340\270\227\340\270\242", 6, 2, 6},
      {"\343\201\202\343\201\204\343\201\206", 3, 1, 3},
      {"\343\202\242\343\203\273\343\202\242", 2, 2, 3},
      {"\344\270\255a\344\270\255", 3, 1, 3},
      {"\346\227\245\346\234\254\350\252\236\343\200\201\346\227\245\346\234\254\350\252\236\343\200\202", 6, 2, 8},
      {"\355\225\234a\355\225\234", 3, 1, 3},
      {"\355\225\234\352\270\200\355\225\234", 3, 1, 3},
      {"\357\275\201\357\275\202\357\275\203", 3, 1, 3},
      {"\360\237\230\200\360\237\230\200", 2, -1, 2},
  };
  for (const auto & r : rows) {
    const std::string text = r.text;

    if (r.break_all > 0) {
      EXPECT_EQ(narrow_lines(text, GLAYINLINE_WORD_BREAK_BREAK_ALL, GLAYINLINE_LINE_BREAK_NORMAL), (size_t)r.break_all)
          << "break-all " << r.text;
    }
    if (r.keep_all > 0 && text != "\340\271\204\340\270\227\340\270\242\340\271\204\340\270\227\340\270\242") {
      EXPECT_EQ(narrow_lines(text, GLAYINLINE_WORD_BREAK_KEEP_ALL, GLAYINLINE_LINE_BREAK_NORMAL), (size_t)r.keep_all)
          << "keep-all " << r.text;
    }
    if (r.anywhere > 0) {
      EXPECT_EQ(narrow_lines(text, GLAYINLINE_WORD_BREAK_KEEP_ALL, GLAYINLINE_LINE_BREAK_ANYWHERE), (size_t)r.anywhere)
          << "line-break: anywhere " << r.text;
    }
  }
}

TEST(LayoutJustify, ANoBreakSpaceIsWidenedAsASpaceIs) {
  // Chromium 154 and Firefox 153.4 both widen it (`repro/layout-trailing/probe3.py`).
  Font font(latin());
  for (const char * text : {"A B", "A\xC2\xA0" "B"}) {
    GLAYINLINE_ParagraphOptions o{};
    o.align = GLAYINLINE_ALIGN_JUSTIFY;
    o.align_last = GLAYINLINE_ALIGN_LAST_JUSTIFY;
    Para para(text, {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << text;
    ASSERT_EQ(para.lay(px(100)), GLAYINLINE_OK) << text;
    EXPECT_TRUE(para.layout.lines[0].justified) << text;
    EXPECT_NEAR(para.layout.lines[0].extent, px(100), 1.0) << text;
  }
}


TEST(LayoutLastLine, IsTheParagraphsLastOrOneThatEndsAtAForcedBreakAndNextByteIsTheTextsEnd) {
  Font font(latin());
  Para para("AB CD\nEF", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(kLetter * 3), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_FALSE(l.lines[0].last) << "a soft break";
  EXPECT_TRUE(l.lines[1].last) << "ends at the newline";
  EXPECT_TRUE(l.lines[2].last) << "the paragraph's last";
  EXPECT_EQ(l.next_byte, 8u);
  EXPECT_FALSE(l.stopped_by_budget);
  for (size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(l.lines[i].box_index, i);
    EXPECT_EQ(l.lines[i].segment, 0u);
  }
}

// ---- line boxes of segments, resuming, stopping, searching (glayinline_paragraph_layout_boxes) ----

#include <functional>
#include <cmath>

/** A box callback from a lambda; counts its calls. */
struct Room {
  std::function<std::vector<GLAYINLINE_Segment>(double top, double height, double * next)> answer;
  size_t calls = 0;
  GLAYINLINE_Result fail = GLAYINLINE_OK;
};

static GLAYINLINE_Result room_cb(void * ctx, double top, double height, GLAYINLINE_Segment * out, size_t capacity,
    size_t * count, double * next_top) {
  Room * room = static_cast<Room *>(ctx);

  ++room->calls;
  if (room->fail != GLAYINLINE_OK) return room->fail;
  double next = top;
  const auto segs = room->answer(top, height, &next);
  if (segs.size() > capacity) return GLAYINLINE_ERR_LIMIT;
  for (size_t i = 0; i < segs.size(); ++i) out[i] = segs[i];
  *count = segs.size();
  *next_top = next;
  return GLAYINLINE_OK;
}

static GLAYINLINE_FlowOptions flow_of(Room & room, GLAYINLINE_FlowPolicy policy = GLAYINLINE_FLOW_PROGRESS) {
  GLAYINLINE_FlowOptions o{};
  o.boxes = room_cb;
  o.ctx = &room;
  o.policy = policy;
  o.block_limit = INFINITY;
  return o;
}

TEST(LayoutHyphen, HyphenateLimitLinesCountsOnFromTheLinesAnEarlierCallPlaced) {
  Font font(latin_hyphen_ascii_only());
  const std::string text = "ABC\xC2\xAD" "DEF\xC2\xAD" "GHI\xC2\xAD" "JKL";
  GLAYINLINE_ParagraphOptions options{};
  options.hyphenate_limit_lines = 2;
  options.hyphenate_limit_lines_given = true;
  Para para(text, {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  auto flow = [&](size_t before) {
    Room room;
    room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 1300}}; };
    GLAYINLINE_FlowOptions o = flow_of(room);
    o.hyphenated_lines_before = before;
    GLAYINLINE_Layout l{};
    EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &l, nullptr), GLAYINLINE_OK);
    auto out = hyphen_lines(l);
    glayinline_layout_free(&l);
    return out;
  };
  using Lines = std::vector<std::pair<size_t, bool>>;
  EXPECT_EQ(flow(0), (Lines{{5, true}, {10, true}, {18, false}}));
  EXPECT_EQ(flow(1), (Lines{{5, true}, {18, false}})) << "one hyphenated line before: one more may follow";
  EXPECT_EQ(flow(2), (Lines{{18, false}}));
  // The lines of one box count too: a box of two segments, each a line, with a limit of one.
  options.hyphenate_limit_lines = 1;
  Para once(text, {font.face}, options);
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 1300}, {2000, 1300}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout l{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(once.p, &o, &l, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(hyphen_lines(l), (Lines{{5, true}, {18, false}})) << "the second segment's line may not end at a point";
  glayinline_layout_free(&l);
}

TEST(LayoutHyphen, HyphenateLimitLastActsAtTheBreakAFlowStopsAt) {
  // Room for one line: "AB CD-" would end it, and the flow stops there.
  Font font(latin_hyphen_ascii_only());
  const std::string text = "AB CD\xC2\xAD" "EFG HIJ";
  using Lines = std::vector<std::pair<size_t, bool>>;
  auto flow = [&](GLAYINLINE_HyphenateLimitLast last, GLAYINLINE_FragmentBreak fragment) {
    GLAYINLINE_ParagraphOptions options{};
    options.hyphenate_limit_last = last;
    Para para(text, {font.face}, options);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    Room room;
    room.answer = [](double top, double, double * next) {
      *next = top;
      return top < 640 ? std::vector<GLAYINLINE_Segment>{{0, 1950}} : std::vector<GLAYINLINE_Segment>{};
    };
    GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
    o.block_limit = 5000;
    o.fragment = fragment;
    GLAYINLINE_Layout l{};
    EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &l, nullptr), GLAYINLINE_OK);
    auto out = hyphen_lines(l);
    glayinline_layout_free(&l);
    return out;
  };
  const Lines kept{{7, true}}, whole{{3, false}};
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_NONE, GLAYINLINE_FRAGMENT_SPREAD), kept);
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_COLUMN, GLAYINLINE_FRAGMENT_NONE), kept) << "a shape, not a column";
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_COLUMN, GLAYINLINE_FRAGMENT_COLUMN), whole);
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS, GLAYINLINE_FRAGMENT_COLUMN), whole);
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_PAGE, GLAYINLINE_FRAGMENT_COLUMN), kept);
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_PAGE, GLAYINLINE_FRAGMENT_PAGE), whole);
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_SPREAD, GLAYINLINE_FRAGMENT_PAGE), kept);
  EXPECT_EQ(flow(GLAYINLINE_HYPHENATE_LIMIT_LAST_SPREAD, GLAYINLINE_FRAGMENT_SPREAD), whole);
  // `always` in a flow that reaches the text's end: the last full line, as for a paragraph laid whole.
  GLAYINLINE_ParagraphOptions options{};
  options.hyphenate_limit_last = GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS;
  Para para("AB CD\xC2\xAD" "EFG", {font.face}, options);
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 1950}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout l{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &l, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(hyphen_lines(l), (Lines{{3, false}, {10, false}}));
  glayinline_layout_free(&l);
  o.fragment = static_cast<GLAYINLINE_FragmentBreak>(GLAYINLINE_FRAGMENT_SPREAD + 1);
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &l, nullptr), GLAYINLINE_ERR_INVALID);
}

TEST(LayoutBoxes, TheSegmentsOfABoxAreEachALineAndTheBoxIsAsTallAsItsTallestLine) {
  Font font(latin());
  Para para("ABC DEF", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  Room room;
  // Two segments three letters wide, with a gap between, in every box.
  room.answer = [](double, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, 3 * kLetter}, {5 * kLetter, 3 * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].box_index, 0u);
  EXPECT_EQ(layout.lines[1].box_index, 0u) << "the same box";
  EXPECT_EQ(layout.lines[0].segment, 0u);
  EXPECT_EQ(layout.lines[1].segment, 1u);
  EXPECT_EQ(layout.lines[0].box.y, layout.lines[1].box.y) << "side by side";
  EXPECT_EQ(layout.lines[0].baseline, layout.lines[1].baseline);
  EXPECT_EQ(layout.lines[0].box.x, 0);
  EXPECT_GE(layout.lines[1].box.x, 5 * kLetter);
  EXPECT_EQ(layout.lines[0].start, 0u);
  EXPECT_EQ(layout.lines[0].end, 4u) << "ABC and the space that hangs";
  EXPECT_EQ(layout.lines[1].start, 4u);
  EXPECT_EQ(layout.next_byte, 7u);
  EXPECT_FALSE(layout.lines[0].last);
  EXPECT_TRUE(layout.lines[1].last);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, ARightToLeftParagraphFillsTheLastSegmentFirst) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions po{};
  po.direction = GFNT_BIDI_RTL;
  Para para("ABC DEF", {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, 3 * kLetter}, {5 * kLetter, 3 * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].start, 0u);
  EXPECT_EQ(layout.lines[0].segment, 1u) << "the first text is in the segment at the right";
  EXPECT_EQ(layout.lines[1].segment, 0u);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, ASegmentTooNarrowForTheNextPieceIsSkippedAndTheTextGoesToTheNextOne) {
  Font font(latin());
  Para para("ABC", {font.face});
  Room room;
  room.answer = [](double, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, kLetter / 2}, {2 * kLetter, 4 * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 1u);
  EXPECT_EQ(layout.lines[0].segment, 1u);
  EXPECT_EQ(layout.lines[0].end, 3u);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, AForcedBreakEndsTheBoxAndItsLaterSegmentsStayEmpty) {
  Font font(latin());
  Para para("AB\nCD", {font.face});
  Room room;
  room.answer = [](double, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}, {5 * kLetter, 4 * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].box_index, 0u);
  EXPECT_EQ(layout.lines[0].end, 3u) << "AB and the newline";
  EXPECT_TRUE(layout.lines[0].last);
  EXPECT_EQ(layout.lines[1].box_index, 1u) << "CD is in the next box, in its first segment";
  EXPECT_EQ(layout.lines[1].segment, 0u);
  EXPECT_GT(layout.lines[1].box.y, layout.lines[0].box.y);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, StoppingLaysOutOnlyWhatFitsAndResumingTakesTheRest) {
  Font font(latin());
  Para para("ABC DEF ABC DEF", {font.face});
  Room room;
  // Room for the first two lines (down to y = 1280) and nothing below.
  room.answer = [](double top, double, double * next) {
    *next = top;
    return top < 1280 ? std::vector<GLAYINLINE_Segment>{{0, 3 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 5000;
  GLAYINLINE_Layout first{}, rest{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &first, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(first.line_count, 2u);
  EXPECT_EQ(first.next_byte, 8u) << "ABC DEF are placed, the rest is not";
  EXPECT_EQ(first.lines[1].end, 8u) << "and the last line ends where the text goes on, not at the text's end";
  EXPECT_FALSE(first.stopped_by_budget);
  // The rest, in a shape of its own.
  Room again;
  again.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 3 * kLetter}}; };
  GLAYINLINE_FlowOptions r = flow_of(again, GLAYINLINE_FLOW_STOP);
  r.block_limit = 5000;
  r.start_byte = first.next_byte;
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &r, &rest, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(rest.line_count, 2u);
  EXPECT_EQ(rest.lines[0].start, 8u);
  EXPECT_EQ(rest.next_byte, 15u);
  glayinline_layout_free(&first);
  glayinline_layout_free(&rest);
  // The block limit is where no box is tried: room everywhere, but nothing starts below 600.
  Room open;
  open.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 3 * kLetter}}; };
  GLAYINLINE_FlowOptions l = flow_of(open, GLAYINLINE_FLOW_STOP);
  GLAYINLINE_Layout limited{};
  l.block_limit = 600;
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &l, &limited, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(limited.line_count, 1u) << "the second box would start at 640";
  EXPECT_EQ(limited.next_byte, 4u);
  glayinline_layout_free(&limited);
}

TEST(LayoutBoxes, TheLineBaseSaysHowManyLinesTheEarlierCallsPlaced) {
  Font font(latin());
  for (bool hanging : {false, true}) {
    GLAYINLINE_ParagraphOptions po{};
    po.text_indent = 160;
    po.hanging_indent = hanging;
    Para para("ABC DEF GHI", {font.face}, po);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    // The first call lays the first line only.
    Room one;
    one.answer = [](double top, double, double * next) {
      *next = top;
      return top < 640 ? std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
    };
    GLAYINLINE_FlowOptions o = flow_of(one, GLAYINLINE_FLOW_STOP);
    o.block_limit = 5000;
    GLAYINLINE_Layout first{};
    ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &first, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(first.line_count, 1u);
    ASSERT_GT(first.next_byte, 0u);
    // The rest, as the second call: indented as a first line or not, as the caller says it is.
    for (size_t base : {0u, 1u}) {
      Room again;
      again.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}}; };
      GLAYINLINE_FlowOptions r = flow_of(again, GLAYINLINE_FLOW_STOP);
      r.block_limit = 5000;
      r.start_byte = first.next_byte;
      r.line_base = base;
      GLAYINLINE_Layout rest{};
      ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &r, &rest, nullptr), GLAYINLINE_OK);
      ASSERT_GE(rest.line_count, 1u);
      const bool is_first = base == 0;
      const bool indented = hanging ? !is_first : is_first;
      EXPECT_EQ(rest.lines[0].offset, indented ? 160 : 0) << "hanging " << hanging << " base " << base;
      glayinline_layout_free(&rest);
    }
    glayinline_layout_free(&first);
  }
}

TEST(LayoutBoxes, TheFirstLineInAnotherStyleIsTwoCallsOnTwoParagraphsOfTheSameText) {
  // ::first-line: the first line is laid out from a paragraph whose styles are the first-line ones, and the rest from the
  // ordinary paragraph, resumed where that line stopped, as line 1.
  Font font(latin());
  const std::string text = "AB CD EF GH IJ";
  Para plain(text, {font.face});
  Para styled(text, {font.face}, {}, 2 * kSize);
  ASSERT_EQ(plain.created, GLAYINLINE_OK);
  ASSERT_EQ(styled.created, GLAYINLINE_OK);
  Room head;
  head.answer = [](double top, double, double * next) {
    *next = top;
    return top < 1 ? std::vector<GLAYINLINE_Segment>{{0, 8 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions h = flow_of(head, GLAYINLINE_FLOW_STOP);
  h.block_limit = 5000;
  GLAYINLINE_Layout first{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(styled.p, &h, &first, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(first.line_count, 1u);
  EXPECT_EQ(first.next_byte, 3u) << "the larger letters leave room for AB only";

  Room tail;
  tail.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 8 * kLetter}}; };
  GLAYINLINE_FlowOptions t = flow_of(tail, GLAYINLINE_FLOW_STOP);
  t.block_limit = 5000;
  t.start_byte = first.next_byte;
  t.line_base = 1;
  GLAYINLINE_Layout rest{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(plain.p, &t, &rest, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(rest.line_count, 2u);
  EXPECT_EQ(rest.lines[0].start, 3u) << "the rest starts where the first line stopped";
  EXPECT_EQ(rest.lines[1].start, 12u);
  EXPECT_EQ(rest.next_byte, text.size());
  ASSERT_GE(plain.lay(8 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(plain.layout.line_count, 2u) << "without the first-line style the same text breaks differently";
  glayinline_layout_free(&rest);
  glayinline_layout_free(&first);
}

/** One line of "fifi" from the ligature fixture, set with ligatures on or off, @p width wide; where it stops. */
static size_t first_line_stops_at(Fixture & font, bool ligatures_on, double width,
    const GLAYINLINE_Paragraph * compatible = nullptr, GLAYINLINE_Result expect = GLAYINLINE_OK) {
  static const GFNT_ShapeFeature liga{GFNT_TAG('l', 'i', 'g', 'a'), 0, 0, SIZE_MAX};
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 4;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  if (!ligatures_on) {
    span.style.features = &liga;
    span.style.feature_count = 1;
  }
  GLAYINLINE_ParagraphOptions po{};
  po.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD;
  Para para("fifi", {span}, po);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  Room room;
  room.answer = [width](double top, double, double * next) {
    *next = top;
    return top < 1 ? std::vector<GLAYINLINE_Segment>{{0, width}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 5000;
  o.stop_compatible = compatible;
  GLAYINLINE_Layout layout{};
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), expect);
  const size_t stop = layout.next_byte;
  glayinline_layout_free(&layout);
  return stop;
}

TEST(LayoutBoxes, AFirstLineStopMustBeAUnitStartOfTheParagraphItIsResumedIn) {
  // What decides it: the resuming paragraph's units are its shaping clusters. A first-line style that changes what the
  // shaper reads (here, ligatures) can stop the first line inside a cluster of the ordinary paragraph.
  Fixture font;
  const GFNT_Face * one[1] = {font.face};
  GLAYINLINE_TextSpan f_span{};
  f_span.length = 1;
  f_span.style.faces = one;
  f_span.style.face_count = 1;
  f_span.style.size = kSize;
  Para f_alone("f", {f_span});
  double f_width = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(f_alone.p, &f_width), GLAYINLINE_OK);
  const size_t stop_apart = first_line_stops_at(font, false, f_width);
  GLAYINLINE_TextSpan fi_span = f_span;
  fi_span.length = 2;
  Para fi_alone("fi", {fi_span});
  double fi_width = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(fi_alone.p, &fi_width), GLAYINLINE_OK);
  ASSERT_GT(fi_width, f_width);
  const size_t stop_joined = first_line_stops_at(font, true, fi_width);
  EXPECT_EQ(stop_apart, 1u) << "without the ligature the first line may hold one f";
  EXPECT_EQ(stop_joined, 2u) << "with it the first unit is `fi`";

  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 4;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  Para ordinary("fifi", {span});
  ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
  for (size_t stop : {stop_apart, stop_joined}) {
    Room room;
    room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 100 * kLetter}}; };
    GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
    o.block_limit = 5000;
    o.start_byte = stop;
    o.line_base = 1;
    GLAYINLINE_Layout layout{};
    const GLAYINLINE_Result r = glayinline_paragraph_layout_boxes(ordinary.p, &o, &layout, nullptr);
    EXPECT_EQ(r, stop == 1 ? GLAYINLINE_ERR_INVALID : GLAYINLINE_OK) << "stop " << stop;
    glayinline_layout_free(&layout);
  }
}

TEST(InitialLetter, TheLetterSpansTheLinesAndSitsOnTheBaselineOfTheSinkLine) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle body{};
  body.faces = faces;
  body.face_count = 1;
  body.size = kSize;
  GLAYINLINE_TextStyle letter = body;
  letter.size = 1;   // not read
  GLAYINLINE_InitialLetterBox one{}, two{}, three{};

  // One line: the letter is the body's size, whatever the cap height is.
  ASSERT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, 1, 0, &one, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(one.size, kSize, 1e-9);
  EXPECT_EQ(one.baseline, 15);
  EXPECT_EQ(one.extent, 20);
  // Each further line adds a pitch to the cap height the letter spans, so to its size by a pitch over the cap height.
  ASSERT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, 2, 0, &two, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, 3, 0, &three, nullptr), GLAYINLINE_OK);
  EXPECT_GT(two.size, one.size);
  EXPECT_NEAR(three.size - one.size, 2 * (two.size - one.size), 1e-9);
  const double cap = 20 / (two.size - one.size);   // the cap height per em of the face
  EXPECT_GT(cap, 0.3);
  EXPECT_LT(cap, 1.2);
  // The sink line's baseline, and the room the text beside it keeps clear.
  EXPECT_EQ(two.baseline, 35);
  EXPECT_EQ(two.extent, 40);
  EXPECT_EQ(three.baseline, 55);
  EXPECT_EQ(three.extent, 60);
  GLAYINLINE_InitialLetterBox sunk{};
  ASSERT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, 3, 2, &sunk, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(sunk.size, three.size) << "the sink does not change the size";
  EXPECT_EQ(sunk.baseline, 35);
  EXPECT_EQ(sunk.extent, 40);
}

TEST(InitialLetter, AFractionalSizeSpansThatFractionOfAPitch) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle body{};
  body.faces = faces;
  body.face_count = 1;
  body.size = kSize;
  const GLAYINLINE_TextStyle letter = body;
  GLAYINLINE_InitialLetterBox two{}, between{}, three{};
  ASSERT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, 2, 0, &two, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, 2.5, 0, &between, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, 3, 0, &three, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(between.size, (two.size + three.size) / 2, 1e-9);
  // A sink left out is the size rounded down (css-inline-3 7.3).
  EXPECT_EQ(between.extent, two.extent);
  EXPECT_EQ(between.baseline, two.baseline);
  GLAYINLINE_InitialLetterBox bad{};
  for (double lines : {0.5, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
    EXPECT_EQ(glayinline_initial_letter_box(&body, &letter, 20, 15, lines, 0, &bad, nullptr), GLAYINLINE_ERR_INVALID);
  }
}

TEST(InitialLetter, ALetterSunkFurtherThanItSpansIsPlacedByItsOverPointOnTheFirstLine) {
  // css-inline-3 7.4.1: a size less than the sink puts the letter by its over alignment; the lines beside it are still
  // the sink's. A two-line letter sunk four lines tops out where the first line's cap height does.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle body{};
  body.faces = faces;
  body.face_count = 1;
  body.size = kSize;
  GLAYINLINE_InitialLetterBox two{}, deep{};
  ASSERT_EQ(glayinline_initial_letter_box(&body, &body, 20, 15, 2, 0, &two, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_initial_letter_box(&body, &body, 20, 15, 2, 4, &deep, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(deep.size, two.size);
  EXPECT_NEAR(deep.baseline, two.baseline, 1e-9) << "its over point on the first line's, so its baseline on the second's";
  EXPECT_EQ(deep.extent, 80);
}

TEST(InitialLetter, AColumnMeasuresFromTheBlockStartAndFromEachParagraphsDominantBaseline) {
  // The face's central baseline is 0.3 em above its alphabetic one: 192 at kSize. Under `auto` a column of mixed text is
  // on central baselines, so first_baseline and the letter's baseline are central ones.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle body{};
  body.faces = faces;
  body.face_count = 1;
  body.size = kSize;
  const double pitch = 1000, first = 500;
  GLAYINLINE_InitialLetterBox row{}, rl{}, lr{}, sideways{};
  ASSERT_EQ(glayinline_initial_letter_box_aligned(&body, &body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch, first, 3,
                0, &row, nullptr), GLAYINLINE_OK);
  GLAYINLINE_InitialLetterFrame frame{};
  frame.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
  ASSERT_EQ(glayinline_initial_letter_box_framed(&frame, &body, &body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch,
                first, 3, 0, &rl, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(rl.size, row.size, 1e-9) << "the span between the points is the same, whatever they are measured from";
  // The letter's alphabetic baseline is on the third line's, which is 192 past its central one, the letter's own
  // 0.3 em back from its own.
  EXPECT_NEAR(rl.baseline, row.baseline + 192 - 0.3 * rl.size, 1e-6);
  EXPECT_EQ(rl.extent, row.extent);
  // vertical-lr: the over side faces the block end, so the letter's alphabetic baseline (its under point) is on the first
  // line's, 192 toward the block start from that line's central baseline.
  frame.writing_mode = GLAYINLINE_WRITING_VERTICAL_LR;
  ASSERT_EQ(glayinline_initial_letter_box_framed(&frame, &body, &body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch,
                first, 3, 0, &lr, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(lr.size, row.size, 1e-9);
  EXPECT_NEAR(lr.baseline - 0.3 * lr.size, first - 192, 1e-6);
  double over = 0, under = 0;
  ASSERT_EQ(glayinline_initial_letter_alignment_points_framed(&frame, &body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC,
                pitch, first, 3, &over, &under, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(over, first - 192, 1e-9) << "the first line's alphabetic baseline, on its block-start side";
  double row_over = 0, row_under = 0;
  ASSERT_EQ(glayinline_initial_letter_alignment_points(&body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch, first, 3,
                &row_over, &row_under, nullptr), GLAYINLINE_OK);
  const double cap = first - row_over;   // the body's cap height
  EXPECT_NEAR(under, first + 2 * pitch + cap - 192, 1e-9) << "the third line's cap height, on its block-end side";
  // sideways-rl is a row's lines turned: alphabetic baselines, over toward the block start, as in a row.
  frame.writing_mode = GLAYINLINE_WRITING_SIDEWAYS_RL;
  ASSERT_EQ(glayinline_initial_letter_box_framed(&frame, &body, &body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch,
                first, 3, 0, &sideways, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(sideways.baseline, row.baseline);
  frame.writing_mode = static_cast<GLAYINLINE_WritingMode>(GLAYINLINE_WRITING_SIDEWAYS_LR + 1);
  EXPECT_EQ(glayinline_initial_letter_box_framed(&frame, &body, &body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch,
                first, 3, 0, &sideways, nullptr), GLAYINLINE_ERR_INVALID);
}

TEST(InitialLetter, AFaceWithAnotherCapHeightGetsAnotherSize) {
  Fixture other;
  Font font(latin());
  const GFNT_Face * a[1] = {font.face};
  const GFNT_Face * b[1] = {other.face};
  GLAYINLINE_TextStyle body{}, same{}, different{};
  body.faces = a;
  body.face_count = 1;
  body.size = kSize;
  same = body;
  different = body;
  different.faces = b;
  GLAYINLINE_InitialLetterBox x{}, y{};

  ASSERT_EQ(glayinline_initial_letter_box(&body, &same, 20, 15, 3, 0, &x, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_initial_letter_box(&body, &different, 20, 15, 3, 0, &y, nullptr), GLAYINLINE_OK);
  EXPECT_NE(x.size, y.size) << "the size is the target cap height over the letter's own";
}

TEST(InitialLetter, TheCapHeightIsTheFacesOwnFromItsOs2Table) {
  FileFont variable("variable-hvar.ttf");
  const GFNT_Os2 * os2 = nullptr;
  uint16_t upem = 0;
  ASSERT_EQ(gfnt_face_os2(variable.face, &os2, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_units_per_em(variable.face, &upem, nullptr), GFNT_OK);
  ASSERT_GT(os2->cap_height, 0);
  ASSERT_NE(os2->cap_height, os2->x_height) << "the cap height must differ from the x-height for this to say anything";
  const GFNT_Face * faces[1] = {variable.face};
  GLAYINLINE_TextStyle style{};
  style.faces = faces;
  style.face_count = 1;
  style.size = kSize;
  GLAYINLINE_InitialLetterBox box{};

  ASSERT_EQ(glayinline_initial_letter_box(&style, &style, 20, 15, 3, 0, &box, nullptr), GLAYINLINE_OK);
  const double cap = static_cast<double>(os2->cap_height) / upem;
  EXPECT_NEAR(box.size, kSize + 2 * 20 / cap, 1e-9);
}

/** Two lines "A" and "B" in the test face, the line height a length of @p lh_size sizes (0 for `normal`); the first line's
 *  span is set at @p second_size when it is not 0. */
struct TrimPara {
  Font font;
  const GFNT_Face * faces[1];
  GLAYINLINE_TextSpan span{};
  std::unique_ptr<Para> para;
  explicit TrimPara(double lh_size, double second_size = 0) : font(latin()) {
    faces[0] = font.face;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    if (lh_size > 0) {
      span.style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
      span.style.line_height.value = lh_size * kSize;
    }
    std::vector<GLAYINLINE_TextSpan> spans;
    GLAYINLINE_TextSpan a = span, b = span;
    a.length = 2;   // "A\n"
    b.length = 1;
    if (second_size > 0) a.style.size = second_size;
    spans = {a, b};
    para = std::make_unique<Para>("A\nB", spans);
    EXPECT_EQ(para->created, GLAYINLINE_OK);
    EXPECT_EQ(para->lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  }
  GLAYINLINE_Result trim(GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, double * s, double * e) {
    return glayinline_text_box_trim(&para->layout, &span.style, over, under, s, e, nullptr);
  }
};

TEST(TextBoxTrim, TheTextEdgesTrimTheHalfLeadingAndTheCapAndExEdgesMoreOnTheOverSide) {
  // The test face ascends 0.8 em and descends 0.2, has no OS/2 (the x-height is half an em, the cap height the ascent).
  // Chromium 156 on a 20px monospace face of ascent 19 and descent 5, line height 40: text/text trim 8 = the half-leading
  // (40 - 24) / 2, cap/alphabetic 13 = 8 + (19 - 14) and 13 = 8 + 5, ex/alphabetic 16 = 8 + (19 - 11).
  TrimPara p(2);
  double s = 77, e = 77;
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(s, 0.5 * kSize, 1e-9);
  EXPECT_NEAR(e, 0.5 * kSize, 1e-9);
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_AUTO, GLAYINLINE_TEXT_EDGE_AUTO, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(s, 0.5 * kSize, 1e-9) << "auto is text";
  EXPECT_NEAR(e, 0.5 * kSize, 1e-9);
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_ALPHABETIC, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(e, 0.7 * kSize, 1e-9) << "the baseline, the descent below the text edge";
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_EX, GLAYINLINE_TEXT_EDGE_TEXT, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(s, 0.8 * kSize, 1e-9) << "the half-leading and the ascent less the x-height";
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_CAP, GLAYINLINE_TEXT_EDGE_TEXT, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(s, 0.5 * kSize, 1e-9) << "no OS/2, so the cap height is the ascent";
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_LEADING, GLAYINLINE_TEXT_EDGE_LEADING, &s, &e), GLAYINLINE_OK);
  EXPECT_EQ(s, 0);
  EXPECT_EQ(e, 0) << "the line box's own edges";
}

TEST(TextBoxTrim, ANormalLineHeightLeavesNothingForTheTextEdges) {
  TrimPara p(0);
  double s = 77, e = 77;
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(s, 0, 1e-9);
  EXPECT_NEAR(e, 0, 1e-9);
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_EX, GLAYINLINE_TEXT_EDGE_ALPHABETIC, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(s, 0.3 * kSize, 1e-9) << "Chromium: lh normal, ex trims the ascent less the x-height (19 - 11 = 8 of 20px, here 0.3 em)";
  EXPECT_NEAR(e, 0.2 * kSize, 1e-9);
}

TEST(TextBoxTrim, ALineHeightBelowTheFontsOwnTrimsANegativeAmount) {
  // Chromium 156: line height 20px on that face (content area 24), text/text: -2 = (20 - 24) / 2. Here the content area
  // is one em and the line height 0.4 em: the half-leading is -0.3 em, which is three whole pixels at this size.
  TrimPara p(0.4);
  double s = 77, e = 77;
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(s, -0.3 * kSize, 1e-9);
  EXPECT_NEAR(e, -0.3 * kSize, 1e-9);
}

TEST(TextBoxTrim, TallerContentOnTheLineTrimsMoreAsInTheBrowsers) {
  // Chromium 156: a 40px span on a 20px first line (line height 40px) makes the first line box 7px taller above its
  // baseline (34 above it, where the 20px root has 27) and the start trim 15 where it was 8; the end trim is unchanged.
  // Here the span is twice the size: 0.8 * 2 em above the baseline against the root's 0.5 + 0.8, which is 0.3 em more.
  TrimPara plain(2), tall(2, 2 * kSize);
  double ps, pe, ts, te;
  ASSERT_EQ(plain.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &ps, &pe), GLAYINLINE_OK);
  ASSERT_EQ(tall.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &ts, &te), GLAYINLINE_OK);
  EXPECT_NEAR(ts - ps, 0.3 * kSize, 1e-9);
  EXPECT_NEAR(te, pe, 1e-9);
  EXPECT_NEAR(ts, (tall.para->layout.lines[0].baseline - tall.para->layout.lines[0].box.y) - 0.8 * kSize, 1e-9);
}

TEST(TextBoxTrim, AFlowsLinesAreMeasuredFromTheirOwnBoxesNotFromTheTop) {
  // The trims do not depend on where the first line box is: a flow that starts 640 down gives what one at the top does.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 3;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
  span.style.line_height.value = 2 * kSize;
  Para para("A B", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  double start[2] = {0, 0}, end[2] = {0, 0};
  const double tops[2] = {0, 640};
  for (int k = 0; k < 2; ++k) {
    Room room;
    room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 100 * kLetter}}; };
    GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
    o.block_limit = 100000;
    o.top = tops[k];
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
    ASSERT_GE(layout.line_count, 1u);
    EXPECT_NEAR(layout.lines[0].box.y, tops[k], 1e-9) << "the line box is where the flow put it";
    ASSERT_EQ(glayinline_text_box_trim(&layout, &span.style, GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT,
                                       &start[k], &end[k], nullptr), GLAYINLINE_OK);
    glayinline_layout_free(&layout);
  }
  EXPECT_NEAR(start[0], 0.5 * kSize, 1e-9);
  EXPECT_NEAR(start[1], start[0], 1e-9);
  EXPECT_NEAR(end[1], end[0], 1e-9);
}

TEST(TextBoxTrim, AnEdgeThatSideCannotHaveOrASceneItCannotDoIsRefused) {
  TrimPara p(2);
  double s = 7, e = 8;
  const GLAYINLINE_TextEdge text = GLAYINLINE_TEXT_EDGE_TEXT;
  EXPECT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_ALPHABETIC, text, &s, &e), GLAYINLINE_ERR_INVALID) << "over: not alphabetic";
  EXPECT_EQ(p.trim(text, GLAYINLINE_TEXT_EDGE_CAP, &s, &e), GLAYINLINE_ERR_INVALID) << "under: not cap";
  EXPECT_EQ(p.trim(text, GLAYINLINE_TEXT_EDGE_EX, &s, &e), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(p.trim(static_cast<GLAYINLINE_TextEdge>(99), text, &s, &e), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(p.trim(text, static_cast<GLAYINLINE_TextEdge>(99), &s, &e), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_text_box_trim(nullptr, &p.span.style, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_text_box_trim(&p.para->layout, nullptr, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_text_box_trim(&p.para->layout, &p.span.style, text, text, nullptr, &e, nullptr),
            GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_text_box_trim(&p.para->layout, &p.span.style, text, text, &s, nullptr, nullptr),
            GLAYINLINE_ERR_INVALID);
  GLAYINLINE_TextStyle no_face = p.span.style;
  no_face.face_count = 0;
  EXPECT_EQ(glayinline_text_box_trim(&p.para->layout, &no_face, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID);
  GLAYINLINE_TextStyle no_size = p.span.style;
  no_size.size = 0;
  EXPECT_EQ(glayinline_text_box_trim(&p.para->layout, &no_size, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID);
  GLAYINLINE_TextStyle adjusted = p.span.style;
  adjusted.size_adjust = {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0, false};
  EXPECT_EQ(glayinline_text_box_trim(&p.para->layout, &adjusted, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID)
      << "font-size-adjust: 0 sets the text at size 0";
  GLAYINLINE_Layout empty{};
  EXPECT_EQ(glayinline_text_box_trim(&empty, &p.span.style, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID);
  GLAYINLINE_Layout no_lines = p.para->layout;
  no_lines.line_count = 0;
  EXPECT_EQ(glayinline_text_box_trim(&no_lines, &p.span.style, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID);
  GLAYINLINE_Layout no_array = p.para->layout;
  no_array.lines = nullptr;
  EXPECT_EQ(glayinline_text_box_trim(&no_array, &p.span.style, text, text, &s, &e, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(s, 7);
  EXPECT_EQ(e, 8) << "a refusal writes nothing";
}

TEST(TextBoxTrim, TheCapEdgeIsTheFacesOwnCapHeight) {
  FileFont variable("variable-hvar.ttf");
  const GFNT_Os2 * os2 = nullptr;
  uint16_t upem = 0;
  ASSERT_EQ(gfnt_face_os2(variable.face, &os2, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_units_per_em(variable.face, &upem, nullptr), GFNT_OK);
  ASSERT_NE(os2->cap_height, os2->x_height);
  const GFNT_Face * faces[1] = {variable.face};
  GLAYINLINE_TextSpan span{};
  span.length = 1;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
  span.style.line_height.value = 3 * kSize;
  Para para("B", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  double text_start = 0, cap_start = 0, ex_start = 0, e = 0;
  ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT,
                                     &text_start, &e, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_CAP, GLAYINLINE_TEXT_EDGE_TEXT,
                                     &cap_start, &e, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_EX, GLAYINLINE_TEXT_EDGE_TEXT,
                                     &ex_start, &e, nullptr), GLAYINLINE_OK);
  // The text edge is the ascent above the baseline; the cap edge is the cap height; the ex edge the x-height.
  const GFNT_Face * one = variable.face;
  GFNT_LineMetrics m{};
  ASSERT_EQ(gfnt_face_line_metrics(one, GFNT_LINE_METRICS_FONT, nullptr, &m, nullptr), GFNT_OK);
  const double ascent = static_cast<double>(m.ascent) * kSize / upem;
  EXPECT_NEAR(cap_start - text_start, ascent - static_cast<double>(os2->cap_height) * kSize / upem, 1e-9);
  EXPECT_NEAR(ex_start - text_start, ascent - static_cast<double>(os2->x_height) * kSize / upem, 1e-9);
  double auto_start = 0;
  ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_AUTO, GLAYINLINE_TEXT_EDGE_AUTO,
                                     &auto_start, &e, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(auto_start, text_start, 1e-9) << "auto is the text edge, not the cap";
  EXPECT_NE(cap_start, text_start);
}

TEST(TextBoxTrim, TheEdgesAreReadAtTheRootsLocationInAVariableFace) {
  FileFont variable("variable-hvar.ttf");
  GFNT_F16Dot16 user[2] = {900 << 16, 100 << 16};
  GFNT_F2Dot14 normal[2] = {0, 0};
  ASSERT_EQ(gfnt_face_normalize(variable.face, user, 2, normal, 2, nullptr), GFNT_OK);
  const GFNT_Variation heavy{normal, 2, GFNT_DELTA_ROUND_HALF_UP};
  uint16_t upem = 0;
  ASSERT_EQ(gfnt_face_units_per_em(variable.face, &upem, nullptr), GFNT_OK);
  int32_t x_default = 0, x_heavy = 0;
  ASSERT_EQ(gfnt_face_mvar_value(variable.face, GFNT_TAG('x', 'h', 'g', 't'), 520, nullptr, &x_default, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_face_mvar_value(variable.face, GFNT_TAG('x', 'h', 'g', 't'), 520, &heavy, &x_heavy, nullptr), GFNT_OK);
  ASSERT_NE(x_default, x_heavy) << "the weight must move the x-height for this to say anything";
  const GFNT_Face * faces[1] = {variable.face};
  double ex_start[3] = {0, 0, 0}, text_start[3] = {0, 0, 0}, e = 0;
  const GFNT_Variation * at[3] = {nullptr, &heavy, nullptr};
  const GFNT_Variation * per_face[1] = {&heavy};
  for (int k = 0; k < 3; ++k) {
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.variation = at[k];
    if (k == 2) span.style.face_variations = per_face;   // the face's own location, as the first face of a list has it
    span.style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
    span.style.line_height.value = 3 * kSize;
    Para para("B", {span});
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_EX, GLAYINLINE_TEXT_EDGE_TEXT,
                                       &ex_start[k], &e, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT,
                                       &text_start[k], &e, nullptr), GLAYINLINE_OK);
    GFNT_LineMetrics m{};
    ASSERT_EQ(gfnt_face_line_metrics(variable.face, GFNT_LINE_METRICS_FONT, k == 2 ? &heavy : at[k], &m, nullptr), GFNT_OK);
    const double ascent = static_cast<double>(m.ascent) * kSize / upem;
    const double x_height = static_cast<double>(k ? x_heavy : x_default) * kSize / upem;
    EXPECT_NEAR(ex_start[k] - text_start[k], ascent - x_height, 1e-9) << (k ? "heavy" : "default") << k;
  }
  EXPECT_NE(ex_start[0] - text_start[0], ex_start[1] - text_start[1]);
  EXPECT_NEAR(ex_start[2], ex_start[1], 1e-9) << "a per-face location is the same as the style's";
}

TEST(InitialLetter, WhatItCannotGiveItRefuses) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle body{};
  body.faces = faces;
  body.face_count = 1;
  body.size = kSize;
  GLAYINLINE_TextStyle none = body;
  none.face_count = 0;
  GLAYINLINE_TextStyle nosize = body;
  nosize.size = 0;
  GLAYINLINE_InitialLetterBox out{};
  GLAYINLINE_InitialLetterBox kept{7, 8, 9};
  const double nan = std::numeric_limits<double>::quiet_NaN();

  auto call = [&](const GLAYINLINE_TextStyle * b, const GLAYINLINE_TextStyle * l, double pitch, double base, size_t lines,
                  size_t sink) {
    out = kept;
    return glayinline_initial_letter_box(b, l, pitch, base, lines, sink, &out, nullptr);
  };
  EXPECT_EQ(call(&body, &body, 20, 15, 3, 0), GLAYINLINE_OK);
  EXPECT_EQ(call(nullptr, &body, 20, 15, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(call(&body, nullptr, 20, 15, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(call(&body, &body, 0, 15, 3, 0), GLAYINLINE_ERR_INVALID) << "no pitch";
  EXPECT_EQ(call(&body, &body, nan, 15, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(call(&body, &body, 20, -1, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(call(&body, &body, 20, nan, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(call(&body, &body, 20, 15, 0, 0), GLAYINLINE_ERR_INVALID) << "no lines";
  EXPECT_EQ(call(&none, &body, 20, 15, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(call(&body, &none, 20, 15, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(call(&nosize, &body, 20, 15, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_initial_letter_box(&body, &body, 20, 15, 3, 0, nullptr, nullptr), GLAYINLINE_ERR_INVALID);
  // A refusal writes nothing.
  EXPECT_EQ(call(&body, &body, 0, 15, 3, 0), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(out.size, 7);
  EXPECT_EQ(out.baseline, 8);
  EXPECT_EQ(out.extent, 9);
}

TEST(LayoutBoxes, StoppingWithNoRoomAtAllGivesNoLinesAndSaysWhereTheTextIs) {
  Font font(latin());
  Para para("ABC", {font.face});
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{}; };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 3000;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(layout.line_count, 0u);
  EXPECT_EQ(layout.next_byte, 0u);
  EXPECT_FALSE(layout.stopped_by_budget) << "the shape ended; the budget did not";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, TheSearchFindsTheLowestPositionWithRoomWithoutAnyHint) {
  Font font(latin());
  Para para("ABC", {font.face});
  Room room;
  // Nothing until y = 4000, then room; no hints.
  room.answer = [](double top, double, double *) {
    return top >= 4000 ? std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 100000;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 1u);
  EXPECT_NEAR(layout.lines[0].box.y, 4000, 64.0 / 8) << "the lowest, to a fraction of a step";
  EXPECT_GE(layout.lines[0].box.y, 4000 - 1e-9);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, AHintLetsTheSearchJumpToTheNextPositionAndAskFarLessOften) {
  Font font(latin());
  Para para("ABC", {font.face});
  Room hinted, blind;
  auto room_at = [](double top) {
    return top >= 400000 ? std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  hinted.answer = [&](double top, double, double * next) {
    *next = top < 400000 ? 400000 : top;
    return room_at(top);
  };
  blind.answer = [&](double top, double, double *) { return room_at(top); };
  GLAYINLINE_FlowOptions a = flow_of(hinted, GLAYINLINE_FLOW_STOP), b = flow_of(blind, GLAYINLINE_FLOW_STOP);
  a.block_limit = b.block_limit = 1e7;
  GLAYINLINE_Layout la{}, lb{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &a, &la, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &b, &lb, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(la.line_count, 1u);
  ASSERT_EQ(lb.line_count, 1u);
  EXPECT_EQ(la.lines[0].box.y, 400000);
  EXPECT_NEAR(lb.lines[0].box.y, 400000, 1.0);
  EXPECT_LT(hinted.calls, 10u);
  EXPECT_GT(blind.calls, 100u) << "a quarter of a line at a time";
  glayinline_layout_free(&la);
  glayinline_layout_free(&lb);
}

TEST(LayoutBoxes, AHintThatLiesCostsTimeAtMostAndNeverLoopsOrFails) {
  Font font(latin());
  Para para("ABC", {font.face});
  for (double lie : std::vector<double>{0.0, -5.0, (double)NAN, (double)INFINITY, 1e300, 1e6}) {
    Room room;
    room.answer = [lie](double top, double, double * next) {
      *next = lie;   // never greater than top, not a number, or past any range
      return top >= 2000 ? std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
    };
    GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
    o.block_limit = 50000;
    GLAYINLINE_Layout layout{};

    ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK) << lie;
    ASSERT_EQ(layout.line_count, 1u) << lie;
    EXPECT_NEAR(layout.lines[0].box.y, 2000, 1.0) << lie;
    glayinline_layout_free(&layout);
  }
}

TEST(LayoutBoxes, ABoxThatHasRoomOnlyAtNoHeightIsNoRoomAndTheLayoutEnds) {
  Font font(latin());
  Para para("ABC", {font.face});
  Room room;
  // Room for a box of no height, none for a box as tall as a line: the answer never settles on a line.
  room.answer = [](double, double height, double *) {
    return height > 0 ? std::vector<GLAYINLINE_Segment>{} : std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 5000;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(layout.line_count, 0u);
  EXPECT_FALSE(layout.stopped_by_budget);
  EXPECT_LT(room.calls, 2000u) << "it is searched down to the limit once, not asked until the budget is spent";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, AHintFoundMidSearchIsFollowedWithoutBisecting) {
  Font font(latin());
  Para para("ABC", {font.face});
  Room room;
  // No hint at the top; from y = 1000 on the callback says nothing changes until 400000.
  room.answer = [](double top, double, double * next) {
    if (top >= 1000 && top < 400000) *next = 400000;
    return top >= 400000 ? std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 1e7;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 1u);
  EXPECT_EQ(layout.lines[0].box.y, 400000) << "exactly, as the hint says nothing is between";
  EXPECT_LT(room.calls, 30u) << "no bisections after the jump";
  glayinline_layout_free(&layout);
}

static GLAYINLINE_Result over_capacity(void *, double, double, GLAYINLINE_Segment * segments, size_t capacity,
    size_t * count, double *) {
  for (size_t i = 0; i < capacity; ++i) segments[i] = {i * 1000.0, 500.0};
  *count = capacity + 1;   // says it has one more than it was given room for, which it does not return
  return GLAYINLINE_OK;
}

TEST(LayoutBoxes, ACallbackThatCountsMoreSegmentsThanItWasGivenRoomForIsALimitError) {
  Font font(latin());
  Para para("ABC", {font.face});
  GLAYINLINE_FlowOptions o{};
  o.boxes = over_capacity;
  o.max_segments = 3;
  GLAYINLINE_Layout layout{};

  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_LIMIT);
}

TEST(LayoutBoxes, ATallShapeWithShortTextDoesNotRunOutOfBudget) {
  Font font(latin());
  Para para("A", {font.face});
  Room room;
  room.answer = [](double top, double, double *) {
    return top >= 6.4e6 ? std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 1e7;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(layout.line_count, 1u);
  EXPECT_FALSE(layout.stopped_by_budget);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxes, ASpentBudgetIsAFlaggedStopWhenStoppingAndALimitErrorWhenMakingProgress) {
  Font font(latin());
  Para para("ABC", {font.face});
  Room room;
  room.answer = [](double top, double, double *) {
    return top >= 400000 ? std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 1e7;
  o.max_queries = 20;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  EXPECT_TRUE(layout.stopped_by_budget);
  EXPECT_EQ(layout.line_count, 0u);
  EXPECT_EQ(layout.next_byte, 0u);
  EXPECT_LE(room.calls, 21u);
  glayinline_layout_free(&layout);
  // Making progress, the same budget on a box that never gives the same answer twice is an error.
  Room flicker;
  size_t asked = 0;
  flicker.answer = [&asked](double, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, (++asked & 1) ? 3 * kLetter : 4 * kLetter}};
  };
  GLAYINLINE_FlowOptions p = flow_of(flicker);
  p.max_queries = 20;
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &p, &layout, nullptr), GLAYINLINE_ERR_LIMIT);
}

TEST(LayoutBoxes, TextIndentIsTheFirstLinesOnlyAndNotOfAResumedLayout) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions po{};
  po.text_indent = kLetter;
  Para para("ABC DEF", {font.face}, po);
  Room room;
  room.answer = [](double, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}, {6 * kLetter, 4 * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout layout{}, resumed{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].offset, kLetter) << "the first line is indented";
  EXPECT_EQ(layout.lines[1].offset, 6 * kLetter) << "the second segment is not";
  o.start_byte = 4;
  o.line_base = 1;   // the first call placed the line "ABC "
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &resumed, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(resumed.line_count, 1u);
  EXPECT_EQ(resumed.lines[0].offset, 0) << "a resumed layout is not the paragraph's first line";
  glayinline_layout_free(&layout);
  glayinline_layout_free(&resumed);
}

TEST(LayoutBoxes, BadOptionsAndBoxesAreRefusedNotAcceptedOrLooped) {
  Font font(latin());
  Para para("AB\xE2\x80\x8D" "C", {font.face});
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 4 * kLetter}}; };
  GLAYINLINE_Layout layout{};
  GLAYINLINE_FlowOptions o = flow_of(room);

  o.max_segments = GLAYINLINE_SEGMENTS_MAX + 1;
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID);
  o = flow_of(room);
  o.start_byte = 3;   // inside the zero-width joiner's bytes
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID);
  o = flow_of(room);
  o.top = NAN;
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID);
  o = flow_of(room);
  o.boxes = nullptr;
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID);
  // A callback with more segments than the capacity says so; the layout does not take a part of them.
  Room many;
  many.answer = [](double, double, double *) {
    std::vector<GLAYINLINE_Segment> v;
    for (int i = 0; i < 5; ++i) v.push_back({i * 1000.0, 500.0});
    return v;
  };
  o = flow_of(many);
  o.max_segments = 4;
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_LIMIT);
  o.max_segments = 5;
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  glayinline_layout_free(&layout);
  // Segments out of order, or with a negative width, are invalid.
  Room bad;
  bad.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{500, 100}, {0, 100}}; };
  o = flow_of(bad);
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID);
  bad.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, -1}}; };
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID);
}


// ---- the shape cross-section (glayinline_shape_*) ----

struct Poly {
  std::vector<double> points;
  std::vector<size_t> ends;
  bool even_odd = false;

  Poly & contour(const std::vector<std::pair<double, double>> & pts) {
    for (const auto & q : pts) {
      points.push_back(q.first);
      points.push_back(q.second);
    }
    ends.push_back(points.size() / 2);
    return *this;
  }
  Poly & rect(double x0, double y0, double x1, double y1, bool reverse = false) {
    std::vector<std::pair<double, double>> v = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    if (reverse) std::reverse(v.begin(), v.end());
    return contour(v);
  }
  GLAYINLINE_ShapeRegion region() const {
    return {points.data(), points.size() / 2, ends.data(), ends.size(), even_odd};
  }
};

static Poly circle(double cx, double cy, double r, int n) {
  Poly p;
  std::vector<std::pair<double, double>> v;
  for (int i = 0; i < n; ++i) {
    const double a = 6.283185307179586 * i / n;
    v.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
  }
  p.contour(v);
  return p;
}

/** The segments of a shape's line box [top, top + height). */
static std::vector<GLAYINLINE_Segment> shape_boxes(GLAYINLINE_Shape * shape, double top, double height,
    double * hint = nullptr, GLAYINLINE_Result * result = nullptr, size_t capacity = 256) {
  std::vector<GLAYINLINE_Segment> out(capacity);
  size_t count = 0;
  double next = top;
  const GLAYINLINE_Result r = glayinline_shape_boxes(shape, top, height, out.data(), capacity, &count, &next);

  if (result) *result = r;
  if (hint) *hint = next;
  out.resize(r == GLAYINLINE_OK ? count : 0);
  return out;
}

static GLAYINLINE_Shape * make_shape(const Poly & inside, const std::vector<Poly> & subtract = {}, double padding = 0,
    double margin = 0, GLAYINLINE_Result * result = nullptr) {
  GLAYINLINE_ShapeRegion in = inside.region();
  std::vector<GLAYINLINE_ShapeRegion> subs;
  for (const auto & q : subtract) subs.push_back(q.region());
  GLAYINLINE_ShapeOptions o{};
  GLAYINLINE_Shape * shape = nullptr;

  o.inside = &in;
  o.subtract = subs.data();
  o.subtract_count = subs.size();
  o.padding = padding;
  o.margin = margin;
  const GLAYINLINE_Result r = glayinline_shape_create(&o, &shape, nullptr);
  if (result) *result = r;
  return shape;
}

TEST(LayoutShape, ARectangleGivesItsWidthInsideAndNothingOutsideItsHeight) {
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 0, 1000, 1000));
  ASSERT_NE(shape, nullptr);
  auto in = shape_boxes(shape, 100, 50);
  ASSERT_EQ(in.size(), 1u);
  EXPECT_EQ(in[0].start, 0);
  EXPECT_EQ(in[0].width, 1000);
  EXPECT_TRUE(shape_boxes(shape, 980, 50).empty()) << "the box would run out of the bottom";
  EXPECT_TRUE(shape_boxes(shape, -60, 50).empty()) << "above it";
  EXPECT_EQ(shape_boxes(shape, 950, 50).size(), 1u) << "the box ends exactly at the bottom";
  double top = 0, bottom = 0;
  ASSERT_EQ(glayinline_shape_extent(shape, &top, &bottom), GLAYINLINE_OK);
  EXPECT_EQ(top, 0);
  EXPECT_EQ(bottom, 1000);
  glayinline_shape_free(shape);
}

TEST(LayoutShape, ABoxOfNoHeightOnAnEdgeOfTheShapeIsInsideItAsAnyHeightIs) {
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 100, 1000, 200));
  ASSERT_NE(shape, nullptr);
  for (const double y : {100.0, 150.0, 200.0}) {
    auto zero = shape_boxes(shape, y, 0);
    ASSERT_EQ(zero.size(), 1u) << "at " << y;
    EXPECT_EQ(zero[0].start, 0);
    EXPECT_EQ(zero[0].width, 1000);
  }
  EXPECT_TRUE(shape_boxes(shape, 99, 0).empty());
  EXPECT_TRUE(shape_boxes(shape, 201, 0).empty());
  EXPECT_EQ(shape_boxes(shape, 100, 20).size(), 1u) << "a box that starts on the top edge";
  EXPECT_EQ(shape_boxes(shape, 180, 20).size(), 1u) << "a box that ends on the bottom edge";
  glayinline_shape_free(shape);
}

TEST(LayoutShape, ABoxOfNoHeightOnTheEdgeOfASubtractedRegionIsClearOfIt) {
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 0, 1000, 1000), {Poly().rect(400, 300, 600, 500)});
  ASSERT_NE(shape, nullptr);
  for (const double y : {0.0, 1000.0, 300.0, 500.0}) {
    auto zero = shape_boxes(shape, y, 0);
    ASSERT_EQ(zero.size(), 1u) << "at " << y << ": the edge of the rectangle is not inside it";
    EXPECT_EQ(zero[0].width, 1000);
  }
  auto mid = shape_boxes(shape, 400, 0);
  ASSERT_EQ(mid.size(), 2u);
  EXPECT_EQ(mid[0].width, 400);
  EXPECT_EQ(mid[1].start, 600);
  EXPECT_EQ(shape_boxes(shape, 300, 10).size(), 2u) << "a box with height still meets the rectangle at its top edge";
  glayinline_shape_free(shape);
}

TEST(LayoutShape, ABoxOfNoHeightAcrossAnEvenOddHoleGivesDisjointIncreasingStretches) {
  // An outer 0..400 by 0..200 and an inner 100..300 by 50..150, even-odd: a ring.
  Poly ring;
  ring.even_odd = true;
  ring.rect(0, 0, 400, 200).rect(100, 50, 300, 150);
  GLAYINLINE_Shape * shape = make_shape(ring);
  ASSERT_NE(shape, nullptr);
  for (const double y : {50.0, 75.0, 100.0, 125.0, 150.0}) {
    for (const double h : {0.0, 1.0}) {
      const auto s = shape_boxes(shape, y, h);
      for (size_t i = 1; i < s.size(); ++i) {
        EXPECT_GE(s[i].start, s[i - 1].start + s[i - 1].width) << "at " << y << " height " << h;
      }
    }
  }
  const auto mid = shape_boxes(shape, 100, 0);
  ASSERT_EQ(mid.size(), 2u);
  EXPECT_EQ(mid[0].start, 0);
  EXPECT_EQ(mid[0].width, 100);
  EXPECT_EQ(mid[1].start, 300);
  EXPECT_EQ(mid[1].width, 100);
  // The same at height 1, and at the hole's edges a box of no height may sit above or below the hole.
  EXPECT_EQ(shape_boxes(shape, 100, 1).size(), 2u);
  EXPECT_EQ(shape_boxes(shape, 50, 0).size(), 1u);
  EXPECT_EQ(shape_boxes(shape, 150, 0).size(), 1u);
  glayinline_shape_free(shape);
}

TEST(LayoutShape, ABoxFarBeyondTheGridLiesOutsideEveryShapeAndNothingOverflows) {
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 0, 1000, 1000));
  GLAYINLINE_Result r;

  EXPECT_TRUE(shape_boxes(shape, 1e15, 10, nullptr, &r).empty());
  EXPECT_EQ(r, GLAYINLINE_OK);
  EXPECT_TRUE(shape_boxes(shape, -1e15, 1e15, nullptr, &r).empty());
  EXPECT_EQ(r, GLAYINLINE_OK);
  shape_boxes(shape, NAN, 10, nullptr, &r);
  EXPECT_EQ(r, GLAYINLINE_ERR_INVALID);
  shape_boxes(shape, 0, -1, nullptr, &r);
  EXPECT_EQ(r, GLAYINLINE_ERR_INVALID);
  glayinline_shape_free(shape);
}

TEST(LayoutShape, ABoxAboveTheShapeIsToldWhereItCouldFirstReachIt) {
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 1000, 1000, 2000));
  double hint = 0;
  EXPECT_TRUE(shape_boxes(shape, 0, 50, &hint).empty());
  EXPECT_EQ(hint, 950) << "no box that ends before 1000 can have room";
  EXPECT_TRUE(shape_boxes(shape, 960, 50, &hint).empty() == false || hint >= 960);
  shape_boxes(shape, 1200, 50, &hint);
  EXPECT_EQ(hint, 1200) << "inside the extent there is no hint";
  glayinline_shape_free(shape);
}

TEST(LayoutShape, HolesFollowTheFillRule) {
  // Two squares wound the same way: one solid under non-zero, a hole under even-odd. Wound the other way, a hole in both.
  for (int rule = 0; rule < 3; ++rule) {
    Poly p;
    p.even_odd = rule == 1;
    p.rect(0, 0, 1000, 1000).rect(300, 300, 700, 700, rule == 2);
    GLAYINLINE_Shape * shape = make_shape(p);
    auto mid = shape_boxes(shape, 400, 50);
    auto edge = shape_boxes(shape, 100, 50);

    ASSERT_EQ(edge.size(), 1u) << rule;
    EXPECT_EQ(edge[0].width, 1000) << rule;
    if (rule == 0) {
      ASSERT_EQ(mid.size(), 1u) << "non-zero: the inner square is inside the outer, not a hole";
      EXPECT_EQ(mid[0].width, 1000);
    }
    else {
      ASSERT_EQ(mid.size(), 2u) << (rule == 1 ? "even-odd" : "non-zero, wound the other way") << ": a hole";
      EXPECT_EQ(mid[0].start, 0);
      EXPECT_EQ(mid[0].width, 300);
      EXPECT_EQ(mid[1].start, 700);
      EXPECT_EQ(mid[1].width, 300);
    }
    glayinline_shape_free(shape);
  }
}

TEST(LayoutShape, PaddingInsetsTheInsideOnEverySide) {
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 0, 1000, 1000), {}, 100);
  EXPECT_TRUE(shape_boxes(shape, 50, 10).empty()) << "within 100 of the top";
  EXPECT_TRUE(shape_boxes(shape, 895, 10).empty()) << "within 100 of the bottom";
  auto in = shape_boxes(shape, 300, 10);
  ASSERT_EQ(in.size(), 1u);
  EXPECT_EQ(in[0].start, 100);
  EXPECT_EQ(in[0].width, 800);
  double top = 0, bottom = 0;
  ASSERT_EQ(glayinline_shape_extent(shape, &top, &bottom), GLAYINLINE_OK);
  EXPECT_EQ(top, 100);
  EXPECT_EQ(bottom, 900);
  glayinline_shape_free(shape);
}

TEST(LayoutShape, MarginOutsetsEachSubtractedRegion) {
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 0, 1000, 1000), {Poly().rect(400, 200, 600, 400)}, 0, 50);
  auto clear = shape_boxes(shape, 600, 50);
  auto beside = shape_boxes(shape, 250, 50);
  auto near = shape_boxes(shape, 160, 30);   // within the margin above the subtracted region: still blocked
  auto far = shape_boxes(shape, 100, 30);

  ASSERT_EQ(clear.size(), 1u);
  EXPECT_EQ(clear[0].width, 1000);
  ASSERT_EQ(beside.size(), 2u);
  EXPECT_EQ(beside[0].width, 350);
  EXPECT_EQ(beside[1].start, 650);
  EXPECT_EQ(near.size(), 2u) << "the margin reaches up to 150 and the box ends at 190";
  ASSERT_EQ(far.size(), 1u);
  EXPECT_EQ(far[0].width, 1000);
  glayinline_shape_free(shape);
}

TEST(LayoutShape, TheDiscsWidthIsRoundedUpSoAStretchIsLeftOutNeverAdded) {
  // The box [190, 200) is 90 below a subtracted rectangle that ends at 100, with a margin of 100: the disc round the
  // rectangle reaches it, and at the sampled height 87.5 below the rectangle's edge it is sqrt(100^2 - 87.5^2) = 48.4 wide
  // either side. The sampled height is 87.5 below the edge: sqrt(100^2 - 87.5^2) = 48.41, 3098.4 steps of 1/64, which
  // rounds up to 3099 (48.421875).
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 0, 1000, 1000), {Poly().rect(400, 0, 600, 100)}, 0, 100);
  auto seg = shape_boxes(shape, 190, 10);

  ASSERT_EQ(seg.size(), 2u);
  EXPECT_EQ(seg[0].start + seg[0].width, 400 - 48.421875);
  EXPECT_EQ(seg[1].start, 600 + 48.421875);
  glayinline_shape_free(shape);
}

TEST(LayoutShape, ManySubtractedRegionsEachTakeTheirStretch) {
  std::vector<Poly> subtract;
  for (int i = 0; i < 300; ++i) subtract.push_back(Poly().rect(10.0 + 20 * i, 100, 20.0 + 20 * i, 200));
  GLAYINLINE_Shape * shape = make_shape(Poly().rect(0, 0, 7000, 1000), subtract);
  ASSERT_NE(shape, nullptr);
  EXPECT_EQ(shape_boxes(shape, 120, 20, nullptr, nullptr, 1000).size(), 301u) << "the gaps between 300 squares, and the two ends";
  EXPECT_EQ(shape_boxes(shape, 600, 20).size(), 1u);
  GLAYINLINE_Result r;
  shape_boxes(shape, 120, 20, nullptr, &r, 100);
  EXPECT_EQ(r, GLAYINLINE_ERR_LIMIT) << "more segments than the capacity is an error, not a part of them";
  glayinline_shape_free(shape);
}

TEST(LayoutShape, ACircleNarrowsToItsChordAtTheFarthestHeightOfTheBox) {
  // Polygon of 720 points, radius 1000. The grid is 1/64; a stretch edge may differ from the exact chord by
  // grid * (2 + s / 2), s the steepest dx/dy of its edge, plus the polygon's own sagitta (0.01).
  GLAYINLINE_Shape * shape = make_shape(circle(1000, 1000, 1000, 720));
  const double g = glayinline_shape_grid(shape);
  EXPECT_EQ(g, 1.0 / 64);
  struct Case { double top, height; } cases[] = {{990, 20}, {500, 100}, {10, 20}, {1700, 30}};
  for (const auto & c : cases) {
    auto seg = shape_boxes(shape, c.top, c.height);
    ASSERT_EQ(seg.size(), 1u) << c.top;
    double far = 0;
    for (double y : {c.top, c.top + c.height}) far = std::max(far, std::fabs(y - 1000));
    if (c.top < 1000 && c.top + c.height > 1000) far = std::max(far, 0.0);
    const double half = std::sqrt(1e6 - far * far);
    const double slope = far / half;
    const double tolerance = g * (2 + slope / 2) + 0.02;
    EXPECT_NEAR(seg[0].start, 1000 - half, tolerance) << c.top;
    EXPECT_NEAR(seg[0].start + seg[0].width, 1000 + half, tolerance) << c.top;
  }
  EXPECT_TRUE(shape_boxes(shape, 1995, 30).empty());
  glayinline_shape_free(shape);
}

TEST(LayoutShape, TheLimitsAndTheRefusals) {
  GLAYINLINE_Result r;
  // 65,536 points are held, one more is not.
  Poly ok = circle(0, 0, 1000, 65536), over = circle(0, 0, 1000, 65537);
  GLAYINLINE_Shape * shape = make_shape(ok, {}, 0, 0, &r);
  EXPECT_EQ(r, GLAYINLINE_OK);
  EXPECT_EQ(shape_boxes(shape, -10, 20).size(), 1u);
  glayinline_shape_free(shape);
  EXPECT_EQ(make_shape(over, {}, 0, 0, &r), nullptr);
  EXPECT_EQ(r, GLAYINLINE_ERR_LIMIT);
  // The count is of all the regions together.
  Poly half = circle(0, 0, 1000, 40000);
  EXPECT_EQ(make_shape(half, {half}, 0, 0, &r), nullptr);
  EXPECT_EQ(r, GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(make_shape(Poly().rect(0, 0, 1e16, 1e16), {}, 0, 0, &r), nullptr);
  EXPECT_EQ(r, GLAYINLINE_ERR_LIMIT) << "larger than the coarsest grid";
  EXPECT_EQ(make_shape(Poly().rect(0, 0, NAN, 10), {}, 0, 0, &r), nullptr);
  EXPECT_EQ(r, GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(make_shape(Poly().rect(0, 0, 10, 10), {}, -1, 0, &r), nullptr);
  EXPECT_EQ(r, GLAYINLINE_ERR_INVALID);
  GLAYINLINE_ShapeOptions none{};
  GLAYINLINE_Shape * made = nullptr;
  EXPECT_EQ(glayinline_shape_create(&none, &made, nullptr), GLAYINLINE_ERR_INVALID) << "no inside";
  // A contour of two points has no inside.
  Poly line;
  line.contour({{0, 0}, {10, 10}});
  shape = make_shape(line, {}, 0, 0, &r);
  ASSERT_NE(shape, nullptr);
  EXPECT_TRUE(shape_boxes(shape, 0, 5).empty());
  glayinline_shape_free(shape);
  // A shape that is far from the origin is held on a coarser grid, and says so.
  shape = make_shape(Poly().rect(0, 0, 1e7, 1e7), {}, 0, 0, &r);
  ASSERT_NE(shape, nullptr);
  EXPECT_GT(glayinline_shape_grid(shape), 1.0 / 64);
  glayinline_shape_free(shape);
}

TEST(LayoutShape, EveryAllocationThatFailsInCreateIsReportedAndLeaksNothing) {
  const Poly outer = Poly().rect(0, 0, 1000, 1000), hole = Poly().rect(100, 100, 200, 200);
  GLAYINLINE_ShapeRegion in = outer.region(), sub = hole.region();
  GLAYINLINE_ShapeOptions o{};
  o.inside = &in;
  o.subtract = &sub;
  o.subtract_count = 1;
  size_t requests = 0;
  {
    glayinlinetest::FailingAllocator counting(static_cast<size_t>(-1));
    GLAYINLINE_Shape * shape = nullptr;
    o.allocator = counting.get();
    ASSERT_EQ(glayinline_shape_create(&o, &shape, nullptr), GLAYINLINE_OK);
    requests = counting.requests();
    glayinline_shape_free(shape);
    EXPECT_EQ(counting.live(), 0u);
  }
  ASSERT_GT(requests, 1u);
  for (size_t fail = 0; fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Shape * shape = nullptr;
    o.allocator = failing.get();
    EXPECT_EQ(glayinline_shape_create(&o, &shape, nullptr), GLAYINLINE_ERR_OOM) << "request " << fail;
    EXPECT_EQ(shape, nullptr) << "request " << fail;
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

TEST(LayoutShape, EveryAllocationThatFailsIsRecordedInTheError) {
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const std::string text = "ABC DEF ABC DEF ABC DEF";
  GLAYINLINE_TextSpan span{};
  span.length = text.size();
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  /* An annotation, an inline object and a strut take allocation paths plain text does not. */
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 1;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style = span.style;
  ruby.text = "A";
  ruby.text_length = 1;
  const std::string with_object = "ABC \xEF\xBF\xBC DEF";
  GLAYINLINE_InlineObject object{};
  object.advance = object.ascent = 320;
  GLAYINLINE_TextSpan spans[3] = {span, span, span};
  spans[0].length = 4;
  spans[1].length = 3;
  spans[1].style.inline_object = &object;
  spans[2].length = 4;
  GLAYINLINE_ParagraphOptions rich{};
  rich.annotations = &ruby;
  rich.annotation_count = 1;
  rich.strut = true;
  // One box over the first span with an empty one inside it, and an empty one after.
  GLAYINLINE_InlineBox inline_boxes[3]{};
  for (GLAYINLINE_InlineBox & box : inline_boxes) {
    box.style = span.style;
    box.edge_start = 80;
  }
  inline_boxes[0].end = 4;
  inline_boxes[1].parent = 1;
  inline_boxes[1].start = inline_boxes[1].end = 4;
  inline_boxes[2].start = inline_boxes[2].end = 7;
  rich.boxes = inline_boxes;
  rich.box_count = 3;
  GLAYINLINE_Shape * shape = make_shape(circle(1800, 1800, 1800, 360));
  GLAYINLINE_FlowOptions flow{};
  double top = 0, bottom = 0;
  ASSERT_EQ(glayinline_shape_extent(shape, &top, &bottom), GLAYINLINE_OK);
  flow.boxes = glayinline_shape_boxes;
  flow.ctx = shape;
  flow.policy = GLAYINLINE_FLOW_STOP;
  flow.top = top;
  flow.block_limit = bottom;

  /* Create, lay out into one width, lay out into boxes: the first failure must be the one the error holds. */
  bool use_rich = false;
  auto run = [&](const GLAYINLINE_Allocator * allocator, GLAYINLINE_Error * error) {
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout plain{}, boxed{};
    GLAYINLINE_Result r = use_rich
        ? glayinlinetest::create_in_64ths(with_object.data(), with_object.size(), spans, 3, &rich, allocator, &p, error)
        : glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, nullptr, allocator, &p, error);
    if (r == GLAYINLINE_OK) r = glayinline_paragraph_layout(p, 1700, &plain, error);
    if (r == GLAYINLINE_OK) r = glayinline_paragraph_layout_boxes(p, &flow, &boxed, error);
    glayinline_layout_free(&boxed);
    glayinline_layout_free(&plain);
    glayinline_paragraph_free(p);
    return r;
  };
  for (bool rich_case : {false, true}) {
    use_rich = rich_case;
    SCOPED_TRACE(rich_case);
    size_t requests = 0;
    {
      glayinlinetest::FailingAllocator counting(static_cast<size_t>(-1));
      GLAYINLINE_Error error{};
      ASSERT_EQ(run(counting.get(), &error), GLAYINLINE_OK);
      EXPECT_EQ(error.result, GLAYINLINE_OK) << "success leaves the error alone";
      requests = counting.requests();
    }
    for (size_t fail = 0; fail < requests; ++fail) {
      glayinlinetest::FailingAllocator failing(fail);
      GLAYINLINE_Error error{};
      const GLAYINLINE_Result r = run(failing.get(), &error);
      if (r == GLAYINLINE_OK) continue;
      EXPECT_EQ(error.result, r) << "request " << fail;
      EXPECT_NE(error.message, nullptr) << "request " << fail;
      EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
    }
  }
  glayinline_shape_free(shape);
}

TEST(LayoutShape, TextFlowsIntoACircleAndStopsWhereItIsFull) {
  Font font(latin());
  const std::string text = "ABC DEF ABC DEF ABC DEF ABC DEF ABC DEF ABC DEF ABC DEF ABC DEF ABC DEF ABC DEF";
  Para para(text, {font.face});
  // A circle of radius 1800: lines are as wide as the chord at the line's farthest height.
  GLAYINLINE_Shape * shape = make_shape(circle(1800, 1800, 1800, 360));
  GLAYINLINE_FlowOptions o{};
  double top = 0, bottom = 0;
  ASSERT_EQ(glayinline_shape_extent(shape, &top, &bottom), GLAYINLINE_OK);
  o.boxes = glayinline_shape_boxes;
  o.ctx = shape;
  o.policy = GLAYINLINE_FLOW_STOP;
  o.top = top;
  o.block_limit = bottom;
  GLAYINLINE_Layout layout{};

  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(layout.line_count, 3u);
  EXPECT_FALSE(layout.stopped_by_budget);
  for (size_t i = 0; i < layout.line_count; ++i) {
    const GLAYINLINE_Line & line = layout.lines[i];
    const double y0 = line.box.y, y1 = line.box.y + line.box.height;
    const double far = std::max(std::fabs(y0 - 1800), std::fabs(y1 - 1800));
    const double half = far < 1800 ? std::sqrt(1800.0 * 1800 - far * far) : 0;

    EXPECT_LE(line.extent, 2 * half + 1) << "line " << i << " fits the chord";
    EXPECT_GE(line.offset, 1800 - half - 1) << "line " << i << " starts inside the circle";
  }
  EXPECT_LE(layout.lines[0].extent, layout.lines[layout.line_count / 2].extent) << "narrower at the top of the circle";
  glayinline_layout_free(&layout);
  glayinline_shape_free(shape);
}


// ---- inline box edges (InlineBox::edge_start, edge_end, clone)

namespace {

/** A box over bytes [start, end), set in @p span's style, with these inline edges. */
GLAYINLINE_InlineBox box_of(const GLAYINLINE_TextSpan & span, size_t parent, size_t start, size_t end,
    double edge_start = 0, double edge_end = 0, bool clone = false) {
  GLAYINLINE_InlineBox box{};
  box.parent = parent;
  box.start = start;
  box.end = end;
  box.style = span.style;
  /* A box opens no embedding unless a test gives it one: the span's own stays the span's. */
  box.style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_NORMAL;
  box.style.direction = GLAYINLINE_SPAN_DIRECTION_PARAGRAPH;
  box.edge_start = edge_start;
  box.edge_end = edge_end;
  box.clone = clone;
  return box;
}

/** @p options with these boxes, which the caller keeps until the paragraph is made. */
GLAYINLINE_ParagraphOptions boxed(const std::vector<GLAYINLINE_InlineBox> & boxes,
    GLAYINLINE_ParagraphOptions options = {}) {
  options.boxes = boxes.data();
  options.box_count = boxes.size();
  return options;
}

}  // namespace


TEST(LayoutEdges, ASpansEdgesSitOutsideItsRunAndCountInTheLine) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 2, 80, 40)};
  Para para("AB", {span}, boxed(boxes));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 1u);
  const GLAYINLINE_LineRun & run = line.runs[0];
  EXPECT_EQ(run.edge_before, 80);
  EXPECT_EQ(run.edge_after, 40);
  EXPECT_EQ(run.advance, 2 * kLetter) << "the run is the glyphs";
  EXPECT_EQ(run.pos, line.offset + 80) << "the start edge is before the first glyph";
  EXPECT_EQ(run.glyphs[0].pen_x, run.pos);
  EXPECT_EQ(line.extent, 2 * kLetter + 120);
}

TEST(LayoutEdges, BetweenTwoSpansTheEndEdgeComesBeforeTheStartEdge) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 1), b = plain_span(font, 1);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(a, 0, 0, 1, 0, 40), box_of(b, 0, 1, 2, 80)};
  Para para("AB", {a, b}, boxed(boxes));
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 2u);
  EXPECT_EQ(line.runs[0].edge_after, 40);
  EXPECT_EQ(line.runs[1].edge_before, 80);
  EXPECT_EQ(line.runs[1].pos, line.runs[0].pos + kLetter + 40 + 80);
  EXPECT_EQ(line.extent, 2 * kLetter + 120);
}

TEST(LayoutEdges, TheyCountInTheLineBreakingAndMeasures) {
  Font font(latin());
  GLAYINLINE_TextSpan first = plain_span(font, 3), second = plain_span(font, 2);
  Para plain("AB CD", {first, second});
  ASSERT_EQ(plain.lay(1500), GLAYINLINE_OK);
  EXPECT_EQ(plain.layout.line_count, 1u);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(second, 0, 3, 5, 80)};
  Para edged("AB CD", {first, second}, boxed(boxes));
  ASSERT_EQ(edged.lay(1500), GLAYINLINE_OK);
  ASSERT_EQ(edged.layout.line_count, 2u) << "1440 and 80 more do not fit in 1500";
  // The start edge goes with its text to the next line.
  const GLAYINLINE_Line & line = edged.layout.lines[1];
  ASSERT_EQ(line.run_count, 1u);
  EXPECT_EQ(line.runs[0].edge_before, 80);
  EXPECT_EQ(line.extent, 2 * kLetter + 80);
  double max = 0, min = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(edged.p, &max), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_min_content(edged.p, &min), GLAYINLINE_OK);
  EXPECT_EQ(max, 640 + 160 + 80 + 640);
  EXPECT_EQ(min, 80 + 640) << "CD with its start edge is the widest word";
}

TEST(LayoutEdges, AnEndEdgeAfterAHangingSpaceStaysAgainstTheText) {
  Font font(latin());
  GLAYINLINE_TextSpan first = plain_span(font, 3), second = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(first, 0, 0, 3, 0, 40)};
  Para para("AB CD", {first, second}, boxed(boxes));
  // Mid-line the edge follows the space: 640 + 160 + 40 + 640 = 1480.
  ASSERT_EQ(para.lay(1480), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  EXPECT_EQ(para.layout.lines[0].extent, 1480);
  // One short, the line breaks at the space, whose edge then sits against AB: 640 + 40 fits.
  ASSERT_EQ(para.lay(1479), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.extent, 2 * kLetter + 40);
  ASSERT_GE(line.run_count, 1u);
  EXPECT_EQ(line.runs[0].edge_after, 40);
  for (size_t i = 1; i < line.run_count; ++i) {
    EXPECT_TRUE(line.runs[i].hanging);
    EXPECT_EQ(line.runs[i].edge_after, 0) << "the hanging space has none: it moved to the text";
  }
}

TEST(LayoutEdges, AnEndEdgeAfterAHangingSpaceDoesNotCountInWhatFits) {
  Font font(latin());
  GLAYINLINE_TextSpan first = plain_span(font, 5), second = plain_span(font, 1);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(first, 0, 0, 5, 0, 40)};
  Para para("A BC D", {first, second}, boxed(boxes));
  // "A BC" is 1120 wide and fits in 1120; the span's end edge follows the space that hangs, so it hangs too and the line
  // is 40 wider than the room, as in Chromium 156 (measured: the edge after a collapsible trailing space is not counted
  // in whether the text fits, though one after text that a break follows is).
  ASSERT_EQ(para.lay(1120), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 5u) << "A BC and the space";
  EXPECT_EQ(para.layout.lines[0].extent, 1160);
  ASSERT_EQ(para.lay(1119), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].end, 2u) << "A BC does not fit";
}

TEST(LayoutEdges, AnEndEdgeAfterTextThatABreakFollowsCountsInWhatFits) {
  Font font(latin());
  GLAYINLINE_TextSpan first = plain_span(font, 4), second = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(first, 0, 0, 4, 0, 40)};
  Para para("A B-CD", {first, second}, boxed(boxes));
  // "A B-" is 1120 wide, and a break may follow the hyphen; with the edge, 40 more, it does not fit in 1140.
  ASSERT_EQ(para.lay(1140), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 2u) << "the line ends after the space, before B-";
  ASSERT_EQ(para.lay(1160), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].end, 4u) << "A B- and its edge fit in 1160";
}

TEST(LayoutEdges, AnEndEdgeThatHangsStillCountsInJustifyingTheLine) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  GLAYINLINE_TextSpan first = plain_span(font, 6), second = plain_span(font, 5);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(first, 0, 0, 6, 0, 40)};
  Para para("AB CD EF GH", {first, second}, boxed(boxes, o));
  // "AB CD" is 1440, its trailing space hangs and the span's 40 stay against the D: 1480 to fill 1500.
  ASSERT_EQ(para.lay(1500), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.end, 6u);
  EXPECT_TRUE(line.justified);
  EXPECT_NEAR(line.extent, 1500, 0.5);
}

TEST(LayoutEdges, AStartEdgeAtAForcedBreakOrAHangingSpaceStaysOnThatLine) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  // A box that begins with the forced break: its start edge is on the line the break ends, as in Chromium 154.
  GLAYINLINE_TextSpan first = plain_span(font, 1), second = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> at_break = {box_of(second, 0, 1, 3, 80)};
  Para mid("A\nB", {first, second}, boxed(at_break, o));
  ASSERT_EQ(mid.created, GLAYINLINE_OK);
  ASSERT_EQ(mid.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(mid.layout.line_count, 2u);
  EXPECT_EQ(mid.layout.lines[0].extent, kLetter + 80);
  ASSERT_EQ(mid.layout.lines[0].run_count, 2u);   // the start edge is the break's, not the text's before it
  EXPECT_EQ(mid.layout.lines[0].runs[0].edge_after, 0);
  EXPECT_EQ(mid.layout.lines[0].runs[1].edge_before, 80);
  EXPECT_EQ(mid.layout.lines[1].extent, kLetter);
  // The same with nothing before the break on its line.
  GLAYINLINE_TextSpan alone = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> leading = {box_of(alone, 0, 0, 2, 80)};
  Para lead("\nB", {alone}, boxed(leading, o));
  ASSERT_EQ(lead.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(lead.layout.line_count, 2u);
  EXPECT_EQ(lead.layout.lines[0].extent, 80);
  EXPECT_EQ(lead.layout.lines[1].extent, kLetter);
  // And a box that begins with the space a line wraps at.
  GLAYINLINE_TextSpan word = plain_span(font, 2), rest = plain_span(font, 3);
  const std::vector<GLAYINLINE_InlineBox> at_space = {box_of(rest, 0, 2, 5, 80)};
  Para wrapped("AB CD", {word, rest}, boxed(at_space));
  ASSERT_EQ(wrapped.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(wrapped.layout.line_count, 2u);
  EXPECT_EQ(wrapped.layout.lines[0].extent, 2 * kLetter + 80);
  EXPECT_EQ(wrapped.layout.lines[1].extent, 2 * kLetter);
}

TEST(LayoutBidi, AForcedBreakEndsTheBidirectionalParagraph) {
  Font font(latin_and_hebrew());
  GLAYINLINE_InlineObject object{};
  object.advance = 100;
  object.ascent = 640;
  object.descent = 128;
  GLAYINLINE_TextSpan word = plain_span(font, 2), box = plain_span(font, 3), rest = plain_span(font, 2);
  box.style.inline_object = &object;
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  // An object between left-to-right text and the break takes the paragraph's direction, so it is to the left
  // of the text, as in Chromium 154, whatever the next line holds.
  Para para("AB\xEF\xBF\xBC\nC", {word, box, rest}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  double text_at = -1, box_at = -1;
  for (size_t i = 0; i < line.run_count; i++) {
    if (line.runs[i].start == 0) text_at = line.runs[i].pos;
    if (line.runs[i].start == 2) {
      box_at = line.runs[i].pos;
      EXPECT_EQ(line.runs[i].level, 1);
    }
  }
  EXPECT_NEAR(text_at, 1000 - 2 * kLetter, 0.5);
  EXPECT_NEAR(box_at, 1000 - 2 * kLetter - 100, 0.5);
}

TEST(LayoutEdges, ARightToLeftBoxHasItsStartEdgeOnTheRight) {
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_AUTO;
  GLAYINLINE_TextSpan span = plain_span(font, 4);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 4, 80, 40)};
  boxes[0].direction = GFNT_BIDI_RTL;
  Para para("\xD7\x90\xD7\x91", {span}, boxed(boxes, o));   // alef bet
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 1u);
  const GLAYINLINE_LineRun & run = line.runs[0];
  EXPECT_EQ(run.level, 1);
  EXPECT_EQ(run.edge_before, 40) << "the end edge is on the left";
  EXPECT_EQ(run.edge_after, 80) << "the start edge is on the right";
  EXPECT_EQ(line.extent, 2 * kLetter + 120);
  EXPECT_EQ(run.pos + run.advance + run.edge_after, 1000) << "the right edge of the paragraph";
  // The box's direction decides, not the way its text reads: left-to-right, its start edge is on the left.
  boxes[0].direction = GFNT_BIDI_LTR;
  Para other("\xD7\x90\xD7\x91", {span}, boxed(boxes, o));
  ASSERT_EQ(other.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(other.layout.lines[0].runs[0].edge_before, 80);
  EXPECT_EQ(other.layout.lines[0].runs[0].edge_after, 40);
  // AUTO is the paragraph's, here right-to-left.
  boxes[0].direction = GFNT_BIDI_AUTO;
  Para inherited("\xD7\x90\xD7\x91", {span}, boxed(boxes, o));
  ASSERT_EQ(inherited.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(inherited.layout.lines[0].runs[0].edge_after, 80);
}

TEST(LayoutEdges, ABoxOfTheOtherDirectionStartsOnTheRightOfItsFirstLine) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 5);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 5, 80, 40)};
  boxes[0].direction = GFNT_BIDI_RTL;
  Para para("AB CD", {span}, boxed(boxes));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(300), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].runs[0].edge_before, 0);
  EXPECT_EQ(para.layout.lines[0].runs[0].edge_after, 80) << "as both browsers have it";
  EXPECT_EQ(para.layout.lines[1].runs[0].edge_before, 40);
  EXPECT_EQ(para.layout.lines[1].runs[0].edge_after, 0);
  boxes[0].direction = static_cast<GFNT_BidiDirection>(3);
  EXPECT_EQ(Para("AB CD", {span}, boxed(boxes)).created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutEdges, ABoxSplitByReorderingHasItsEdgesOutsideItsOutermostPieces) {
  Font font(latin_and_hebrew());
  const std::string inside = "B \xD7\x90\xD7\x91", outside = " \xD7\x92\xD7\x93";
  GLAYINLINE_TextSpan a = plain_span(font, inside.size()), b = plain_span(font, outside.size());
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(a, 0, 0, inside.size(), 80, 40)};
  Para para(inside + outside, {a, b}, boxed(boxes));   // drawn "B " + the outer Hebrew + the box's Hebrew
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_GE(line.run_count, 3u);
  EXPECT_EQ(line.runs[0].start, 0u);
  EXPECT_EQ(line.runs[0].edge_before, 80);
  EXPECT_EQ(line.runs[line.run_count - 1].start, 2u) << "the box's Hebrew is furthest right";
  EXPECT_EQ(line.runs[line.run_count - 1].edge_after, 40);
  double between = 0;
  for (size_t i = 0; i < line.run_count; i++) between += line.runs[i].edge_before + line.runs[i].edge_after;
  EXPECT_EQ(between, 120) << "and nowhere between the pieces";
}

TEST(LayoutEdges, AJustifiedLineIsStillAsWideAsTheRoom) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  GLAYINLINE_TextSpan first = plain_span(font, 3), second = plain_span(font, 8);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(second, 0, 3, 11, 80, 40)};
  Para para("AB CD EF GH", {first, second}, boxed(boxes, o));
  ASSERT_EQ(para.lay(1900), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_TRUE(line.justified);
  EXPECT_NEAR(line.extent, 1900, 0.5);
  size_t k = line.run_count;
  while (k > 1 && line.runs[k - 1].hanging) --k;
  const GLAYINLINE_LineRun & last = line.runs[k - 1];
  EXPECT_NEAR(last.pos + last.advance + last.edge_after, line.offset + 1900, 0.5);
}

TEST(LayoutEdges, ATabGoesToItsStopFromAfterTheStartEdge) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.tab_width = 800;
  GLAYINLINE_TextSpan first = plain_span(font, 1), second = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(second, 0, 1, 3, 80)};
  Para para("A\tB", {first, second}, boxed(boxes, o));
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  // The tab's glyph starts at 320 + 80 and ends at the stop, 800; B follows.
  ASSERT_GE(line.run_count, 2u);
  EXPECT_EQ(line.runs[1].edge_before, 80);
  const GLAYINLINE_LineRun & tab = line.runs[1];
  ASSERT_EQ(tab.glyph_count, 2u);
  EXPECT_EQ(tab.glyphs[0].pen_x, line.offset + kLetter + 80);
  EXPECT_EQ(tab.glyphs[1].pen_x, line.offset + 800) << "B is at the stop";
}

TEST(LayoutEdges, ANonFiniteOrHugeEdgeIsRefused) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 1);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 1, std::nan(""))};
  GLAYINLINE_ParagraphOptions o = boxed(boxes);
  GLAYINLINE_Paragraph * p = nullptr;
  EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, &o, nullptr, &p, nullptr), GLAYINLINE_ERR_INVALID);
  boxes[0].edge_start = 0;
  boxes[0].edge_end = 1e300;
  EXPECT_EQ(glayinlinetest::create_in_64ths("A", 1, &span, 1, &o, nullptr, &p, nullptr), GLAYINLINE_ERR_LIMIT);
  glayinline_paragraph_free(p);
}

TEST(LayoutEmptyBoxes, ItsEdgesTakeRoomWhereItStandsInTheText) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 1), b = plain_span(font, 1);
  const std::vector<GLAYINLINE_InlineBox> middle = {box_of(a, 0, 1, 1, 80, 40)};
  Para para("AB", {a, b}, boxed(middle));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter + 120);
  ASSERT_EQ(para.layout.lines[0].run_count, 2u);
  EXPECT_EQ(para.layout.lines[0].runs[1].edge_before, 120);
  double widest = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &widest), GLAYINLINE_OK);
  EXPECT_EQ(widest, 2 * kLetter + 120);
  // Several at one place, nested ones, and at both ends of the text.
  const std::vector<GLAYINLINE_InlineBox> many = {box_of(a, 0, 0, 0, 80), box_of(a, 0, 1, 1, 160), box_of(a, 2, 1, 1, 240),
      box_of(a, 0, 1, 1, 320), box_of(a, 0, 2, 2, 0, 400)};
  Para all("AB", {a, b}, boxed(many));
  ASSERT_EQ(all.created, GLAYINLINE_OK);
  ASSERT_EQ(all.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = all.layout.lines[0];
  EXPECT_EQ(line.extent, 2 * kLetter + 1200);
  EXPECT_EQ(line.runs[0].edge_before, 80);
  EXPECT_EQ(line.runs[1].edge_before, 720);
  EXPECT_EQ(line.runs[1].edge_after, 400);
}

TEST(LayoutEmptyBoxes, ItStaysOnTheLineBeforeAWrapAndGoesWithTheTextOtherwise) {
  // As Chromium sets XX <span></span>YYY and its variants: the box is on the line before the wrap, with its edges,
  // unless a box that starts at the following text holds it.
  Font font(latin());
  GLAYINLINE_TextSpan word = plain_span(font, 3), rest = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> after_space = {box_of(word, 0, 3, 3, 80)};
  Para stays("AB CD", {word, rest}, boxed(after_space));
  ASSERT_EQ(stays.lay(2 * kLetter + 80), GLAYINLINE_OK);
  ASSERT_EQ(stays.layout.line_count, 2u);
  EXPECT_EQ(stays.layout.lines[0].extent, 2 * kLetter + 80);
  EXPECT_EQ(stays.layout.lines[1].extent, 2 * kLetter);
  const std::vector<GLAYINLINE_InlineBox> opened = {box_of(word, 0, 3, 5), box_of(word, 1, 3, 3, 80)};
  Para goes("AB CD", {word, rest}, boxed(opened));
  ASSERT_EQ(goes.lay(2 * kLetter + 80), GLAYINLINE_OK);
  ASSERT_EQ(goes.layout.line_count, 2u);
  EXPECT_EQ(goes.layout.lines[0].extent, 2 * kLetter);
  EXPECT_EQ(goes.layout.lines[1].extent, 2 * kLetter + 80);
  // With no wrap there, it goes with what follows as before.
  const std::vector<GLAYINLINE_InlineBox> inside_word = {box_of(word, 0, 1, 1, 80)};
  Para within("ABC", {plain_span(font, 1), plain_span(font, 2)}, boxed(inside_word));
  ASSERT_EQ(within.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(within.layout.lines[0].runs[1].edge_before, 80);
  const std::vector<GLAYINLINE_InlineBox> held = {box_of(word, 0, 0, 3), box_of(word, 1, 3, 3, 80)};
  Para inside("AB CD", {word, rest}, boxed(held));
  ASSERT_EQ(inside.lay(3 * kLetter + 80), GLAYINLINE_OK);
  ASSERT_EQ(inside.layout.line_count, 2u);
  EXPECT_EQ(inside.layout.lines[0].extent, 2 * kLetter + 80);
  EXPECT_EQ(inside.layout.lines[1].extent, 2 * kLetter);
}

TEST(LayoutEmptyBoxes, ItsStrutCountsOnItsLineAndOnNoOther) {
  Font font(latin());
  GLAYINLINE_TextSpan word = plain_span(font, 3), rest = plain_span(font, 2);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(word, 0, 3, 3)};
  boxes[0].style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 2000};
  Para para("AB CD", {word, rest}, boxed(boxes));
  ASSERT_EQ(para.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].box.height, 2000);
  EXPECT_EQ(para.layout.lines[1].box.height, 640);
  boxes[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_TOP;
  Para top("AB CD", {word, rest}, boxed(boxes));
  ASSERT_EQ(top.lay(2 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(top.layout.lines[0].box.height, 2000);
}

TEST(LayoutEmptyBoxes, ALineOfBoxesWithoutEdgesHasNoHeight) {
  Font font(latin());
  GLAYINLINE_TextSpan none = plain_span(font, 0);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(none, 0, 0, 0)};
  Para phantom("", {none}, boxed(boxes));
  ASSERT_EQ(phantom.created, GLAYINLINE_OK);
  ASSERT_EQ(phantom.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(phantom.layout.line_count, 1u);
  EXPECT_EQ(phantom.layout.lines[0].box.height, 0);
  EXPECT_EQ(phantom.layout.height, 0);
  boxes[0].edge_start = 80;
  Para edged("", {none}, boxed(boxes));
  ASSERT_EQ(edged.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(edged.layout.lines[0].box.height, 640);
  EXPECT_EQ(edged.layout.lines[0].extent, 80);
  double widest = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(edged.p, &widest), GLAYINLINE_OK);
  EXPECT_EQ(widest, 80);
  // The line after a final forced break holds only the box.
  GLAYINLINE_TextSpan broken = plain_span(font, 2);
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  const std::vector<GLAYINLINE_InlineBox> last = {box_of(broken, 0, 2, 2, 80)};
  Para trailing("A\n", {broken}, boxed(last, o));
  ASSERT_EQ(trailing.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(trailing.layout.line_count, 2u);
  EXPECT_EQ(trailing.layout.lines[0].extent, kLetter);
  EXPECT_EQ(trailing.layout.lines[1].extent, 80);
  EXPECT_EQ(trailing.layout.lines[1].box.height, 640);
  // Spaces that collapse away give a line none either; preserved ones do.
  GLAYINLINE_TextSpan space = plain_span(font, 1);
  const std::vector<GLAYINLINE_InlineBox> around = {box_of(space, 0, 0, 1)};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  Para collapsed(" ", {space}, boxed(around, o));
  ASSERT_EQ(collapsed.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(collapsed.layout.height, 0);
  Para preserved(" ", {space}, boxed(around));
  ASSERT_EQ(preserved.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(preserved.layout.height, 640);
}

TEST(LayoutEmptyBoxes, BesideRightToLeftTextItIsOnTheSideTheTextPutsIt) {
  Font font(latin_and_hebrew());
  const std::string alef = "\xD7\x90", bet = "\xD7\x91";
  GLAYINLINE_TextSpan a = plain_span(font, 2), b = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(a, 0, 2, 2, 80)};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  Para para(alef + bet, {a, b}, boxed(boxes, o));
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 2u);
  EXPECT_EQ(line.runs[0].start, 2u);
  EXPECT_EQ(line.runs[0].edge_after, 80) << "before the bet in reading order, so on its right";
}


// ---- an empty inline box as an inline object that takes no part in breaking

namespace {
struct BoxText {
  Font font;
  const GFNT_Face * faces[1];
  GLAYINLINE_InlineObject object{};
  std::vector<GLAYINLINE_TextSpan> spans;
  std::string text;

  // pieces: text before, the object, text after; object advance 160 (a padded empty box).
  BoxText(const std::string & before, const std::string & after, bool transparent) : font(latin()) {
    faces[0] = font.face;
    object.advance = 160;
    object.ascent = 320;
    object.descent = 160;
    object.break_transparent = transparent;
    object.user = this;
    auto span = [&](size_t length) {
      GLAYINLINE_TextSpan sp{};
      sp.length = length;
      sp.style.faces = faces;
      sp.style.face_count = 1;
      sp.style.size = kSize;
      return sp;
    };
    text = before + "\xEF\xBF\xBC" + after;
    if (!before.empty()) spans.push_back(span(before.size()));
    GLAYINLINE_TextSpan o = span(3);
    o.style.inline_object = &object;
    spans.push_back(o);
    if (!after.empty()) spans.push_back(span(after.size()));
  }
};
}  // namespace

TEST(LayoutInlineObject, ATransparentObjectAddsNoBreakOpportunity) {
  for (bool transparent : {false, true}) {
    BoxText box("AB", "CD", transparent);
    Para para(box.text, box.spans);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(700), GLAYINLINE_OK);
    if (transparent) {
      EXPECT_EQ(para.layout.line_count, 1u) << "a, the box and b are one word";
      double min = 0;
      ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
      EXPECT_EQ(min, 4 * kLetter + 160);
    }
    else {
      EXPECT_GE(para.layout.line_count, 2u) << "U+FFFC is an object for UAX #14, with a break on each side";
    }
  }
}

TEST(LayoutInlineObject, ABreakThatWasThereBeforeATransparentObjectIsStillTaken) {
  BoxText box("AB ", "CD", true);
  Para para(box.text, box.spans);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 3u) << "after the space";
  EXPECT_EQ(para.layout.lines[1].start, 3u) << "the box goes to the next line with the text that follows it";
  EXPECT_NE(para.layout.lines[1].runs[0].object, nullptr);
}

TEST(LayoutInlineObject, ATransparentObjectBeforeASpaceBreaksAfterTheSpace) {
  BoxText box("AB", " CD", true);
  Para para(box.text, box.spans);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(900), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].end, 6u) << "AB, the box and the space";
}

TEST(LayoutInlineObject, AnEmptyBoxMakesALineOfItsOwnHeight) {
  BoxText box("", "", true);
  Para para(box.text, box.spans);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.ascent, 320);
  EXPECT_EQ(line.descent, 160);
  EXPECT_EQ(line.extent, 160);
  ASSERT_EQ(line.run_count, 1u);
  EXPECT_EQ(line.runs[0].object, &box) << "the object's own run";
}


// ---- cloned inline box edges (box-decoration-break: clone)

TEST(LayoutEdges, AClonedBoxRepeatsItsEdgesOnEachLineItIsBrokenOver) {
  Font font(latin());
  for (bool cloned : {false, true}) {
    GLAYINLINE_TextSpan span = plain_span(font, 8);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 8, 80, 40, cloned)};
    Para para("AB CD EF", {span}, boxed(boxes));
    ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 3u);
    const GLAYINLINE_Line * lines = para.layout.lines;
    EXPECT_EQ(lines[0].runs[0].edge_before, 80);
    EXPECT_EQ(lines[0].runs[0].edge_after, cloned ? 40 : 0);
    EXPECT_EQ(lines[1].runs[0].edge_before, cloned ? 80 : 0);
    EXPECT_EQ(lines[1].runs[0].edge_after, cloned ? 40 : 0);
    EXPECT_EQ(lines[2].runs[0].edge_before, cloned ? 80 : 0);
    EXPECT_EQ(lines[2].runs[0].edge_after, 40);
    for (size_t i = 0; i < 3; ++i) {
      EXPECT_EQ(lines[i].runs[0].glyphs[0].pen_x, lines[i].offset + lines[i].runs[0].edge_before) << i;
      EXPECT_EQ(lines[i].extent, 2 * kLetter + lines[i].runs[0].edge_before + lines[i].runs[0].edge_after) << i;
    }
  }
}

TEST(LayoutEdges, AClonedBoxsEdgesRepeatAcrossTheSpansItHolds) {
  Font font(latin());
  // A cloned element (40 each side) holds "AB " and then "CD EF"; the spans are what its content is cut into.
  GLAYINLINE_TextSpan a = plain_span(font, 3), b = plain_span(font, 5);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(a, 0, 0, 8, 40, 40, true)};
  Para para("AB CD EF", {a, b}, boxed(boxes));
  ASSERT_EQ(para.lay(740), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 3u);
  const GLAYINLINE_Line * lines = para.layout.lines;
  EXPECT_EQ(lines[0].runs[0].edge_before, 40);
  EXPECT_EQ(lines[0].runs[0].edge_after, 40) << "the line ends in the first span, inside O";
  EXPECT_EQ(lines[1].runs[0].edge_before, 40) << "the line starts at the second span, inside O";
  EXPECT_EQ(lines[1].runs[0].edge_after, 40);
  EXPECT_EQ(lines[2].runs[0].edge_before, 40);
  EXPECT_EQ(lines[2].runs[0].edge_after, 40);
}

TEST(LayoutEdges, AClonedEndEdgeCountsInWhatFits) {
  Font font(latin());
  for (bool cloned : {false, true}) {
    GLAYINLINE_TextSpan span = plain_span(font, 6);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 6, 0, cloned ? 40 : 0, true)};
    Para para("A BC D", {span}, boxed(boxes));
    // "A BC" is 1120: it fits exactly, unless the end edge is repeated after it too.
    ASSERT_EQ(para.lay(1120), GLAYINLINE_OK);
    ASSERT_GE(para.layout.line_count, 2u);
    EXPECT_EQ(para.layout.lines[0].end, cloned ? 2u : 5u);
  }
}

TEST(LayoutEdges, AClonedEdgeCountsInTheMeasures) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 5);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 5, 80, 40, true)};
  Para para("AB CD", {span}, boxed(boxes));
  double max = 0, min = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
  EXPECT_EQ(max, 80 + 640 + 160 + 640 + 40);
  EXPECT_EQ(min, 80 + 640 + 40) << "each word with the edges its line repeats";
}

TEST(LayoutEdges, ARepeatedStartEdgeCountsInWhatFitsOnTheLineItStarts) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 8);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 8, 80, 0, true)};
  Para para("AB CD EF", {span}, boxed(boxes));
  // "CD EF" is 1440 and would fit in 1480, but the 80 the box repeats at the start of its line make it 1520.
  ASSERT_EQ(para.lay(1480), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 3u);
  EXPECT_EQ(para.layout.lines[1].end, 6u) << "CD and the space";
}

TEST(LayoutEdges, TheMeasuresCountWhatEachLineRepeats) {
  Font font(latin());
  double min = 0, max = 0;
  {
    GLAYINLINE_TextSpan span = plain_span(font, 6);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 6, 0, 40, true)};
    Para para("ABC DE", {span}, boxed(boxes));
    ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
    EXPECT_EQ(min, 3 * kLetter + 40) << "ABC, with the end edge its line repeats";
  }
  {
    GLAYINLINE_TextSpan span = plain_span(font, 6);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 6, 80, 0, true)};
    Para para("AB CDE", {span}, boxed(boxes));
    ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
    EXPECT_EQ(min, 80 + 3 * kLetter) << "CDE, with the start edge its line repeats";
  }
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  o.no_wrap = true;
  {
    GLAYINLINE_TextSpan span = plain_span(font, 6);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 6, 80, 0, true)};
    Para para("AB\nCDE", {span}, boxed(boxes, o));
    ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
    EXPECT_EQ(max, 80 + 3 * kLetter) << "the second line repeats the start edge";
  }
  {
    GLAYINLINE_TextSpan span = plain_span(font, 6);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 6, 0, 40, true)};
    Para para("ABC\nDE", {span}, boxed(boxes, o));
    ASSERT_EQ(glayinline_paragraph_max_content(para.p, &max), GLAYINLINE_OK);
    EXPECT_EQ(max, 3 * kLetter + 40) << "the first line ends inside the box, so repeats the end edge";
  }
}

TEST(LayoutEdges, AJustifiedLineLeavesRoomForTheEndEdgeItRepeats) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  GLAYINLINE_TextSpan span = plain_span(font, 8);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 8, 0, 40, true)};
  Para para("AB CD EF", {span}, boxed(boxes, o));
  // "AB CD" is 1440 and its line repeats 40 more: 1480 of 1500, so justification adds 20, not 60.
  ASSERT_EQ(para.lay(1500), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_TRUE(para.layout.lines[0].justified);
  EXPECT_NEAR(para.layout.lines[0].extent, 1500, 0.5);
}

TEST(LayoutEdges, ALineThatBreaksAtAHyphenPutsTheEndEdgeAfterIt) {
  Font font(latin_hyphens());
  GLAYINLINE_ParagraphOptions o{};
  o.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  GLAYINLINE_TextSpan span = plain_span(font, 8);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 8, 0, 40, true)};
  Para para("AB\xC2\xAD" "CDEF", {span}, boxed(boxes, o));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_GE(line.run_count, 2u);
  EXPECT_EQ(line.runs[0].edge_after, 0) << "not between the text and its hyphen";
  EXPECT_TRUE(line.runs[line.run_count - 1].hyphen);
  EXPECT_EQ(line.runs[line.run_count - 1].edge_after, 40);
}


int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// ---- text-wrap: balance and pretty in a flow of boxes ----

/** The text laid in boxes of one segment, each as wide as `width`, with the wrap style and the stop policy. */
static GLAYINLINE_Layout boxes_wrapped(const char * text, GLAYINLINE_TextWrapStyle style, double width,
    const std::vector<std::pair<double, double>> * segments = nullptr) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = style;
  Para para(text, {font.face}, options);
  Room room;
  room.answer = [&](double, double, double *) {
    std::vector<GLAYINLINE_Segment> out;
    if (segments) {
      for (const auto & s : *segments) out.push_back({s.first, s.second});
    } else {
      out.push_back({0, width});
    }
    return out;
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout layout{};
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  return layout;
}

TEST(LayoutBoxesWrap, BalanceMakesTheLinesOfAFlowOfBoxesEven) {
  const double width = 6 * kLetter + 2 * kSpace;
  GLAYINLINE_Layout greedy = boxes_wrapped("AB AB AB AB", GLAYINLINE_TEXT_WRAP_AUTO, width);
  GLAYINLINE_Layout balanced = boxes_wrapped("AB AB AB AB", GLAYINLINE_TEXT_WRAP_BALANCE, width);
  ASSERT_EQ(greedy.line_count, 2u);
  ASSERT_EQ(balanced.line_count, 2u) << "balancing never adds a line";
  EXPECT_EQ(greedy.lines[0].end, 9u) << "AB AB AB then AB";
  EXPECT_EQ(balanced.lines[0].end, 6u) << "AB AB then AB AB";
  EXPECT_EQ(balanced.lines[1].start, 6u);
  EXPECT_EQ(balanced.lines[0].extent, balanced.lines[1].extent);
  glayinline_layout_free(&greedy);
  glayinline_layout_free(&balanced);
}

/** Boxes of one segment `width` wide laid for a ready paragraph; the layout is the caller's to free. */
static GLAYINLINE_Layout lay_boxes(Para & para, const std::vector<std::pair<double, double>> & segments,
    size_t start_byte = 0, size_t line_base = 0, size_t end_byte = 0) {
  Room room;
  room.answer = [&](double, double, double *) {
    std::vector<GLAYINLINE_Segment> out;
    for (const auto & s : segments) out.push_back({s.first, s.second});
    return out;
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  o.start_byte = start_byte;
  o.line_base = line_base;
  o.end_byte = end_byte;
  GLAYINLINE_Layout layout{};
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  return layout;
}

TEST(LayoutBoxesWrap, PrettyDoesTheSameAndAFlowAbandonedForTheTextIsNotTouched) {
  const double width = 6 * kLetter + 2 * kSpace;
  GLAYINLINE_Layout pretty = boxes_wrapped("AB AB AB AB", GLAYINLINE_TEXT_WRAP_PRETTY, width);
  ASSERT_EQ(pretty.line_count, 2u);
  EXPECT_EQ(pretty.lines[0].end, 6u);
  glayinline_layout_free(&pretty);
  GLAYINLINE_Layout stable = boxes_wrapped("AB AB AB AB", GLAYINLINE_TEXT_WRAP_STABLE, width);
  ASSERT_EQ(stable.line_count, 2u);
  EXPECT_EQ(stable.lines[0].end, 9u) << "only balance and pretty move a break";
  glayinline_layout_free(&stable);
}

TEST(LayoutBoxesWrap, ForcedBreaksKeepTheirGroupsApart) {
  const double width = 6 * kLetter + 2 * kSpace;
  GLAYINLINE_Layout balanced = boxes_wrapped("AB AB AB AB\nAB AB AB AB", GLAYINLINE_TEXT_WRAP_BALANCE, width);
  ASSERT_EQ(balanced.line_count, 4u);
  EXPECT_EQ(balanced.lines[0].end, 6u);
  EXPECT_EQ(balanced.lines[1].end, 12u) << "the newline ends the second line";
  EXPECT_EQ(balanced.lines[2].start, 12u);
  EXPECT_EQ(balanced.lines[2].end, 18u);
  glayinline_layout_free(&balanced);
}

TEST(LayoutBoxesWrap, TheSegmentsOfOneBoxKeepTheirWidths) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para("AB AB AB AB", {font.face}, options);
  const double wide = 6 * kLetter + 2 * kSpace;
  // Two segments in one box: a line of three words fits the first only, and what is moved must still fit the second.
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, wide}, {wide + 640, 3 * kLetter + kSpace}});
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].box_index, layout.lines[1].box_index) << "one box";
  EXPECT_EQ(layout.lines[0].end, 9u) << "AB AB AB: the second segment holds one word, so nothing can move";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, ABoxKeepsItsHeightSoNoBoxIsAskedForAgain) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  std::vector<GLAYINLINE_TextSpan> spans(3);
  const size_t lengths[3] = {6, 2, 3};   // "AB AB " "AB" " AB"
  for (size_t i = 0; i < 3; ++i) {
    spans[i].length = lengths[i];
    static const GFNT_Face * faces[1];
    faces[0] = font.face;
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = kSize;
  }
  spans[1].style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 4 * kSize};   // the third word makes its line tall
  Para para("AB AB AB AB", spans, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 6 * kLetter + 2 * kSpace}});
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].end, 9u) << "moving the tall word down would change both boxes' heights";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, AResumedFlowBalancesTheRestOfTheGroup) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para("AB AB AB AB AB AB", {font.face}, options);
  const double width = 6 * kLetter + 2 * kSpace;
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, width}}, 6, 1);   // after "AB AB "
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].start, 6u);
  EXPECT_EQ(layout.lines[0].end, 12u) << "AB AB then AB: the rest is balanced in itself";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, ABoxThatCouldShrinkKeepsItsHeight) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  static const GFNT_Face * faces[1];
  faces[0] = font.face;
  std::vector<GLAYINLINE_TextSpan> spans(2);
  const size_t lengths[2] = {6, 5};   // "AB AB " then the tall "AB AB"
  for (size_t i = 0; i < 2; ++i) {
    spans[i].length = lengths[i];
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = kSize;
  }
  spans[1].style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 4 * kSize};
  Para para("AB AB AB AB", spans, options);
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 6 * kLetter + 2 * kSpace}});
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].end, 9u) << "the even split would make the first box short and the second tall";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, AnEqualSplitKeepsTheGreedyLines) {
  GLAYINLINE_Layout layout = boxes_wrapped("AB AB AB", GLAYINLINE_TEXT_WRAP_BALANCE, 4 * kLetter + kSpace);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].end, 6u) << "AB AB then AB is as even as AB then AB AB, and is what the greedy lines were";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, EachBoxIsAsTallAsItsOwnLinesAndNotTheTallestOfTheGroup) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  static const GFNT_Face * faces[1];
  faces[0] = font.face;
  std::vector<GLAYINLINE_TextSpan> spans(2);
  const size_t lengths[2] = {18, 2};   // seven words, the last tall
  for (size_t i = 0; i < 2; ++i) {
    spans[i].length = lengths[i];
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = kSize;
  }
  spans[1].style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 4 * kSize};
  Para para("AB AB AB AB AB AB AB", spans, options);
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 6 * kLetter + 2 * kSpace}});
  ASSERT_EQ(layout.line_count, 3u);
  EXPECT_EQ(layout.lines[2].start, 15u) << "greedy ends with one word on the last line; 3/2/2, 2/3/2 and 2/2/3 are as even, and the earlier lines are the longer";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, AFlowThatStopsInsideAGroupKeepsItsLines) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para("AB AB AB AB AB AB AB", {font.face}, options);
  Room room;
  room.answer = [](double top, double, double *) {
    return top < 1000 ? std::vector<GLAYINLINE_Segment>{{0, 6 * kLetter + 2 * kSpace}}
                      : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 1000;
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_LT(layout.next_byte, 20u) << "the text did not all fit";
  EXPECT_EQ(layout.lines[0].end, 9u) << "greedy: AB AB AB";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, ALineBrokenAtASoftHyphenKeepsItsHyphen) {
  Font font(latin_hyphen_ascii_only());
  GLAYINLINE_ParagraphOptions o{};
  o.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  o.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para("AB AB ABC\xC2\xAD" "DEF AB", {font.face}, o);
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 7 * kLetter}});
  ASSERT_EQ(layout.line_count, 3u);
  EXPECT_EQ(layout.lines[1].end, 11u) << "AB AB / ABC- / DEF AB: the word is split to even the lines";
  EXPECT_EQ(layout.lines[1].extent, 4 * kLetter) << "three letters and the hyphen";
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesWrap, NoLineOfABalancedFlowIsWiderThanItsSegment) {
  // The hyphen a line ends in takes room, and a tab stop falls where the segment's own start puts it: a candidate
  // that fit only without them is not one.
  Font font(latin_hyphen_ascii_only());
  const char * texts[] = {"AB AB ABC\xC2\xAD" "DEF AB", "AB ABCD\xC2\xAD" "EF AB AB", "AB\tAB AB AB AB AB", "A\tAB AB\tAB AB AB"};
  size_t checked = 0;
  for (const char * text : texts) {
    for (double x : {0.0, 100.0, 300.0, 500.0}) {
      for (double letters = 5; letters <= 12; letters += 0.5) {
        GLAYINLINE_ParagraphOptions o{};
        o.hyphens = GLAYINLINE_HYPHENS_MANUAL;
        o.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
        o.tab_width = 800;
        o.tabs_from_container = true;
        Para para(text, {font.face}, o);
        GLAYINLINE_Layout layout = lay_boxes(para, {{x, letters * kLetter}});
        for (size_t i = 0; i < layout.line_count; ++i) {
          EXPECT_LE(layout.lines[i].extent, letters * kLetter) << text << " x=" << x << " letters=" << letters;
          ++checked;
        }
        glayinline_layout_free(&layout);
      }
    }
  }
  EXPECT_GT(checked, 300u);
}

TEST(LayoutBoxesWrap, ATabStopIsMeasuredFromTheContainerWhereTheSegmentLies) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions o{};
  o.tab_width = 800;
  o.tabs_from_container = true;
  o.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para("AB\tAB AB AB AB AB", {font.face}, o);
  // At the container's edge two lines hold it; 300 along, the tab takes more room, three are needed, and the even
  // split of those is "AB<tab>AB", "AB AB", "AB AB".
  GLAYINLINE_Layout at_edge = lay_boxes(para, {{0, 7 * kLetter}});
  EXPECT_EQ(at_edge.line_count, 2u);
  GLAYINLINE_Layout along = lay_boxes(para, {{300, 7 * kLetter}});
  ASSERT_EQ(along.line_count, 3u);
  EXPECT_EQ(along.lines[0].end, 6u);
  EXPECT_EQ(along.lines[1].end, 12u);
  EXPECT_EQ(along.lines[2].end, 17u);
  glayinline_layout_free(&at_edge);
  glayinline_layout_free(&along);
}

TEST(LayoutBoxes, AFirstLineThatUppercasesASharpSComposesWithTheOrdinaryParagraph) {
  // Positions are bytes of the source, which both paragraphs share, so a first line whose text-transform makes the text
  // longer (a sharp s becomes SS) stops at a byte the ordinary paragraph has as a unit start.
  Font font({'A', 'B', 'S', 0xDF, ' '});
  const char * text = "AB\xC3\x9F AB AB";
  static const GFNT_Face * faces[1];
  faces[0] = font.face;
  GLAYINLINE_TextSpan span{};
  span.length = strlen(text);
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  GLAYINLINE_TextSpan upper = span;
  upper.style.text_transform = GLAYINLINE_TEXT_TRANSFORM_UPPERCASE;
  Para first(text, {upper});
  Para rest(text, {span});
  ASSERT_EQ(first.created, GLAYINLINE_OK);
  ASSERT_EQ(rest.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double top, double, double * next) {
    *next = top;
    // "ABSS AB" is 6.5 letters; "AB<sharp s> AB" read as it is written would be 5.5 and fit.
    return top < 1 ? std::vector<GLAYINLINE_Segment>{{0, 5.6 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 5000;
  GLAYINLINE_Layout head{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(first.p, &o, &head, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(head.line_count, 1u);
  EXPECT_EQ(head.lines[0].start, 0u);
  EXPECT_EQ(head.lines[0].end, 5u) << "AB, the sharp s (two bytes) and the space";
  EXPECT_EQ(head.next_byte, 5u);
  Room room2;
  room2.answer = [](double top, double, double * next) {
    *next = top;
    return std::vector<GLAYINLINE_Segment>{{0, 1e6}};
  };
  GLAYINLINE_FlowOptions o2 = flow_of(room2);
  o2.start_byte = head.next_byte;
  o2.line_base = 1;
  GLAYINLINE_Layout tail{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(rest.p, &o2, &tail, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(tail.line_count, 1u);
  EXPECT_EQ(tail.lines[0].start, 5u);
  EXPECT_EQ(tail.lines[0].end, 10u);
  glayinline_layout_free(&head);
  glayinline_layout_free(&tail);
}

TEST(TextBoxTrim, TheIdeographicEdgesWithoutABaseTableAreTheTextEdgesAsCssInline3AllowsAndFirefoxDoes) {
  // CSS Inline 3 (Appendix A) lets the ascent and descent stand in for the ideographic edges of a face with no BASE
  // entry for them; Firefox 158.0.1 trims `ideographic` as `text` there and ignores BASE; Chromium 156 rejects the keyword.
  TrimPara p(2);
  double s = 0, e = 0, ts = 0, te = 0;
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &ts, &te), GLAYINLINE_OK);
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, &s, &e), GLAYINLINE_OK);
  EXPECT_EQ(s, ts);
  EXPECT_EQ(e, te);
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, &s, &e), GLAYINLINE_OK);
  EXPECT_EQ(s, ts);
  EXPECT_EQ(e, te);
  ASSERT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, GLAYINLINE_TEXT_EDGE_ALPHABETIC, &s, &e), GLAYINLINE_OK);
  EXPECT_NEAR(e, 0.7 * kSize, 1e-9) << "an ideographic edge on one side leaves the other side its own";
  EXPECT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_ALPHABETIC, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, &s, &e), GLAYINLINE_ERR_INVALID)
      << "alphabetic is an under edge only";
  EXPECT_EQ(p.trim(GLAYINLINE_TEXT_EDGE_TEXT, static_cast<GLAYINLINE_TextEdge>(
                GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK + 1), &s, &e), GLAYINLINE_ERR_INVALID);
}

namespace {

/**
 * A BASE table with a horizontal axis and one script, `hani`, whose baselines are the given tags in the given
 * (alphabetical) order and coordinates; the table's own bytes, as the OpenType specification lays them out.
 */
glayinlinetest::Table base_table(const std::vector<std::pair<const char *, int16_t>> & baselines, const char * script = "hani") {
  std::vector<uint8_t> t;
  const size_t n = baselines.size();
  glayinlinetest::put_u16(t, 1);
  glayinlinetest::put_u16(t, 0);
  glayinlinetest::put_u16(t, 8);   // horizontal axis
  glayinlinetest::put_u16(t, 0);
  // Axis table at 8: tag list at +4, script list at +4 + 2 + 4n.
  const uint16_t tag_list = 4;
  const uint16_t script_list = static_cast<uint16_t>(tag_list + 2 + 4 * n);
  glayinlinetest::put_u16(t, tag_list);
  glayinlinetest::put_u16(t, script_list);
  glayinlinetest::put_u16(t, static_cast<uint16_t>(n));
  for (const auto & b : baselines) {
    for (int i = 0; i < 4; ++i) glayinlinetest::put_u8(t, static_cast<uint8_t>(b.first[i]));
  }
  // Script list: one record (tag, offset to the BaseScript), the BaseScript, its BaseValues, then the coordinates.
  glayinlinetest::put_u16(t, 1);
  for (char c : std::string(script)) glayinlinetest::put_u8(t, static_cast<uint8_t>(c));
  glayinlinetest::put_u16(t, 8);                   // BaseScript, from the script list
  glayinlinetest::put_u16(t, 6);                   // baseValues, from the BaseScript
  glayinlinetest::put_u16(t, 0);
  glayinlinetest::put_u16(t, 0);
  glayinlinetest::put_u16(t, 0);                   // defaultBaselineIndex
  glayinlinetest::put_u16(t, static_cast<uint16_t>(n));
  for (size_t i = 0; i < n; ++i) glayinlinetest::put_u16(t, static_cast<uint16_t>(4 + 2 * n + 4 * i));
  for (const auto & b : baselines) {
    glayinlinetest::put_u16(t, 1);
    glayinlinetest::put_s16(t, b.second);
  }
  return {GFNT_TAG('B', 'A', 'S', 'E'), t};
}

/** A face with the given BASE baselines, trimmed as one line "A" of 2.2 em at kSize. */
struct BasePara {
  Font font;
  const GFNT_Face * faces[1];
  GLAYINLINE_TextSpan span{};
  std::unique_ptr<Para> para;
  explicit BasePara(const std::vector<std::pair<const char *, int16_t>> & baselines)
      : font(latin(), false, 0, 0, {}, {base_table(baselines)}) {
    faces[0] = font.face;
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 1408};
    para = std::make_unique<Para>("A", std::vector<GLAYINLINE_TextSpan>{span});
    EXPECT_EQ(para->created, GLAYINLINE_OK);
    EXPECT_EQ(para->lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  }
  void trim(GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, double * s, double * e) {
    ASSERT_EQ(glayinline_text_box_trim(&para->layout, &span.style, over, under, s, e, nullptr), GLAYINLINE_OK);
  }
};

}  // namespace

namespace {

/** Where each run's first glyph's alphabetic baseline is above the line's baseline (row units, up). */
std::vector<double> run_lifts(const GLAYINLINE_Layout & layout) {
  std::vector<double> lifts;
  const GLAYINLINE_Line & line = layout.lines[0];
  for (size_t i = 0; i < line.run_count; ++i) {
    if (line.runs[i].glyph_count) lifts.push_back(line.baseline - line.runs[i].glyphs[0].pen_y);
  }
  return lifts;
}

GLAYINLINE_TextSpan dominant_span(const GFNT_Face * const * faces, size_t length, double size,
    GLAYINLINE_DominantBaseline kind) {
  GLAYINLINE_TextSpan span{};
  span.length = length;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = size;
  span.style.dominant_baseline = kind;
  return span;
}

}  // namespace

TEST(DominantBaseline, EachKindIsTheFacesOwnBaselineAndTheLineIsMeasuredFromIt) {
  // The face ascends 0.8 em and descends 0.2, with an x-height of 0.5 em: 512, 128 and 320 at kSize.
  Font font(latin(), false, 500);
  const GFNT_Face * faces[1] = {font.face};
  struct Case { GLAYINLINE_DominantBaseline kind; double height; };
  for (const Case & c : {Case{GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC, 0}, Case{GLAYINLINE_DOMINANT_BASELINE_CENTRAL, 192},
           Case{GLAYINLINE_DOMINANT_BASELINE_MIDDLE, 160}, Case{GLAYINLINE_DOMINANT_BASELINE_TEXT_TOP, 512},
           Case{GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM, -128},
           Case{GLAYINLINE_DOMINANT_BASELINE_IDEOGRAPHIC, -128},   // no BASE: the descent (A.2)
           Case{GLAYINLINE_DOMINANT_BASELINE_HANGING, 384},        // no BASE: .6em
           Case{GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL, 160}}) { // no BASE: halfway to the x-height
    GLAYINLINE_ParagraphOptions options{};
    options.dominant_baseline = c.kind;
    Para para("AB", {dominant_span(faces, 2, kSize, c.kind)}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.dominant_baseline, c.kind);
    EXPECT_EQ(para.layout.dominant_baseline_height, c.height) << c.kind;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_EQ(line.ascent, 512 - c.height) << c.kind;
    EXPECT_EQ(line.descent, 128 + c.height) << c.kind;
    EXPECT_EQ(line.runs[0].glyphs[0].pen_y, line.baseline + c.height) << "drawn on its alphabetic baseline";
    EXPECT_EQ(line.runs[0].glyphs[0].y, line.baseline + c.height);
  }
}

TEST(DominantBaseline, RunsOfTwoSizesLineUpTheirBaselinesOfThatKind) {
  // CSS Inline 3 4: corresponding baselines are matched. A half-size run's central baseline is on the other's.
  Font font(latin(), false, 500);
  const GFNT_Face * faces[1] = {font.face};
  for (GLAYINLINE_DominantBaseline kind : {GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC, GLAYINLINE_DOMINANT_BASELINE_CENTRAL,
           GLAYINLINE_DOMINANT_BASELINE_TEXT_TOP}) {
    GLAYINLINE_ParagraphOptions options{};
    options.dominant_baseline = kind;
    Para para("AB", {dominant_span(faces, 1, kSize, kind), dominant_span(faces, 1, kSize / 2, kind)}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const std::vector<double> lifts = run_lifts(para.layout);
    ASSERT_EQ(lifts.size(), 2u);
    const double big = kind == GLAYINLINE_DOMINANT_BASELINE_CENTRAL ? 192 : kind == GLAYINLINE_DOMINANT_BASELINE_TEXT_TOP ? 512 : 0;
    EXPECT_EQ(lifts[0], -big) << kind;
    EXPECT_EQ(lifts[1], -big / 2) << kind;
  }
}

TEST(DominantBaseline, TheFacesBaseTableGivesTheIdeographicHangingAndMathBaselines) {
  // ideo -150, hang 700 and math 300 per mille: -96, 448 and 192 at kSize; an idtp of 900 alone puts ideo an em under.
  Font tabled(latin(), false, 500, 0, {}, {base_table({{"hang", 700}, {"ideo", -150}, {"math", 300}}, "DFLT")});
  Font top_only(latin(), false, 500, 0, {}, {base_table({{"idtp", 900}})});
  const GFNT_Face * faces[1] = {tabled.face};
  const GFNT_Face * top_faces[1] = {top_only.face};
  struct Case { GLAYINLINE_DominantBaseline kind; const GFNT_Face * const * faces; double height; };
  for (const Case & c : {Case{GLAYINLINE_DOMINANT_BASELINE_IDEOGRAPHIC, faces, -96},
           Case{GLAYINLINE_DOMINANT_BASELINE_HANGING, faces, 448}, Case{GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL, faces, 192},
           Case{GLAYINLINE_DOMINANT_BASELINE_IDEOGRAPHIC, top_faces, -64}}) {
    GLAYINLINE_ParagraphOptions options{};
    options.dominant_baseline = c.kind;
    Para para("A", {dominant_span(c.faces, 1, kSize, c.kind)}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.dominant_baseline_height, c.height) << c.kind;
  }
}

TEST(DominantBaseline, TheCentralBaselineIsHalfwayBetweenTheIdeographicBaselines) {
  // css-inline-3 4.1: central is halfway between ideographic-under and -over. An ideographic box of -150 to 950 per
  // mille is not centered on the ascent and descent (800 and 200: their middle is 300, 192 at kSize): its middle, 400,
  // is 256. One of the two alone puts the other an em away (A.2): ideo -150 gives 350 (224), idtp 950 gives 450 (288).
  // A face with neither takes its ascent and descent for them.
  Font both(latin(), false, 500, 0, {}, {base_table({{"ideo", -150}, {"idtp", 950}})});
  Font under(latin(), false, 500, 0, {}, {base_table({{"ideo", -150}})});
  Font over(latin(), false, 500, 0, {}, {base_table({{"idtp", 950}})});
  Font none(latin(), false, 500);
  struct Case { const GFNT_Face * face; double height; };
  for (const Case & c : {Case{both.face, 256}, Case{under.face, 224}, Case{over.face, 288}, Case{none.face, 192}}) {
    const GFNT_Face * faces[1] = {c.face};
    for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL}) {
      GLAYINLINE_ParagraphOptions options{};
      options.dominant_baseline = GLAYINLINE_DOMINANT_BASELINE_CENTRAL;
      options.writing_mode = mode;
      Para para("A", {dominant_span(faces, 1, kSize, GLAYINLINE_DOMINANT_BASELINE_CENTRAL)}, options);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      EXPECT_EQ(para.layout.dominant_baseline_height, c.height) << c.height << " mode " << mode;
    }
  }
}

TEST(DominantBaseline, ABoxIsAlignedByItsParentsKindAndItsTextByItsOwn) {
  // A central box in an alphabetic paragraph: the box's alphabetic baseline is on the line's, and its half-size text's
  // central baseline on the box's, 192 above the line's, so that text stands 96 above it. An alphabetic box keeps it
  // on the line's baseline.
  Font font(latin(), false, 500);
  const GFNT_Face * faces[1] = {font.face};
  for (GLAYINLINE_DominantBaseline kind : {GLAYINLINE_DOMINANT_BASELINE_CENTRAL, GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC}) {
    GLAYINLINE_InlineBox box{};
    box.start = 1;
    box.end = 2;
    box.style = dominant_span(faces, 0, kSize, kind).style;
    GLAYINLINE_ParagraphOptions options{};
    options.boxes = &box;
    options.box_count = 1;
    Para para("AB", {dominant_span(faces, 1, kSize, GLAYINLINE_DOMINANT_BASELINE_AUTO),
                         dominant_span(faces, 1, kSize / 2, kind)}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const std::vector<double> lifts = run_lifts(para.layout);
    ASSERT_EQ(lifts.size(), 2u);
    EXPECT_EQ(lifts[0], 0);
    EXPECT_EQ(lifts[1], kind == GLAYINLINE_DOMINANT_BASELINE_CENTRAL ? 96 : 0);
    ASSERT_EQ(para.layout.lines[0].box_count, 1u);
    const GLAYINLINE_BoxPiece & piece = para.layout.lines[0].boxes[0];
    const double central = kind == GLAYINLINE_DOMINANT_BASELINE_CENTRAL ? 192 : 0;
    EXPECT_EQ(piece.baseline, para.layout.lines[0].baseline - central) << "the piece's baseline is the box's own";
    EXPECT_EQ(piece.ascent, 512 - central);
    EXPECT_EQ(piece.descent, 128 + central);
  }
}

TEST(AlignmentBaseline, ANamedBaselineIsPutOnTheParentsOfTheSameKind) {
  // A half-size span aligned by a named baseline: its baseline of that kind on the root's. With an x-height of 0.5 em and
  // no BASE table the root's are, above its alphabetic one: central 192, ideographic -128 (the descent), hanging 384
  // (.6em), mathematical 160 (half the x-height); the span's are half those, so its alphabetic baseline is raised by the
  // other half.
  Font font(latin(), false, 500);
  const GFNT_Face * faces[1] = {font.face};
  struct Case { GLAYINLINE_Alignment alignment; double lift; };
  for (const Case & c : {Case{GLAYINLINE_ALIGNMENT_BASELINE, 0}, Case{GLAYINLINE_ALIGNMENT_ALPHABETIC, 0},
           Case{GLAYINLINE_ALIGNMENT_CENTRAL, 96}, Case{GLAYINLINE_ALIGNMENT_IDEOGRAPHIC, -64},
           Case{GLAYINLINE_ALIGNMENT_HANGING, 192}, Case{GLAYINLINE_ALIGNMENT_MATHEMATICAL, 80}}) {
    GLAYINLINE_TextSpan small = dominant_span(faces, 1, kSize / 2, GLAYINLINE_DOMINANT_BASELINE_AUTO);
    small.style.alignment = c.alignment;
    Para para("AB", {dominant_span(faces, 1, kSize, GLAYINLINE_DOMINANT_BASELINE_AUTO), small});
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const std::vector<double> lifts = run_lifts(para.layout);
    ASSERT_EQ(lifts.size(), 2u);
    EXPECT_EQ(lifts[0], 0);
    EXPECT_EQ(lifts[1], c.lift) << c.alignment;
  }
  // From a central dominant baseline the same: the parent's metrics are measured from its central baseline, and an
  // alphabetic alignment puts the span's alphabetic baseline on the root's.
  GLAYINLINE_ParagraphOptions central{};
  central.dominant_baseline = GLAYINLINE_DOMINANT_BASELINE_CENTRAL;
  GLAYINLINE_TextSpan small = dominant_span(faces, 1, kSize / 2, GLAYINLINE_DOMINANT_BASELINE_CENTRAL);
  small.style.alignment = GLAYINLINE_ALIGNMENT_ALPHABETIC;
  Para para("AB", {dominant_span(faces, 1, kSize, GLAYINLINE_DOMINANT_BASELINE_CENTRAL), small}, central);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const std::vector<double> lifts = run_lifts(para.layout);
  ASSERT_EQ(lifts.size(), 2u);
  EXPECT_EQ(lifts[0], lifts[1]);
}

TEST(AlignmentBaseline, AnObjectsBaselinesAreWhereAppendixA3PutsAnAtomicInlines) {
  // An object 300 over and 100 under: its alphabetic and ideographic baselines at its under edge, its central and
  // mathematical ones halfway (100 over its origin), its hanging one at its over edge.
  Font font(latin(), false, 500);
  const GFNT_Face * faces[1] = {font.face};
  struct Case { GLAYINLINE_Alignment alignment; double lift; };
  for (const Case & c : {Case{GLAYINLINE_ALIGNMENT_BASELINE, 0}, Case{GLAYINLINE_ALIGNMENT_ALPHABETIC, 100},
           Case{GLAYINLINE_ALIGNMENT_IDEOGRAPHIC, -128 + 100}, Case{GLAYINLINE_ALIGNMENT_CENTRAL, 192 - 100},
           Case{GLAYINLINE_ALIGNMENT_MATHEMATICAL, 160 - 100}, Case{GLAYINLINE_ALIGNMENT_HANGING, 384 - 300}}) {
    GLAYINLINE_InlineObject object{};
    object.advance = 400;
    object.ascent = 300;
    object.descent = 100;
    object.alignment = c.alignment;
    GLAYINLINE_TextSpan text = dominant_span(faces, 1, kSize, GLAYINLINE_DOMINANT_BASELINE_AUTO);
    GLAYINLINE_TextSpan holder = dominant_span(faces, 3, kSize, GLAYINLINE_DOMINANT_BASELINE_AUTO);
    holder.style.inline_object = &object;
    Para para("A\xEF\xBF\xBC", {text, holder});
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.run_count, 2u);
    EXPECT_EQ(line.baseline - line.runs[1].glyphs[0].pen_y, c.lift) << c.alignment;
  }
}

TEST(AlignmentBaseline, AValuePastHangingIsRefused) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span = dominant_span(faces, 1, kSize, GLAYINLINE_DOMINANT_BASELINE_AUTO);
  span.style.alignment = static_cast<GLAYINLINE_Alignment>(GLAYINLINE_ALIGNMENT_HANGING + 1);
  Para para("A", {span});
  EXPECT_EQ(para.created, GLAYINLINE_ERR_INVALID);
}

TEST(DominantBaseline, AValueOutOfRangeIsRefused) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  const auto bad = static_cast<GLAYINLINE_DominantBaseline>(GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM + 1);
  Para span_bad("A", {dominant_span(faces, 1, kSize, bad)});
  EXPECT_EQ(span_bad.created, GLAYINLINE_ERR_INVALID);
  GLAYINLINE_ParagraphOptions options{};
  options.dominant_baseline = bad;
  Para root_bad("A", {dominant_span(faces, 1, kSize, GLAYINLINE_DOMINANT_BASELINE_AUTO)}, options);
  EXPECT_EQ(root_bad.created, GLAYINLINE_ERR_INVALID);
}

TEST(TextBoxTrim, TheIdeographicEdgesAreTheFacesBaseTableEntries) {
  // The face ascends 0.8 em and descends 0.2; at 640 the line is 1408 tall, so the text sits 384 below the line's top
  // (the half-leading, a whole 6 px) with its baseline 512 further down. The BASE table puts idtp at 900, ideo at -100, icft at 750
  // and icfb at -50 units of a thousand.
  BasePara p({{"icfb", -50}, {"icft", 750}, {"ideo", -100}, {"idtp", 900}});
  double s = 0, e = 0;
  p.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, &s, &e);
  EXPECT_NEAR(s, 896 - 0.9 * kSize, 1e-9) << "from the baseline to idtp, 576 above it";
  EXPECT_NEAR(e, 512 - 0.1 * kSize, 1e-9) << "from the baseline to ideo, 64 below it";
  p.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, &s, &e);
  EXPECT_NEAR(s, 896 - 0.75 * kSize, 1e-9) << "icft";
  EXPECT_NEAR(e, 512 - 0.05 * kSize, 1e-9) << "icfb";
  p.trim(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT, &s, &e);
  EXPECT_NEAR(s, 384, 1e-9) << "the text edges ignore the table";
  EXPECT_NEAR(e, 384, 1e-9);
  p.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, GLAYINLINE_TEXT_EDGE_TEXT, &s, &e);
  EXPECT_NEAR(s, 896 - 0.9 * kSize, 1e-9) << "each side takes its own edge";
  EXPECT_NEAR(e, 384, 1e-9);
}

TEST(TextBoxTrim, AnInkEdgeTheTableLacksIsTheIdeographicEmBoxEdge) {
  BasePara p({{"ideo", -100}, {"idtp", 900}});
  double s = 0, e = 0;
  p.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, &s, &e);
  EXPECT_NEAR(s, 896 - 0.9 * kSize, 1e-9);
  EXPECT_NEAR(e, 512 - 0.1 * kSize, 1e-9);
  // A table with neither edge leaves the ascent and descent.
  BasePara none({{"romn", 0}});
  none.trim(GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC, &s, &e);
  EXPECT_NEAR(s, 384, 1e-9);
  EXPECT_NEAR(e, 384, 1e-9);
}

TEST(TextBoxTrim, ARootWithFontSizeAdjustIsMeasuredAtItsAdjustedSize) {
  // The test face has no OS/2, so its x-height is half an em; wanting 0.25 of the size puts the text at half of it. The
  // engine rounds a half-leading to whole pixels, so the line heights are chosen to leave whole ones.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 1;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 1344};
  span.style.size_adjust = {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0.25, false};
  Para para("A", {span});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  double s = 0, e = 0;
  ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_ALPHABETIC,
                &s, &e, nullptr), GLAYINLINE_OK);
  // At half of kSize the ascent is 256 and the descent 64 in a line of 1344: a half-leading of 512 and the descent below it.
  EXPECT_NEAR(s, 512, 1e-9);
  EXPECT_NEAR(e, 512 + 64, 1e-9);
  // `from-font` takes the first face's own aspect, which is the span's size.
  span.style.size_adjust = {GLAYINLINE_SIZE_ADJUST_EX_HEIGHT, 0, true};
  span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 1408};
  Para own("A", {span});
  ASSERT_EQ(own.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_text_box_trim(&own.layout, &span.style, GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_TEXT,
                &s, &e, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(s, 384, 1e-9) << "(1408 - 640) / 2";
}

TEST(TextBoxTrim, InVerticalTextTheFirstColumnsOverSideIsTheRightAndTheLeftForVerticalLr) {
  // Chromium 156, Latin and CJK: trim-start/trim-end take the edges of the side the first and last column lie on, with
  // the values of horizontal text, and a larger span on the line changes nothing.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  for (const auto mode : {GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_WRITING_VERTICAL_LR, GLAYINLINE_WRITING_SIDEWAYS_RL,
           GLAYINLINE_WRITING_SIDEWAYS_LR}) {
    GLAYINLINE_TextSpan span{};
    span.length = 3;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 2 * kSize};
    GLAYINLINE_ParagraphOptions options{};
    options.writing_mode = mode;
    Para para("A\nB", {span}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    double s = 0, e = 0;
    ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_EX, GLAYINLINE_TEXT_EDGE_ALPHABETIC,
                  &s, &e, nullptr), GLAYINLINE_OK);
    const bool right_first = mode != GLAYINLINE_WRITING_VERTICAL_LR;
    EXPECT_NEAR(right_first ? s : e, 0.8 * kSize, 1e-9) << "the over edge: half-leading, and the ascent less the x-height";
    EXPECT_NEAR(right_first ? e : s, 0.7 * kSize, 1e-9) << "the under edge: half-leading and the descent";
    ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_LEADING, GLAYINLINE_TEXT_EDGE_TEXT,
                  &s, &e, nullptr), GLAYINLINE_OK);
    EXPECT_NEAR(right_first ? s : e, 0, 1e-12) << "leading is the box's own edge";
    EXPECT_NEAR(right_first ? e : s, 0.5 * kSize, 1e-9);
    ASSERT_EQ(glayinline_text_box_trim(&para.layout, &span.style, GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_LEADING,
                  &s, &e, nullptr), GLAYINLINE_OK);
    EXPECT_NEAR(right_first ? e : s, 0, 1e-12) << "leading on the under side";
    EXPECT_NEAR(right_first ? s : e, 0.5 * kSize, 1e-9);
  }
}

TEST(TextBoxTrim, EachEndOfAVerticalBlockIsMeasuredFromItsOwnColumn) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  std::vector<GLAYINLINE_TextSpan> spans(2);
  const size_t lengths[2] = {2, 1};   // "A\n" and "B"
  const double heights[2] = {2 * kSize, 3 * kSize};
  for (size_t i = 0; i < 2; ++i) {
    spans[i].length = lengths[i];
    spans[i].style.faces = faces;
    spans[i].style.face_count = 1;
    spans[i].style.size = kSize;
    spans[i].style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, heights[i]};
  }
  GLAYINLINE_ParagraphOptions options{};
  options.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
  Para para("A\nB", spans, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  double s = 0, e = 0;
  ASSERT_EQ(glayinline_text_box_trim(&para.layout, &spans[0].style, GLAYINLINE_TEXT_EDGE_EX,
                GLAYINLINE_TEXT_EDGE_ALPHABETIC, &s, &e, nullptr), GLAYINLINE_OK);
  // The first column is 1280 thick (half-leading 320), the last 1920 (640): over (ex) 320 + 192, under 640 + 128.
  EXPECT_NEAR(s, 512, 1e-9);
  EXPECT_NEAR(e, 768, 1e-9);
}

// ---- a flow that stops at a byte of the text (FlowOptions::end_byte) ----

TEST(LayoutBoxesEnd, TheTextStopsAtTheEndByteAndTheFlowSaysSo) {
  Font font(latin());
  Para para("AB AB AB AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 5 * kLetter}}, 0, 0, 9);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].end, 6u);
  EXPECT_EQ(layout.lines[1].start, 6u);
  EXPECT_EQ(layout.lines[1].end, 9u) << "the last line ends where the text was stopped, not at the next break";
  EXPECT_EQ(layout.next_byte, 9u);
  EXPECT_FALSE(layout.lines[1].last) << "the paragraph does not end there";
  // What follows is laid from that byte, as the rest of the paragraph.
  GLAYINLINE_Layout rest = lay_boxes(para, {{0, 5 * kLetter}}, 9, 2);
  ASSERT_EQ(rest.line_count, 1u);
  EXPECT_EQ(rest.lines[0].start, 9u);
  EXPECT_EQ(rest.next_byte, 11u);
  EXPECT_TRUE(rest.lines[0].last);
  glayinline_layout_free(&layout);
  glayinline_layout_free(&rest);
}

TEST(LayoutBoxesEnd, TheEndOfTheTextIsNoStop) {
  Font font(latin());
  Para para("AB AB AB AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Layout none = lay_boxes(para, {{0, 5 * kLetter}});
  GLAYINLINE_Layout whole = lay_boxes(para, {{0, 5 * kLetter}}, 0, 0, 11);
  ASSERT_EQ(whole.line_count, none.line_count);
  for (size_t i = 0; i < none.line_count; ++i) {
    EXPECT_EQ(whole.lines[i].end, none.lines[i].end);
    EXPECT_EQ(whole.lines[i].last, none.lines[i].last);
  }
  EXPECT_EQ(whole.next_byte, none.next_byte);
  glayinline_layout_free(&none);
  glayinline_layout_free(&whole);
}

TEST(LayoutBoxesEnd, AnEndByteInsideACharacterOrNotAfterTheStartIsRefused) {
  Font font(latin_hyphen_ascii_only());
  GLAYINLINE_ParagraphOptions po{};
  po.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  Para para("AB AB\xC2\xAD" "CD", {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 50 * kLetter}}; };
  for (size_t bad : {size_t{6}, size_t{100}}) {
    GLAYINLINE_FlowOptions o = flow_of(room);
    GLAYINLINE_Layout layout{};
    o.end_byte = bad;
    EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID) << bad;
  }
  for (std::pair<size_t, size_t> start_end : {std::pair<size_t, size_t>{3, 3}, {3, 2}, {3, 1}}) {
    GLAYINLINE_FlowOptions o = flow_of(room);
    GLAYINLINE_Layout layout{};
    o.start_byte = start_end.first;
    o.end_byte = start_end.second;
    EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_ERR_INVALID)
        << start_end.first << ".." << start_end.second;
  }
  GLAYINLINE_FlowOptions ok = flow_of(room);
  GLAYINLINE_Layout layout{};
  ok.start_byte = 3;
  ok.end_byte = 5;
  EXPECT_EQ(glayinline_paragraph_layout_boxes(para.p, &ok, &layout, nullptr), GLAYINLINE_OK);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesEnd, AStopAtAHyphenationPointEndsItsLineWithTheHyphenWhichHasToFit) {
  Font font(latin_hyphen_ascii_only());
  GLAYINLINE_ParagraphOptions po{};
  po.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  Para para("AB ABC\xC2\xAD" "DEF", {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  // "AB ABC" is five letters and a space; with the hyphen it is six and a space.
  GLAYINLINE_Layout wide = lay_boxes(para, {{0, 7 * kLetter}}, 0, 0, 8);
  ASSERT_EQ(wide.line_count, 1u);
  EXPECT_EQ(wide.lines[0].end, 8u);
  EXPECT_EQ(wide.lines[0].extent, 5 * kLetter + kSpace + kLetter) << "the hyphen is drawn";
  EXPECT_EQ(wide.next_byte, 8u);
  GLAYINLINE_Layout narrow = lay_boxes(para, {{0, 6 * kLetter}}, 0, 0, 8);
  ASSERT_EQ(narrow.line_count, 2u) << "the text fits without the hyphen but not with it, so the line breaks earlier";
  EXPECT_EQ(narrow.lines[0].end, 3u);
  EXPECT_EQ(narrow.lines[1].end, 8u);
  EXPECT_EQ(narrow.lines[1].extent, 4 * kLetter) << "ABC and its hyphen";
  EXPECT_LE(narrow.lines[0].extent, 6 * kLetter);
  glayinline_layout_free(&wide);
  glayinline_layout_free(&narrow);
}

TEST(LayoutBoxesEnd, AForcedBreakAtTheStopLeavesNoEmptyLineAndAnUnforcedLineIsJustified) {
  Font font(latin());
  Para forced("AB\nAB", {font.face});
  ASSERT_EQ(forced.created, GLAYINLINE_OK);
  GLAYINLINE_Layout layout = lay_boxes(forced, {{0, 20 * kLetter}}, 0, 0, 3);
  ASSERT_EQ(layout.line_count, 1u) << "no empty line follows the break the text was stopped after";
  EXPECT_EQ(layout.next_byte, 3u);
  glayinline_layout_free(&layout);
  GLAYINLINE_ParagraphOptions po{};
  po.align = GLAYINLINE_ALIGN_JUSTIFY;
  Para justified("AB AB AB", {font.face}, po);
  ASSERT_EQ(justified.created, GLAYINLINE_OK);
  GLAYINLINE_Layout stopped = lay_boxes(justified, {{0, 10 * kLetter}}, 0, 0, 6);
  ASSERT_EQ(stopped.line_count, 1u);
  EXPECT_TRUE(stopped.lines[0].justified) << "a line before the stop is not the paragraph's last";
  GLAYINLINE_Layout whole = lay_boxes(justified, {{0, 10 * kLetter}});
  ASSERT_EQ(whole.line_count, 1u);
  EXPECT_FALSE(whole.lines[0].justified);
  glayinline_layout_free(&stopped);
  glayinline_layout_free(&whole);
}

TEST(LayoutBoxesEnd, ABalancedParagraphStoppedInsideItsGroupKeepsTheGreedyLines) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para balanced("AB AB AB AB AB AB", {font.face}, po);
  Para plain("AB AB AB AB AB AB", {font.face});
  ASSERT_EQ(balanced.created, GLAYINLINE_OK);
  GLAYINLINE_Layout a = lay_boxes(balanced, {{0, 7 * kLetter}}, 0, 0, 12);
  GLAYINLINE_Layout b = lay_boxes(plain, {{0, 7 * kLetter}}, 0, 0, 12);
  ASSERT_EQ(a.line_count, b.line_count);
  for (size_t i = 0; i < a.line_count; ++i) EXPECT_EQ(a.lines[i].end, b.lines[i].end) << i;
  EXPECT_EQ(a.next_byte, 12u);
  glayinline_layout_free(&a);
  glayinline_layout_free(&b);
}

TEST(LayoutBoxesEnd, TheLastLineOfAFlowThatRanOutOfRoomIsNotTheParagraphsLastEither) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions po{};
  po.align = GLAYINLINE_ALIGN_JUSTIFY;
  Para para("AB AB AB AB", {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double top, double, double *) {
    return top < 1 ? std::vector<GLAYINLINE_Segment>{{0, 7.5 * kLetter}} : std::vector<GLAYINLINE_Segment>{};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 100;
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 1u);
  EXPECT_LT(layout.next_byte, 11u) << "the text goes on elsewhere";
  EXPECT_TRUE(layout.lines[0].justified);
  glayinline_layout_free(&layout);
}

TEST(LayoutBoxesEnd, EverySegmentOfABoxStopsAtTheEndByteAndTheSearchForRoomMeasuresOnlyTheTextUpToIt) {
  Font font(latin());
  Para para("AB AB AB AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  // Three segments in one box, the text stopped after the second line: the third has nothing to hold.
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 3 * kLetter}, {4 * kLetter, 3 * kLetter}, {8 * kLetter, 3 * kLetter}},
      0, 0, 6);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.next_byte, 6u);
  glayinline_layout_free(&layout);
  // One word of six letters stopped after three: the room that is searched for is the three letters' wide, not the word's.
  Para word("ABCDEF", {font.face});
  ASSERT_EQ(word.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double top, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, (top < 1 ? 1 : 4) * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 200;
  o.end_byte = 3;
  GLAYINLINE_Layout found{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(word.p, &o, &found, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(found.line_count, 1u);
  EXPECT_EQ(found.lines[0].end, 3u);
  EXPECT_EQ(found.next_byte, 3u);
  glayinline_layout_free(&found);
}

TEST(LayoutBoxesCompatible, ALineEndsOnlyWhereTheOtherParagraphHasAUnitStartToo) {
  Fixture font;
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 4;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  Para ordinary("fifi", {span});   // its units are the clusters `fi` and `fi`
  ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
  GLAYINLINE_TextSpan one = span;
  one.length = 1;
  Para f_alone("f", {one});
  Para i_alone("i", {one});
  double f_width = 0, i_width = 0;
  ASSERT_EQ(glayinline_paragraph_max_content(f_alone.p, &f_width), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_paragraph_max_content(i_alone.p, &i_width), GLAYINLINE_OK);
  // Room for f, i and f set apart, as a first-line style without ligatures would set them.
  const double room_for_three = 2 * f_width + i_width + 1;
  EXPECT_EQ(first_line_stops_at(font, false, room_for_three), 3u) << "unconstrained, the stop is inside the second `fi`";
  const size_t stop = first_line_stops_at(font, false, room_for_three, ordinary.p);
  EXPECT_EQ(stop, 2u) << "constrained, the line ends at the last byte the ordinary paragraph starts a unit at";
  EXPECT_EQ(first_line_stops_at(font, false, f_width, ordinary.p), 0u)
      << "no allowed end fits in one f: a stopping flow places nothing, as for any text that does not fit";
  // The ordinary paragraph can be resumed there.
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 100 * kLetter}}; };
  GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
  o.block_limit = 5000;
  o.start_byte = stop;
  o.line_base = 1;
  GLAYINLINE_Layout layout{};
  EXPECT_EQ(glayinline_paragraph_layout_boxes(ordinary.p, &o, &layout, nullptr), GLAYINLINE_OK);
  glayinline_layout_free(&layout);
  // A paragraph of other text is not one to be compatible with.
  GLAYINLINE_TextSpan three = span;
  three.length = 3;
  Para other("fif", {three});
  ASSERT_EQ(other.created, GLAYINLINE_OK);
  first_line_stops_at(font, false, room_for_three, other.p, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutBoxesCompatible, TheWrapOptimisationLeavesTheLinesOfAConstrainedFlowAlone) {
  Font font(latin());
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para balanced("AB AB AB AB", {font.face}, po);
  Para same("AB AB AB AB", {font.face});
  ASSERT_EQ(balanced.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 6 * kLetter + 2 * kSpace}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout free_lines{}, held{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(balanced.p, &o, &free_lines, nullptr), GLAYINLINE_OK);
  o.stop_compatible = same.p;
  ASSERT_EQ(glayinline_paragraph_layout_boxes(balanced.p, &o, &held, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(held.line_count, 2u);
  EXPECT_EQ(held.lines[0].end, 9u) << "greedy: three words on the first line";
  EXPECT_EQ(free_lines.lines[0].end, 6u) << "balanced when nothing constrains it";
  glayinline_layout_free(&free_lines);
  glayinline_layout_free(&held);
}

TEST(LayoutBoxesCompatible, AHyphenationPointInsideAClusterOfTheOtherParagraphIsNoPlaceToEndALine) {
  // The soft hyphen lies inside the ordinary paragraph's `f<SHY>i` ligature cluster (it can be resumed at 0, 4 and 6
  // only) and is a hyphenation point of a first line that sets the letters apart.
  Fixture font;
  static const GFNT_ShapeFeature liga{GFNT_TAG('l', 'i', 'g', 'a'), 0, 0, SIZE_MAX};
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.length = 6;
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  GLAYINLINE_ParagraphOptions po{};
  po.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  Para ordinary("f\xC2\xAD" "ifi", {span}, po);
  ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
  GLAYINLINE_TextSpan apart = span;
  apart.style.features = &liga;
  apart.style.feature_count = 1;
  Para first("f\xC2\xAD" "ifi", {apart}, po);
  ASSERT_EQ(first.created, GLAYINLINE_OK);
  size_t at_three = 0;
  for (double w = 0.5 * kLetter; w <= 6 * kLetter; w += 0.25 * kLetter) {
    const GLAYINLINE_Paragraph * const compats[2] = {nullptr, ordinary.p};
    for (const GLAYINLINE_Paragraph * compat : compats) {
      Room room;
      room.answer = [w](double top, double, double *) {
        return top < 1 ? std::vector<GLAYINLINE_Segment>{{0, w}} : std::vector<GLAYINLINE_Segment>{};
      };
      GLAYINLINE_FlowOptions o = flow_of(room, GLAYINLINE_FLOW_STOP);
      o.block_limit = 5000;
      o.stop_compatible = compat;
      GLAYINLINE_Layout layout{};
      ASSERT_EQ(glayinline_paragraph_layout_boxes(first.p, &o, &layout, nullptr), GLAYINLINE_OK);
      const size_t stop = layout.next_byte;
      glayinline_layout_free(&layout);
      if (!compat) {
        at_three += stop == 3;
      } else {
        EXPECT_TRUE(stop == 0 || stop == 4 || stop == 6) << "width " << w << " stopped at " << stop;
      }
    }
  }
  EXPECT_GT(at_three, 0u) << "unconstrained, some width ends the line at the hyphenation point";
}

// ---- where a ::first-line stops when the paragraph is balanced (glayinline_first_line_stop) ----

/** The words on each line of a ::first-line (2x) paragraph of `n` four-letter words, `wch` letters wide, composed as the pinned
 *  browsers do it with `text-wrap: balance` (or `wrap` for @p balance false). */
static std::vector<size_t> first_line_words(size_t n, double wch, bool balance, size_t * stop_out = nullptr) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  std::string text;
  for (size_t i = 0; i < n; ++i) text += i ? " AAAA" : "AAAA";
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan plain{}, big{};
  plain.length = text.size();
  plain.style.faces = faces;
  plain.style.face_count = 1;
  plain.style.size = kSize;
  big = plain;
  big.style.size = 2 * kSize;
  GLAYINLINE_ParagraphOptions po{};
  if (balance) po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para ordinary(text, {plain}, po);
  Para first(text, {big}, po);
  EXPECT_EQ(ordinary.created, GLAYINLINE_OK);
  EXPECT_EQ(first.created, GLAYINLINE_OK);
  Room room;
  const double width = wch * kLetter;
  room.answer = [width](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, width}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  size_t stop = 0;
  EXPECT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &o, &stop, nullptr), GLAYINLINE_OK);
  if (stop_out) *stop_out = stop;
  GLAYINLINE_FlowOptions h = o;
  h.end_byte = stop;
  h.stop_compatible = ordinary.p;
  GLAYINLINE_Layout head{};
  EXPECT_EQ(glayinline_paragraph_layout_boxes(first.p, &h, &head, nullptr), GLAYINLINE_OK);
  std::vector<size_t> words;
  if (head.line_count == 0) return words;
  words.push_back((head.lines[0].end - head.lines[0].start + 1) / 5);
  GLAYINLINE_FlowOptions t = o;
  t.start_byte = stop;
  t.line_base = 1;
  t.top = head.lines[0].box.y + head.lines[0].box.height;
  GLAYINLINE_Layout tail{};
  EXPECT_EQ(glayinline_paragraph_layout_boxes(ordinary.p, &t, &tail, nullptr), GLAYINLINE_OK);
  for (size_t i = 0; i < tail.line_count; ++i) words.push_back((tail.lines[i].end - tail.lines[i].start + 1) / 5);
  glayinline_layout_free(&head);
  glayinline_layout_free(&tail);
  return words;
}

TEST(FirstLineStop, ABalancedParagraphWithALargerFirstLineBreaksAsTheBrowsersBreakIt) {
  // Chromium 156.0.8078.47 and Firefox 158.0.1 agree on all fifteen cases of (words, width) tried, a monospace face,
  // `::first-line { font-size: 2em }` and `text-wrap: balance`: the words on each line. (Greedy is what `wrap` gives.)
  // What follows the first line is broken at the narrowest measure that keeps its line count, then greedily (22 words at 39
  // letters: 3/7/7/5, where the paragraph with no first-line style is the variance optimum 8/7/7), as both browsers do.
  struct Case { size_t n; double w; std::vector<size_t> balanced, greedy; };
  const std::vector<Case> cases = {
    {10, 24, {2, 4, 4}, {2, 5, 3}},        {10, 30, {2, 4, 4}, {3, 6, 1}},        {10, 39, {3, 7}, {4, 6}},
    {14, 24, {2, 4, 4, 4}, {2, 5, 5, 2}},  {14, 30, {3, 6, 5}, {3, 6, 5}},  {14, 39, {3, 6, 5}, {4, 8, 2}},
    {18, 24, {2, 4, 4, 4, 4}, {2, 5, 5, 5, 1}}, {18, 30, {3, 5, 5, 5}, {3, 6, 6, 3}}, {18, 39, {4, 7, 7}, {4, 8, 6}},
    {22, 24, {2, 5, 5, 5, 5}, {2, 5, 5, 5, 5}}, {22, 30, {2, 5, 5, 5, 5}, {3, 6, 6, 6, 1}},
    {26, 24, {2, 5, 5, 5, 5, 4}, {2, 5, 5, 5, 5, 4}}, {26, 30, {3, 6, 6, 6, 5}, {3, 6, 6, 6, 5}},
    {22, 39, {3, 7, 7, 5}, {4, 8, 8, 2}}, {26, 39, {4, 8, 8, 6}, {4, 8, 8, 6}},
  };
  size_t agree = 0;
  for (const Case & c : cases) {
    const auto balanced = first_line_words(c.n, c.w, true);
    const auto greedy = first_line_words(c.n, c.w, false);
    EXPECT_EQ(greedy, c.greedy) << "greedy n=" << c.n << " w=" << c.w;
    if (balanced == c.balanced) ++agree;
    else {
      std::string got;
      for (size_t k : balanced) got += std::to_string(k) + "/";
      ADD_FAILURE() << "balanced n=" << c.n << " w=" << c.w << " got " << got;
    }
  }
  EXPECT_EQ(agree, cases.size());
}

TEST(FirstLineStop, TheGreedyStopIsTheAnswerWhereThereIsNothingToBalance) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  const std::string text = "AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA";
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan plain{}, big{};
  plain.length = text.size();
  plain.style.faces = faces;
  plain.style.face_count = 1;
  plain.style.size = kSize;
  big = plain;
  big.style.size = 2 * kSize;
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 30 * kLetter}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_ParagraphOptions balance{};
  balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para first(text, {big}), ordinary_greedy(text, {plain}), ordinary_balanced(text, {plain}, balance);
  size_t stop = 99, balanced_stop = 99;
  ASSERT_EQ(glayinline_first_line_stop(first.p, ordinary_greedy.p, &o, &stop, nullptr), GLAYINLINE_OK);
  GLAYINLINE_FlowOptions g = o;
  GLAYINLINE_Layout head{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(first.p, &g, &head, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(stop, head.lines[0].end) << "an ordinary paragraph that is not balanced leaves the greedy stop";
  ASSERT_EQ(glayinline_first_line_stop(first.p, ordinary_balanced.p, &o, &balanced_stop, nullptr), GLAYINLINE_OK);
  EXPECT_LT(balanced_stop, stop) << "balanced, the first line gives up a word";
  glayinline_layout_free(&head);
  // A forced break ends the first line where it is.
  const std::string forced_text = "AAAA AAAA\nAAAA AAAA AAAA AAAA";
  GLAYINLINE_TextSpan fp = plain, fb = big;
  fp.length = fb.length = forced_text.size();
  Para forced_first(forced_text, {fb}), forced_ordinary(forced_text, {fp}, balance);
  size_t forced_stop = 0;
  ASSERT_EQ(glayinline_first_line_stop(forced_first.p, forced_ordinary.p, &o, &forced_stop, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(forced_stop, 10u);
  // Text that is not the same text is refused.
  Para other("AAAA AAAA", {plain}, balance);
  EXPECT_EQ(glayinline_first_line_stop(first.p, other.p, &o, &stop, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_first_line_stop(nullptr, other.p, &o, &stop, nullptr), GLAYINLINE_ERR_INVALID);
}

TEST(FirstLineStop, MoreThanTenLinesKeepTheirGreedyBreaksAndASpentBudgetKeepsTheGreedyStop) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  std::string text;
  for (int i = 0; i < 60; ++i) text += i ? " AAAA" : "AAAA";
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan plain{}, big{};
  plain.length = text.size();
  plain.style.faces = faces;
  plain.style.face_count = 1;
  plain.style.size = kSize;
  big = plain;
  big.style.size = 2 * kSize;
  GLAYINLINE_ParagraphOptions balance{};
  balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para first(text, {big}, balance), ordinary(text, {plain}, balance);
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 24 * kLetter}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout head{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(first.p, &o, &head, nullptr), GLAYINLINE_OK);
  size_t stop = 0;
  ASSERT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &o, &stop, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(stop, head.lines[0].end) << "more than ten lines: the greedy stop";
  glayinline_layout_free(&head);
  {
    // And no search is made for it: only the greedy layouts ask the boxes.
    Room counted;
    counted.answer = room.answer;
    GLAYINLINE_FlowOptions c = flow_of(counted);
    ASSERT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &c, &stop, nullptr), GLAYINLINE_OK);
    const size_t long_calls = counted.calls;
    Room one_run;
    one_run.answer = room.answer;
    GLAYINLINE_FlowOptions g = flow_of(one_run);
    GLAYINLINE_Layout all{};
    ASSERT_EQ(glayinline_paragraph_layout_boxes(first.p, &g, &all, nullptr), GLAYINLINE_OK);
    glayinline_layout_free(&all);
    EXPECT_LT(long_calls, 4 * one_run.calls) << "greedy layouts of both paragraphs, not a search of candidates";
  }
  // Few words: unconstrained the search moves the stop, and a budget the search would spend leaves the greedy one.
  const std::string few = "AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA";
  GLAYINLINE_TextSpan fp = plain, fb = big;
  fp.length = fb.length = few.size();
  Para few_first(few, {fb}), few_ordinary(few, {fp}, balance);
  size_t free_stop = 0;
  Room thirty;
  thirty.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 30 * kLetter}}; };
  o = flow_of(thirty);
  ASSERT_EQ(glayinline_first_line_stop(few_first.p, few_ordinary.p, &o, &free_stop, nullptr), GLAYINLINE_OK);
  GLAYINLINE_Layout greedy_head{};
  GLAYINLINE_FlowOptions greedy_run = o;
  ASSERT_EQ(glayinline_paragraph_layout_boxes(few_first.p, &greedy_run, &greedy_head, nullptr), GLAYINLINE_OK);
  const size_t greedy_stop = greedy_head.lines[0].end;
  glayinline_layout_free(&greedy_head);
  EXPECT_LT(free_stop, greedy_stop);
  size_t seen_greedy = 0, seen_limit = 0, seen_other = 0;
  for (size_t calls_allowed = 0; calls_allowed <= 80; ++calls_allowed) {
    Room failing;
    failing.answer = [&failing, calls_allowed](double, double, double *) {
      if (failing.calls > calls_allowed) failing.fail = GLAYINLINE_ERR_LIMIT;
      return std::vector<GLAYINLINE_Segment>{{0, 30 * kLetter}};
    };
    GLAYINLINE_FlowOptions f = flow_of(failing);
    size_t capped = 0;
    const GLAYINLINE_Result r = glayinline_first_line_stop(few_first.p, few_ordinary.p, &f, &capped, nullptr);
    if (r == GLAYINLINE_ERR_LIMIT) {
      ++seen_limit;
      EXPECT_EQ(seen_greedy + seen_other, 0u) << "once the greedy layouts fit, the search never turns into an error";
    }
    else if (r == GLAYINLINE_OK && capped == greedy_stop) ++seen_greedy;
    else if (r == GLAYINLINE_OK && capped == free_stop) ++seen_other;
    else ADD_FAILURE() << "after " << calls_allowed << " calls: " << r << " stop " << capped;
  }
  EXPECT_GT(seen_greedy, 0u) << "a callback that gives out inside the search leaves the greedy stop";
  EXPECT_GT(seen_other, 0u) << "one that does not finds the better stop";
  EXPECT_GT(seen_limit, 0u) << "one that gives out in the greedy layouts is an error, not a stop";
}

TEST(FirstLineStop, TheStopIsOneTheOrdinaryParagraphCanBeResumedAtAndAForcedBreakKeepsTheGreedyStop) {
  Fixture font;
  static const GFNT_ShapeFeature liga{GFNT_TAG('l', 'i', 'g', 'a'), 0, 0, SIZE_MAX};
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_ParagraphOptions balance{};
  balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  balance.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  size_t resumed = 0, moved = 0;
  for (size_t words = 3; words <= 9; ++words) {
    std::string text;
    for (size_t i = 0; i < words; ++i) text += i ? " f\xC2\xAD" "ifi" : "f\xC2\xAD" "ifi";
    GLAYINLINE_TextSpan plain{}, apart{};
    plain.length = text.size();
    plain.style.faces = faces;
    plain.style.face_count = 1;
    plain.style.size = kSize;
    apart = plain;
    apart.style.features = &liga;
    apart.style.feature_count = 1;
    apart.style.size = 2 * kSize;
    Para ordinary(text, {plain}, balance), first(text, {apart}, balance);
    ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
    for (double w = 4 * kLetter; w <= 14 * kLetter; w += 0.5 * kLetter) {
      Room room;
      room.answer = [w](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, w}}; };
      GLAYINLINE_FlowOptions o = flow_of(room);
      size_t stop = 0;
      ASSERT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &o, &stop, nullptr), GLAYINLINE_OK);
      GLAYINLINE_FlowOptions t = o;
      t.start_byte = stop;
      t.line_base = 1;
      GLAYINLINE_Layout rest{};
      EXPECT_EQ(glayinline_paragraph_layout_boxes(ordinary.p, &t, &rest, nullptr), GLAYINLINE_OK)
          << "words " << words << " width " << w << " stop " << stop;
      glayinline_layout_free(&rest);
      GLAYINLINE_Layout greedy{};
      GLAYINLINE_FlowOptions g = o;
      g.stop_compatible = ordinary.p;
      ASSERT_EQ(glayinline_paragraph_layout_boxes(first.p, &g, &greedy, nullptr), GLAYINLINE_OK);
      if (greedy.line_count && stop != greedy.lines[0].end) ++moved;
      glayinline_layout_free(&greedy);
      ++resumed;
    }
  }
  EXPECT_GT(resumed, 50u);
  (void)moved;
  {
    // What the search may choose from: the break opportunities of the first line's paragraph that the ordinary one can be resumed at.
    std::string text = "f\xC2\xAD" "ifi f\xC2\xAD" "ifi f\xC2\xAD" "ifi f\xC2\xAD" "ifi";
    GLAYINLINE_TextSpan plain{}, apart{};
    plain.length = text.size();
    plain.style.faces = faces;
    plain.style.face_count = 1;
    plain.style.size = kSize;
    apart = plain;
    apart.style.features = &liga;
    apart.style.feature_count = 1;
    Para ordinary(text, {plain}, balance), first(text, {apart}, balance);
    ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
    double scale = 0;
    size_t out[64], count = 0;
    bool decided = true;
    ASSERT_EQ(glayinline_engine_first_line_candidates(glayinline_engine_of(first.p, &scale),
                  glayinline_engine_of(ordinary.p, &scale), text.size() - 1, out, 64, &count, &decided, nullptr),
        GLAYINLINE_OK);
    EXPECT_FALSE(decided);
    EXPECT_EQ(count, 3u) << "the three spaces; the soft hyphens lie inside the ordinary paragraph's ligature clusters";
    for (size_t i = 0; i < count; ++i) EXPECT_EQ(text[out[i] - 1], ' ') << out[i];
  }
  // A forced break after the first line: the stop is the break, wherever balancing would put it.
  Font mono(latin(), false, 0, 0, {{' ', 500}});
  const GFNT_Face * mf[1] = {mono.face};
  size_t forced_kept = 0, checked = 0;
  for (size_t n = 2; n <= 6; ++n) {
    std::string text;
    for (size_t i = 0; i < n; ++i) text += i ? " AAAA" : "AAAA";
    text += "\nAAAA AAAA AAAA AAAA AAAA AAAA";
    GLAYINLINE_TextSpan plain{}, big{};
    plain.length = text.size();
    plain.style.faces = mf;
    plain.style.face_count = 1;
    plain.style.size = kSize;
    big = plain;
    big.style.size = 2 * kSize;
    GLAYINLINE_ParagraphOptions po{};
    po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
    Para first(text, {big}), ordinary(text, {plain}, po);
    for (double w = 20; w <= 40; w += 2) {
      Room room;
      room.answer = [w](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, w * kLetter}}; };
      GLAYINLINE_FlowOptions o = flow_of(room);
      size_t stop = 0;
      ASSERT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &o, &stop, nullptr), GLAYINLINE_OK);
      GLAYINLINE_Layout head{};
      GLAYINLINE_FlowOptions g = o;
      ASSERT_EQ(glayinline_paragraph_layout_boxes(first.p, &g, &head, nullptr), GLAYINLINE_OK);
      const size_t hard_end = text.find('\n') + 1;
      if (head.lines[0].end == hard_end) {
        ++checked;
        forced_kept += stop == hard_end;
      }
      glayinline_layout_free(&head);
    }
  }
  EXPECT_GT(checked, 0u);
  EXPECT_EQ(forced_kept, checked) << "a first line that ends in a forced break is not moved";
}

// ---- text-wrap: balance of a plain paragraph, against the pinned browsers ----

/** The words on each line of `n` four-letter words in `wch` letters, laid with `style` in one band or in boxes. */
static std::vector<size_t> plain_words(size_t n, double wch, GLAYINLINE_TextWrapStyle style, bool boxes) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  std::string text;
  for (size_t i = 0; i < n; ++i) text += i ? " AAAA" : "AAAA";
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = style;
  Para para(text, {font.face}, po);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Layout layout{};
  if (boxes) layout = lay_boxes(para, {{0, wch * kLetter}});
  else EXPECT_EQ(glayinline_paragraph_layout(para.p, wch * kLetter, &layout, nullptr), GLAYINLINE_OK);
  std::vector<size_t> words;
  for (size_t i = 0; i < layout.line_count; ++i) words.push_back((layout.lines[i].end - layout.lines[i].start + 1) / 5);
  glayinline_layout_free(&layout);
  return words;
}

TEST(TextWrapBalance, AParagraphBreaksAsChromiumBreaksIt) {
  // Chromium 156.0.8078.47, a monospace face and four-letter words: the words on each line with `text-wrap: balance`.
  // Firefox 158.0.1 gives the narrowest measure that keeps the greedy line count, broken greedily, and so differs in seven
  // of these (18/24 gives 5/5/5/3, 22/24 5/5/5/5/2, 22/30 6/6/6/4, 22/39 8/8/6, 26/24 5/5/5/5/5/1, 26/30 6/6/6/6/2 and
  // 26/39 7/7/7/5). The breaking here is the variance optimum, which is Chromium's in 565 of 575 random paragraphs, and
  // where equally even the earlier lines are the longer.
  struct Case { size_t n; double w; std::vector<size_t> words; };
  const std::vector<Case> cases = {
    {10, 24, {5, 5}}, {10, 30, {5, 5}}, {10, 39, {5, 5}}, {14, 24, {5, 5, 4}}, {14, 30, {5, 5, 4}}, {14, 39, {7, 7}},
    {18, 24, {5, 5, 4, 4}}, {18, 30, {6, 6, 6}}, {18, 39, {6, 6, 6}}, {22, 24, {5, 5, 4, 4, 4}}, {22, 30, {6, 6, 5, 5}},
    {22, 39, {8, 7, 7}}, {26, 24, {5, 5, 4, 4, 4, 4}}, {26, 30, {6, 5, 5, 5, 5}}, {26, 39, {7, 7, 6, 6}},
  };
  for (const Case & c : cases) {
    for (const bool boxes : {false, true}) {
      EXPECT_EQ(plain_words(c.n, c.w, GLAYINLINE_TEXT_WRAP_BALANCE, boxes), c.words)
          << "n=" << c.n << " w=" << c.w << (boxes ? " boxes" : " one band");
    }
  }
}

TEST(TextWrapBalance, NeverAddsALineAndNeverOverflowsAndSomeAreMoreEvenThanGreedy) {
  size_t moved = 0;
  for (size_t n = 4; n <= 40; n += 3) {
    for (const double w : {18.0, 24.0, 30.0, 39.0, 51.0}) {
      for (const bool boxes : {false, true}) {
        const auto greedy = plain_words(n, w, GLAYINLINE_TEXT_WRAP_AUTO, boxes);
        const auto balanced = plain_words(n, w, GLAYINLINE_TEXT_WRAP_BALANCE, boxes);
        ASSERT_EQ(balanced.size(), greedy.size()) << n << "/" << w;
        size_t total = 0, most = 0, least = SIZE_MAX, gmost = 0;
        for (size_t k : balanced) { total += k; most = std::max(most, k); least = std::min(least, k); }
        for (size_t k : greedy) gmost = std::max(gmost, k);
        EXPECT_EQ(total, n);
        EXPECT_LE(most, gmost);
        if (greedy.size() <= 10) {
          EXPECT_LE(most - least, 1u) << "equal words: no two lines differ by more than a word, n=" << n << " w=" << w;
        }
        if (balanced != greedy) ++moved;
      }
    }
  }
  EXPECT_GT(moved, 20u);
}

TEST(FirstLineStop, ManyCandidatesOverTenLinesAreNotSearchedAndVerticalTextBalancesAsARowDoes) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  const GFNT_Face * faces[1] = {font.face};
  auto stops = [&](size_t words, double letters, GLAYINLINE_WritingMode mode, size_t * greedy, size_t * calls,
      size_t * greedy_calls) {
    std::string text;
    for (size_t i = 0; i < words; ++i) text += i ? " AAAA" : "AAAA";
    GLAYINLINE_TextSpan plain{}, big{};
    plain.length = text.size();
    plain.style.faces = faces;
    plain.style.face_count = 1;
    plain.style.size = kSize;
    big = plain;
    big.style.size = 2 * kSize;
    GLAYINLINE_ParagraphOptions balance{};
    balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
    balance.writing_mode = mode;
    Para first(text, {big}, balance), ordinary(text, {plain}, balance);
    Room room;
    room.answer = [letters](double, double, double *) {
      return std::vector<GLAYINLINE_Segment>{{0, letters * kLetter}};
    };
    GLAYINLINE_FlowOptions o = flow_of(room);
    size_t stop = 0;
    EXPECT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &o, &stop, nullptr), GLAYINLINE_OK);
    *calls = room.calls;
    Room one;
    one.answer = room.answer;
    GLAYINLINE_FlowOptions g = flow_of(one);
    GLAYINLINE_Layout head{};
    EXPECT_EQ(glayinline_paragraph_layout_boxes(first.p, &g, &head, nullptr), GLAYINLINE_OK);
    *greedy = head.line_count ? head.lines[0].end : 0;
    *greedy_calls = one.calls;
    glayinline_layout_free(&head);
    return stop;
  };
  size_t greedy = 0, calls = 0, greedy_calls = 0;
  // Three hundred words in a hundred and twenty letters is more than ten lines, and the first line (twice the size) has
  // eleven places to stop at: a search of them would lay the rest eleven times over.
  EXPECT_EQ(stops(300, 120, GLAYINLINE_WRITING_HORIZONTAL_TB, &greedy, &calls, &greedy_calls), greedy);
  EXPECT_LT(calls, 4 * greedy_calls) << "no search: the greedy layouts only";
  // The same many words in fewer lines are searched, so the bound above is a measurement of something.
  stops(100, 120, GLAYINLINE_WRITING_HORIZONTAL_TB, &greedy, &calls, &greedy_calls);
  EXPECT_GT(calls, 4 * greedy_calls);
  // The words turned into a column of any vertical mode are the same lengths along it, so they stop where the row does,
  // which is not the greedy stop: the rest of the column is laid from the block position past the first column.
  const size_t horizontal = stops(10, 30, GLAYINLINE_WRITING_HORIZONTAL_TB, &greedy, &calls, &greedy_calls);
  EXPECT_LT(horizontal, greedy);
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_WRITING_VERTICAL_LR,
           GLAYINLINE_WRITING_SIDEWAYS_RL, GLAYINLINE_WRITING_SIDEWAYS_LR}) {
    EXPECT_EQ(stops(10, 30, mode, &greedy, &calls, &greedy_calls), horizontal) << mode;
  }
}

TEST(FirstLineStop, TheRestOfAColumnIsLaidFromTheBlockPositionPastTheFirstColumn) {
  // The room is 30 letters for the first four line thicknesses past where the flow starts, and 18 beyond: the rest laid
  // anywhere but just past the first line would be broken in the narrower room. A column turns the row's lines, so
  // every mode stops where the row does.
  Font font(latin(), false, 0, 0, {{' ', 500}});
  const GFNT_Face * faces[1] = {font.face};
  std::string text;
  for (size_t i = 0; i < 10; ++i) text += i ? " AAAA" : "AAAA";
  auto stop_in = [&](GLAYINLINE_WritingMode mode, std::vector<double> * tops) {
    GLAYINLINE_TextSpan plain{}, big{};
    plain.length = text.size();
    plain.style.faces = faces;
    plain.style.face_count = 1;
    plain.style.size = kSize;
    big = plain;
    big.style.size = 2 * kSize;
    GLAYINLINE_ParagraphOptions balance{};
    balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
    balance.writing_mode = mode;
    Para first(text, {big}, balance), ordinary(text, {plain}, balance);
    Room room;
    const double start = 7000;
    room.answer = [tops, start](double top, double, double *) {
      tops->push_back(top);
      return std::vector<GLAYINLINE_Segment>{{0, (top < start + 4 * 2 * kSize ? 30 : 18) * kLetter}};
    };
    GLAYINLINE_FlowOptions o = flow_of(room);
    o.top = start;
    size_t stop = 0;
    EXPECT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &o, &stop, nullptr), GLAYINLINE_OK);
    return stop;
  };
  std::vector<double> row_tops;
  const size_t row = stop_in(GLAYINLINE_WRITING_HORIZONTAL_TB, &row_tops);
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_WRITING_VERTICAL_LR,
           GLAYINLINE_WRITING_SIDEWAYS_RL, GLAYINLINE_WRITING_SIDEWAYS_LR}) {
    std::vector<double> tops;
    EXPECT_EQ(stop_in(mode, &tops), row) << mode;
    EXPECT_EQ(tops, row_tops) << "the same block positions asked, in the same order: " << mode;
  }
}

TEST(TextWrapBalance, PrettyAndAutoPhraseKeepTheirOwnSearchAndAnIndentedFirstLineKeepsItsBand) {
  // `pretty` is the earlier optimiser, unchanged: for the 26 words at 39 letters it gives 7/6/7/6 where balance gives
  // 7/7/6/6. Balance with `word-break: auto-phrase` keeps that optimiser too, which weighs the phrase breaks.
  EXPECT_EQ(plain_words(26, 39, GLAYINLINE_TEXT_WRAP_PRETTY, false), (std::vector<size_t>{7, 6, 7, 6}));
  // In boxes the exact search spends its node budget on this many words, and the search that does not run out takes
  // over: the same variance of the line widths, with the earlier lines the shorter on a tie, 6/6/7/7, not the greedy 8/8/8/2.
  EXPECT_EQ(plain_words(26, 39, GLAYINLINE_TEXT_WRAP_PRETTY, true), (std::vector<size_t>{6, 6, 7, 7}));
  {
    Font font(latin(), false, 0, 0, {{' ', 500}});
    std::string text;
    for (int i = 0; i < 26; ++i) text += i ? " AAAA" : "AAAA";
    GLAYINLINE_ParagraphOptions po{};
    po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
    po.word_break = GLAYINLINE_WORD_BREAK_AUTO_PHRASE;
    Para para(text, {font.face}, po);
    ASSERT_EQ(para.lay(39 * kLetter), GLAYINLINE_OK);
    std::vector<size_t> words;
    for (size_t i = 0; i < para.layout.line_count; ++i) {
      words.push_back((para.layout.lines[i].end - para.layout.lines[i].start + 1) / 5);
    }
    EXPECT_EQ(words, (std::vector<size_t>{7, 6, 7, 6}));
  }
  // The first line of an indented paragraph is a narrower band, and a balanced paragraph keeps each line's band.
  Font font(latin(), false, 0, 0, {{' ', 500}});
  std::string text;
  for (int i = 0; i < 26; ++i) text += i ? " AAAA" : "AAAA";
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  po.text_indent = 10 * kLetter;
  Para para(text, {font.face}, po);
  ASSERT_EQ(para.lay(39 * kLetter), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].box.x, 10 * kLetter);
  EXPECT_EQ(para.layout.lines[0].box.width, 29 * kLetter);
  EXPECT_EQ(para.layout.lines[1].box.x, 0);
  EXPECT_EQ(para.layout.lines[1].box.width, 39 * kLetter);
  for (size_t i = 0; i < para.layout.line_count; ++i) {
    EXPECT_LE(para.layout.lines[i].extent, para.layout.lines[i].box.width) << i;
  }
}

TEST(TextWrapBalance, EachForcedBreakGroupIsBalancedInItsOwnPlaceAndAutoPhraseInBoxesKeepsTheEarlierSearch) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  std::string group;
  for (int i = 0; i < 26; ++i) group += i ? " AAAA" : "AAAA";
  const std::string text = group + "\n" + group;
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  po.text_indent = 10 * kLetter;
  for (const bool boxes : {false, true}) {
    Para para(text, {font.face}, po);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    GLAYINLINE_Layout layout{};
    if (boxes) layout = lay_boxes(para, {{0, 39 * kLetter}});
    else ASSERT_EQ(glayinline_paragraph_layout(para.p, 39 * kLetter, &layout, nullptr), GLAYINLINE_OK);
    // The first group's first line is the indented one; the second group, after the forced break, is not.
    std::vector<size_t> second;
    bool in_second = false;
    for (size_t i = 0; i < layout.line_count; ++i) {
      if (layout.lines[i].start == group.size() + 1) in_second = true;
      if (in_second && layout.lines[i].end > layout.lines[i].start) {
        second.push_back((layout.lines[i].end - layout.lines[i].start + 1) / 5);
      }
    }
    EXPECT_EQ(second, (std::vector<size_t>{7, 7, 6, 6})) << boxes;
    glayinline_layout_free(&layout);
  }
  std::string words;
  for (int i = 0; i < 26; ++i) words += i ? " AAAA" : "AAAA";
  GLAYINLINE_ParagraphOptions phrase{};
  phrase.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  phrase.word_break = GLAYINLINE_WORD_BREAK_AUTO_PHRASE;
  Para para(words, {font.face}, phrase);
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 39 * kLetter}});
  std::vector<size_t> counts;
  for (size_t i = 0; i < layout.line_count; ++i) counts.push_back((layout.lines[i].end - layout.lines[i].start + 1) / 5);
  EXPECT_EQ(counts, (std::vector<size_t>{7, 7, 6, 6})) << "the exact search spends its budget on this many words; the other does not";
  glayinline_layout_free(&layout);
}

TEST(TextWrapBalance, ABoxFlowWeighsItsLinesWithTabStopsCountedFromTheContainer) {
  // Two segments that start away from the container's edge. Where the tab goes depends on that distance, and so
  // does which of the two ways of breaking is the more even: measured with stops from each segment's own start,
  // the search would end the first line after "A\tAAA " instead.
  Font font(latin(), false, 0, 0, {{' ', 500}});
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  po.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  po.tabs_from_container = true;
  Para para("A\tAAA AAAA", {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double top, double, double *) {
    return std::vector<GLAYINLINE_Segment>{top > 0 ? GLAYINLINE_Segment{960, 4160} : GLAYINLINE_Segment{1440, 3200}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].end, 2u);
  EXPECT_EQ(layout.lines[0].extent, 1120);
  EXPECT_EQ(layout.lines[1].extent, 2560);
  glayinline_layout_free(&layout);
}

TEST(TextWrapBalance, AResumedBoxFlowNarrowsItsMeasureWithTabStopsCountedFromTheContainer) {
  // A flow that starts part way through is balanced by the narrowest measure that keeps its line count, broken
  // greedily. With stops counted from the segment's start instead, the lines come out 1920 and 2560 wide.
  Font font(latin(), false, 0, 0, {{' ', 500}});
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  po.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  po.tabs_from_container = true;
  Para para("AAA AAA\tA AA AAA", {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{640, 3840}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  o.start_byte = 4;
  o.line_base = 1;
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(layout.line_count, 2u);
  EXPECT_EQ(layout.lines[0].end, 10u);
  EXPECT_EQ(layout.lines[0].extent, 2240);
  EXPECT_EQ(layout.lines[1].extent, 1920);
  glayinline_layout_free(&layout);
}

/** The words on each line of `lengths`-letter words, in `wch` letters with `indent` letters of text-indent. */
static std::vector<size_t> words_of_lengths(const std::vector<size_t> & lengths, double wch, double indent,
    GLAYINLINE_TextWrapStyle style, bool boxes) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  std::string text;
  for (size_t i = 0; i < lengths.size(); ++i) text += (i ? " " : "") + std::string(lengths[i], 'A');
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = style;
  po.text_indent = indent * kLetter;
  Para para(text, {font.face}, po);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Layout layout{};
  if (boxes) layout = lay_boxes(para, {{0, wch * kLetter}});
  else EXPECT_EQ(glayinline_paragraph_layout(para.p, wch * kLetter, &layout, nullptr), GLAYINLINE_OK);
  std::vector<size_t> words;
  for (size_t i = 0; i < layout.line_count; ++i) {
    size_t n = 0;
    bool in_word = false;
    for (size_t b = layout.lines[i].start; b < layout.lines[i].end && b < text.size(); ++b) {
      if (text[b] == ' ') in_word = false;
      else if (!in_word) { in_word = true; ++n; }
    }
    words.push_back(n);
  }
  glayinline_layout_free(&layout);
  return words;
}

TEST(TextWrapBalance, WordsOfDifferentLengthsAndAnIndentBreakAsChromiumBreaksThem) {
  // Cases of the WPT text-wrap-balance pages (-002, -003, -text-indent-001), in Chromium 156.0.8078.47 with a monospace
  // face (the words are the pages' own, as letter counts). The indent case shows the objective: the variance of the remaining space (a line's
  // room less its width), which is the variance of the widths only where every line has the same room.
  struct Case { std::vector<size_t> lengths; double w, indent; std::vector<size_t> words; };
  const std::vector<Case> cases = {
    {{3, 3, 3, 3, 3, 3}, 20, 0, {3, 3}},                              // 123 567 901 / 345 789 123
    {{3, 8, 5, 3, 6, 4, 3, 4, 3}, 35, 0, {4, 5}},                     // The quickest brown fox / jumped over the lazy dog
    {{2, 2, 1, 2, 2, 1, 2}, 10, 5, {1, 3, 3}},                        // 01 / 34 6 89 / 12 3 56
  };
  for (const Case & c : cases) {
    for (const bool boxes : {false, true}) {
      EXPECT_EQ(words_of_lengths(c.lengths, c.w, c.indent, GLAYINLINE_TEXT_WRAP_BALANCE, boxes), c.words)
          << "w=" << c.w << " indent=" << c.indent << (boxes ? " boxes" : " one band");
    }
  }
}

TEST(TextWrapBalance, AResumedFlowKeepsTheHyphensOfItsNarrowestMeasureBreaking) {
  Font font(latin_hyphen_ascii_only());
  std::string text;
  for (int i = 0; i < 24; ++i) text += "A\xC2\xAD";
  GLAYINLINE_ParagraphOptions po = {};
  po.hyphens = GLAYINLINE_HYPHENS_MANUAL;
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para(text, {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  // Resumed after two letters, 22 left, in nine letters of room: greedy is 8/8/6 (a hyphen ends each of the first two). The
  // narrowest measure that keeps three lines is eight wide, 7/7/8: a hyphen ends the first two and the last needs none.
  GLAYINLINE_Layout layout = lay_boxes(para, {{0, 9 * kLetter}}, 6);
  ASSERT_EQ(layout.line_count, 3u);
  size_t hyphens = 0;
  std::vector<size_t> letters;
  for (size_t i = 0; i < layout.line_count; ++i) {
    letters.push_back((layout.lines[i].end - layout.lines[i].start) / 3);
    for (size_t k = 0; k < layout.lines[i].run_count; ++k) {
      hyphens += layout.lines[i].runs[k].hyphen ? layout.lines[i].runs[k].glyph_count : 0u;
    }
  }
  EXPECT_EQ(letters, (std::vector<size_t>{7, 7, 8}));
  EXPECT_EQ(hyphens, 2u);
  glayinline_layout_free(&layout);
}

TEST(TextWrapBalance, AResumedFlowWithBoxesOfDifferentWidthsFitsEveryLineItsBox) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  std::string text;
  for (int i = 0; i < 26; ++i) text += i ? " AAAA" : "AAAA";
  GLAYINLINE_ParagraphOptions po{};
  po.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Para para(text, {font.face}, po);
  Room room;
  // The first box is wide and the later ones narrow, so the narrowest measure is limited by the narrow ones.
  room.answer = [](double top, double, double *) {
    return std::vector<GLAYINLINE_Segment>{{0, (top < 1 ? 39 : 30) * kLetter}};
  };
  GLAYINLINE_FlowOptions o = flow_of(room);
  o.start_byte = 10;
  o.line_base = 1;
  GLAYINLINE_Layout layout{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
  ASSERT_GE(layout.line_count, 3u);
  size_t words = 0;
  for (size_t i = 0; i < layout.line_count; ++i) {
    EXPECT_LE(layout.lines[i].extent, layout.lines[i].box.width) << i;
    words += (layout.lines[i].end - layout.lines[i].start + 1) / 5;
  }
  EXPECT_EQ(words, 24u);
  glayinline_layout_free(&layout);
}

// CSS Text 4, hanging-punctuation: a hanging glyph's advance is a negative margin, so it takes no room in
// the fit, the line's extent or its alignment, and is ink overflow. Neither pinned browser has the property,
// so the specification's text and its WPT pages are the oracle (`css-text/hanging-punctuation/`).
namespace {
struct Hang {
  Font font{{'a', 'b', ' ', '"', '(', ')', ',', '.', 0x300C, 0x300D, 0x65E5}, false, 0, 0, {{' ', 250}}};
  GLAYINLINE_ParagraphOptions options{};
  explicit Hang(unsigned mode) { options.hanging_punctuation = mode; }
  double extent(const std::string & text, double width, size_t line = 0) {
    Para para(text, {font.face}, options);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    EXPECT_GT(para.layout.line_count, line);
    return para.layout.line_count > line ? para.layout.lines[line].extent : -1;
  }
  size_t lines(const std::string & text, double width) {
    Para para(text, {font.face}, options);
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    return para.layout.line_count;
  }
  double first_x(const std::string & text, double width) {
    Para para(text, {font.face}, options);
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    return para.layout.lines[0].runs[0].glyphs[0].x;
  }
};
}  // namespace

TEST(LayoutHangingPunctuation, FirstHangsAnOpeningMarkOffTheStartEdgeOfTheFirstLineOnly) {
  Hang off(GLAYINLINE_HANGING_NONE), first(GLAYINLINE_HANGING_FIRST);

  EXPECT_EQ(off.extent("(ab", GLAYINLINE_UNBOUNDED), 3 * kLetter);
  EXPECT_EQ(first.extent("(ab", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(off.first_x("(ab", GLAYINLINE_UNBOUNDED), 0);
  EXPECT_EQ(first.first_x("(ab", GLAYINLINE_UNBOUNDED), -kLetter);   // ink overflow, before the edge
  EXPECT_EQ(first.first_x("(ab", GLAYINLINE_UNBOUNDED) + kLetter, 0);
  // It is what lets the line fit; the mark is not counted.
  EXPECT_EQ(off.lines("(a b", 2 * kLetter + kSpace), 2u);
  EXPECT_EQ(first.lines("(a b", 2 * kLetter + kSpace), 1u);
  // A quote and an ideographic bracket hang as well; a letter and a closing mark do not.
  EXPECT_EQ(first.extent("\"ab", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(first.extent("「" "ab", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(first.extent("ab", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(first.extent(")ab", GLAYINLINE_UNBOUNDED), 3 * kLetter);
  // Only the first line of the block starts with a hanging glyph: a mark that starts a later line is kept.
  EXPECT_EQ(first.extent("ab\n(ab", GLAYINLINE_UNBOUNDED, 1), 3 * kLetter);
  // At most one character hangs at an edge.
  EXPECT_EQ(first.extent("((ab", GLAYINLINE_UNBOUNDED), 3 * kLetter);
}

TEST(LayoutHangingPunctuation, LastHangsAClosingMarkOffTheEndOfTheLastLineOnly) {
  Hang last(GLAYINLINE_HANGING_LAST);

  EXPECT_EQ(last.extent("ab)", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(last.extent("ab\"", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(last.extent("ab」", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  // An opening mark and a stop are not what `last` hangs.
  EXPECT_EQ(last.extent("ab(", GLAYINLINE_UNBOUNDED), 3 * kLetter);
  EXPECT_EQ(last.extent("ab.", GLAYINLINE_UNBOUNDED), 3 * kLetter);
  // A line that is not the last keeps its mark; spaces and a forced break at the end of the last do not move it.
  EXPECT_EQ(last.extent("ab) \nab", GLAYINLINE_UNBOUNDED, 0), 3 * kLetter);
  EXPECT_EQ(last.extent("ab)  ", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(last.extent("ab)\n", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  // It lets the last line fit.
  EXPECT_EQ(last.lines("a b)", 2 * kLetter + kSpace), 1u);
  EXPECT_EQ(Hang(GLAYINLINE_HANGING_NONE).lines("a b)", 2 * kLetter + kSpace), 2u);
}

TEST(LayoutHangingPunctuation, ForceEndHangsAStopOrCommaAtTheEndOfEveryLineAndAllowEndOnlyWhatDoesNotFit) {
  Hang force(GLAYINLINE_HANGING_FORCE_END), allow(GLAYINLINE_HANGING_ALLOW_END);

  EXPECT_EQ(force.extent("ab.", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(force.extent("ab,", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(force.extent("ab) ", GLAYINLINE_UNBOUNDED), 3 * kLetter);   // not a stop
  // Every line, not only the last.
  EXPECT_EQ(force.extent("ab.\nab", GLAYINLINE_UNBOUNDED, 0), 2 * kLetter);
  EXPECT_EQ(force.extent("ab. ab", 3 * kLetter, 0), 2 * kLetter);
  EXPECT_EQ(force.lines("ab.", 2 * kLetter), 1u);
  // allow-end: it hangs when it would not fit, and only by what does not fit.
  EXPECT_EQ(allow.extent("ab.", GLAYINLINE_UNBOUNDED), 3 * kLetter);
  EXPECT_EQ(allow.extent("ab.", 3 * kLetter), 3 * kLetter);
  EXPECT_EQ(allow.lines("ab.", 2 * kLetter), 1u);
  EXPECT_EQ(allow.extent("ab.", 2 * kLetter), 2 * kLetter);
  EXPECT_EQ(allow.extent("ab.", 2 * kLetter + kLetter / 2), 2 * kLetter + kLetter / 2);   // only the part that does not fit hangs
  // The mode that is not set hangs nothing.
  EXPECT_EQ(Hang(GLAYINLINE_HANGING_FIRST).extent("ab.", GLAYINLINE_UNBOUNDED), 3 * kLetter);
}

TEST(LayoutHangingPunctuation, BothEdgesAndTheIntrinsicSizesFollowTheHangingGlyphs) {
  Hang both(GLAYINLINE_HANGING_FIRST | GLAYINLINE_HANGING_LAST | GLAYINLINE_HANGING_FORCE_END);
  Para para("(ab)", {both.font.face}, both.options);
  double width = -1;

  EXPECT_EQ(both.extent("(ab)", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  ASSERT_EQ(glayinline_paragraph_max_content(para.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter);
  Para stop("ab.", {both.font.face}, both.options);
  ASSERT_EQ(glayinline_paragraph_max_content(stop.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter);
  ASSERT_EQ(glayinline_paragraph_min_content(stop.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter);
  Para words("ab. ab", {both.font.face}, both.options);
  ASSERT_EQ(glayinline_paragraph_min_content(words.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 2 * kLetter);
  Para allow("ab.", {Hang(0).font.face}, Hang(GLAYINLINE_HANGING_ALLOW_END).options);
  ASSERT_EQ(glayinline_paragraph_max_content(allow.p, &width), GLAYINLINE_OK);
  EXPECT_EQ(width, 3 * kLetter);   // a conditional hang does not shrink an intrinsic size
}

TEST(LayoutHangingPunctuation, ARightToLeftLineHangsOffTheSidesTheTextStartsAndEndsAt) {
  Font font({0x5D0, 0x5D1, '(', ')'});
  GLAYINLINE_ParagraphOptions options{};
  options.direction = GFNT_BIDI_RTL;
  double first_x = 0;
  auto edges = [&](const std::string & text, unsigned mode, double * lo, double * hi, double * extent) {
    options.hanging_punctuation = mode;
    Para para(text, {font.face}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(10 * kLetter), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 1u);
    *lo = 1e9;
    *hi = -1e9;
    for (size_t r = 0; r < para.layout.lines[0].run_count; ++r) {
      const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[r];
      for (size_t g = 0; g < run.glyph_count; ++g) {
        *lo = std::min<double>(*lo, run.glyphs[g].x);
        *hi = std::max<double>(*hi, run.glyphs[g].x + run.glyphs[g].advance);
      }
    }
    *extent = para.layout.lines[0].extent;
    {
      const GLAYINLINE_LineRun & tail = para.layout.lines[0].runs[para.layout.lines[0].run_count - 1];
      first_x = tail.glyphs[tail.glyph_count - 1].x;
    }
  };
  double lo, hi, extent;

  // The first character of a right-to-left line is at its right edge: the mark hangs past it.
  edges("\u05D0\u05D1(", GLAYINLINE_HANGING_NONE, &lo, &hi, &extent);
  EXPECT_EQ(extent, 3 * kLetter);
  edges("(\u05D0\u05D1", GLAYINLINE_HANGING_FIRST, &lo, &hi, &extent);
  EXPECT_EQ(extent, 2 * kLetter);
  EXPECT_EQ(lo, 8 * kLetter);    // the two letters fill the right end of the line; the mark is placed at its edge, past it
  EXPECT_EQ(hi, 10 * kLetter);
  EXPECT_EQ(first_x, 10 * kLetter);   // the hanging mark is not moved: it starts at the edge and overflows it
  // The last character is at the left edge: the mark hangs before it.
  edges("\u05D0\u05D1)", GLAYINLINE_HANGING_LAST, &lo, &hi, &extent);
  EXPECT_EQ(extent, 2 * kLetter);
  EXPECT_EQ(lo, 7 * kLetter);    // before the left end of the text, which starts at 8 letters
}

TEST(LayoutHangingPunctuation, RoomBetweenTheGlyphAndTheEdgeKeepsItWhereItIs) {
  Hang first(GLAYINLINE_HANGING_FIRST | GLAYINLINE_HANGING_LAST);
  std::vector<GLAYINLINE_TextSpan> spans(2);
  const GFNT_Face * faces[1] = {first.font.face};

  spans[0].length = 1;                 // "(" with padding before it, in its own box
  spans[0].style.faces = faces;
  spans[0].style.face_count = 1;
  spans[0].style.size = kSize;
  spans[1].length = 2;
  spans[1].style.faces = faces;
  spans[1].style.face_count = 1;
  spans[1].style.size = kSize;
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(spans[0], 0, 0, 1, kLetter)};
  Para padded("(ab", spans, boxed(boxes, first.options));
  ASSERT_EQ(padded.created, GLAYINLINE_OK);
  ASSERT_EQ(padded.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(padded.layout.lines[0].extent, 4 * kLetter);
}

TEST(LayoutHangingPunctuation, BalanceScoresTheLinesWithTheirHangingGlyphsLeftOut) {
  Hang off(GLAYINLINE_HANGING_NONE), force(GLAYINLINE_HANGING_FORCE_END);
  auto starts = [&](Hang & h) {
    h.options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
    Para para("aaa. aaa. a aa", {h.font.face}, h.options);
    EXPECT_EQ(para.lay(11 * kLetter), GLAYINLINE_OK);
    std::vector<std::pair<size_t, double>> lines;
    for (size_t i = 0; i < para.layout.line_count; ++i) lines.push_back({para.layout.lines[i].start, para.layout.lines[i].extent});
    return lines;
  };
  using L = std::vector<std::pair<size_t, double>>;

  // Without hanging the lines are 4 and 8 letters wide; with it the stops take no room, so 7.5 and 3.5 is the
  // more even split of the same text.
  EXPECT_EQ(starts(off), (L{{0, 4 * kLetter}, {5, 8 * kLetter}}));
  EXPECT_EQ(starts(force), (L{{0, 7.5 * kLetter}, {10, 3.5 * kLetter}}));
}

TEST(LayoutHangingPunctuation, AHardBreakAfterTheLastMarkLeavesItTheLast) {
  Hang last(GLAYINLINE_HANGING_LAST);
  last.options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  EXPECT_EQ(last.extent("ab)\n", GLAYINLINE_UNBOUNDED), 2 * kLetter);
  EXPECT_EQ(last.extent("ab)\ncd", GLAYINLINE_UNBOUNDED, 0), 3 * kLetter);
}

namespace {

// A paragraph of one span laid out unbounded, with the span's direction override as given: the first line's extent and
// the x of its first glyph in visual order.
struct MixedHang {
  Font font{{0x5D0, 0x5D1, 'a', 'b', ' ', '(', ')', '.', ','}};
  double extent = -1, first_x = 0, last_x = 0;
  size_t lines = 0;

  MixedHang(const std::string & text, unsigned mode, GFNT_BidiDirection dir, GLAYINLINE_SpanDirection override_dir,
      double width = GLAYINLINE_UNBOUNDED) {
    GLAYINLINE_ParagraphOptions options{};
    GLAYINLINE_TextSpan span{};
    const GFNT_Face * faces[1] = {font.face};

    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    if (override_dir != GLAYINLINE_SPAN_DIRECTION_PARAGRAPH) {
      span.style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_OVERRIDE;
      span.style.direction = override_dir;
    }
    options.hanging_punctuation = mode;
    options.direction = dir;
    Para para(text, std::vector<GLAYINLINE_TextSpan>{span}, options);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    lines = para.layout.line_count;
    if (lines) {
      const GLAYINLINE_Line & line = para.layout.lines[0];
      extent = line.extent;
      first_x = line.runs[0].glyphs[0].x;
      const GLAYINLINE_LineRun & run = line.runs[line.run_count - 1];
      last_x = run.glyphs[run.glyph_count - 1].x;
    }
  }
};

}  // namespace

TEST(LayoutHangingPunctuation, TheMarkAtTheVisualEdgeHangsWhateverItsDirection) {
  const GLAYINLINE_SpanDirection rtl = GLAYINLINE_SPAN_DIRECTION_RTL, ltr = GLAYINLINE_SPAN_DIRECTION_LTR;
  const unsigned both = GLAYINLINE_HANGING_FIRST | GLAYINLINE_HANGING_LAST;

  // ")ab(" under a right-to-left override in a left-to-right paragraph is drawn "(ba)": the opening mark is at the
  // start edge and the closing one at the end edge, though each is the other end of the text.
  MixedHang both_edges(")ab(", both, GFNT_BIDI_LTR, rtl);
  EXPECT_EQ(both_edges.extent, 2 * kLetter);
  EXPECT_EQ(both_edges.first_x, -kLetter);
  EXPECT_EQ(both_edges.last_x, 2 * kLetter);   // the closing mark, past the line's end
  // Where the marks are at the wrong edges for what they are, nothing hangs: "(ab" is drawn "ba(", "ab)" ")ba".
  EXPECT_EQ(MixedHang("(ab", both, GFNT_BIDI_LTR, rtl).extent, 3 * kLetter);
  EXPECT_EQ(MixedHang("ab)", both, GFNT_BIDI_LTR, rtl).extent, 3 * kLetter);
  // And with the mode that names an edge, only that edge: first alone leaves the closing mark in the line.
  EXPECT_EQ(MixedHang(")ab(", GLAYINLINE_HANGING_FIRST, GFNT_BIDI_LTR, rtl).extent, 3 * kLetter);
  EXPECT_EQ(MixedHang(")ab(", GLAYINLINE_HANGING_LAST, GFNT_BIDI_LTR, rtl).extent, 3 * kLetter);
  // A right-to-left paragraph with a left-to-right override: the start edge is on the right.
  MixedHang rtl_paragraph(")ab(", both, GFNT_BIDI_RTL, ltr);
  EXPECT_EQ(rtl_paragraph.extent, 2 * kLetter);
  // A stop after right-to-left text in a left-to-right paragraph is at a level of its own and drawn at the end edge.
  EXPECT_EQ(MixedHang("אב.", GLAYINLINE_HANGING_FORCE_END, GFNT_BIDI_LTR, GLAYINLINE_SPAN_DIRECTION_PARAGRAPH).extent,
      2 * kLetter);
  // Under an override the same stop's end of the text is the start edge, and the one before the letters the end edge.
  EXPECT_EQ(MixedHang("אב,", GLAYINLINE_HANGING_FORCE_END, GFNT_BIDI_LTR, rtl).extent, 3 * kLetter);
  EXPECT_EQ(MixedHang(".אב", GLAYINLINE_HANGING_FORCE_END, GFNT_BIDI_LTR, rtl).extent, 2 * kLetter);
}

TEST(LayoutHangingPunctuation, PaddingBetweenAMarkAndTheVisualEdgeKeepsItInTheLine) {
  Font font({0x5D0, 0x5D1, 'a', 'b', ' ', '(', ')', '.', ','});
  const std::string text = ")ab(";
  const GFNT_Face * faces[1] = {font.face};
  // Drawn "(ba)" under the override: the padding is after the opening mark in the text, which is before it on the
  // screen, between it and the start edge, so it does not hang; the closing mark at the other edge still does.
  for (int side = 0; side < 2; ++side) {
    GLAYINLINE_TextSpan spans[2]{};
    GLAYINLINE_ParagraphOptions options{};

    for (auto & span : spans) {
      span.style.faces = faces;
      span.style.face_count = 1;
      span.style.size = kSize;
      span.style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_OVERRIDE;
      span.style.direction = GLAYINLINE_SPAN_DIRECTION_RTL;
    }
    spans[0].length = 3;
    spans[1].length = 1;
    // side 0: padding after the "(" in the text (screen left of it); side 1: before it (between it and the "b").
    options.hanging_punctuation = GLAYINLINE_HANGING_FIRST | GLAYINLINE_HANGING_LAST;
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(spans[1], 0, spans[0].length, spans[0].length + spans[1].length,
        side == 0 ? 0 : kLetter, side == 0 ? kLetter : 0)};
    boxes[0].direction = GFNT_BIDI_RTL;
    Para para(text, std::vector<GLAYINLINE_TextSpan>{spans[0], spans[1]}, boxed(boxes, options));
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    // Four letters and a letter's padding, less what hangs: the closing mark always, the opening one only when the
    // padding is not between it and the edge.
    EXPECT_NEAR(para.layout.lines[0].extent, side == 0 ? 4 * kLetter : 3 * kLetter, 1e-6) << side;
  }
}

TEST(LayoutHangingPunctuation, PaddingOnTheFarSideOfAHangingMarkStaysInTheLine) {
  Hang first(GLAYINLINE_HANGING_FIRST);
  GLAYINLINE_TextSpan spans[2]{};
  const GFNT_Face * faces[1] = {first.font.face};

  for (auto & span : spans) {
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  spans[0].length = 1;                 // "(" with padding after it, in its own box
  spans[1].length = 2;
  const std::vector<GLAYINLINE_InlineBox> after = {box_of(spans[0], 0, 0, 1, 0, kLetter)};
  Para para("(ab", std::vector<GLAYINLINE_TextSpan>{spans[0], spans[1]}, boxed(after, first.options));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  // The mark hangs and the padding after it does not: a letter, the padding and two more, less the mark.
  EXPECT_EQ(para.layout.lines[0].extent, 3 * kLetter);
  // The same at the end edge: a closing mark with padding before it.
  Hang last(GLAYINLINE_HANGING_LAST);
  spans[0].length = 2;
  spans[1].length = 1;
  const std::vector<GLAYINLINE_InlineBox> before = {box_of(spans[1], 0, 2, 3, kLetter)};
  Para tail("ab)", std::vector<GLAYINLINE_TextSpan>{spans[0], spans[1]}, boxed(before, last.options));
  ASSERT_EQ(tail.created, GLAYINLINE_OK);
  ASSERT_EQ(tail.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(tail.layout.lines[0].extent, 3 * kLetter);
}

TEST(LayoutHangingPunctuation, ABadSetOfModesIsRefused) {
  Hang bad(GLAYINLINE_HANGING_FORCE_END | GLAYINLINE_HANGING_ALLOW_END), unknown(16);

  EXPECT_NE(Para("ab", {bad.font.face}, bad.options).created, GLAYINLINE_OK);
  EXPECT_NE(Para("ab", {unknown.font.face}, unknown.options).created, GLAYINLINE_OK);
}

namespace {
struct RubyRows {
  Font font{latin()};
  const GFNT_Face * faces[1] = {font.face};
  std::vector<GLAYINLINE_Annotation> items;
  void add(size_t start, size_t end, const char * text, GLAYINLINE_AnnotationPosition position) {
    GLAYINLINE_Annotation a{};
    a.base_start = start;
    a.base_end = end;
    a.kind = GLAYINLINE_ANNOTATION_RUBY;
    a.position = position;
    a.style.faces = faces;
    a.style.face_count = 1;
    a.style.size = kSize;
    a.text = text;
    a.text_length = strlen(text);
    a.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
    a.group_break = true;
    items.push_back(a);
  }
};
}  // namespace

// An object after a letter takes the room a wider annotation over it makes, as a letter would.
TEST(LayoutRubyObject, AnObjectAwayFromTheLineStartMovesByItsBaseAlignment) {
  Font font{latin()};
  for (GLAYINLINE_AnnotationAlign align : {GLAYINLINE_ANNOTATION_ALIGN_CENTER, GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND}) {
    RubyRows rows;
    rows.add(1, 4, "xxxxxxxx", GLAYINLINE_ANNOTATION_OVER);
    rows.items[0].align = align;
    static int identity;
    GLAYINLINE_InlineObject object{};
    object.advance = 2 * kLetter;
    object.ascent = 640;
    object.user = &identity;
    GLAYINLINE_TextSpan letter = plain_span(font, 1), placeholder = plain_span(font, 3);
    placeholder.style.inline_object = &object;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = rows.items.data();
    options.annotation_count = 1;
    Para para("a\xEF\xBF\xBC", {letter, placeholder}, options);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.lines[0].run_count, 2u);
    const GLAYINLINE_PlacedGlyph & glyph = para.layout.lines[0].runs[1].glyphs[0];
    // The annotation is six letters wider than the object, half of that on each side.
    EXPECT_EQ(glyph.pen_x, kLetter);
    EXPECT_EQ(glyph.x, kLetter + 3 * kLetter);
    EXPECT_EQ(glyph.space_before, 3 * kLetter);
    EXPECT_EQ(glyph.natural_advance, 2 * kLetter);
  }
}

// An annotation's own vertical-align moves its text in its track from its container's strut: up for a positive length.
TEST(LayoutRubyShift, AnAnnotationsBaselineShiftRaisesItsText) {
  int form = 0;   // its text in its own style, in a span, or in a span in a box
  auto baseline = [&form](double shift, double * track_height) {
    GLAYINLINE_TextSpan span{};
    GLAYINLINE_InlineBox box{};
    RubyRows rows;
    rows.add(0, 2, "x", GLAYINLINE_ANNOTATION_OVER);
    if (shift != 0) {
      rows.items[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
      rows.items[0].style.baseline_shift_value = shift;
    }
    if (form) {
      span.length = 1;
      span.style = rows.items[0].style;
      span.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_NONE;
      rows.items[0].spans = &span;
      rows.items[0].span_count = 1;
    }
    if (form == 2) {
      box.end = 1;
      box.style = span.style;
      rows.items[0].boxes = &box;
      rows.items[0].box_count = 1;
    }
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = rows.items.data();
    options.annotation_count = rows.items.size();
    Para para("ab", {rows.faces[0]}, options);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    *track_height = line.annotations[0].box.height;
    // The baseline's height above the base's.
    return line.baseline - line.annotations[0].runs[0].glyphs[0].pen_y;
  };
  for (form = 0; form < 3; form++) {
    SCOPED_TRACE(form);
    double plain_track, raised_track, lowered_track;
    const double plain = baseline(0, &plain_track);
    EXPECT_EQ(baseline(64, &raised_track), plain + 64);
    EXPECT_EQ(raised_track, plain_track + 64);
    // Lowered, the text stays where the strut has it and the track grows toward the base, so it stands higher by as much.
    EXPECT_EQ(baseline(-64, &lowered_track), plain);
    EXPECT_EQ(lowered_track, plain_track + 64);
  }
}

// Merged annotations with content are joined as spans, which the one shift moves once.
TEST(LayoutRubyShift, AMergedAnnotationWithContentIsShiftedOnce) {
  auto raised = [](double shift) {
    RubyRows rows;
    rows.add(0, 1, "xx", GLAYINLINE_ANNOTATION_OVER);
    rows.add(1, 2, "xx", GLAYINLINE_ANNOTATION_OVER);
    GLAYINLINE_InlineBox box{};
    box.end = 2;
    for (GLAYINLINE_Annotation & a : rows.items) {
      a.merge = true;
      if (shift != 0) {
        a.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
        a.style.baseline_shift_value = shift;
      }
    }
    box.style = rows.items[0].style;
    box.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_NONE;
    rows.items[0].boxes = &box;
    rows.items[0].box_count = 1;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = rows.items.data();
    options.annotation_count = rows.items.size();
    Para para("ab", {rows.faces[0]}, options);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    std::vector<double> heights;
    for (size_t i = 0; i < line.annotations[0].run_count; i++) {
      heights.push_back(line.baseline - line.annotations[0].runs[i].glyphs[0].pen_y);
    }
    return heights;
  };
  const std::vector<double> plain = raised(0), moved = raised(64);
  ASSERT_EQ(plain.size(), moved.size());
  for (size_t i = 0; i < plain.size(); i++) EXPECT_EQ(moved[i], plain[i] + 64) << i;
}

// White space between two bases is of their segment: their merged annotations are still one text over both.
TEST(LayoutRubyShift, AnnotationsMergeOverWhiteSpaceBetweenBases) {
  RubyRows rows;
  rows.add(0, 1, "xx", GLAYINLINE_ANNOTATION_OVER);
  rows.add(2, 3, "xx", GLAYINLINE_ANNOTATION_OVER);
  for (size_t i = 0; i < rows.items.size(); i++) {
    rows.items[i].merge = true;
    rows.items[i].group_break = false;
    rows.items[i].base_box = i + 2;
  }
  // The ruby's box and its two bases'.
  const GLAYINLINE_TextSpan span = plain_span(rows.font, 3);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 3), box_of(span, 1, 0, 1), box_of(span, 1, 2, 3)};
  GLAYINLINE_ParagraphOptions options = boxed(boxes);
  const GLAYINLINE_TextSpan one = plain_span(rows.font, 1);
  options.annotations = rows.items.data();
  options.annotation_count = rows.items.size();
  Para para("a b", {one, one, one}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 1u);
  ASSERT_EQ(line.annotations[0].run_count, 1u);
  EXPECT_EQ(line.annotations[0].runs[0].glyph_count, 4u);
  // Between other text they are apart.
  Para apart("acb", {one, one, one}, options);
  ASSERT_EQ(apart.created, GLAYINLINE_OK);
  ASSERT_EQ(apart.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(apart.layout.lines[0].annotation_count, 2u);
  // A forced break at the white space divides the merged annotation, each part over its own base.
  Para broken("a\nb", {one, one, one}, options);
  ASSERT_EQ(broken.created, GLAYINLINE_OK);
  ASSERT_EQ(broken.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(broken.layout.line_count, 2u);
  for (size_t l = 0; l < 2; l++) {
    ASSERT_EQ(broken.layout.lines[l].annotation_count, 1u) << l;
    ASSERT_EQ(broken.layout.lines[l].annotations[0].run_count, 1u) << l;
    EXPECT_EQ(broken.layout.lines[l].annotations[0].runs[0].glyph_count, 2u) << l;
  }
}

// Inter-annotation white space set as the annotations beside it is one text with them where they merge, whatever
// ruby_em_leading does to their line height and not to its own.
TEST(LayoutRubyShift, AnnotationsMergeWithTheWhiteSpaceBetweenThem) {
  for (const bool em : {false, true}) {
    RubyRows rows;
    rows.add(0, 1, "xx", GLAYINLINE_ANNOTATION_OVER);
    rows.add(1, 2, " ", GLAYINLINE_ANNOTATION_OVER);
    rows.add(2, 3, "xx", GLAYINLINE_ANNOTATION_OVER);
    for (size_t i = 0; i < rows.items.size(); i++) {
      rows.items[i].merge = true;
      rows.items[i].group_break = false;
      rows.items[i].style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
      rows.items[i].style.line_height.value = rows.items[i].style.size;
    }
    rows.items[1].white_space = true;
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = rows.items.data();
    options.annotation_count = rows.items.size();
    options.ruby_em_leading = em;
    const GLAYINLINE_TextSpan one = plain_span(rows.font, 1);
    Para para("a b", {one, one, one}, options);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << em;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << em;
    EXPECT_EQ(para.layout.lines[0].annotation_count, 1u) << em;
  }
}

// CSS Ruby 1, `ruby-position: alternate`: the levels on one base alternate between over and under.
// Firefox 158.0.1 lays these out the same way (Chromium 156 drops the declaration): three `alternate` levels are over, under,
// over; `alternate under` is under, over, under; `alternate` after an `under` level is over.
TEST(LayoutRubyAlternate, LevelsOnOneBaseAlternateStartingOverOrUnder) {
  using P = GLAYINLINE_AnnotationPosition;
  auto positions = [](const std::vector<P> & asked) {
    RubyRows rows;
    for (P p : asked) rows.add(0, 2, "x", p);
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = rows.items.data();
    options.annotation_count = rows.items.size();
    Para para("AB", {rows.font.face}, options);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    std::vector<P> got;
    for (size_t i = 0; i < para.layout.lines[0].annotation_count; ++i) got.push_back(para.layout.lines[0].annotations[i].position);
    return got;
  };
  const P O = GLAYINLINE_ANNOTATION_OVER, U = GLAYINLINE_ANNOTATION_UNDER;
  const P A = GLAYINLINE_ANNOTATION_ALTERNATE, AU = GLAYINLINE_ANNOTATION_ALTERNATE_UNDER;

  EXPECT_EQ(positions({A}), (std::vector<P>{O}));
  EXPECT_EQ(positions({AU}), (std::vector<P>{U}));
  EXPECT_EQ(positions({A, A, A}), (std::vector<P>{O, U, O}));
  EXPECT_EQ(positions({AU, AU, AU}), (std::vector<P>{U, O, U}));
  // After the first level `over` and `under` make no difference: it follows the level before it.
  EXPECT_EQ(positions({A, AU}), (std::vector<P>{O, U}));
  EXPECT_EQ(positions({AU, A}), (std::vector<P>{U, O}));
  // An explicit level is the one the next alternates from.
  EXPECT_EQ(positions({U, A, A}), (std::vector<P>{U, O, U}));
  EXPECT_EQ(positions({O, A}), (std::vector<P>{O, U}));
  // Other bases start again.
  RubyRows rows;
  rows.add(0, 1, "x", A);
  rows.add(1, 2, "y", A);
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = rows.items.data();
  options.annotation_count = 2;
  Para para("AB", {rows.font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].annotations[0].position, O);
  EXPECT_EQ(para.layout.lines[0].annotations[1].position, O);
  // A base containing another is not the same base, though both end at one place.
  RubyRows nested;
  nested.add(0, 2, "x", A);
  nested.add(0, 1, "y", A);
  nested.add(1, 2, "z", A);
  options.annotations = nested.items.data();
  options.annotation_count = 3;
  Para inner("AB", {nested.font.face}, options);
  ASSERT_EQ(inner.created, GLAYINLINE_OK);
  ASSERT_EQ(inner.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(inner.layout.lines[0].annotation_count, 3u);
  for (size_t i = 0; i < 3; i++) EXPECT_EQ(inner.layout.lines[0].annotations[i].position, O) << i;
}

TEST(LayoutRubyAlternate, AnEmphasisMarkOrAValueBeyondTheEnumIsRefused) {
  RubyRows rows;
  rows.add(0, 1, "x", GLAYINLINE_ANNOTATION_ALTERNATE);
  rows.items[0].kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  rows.items[0].text = nullptr;
  rows.items[0].text_length = 0;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = rows.items.data();
  options.annotation_count = 1;
  EXPECT_NE(Para("AB", {rows.font.face}, options).created, GLAYINLINE_OK);
  rows.items[0].kind = GLAYINLINE_ANNOTATION_RUBY;
  rows.items[0].text = "x";
  rows.items[0].text_length = 1;
  rows.items[0].position = static_cast<GLAYINLINE_AnnotationPosition>(GLAYINLINE_ANNOTATION_ALTERNATE_UNDER + 1);
  EXPECT_NE(Para("AB", {rows.font.face}, options).created, GLAYINLINE_OK);
}

// CSS Ruby 1, `ruby-merge: auto`: the same as separate when every annotation fits over its base, merged otherwise.
TEST(LayoutRubyMerge, AutoIsSeparateWhileEveryAnnotationFitsItsBaseAndMergedWhenOneIsWider) {
  auto count = [](const char * first, const char * second, bool autoed, bool merged = false) {
    RubyRows rows;
    rows.add(0, 1, first, GLAYINLINE_ANNOTATION_OVER);
    rows.add(1, 2, second, GLAYINLINE_ANNOTATION_OVER);
    for (auto & a : rows.items) {
      a.merge_auto = autoed;
      a.merge = merged;
    }
    GLAYINLINE_ParagraphOptions options{};
    options.annotations = rows.items.data();
    options.annotation_count = 2;
    Para para("AB", {rows.font.face}, options);
    if (para.created != GLAYINLINE_OK) return size_t(99);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    return para.layout.lines[0].annotation_count;
  };

  EXPECT_EQ(count("x", "y", true), 2u);     // each fits its base: as separate
  EXPECT_EQ(count("xx", "y", true), 1u);    // the first is wider than its base: merged
  EXPECT_EQ(count("x", "yy", true), 1u);    // the second is
  EXPECT_EQ(count("xx", "yy", false), 2u);  // not asked: always separate
  EXPECT_EQ(count("x", "y", false, true), 1u);   // merge: merged whatever the widths
  EXPECT_EQ(count("x", "y", true, true), 99u);   // merge and auto together are refused
}

TEST(LayoutRubyMerge, AutoIsForRubyOnly) {
  RubyRows rows;
  rows.add(0, 1, "x", GLAYINLINE_ANNOTATION_OVER);
  rows.items[0].kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  rows.items[0].text = nullptr;
  rows.items[0].text_length = 0;
  rows.items[0].mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = rows.items.data();
  options.annotation_count = 1;
  EXPECT_EQ(Para("AB", {rows.font.face}, options).created, GLAYINLINE_OK);
  rows.items[0].merge_auto = true;
  EXPECT_NE(Para("AB", {rows.font.face}, options).created, GLAYINLINE_OK);
}

TEST(LayoutRubyMerge, AutoLeavesAnAnnotationWithNothingToMergeWithAndOneTheMergeDoesNotReach) {
  RubyRows rows;
  rows.add(0, 1, "xx", GLAYINLINE_ANNOTATION_OVER);   // wider than its base, but alone
  rows.add(1, 2, "y", GLAYINLINE_ANNOTATION_OVER);    // not auto
  rows.items[0].merge_auto = true;
  GLAYINLINE_ParagraphOptions options{};
  options.annotations = rows.items.data();
  options.annotation_count = 2;
  Para para("AB", {rows.font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].annotation_count, 2u);
}

// The search that does not run out: a paragraph too long for the exact search is optimised too, in a flow with a
// callback for its bands and in a flow of boxes, and a word wider than the line or a line narrower than any letter
// is laid as the greedy breaking lays it.
namespace {
std::vector<size_t> callback_words(const std::string & text, double width, GLAYINLINE_TextWrapStyle style, bool * ok) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = style;
  Para para(text, {font.face}, options);
  GLAYINLINE_Layout flow{};
  FlowBands context;
  context.offset = false;
  context.width = width;
  GLAYINLINE_LineConstraint constraint{&context, flow_band};
  std::vector<size_t> words;

  *ok = para.created == GLAYINLINE_OK
      && glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr) == GLAYINLINE_OK;
  for (size_t i = 0; *ok && i < flow.line_count; ++i) {
    size_t n = 0;
    for (size_t b = flow.lines[i].start; b < flow.lines[i].end; ++b) n += text[b] == ' ';
    words.push_back(n + (flow.lines[i].end == text.size() || text[flow.lines[i].end - 1] != ' ' ? 1 : 0));
  }
  glayinline_layout_free(&flow);
  return words;
}

std::string many_words(size_t count, size_t length) {
  std::string text;
  for (size_t i = 0; i < count; ++i) text += (i ? " " : "") + std::string(length, 'A');
  return text;
}
}  // namespace

TEST(TextWrapBudget, ALongParagraphInACallbackFlowIsBalancedAndPrettyWrappedNotLeftGreedy) {
  bool ok = false;
  // 26 words at 39 letters are 8/8/8/2 greedily. Balance gives the browsers' 7/7/6/6; pretty the same widths with the
  // earlier lines the shorter.
  EXPECT_EQ(callback_words(many_words(26, 4), 39 * kLetter, GLAYINLINE_TEXT_WRAP_AUTO, &ok), (std::vector<size_t>{8, 8, 8, 2}));
  ASSERT_TRUE(ok);
  EXPECT_EQ(callback_words(many_words(26, 4), 39 * kLetter, GLAYINLINE_TEXT_WRAP_BALANCE, &ok), (std::vector<size_t>{7, 7, 6, 6}));
  ASSERT_TRUE(ok);
  EXPECT_EQ(callback_words(many_words(26, 4), 39 * kLetter, GLAYINLINE_TEXT_WRAP_PRETTY, &ok), (std::vector<size_t>{6, 6, 7, 7}));
  ASSERT_TRUE(ok);
}

TEST(TextWrapBudget, AWordWiderThanTheLineAndALineNarrowerThanALetterAreLaidAsTheGreedyBreakingLaysThem) {
  bool ok = false;
  // A word of 50 letters among 4-letter ones, in 39: it overflows on a line of its own, and what is around it is still
  // searched, with no crash and no more lines than the greedy breaking makes.
  std::string text = many_words(13, 4) + " " + std::string(50, 'A') + " " + many_words(13, 4);
  const auto greedy = callback_words(text, 39 * kLetter, GLAYINLINE_TEXT_WRAP_AUTO, &ok);
  ASSERT_TRUE(ok);
  for (auto style : {GLAYINLINE_TEXT_WRAP_BALANCE, GLAYINLINE_TEXT_WRAP_PRETTY}) {
    const auto words = callback_words(text, 39 * kLetter, style, &ok);
    ASSERT_TRUE(ok);
    EXPECT_EQ(words.size(), greedy.size());
    EXPECT_NE(std::find(words.begin(), words.end(), size_t(1)), words.end()) << "the long word is alone on its line";
  }
  // Narrower than any letter: every word on its own line, however many there are.
  const std::string narrow = many_words(40, 4);
  for (auto style : {GLAYINLINE_TEXT_WRAP_AUTO, GLAYINLINE_TEXT_WRAP_BALANCE, GLAYINLINE_TEXT_WRAP_PRETTY}) {
    const auto words = callback_words(narrow, kLetter / 2, style, &ok);
    ASSERT_TRUE(ok);
    EXPECT_EQ(words.size(), 40u);
  }
}

TEST(TextWrapBudget, BoxesTooLongForTheExactSearchAreSearchedToo) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  const std::string text = many_words(42, 4);
  auto lines = [&](GLAYINLINE_TextWrapStyle style, double width, bool phrase) {
    GLAYINLINE_ParagraphOptions options{};
    options.text_wrap_style = style;
    if (phrase) options.word_break = GLAYINLINE_WORD_BREAK_AUTO_PHRASE;
    Para para(text, {font.face}, options);
    GLAYINLINE_Layout layout = lay_boxes(para, {{0, width}});
    std::vector<size_t> words;
    for (size_t i = 0; i < layout.line_count; ++i) words.push_back((layout.lines[i].end - layout.lines[i].start + 1) / 5);
    glayinline_layout_free(&layout);
    return words;
  };
  const auto greedy = lines(GLAYINLINE_TEXT_WRAP_AUTO, 39 * kLetter, false);
  const auto pretty = lines(GLAYINLINE_TEXT_WRAP_PRETTY, 39 * kLetter, false);

  ASSERT_EQ(greedy.size(), pretty.size());
  EXPECT_NE(greedy, pretty);
  EXPECT_LT(*std::max_element(pretty.begin(), pretty.end()) - *std::min_element(pretty.begin(), pretty.end()),
      *std::max_element(greedy.begin(), greedy.end()) - *std::min_element(greedy.begin(), greedy.end()));
  // A line narrower than any letter: one word on each line, searched or not.
  EXPECT_EQ(lines(GLAYINLINE_TEXT_WRAP_PRETTY, kLetter / 2, false).size(), 42u);
  EXPECT_EQ(lines(GLAYINLINE_TEXT_WRAP_BALANCE, kLetter / 2, true).size(), 42u);
}

namespace {
/** Every line a letter or two narrower than the one before it, by the line's block position. */
struct Narrowing {
  double line_height = 1;
  double wide = 40 * kLetter;
  double step = 2 * kLetter;
  double room_at(double top) const {
    const double index = std::floor(top / line_height + 0.5);
    return wide - index * step;
  }
};

GLAYINLINE_Result narrowing_band(void * context, double top, double, GLAYINLINE_Band * out) {
  const auto & n = *static_cast<Narrowing *>(context);
  out->start = 0;
  out->width = n.room_at(top);
  out->next_top = 0;
  return GLAYINLINE_OK;
}

struct Evenness {
  std::vector<double> slack, advance;
  size_t lines = 0;
  bool ok = false;
  std::vector<bool> hyphen_ok;   ///< For each line that ends after a soft hyphen: whether its last run says so.
  double slack_spread() const { return *std::max_element(slack.begin(), slack.end()) - *std::min_element(slack.begin(), slack.end()); }
  double advance_spread() const { return *std::max_element(advance.begin(), advance.end()) - *std::min_element(advance.begin(), advance.end()); }
};

Evenness narrowing_lines(const std::string & text, GLAYINLINE_TextWrapStyle style, bool boxes) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  GLAYINLINE_ParagraphOptions options{};
  options.text_wrap_style = style;
  Para para(text, {font.face}, options);
  Narrowing narrowing;
  Evenness result;
  GLAYINLINE_Layout layout{};

  {
    Para probe(text, {font.face});
    if (probe.lay(40 * kLetter) != GLAYINLINE_OK) return result;
    narrowing.line_height = probe.layout.lines[0].box.height;
  }
  if (boxes) {
    Room room;
    room.answer = [&](double top, double, double *) {
      return std::vector<GLAYINLINE_Segment>{{0, narrowing.room_at(top)}};
    };
    GLAYINLINE_FlowOptions o = flow_of(room);
    if (glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr) != GLAYINLINE_OK) return result;
  }
  else {
    GLAYINLINE_LineConstraint constraint{&narrowing, narrowing_band};
    if (glayinline_paragraph_layout_flow(para.p, &constraint, &layout, nullptr) != GLAYINLINE_OK) return result;
  }
  result.lines = layout.line_count;
  for (size_t i = 0; i < layout.line_count; ++i) {
    const auto & line = layout.lines[i];
    result.advance.push_back(line.extent);
    result.slack.push_back(narrowing.room_at(line.box.y) - line.extent);
    if (line.end >= 2 && (unsigned char)text[line.end - 2] == 0xC2 && (unsigned char)text[line.end - 1] == 0xAD) {
      result.hyphen_ok.push_back(line.run_count && line.runs[line.run_count - 1].hyphen);
    }
  }
  glayinline_layout_free(&layout);
  result.ok = true;
  return result;
}
}  // namespace

// Where the lines have unequal room, balance evens what is left in each line and pretty the width of each; the search
// that does not run out does the same as the exact one, in a flow with a callback and in a flow of boxes.
TEST(TextWrapBudget, LinesOfUnequalRoomAreBalancedByTheSpaceLeftAndPrettyWrappedByTheirWidth) {
  const std::string text = many_words(42, 4);

  for (const bool boxes : {false, true}) {
    const Evenness greedy = narrowing_lines(text, GLAYINLINE_TEXT_WRAP_AUTO, boxes);
    const Evenness balance = narrowing_lines(text, GLAYINLINE_TEXT_WRAP_BALANCE, boxes);
    const Evenness pretty = narrowing_lines(text, GLAYINLINE_TEXT_WRAP_PRETTY, boxes);

    ASSERT_TRUE(greedy.ok && balance.ok && pretty.ok) << boxes;
    EXPECT_EQ(balance.lines, greedy.lines) << boxes;
    EXPECT_EQ(pretty.lines, greedy.lines) << boxes;
    EXPECT_GT(greedy.slack_spread(), 20 * kLetter) << "greedy leaves the last line nearly empty";
    EXPECT_LE(balance.slack_spread(), 5 * kLetter) << boxes;   // a word is five letters: as even as the words allow
    EXPECT_LE(pretty.advance_spread(), 10 * kLetter) << boxes;
    // Pretty is not balance: where the room differs, the widths that are even leave the space left uneven.
    EXPECT_GT(pretty.slack_spread(), balance.slack_spread()) << boxes;
  }
}

TEST(TextWrapBudget, ALineThatEndsAtAHyphenationPointInTheSearchThatDoesNotRunOutKeepsItsHyphen) {
  std::string text;
  for (int i = 0; i < 42; ++i) text += std::string(i ? " " : "") + "AAA\xC2\xAD" "AAA";
  for (const bool boxes : {false, true}) {
    const Evenness balance = narrowing_lines(text, GLAYINLINE_TEXT_WRAP_BALANCE, boxes);

    ASSERT_TRUE(balance.ok);
    ASSERT_FALSE(balance.hyphen_ok.empty()) << "no line breaks inside a word, so this tests nothing";
    for (const bool hyphen : balance.hyphen_ok) EXPECT_TRUE(hyphen) << boxes;
  }
}

TEST(TextWrapBudget, ATallWordKeepsItsBoxAHeightItHadWhenTheSearchThatDoesNotRunOutMovesWords) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  const std::string text = many_words(42, 4);
  const GFNT_Face * faces[1] = {font.face};

  // The tall word is every few words in turn and the lines are a few widths: wherever the even breaking would put it
  // on a line whose box is shorter than it, the greedy lines are kept, and no line runs into the next.
  for (size_t word = 1; word < 42; word += 4) {
    for (const double letters : {37.0, 39.0, 41.0}) {
      const size_t at = word * 5;
      std::vector<GLAYINLINE_TextSpan> spans(3);
      const size_t lengths[3] = {at, 4, text.size() - at - 4};

      for (int i = 0; i < 3; ++i) {
        spans[i].length = lengths[i];
        spans[i].style.faces = faces;
        spans[i].style.face_count = 1;
        spans[i].style.size = i == 1 ? 2 * kSize : kSize;
      }
      size_t asked[2] = {0, 0};
      GLAYINLINE_Layout layout{};
      for (int pass = 0; pass < 2; ++pass) {
        GLAYINLINE_ParagraphOptions options{};
        options.text_wrap_style = pass ? GLAYINLINE_TEXT_WRAP_PRETTY : GLAYINLINE_TEXT_WRAP_AUTO;
        Para para(text, spans, options);
        ASSERT_EQ(para.created, GLAYINLINE_OK);
        Room room;
        std::map<double, double> last_height;
        room.answer = [&](double top, double height, double *) {
          ++asked[pass];
          last_height[top] = height;
          return std::vector<GLAYINLINE_Segment>{{0, letters * kLetter}};
        };
        GLAYINLINE_FlowOptions o = flow_of(room);
        glayinline_layout_free(&layout);
        layout = {};
        ASSERT_EQ(glayinline_paragraph_layout_boxes(para.p, &o, &layout, nullptr), GLAYINLINE_OK);
        for (size_t i = 0; i < layout.line_count; ++i) {
          EXPECT_NEAR(last_height[layout.lines[i].box.y], layout.lines[i].box.height, 1e-6)
              << "word " << word << " in " << letters << " letters, line " << i << ": its box was last asked for another height";
        }
      }
      // A box that came out taller than it was asked for would be asked for again.
      EXPECT_EQ(asked[1], asked[0]) << "word " << word << " in " << letters << " letters";
      for (size_t i = 0; i + 1 < layout.line_count; ++i) {
        EXPECT_LE(layout.lines[i].box.y + layout.lines[i].box.height, layout.lines[i + 1].box.y + 1e-6)
            << "word " << word << " in " << letters << " letters: line " << i << " runs into the next";
      }
      glayinline_layout_free(&layout);
    }
  }
}

TEST(LayoutInlineSizing, StretchMakesTheBoxFillItsLineBoxLessTheExtentsOnEachSide) {
  Font font({'a', 'b', ' '});
  std::vector<GLAYINLINE_TextSpan> spans(1);
  const GFNT_Face * faces[1] = {font.face};

  spans[0].length = 5;
  spans[0].style.faces = faces;
  spans[0].style.face_count = 1;
  spans[0].style.size = kSize;
  spans[0].style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 3 * kSize};   // taller than the text: the line box is the larger
  Para para("ab ab", spans);
  GLAYINLINE_Rect r[4], normal;
  size_t count = 0;

  ASSERT_EQ(para.lay(2 * kLetter + 1), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Rect box0 = para.layout.lines[0].box, box1 = para.layout.lines[1].box;

  // Normal is what a selection covers.
  ASSERT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, GLAYINLINE_INLINE_SIZING_NORMAL, 9, 9, r, 4, &count), GLAYINLINE_OK);
  ASSERT_EQ(count, 2u);
  ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 5, &normal, 1, &count), GLAYINLINE_OK);
  EXPECT_EQ(r[0].y, normal.y);
  EXPECT_EQ(r[0].height, normal.height);
  // Stretch is the line box, on each line.
  ASSERT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, GLAYINLINE_INLINE_SIZING_STRETCH, 0, 0, r, 4, &count), GLAYINLINE_OK);
  ASSERT_EQ(count, 2u);
  EXPECT_EQ(r[0].y, box0.y);
  EXPECT_EQ(r[0].height, box0.height);
  EXPECT_EQ(r[1].y, box1.y);
  EXPECT_EQ(r[1].height, box1.height);
  EXPECT_EQ(r[0].width, 2 * kLetter + kSpace);   // the pieces along the line are what the text covers
  // What lies between the margin edge and the content area comes off each side.
  ASSERT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, GLAYINLINE_INLINE_SIZING_STRETCH, 100, 30, r, 4, &count), GLAYINLINE_OK);
  EXPECT_NEAR(r[0].y, box0.y + 100, 0.5);
  EXPECT_NEAR(r[0].height, box0.height - 130, 1);
  // More than the line box leaves a zero-thick area, not a negative one.
  ASSERT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, GLAYINLINE_INLINE_SIZING_STRETCH, box0.height, box0.height, r, 4, &count), GLAYINLINE_OK);
  EXPECT_EQ(r[0].height, 0);
  // A range on the second line only, and an empty range.
  ASSERT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 3, 5, GLAYINLINE_INLINE_SIZING_STRETCH, 0, 0, r, 4, &count), GLAYINLINE_OK);
  ASSERT_EQ(count, 1u);
  EXPECT_EQ(r[0].y, box1.y);
  ASSERT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 3, 3, GLAYINLINE_INLINE_SIZING_STRETCH, 0, 0, r, 4, &count), GLAYINLINE_OK);
  EXPECT_EQ(count, 0u);
  // Bad arguments.
  EXPECT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, GLAYINLINE_INLINE_SIZING_STRETCH, -1, 0, r, 4, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, GLAYINLINE_INLINE_SIZING_STRETCH, 0, NAN, r, 4, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, (GLAYINLINE_InlineSizing)2, 0, 0, r, 4, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_inline_box_rects(para.p, &para.layout, 0, 5, GLAYINLINE_INLINE_SIZING_NORMAL, -1, NAN, r, 4, &count), GLAYINLINE_OK);
}

namespace {
// The text-fit factors of `text` laid in `width`, with the given keywords.
std::vector<double> fit_factors(const std::string & text, double width, GLAYINLINE_TextFitMode mode, GLAYINLINE_TextFitScope scope,
    double limit = 0, GLAYINLINE_ParagraphOptions options = {}, double letter_spacing = 0) {
  Font font({'a', 'b', ' '});
  std::vector<GLAYINLINE_TextSpan> spans(1);
  const GFNT_Face * faces[1] = {font.face};

  spans[0].length = text.size();
  spans[0].style.faces = faces;
  spans[0].style.face_count = 1;
  spans[0].style.size = kSize;
  spans[0].style.letter_spacing = letter_spacing;
  Para para(text, spans, options);
  size_t count = 0;
  std::vector<double> out;

  EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, mode, scope, limit, nullptr, 0, &count), GLAYINLINE_OK);
  out.resize(count);
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, mode, scope, limit, out.data(), count, &count), GLAYINLINE_OK);
  return out;
}
using V = std::vector<double>;
// The factors are of the layout's whole 26.6 units, so they are the ratios to a part in a few hundred.
void expect_near(const V & actual, const V & expected) {
  ASSERT_EQ(actual.size(), expected.size());
  for (size_t i = 0; i < actual.size(); ++i) EXPECT_NEAR(actual[i], expected[i], 1e-2) << i;
}
constexpr auto kGrow = GLAYINLINE_TEXT_FIT_GROW;
constexpr auto kShrink = GLAYINLINE_TEXT_FIT_SHRINK;
constexpr auto kNone = GLAYINLINE_TEXT_FIT_NONE;
constexpr auto kConsistent = GLAYINLINE_TEXT_FIT_CONSISTENT;
constexpr auto kPerLine = GLAYINLINE_TEXT_FIT_PER_LINE;
constexpr auto kPerLineAll = GLAYINLINE_TEXT_FIT_PER_LINE_ALL;
}  // namespace

TEST(LayoutTextFit, AFactorIsTheRatioThatMakesTheScalablePartsFillTheRoom) {
  // "ab" is 2 letters in a room of 4: the text can double. It is 4 in a room of 2: it can halve.
  EXPECT_EQ(fit_factors("ab", 4 * kLetter, kGrow, kConsistent), (V{2.0}));
  EXPECT_EQ(fit_factors("abab", 2 * kLetter, kShrink, kConsistent), (V{0.5}));
  // `grow` does not shrink, `shrink` does not grow, and `none` does neither.
  EXPECT_EQ(fit_factors("abab", 2 * kLetter, kGrow, kConsistent), (V{1.0}));
  EXPECT_EQ(fit_factors("ab", 4 * kLetter, kShrink, kConsistent), (V{1.0}));
  EXPECT_EQ(fit_factors("ab", 4 * kLetter, kNone, kConsistent), (V{1.0}));
}

TEST(LayoutTextFit, ThePercentageLimitsTheFactorOnTheSideTheKeywordMoves) {
  EXPECT_EQ(fit_factors("ab", 4 * kLetter, kGrow, kConsistent, 1.5), (V{1.5}));
  EXPECT_EQ(fit_factors("abab", 2 * kLetter, kShrink, kConsistent, 0.75), (V{0.75}));
  // A limit on the wrong side of 100% is no limit, as the specification says.
  EXPECT_EQ(fit_factors("ab", 4 * kLetter, kGrow, kConsistent, 0.5), (V{2.0}));
  EXPECT_EQ(fit_factors("abab", 2 * kLetter, kShrink, kConsistent, 1.5), (V{0.5}));
  // A limit the factor does not reach changes nothing.
  EXPECT_EQ(fit_factors("ab", 4 * kLetter, kGrow, kConsistent, 3.0), (V{2.0}));
  EXPECT_EQ(fit_factors("abab", 2 * kLetter, kShrink, kConsistent, 0.25), (V{0.5}));
}

TEST(LayoutTextFit, ConsistentTakesTheSmallestFactorAndPerLineEachLinesOwn) {
  // "abab" and "ab" in 1500 (a room of 4.6875 letters): the lines have 1280 and 640 of text, so 1.171875 and 2.34375.
  const double first = (1280.0 + 220) / 1280, second = (640.0 + 860) / 640;

  expect_near(fit_factors("abab ab", 1500, kGrow, kConsistent), V{first, first});
  expect_near(fit_factors("abab ab", 1500, kGrow, kPerLineAll), V{first, second});
  // The last line of the block is left alone by `per-line`.
  expect_near(fit_factors("abab ab", 1500, kGrow, kPerLine), V{first, 1.0});
  // So is a line that ends at a forced break.
  GLAYINLINE_ParagraphOptions pre_line{};
  pre_line.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  EXPECT_EQ(fit_factors("ab\nab\nab", 1500, kGrow, kPerLine, 0, pre_line), (V{1.0, 1.0, 1.0}));
  EXPECT_EQ(fit_factors("ab\nab", 1280, kGrow, kPerLineAll, 0, pre_line), (V{2.0, 2.0}));
}

TEST(LayoutTextFit, AHangingSpaceCountsAsRoomAndFixedSpacingIsNotScaled) {
  // "ab ab" in 1000 breaks after the space; the space hangs, so the first line's 640 of text has 360 of room.
  EXPECT_NEAR(fit_factors("ab ab", 1000, kGrow, kPerLineAll)[0], (640.0 + 360) / 640, 1e-2);
  // Letter-spacing is a length: of the 680 the line measures, 40 are not scaled, so the room is 1280 - 680 = 600 and
  // the scalable text is 640.
  EXPECT_NEAR(fit_factors("ab", 4 * kLetter, kGrow, kConsistent, 0, {}, 20)[0], (640.0 + 600) / 640, 1e-2);
}

TEST(LayoutTextFit, TheFactorsAreWhatTheyAreWhateverTheCapacity) {
  Font font({'a', 'b', ' '});
  Para para("abab ab", {font.face});
  size_t count = 0;
  double one = -1;

  ASSERT_EQ(para.lay(1500), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_layout_text_fit(para.p, &para.layout, kGrow, kConsistent, 0, &one, 1, &count), GLAYINLINE_OK);
  EXPECT_EQ(count, 2u);
  EXPECT_NEAR(one, (1280.0 + 220) / 1280, 1e-2);   // the smallest of both lines, though only one is written
  // Bad arguments.
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, (GLAYINLINE_TextFitMode)3, kConsistent, 0, &one, 1, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, kGrow, (GLAYINLINE_TextFitScope)3, 0, &one, 1, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, kGrow, kConsistent, -1, &one, 1, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, kGrow, kConsistent, NAN, &one, 1, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, kGrow, kConsistent, 0, nullptr, 1, &count), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_text_fit(para.p, &para.layout, kGrow, kConsistent, 0, &one, 1, nullptr), GLAYINLINE_ERR_INVALID);
}

TEST(LayoutTextFit, TheTextAutospaceGapIsScaledWithTheText) {
  Font font({0x6C34, 0x65E5, 'A', '1'});
  Para para("日A", {font.face});
  size_t count = 0;
  double factor = 0;

  // The text is 640 and the gap an eighth of an em (40) after the ideograph: 680 of scalable parts in a room of 1360.
  ASSERT_EQ(para.lay(2 * 680), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_layout_text_fit(para.p, &para.layout, kGrow, kConsistent, 0, &factor, 1, &count), GLAYINLINE_OK);
  EXPECT_NEAR(factor, 2.0, 1e-2);
}

namespace {
struct AlignedLetter {
  Font body_font, letter_font;
  const GFNT_Face * body_faces[1], * letter_faces[1];
  GLAYINLINE_TextStyle body{}, letter{};
  AlignedLetter(const std::vector<std::pair<const char *, int16_t>> & body_base, const std::vector<std::pair<const char *, int16_t>> & letter_base,
      const char * script)
      : body_font(latin(), false, 0, 0, {}, body_base.empty() ? std::vector<glayinlinetest::Table>{} : std::vector<glayinlinetest::Table>{base_table(body_base, script)}),
        letter_font(latin(), false, 0, 0, {}, letter_base.empty() ? std::vector<glayinlinetest::Table>{} : std::vector<glayinlinetest::Table>{base_table(letter_base, script)}) {
    body_faces[0] = body_font.face;
    letter_faces[0] = letter_font.face;
    body.faces = body_faces;
    body.face_count = 1;
    body.size = kSize;
    letter = body;
    letter.faces = letter_faces;
  }
  GLAYINLINE_InitialLetterBox box(GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline, size_t lines, size_t sink = 0) {
    GLAYINLINE_InitialLetterBox out{};
    EXPECT_EQ(glayinline_initial_letter_box_aligned(&body, &letter, align, pitch, first_baseline, lines, sink, &out, nullptr), GLAYINLINE_OK);
    return out;
  }
};
}  // namespace

TEST(InitialLetterAlign, AlphabeticIsWhatTheOriginalFunctionDoes) {
  AlignedLetter a({}, {}, "hani");
  GLAYINLINE_InitialLetterBox plain{};

  ASSERT_EQ(glayinline_initial_letter_box(&a.body, &a.letter, 20, 15, 3, 2, &plain, nullptr), GLAYINLINE_OK);
  const auto aligned = a.box(GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, 20, 15, 3, 2);
  EXPECT_EQ(aligned.size, plain.size);
  EXPECT_EQ(aligned.baseline, plain.baseline);
  EXPECT_EQ(aligned.extent, plain.extent);
}

TEST(InitialLetterAlign, IdeographicUsesTheCharacterFaceEdgesOfEachFaceAndTheAscentAndDescentWithout) {
  // No BASE table: the ascent (0.8 em) and descent (0.2 em) stand in, so the span is a whole em in both.
  AlignedLetter plain({}, {}, "hani");
  auto b = plain.box(GLAYINLINE_INITIAL_LETTER_ALIGN_IDEOGRAPHIC, 20, 15, 2);
  EXPECT_NEAR(b.size, kSize + 20, 1e-9);
  EXPECT_NEAR(b.baseline, 15 + 20 + 0.2 * kSize - 0.2 * b.size, 1e-9);
  // The body's own icft/icfb (0.88 and -0.12 em) and a letter face with others (0.9 and -0.3 em, 1.2 em between them).
  AlignedLetter based({{"icfb", -120}, {"icft", 880}}, {{"icfb", -300}, {"icft", 900}}, "hani");
  b = based.box(GLAYINLINE_INITIAL_LETTER_ALIGN_IDEOGRAPHIC, 20, 15, 2);
  EXPECT_NEAR(b.size, (20 + kSize) / 1.2, 1e-9);
  EXPECT_NEAR(b.baseline, 15 + 20 + 0.12 * kSize - 0.3 * b.size, 1e-9);
  EXPECT_EQ(b.extent, 40);
}

TEST(InitialLetterAlign, HangingHangsFromTheHangingBaselineOrASixthTenthsEmWithoutOne) {
  AlignedLetter fallback({}, {}, "deva");
  auto b = fallback.box(GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 20, 15, 2);
  EXPECT_NEAR(b.size, (20 + 0.6 * kSize) / 0.6, 1e-9);
  EXPECT_NEAR(b.baseline, 15 + 20, 1e-9);   // the alphabetic baseline is the under point
  AlignedLetter based({{"hang", 700}}, {{"hang", 750}}, "deva");
  b = based.box(GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 20, 15, 2);
  EXPECT_NEAR(b.size, (20 + 0.7 * kSize) / 0.75, 1e-9);
  EXPECT_NEAR(b.baseline, 15 + 20, 1e-9);
}

TEST(InitialLetterAlign, LeadingMeetsTheLetterEdgesToTheBodysHalfLeadingEdges) {
  AlignedLetter a({}, {}, "hani");
  // The body's ascent 0.8 em and descent 0.2 em in a pitch of 1000 have 1000 - 640 = 360 of leading, half on each side.
  const auto b = a.box(GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING, 1000, 100, 2);
  EXPECT_NEAR(b.size, (1000 + 0.8 * kSize + 180 + 0.2 * kSize + 180) / 1.0, 1e-9);
  EXPECT_NEAR(b.baseline, 100 + 1000 + 0.2 * kSize + 180 - 0.2 * b.size, 1e-9);
}

TEST(InitialLetterAlign, ABadAlignmentOrAFaceWithoutAHeightIsRefused) {
  AlignedLetter a({}, {}, "hani");
  GLAYINLINE_InitialLetterBox out{};

  EXPECT_EQ(glayinline_initial_letter_box_aligned(&a.body, &a.letter, (GLAYINLINE_InitialLetterAlign)4, 20, 15, 2, 0, &out, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_initial_letter_box_aligned(&a.body, nullptr, GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 20, 15, 2, 0, &out, nullptr), GLAYINLINE_ERR_INVALID);
  // A hanging baseline at the baseline itself leaves the letter no height between its points.
  AlignedLetter flat({{"hang", 700}}, {{"hang", 0}}, "deva");
  EXPECT_EQ(glayinline_initial_letter_box_aligned(&flat.body, &flat.letter, GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 20, 15, 2, 0, &out, nullptr), GLAYINLINE_ERR_INVALID);
}

namespace {
// The exclusion of one letter "A", a square of ink 32 to 288 across and 0 to 448 up at the size kSize, its baseline at 500.
struct WrapLetter {
  Font font{{'A'}, true};
  Para para{"A", {font.face}};
  GLAYINLINE_InitialLetterWrapOptions o{};
  WrapLetter() {
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    o.letter_baseline = 500;
  }
  double width(double top, double height, bool first = true, GLAYINLINE_Result expect = GLAYINLINE_OK) {
    double w = -1;
    EXPECT_EQ(glayinline_initial_letter_exclusion(&para.layout, &o, top, height, first, &w, nullptr), expect);
    return w;
  }
};
}  // namespace

TEST(InitialLetterWrap, NoneIsTheMarginBoxAndGridRoundsItUpToTheCharacterGrid) {
  WrapLetter w;
  w.o.margin_start = 10;
  w.o.margin_end = 10;
  w.o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_NONE;
  EXPECT_EQ(w.width(100, 50), 340);
  w.o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_GRID;
  w.o.grid = 100;
  EXPECT_EQ(w.width(100, 50), 400);
  w.o.grid = 340;
  EXPECT_EQ(w.width(100, 50), 340) << "a width that is a whole number of cells is not rounded up a cell";
  w.o.grid = 0;
  w.width(100, 50, true, GLAYINLINE_ERR_INVALID);
}

TEST(InitialLetterWrap, LengthMovesTheFirstLineByTheExplicitAdjustmentAndNotTheRest) {
  WrapLetter w;
  w.o.margin_start = 10;
  w.o.margin_end = 10;
  w.o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_LENGTH;
  w.o.adjust = -100;
  EXPECT_EQ(w.width(100, 50, true), 240);
  EXPECT_EQ(w.width(100, 50, false), 340);
  w.o.adjust = -1000;
  EXPECT_EQ(w.width(100, 50, true), 0) << "a line cannot start before its own start";
  // css-inline-3: a length "behaves the same as first", which is none when a Zs follows the letter.
  w.o.adjust = -100;
  w.o.followed_by_space = true;
  EXPECT_EQ(w.width(100, 50, true), 340);
  EXPECT_EQ(w.width(100, 50, false), 340);
}

TEST(InitialLetterWrap, AllFollowsTheOutlinePlusTheShapeMarginClippedToTheMarginBox) {
  WrapLetter w;
  w.o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_ALL;
  w.o.margin_end = 5;
  EXPECT_NEAR(w.width(100, 50), 288, 1e-6) << "the ink's right edge inside the band";
  w.o.margin_start = 10;
  EXPECT_NEAR(w.width(100, 50), 298, 1e-6);
  w.o.margin_start = 0;
  w.o.shape_margin = 16;
  EXPECT_NEAR(w.width(100, 50), 304, 1e-6) << "the margin expands the outline";
  w.o.shape_margin = 100;
  EXPECT_EQ(w.width(100, 50), 325) << "clipped by the margin box (320 and 5)";
  // A band below the baseline is clear, until the margin reaches up to it: 20 below with a margin of 32 takes a chord.
  w.o.shape_margin = 0;
  EXPECT_EQ(w.width(520, 50), 0);
  w.o.shape_margin = 16;
  EXPECT_EQ(w.width(520, 50), 0) << "a margin shorter than the distance does not reach it";
  w.o.shape_margin = 32;
  EXPECT_NEAR(w.width(520, 50), 0.64 * (450 + std::sqrt(50.0 * 50 - 31.25 * 31.25)), 0.5);
  // A band above the ink is clear.
  w.o.shape_margin = 0;
  EXPECT_EQ(w.width(0, 40), 0);
  // A letter with no outline draws nothing to follow.
  Font bare({'A'});
  Para para("A", {bare.face});
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  double none = -1;
  ASSERT_EQ(glayinline_initial_letter_exclusion(&para.layout, &w.o, 100, 50, true, &none, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(none, 0);
}

TEST(InitialLetterWrap, FirstFollowsTheOutlineOnTheFirstLineUnlessASpaceFollowsTheLetter) {
  WrapLetter w;
  w.o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_FIRST;
  w.o.margin_end = 5;
  EXPECT_NEAR(w.width(100, 50, true), 288, 1e-6);
  EXPECT_EQ(w.width(100, 50, false), 325) << "the box on the lines after the first";
  w.o.followed_by_space = true;
  EXPECT_EQ(w.width(100, 50, true), 325) << "a space after the letter gives the gap the word separation needs";
}

TEST(InitialLetterWrap, BadArgumentsAreNamedRefusals) {
  WrapLetter w;
  w.o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_ALL;
  w.width(100, 0, true, GLAYINLINE_ERR_INVALID);
  w.o.shape_margin = -1;
  w.width(100, 50, true, GLAYINLINE_ERR_INVALID);
  w.o.shape_margin = 0;
  w.o.wrap = (GLAYINLINE_InitialLetterWrap)5;
  w.width(100, 50, true, GLAYINLINE_ERR_INVALID);
  double out;
  EXPECT_EQ(glayinline_initial_letter_exclusion(nullptr, &w.o, 100, 50, true, &out, nullptr), GLAYINLINE_ERR_INVALID);
}

namespace {
// The letter "A" of WrapLetter laid out in a column, and what its outline reaches: font x runs down the column when it is
// turned and font y across it; upright, font x runs across and font y up.
struct ColumnLetter {
  Font font{{'A'}, true};
  GLAYINLINE_ParagraphOptions options{};
  std::unique_ptr<Para> para;
  GLAYINLINE_InitialLetterWrapOptions o{};
  double gx = 0, gy = 0, base = 0;
  ColumnLetter(GLAYINLINE_WritingMode mode, GLAYINLINE_TextOrientation orientation = GLAYINLINE_ORIENT_MIXED) {
    options.writing_mode = mode;
    options.text_orientation = orientation;
    para = std::make_unique<Para>("A", std::vector<const GFNT_Face *>{font.face}, options);
    EXPECT_EQ(para->lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para->layout.lines[0];
    gx = line.runs[0].glyphs[0].x;
    gy = line.runs[0].glyphs[0].y;
    base = line.baseline;
    o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_ALL;
    o.margin_end = 1000;
    o.letter_baseline = 500;
  }
  double width(double top, double height) {
    double w = -1;
    EXPECT_EQ(glayinline_initial_letter_exclusion(&para->layout, &o, top, height, true, &w, nullptr), GLAYINLINE_OK);
    return w;
  }
};
}  // namespace

TEST(InitialLetterWrap, AColumnsOutlineIsFollowedAcrossTheColumnAndDownIt) {
  // vertical-rl: the letter is turned clockwise; font x (32 to 288) runs down the column from the glyph's origin and font y
  // (0 to 448) to the right across it, which is toward the body's block start.
  ColumnLetter rl(GLAYINLINE_WRITING_VERTICAL_RL);
  ASSERT_EQ(rl.para->layout.lines[0].runs[0].orientation, GLAYINLINE_ORIENT_RUN_CW);
  double edge = 500 - (rl.gx - rl.base);   // across the body: the glyph's baseline
  EXPECT_NEAR(rl.width(edge - 100, 50), rl.gy + 288, 1e-6) << "inside the ink";
  EXPECT_EQ(rl.width(edge + 10, 50), 0) << "past the baseline, the descent side";
  EXPECT_EQ(rl.width(edge - 448 - 60, 50), 0) << "past the top of the ink";
  rl.o.shape_margin = 16;
  EXPECT_NEAR(rl.width(edge - 100, 50), rl.gy + 304, 1e-6);

  // sideways-lr: turned the other way and the whole line mirrored: font x runs up the column and font y to the left, and the
  // body's block direction is to the right.
  ColumnLetter lr(GLAYINLINE_WRITING_SIDEWAYS_LR);
  ASSERT_EQ(lr.para->layout.lines[0].runs[0].orientation, GLAYINLINE_ORIENT_RUN_CCW);
  edge = 500 + (lr.gx - lr.base);
  EXPECT_NEAR(lr.width(edge - 100, 50), lr.gy - 32, 1e-6);
  EXPECT_EQ(lr.width(edge + 10, 50), 0);
  EXPECT_EQ(lr.width(edge - 448 - 60, 50), 0);

  // An upright letter: font x across the column, to the right and so away from the block start in vertical-rl, and font y
  // up the column.
  ColumnLetter up(GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_ORIENT_UPRIGHT);
  ASSERT_EQ(up.para->layout.lines[0].runs[0].orientation, GLAYINLINE_ORIENT_RUN_UPRIGHT);
  edge = 500 - (up.gx - up.base);
  EXPECT_NEAR(up.width(edge - 150, 20), up.gy, 1e-6) << "inside the ink, which is 32 to 288 toward the block start";
  EXPECT_EQ(up.width(edge - 20, 10), 0) << "less than 32 from the baseline, the ink is not there";
  EXPECT_EQ(up.width(edge - 300, 10), 0) << "past the ink's far side";
}

TEST(InitialLetterWrap, ASyntheticSmallCapitalIsFollowedAtItsScale) {
  Font font({'a', 'A', ' '}, true);
  GLAYINLINE_TextSpan one = plain_span(font, 1);
  one.style.caps = GFNT_CAPS_SMALL;
  Para synthetic("a", {one});
  ASSERT_EQ(synthetic.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = synthetic.layout.lines[0];
  ASSERT_GT(line.runs[0].small_caps_scale, 0);
  GLAYINLINE_InitialLetterWrapOptions o{};
  o.wrap = GLAYINLINE_INITIAL_LETTER_WRAP_ALL;
  o.margin_end = 1000;
  o.letter_baseline = line.baseline;
  double w = -1;
  // The band is all of the line's height: the outline's far edge is the ink box's, which is drawn at the scale.
  ASSERT_EQ(glayinline_initial_letter_exclusion(&synthetic.layout, &o, 0, 2 * line.baseline, true, &w, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(w, line.ink.x + line.ink.width, 0.05);
}

namespace {

// The word with '-' at each place the pattern hyphenator allows a break.
std::string hyphenated(const char * patterns, const char * exceptions, const std::string & word,
    GLAYINLINE_Result * result = nullptr) {
  GLAYINLINE_PatternHyphenator * h = nullptr;
  GLAYINLINE_Error error{};
  GLAYINLINE_Result r = glayinline_pattern_hyphenator_create(patterns, strlen(patterns), exceptions,
      strlen(exceptions), nullptr, &h, &error);
  if (result) {
    *result = r;
  }
  if (r != GLAYINLINE_OK) {
    return "";
  }
  std::vector<uint8_t> allowed(word.size() + 1, 0);
  EXPECT_EQ(glayinline_pattern_hyphenator_points(h, word.data(), word.size(), 0, allowed.data()), GLAYINLINE_OK);
  std::string out;
  for (size_t i = 0; i < word.size(); ++i) {
    if (allowed[i]) {
      out += '-';
    }
    out += word[i];
  }
  glayinline_pattern_hyphenator_free(h);
  return out;
}

}  // namespace

TEST(PatternHyphenator, AnOddDigitAllowsABreakAndAnEvenOneForbidsIt) {
  EXPECT_EQ(hyphenated("a1b", "", "xabx"), "xa-bx");
  EXPECT_EQ(hyphenated("a1b a2b", "", "xabx"), "xabx");
  EXPECT_EQ(hyphenated("a1b a2b a3b", "", "xabx"), "xa-bx");
}

TEST(PatternHyphenator, DotsAnchorAPatternToTheEdgesOfAWord) {
  EXPECT_EQ(hyphenated(".a1b", "", "abab"), "a-bab");
  EXPECT_EQ(hyphenated(".a1b", "", "xabab"), "xabab");
  // A break before the last letter is marked: keeping it off is the caller's hyphenate limits.
  EXPECT_EQ(hyphenated("b1a.", "", "xxba"), "xxb-a");
  EXPECT_EQ(hyphenated("ab1.", "", "xab"), "xab") << "a break after the last letter is no break";
}

TEST(PatternHyphenator, AnExceptionReplacesThePatternsForItsWord) {
  EXPECT_EQ(hyphenated("a1b", "xa-b-x", "xabx"), "xa-b-x");
  EXPECT_EQ(hyphenated("a1b", "xabx", "xabx"), "xabx");
  EXPECT_EQ(hyphenated("a1b", "xabx", "yabx"), "ya-bx");
}

TEST(PatternHyphenator, PatternsAreMatchedAgainstTheLowercasedWordInUtf8) {
  // "Éb" is 3 bytes; the break is after the two-byte É.
  EXPECT_EQ(hyphenated("\xC3\xA9" "1b", "", "\xC3\x89" "bb"), "\xC3\x89-bb");
}

TEST(PatternHyphenator, CommentsAndBlankLinesAreIgnored) {
  EXPECT_EQ(hyphenated("% a comment a2b\n\n  a1b % more\n", "", "xabx"), "xa-bx");
}

TEST(PatternHyphenator, AMalformedTokenIsInvalid) {
  GLAYINLINE_Result r = GLAYINLINE_OK;
  hyphenated("a\xFF" "1b", "", "ab", &r);
  EXPECT_EQ(r, GLAYINLINE_ERR_INVALID);
  r = GLAYINLINE_OK;
  hyphenated("123", "", "ab", &r);
  EXPECT_EQ(r, GLAYINLINE_ERR_INVALID);
}

TEST(PatternHyphenator, ABreakAtTheEdgesNeverArises) {
  EXPECT_EQ(hyphenated("1a", "", "ab"), "ab");
  EXPECT_EQ(hyphenated("b1", "", "ab"), "ab");
}

TEST(PatternHyphenator, ParagraphsBreakWordsAtItsPoints) {
  Font font(latin_hyphen_ascii_only());
  GLAYINLINE_PatternHyphenator * h = nullptr;
  const char * pats = "b1c d1e";
  ASSERT_EQ(glayinline_pattern_hyphenator_create(pats, strlen(pats), "", 0, nullptr, &h, nullptr), GLAYINLINE_OK);
  GLAYINLINE_ParagraphOptions o = hyphenating(GLAYINLINE_HYPHENS_AUTO);
  o.hyphenator = glayinline_pattern_hyphenator_callback(h);
  Para para("ABCDEF", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  const GLAYINLINE_Layout & l = para.layout;
  // "ABCDEF" has points after B and D; with its hyphen "AB-" is 3 letters (960).
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].end, 2u);
  EXPECT_EQ(l.lines[1].end, 4u);
  EXPECT_TRUE(l.lines[0].runs[l.lines[0].run_count - 1].hyphen);
  glayinline_pattern_hyphenator_free(h);
}

namespace {

bool break_after_two(void * ctx, const GUNI_BreakText * text, size_t start, size_t end, size_t position) {
  size_t * calls = static_cast<size_t *>(ctx);
  ++*calls;
  EXPECT_LT(start, position);
  EXPECT_LT(position, end);
  EXPECT_EQ(guni_break_text_length(text), 4u);
  return position == start + 2;
}

}  // namespace

TEST(LayoutSaBreaking, AProvidersWordBoundaryIsAPlaceToBreakInAThaiRun) {
  // Four Thai letters, with no dictionary one run; the provider says a word ends after the second.
  Font font({0xE01, 0xE02, 0xE03, 0xE04});
  const std::string text = "\xE0\xB8\x81\xE0\xB8\x82\xE0\xB8\x83\xE0\xB8\x84";
  Para without(text, {font.face});
  ASSERT_EQ(without.created, GLAYINLINE_OK);
  ASSERT_EQ(without.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(without.layout.line_count, 1u) << "no dictionary: the run does not break";
  size_t calls = 0;
  GLAYINLINE_ParagraphOptions o{};
  o.sa_break_provider.ctx = &calls;
  o.sa_break_provider.sa_break_at = break_after_two;
  Para with(text, {font.face}, o);
  ASSERT_EQ(with.created, GLAYINLINE_OK);
  EXPECT_GT(calls, 0u);
  ASSERT_EQ(with.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(with.layout.line_count, 2u);
  EXPECT_EQ(with.layout.lines[0].end, 6u) << "bytes: two three-byte letters";
  o.word_break = GLAYINLINE_WORD_BREAK_KEEP_ALL;
  Para kept(text, {font.face}, o);
  ASSERT_EQ(kept.created, GLAYINLINE_OK);
  ASSERT_EQ(kept.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(kept.layout.line_count, 2u) << "keep-all keeps the break between two words";
  EXPECT_EQ(kept.layout.lines[0].end, 6u);
  // word-break: manual does no lexical breaking: the provider is not asked, and only a break the author put is one.
  o.word_break = GLAYINLINE_WORD_BREAK_MANUAL;
  calls = 0;
  Para manual(text, {font.face}, o);
  ASSERT_EQ(manual.created, GLAYINLINE_OK);
  EXPECT_EQ(calls, 0u);
  ASSERT_EQ(manual.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(manual.layout.line_count, 1u);
  const std::string marked = "\xE0\xB8\x81\xE0\xB8\x82\xE2\x80\x8B\xE0\xB8\x83\xE0\xB8\x84";  // ZWSP after two
  Para authored(marked, {font.face}, o);
  ASSERT_EQ(authored.created, GLAYINLINE_OK);
  ASSERT_EQ(authored.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(authored.layout.line_count, 2u);
  EXPECT_EQ(authored.layout.lines[0].end, 9u) << "after the zero width space";
}

TEST(LayoutLineBox, TextTopAndTextBottomAlignToTheParentsContentAreaNotItsLeading) {
  // CSS 2 10.8.1: text-top aligns the box's top with the top of the parent's content area, and text-bottom its bottom
  // with the content area's bottom; the parent's line-height (its half-leading) moves neither.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_InlineObject object{};
  object.advance = 20 * 64;
  object.ascent = 60 * 64;
  object.descent = 0;
  for (GLAYINLINE_Alignment alignment : {GLAYINLINE_ALIGNMENT_TEXT_TOP, GLAYINLINE_ALIGNMENT_TEXT_BOTTOM}) {
    SCOPED_TRACE(alignment);
    object.alignment = alignment;
    auto offset = [&](bool leading) {
      GLAYINLINE_TextSpan text{}, held{};
      text.length = 1;
      held.length = 3;
      text.style.faces = held.style.faces = faces;
      text.style.face_count = held.style.face_count = 1;
      text.style.size = held.style.size = 40 * 64;
      if (leading) {
        text.style.line_height = held.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 50 * 64};
      }
      held.style.inline_object = &object;
      std::vector<GLAYINLINE_InlineBox> boxes = {box_of(text, 0, 0, 4)};
      Para para("A\xEF\xBF\xBC", {text, held}, boxed(boxes));
      EXPECT_EQ(para.created, GLAYINLINE_OK);
      EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      const auto & line = para.layout.lines[0];
      return line.runs[1].glyphs[0].y - line.runs[0].glyphs[0].y;
    };
    const double normal = offset(false), led = offset(true);
    EXPECT_NE(normal, 0) << "the alignment moves the object off the baseline";
    EXPECT_EQ(led, normal) << "the half-leading of the parent's 50px line-height does not move it";
  }
}

// ---- word-space-transform

namespace {

struct Shown {
  uint32_t glyph;
  uint32_t cluster;
  double advance;
};

/** Every glyph of the laid-out paragraph, line after line. */
std::vector<Shown> shown(const std::string & text, const std::vector<GLAYINLINE_TextSpan> & spans,
    const GLAYINLINE_ParagraphOptions & options = {}, GLAYINLINE_Result * created = nullptr) {
  Para para(text, spans, options);
  std::vector<Shown> out;
  if (created) *created = para.created;
  if (para.created != GLAYINLINE_OK) return out;
  EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  for (size_t l = 0; l < para.layout.line_count; l++) {
    for (size_t r = 0; r < para.layout.lines[l].run_count; r++) {
      const auto & run = para.layout.lines[l].runs[r];
      for (size_t g = 0; g < run.glyph_count; g++) out.push_back({run.glyphs[g].glyph, run.glyphs[g].cluster, run.glyphs[g].advance});
    }
  }
  return out;
}

std::vector<uint32_t> code_points(const std::string & text) {
  std::vector<uint32_t> out;
  for (size_t at = 0; at < text.size();) {
    uint32_t cp = 0;
    at += guni_utf8_decode(text.data() + at, text.size() - at, &cp, nullptr);
    out.push_back(cp);
  }
  return out;
}

}  // namespace

TEST(LayoutWordSpaceTransform, AZeroWidthSpaceBecomesTheSpaceTheValueNames) {
  Font font({'A', 'B', ' ', 0x3000}, false, 0, 0, {{0x3000, 1000}});
  const std::string text = "AB\xE2\x80\x8B" "AB";   // the U+200B at byte 2
  auto span_with = [&](unsigned value, GLAYINLINE_WhiteSpaceCollapse collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE) {
    static const GFNT_Face * faces[1];
    faces[0] = font.face;
    GLAYINLINE_TextSpan span{};
    span.length = text.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.word_space_transform = value;
    (void)collapse;
    return span;
  };
  auto at_separator = [&](const std::vector<Shown> & glyphs) {
    for (const auto & g : glyphs) {
      if (g.cluster == 2) return std::make_pair(g.glyph, g.advance);
    }
    return std::make_pair(0u, -1.0);
  };
  const auto none = at_separator(shown(text, {span_with(0)}));
  EXPECT_EQ(none.second, 0) << "U+200B takes no room";
  const auto space = at_separator(shown(text, {span_with(GLAYINLINE_WORD_SPACE_TRANSFORM_SPACE)}));
  EXPECT_EQ(space.first, 3u);
  EXPECT_EQ(space.second, kLetter / 2) << "the font's space is half a letter";
  const auto ideographic = at_separator(shown(text, {span_with(GLAYINLINE_WORD_SPACE_TRANSFORM_IDEOGRAPHIC_SPACE)}));
  EXPECT_EQ(ideographic.first, 4u);
  EXPECT_EQ(ideographic.second, 2 * kLetter);
  // Beside a forced line break it stays: U+200B before and after a preserved line feed.
  for (const std::string & broken : {std::string("AB\xE2\x80\x8B\nAB"), std::string("AB\n\xE2\x80\x8B" "AB")}) {
    static const GFNT_Face * faces[1];
    faces[0] = font.face;
    GLAYINLINE_TextSpan span{};
    span.length = broken.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.word_space_transform = GLAYINLINE_WORD_SPACE_TRANSFORM_SPACE;
    double total = 0;
    for (const auto & g : shown(broken, {span})) total += g.advance;
    EXPECT_EQ(total, 4 * kLetter) << "no space beside the forced break";
  }
  // Collapsed white space does not force a break: there it becomes a space.
  {
    static const GFNT_Face * faces[1];
    faces[0] = font.face;
    GLAYINLINE_TextSpan span{};
    const std::string soft = "AB\xE2\x80\x8B\nAB";
    span.length = soft.size();
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.word_space_transform = GLAYINLINE_WORD_SPACE_TRANSFORM_SPACE;
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    double total = 0;
    for (const auto & g : shown(soft, {span}, o)) total += g.advance;
    EXPECT_EQ(total, 4 * kLetter + kLetter / 2) << "the space from U+200B, and the line feed collapsed into it";
  }
  for (unsigned bad : {3u, 4u, 8u}) {
    GLAYINLINE_Result created = GLAYINLINE_OK;
    shown(text, {span_with(bad)}, {}, &created);
    EXPECT_EQ(created, GLAYINLINE_ERR_INVALID) << bad;
    GLAYINLINE_ParagraphOptions o{};
    o.word_space_transform = bad;
    shown(text, {span_with(0)}, o, &created);
    EXPECT_EQ(created, GLAYINLINE_ERR_INVALID) << bad;
  }
  for (unsigned good : {5u, 6u}) {
    GLAYINLINE_Result created = GLAYINLINE_ERR_INTERNAL;
    shown(text, {span_with(good)}, {}, &created);
    EXPECT_EQ(created, GLAYINLINE_OK) << good;
  }
}

TEST(LayoutWordSpaceTransform, AutoPhrasePutsASeparatorAtEachJapanesePhraseBoundary) {
  // CSS Text 4's wakachigaki example, without its <wbr>s.
  const std::string text = "\xE3\x82\x80\xE3\x81\x8B\xE3\x81\x97\xE3\x82\x80\xE3\x81\x8B\xE3\x81\x97\xE3\x80\x81"
      "\xE3\x81\x82\xE3\x82\x8B\xE3\x81\xA8\xE3\x81\x93\xE3\x82\x8D\xE3\x81\xAB\xE3\x80\x81"
      "\xE3\x81\x8A\xE3\x81\x98\xE3\x81\x84\xE3\x81\x95\xE3\x82\x93\xE3\x81\xA8"
      "\xE3\x81\x8A\xE3\x81\xB0\xE3\x81\x82\xE3\x81\x95\xE3\x82\x93\xE3\x81\x8C"
      "\xE3\x81\x99\xE3\x82\x93\xE3\x81\xA7\xE3\x81\x84\xE3\x81\xBE\xE3\x81\x97\xE3\x81\x9F\xE3\x80\x82";
  std::vector<uint32_t> chars = code_points(text);
  std::sort(chars.begin(), chars.end());
  chars.erase(std::unique(chars.begin(), chars.end()), chars.end());
  chars.push_back(0x3000);
  Font font(chars);
  const uint32_t ideographic_glyph = static_cast<uint32_t>(chars.size());
  static const GFNT_Face * faces[1];
  faces[0] = font.face;
  auto span_of = [&](size_t length, unsigned value, GLAYINLINE_ContentLanguage language) {
    GLAYINLINE_TextSpan span{};
    span.length = length;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    span.style.word_space_transform = value;
    span.style.content_language = language;
    return span;
  };
  auto separators = [&](const std::vector<GLAYINLINE_TextSpan> & spans, const GLAYINLINE_ParagraphOptions & o = {}) {
    std::vector<uint32_t> at;
    for (const auto & g : shown(text, spans, o)) {
      if (g.glyph == ideographic_glyph) at.push_back(g.cluster);
    }
    return at;
  };
  const unsigned phrase = GLAYINLINE_WORD_SPACE_TRANSFORM_IDEOGRAPHIC_SPACE | GLAYINLINE_WORD_SPACE_TRANSFORM_AUTO_PHRASE;
  const auto ja = GLAYINLINE_CONTENT_LANGUAGE_JAPANESE;
  const std::vector<uint32_t> found = separators({span_of(text.size(), phrase, ja)});
  ASSERT_FALSE(found.empty()) << "the model finds phrase boundaries in the sentence";
  EXPECT_TRUE(separators({span_of(text.size(), GLAYINLINE_WORD_SPACE_TRANSFORM_IDEOGRAPHIC_SPACE, ja)}).empty())
      << "without auto-phrase there are no virtual separators";
  EXPECT_TRUE(separators({span_of(text.size(), phrase, GLAYINLINE_CONTENT_LANGUAGE_UNSPECIFIED)}).empty())
      << "the content language is not known to be Japanese";
  // Cut the text into two spans at a boundary found: there the value is the block's, or a box's that holds both.
  const size_t cut = found.front();
  const std::vector<GLAYINLINE_TextSpan> two = {span_of(cut, phrase, ja), span_of(text.size() - cut, phrase, ja)};
  std::vector<uint32_t> without_cut = found;
  without_cut.erase(without_cut.begin());
  EXPECT_EQ(separators(two), without_cut) << "the block's word-space-transform is none";
  GLAYINLINE_ParagraphOptions block{};
  block.word_space_transform = phrase;
  EXPECT_EQ(separators(two, block), found);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two[0], 0, 0, text.size())};
  boxes[0].style.word_space_transform = phrase;
  EXPECT_EQ(separators(two, boxed(boxes)), found) << "a box holds both spans";
  // A boundary that already has a U+200B gets no second separator; one beside a preserved line feed gets none.
  for (const std::string & mark : {std::string("\xE2\x80\x8B"), std::string("\n")}) {
    const std::string marked = text.substr(0, cut) + mark + text.substr(cut);
    GLAYINLINE_TextSpan span = span_of(marked.size(), phrase, ja);
    std::vector<uint32_t> near;
    for (const auto & g : shown(marked, {span})) {
      if (g.glyph == ideographic_glyph && g.cluster + 3 >= cut && g.cluster <= cut + mark.size() + 3) near.push_back(g.cluster);
    }
    EXPECT_EQ(near, mark == "\n" ? std::vector<uint32_t>{} : std::vector<uint32_t>{static_cast<uint32_t>(cut)})
        << (mark == "\n" ? "beside the forced break" : "the U+200B is the separator");
  }
}

// ---- wrap-before, wrap-after, wrap-inside

namespace {

/** The byte each line after the first starts at. */
std::vector<size_t> line_starts(const std::string & text, const std::vector<GLAYINLINE_TextSpan> & spans,
    const GLAYINLINE_ParagraphOptions & options, double width, GLAYINLINE_Result * created = nullptr) {
  Para para(text, spans, options);
  std::vector<size_t> out;
  if (created) *created = para.created;
  if (para.created != GLAYINLINE_OK) return out;
  EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
  for (size_t l = 1; l < para.layout.line_count; l++) out.push_back(para.layout.lines[l].start);
  return out;
}

}  // namespace

TEST(LayoutWrapControls, ALineValueForcesABreakAtTheEdge) {
  Font font({'A', 'B', ' ', '\n'});
  const std::string text = "AA BB";
  const GLAYINLINE_TextSpan first = plain_span(font, 3), second = plain_span(font, 2);
  auto with = [&](size_t start, size_t end, GLAYINLINE_WrapBreak before, GLAYINLINE_WrapBreak after) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(first, 0, start, end)};
    boxes[0].wrap_before = before;
    boxes[0].wrap_after = after;
    return boxes;
  };
  const auto auto_ = GLAYINLINE_WRAP_BREAK_AUTO, line = GLAYINLINE_WRAP_BREAK_LINE;
  {
    const auto boxes = with(3, 5, line, auto_);
    EXPECT_EQ(line_starts(text, {first, second}, boxed(boxes), GLAYINLINE_UNBOUNDED), std::vector<size_t>{3});
    Para para(text, {first, second}, boxed(boxes));
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_TRUE(para.layout.lines[0].last) << "text-align-last applies before a forced break";
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.align_last = GLAYINLINE_ALIGN_LAST_RIGHT;
    Para aligned(text, {first, second}, o);
    ASSERT_EQ(aligned.lay(10 * kLetter), GLAYINLINE_OK);
    ASSERT_EQ(aligned.layout.line_count, 2u);
    EXPECT_EQ(aligned.layout.lines[0].offset + aligned.layout.lines[0].extent, 10 * kLetter)
        << "and is aligned by it";
  }
  {
    // After "AA": a collapsible space after the edge ends the first line, not starts the second; a preserved one
    // starts the second.
    const auto boxes = with(0, 2, auto_, line);
    const GLAYINLINE_TextSpan aa = plain_span(font, 2), rest = plain_span(font, 3);
    GLAYINLINE_ParagraphOptions c{};
    c.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    EXPECT_EQ(line_starts(text, {aa, rest}, boxed(boxes, c), GLAYINLINE_UNBOUNDED), std::vector<size_t>{3});
    EXPECT_EQ(line_starts(text, {aa, rest}, boxed(boxes), GLAYINLINE_UNBOUNDED), std::vector<size_t>{2});
  }
  for (const auto & boxes : {with(0, 3, line, auto_), with(3, 5, auto_, line)}) {
    EXPECT_TRUE(line_starts(text, {first, second}, boxed(boxes), GLAYINLINE_UNBOUNDED).empty())
        << "at the paragraph's start or end a forced break does nothing";
  }
  for (const auto value : {GLAYINLINE_WRAP_BREAK_AVOID_FLEX, GLAYINLINE_WRAP_BREAK_FLEX}) {
    const auto boxes = with(3, 5, value, auto_);
    EXPECT_TRUE(line_starts(text, {first, second}, boxed(boxes), GLAYINLINE_UNBOUNDED).empty()) << "flex values";
  }
  {
    // Beside a preserved line feed there is one break, not an empty line.
    const std::string fed = "AA\nBB";
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
    const auto boxes = with(3, 5, line, auto_);
    EXPECT_EQ(line_starts(fed, {first, second}, boxed(boxes, o), GLAYINLINE_UNBOUNDED), std::vector<size_t>{3});
  }
  {
    // The forced break ends a stretch for max-content, and the wider line is "AA".
    const auto boxes = with(3, 5, line, auto_);
    const GLAYINLINE_TextSpan aa = plain_span(font, 3), b = plain_span(font, 1);
    Para para("AA B", {aa, b}, boxed({box_of(aa, 0, 3, 4)}));
    std::vector<GLAYINLINE_InlineBox> one = {box_of(aa, 0, 3, 4)};
    one[0].wrap_before = line;
    Para forced("AA B", {aa, b}, boxed(one));
    double plain_width = 0, forced_width = 0;
    ASSERT_EQ(glayinline_paragraph_max_content(para.p, &plain_width), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_paragraph_max_content(forced.p, &forced_width), GLAYINLINE_OK);
    EXPECT_EQ(plain_width, 3 * kLetter + kLetter / 2);
    EXPECT_EQ(forced_width, 2 * kLetter);
    (void)boxes;
  }
  {
    // An atomic inline's own wrap-before and wrap-after.
    const std::string with_object = "A\xEF\xBF\xBC" "B";
    GLAYINLINE_InlineObject object{};
    object.advance = kLetter;
    object.ascent = kLetter;
    GLAYINLINE_TextSpan a = plain_span(font, 1), o = plain_span(font, 3), b = plain_span(font, 1);
    o.style.inline_object = &object;
    object.wrap_after = line;
    EXPECT_EQ(line_starts(with_object, {a, o, b}, {}, GLAYINLINE_UNBOUNDED), std::vector<size_t>{4});
    object.wrap_after = auto_;
    object.wrap_before = line;
    EXPECT_EQ(line_starts(with_object, {a, o, b}, {}, GLAYINLINE_UNBOUNDED), std::vector<size_t>{1});
    object.wrap_before = static_cast<GLAYINLINE_WrapBreak>(6);
    GLAYINLINE_Result created = GLAYINLINE_OK;
    line_starts(with_object, {a, o, b}, {}, GLAYINLINE_UNBOUNDED, &created);
    EXPECT_EQ(created, GLAYINLINE_ERR_INVALID);
  }
  for (int bad = 0; bad < 3; bad++) {
    auto boxes = with(3, 5, auto_, auto_);
    if (bad == 0) boxes[0].wrap_before = static_cast<GLAYINLINE_WrapBreak>(6);
    if (bad == 1) boxes[0].wrap_after = static_cast<GLAYINLINE_WrapBreak>(6);
    if (bad == 2) boxes[0].wrap_inside = static_cast<GLAYINLINE_WrapInside>(2);
    GLAYINLINE_Result created = GLAYINLINE_OK;
    line_starts(text, {first, second}, boxed(boxes), GLAYINLINE_UNBOUNDED, &created);
    EXPECT_EQ(created, GLAYINLINE_ERR_INVALID) << bad;
  }
}

TEST(LayoutWrapControls, AnAvoidedBreakIsTakenOnlyWhenTheLineHasNoOther) {
  Font font({'A', 'B', 'C', 'D', ' '});
  // "AA BB CC": at 5.5 letters the first line would be "AA BB ".
  const std::string text = "AA BB CC";
  const double width = 5 * kLetter + kLetter / 2;
  const GLAYINLINE_TextSpan aa = plain_span(font, 3), bbcc = plain_span(font, 5), bb = plain_span(font, 2),
      cc = plain_span(font, 3);
  GLAYINLINE_ParagraphOptions c{};
  c.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  EXPECT_EQ(line_starts(text, {aa, bbcc}, {}, width), std::vector<size_t>{6});
  {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(aa, 0, 3, 8)};
    boxes[0].wrap_inside = GLAYINLINE_WRAP_INSIDE_AVOID;
    EXPECT_EQ(line_starts(text, {aa, bbcc}, boxed(boxes), width), std::vector<size_t>{3});
    // With no other break on the line, the avoided one is taken.
    EXPECT_EQ(line_starts(text, {aa, bbcc}, boxed(boxes), 4 * kLetter), (std::vector<size_t>{3, 6}));
  }
  {
    // wrap-after: avoid on "BB": its break is the one after the space that follows it.
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(aa, 0, 3, 5)};
    boxes[0].wrap_after = GLAYINLINE_WRAP_BREAK_AVOID;
    EXPECT_EQ(line_starts(text, {aa, bb, cc}, boxed(boxes, c), width), std::vector<size_t>{3});
    boxes[0].wrap_after = GLAYINLINE_WRAP_BREAK_AVOID_LINE;
    EXPECT_EQ(line_starts(text, {aa, bb, cc}, boxed(boxes, c), width), std::vector<size_t>{3});
    boxes[0].wrap_after = GLAYINLINE_WRAP_BREAK_AVOID_FLEX;
    EXPECT_EQ(line_starts(text, {aa, bb, cc}, boxed(boxes, c), width), std::vector<size_t>{6});
    // A box before "BB" with wrap-before: avoid, the edge right at the opportunity.
    const GLAYINLINE_TextSpan bb_space = plain_span(font, 3), cc_only = plain_span(font, 2);
    std::vector<GLAYINLINE_InlineBox> before = {box_of(aa, 0, 6, 8)};
    before[0].wrap_before = GLAYINLINE_WRAP_BREAK_AVOID;
    EXPECT_EQ(line_starts(text, {aa, bb_space, cc_only}, boxed(before, c), width), std::vector<size_t>{3});
  }
  {
    // Nested: a break in the outer avoid box before one in the inner. "AA BB CC DD", inner around "CC DD".
    const std::string four = "AA BB CC DD";
    const GLAYINLINE_TextSpan s0 = plain_span(font, 3), s1 = plain_span(font, 3), s2 = plain_span(font, 5);
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(s0, 0, 0, 11), box_of(s0, 1, 6, 11)};
    boxes[0].wrap_inside = boxes[1].wrap_inside = GLAYINLINE_WRAP_INSIDE_AVOID;
    // 9 letters: "AA BB CC " fits, so ordinarily the first line ends after "CC ".
    EXPECT_EQ(line_starts(four, {s0, s1, s2}, {}, 9 * kLetter), std::vector<size_t>{9});
    EXPECT_EQ(line_starts(four, {s0, s1, s2}, boxed(boxes), 9 * kLetter), std::vector<size_t>{6});
  }
  // The other breakers: balance and pretty never end a line past a lower-ranked opportunity.
  for (const auto style : {GLAYINLINE_TEXT_WRAP_BALANCE, GLAYINLINE_TEXT_WRAP_PRETTY}) {
    const std::string four = "AA BB CC DD";
    const GLAYINLINE_TextSpan s0 = plain_span(font, 3), s1 = plain_span(font, 5), s2 = plain_span(font, 3);
    GLAYINLINE_ParagraphOptions o{};
    o.text_wrap_style = style;
    const double room = 9 * kLetter;
    EXPECT_EQ(line_starts(four, {s0, s1, s2}, o, room), std::vector<size_t>{6}) << style << ": balanced at \"BB \"";
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(s0, 0, 3, 8)};
    boxes[0].wrap_inside = GLAYINLINE_WRAP_INSIDE_AVOID;
    const std::vector<size_t> starts = line_starts(four, {s0, s1, s2}, boxed(boxes, o), room);
    ASSERT_EQ(starts.size(), 1u) << style;
    EXPECT_NE(starts[0], 6u) << style << ": the break inside the box is avoided";
    // And laid out in a flow of bands, which has breakers of its own.
    Para para(four, {s0, s1, s2}, boxed(boxes, o));
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    FlowBands context;
    context.offset = false;
    context.width = room;
    GLAYINLINE_LineConstraint constraint{&context, flow_band};
    GLAYINLINE_Layout flow{};
    ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
    ASSERT_EQ(flow.line_count, 2u) << style;
    EXPECT_NE(flow.lines[1].start, 6u) << style << ": in a flow too";
    glayinline_layout_free(&flow);
  }
}

TEST(LayoutWrapControls, ALongParagraphInAFlowKeepsItsAvoidedPairsTogether) {
  // Long enough that the flow's exact search runs out and its dynamic programming decides: each pair "AA BB" is an
  // avoid box, so every line that can end between pairs does.
  Font font({'A', 'B', ' '});
  const size_t pairs = 40;
  std::string text;
  std::vector<GLAYINLINE_TextSpan> spans;
  std::vector<GLAYINLINE_InlineBox> boxes;
  for (size_t i = 0; i < pairs; i++) {
    const size_t at = text.size();
    text += "AA BB ";
    spans.push_back(plain_span(font, 6));
    boxes.push_back(box_of(spans.back(), 0, at, at + 6));
    boxes.back().wrap_inside = GLAYINLINE_WRAP_INSIDE_AVOID;
  }
  for (const auto style : {GLAYINLINE_TEXT_WRAP_BALANCE, GLAYINLINE_TEXT_WRAP_PRETTY}) {
    for (const bool avoid : {false, true}) {
      GLAYINLINE_ParagraphOptions o{};
      o.text_wrap_style = style;
      o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
      Para para(text, spans, avoid ? boxed(boxes, o) : o);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      FlowBands context;
      context.offset = false;
      context.width = 13 * kLetter;
      GLAYINLINE_LineConstraint constraint{&context, flow_band};
      GLAYINLINE_Layout flow{};
      ASSERT_EQ(glayinline_paragraph_layout_flow(para.p, &constraint, &flow, nullptr), GLAYINLINE_OK);
      ASSERT_GT(flow.line_count, 10u);
      size_t mid_pair = 0;
      for (size_t l = 1; l < flow.line_count; l++) mid_pair += flow.lines[l].start % 6 != 0;
      if (avoid) EXPECT_EQ(mid_pair, 0u) << style;
      else EXPECT_GT(mid_pair, 0u) << style << ": the control breaks inside pairs";
      glayinline_layout_free(&flow);
    }
  }
}

// ---- line-padding

TEST(LayoutLinePadding, EachLinesEndsTakeTheirInnermostBoxsPaddingInsideTheBox) {
  Font font({'A', 'B', 'C', 'D', ' '});
  const double pad = kLetter / 2;
  const std::string text = "AB CD";
  auto span_with = [&](size_t length, double padding) {
    GLAYINLINE_TextSpan span = plain_span(font, length);
    span.style.line_padding = padding;
    return span;
  };
  GLAYINLINE_ParagraphOptions c{};
  c.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  {
    Para para(text, {span_with(5, pad)}, c);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const auto & line = para.layout.lines[0];
    EXPECT_EQ(line.runs[0].pos - line.offset, pad) << "the content starts after the padding";
    EXPECT_EQ(line.extent, 4 * kLetter + kLetter / 2 + 2 * pad);
  }
  // It takes room where the line breaks: "AB CD" fits in 5 letters, but not with the padding at both ends.
  EXPECT_TRUE(line_starts(text, {span_with(5, 0)}, c, 5 * kLetter).empty());
  EXPECT_EQ(line_starts(text, {span_with(5, pad)}, c, 5 * kLetter), std::vector<size_t>{3});
  {
    // Inside the innermost box: a box with an edge of its own, around "CD", which ends the line.
    const GLAYINLINE_TextSpan ab = span_with(3, 0), cd = span_with(2, pad);
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(cd, 0, 3, 5, 0, 64)};
    Para para(text, {ab, cd}, boxed(boxes, c));
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const auto & line = para.layout.lines[0];
    ASSERT_EQ(line.box_count, 1u);
    const auto & piece = line.boxes[0];
    const auto & run = line.runs[line.run_count - 1];
    EXPECT_EQ(piece.pos + piece.size, run.pos + run.advance + pad + 64) << "padding, then the box's end edge";
    EXPECT_EQ(line.runs[0].pos - line.offset, 0) << "the line starts in the block, whose padding is none";
    EXPECT_EQ(line.extent, 4 * kLetter + kLetter / 2 + pad + 64);
    // The box's end padding takes room where the line breaks, as without boxes.
    EXPECT_TRUE(line_starts(text, {ab, span_with(2, 0)}, boxed(boxes, c), 4 * kLetter + kLetter / 2 + 64).empty());
    EXPECT_EQ(line_starts(text, {ab, cd}, boxed(boxes, c), 4 * kLetter + kLetter / 2 + 64), std::vector<size_t>{3});
  }
  {
    // A box broken across two lines, so it has no edge where they break: its piece still covers the padding there.
    const GLAYINLINE_TextSpan all = span_with(5, pad);
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(all, 0, 0, 5)};
    Para para(text, {all}, boxed(boxes, c));
    ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    for (size_t l = 0; l < 2; l++) {
      const auto & line = para.layout.lines[l];
      ASSERT_EQ(line.box_count, 1u);
      EXPECT_EQ(line.boxes[0].pos, line.runs[0].pos - pad) << l;
      EXPECT_EQ(line.boxes[0].size, line.extent) << l;
    }
  }
}

// A `box_bounds` span is placed on its line by its box's layout bounds, its glyphs by its own metrics.
TEST(LayoutLineBox, ABoxBoundsSpanAddsItsBoxsHeightNotItsOwn) {
  Font font(latin());
  for (const bool boxed_one : {false, true}) {
    GLAYINLINE_TextSpan a = plain_span(font, 1), big = plain_span(font, 1);
    big.style.size = 4 * kSize;
    big.style.box_bounds = true;
    GLAYINLINE_ParagraphOptions o{};
    o.strut = !boxed_one;
    o.strut_style = &a.style;
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(a, 0, 1, 2)};
    if (boxed_one) {
      o.boxes = boxes.data();
      o.box_count = 1;
    }
    Para alone("A", {a}), para("AB", {a, big}, o);
    ASSERT_EQ(alone.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << boxed_one;
    EXPECT_EQ(para.layout.lines[0].box.height, alone.layout.lines[0].box.height) << boxed_one;
    EXPECT_EQ(para.layout.lines[0].baseline, alone.layout.lines[0].baseline) << boxed_one;
  }
}

// ---- line-fit-edge

TEST(LayoutLineFitEdge, AnInlineBoxsBoundsAreItsEdgesMetricsAndItsBlockEdges) {
  Font font(latin());
  struct Out { double ascent, height; };
  auto lay = [&](GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, double line_height, double edge_over,
                 double edge_under, double margin_over = 0) {
    GLAYINLINE_TextSpan span = plain_span(font, 2);
    span.style.line_fit_over = over;
    span.style.line_fit_under = under;
    if (line_height > 0) span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, line_height};
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 2)};
    boxes[0].edge_over = edge_over;
    boxes[0].edge_under = edge_under;
    boxes[0].margin_over = margin_over;
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    Para para("AB", {span}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    if (para.created != GLAYINLINE_OK) return Out{0, 0};
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    return Out{para.layout.lines[0].baseline - para.layout.lines[0].box.y, para.layout.lines[0].box.height};
  };
  using E = GLAYINLINE_TextEdge;
  const E text = GLAYINLINE_TEXT_EDGE_TEXT, alpha = GLAYINLINE_TEXT_EDGE_ALPHABETIC, lead = GLAYINLINE_TEXT_EDGE_AUTO;
  const Out plain = lay(lead, lead, 0, 0, 0);
  const double ascent = plain.ascent, descent = plain.height - plain.ascent;
  // Leading ignores the box's block edges and takes the whole half-leading.
  EXPECT_EQ(lay(lead, lead, 4 * kSize, 100, 100).height, 4 * kSize);
  // text/text: the metrics, no positive half-leading, the edges added.
  Out got = lay(text, text, 4 * kSize, 100, 40);
  EXPECT_EQ(got.ascent, ascent + 100);
  EXPECT_EQ(got.height, ascent + descent + 140);
  // text/alphabetic: nothing under the baseline.
  got = lay(text, alpha, 0, 0, 0);
  EXPECT_EQ(got.ascent, ascent);
  EXPECT_EQ(got.height, ascent);
  // A negative half-leading still shrinks them.
  got = lay(text, text, (ascent + descent) / 2, 0, 0);
  EXPECT_EQ(got.height, (ascent + descent) / 2);
  EXPECT_EQ(got.ascent, ascent - (ascent + descent) / 4);
  // ex and cap give a lower over edge than text does here.
  EXPECT_LT(lay(GLAYINLINE_TEXT_EDGE_EX, alpha, 0, 0, 0).height, ascent);
  // A negative margin is in the sum once, however many of the box's own runs and strut it reaches.
  got = lay(text, text, 0, -64, 0, -64);
  EXPECT_EQ(got.ascent, ascent - 64);
  // Both edges leading or neither, and each its own side's.
  for (auto [over, under] : {std::pair<E, E>{text, lead}, {lead, text}, {alpha, text},
           {text, GLAYINLINE_TEXT_EDGE_CAP}}) {
    GLAYINLINE_TextSpan span = plain_span(font, 2);
    span.style.line_fit_over = over;
    span.style.line_fit_under = under;
    EXPECT_EQ(Para("AB", {span}).created, GLAYINLINE_ERR_INVALID) << over << " " << under;
  }
}

// ---- a box's own text properties

namespace {

/** The byte at which each line of @p text starts, under paragraph rules @p o and box [start, end) under @p rules. */
std::vector<size_t> ruled_lines(Font & font, const std::string & text, size_t width, size_t start, size_t end,
    const GLAYINLINE_TextRules * rules, GLAYINLINE_ParagraphOptions o = {}) {
  std::vector<GLAYINLINE_TextSpan> spans;
  for (size_t at : {start, end - start, text.size() - end}) {
    if (at) spans.push_back(plain_span(font, at));
  }
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(spans[0], 0, start, end)};
  boxes[0].text_rules = rules;
  o.boxes = boxes.data();
  o.box_count = boxes.size();
  Para para(text, spans, o);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  std::vector<size_t> starts;
  if (para.created != GLAYINLINE_OK) return starts;
  EXPECT_EQ(para.lay((double)width), GLAYINLINE_OK);
  for (size_t i = 0; i < para.layout.line_count; i++) starts.push_back(para.layout.lines[i].start);
  return starts;
}

}

TEST(LayoutTextRules, ABoxBreaksItsOwnTextByItsOwnRules) {
  Font font(latin());
  using V = std::vector<size_t>;
  const std::string text = "AA ABBA";
  GLAYINLINE_TextRules all{};
  all.word_break = GLAYINLINE_WORD_BREAK_BREAK_ALL;
  EXPECT_EQ(ruled_lines(font, text, 4 * kLetter, 3, 7, nullptr), (V{0, 3}));
  EXPECT_EQ(ruled_lines(font, text, 4 * kLetter, 3, 7, &all), (V{0, 4}));
  // And only its own: the rules of the box do not reach the text outside it.
  EXPECT_EQ(ruled_lines(font, "ABBA AA", 3 * kLetter, 5, 7, &all), (V{0, 5}));
  GLAYINLINE_TextRules any{};
  any.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
  EXPECT_EQ(ruled_lines(font, "ABBAAB", 3 * kLetter, 0, 6, &any), (V{0, 3}));
  EXPECT_EQ(ruled_lines(font, "ABBAAB", 3 * kLetter, 0, 6, nullptr), (V{0}));
  // A box takes back what the paragraph says.
  GLAYINLINE_ParagraphOptions o{};
  o.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
  const GLAYINLINE_TextRules normal{};
  EXPECT_EQ(ruled_lines(font, "ABBAAB", 3 * kLetter, 0, 6, &normal, o), (V{0}));
  // `line-break: anywhere` breaks between any two characters of the box.
  GLAYINLINE_TextRules loose{};
  loose.line_break = GLAYINLINE_LINE_BREAK_ANYWHERE;
  EXPECT_EQ(ruled_lines(font, "ABBAAB", 3 * kLetter, 0, 6, &loose), (V{0, 3}));
  // `hyphens: none` takes the soft hyphen's opportunity from the box that holds it: bytes A B U+00AD A B.
  Font shy({'A', 'B', 0x00AD, '-'});
  GLAYINLINE_TextRules none{};
  none.hyphens = GLAYINLINE_HYPHENS_NONE;
  const std::string word = "AB\xC2\xAD" "AB";
  EXPECT_EQ(ruled_lines(shy, word, 3 * kLetter, 0, word.size(), nullptr), (V{0, 4}));
  EXPECT_EQ(ruled_lines(shy, word, 3 * kLetter, 0, word.size(), &none), (V{0}));
  // `tab-size`: the box's stops for its tabs; 0 keeps the paragraph's.
  GLAYINLINE_TextRules tabbed{};
  tabbed.tab_width = 4 * kLetter;
  GLAYINLINE_ParagraphOptions stops{};
  stops.tab_width = 2 * kLetter;
  EXPECT_EQ(ruled_lines(font, "A\tABBA", 5 * kLetter, 1, 2, nullptr, stops), (V{0, 2}));
  EXPECT_EQ(ruled_lines(font, "A\tAB", 5 * kLetter, 1, 2, &tabbed, stops), (V{0, 2}));
  EXPECT_EQ(ruled_lines(font, "A\tAB", 5 * kLetter, 1, 2, nullptr, stops), (V{0}));
  // `text-justify` and `hanging-punctuation` come from the box that holds the character.
  Font marks({'A', ' ', '('});
  auto first_x = [&](const std::string & t, size_t start, size_t end, const GLAYINLINE_TextRules * rules, size_t glyph) {
    std::vector<GLAYINLINE_TextSpan> spans;
    for (size_t at : {start, end - start, t.size() - end}) {
      if (at) spans.push_back(plain_span(marks, at));
    }
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(spans[0], 0, start, end)};
    boxes[0].text_rules = rules;
    GLAYINLINE_ParagraphOptions o{};
    o.align = GLAYINLINE_ALIGN_JUSTIFY;
    o.align_last = GLAYINLINE_ALIGN_LAST_JUSTIFY;
    Para para(t, spans, boxed(boxes, o));
    EXPECT_EQ(para.lay(5 * kLetter), GLAYINLINE_OK);
    double x = 0;
    size_t seen = 0;
    for (size_t r = 0; r < para.layout.lines[0].run_count; r++) {
      const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[r];
      for (size_t g = 0; g < run.glyph_count; g++, seen++) {
        if (seen == glyph) x = run.glyphs[g].x;
      }
    }
    return x;
  };
  GLAYINLINE_TextRules unjustified{};
  unjustified.justify = GLAYINLINE_JUSTIFY_NONE;
  EXPECT_EQ(first_x("A A", 1, 2, nullptr, 2), 4 * kLetter);
  EXPECT_EQ(first_x("A A", 1, 2, &unjustified, 2), kLetter + kLetter / 2) << "the space keeps its own advance";
  GLAYINLINE_TextRules hung{};
  hung.hanging_punctuation = GLAYINLINE_HANGING_FIRST;
  EXPECT_EQ(first_x("(A", 0, 1, nullptr, 0), 0);
  EXPECT_EQ(first_x("(A", 0, 1, &hung, 0), -(double)kLetter);
  GLAYINLINE_TextRules bad{};
  bad.hyphens = (GLAYINLINE_Hyphens)99;
  const GLAYINLINE_TextSpan span = plain_span(font, 2);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 2)};
  boxes[0].text_rules = &bad;
  EXPECT_EQ(Para("AB", {span}, boxed(boxes)).created, GLAYINLINE_ERR_INVALID);
}

// ---- leaders

TEST(LayoutLeader, ALeaderTakesTheLinesRoomAndShowsWholeCopies) {
  Font font({'A', 'B', ' '});
  GLAYINLINE_InlineObject dots{};
  dots.advance = kLetter;
  dots.ascent = 64;
  dots.leader = true;
  auto spans_of = [&](size_t before, size_t after) {
    std::vector<GLAYINLINE_TextSpan> spans = {plain_span(font, before), plain_span(font, 3), plain_span(font, after)};
    spans[1].style.inline_object = &dots;
    return spans;
  };
  const std::string text = "AB\xEF\xBF\xBC" "A";
  Para para(text, spans_of(2, 1));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(8 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 1u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 3u);
  const GLAYINLINE_LineRun & leader = line.runs[1];
  EXPECT_EQ(leader.advance, 5 * kLetter);
  EXPECT_EQ(line.runs[2].pos, 7 * kLetter) << "what follows is at the line's end";
  EXPECT_EQ(leader.leader_count, 5u);
  EXPECT_EQ(leader.leader_pos, 2 * kLetter);
  /* A width that is not a whole number of copies: the grid is from the end edge. */
  ASSERT_EQ(para.lay(8 * kLetter + kLetter / 2), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].runs[1].leader_count, 5u);
  EXPECT_EQ(para.layout.lines[0].runs[1].leader_pos, 2 * kLetter + kLetter / 2);
  /* One copy does not fit after "AB": the leader and what follows go to the next line together. */
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[1].start, 2u);
  EXPECT_EQ(para.layout.lines[1].runs[0].advance, 2 * kLetter);
}

TEST(LayoutFirstLine, TheStopAllowsADifferentWhiteSpaceAndWrapModeAndVerticalText) {
  Font font(latin(), false, 0, 0, {{' ', 500}});
  const std::string text = "AAAA  AAAA AAAA AAAA AAAA";
  for (const GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL}) {
    GLAYINLINE_ParagraphOptions ordinary_options{};
    ordinary_options.writing_mode = mode;
    ordinary_options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    ordinary_options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
    Para ordinary(text, {plain_span(font, text.size())}, ordinary_options);
    ASSERT_EQ(ordinary.created, GLAYINLINE_OK);
    for (const bool nowrap : {false, true}) {
      GLAYINLINE_ParagraphOptions first_options = ordinary_options;
      first_options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
      first_options.no_wrap = nowrap;
      Para first(text, {plain_span(font, text.size())}, first_options);
      ASSERT_EQ(first.created, GLAYINLINE_OK);
      Room room;
      room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 11 * kLetter}}; };
      GLAYINLINE_FlowOptions o = flow_of(room);
      size_t stop = 0;
      ASSERT_EQ(glayinline_first_line_stop(first.p, ordinary.p, &o, &stop, nullptr), GLAYINLINE_OK);
      /* Balanced: the first line stops short of the greedy 11. A first line that does not wrap takes the text. */
      EXPECT_EQ(stop, nowrap ? text.size() : 6u) << "mode " << mode << " nowrap " << nowrap;
      if (nowrap) continue;
      o.start_byte = stop;
      GLAYINLINE_Layout layout{};
      ASSERT_EQ(glayinline_paragraph_layout_boxes(ordinary.p, &o, &layout, nullptr), GLAYINLINE_OK);
      ASSERT_GT(layout.line_count, 0u);
      EXPECT_EQ(layout.lines[0].start, stop);
      glayinline_layout_free(&layout);
    }
  }
}

// ---- text-group-align

TEST(LayoutTextGroupAlign, LinesArePaddedByTheGroupsShortestRemainingSpace) {
  Font font({'A', 'B', 'C', ' '});
  // At 6 letters: "AAAA " (4 letters, 2 left) and "BB CC" (4.5 letters, 1.5 left).
  const std::string text = "AAAA BB CC";
  const double width = 6 * kLetter, group = kLetter + kLetter / 2;
  auto offsets = [&](GLAYINLINE_TextGroupAlign value, double space, GLAYINLINE_Align align = GLAYINLINE_ALIGN_START,
                     std::vector<double> * extents = nullptr, std::vector<double> * remaining = nullptr) {
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    o.text_group_align = value;
    o.text_group_space = space;
    o.align = align;
    Para para(text, {plain_span(font, text.size())}, o);
    std::vector<double> out;
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    if (para.created != GLAYINLINE_OK) return out;
    EXPECT_EQ(para.lay(width), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.line_count, 2u);
    for (size_t l = 0; l < para.layout.line_count; l++) {
      out.push_back(para.layout.lines[l].offset);
      const GLAYINLINE_Line & line = para.layout.lines[l];
      EXPECT_EQ(line.runs[0].glyphs[0].pen_x, line.offset) << "the glyphs move with their line, " << l;
      if (extents) extents->push_back(para.layout.lines[l].extent);
      if (remaining) remaining->push_back(para.layout.lines[l].remaining);
    }
    return out;
  };
  std::vector<double> remaining;
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_NONE, group, GLAYINLINE_ALIGN_START, nullptr, &remaining),
      (std::vector<double>{0, 0}));
  EXPECT_EQ(remaining, (std::vector<double>{2 * kLetter, group})) << "what the caller takes the least of";
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_START, group), (std::vector<double>{0, 0}));
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_LEFT, group), (std::vector<double>{0, 0}));
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_END, group), (std::vector<double>{group, group}));
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_RIGHT, group), (std::vector<double>{group, group}));
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_CENTER, group), (std::vector<double>{group / 2, group / 2}));
  // text-align works within the room left: right-aligned in the 4.5 letters a start group leaves.
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_START, group, GLAYINLINE_ALIGN_RIGHT),
      (std::vector<double>{kLetter / 2, 0}));
  {
    // Justification too: "A AA " (3.5 letters, 2.5 left) over "BBBB" (2 left) fills 4 letters, not 6.
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    o.text_group_align = GLAYINLINE_TEXT_GROUP_ALIGN_CENTER;
    o.text_group_space = 2 * kLetter;
    o.align = GLAYINLINE_ALIGN_JUSTIFY;
    const std::string spaced = "A AA BBBB";
    Para para(spaced, {plain_span(font, spaced.size())}, o);
    ASSERT_EQ(para.lay(width), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    EXPECT_TRUE(para.layout.lines[0].justified);
    EXPECT_EQ(para.layout.lines[0].extent, width - 2 * kLetter);
    EXPECT_EQ(para.layout.lines[0].offset, kLetter);
  }
  // Sideways-lr runs up the page: line-left is the bottom. LEFT pads line-right (the top), RIGHT the bottom.
  for (GLAYINLINE_TextGroupAlign value : {GLAYINLINE_TEXT_GROUP_ALIGN_LEFT, GLAYINLINE_TEXT_GROUP_ALIGN_RIGHT}) {
    GLAYINLINE_ParagraphOptions o{};
    o.writing_mode = GLAYINLINE_WRITING_SIDEWAYS_LR;
    o.text_group_align = value;
    o.text_group_space = group;
    Para para("AA", {plain_span(font, 2)}, o);
    ASSERT_EQ(para.lay(width), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    const double pad = value == GLAYINLINE_TEXT_GROUP_ALIGN_RIGHT ? group : 0;
    EXPECT_EQ(line.runs[0].glyphs[0].pen_y, width - pad);
    EXPECT_EQ(line.box.y, value == GLAYINLINE_TEXT_GROUP_ALIGN_LEFT ? group : 0);
    EXPECT_EQ(line.box.height, width - group);
  }
  // No line is padded past its own remaining space.
  EXPECT_EQ(offsets(GLAYINLINE_TEXT_GROUP_ALIGN_RIGHT, 10 * kLetter), (std::vector<double>{2 * kLetter, group}));
  // Validation.
  GLAYINLINE_ParagraphOptions bad{};
  bad.text_group_align = static_cast<GLAYINLINE_TextGroupAlign>(6);
  EXPECT_NE(Para(text, {plain_span(font, text.size())}, bad).created, GLAYINLINE_OK);
  bad.text_group_align = GLAYINLINE_TEXT_GROUP_ALIGN_START;
  bad.text_group_space = -1;
  EXPECT_NE(Para(text, {plain_span(font, text.size())}, bad).created, GLAYINLINE_OK);
}

// ---- white-space-trim

namespace {

/** The characters of @p text that some glyph of the laid-out paragraph takes room for, in text order. */
std::string drawn_text(const std::string & text, const std::vector<GLAYINLINE_TextSpan> & spans,
    const GLAYINLINE_ParagraphOptions & options, size_t * lines = nullptr) {
  Para para(text, spans, options);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  if (para.created != GLAYINLINE_OK) return "<refused>";
  EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  std::set<uint32_t> bytes;
  for (size_t l = 0; l < para.layout.line_count; l++) {
    for (size_t r = 0; r < para.layout.lines[l].run_count; r++) {
      for (size_t g = 0; g < para.layout.lines[l].runs[r].glyph_count; g++) {
        if (para.layout.lines[l].runs[r].glyphs[g].advance != 0) bytes.insert(para.layout.lines[l].runs[r].glyphs[g].cluster);
      }
    }
  }
  if (lines) *lines = para.layout.line_count;
  std::string out;
  for (uint32_t b : bytes) out += text[b];
  return out;
}

}  // namespace

TEST(LayoutTrim, ABoxDiscardsTheCollapsibleWhiteSpaceBeforeOrAfterIt) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 3), b = plain_span(font, 1), c = plain_span(font, 3);
  const std::string text = "A  B  C";
  auto with = [&](unsigned trim, GLAYINLINE_WhiteSpaceCollapse collapse) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(b, 0, 3, 4)};
    boxes[0].white_space_trim = trim;
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.white_space_collapse = collapse;
    return drawn_text(text, {a, b, c}, o);
  };
  const auto collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  EXPECT_EQ(with(0, collapse), "A B C");
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE, collapse), "AB C");
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_AFTER, collapse), "A BC");
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE | GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_AFTER, collapse),
      "ABC");
  // Preserved white space is not collapsible: before and after leave it.
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE | GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_AFTER,
                GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE), text);
  // Before reaches back across the boxes the white space is in.
  GLAYINLINE_TextSpan a1 = plain_span(font, 1), s1 = plain_span(font, 1), s2 = plain_span(font, 1);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(s1, 0, 1, 2), box_of(b, 0, 3, 4)};
  boxes[1].white_space_trim = GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE;
  GLAYINLINE_ParagraphOptions o = boxed(boxes);
  o.white_space_collapse = collapse;
  EXPECT_EQ(drawn_text(text, {a1, s1, s2, b, c}, o), "AB C");
  boxes[1].white_space_trim = 16;
  GLAYINLINE_ParagraphOptions bad = boxed(boxes);
  Para refused(text, {a1, s1, s2, b, c}, bad);
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutTrim, ABoxsDiscardInnerTakesAllWhiteSpaceAtItsEdgesEvenPreserved) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 1), b = plain_span(font, 5), c = plain_span(font, 1);
  const std::string text = "A \t B C";   // the box holds " \t B ", preserved
  auto with = [&](unsigned trim) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(b, 0, 1, 6)};
    boxes[0].white_space_trim = trim;
    return drawn_text(text, {a, b, c}, boxed(boxes));
  };
  EXPECT_EQ(with(0), text);
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER), "ABC");
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_START), "AB C");
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_END), "A \t BC");
}

TEST(LayoutTrim, TheBlocksDiscardInnerTakesWhiteSpaceThroughTheSegmentBreakNextToItsContent) {
  // CSS Text 4's example: a preformatted block keeps its contents' indentation and inner breaks, not the source's
  // breaks after the opening tag and before the closing one.
  Font font(latin());
  const std::string text = " \n\n  A\n\n  B \n \n ";
  GLAYINLINE_TextSpan span = plain_span(font, text.size());
  auto with = [&](unsigned trim, size_t * lines) {
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_trim = trim;
    return drawn_text(text, {span}, o, lines);
  };
  size_t untrimmed = 0, trimmed = 0, start_only = 0;
  with(0, &untrimmed);
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER, &trimmed), "  A  B ");
  EXPECT_EQ(trimmed, 3u) << "A, the empty line, B";
  EXPECT_EQ(untrimmed, 7u);
  EXPECT_EQ(with(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_START, &start_only), "  A  B   ");
  EXPECT_EQ(start_only, 5u);
  // With no segment break before the first character, nothing at the start goes.
  GLAYINLINE_TextSpan plain = plain_span(font, 3);
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_trim = GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER;
  EXPECT_EQ(drawn_text("  A", {plain}, o), "  A");
  o.white_space_trim = GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE;
  Para refused("  A", {plain}, o);
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID) << "nothing before the block is in its paragraph";
}

// ---- the inline box tree

TEST(LayoutBoxes, ABoxsShiftIsCarriedByWhatIsInsideItAndItsStrutCounts) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 1), b = plain_span(font, 1), c = plain_span(font, 1);
  Para plain("ABC", {a, b, c});
  ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const double height = plain.layout.lines[0].box.height;

  // Two nested boxes, each raised by 100: B's text sits 100 up, C's 200.
  GLAYINLINE_InlineBox boxes[2] = {box_of(a, 0, 1, 3), box_of(a, 1, 2, 3)};
  boxes[0].style.baseline_shift = boxes[1].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  boxes[0].style.baseline_shift_value = boxes[1].style.baseline_shift_value = 100;
  GLAYINLINE_ParagraphOptions o{};
  o.boxes = boxes;
  o.box_count = 2;
  Para nested("ABC", {a, b, c}, o);
  ASSERT_EQ(nested.created, GLAYINLINE_OK);
  ASSERT_EQ(nested.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = nested.layout.lines[0];
  ASSERT_EQ(line.run_count, 3u);
  EXPECT_NEAR(line.runs[0].glyphs[0].y - line.runs[1].glyphs[0].y, 100, 0.5);
  EXPECT_NEAR(line.runs[0].glyphs[0].y - line.runs[2].glyphs[0].y, 200, 0.5);
  EXPECT_NEAR(line.box.height, height + 200, 0.5);

  // A taller strut on a box counts though no text is set in that size.
  GLAYINLINE_InlineBox tall = box_of(a, 0, 1, 2);
  tall.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, height + 500};
  o.boxes = &tall;
  o.box_count = 1;
  Para strut("ABC", {a, b, c}, o);
  ASSERT_EQ(strut.created, GLAYINLINE_OK);
  ASSERT_EQ(strut.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_NEAR(strut.layout.lines[0].box.height, height + 500, 1.0);
}

TEST(LayoutBoxes, ATopAlignedBoxMovesAsOneWithWhatItHolds) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 1), b = plain_span(font, 1), c = plain_span(font, 1);
  GLAYINLINE_InlineBox boxes[3] = {box_of(a, 0, 0, 1), box_of(a, 0, 1, 3), box_of(a, 2, 2, 3)};
  boxes[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  boxes[0].style.baseline_shift_value = 1000;          // makes the line tall
  boxes[1].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_TOP;
  boxes[2].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  boxes[2].style.baseline_shift_value = 100;           // C above B, so C is what touches the top
  GLAYINLINE_ParagraphOptions o{};
  o.boxes = boxes;
  o.box_count = 3;
  Para para("ABC", {a, b, c}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.run_count, 3u);
  EXPECT_NEAR(line.runs[1].glyphs[0].y - line.runs[2].glyphs[0].y, 100, 0.5);
  EXPECT_NEAR(line.runs[2].glyphs[0].y - line.runs[2].ascent, line.box.y, 1.0);
}

TEST(LayoutBoxes, ATreeThatIsNotOneIsRefused) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 1), b = plain_span(font, 1), c = plain_span(font, 1);
  auto refused = [&](std::vector<GLAYINLINE_InlineBox> boxes, std::vector<GLAYINLINE_TextSpan> spans) {
    GLAYINLINE_ParagraphOptions o{};
    o.boxes = boxes.data();
    o.box_count = boxes.size();
    Para para("ABC", spans, o);
    return para.created == GLAYINLINE_ERR_INVALID;
  };
  EXPECT_TRUE(refused({box_of(a, 1, 0, 1)}, {a, b, c})) << "its own parent";
  EXPECT_TRUE(refused({box_of(a, 0, 2, 1)}, {a, b, c})) << "ends before it starts";
  EXPECT_TRUE(refused({box_of(a, 0, 0, 4)}, {a, b, c})) << "past the text";
  EXPECT_TRUE(refused({box_of(a, 0, 0, 2), box_of(a, 0, 1, 3)}, {a, b, c})) << "siblings overlap";
  EXPECT_TRUE(refused({box_of(a, 0, 0, 1), box_of(a, 1, 1, 2)}, {a, b, c})) << "a child outside its parent";
  EXPECT_TRUE(refused({box_of(a, 0, 1, 2), box_of(a, 0, 0, 1)}, {a, b, c})) << "not in document order";
  GLAYINLINE_TextSpan two = plain_span(font, 2);
  EXPECT_TRUE(refused({box_of(a, 0, 1, 3)}, {two, c})) << "starts inside a span";
  GLAYINLINE_TextSpan raised = b;
  raised.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_SUPER;
  EXPECT_TRUE(refused({box_of(a, 0, 1, 2)}, {a, raised, c})) << "a span in a box with a shift of its own";
}

TEST(LayoutBoxes, NestedBoxesAddTheirEdgesAndOnlyTheClonedOnesRepeatThem) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 5);
  // An outer sliced box and an inner cloned one over the same text.
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 5, 100, 20), box_of(span, 1, 0, 5, 40, 10, true)};
  Para para("AB CD", {span}, boxed(boxes));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_NEAR(para.layout.lines[0].runs[0].edge_before, 140, 0.5);
  EXPECT_NEAR(para.layout.lines[0].extent, 2 * kLetter + 140 + 10, 0.5);
  EXPECT_NEAR(para.layout.lines[1].runs[0].edge_before, 40, 0.5);
  EXPECT_NEAR(para.layout.lines[1].extent, 2 * kLetter + 40 + 30, 0.5);
}

TEST(LayoutBoxes, RubyAndEmphasisAreShapedWithoutTheBoxesOfTheirBase) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 5);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 5, 80)};
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = 0;
  ruby.base_end = 5;   // wraps, so the lines make fragments of the ruby too
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style = span.style;
  ruby.text = "BA DC";   // not the base's own text, which would hide it
  ruby.text_length = 5;
  GLAYINLINE_Annotation emphasis{};
  emphasis.base_end = 5;
  emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  emphasis.position = GLAYINLINE_ANNOTATION_OVER;
  emphasis.style = span.style;
  emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
  emphasis.text = "A";
  emphasis.text_length = 1;
  for (const GLAYINLINE_Annotation & annotation : {ruby, emphasis}) {
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &annotation;
    o.annotation_count = 1;
    Para para("AB CD", {span}, boxed(boxes, o));
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(1000), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    EXPECT_GE(para.layout.lines[0].annotation_count, 1u);   // emphasis has one per character
  }
}

namespace {
/** The pieces of a line as "box:pos+size" with "<" and ">" for the start and end edges drawn. */
std::string pieces_of(const GLAYINLINE_Line & line) {
  std::string out;
  for (size_t i = 0; i < line.box_count; i++) {
    const GLAYINLINE_BoxPiece & piece = line.boxes[i];
    out += (i ? " " : "") + std::to_string(piece.box) + ":" + std::to_string(std::lround(piece.pos)) + "+"
        + std::to_string(std::lround(piece.size)) + (piece.start_edge ? "<" : "") + (piece.end_edge ? ">" : "");
  }
  return out;
}
}  // namespace

TEST(LayoutBoxPieces, ABoxHasAPieceOnEachLineWithItsEdgesWhereTheyAreDrawn) {
  Font font(latin());   // each letter 320 long
  GLAYINLINE_TextSpan a = plain_span(font, 3), b = plain_span(font, 5);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(b, 0, 3, 8, 80, 160), box_of(b, 1, 3, 8, 240)};
  Para para("AB CD EF", {a, b}, boxed(boxes));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  // "AB " is 800 long, and the space in the boxes 160.
  EXPECT_EQ(pieces_of(para.layout.lines[0]), "0:800+1920<> 1:880+1680<>");
  const GLAYINLINE_BoxPiece & outer = para.layout.lines[0].boxes[0];
  EXPECT_EQ(outer.baseline, para.layout.lines[0].baseline);
  EXPECT_EQ(outer.ascent, 512);
  EXPECT_EQ(outer.descent, 128);
  ASSERT_EQ(para.lay(1400), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 3u);
  EXPECT_EQ(pieces_of(para.layout.lines[0]), "");
  EXPECT_EQ(pieces_of(para.layout.lines[1]), "0:0+960< 1:80+880<");
  EXPECT_EQ(pieces_of(para.layout.lines[2]), "0:0+800> 1:0+640>");
}

TEST(LayoutBoxPieces, ReorderingGivesABoxMoreThanOnePiece) {
  Font font(latin_and_hebrew());
  const std::string inside = "B \xD7\x90\xD7\x91", outside = " \xD7\x92\xD7\x93";
  GLAYINLINE_TextSpan a = plain_span(font, inside.size()), b = plain_span(font, outside.size());
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(a, 0, 0, inside.size(), 80, 160)};
  Para para(inside + outside, {a, b}, boxed(boxes));
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.box_count, 2u) << pieces_of(line);
  EXPECT_TRUE(line.boxes[0].start_edge);
  EXPECT_FALSE(line.boxes[0].end_edge);
  EXPECT_TRUE(line.boxes[1].end_edge);
  EXPECT_EQ(line.boxes[0].pos, 0);
  EXPECT_EQ(line.boxes[1].pos + line.boxes[1].size, line.extent);
}

TEST(LayoutBoxPieces, EmptyBoxesHaveAPieceWhereTheyStand) {
  Font font(latin());
  GLAYINLINE_TextSpan a = plain_span(font, 1), b = plain_span(font, 1);
  // Between the letters: an empty box with two empty ones inside it, then one beside it.
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(a, 0, 1, 1, 80, 80), box_of(a, 1, 1, 1, 160), box_of(a, 1, 1, 1),
      box_of(a, 0, 1, 1, 0, 240)};
  Para para("AB", {a, b}, boxed(boxes));
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(pieces_of(para.layout.lines[0]), "0:320+320<> 1:400+160<> 2:560+0<> 3:640+240<>");
  // Inside a box that ends there, and one outside it.
  const std::vector<GLAYINLINE_InlineBox> held = {box_of(a, 0, 0, 1, 80, 80), box_of(a, 1, 1, 1, 160), box_of(a, 0, 1, 1, 240)};
  Para nested("AB", {a, b}, boxed(held));
  ASSERT_EQ(nested.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(pieces_of(nested.layout.lines[0]), "0:0+640<> 1:400+160<> 2:640+240<>");
  // Alone on a line.
  GLAYINLINE_TextSpan none = plain_span(font, 0);
  const std::vector<GLAYINLINE_InlineBox> alone = {box_of(none, 0, 0, 0, 80, 160)};
  Para empty("", {none}, boxed(alone));
  ASSERT_EQ(empty.lay(1000), GLAYINLINE_OK);
  EXPECT_EQ(pieces_of(empty.layout.lines[0]), "0:0+240<>");
}

TEST(LayoutBoxPieces, TheyFollowAlignmentTheShiftAndTheDirection) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 2);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 2, 80, 160)};
  boxes[0].direction = GFNT_BIDI_RTL;
  boxes[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  boxes[0].style.baseline_shift_value = 64;
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_RIGHT;
  Para para("AB", {span}, boxed(boxes, o));
  ASSERT_EQ(para.lay(2000), GLAYINLINE_OK) << para.created;
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(pieces_of(line), "0:1120+880<>");
  EXPECT_EQ(line.runs[0].edge_before, 160) << "the end edge of a right-to-left box";
  EXPECT_EQ(line.boxes[0].baseline, line.baseline - 64);
}

TEST(LayoutBoxPieces, TheyMoveWithTheirLinesIntoColumns) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 7);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 7)};
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  Para para("A\nB\nC\nD", {span}, boxed(boxes, o));
  GLAYINLINE_ColumnOptions options{};
  options.inline_size = 640;
  options.block_extent = 1280;
  options.count = 2;
  GLAYINLINE_ColumnLayout columns{};
  ASSERT_EQ(glayinline_paragraph_layout_columns(para.p, &options, &columns, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(columns.layout.line_count, 4u);
  for (size_t i = 0; i < 4; i++) {
    const GLAYINLINE_Line & line = columns.layout.lines[i];
    ASSERT_EQ(line.box_count, 1u) << i;
    EXPECT_EQ(line.boxes[0].pos, line.offset) << i;
    EXPECT_EQ(line.boxes[0].baseline, line.baseline) << i;
  }
  glayinline_column_layout_free(&columns);
}

TEST(LayoutBoxPieces, InColumnsOfVerticalTextTheyRunDownAndAcross) {
  Font font(latin());
  GLAYINLINE_TextSpan span = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(span, 0, 0, 2, 80, 160)};
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_VERTICAL_RL, GLAYINLINE_WRITING_SIDEWAYS_LR}) {
    GLAYINLINE_ParagraphOptions o{};
    o.writing_mode = mode;
    Para para("AB", {span}, boxed(boxes, o));
    ASSERT_EQ(para.lay(2000), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.box_count, 1u);
    const GLAYINLINE_BoxPiece & piece = line.boxes[0];
    EXPECT_EQ(piece.pos, line.offset) << mode;
    EXPECT_EQ(piece.size, line.extent) << mode;
    EXPECT_EQ(piece.baseline, line.baseline) << mode;
    EXPECT_NEAR(piece.ascent + piece.descent, 640, 1) << mode;
  }
}

TEST(LayoutSaBreaking, EveryAllocationFailureWithBoxesIsReportedAndNothingLeaks) {
  // Thai broken by a provider inside two nested boxes, laid wrapped, justified and cut off with a mark.
  Font font({0xE01, 0xE02, 0xE03, 0xE04, '.'});
  const std::string text = "\xE0\xB8\x81\xE0\xB8\x82\xE0\xB8\x83\xE0\xB8\x84";
  const GLAYINLINE_TextSpan span = plain_span(font, 3);
  GLAYINLINE_TextSpan spans[3] = {span, plain_span(font, 6), span};   // the boxes' ends are span ends
  GLAYINLINE_InlineBox boxes[2] = {box_of(span, 0, 0, 12), box_of(span, 1, 3, 9)};
  boxes[0].edge_start = boxes[0].edge_end = 10;
  boxes[1].clone = true;
  boxes[1].edge_start = 10;
  size_t calls = 0;
  for (int mode = 0; mode < 3; ++mode) {
    GLAYINLINE_ParagraphOptions o{};
    o.sa_break_provider.ctx = &calls;
    o.sa_break_provider.sa_break_at = break_after_two;
    o.boxes = boxes;
    o.box_count = 2;
    o.align = mode == 1 ? GLAYINLINE_ALIGN_JUSTIFY : GLAYINLINE_ALIGN_START;
    o.max_lines = mode == 2 ? 1 : 0;
    o.ellipsis = mode == 2 ? "." : nullptr;
    size_t requests = SIZE_MAX;
    for (size_t fail = SIZE_MAX; fail == SIZE_MAX || fail < requests; ++fail) {
      glayinlinetest::FailingAllocator failing(fail);
      GLAYINLINE_Paragraph * p = nullptr;
      GLAYINLINE_Layout l{};
      GLAYINLINE_Result r = glayinlinetest::create_in_64ths(text.data(), text.size(), spans, 3, &o, failing.get(), &p,
          nullptr);
      if (r == GLAYINLINE_OK) {
        r = glayinline_paragraph_layout(p, 1000, &l, nullptr);
      }
      if (fail == SIZE_MAX) {
        EXPECT_EQ(r, GLAYINLINE_OK) << mode;
        requests = failing.requests();
      }
      EXPECT_TRUE(r == GLAYINLINE_OK || r == GLAYINLINE_ERR_OOM) << mode << " request " << fail << ": " << r;
      glayinline_layout_free(&l);
      glayinline_paragraph_free(p);
      EXPECT_EQ(failing.live(), 0u) << mode << " request " << fail << " leaked";
    }
  }
}

namespace {
GLAYINLINE_Annotation ruby_over(const GLAYINLINE_TextSpan & span, size_t start, size_t end, const char * text,
    GLAYINLINE_AnnotationAlign align) {
  GLAYINLINE_Annotation ruby{};
  ruby.base_start = start;
  ruby.base_end = end;
  ruby.style = span.style;
  ruby.text = text;
  ruby.text_length = strlen(text);
  ruby.align = align;
  ruby.overhang = GLAYINLINE_RUBY_OVERHANG_AUTO;
  return ruby;
}
}  // namespace

TEST(LayoutRubyAlign, TheWholeExcessIsPutAroundTheBaseAsTheAlignmentSays) {
  // Two letters under six: 4 letters more than the base, whichever way they are spread. Nothing may hang here:
  // the text after is annotated too. Under inter-character every letter is a justification opportunity.
  Font font(latin());
  const GLAYINLINE_TextSpan span = plain_span(font, 3);
  struct Case { GLAYINLINE_AnnotationAlign align; double a, b; } cases[] = {
      {GLAYINLINE_ANNOTATION_ALIGN_START, 0, 1},
      {GLAYINLINE_ANNOTATION_ALIGN_CENTER, 2, 3},
      {GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, 0, 5},
      {GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND, 1, 4},
  };
  for (const Case & c : cases) {
    GLAYINLINE_Annotation both[2] = {ruby_over(span, 0, 2, "ABCABC", c.align), ruby_over(span, 2, 3, "A", c.align)};
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = both;
    o.annotation_count = 2;
    o.justify = GLAYINLINE_JUSTIFY_INTER_CHARACTER;
    Para para("ABC", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.align;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << c.align;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_EQ(line.extent, 7 * kLetter) << c.align;
    EXPECT_EQ(line.runs[0].glyphs[0].x, c.a * kLetter) << c.align;
    EXPECT_EQ(line.runs[0].glyphs[1].x, c.b * kLetter) << c.align;
    EXPECT_EQ(line.runs[0].glyphs[2].x, 6 * kLetter) << c.align;
    EXPECT_EQ(line.annotations[0].box.x, 0) << c.align;
  }
}

TEST(LayoutRubyAlign, SpaceBetweenAndAroundSpreadOnlyAtTheBasesJustificationOpportunities) {
  // css-ruby-1 ruby-align: the room goes at the base's justification opportunities, space-around with one more
  // split half to each end; with none the base is centered. Under text-justify: auto, Latin letters have none and
  // a space has one; ideographs have one between each (inter-character for Han, Kana and Hangul). The space is
  // half a letter wide.
  Font font({0x4E00, 0x4E8C, 'A', 'B', ' '});
  struct Case {
    const char * base;
    GLAYINLINE_Justify justify;
    GLAYINLINE_AnnotationAlign align;
    double x[3];
  } cases[] = {
      {"ABA", GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, {1.5, 2.5, 3.5}},
      {"ABA", GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND, {1.5, 2.5, 3.5}},
      {"ABA", GLAYINLINE_JUSTIFY_INTER_CHARACTER, GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, {0, 2.5, 5}},
      {"A A", GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, {0, 1, 5}},
      {"A A", GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND, {0.875, 1.875, 4.125}},
      {"A A", GLAYINLINE_JUSTIFY_NONE, GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, {1.75, 2.75, 3.25}},
      {"一二一", GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, {0, 2.5, 5}},
      {"一二一", GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND, {0.5, 2.5, 4.5}},
      {"一二一", GLAYINLINE_JUSTIFY_INTER_WORD, GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, {1.5, 2.5, 3.5}},
  };
  for (const Case & c : cases) {
    const GLAYINLINE_TextSpan span = plain_span(font, strlen(c.base));
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, strlen(c.base), "ABABAB", c.align);
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    o.justify = c.justify;
    Para para(c.base, {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.base;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << c.base;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_EQ(line.extent, 6 * kLetter) << c.base << " " << c.justify << " " << c.align;
    ASSERT_EQ(line.run_count, 1u);
    ASSERT_EQ(line.runs[0].glyph_count, 3u);
    for (int g = 0; g < 3; g++) {
      EXPECT_EQ(line.runs[0].glyphs[g].x, (GFNT_F26Dot6)(c.x[g] * kLetter))
          << c.base << " " << c.justify << " " << c.align << " glyph " << g;
    }
  }
}

TEST(LayoutRubyAlign, ABaseTakesItsOwnRubyAlignWhereItIsNotTheAnnotations) {
  // ruby-align on the rb, not the rt: the base is spread as its own says, the annotation placed as its says.
  Font font({0x4E00, 0x4E8C, 'A', 'B'});
  const GLAYINLINE_TextSpan span = plain_span(font, 6);
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 6, "AB", GLAYINLINE_ANNOTATION_ALIGN_START);
  ruby.style.size = kSize * 4;   // eight letters of the text: two longer than the base
  ruby.base_align = GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN;
  ruby.base_align_set = true;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("一二", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.extent, 8 * kLetter);
  EXPECT_EQ(line.runs[0].glyphs[0].x, 0) << "space-between, not start: the first ideograph at the start";
  EXPECT_EQ(line.runs[0].glyphs[1].x, 7 * kLetter) << "and the last at the end";
  EXPECT_EQ(line.annotations[0].box.x, 0);

  ruby.base_align_set = false;   // control: the base takes the annotation's start
  Para start("一二", {span}, o);
  ASSERT_EQ(start.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(start.layout.lines[0].runs[0].glyphs[1].x, kLetter);

  ruby.base_align_set = true;
  ruby.base_align = (GLAYINLINE_AnnotationAlign)99;
  Para bad("一二", {span}, o);
  EXPECT_EQ(bad.created, GLAYINLINE_ERR_INVALID);
}

// css-ruby-1 "Column sizing": a spanning annotation longer than its bases gives each column an equal share of the
// difference, and each base places its share by its own ruby-align.
TEST(LayoutRubyAlign, ASpanningAnnotationSharesItsRoomAmongItsColumns) {
  Font font({'A', 'B'});
  const GLAYINLINE_TextSpan span = plain_span(font, 3);
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 3, "AB", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize * 4;   // eight letters over three
  const GLAYINLINE_RubyColumn columns[] = {
      {1, GLAYINLINE_ANNOTATION_ALIGN_START}, {2, GLAYINLINE_ANNOTATION_ALIGN_CENTER}};
  ruby.columns = columns;
  ruby.column_count = 2;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  auto at = [](const Para & para, int g) { return para.layout.lines[0].runs[0].glyphs[g].x; };
  {
    Para para("ABA", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.lines[0].extent, 8 * kLetter);
    EXPECT_EQ(at(para, 0), 0) << "start: its share of 2.5 letters follows it";
    EXPECT_EQ(at(para, 1), (GFNT_F26Dot6)(4.75 * kLetter)) << "centered in its 4.5 letters";
    EXPECT_EQ(at(para, 2), (GFNT_F26Dot6)(5.75 * kLetter));
  }
  ruby.column_count = 0;
  ruby.columns = nullptr;
  {
    Para para("ABA", {span}, o);   // control: one base, centered as a whole
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(at(para, 0), (GFNT_F26Dot6)(2.5 * kLetter));
  }
  const GLAYINLINE_RubyColumn short_of[] = {{1, GLAYINLINE_ANNOTATION_ALIGN_START}};
  ruby.columns = short_of;
  ruby.column_count = 1;
  Para bad("ABA", {span}, o);
  EXPECT_EQ(bad.created, GLAYINLINE_ERR_INVALID);
}

// A forced break divides the bases: the columns on each line share that line's difference.
TEST(LayoutRubyAlign, ASpanningAnnotationsColumnsAreDividedWithItsBase) {
  Font font({'A', 'B', 0x2028, ' '});
  const std::string base = "A\xE2\x80\xA8" "AA";
  const GLAYINLINE_TextSpan span = plain_span(font, base.size());
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, base.size(), "BBBBBBBB BBBBBBBBBBBBBBBB",
      GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  const GLAYINLINE_RubyColumn columns[] = {{4, GLAYINLINE_ANNOTATION_ALIGN_START},
      {1, GLAYINLINE_ANNOTATION_ALIGN_START}, {1, GLAYINLINE_ANNOTATION_ALIGN_START}};
  ruby.columns = columns;
  ruby.column_count = 3;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para(base, {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & second = para.layout.lines[1];
  ASSERT_GE(second.run_count, 1u);
  ASSERT_EQ(second.runs[0].glyph_count, 2u);
  EXPECT_EQ(second.runs[0].glyphs[0].x, 0);
  EXPECT_EQ(second.runs[0].glyphs[1].x, second.extent / 2) << "two columns, an equal share each";
}

// A merged annotation's columns are its siblings' bases, each placed by its own base's ruby-align.
TEST(LayoutRubyAlign, AMergedAnnotationsBasesEachTakeTheirOwnRubyAlign) {
  Font font({'A', 'B'});
  const GLAYINLINE_TextSpan span = plain_span(font, 2);
  std::vector<GLAYINLINE_Annotation> ruby = {
      ruby_over(span, 0, 1, "AAAA", GLAYINLINE_ANNOTATION_ALIGN_START),
      ruby_over(span, 1, 2, "BBBB", GLAYINLINE_ANNOTATION_ALIGN_START)};
  for (auto & r : ruby) {
    r.style.size = kSize * 2;
    r.merge = true;
    r.base_align_set = true;
  }
  ruby[0].base_align = GLAYINLINE_ANNOTATION_ALIGN_START;
  ruby[1].base_align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = ruby.data();
  o.annotation_count = ruby.size();
  Para para("AB", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 1u) << "merged though their bases' ruby-align differs";
  EXPECT_EQ(line.extent, 16 * kLetter);
  EXPECT_EQ(line.runs[0].glyphs[0].x, 0);
  EXPECT_EQ(line.runs[0].glyphs[1].x, (GFNT_F26Dot6)(11.5 * kLetter)) << "centered in the second half";
}

TEST(LayoutRubyAlign, AnAnnotationNarrowerThanItsBaseIsSpreadBetweenItsCJKCharactersOnly) {
  // css-ruby-1: annotations take text-justify: ruby, whose opportunities are between two CJK characters only. An
  // annotation of half-size text one letter wide over a base four wide has three letters of room: space-between puts
  // them between its two ideographs, space-around the same with one more share split between its ends; Latin text
  // has none, and is centered.
  Font font({0x4E00, 0x4E8C, 0x4E09, 0x56DB, 'A', 'B'});
  const GLAYINLINE_TextSpan span = plain_span(font, 12);
  struct Case {
    const char * text;
    GLAYINLINE_AnnotationAlign align;
    double x0, x1;   // where its two glyphs are, in letters of the text
    int justify = -1;   // the annotation's own text-justify, where it has one
  } cases[] = {
      {"一二", GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, 0, 3.5},
      {"一二", GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND, 0.75, 2.75},
      {"一二", GLAYINLINE_ANNOTATION_ALIGN_CENTER, 1.5, 2},
      {"一二", GLAYINLINE_ANNOTATION_ALIGN_START, 0, 0.5},
      {"AB", GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, 1.5, 2},
      {"AB", GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND, 1.5, 2},
      {"AB", GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, 0, 3.5, GLAYINLINE_JUSTIFY_INTER_CHARACTER},
      {"一二", GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, 1.5, 2, GLAYINLINE_JUSTIFY_NONE},
      {"一二", GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN, 1.5, 2, GLAYINLINE_JUSTIFY_INTER_WORD},
  };
  for (const Case & c : cases) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 12, c.text, c.align);
    ruby.style.size = kSize / 2;
    ruby.has_text_justify = c.justify >= 0;
    if (ruby.has_text_justify) ruby.text_justify = (GLAYINLINE_Justify)c.justify;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("一二三四", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.text;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << c.text;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_EQ(line.extent, 4 * kLetter) << c.text << " " << c.align << ": the base is not spread";
    EXPECT_EQ(line.runs[0].glyphs[1].x, kLetter) << c.text << " " << c.align;
    ASSERT_EQ(line.annotation_count, 1u);
    const GLAYINLINE_LineAnnotation & a = line.annotations[0];
    ASSERT_EQ(a.run_count, 1u) << c.text << " " << c.align;
    ASSERT_EQ(a.runs[0].glyph_count, 2u);
    EXPECT_EQ(a.runs[0].glyphs[0].x, (GFNT_F26Dot6)(c.x0 * kLetter)) << c.text << " " << c.align;
    EXPECT_EQ(a.runs[0].glyphs[1].x, (GFNT_F26Dot6)(c.x1 * kLetter)) << c.text << " " << c.align;
  }
}

// An atomic inline that begins a spread base moves with the room put before it, as a letter does.
TEST(LayoutRubyAlign, AnObjectBeginningASpreadBaseMovesWithTheRoomBeforeIt) {
  Font font({'A', 'x'});
  int identity = 0;
  GLAYINLINE_InlineObject object{};
  object.advance = kLetter;
  object.ascent = 640;
  object.descent = 128;
  object.user = &identity;
  GLAYINLINE_TextSpan span = plain_span(font, 3);
  span.style.inline_object = &object;
  GLAYINLINE_Annotation ruby = ruby_over(plain_span(font, 3), 0, 3, "xxxx", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.base_align = GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND;
  ruby.base_align_set = true;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("\xEF\xBF\xBC", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.extent, 4 * kLetter);
  // The run starts where the room does: the object is at its glyph, past the room put before it.
  EXPECT_EQ(line.runs[0].pos, 0);
  EXPECT_EQ(line.runs[0].glyphs[0].x, 1.5 * kLetter);
  EXPECT_EQ(line.runs[0].glyphs[0].space_before, 1.5 * kLetter);
}

TEST(LayoutRubyAlign, ABaseOfOneCharacterAlignedSpaceBetweenIsCentered) {
  Font font(latin());
  const GLAYINLINE_TextSpan span = plain_span(font, 1);
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 1, "ABC", GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN);
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("A", {span}, o);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].extent, 3 * kLetter);
  EXPECT_EQ(para.layout.lines[0].runs[0].glyphs[0].x, kLetter);
  EXPECT_EQ(para.layout.lines[0].runs[0].glyphs[0].natural_advance, kLetter);
}

TEST(LayoutRubyOverhang, HangsOverEachNeighborNoMoreThanHalfACharacterOfTheRuby) {
  // The ruby is a quarter of the text's size: a base of one letter under eight of them is one letter too narrow,
  // half on each side, and half a character of the ruby (a quarter of a letter of the text) may hang over each side.
  Font font({0x4E00, 0x4E8C});
  const GLAYINLINE_TextSpan span = plain_span(font, 9);
  GLAYINLINE_Annotation ruby = ruby_over(span, 3, 6, "二二二二二二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 4;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("一二一", {span}, o);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.extent, 3.5 * kLetter);
  EXPECT_EQ(line.annotations[0].box.x, 0.75 * kLetter);
  EXPECT_EQ(line.annotations[0].box.width, 2 * kLetter);
  EXPECT_EQ(line.runs[0].glyphs[1].x, 1.25 * kLetter) << "centered under its ruby";
  // The width breaking counts is the width placed: the line holds in exactly that.
  ASSERT_EQ(para.lay(3.5 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 1u);

  // A neighbor that reaches further than the base would be written over, so nothing hangs over it.
  GLAYINLINE_TextSpan spans[3] = {plain_span(font, 3, 2 * kSize), plain_span(font, 3), plain_span(font, 3, 2 * kSize)};
  Para tall("一二一", {spans[0], spans[1], spans[2]}, o);
  ASSERT_EQ(tall.created, GLAYINLINE_OK);
  ASSERT_EQ(tall.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(tall.layout.lines[0].extent, 6 * kLetter);
}

TEST(LayoutRubyOverhang, TwoRubiesOverOneNeighborDoNotMeet) {
  Font font({0x4E00, 0x4E8C});
  const GLAYINLINE_TextSpan span = plain_span(font, 9);
  GLAYINLINE_Annotation both[2] = {ruby_over(span, 0, 3, "二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
      ruby_over(span, 6, 9, "二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = both;
  o.annotation_count = 2;
  Para para("一二一", {span}, o);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 2u);
  EXPECT_LE(line.annotations[0].box.x + line.annotations[0].box.width, line.annotations[1].box.x);
}

namespace {

/** A box with its own white-space pair. */
struct Ws {
  size_t parent, start, end;
  GLAYINLINE_WhiteSpaceCollapse collapse;
  bool no_wrap;
};

/**
 * The lines @p text makes at @p width letters, each as the bytes of the source it holds, with boxes of these pairs. A
 * span is made for each stretch between box ends.
 */
std::vector<std::string> boxed_lines(const std::string & text, std::vector<Ws> given, double width,
    GLAYINLINE_WhiteSpaceCollapse collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE, bool no_wrap = false) {
  Font font({'a', 'b', 'c', 'd', 0x4E00, 0x4E8C, ' '});
  std::vector<size_t> cuts = {0, text.size()};
  for (const Ws & w : given) {
    cuts.push_back(w.start);
    cuts.push_back(w.end);
  }
  std::sort(cuts.begin(), cuts.end());
  cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
  std::vector<GLAYINLINE_TextSpan> spans;
  for (size_t i = 0; i + 1 < cuts.size(); ++i) spans.push_back(plain_span(font, cuts[i + 1] - cuts[i]));
  std::vector<GLAYINLINE_InlineBox> boxes;
  for (const Ws & w : given) {
    GLAYINLINE_InlineBox box = box_of(spans[0], w.parent, w.start, w.end);
    box.has_white_space = true;
    box.white_space_collapse = w.collapse;
    box.no_wrap = w.no_wrap;
    boxes.push_back(box);
  }
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = collapse;
  o.no_wrap = no_wrap;
  o.boxes = boxes.data();
  o.box_count = boxes.size();
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};
  std::vector<std::string> lines;
  EXPECT_EQ(glayinlinetest::create_in_64ths(text.data(), text.size(), spans.data(), spans.size(), &o, nullptr, &p,
                nullptr), GLAYINLINE_OK);
  if (p && glayinline_paragraph_layout(p, width * kLetter, &layout, nullptr) == GLAYINLINE_OK) {
    for (size_t i = 0; i < layout.line_count; ++i) {
      const GLAYINLINE_Line & line = layout.lines[i];
      lines.push_back(text.substr(line.start, line.end - line.start));
    }
  }
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(p);
  return lines;
}

/** How many glyphs of each line take room. */
size_t visible_glyphs(const GLAYINLINE_Line & line) {
  size_t n = 0;
  for (size_t r = 0; r < line.run_count; ++r) {
    for (size_t g = 0; g < line.runs[r].glyph_count; ++g) n += line.runs[r].glyphs[g].advance > 0;
  }
  return n;
}

using Lines = std::vector<std::string>;
constexpr GLAYINLINE_WhiteSpaceCollapse kCollapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
constexpr GLAYINLINE_WhiteSpaceCollapse kPreserve = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;

}  // namespace

TEST(LayoutBoxWhiteSpace, ALineBreaksAfterASpaceOnlyIfTheBoxThatHoldsTheSpaceWraps) {
  EXPECT_EQ(boxed_lines("aaa bbb", {{0, 3, 4, kCollapse, true}}, 4), (Lines{"aaa bbb"}));
  EXPECT_EQ(boxed_lines("aaa bbb", {{0, 0, 4, kCollapse, true}}, 4), (Lines{"aaa bbb"}));
  EXPECT_EQ(boxed_lines("aaa bbb ccc ddd", {{0, 4, 11, kCollapse, true}}, 4),
      (Lines{"aaa ", "bbb ccc ", "ddd"}));
  // A box that wraps in a paragraph that does not: only its own space may be broken at.
  EXPECT_EQ(boxed_lines("aa bb cc dd", {{0, 3, 8, kCollapse, false}}, 2, kCollapse, true),
      (Lines{"aa bb ", "cc dd"}));
  EXPECT_EQ(boxed_lines("aa bb", {{0, 2, 3, kCollapse, false}}, 2, kCollapse, true), (Lines{"aa ", "bb"}));
}

TEST(LayoutBoxWhiteSpace, BetweenTwoCharactersTheNearestCommonAncestorDecides) {
  const std::string three = "\xE4\xB8\x80\xE4\xBA\x8C\xE4\xB8\x80";
  EXPECT_EQ(boxed_lines(three, {{0, 3, 6, kCollapse, true}}, 1).size(), 3u) << "the paragraph is around both pairs";
  const std::string four = three + "\xE4\xBA\x8C";
  EXPECT_EQ(boxed_lines(four, {{0, 3, 9, kCollapse, true}}, 1).size(), 3u) << "the box is around the middle pair";
  // Two boxes inside one that does not wrap: their own pairs do not matter between them.
  EXPECT_EQ(boxed_lines(three + three, {{0, 0, 18, kCollapse, true}, {1, 3, 6, kCollapse, false},
      {1, 6, 9, kCollapse, false}}, 1).size(), 1u);
}

TEST(LayoutBoxWhiteSpace, SpacesAreCollapsedAsTheirBoxSaysAndAcrossBoxes) {
  Font font({'a', 'b', 'c', ' '});
  struct Case { std::string text; std::vector<Ws> boxes; std::vector<size_t> glyphs; } cases[] = {
      {"a  b", {{0, 2, 4, kCollapse, false}}, {3}},                     // one space, across the box's start
      {"a  b", {{0, 0, 2, kPreserve, false}}, {4}},                     // a kept space and a collapsible one
      {"a  b", {{0, 2, 4, kPreserve, false}}, {4}},
      {"a  b", {{0, 1, 3, kPreserve, false}}, {4}},                     // both kept
      {"a\n b", {{0, 0, 2, kPreserve, false}}, {1, 1}},                 // none after a break that is kept
      {"a \n b c", {{0, 1, 5, GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS, false}}, {1, 3}},
  };
  for (const Case & c : cases) {
    std::vector<size_t> cuts = {0, c.text.size(), c.boxes[0].start, c.boxes[0].end};
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    std::vector<GLAYINLINE_TextSpan> spans;
    for (size_t i = 0; i + 1 < cuts.size(); ++i) spans.push_back(plain_span(font, cuts[i + 1] - cuts[i]));
    GLAYINLINE_InlineBox box = box_of(spans[0], 0, c.boxes[0].start, c.boxes[0].end);
    box.has_white_space = true;
    box.white_space_collapse = c.boxes[0].collapse;
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = kCollapse;
    o.boxes = &box;
    o.box_count = 1;
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout layout{};
    ASSERT_EQ(glayinlinetest::create_in_64ths(c.text.data(), c.text.size(), spans.data(), spans.size(), &o, nullptr,
                  &p, nullptr), GLAYINLINE_OK) << c.text;
    ASSERT_EQ(glayinline_paragraph_layout(p, 40 * kLetter, &layout, nullptr), GLAYINLINE_OK) << c.text;
    ASSERT_EQ(layout.line_count, c.glyphs.size()) << c.text << " " << c.boxes[0].start;
    for (size_t i = 0; i < c.glyphs.size(); ++i) {
      EXPECT_EQ(visible_glyphs(layout.lines[i]), c.glyphs[i]) << c.text << " " << c.boxes[0].start << " line " << i;
    }
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
}

TEST(LayoutBoxWhiteSpace, ABoxWithoutItsOwnPairHasItsParentsAndAnUnknownValueIsRefused) {
  Font font(latin());
  const GLAYINLINE_TextSpan span = plain_span(font, 3);
  GLAYINLINE_InlineBox boxes[2] = {box_of(span, 0, 0, 3), box_of(span, 1, 0, 3)};
  boxes[0].has_white_space = true;
  boxes[0].white_space_collapse = kCollapse;
  boxes[0].no_wrap = true;
  boxes[1].no_wrap = false;   // not read: the box has no pair of its own
  GLAYINLINE_ParagraphOptions o{};
  o.boxes = boxes;
  o.box_count = 2;
  Para inherited("A B", {span}, o);
  ASSERT_EQ(inherited.created, GLAYINLINE_OK);
  ASSERT_EQ(inherited.lay(kLetter), GLAYINLINE_OK);
  EXPECT_EQ(inherited.layout.line_count, 1u);
  boxes[0].white_space_collapse = static_cast<GLAYINLINE_WhiteSpaceCollapse>(99);
  Para bad("A B", {span}, o);
  EXPECT_EQ(bad.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutHalfLeading, AWholeNumberOfPixelsStaysWholeAtEverySize) {
  // The ascent is 0.8 em and the descent 0.2: with a line height of two ems the half-leading is half an em, and the
  // baseline is 1.3 em down. Whole for an even size, one the paragraph's grid does not hold exactly among them.
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  for (int size = 10; size <= 120; size += 10) {
    GLAYINLINE_TextSpan span{};
    span.length = 1;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = size;
    span.style.line_height = {GLAYINLINE_LINE_HEIGHT_LENGTH, 2.0 * size};
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    ASSERT_EQ(glayinline_paragraph_create("A", 1, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_OK) << size;
    ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &l, nullptr), GLAYINLINE_OK) << size;
    const double step = glayinline_paragraph_resolution(p);
    EXPECT_NEAR(l.lines[0].baseline, 1.3 * size, step) << size;
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
  }
}

TEST(LayoutForcedBreak, AKeptSegmentBreakHasNoAdvance) {
  // The font has a wide glyph for the newline, and the spans ask for letter spacing: neither is on the page.
  Font font({'Y', 'Z', '\n'});
  GLAYINLINE_TextSpan spans[3] = {plain_span(font, 1), plain_span(font, 1), plain_span(font, 3)};
  for (GLAYINLINE_TextSpan & span : spans) span.style.letter_spacing = 8;
  GLAYINLINE_InlineBox box = box_of(spans[0], 0, 1, 2);
  box.edge_start = 40;
  GLAYINLINE_ParagraphOptions o{};
  o.boxes = &box;
  o.box_count = 1;
  Para para("Y\nZZZ", {spans[0], spans[1], spans[2]}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.box_count, 1u);
  EXPECT_EQ(line.boxes[0].size, 40) << "its edge and nothing for what it holds";
  EXPECT_EQ(line.extent, kLetter + 8 + 40);
  for (size_t r = 0; r < line.run_count; ++r) {
    for (size_t g = 0; g < line.runs[r].glyph_count; ++g) {
      if (line.runs[r].glyphs[g].cluster == 1) {
        EXPECT_EQ(line.runs[r].glyphs[g].advance, 0);
      }
    }
  }
}

TEST(LayoutScale, ALengthOfWholeCallerUnitsIsExactOnAnyEmSize) {
  // Five letters of a 30 px em with 2 px between each: 5 * (30 + 2) = 160, not 159.975 on a grid that holds 2 px as
  // 1.995. The grid is a whole number of steps to the pixel whatever the em, so the advances stay whole as well.
  Font font(latin());
  for (int size : {30, 13, 14, 15, 17, 18, 22, 24, 26, 28, 30, 36, 45, 60, 100}) {
    for (int spacing : {1, 2, 3, 4, 5}) {
      GLAYINLINE_TextSpan span{};
      span.length = 5;
      const GFNT_Face * faces[1] = {font.face};
      span.style.faces = faces;
      span.style.face_count = 1;
      span.style.size = size;
      span.style.letter_spacing = spacing;
      GLAYINLINE_Paragraph * p = nullptr;
      GLAYINLINE_Layout l{};
      ASSERT_EQ(glayinline_paragraph_create("AAAAA", 5, &span, 1, nullptr, nullptr, &p, nullptr), GLAYINLINE_OK);
      ASSERT_EQ(glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &l, nullptr), GLAYINLINE_OK);
      const double expected = 5.0 * (size / 2.0 + spacing);  // a letter is half an em
      EXPECT_NEAR(l.lines[0].box.width, expected, 1e-9) << size << " " << spacing;
      glayinline_layout_free(&l);
      glayinline_paragraph_free(p);
    }
  }
}

TEST(LayoutRubyOverhang, AnnotationOverNothingHangsOverNothing) {
  // The base is a character with no advance: nothing stands under the ruby, so it needs room, and takes none from
  // its neighbors (Chromium puts the next letter a whole annotation away, not half of it).
  Font font({0x4E00, 0x4E8C, 0x3007}, false, 0, 0, {{0x3007, 0}});
  const GLAYINLINE_TextSpan span = plain_span(font, 9);
  double extent[2] = {0, 0};
  const GLAYINLINE_RubyOverhang modes[2] = {GLAYINLINE_RUBY_OVERHANG_AUTO, GLAYINLINE_RUBY_OVERHANG_NONE};
  for (int i = 0; i < 2; ++i) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 3, 6, "二二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.overhang = modes[i];
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("一〇二", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    extent[i] = para.layout.lines[0].extent;
  }
  EXPECT_EQ(extent[0], extent[1]);
  EXPECT_EQ(extent[0], 2 * kLetter + 2 * kLetter) << "the annotation's own width, between the two letters";
}

TEST(LayoutRubyOverhang, ABoxHoldingARubyBaseSpansItsColumnIncludingTheOverhang) {
  // Eight ruby letters of a quarter size over one letter: the base is a column one letter wide plus the room the
  // annotation needs, and half a ruby character hangs over each neighbor. The box that is the base spans all of it.
  Font font({0x4E00, 0x4E8C});
  GLAYINLINE_TextSpan spans[3] = {plain_span(font, 3), plain_span(font, 3), plain_span(font, 3)};
  GLAYINLINE_InlineBox boxes[1] = {box_of(spans[1], 0, 3, 6)};
  GLAYINLINE_Annotation ruby = ruby_over(spans[1], 3, 6, "二二二二二二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 4;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  o.boxes = boxes;
  o.box_count = 1;
  Para para("一二一", {spans[0], spans[1], spans[2]}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.box_count, 1u);
  const double overhang = kSize / 4 / 2;   // half a character of the ruby
  EXPECT_EQ(line.boxes[0].pos, kLetter - overhang);
  EXPECT_EQ(line.boxes[0].size, 8 * (kLetter / 4)) << "the annotation's width from edge to edge: eight of its letters";
  EXPECT_EQ(line.annotations[0].box.x, line.boxes[0].pos);
  EXPECT_EQ(line.annotations[0].box.width, line.boxes[0].size);
}

TEST(LayoutRubyOverhang, ABoxHoldingSeveralBasesSpansTheOuterColumns) {
  // Two ruby bases side by side, one box around both: its piece starts where the first annotation does and ends
  // where the second does. A box that holds a base and text after it takes the overhang on the base's side only.
  Font font({0x4E00, 0x4E8C});
  GLAYINLINE_TextSpan spans[4] = {plain_span(font, 3), plain_span(font, 3), plain_span(font, 3), plain_span(font, 3)};
  GLAYINLINE_Annotation rubies[2] = {
      ruby_over(spans[1], 3, 6, "二二二二二二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
      ruby_over(spans[2], 6, 9, "二二二二二二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
  rubies[0].style.size = rubies[1].style.size = kSize / 4;
  for (int shape = 0; shape < 2; ++shape) {
    GLAYINLINE_InlineBox box = shape == 0 ? box_of(spans[1], 0, 3, 9) : box_of(spans[1], 0, 3, 12);
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = rubies;
    o.annotation_count = shape == 0 ? 2 : 1;
    o.boxes = &box;
    o.box_count = 1;
    Para para("一二二一", {spans[0], spans[1], spans[2], spans[3]}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.box_count, 1u);
    const GLAYINLINE_LineAnnotation & first = line.annotations[0];
    EXPECT_EQ(line.boxes[0].pos, first.box.x) << shape;
    if (shape == 0) {
      const GLAYINLINE_LineAnnotation & second = line.annotations[1];
      EXPECT_EQ(line.boxes[0].pos + line.boxes[0].size, second.box.x + second.box.width);
    }
    else {
      EXPECT_EQ(line.boxes[0].pos + line.boxes[0].size, line.extent) << "the box ends with the paragraph's text";
    }
  }
}

TEST(SegmentBreak, TheRuleRemovesABreakOnlyWhereItsCasesSay) {
  const auto removed = [](uint32_t a, uint32_t b, GLAYINLINE_ContentLanguage l = GLAYINLINE_CONTENT_LANGUAGE_UNSPECIFIED) {
    return glayinline_segment_break_removed(a, b, l);
  };
  EXPECT_TRUE(removed(0x200B, 'a')) << "a zero width space on either side";
  EXPECT_TRUE(removed('a', 0x200B));
  EXPECT_TRUE(removed(0x65E5, 0x672C)) << "two ideographs";
  EXPECT_TRUE(removed(0x3042, 0x30A2)) << "hiragana and katakana";
  EXPECT_TRUE(removed(0xFF21, 0x65E5)) << "a fullwidth letter is Fullwidth";
  EXPECT_TRUE(removed(0xFF71, 0x65E5)) << "a halfwidth katakana is Halfwidth";
  EXPECT_FALSE(removed(0xAC00, 0xAC01)) << "Hangul is Wide but keeps its spaces";
  EXPECT_FALSE(removed(0xAC00, 0x65E5));
  EXPECT_FALSE(removed('a', 'b'));
  EXPECT_FALSE(removed('a', 0x65E5)) << "one side is not East Asian";
  EXPECT_FALSE(removed(0x1F600, 0x65E5)) << "an emoji counts as Ambiguous";
  // Ambiguous punctuation beside a wide character: removed only in Chinese or Japanese text.
  EXPECT_FALSE(removed(0x2026, 0x65E5));
  EXPECT_TRUE(removed(0x2026, 0x65E5, GLAYINLINE_CONTENT_LANGUAGE_JAPANESE));
  EXPECT_TRUE(removed(0x65E5, 0x2026, GLAYINLINE_CONTENT_LANGUAGE_CHINESE_SIMPLIFIED));
  EXPECT_FALSE(removed(0x2026, 0x65E5, GLAYINLINE_CONTENT_LANGUAGE_KOREAN));
  EXPECT_FALSE(removed(0x00E9, 0x65E5, GLAYINLINE_CONTENT_LANGUAGE_JAPANESE)) << "an Ambiguous letter is not P or S";
  EXPECT_FALSE(removed(0x2026, 0xAC00, GLAYINLINE_CONTENT_LANGUAGE_JAPANESE)) << "the other side is Hangul";
}

TEST(SegmentBreak, SpaceDiscardingSetFollowsItsRuleForEveryBlock) {
  // Appendix F lists the blocks of Unicode 13.0; a block added later is in the set when at least half of what it
  // holds is Han, Hiragana, Katakana or Yi. Derived here from the UCD the library is built on.
  const std::vector<std::pair<uint32_t, uint32_t>> listed = {
      {0x2E80, 0x2EFF}, {0x2F00, 0x2FDF}, {0x2FF0, 0x2FFF}, {0x3000, 0x303F}, {0x3040, 0x309F}, {0x30A0, 0x30FF},
      {0x3130, 0x318F}, {0x3190, 0x319F}, {0x31C0, 0x31EF}, {0x31F0, 0x31FF}, {0x3300, 0x33FF}, {0x3400, 0x4DBF},
      {0x4E00, 0x9FFF}, {0xA000, 0xA48F}, {0xA490, 0xA4CF}, {0xF900, 0xFAFF}, {0xFE10, 0xFE1F}, {0xFE30, 0xFE4F},
      {0xFE50, 0xFE6F}, {0xFF00, 0xFFEF}, {0x1B000, 0x1B0FF}, {0x1B100, 0x1B12F}, {0x1B130, 0x1B16F},
      {0x20000, 0x2A6DF}, {0x2A700, 0x2B73F}, {0x2B740, 0x2B81F}, {0x2B820, 0x2CEAF}, {0x2CEB0, 0x2EBEF},
      {0x2F800, 0x2FA1F}, {0x30000, 0x3134F}};
  // Blocks of Unicode 13.0 or earlier that the rule would take but the list does not: the list decides for them.
  const std::vector<uint32_t> older = {0x16FE0};   // Ideographic Symbols and Punctuation (9.0)
  const auto in_list = [&](uint32_t cp) {
    for (const auto & r : listed) {
      if (cp >= r.first && cp <= r.second) return true;
    }
    return false;
  };
  uint32_t start = 0, assigned = 0, cjk = 0;
  GUNI_Block current = guni_block(0);
  for (uint32_t cp = 0; cp <= 0x110000; ++cp) {
    const GUNI_Block block = cp < 0x110000 ? guni_block(cp) : current;
    if (cp == 0x110000 || block != current) {
      const bool by_rule = current != GUNI_BLOCK_NO_BLOCK && assigned && 2 * cjk >= assigned
          && std::find(older.begin(), older.end(), start) == older.end();
      const bool expected = in_list(start) || by_rule;
      for (uint32_t c = start; c < cp; ++c) {
        if (glayinline_space_discarding(c) != expected) {
          ADD_FAILURE() << std::hex << "U+" << c << " in the block from U+" << start;
          break;
        }
      }
      start = cp;
      assigned = cjk = 0;
      current = block;
    }
    if (cp == 0x110000) break;
    if (guni_general_category(cp) != GUNI_GC_UNASSIGNED) {
      ++assigned;
      const GUNI_Script s = guni_script(cp);
      if (s == GUNI_SCRIPT_HAN || s == GUNI_SCRIPT_HIRAGANA || s == GUNI_SCRIPT_KATAKANA || s == GUNI_SCRIPT_YI) ++cjk;
    }
  }
}

TEST(SegmentBreak, AParagraphAppliesTheRule) {
  Font font({0x65E5, 0x672C, 0xAC00, 0x200B, 'a', ' '});
  const GFNT_Face * faces[] = {font.face};
  struct Case {
    const char * text;
    size_t glyphs;   // the line's glyphs with an advance: the break is a space or nothing (U+200B has none)
  };
  for (const Case & c : std::vector<Case>{{"\xE6\x97\xA5\n\xE6\x9C\xAC", 2}, {"\xEA\xB0\x80\n\xEA\xB0\x80", 3},
           {"a\xE2\x80\x8B\na", 2}, {"a\na", 3}, {"a\n\xE6\x97\xA5", 3}}) {
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    Para para(c.text, {font.face}, o);
    (void)faces;
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.text;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    size_t glyphs = 0;
    for (size_t r = 0; r < para.layout.lines[0].run_count; ++r) {
      for (size_t g = 0; g < para.layout.lines[0].runs[r].glyph_count; ++g) {
        glyphs += para.layout.lines[0].runs[r].glyphs[g].advance != 0;
      }
    }
    EXPECT_EQ(glyphs, c.glyphs) << c.text;
  }
}

TEST(LayoutRubyEmpty, AnEmptyAnnotationTakesNoRoomAndKeepsItsTrack) {
  // css-ruby-1: an annotation container with no content is sized as if it held one empty annotation. It is nothing
  // along the line, so the base is set as plain text; across it, the empty annotation's line box still stands over
  // the base, as an annotation of text would.
  Font font({0x4E00, 0x4E8C});
  const GLAYINLINE_TextSpan span = plain_span(font, 9);
  Para plain("一二一", {span});
  ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_Annotation empty = ruby_over(span, 3, 6, "", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  empty.text = nullptr;
  empty.text_length = 0;
  GLAYINLINE_Annotation text = ruby_over(span, 3, 6, "一", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  empty.style.size = text.style.size = kSize / 2;
  for (const GLAYINLINE_Annotation * a : {&empty, &text}) {
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = a;
    o.annotation_count = 1;
    Para para("一二一", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_EQ(line.extent, plain.layout.lines[0].extent);
    ASSERT_EQ(line.annotation_count, 1u);
    const GLAYINLINE_LineAnnotation & got = line.annotations[0];
    if (a == &empty) {
      EXPECT_EQ(got.box.width, 0) << "nothing along the line";
      EXPECT_EQ(got.box.x, kLetter + kLetter / 2) << "at the middle of its base";
    }
    EXPECT_GT(got.box.height, 0);
  }
  // The heights agree: both are a line box of the annotation's style.
}

TEST(LayoutRubyEmpty, AnEmptyBaseIsAnObjectOfNoAdvanceAndTheAnnotationTakesItsWidth) {
  // css-ruby-1 sizes a base container with no content as if it held one empty base. The base text cannot hold an
  // empty range, so the caller gives an inline object of no advance (that does not take part in breaking): the
  // annotation stands between the neighbors and takes its own width, hanging over neither (as Chromium sets
  // Y<ruby><rt>pppp</rt></ruby>Y).
  Font font({0x4E00, 0x4E8C});
  GLAYINLINE_InlineObject nothing{};
  nothing.break_transparent = true;
  GLAYINLINE_TextSpan spans[3] = {plain_span(font, 3), plain_span(font, 3), plain_span(font, 3)};
  spans[1].style.inline_object = &nothing;
  GLAYINLINE_Annotation ruby = ruby_over(spans[0], 3, 6, "二二二二", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("一\xEF\xBF\xBC二", {spans[0], spans[1], spans[2]}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(line.extent, 4 * kLetter) << "two letters and the annotation's four half-size letters";
  ASSERT_EQ(line.annotation_count, 1u);
  EXPECT_EQ(line.annotations[0].box.x, kLetter);
  EXPECT_EQ(line.annotations[0].box.width, 2 * kLetter);
}

TEST(LayoutRubyHidden, ALoneMergedAnnotationEqualToItsBaseIsShown) {
  // <ruby style="ruby-merge:merge"><rb>X</rb><rt>X</rt></ruby>: a level of one, with hiding disabled.
  Font font({0x4E00, 0x4E8C});
  const GLAYINLINE_TextSpan span = plain_span(font, 3);
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 3, "\xE4\xB8\x80", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  for (bool merge : {false, true}) {
    ruby.merge = merge;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("\xE4\xB8\x80", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.lines[0].annotation_count, merge ? 1u : 0u);
  }
}

TEST(LayoutRubyHidden, AHiddenAnnotationIsLeftOutAndSeparatesWhatIsBesideIt) {
  // Three bases with merged ruby; the middle one hidden. It is not laid out, its base is plain text, and the merging
  // stops at it: the two others are each over their own base, not one annotation across all three. A ruby whose text is
  // its base's is hidden the same way, except under `ruby-merge: merge`, where css-ruby-1 disables hiding.
  Font font({0x4E00, 0x4E8C, 0x4E09});
  const GLAYINLINE_TextSpan span = plain_span(font, 9);
  const auto rubies = [&](bool hide_middle, bool auto_hide) {
    std::vector<GLAYINLINE_Annotation> r = {ruby_over(span, 0, 3, "二", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
        ruby_over(span, 3, 6, auto_hide ? "二" : "三", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
        ruby_over(span, 6, 9, "二", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    for (auto & a : r) {
      a.style.size = kSize / 2;
      a.merge = !auto_hide;
    }
    r[1].hidden = hide_middle;
    return r;
  };
  for (int mode = 0; mode < 4; ++mode) {
    std::vector<GLAYINLINE_Annotation> a = rubies(mode == 1, mode == 2);
    if (mode == 3) a[1].text = "二";   // equal to its base, and merged: shown
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = a.data();
    o.annotation_count = a.size();
    Para para("一二三", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << mode;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    if (mode == 0 || mode == 3) {
      ASSERT_EQ(line.annotation_count, 1u) << "merged over the three bases";
      EXPECT_EQ(line.annotations[0].box.width, 3 * kLetter / 2);
      continue;
    }
    ASSERT_EQ(line.annotation_count, 2u) << mode;
    EXPECT_EQ(line.annotations[0].box.width, kLetter / 2) << mode;
    EXPECT_EQ(line.annotations[0].box.x, kLetter / 4) << "over the first base alone";
    EXPECT_EQ(line.annotations[1].box.x, 2 * kLetter + kLetter / 4) << "over the third";
  }
}

TEST(LayoutRubyBreak, AForcedBreakInABaseBreaksTheRubyThere) {
  // css-ruby-1 "Breaking Across Lines": ruby may break within a base where the base text allows it, with the
  // annotation broken in parallel. A forced break always allows it, whether or not the base is otherwise kept whole.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  for (bool whole : {false, true}) {
    GLAYINLINE_Annotation ruby{};
    ruby.base_start = 0;
    ruby.base_end = 5;
    ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
    ruby.position = GLAYINLINE_ANNOTATION_OVER;
    ruby.style.faces = faces;
    ruby.style.face_count = 1;
    ruby.style.size = kSize / 2;
    ruby.text = "BA DC";
    ruby.text_length = 5;
    ruby.group_break = whole;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("AB\nCD", {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << whole;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << whole;
    ASSERT_EQ(para.layout.line_count, 2u) << whole;
    EXPECT_EQ(para.layout.lines[0].annotation_count, 1u) << whole;
    EXPECT_EQ(para.layout.lines[1].annotation_count, 1u) << whole;
    (void)faces;
  }
}

TEST(LayoutRubyBreak, AForcedBreakInAnnotationTextIsASegmentBreakThatCollapses) {
  // css-ruby-1 "Suppress line breaks": whatever its white-space, a forced break in an annotation is made a
  // collapsible segment break: a space between Latin letters, nothing between ideographs, and one for two in a row.
  Font font({'A', 'B', 0x4E00, 0x4E8C});
  const GLAYINLINE_TextSpan span = plain_span(font, 3);
  struct Case {
    const char * text;
    double letters;   // the annotation's width in its own characters, each half its em
  };
  for (const Case & c : std::vector<Case>{{"A\nB", 3}, {"A\n\nB", 3}, {"A \nB", 4}, {"\xE4\xB8\x80\n\xE4\xBA\x8C", 2}}) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 3, c.text, GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("\xE4\xB8\x80", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.text;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 1u);
    ASSERT_EQ(para.layout.lines[0].annotation_count, 1u) << c.text;
    EXPECT_EQ(para.layout.lines[0].annotations[0].box.width, c.letters * kLetter / 2) << c.text;
  }
}

namespace {
struct Overflow {
  GLAYINLINE_Result result;
  GLAYINLINE_TextOverflowEdge low, high;
  std::vector<GLAYINLINE_HiddenCluster> hidden;
};

Overflow text_overflow(const Para & para, size_t line, const GLAYINLINE_TextOverflowOptions & o) {
  Overflow out{};
  size_t count = 0;
  out.result = glayinline_layout_text_overflow(para.p, &para.layout, line, &o, &out.low, &out.high, nullptr, 0, &count);
  if (out.result != GLAYINLINE_OK) return out;
  out.hidden.resize(count);
  size_t again = 0;
  out.result = glayinline_layout_text_overflow(para.p, &para.layout, line, &o, &out.low, &out.high, out.hidden.data(),
      count, &again);
  EXPECT_EQ(again, count);
  return out;
}
}  // namespace

TEST(LayoutTextOverflow, AnEllipsisHidesWholeClustersAtTheEdgeAndLeavesTheLayoutAlone) {
  // Six letters of 320 laid out unbounded, seen through 0..1000 with a mark 400 long at the high edge: every letter
  // reaching past 600 is hidden, and the mark goes against the one left, at 320.
  Font font({'A', 'B'});
  Para para("ABABAB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_TextOverflowOptions o{};
  o.low = 0;
  o.high = 1000;
  o.high_mark = true;
  o.high_advance = 400;
  Overflow r = text_overflow(para, 0, o);
  ASSERT_EQ(r.result, GLAYINLINE_OK);
  EXPECT_FALSE(r.low.overflows);
  EXPECT_FALSE(r.low.marked);
  EXPECT_TRUE(r.high.overflows);
  ASSERT_TRUE(r.high.marked);
  EXPECT_EQ(r.high.mark_pos, kLetter);
  ASSERT_EQ(r.hidden.size(), 5u);
  for (size_t i = 0; i < 5; i++) {
    EXPECT_EQ(r.hidden[i].start, i + 1);
    EXPECT_EQ(r.hidden[i].end, i + 2);
    EXPECT_EQ(r.hidden[i].glyph_count, 1u);
  }
  EXPECT_EQ(para.layout.lines[0].extent, 6 * kLetter);  // nothing moved

  // clip and fade ask for no mark: the overflow is reported and nothing is hidden.
  o.high_mark = false;
  r = text_overflow(para, 0, o);
  EXPECT_TRUE(r.high.overflows);
  EXPECT_FALSE(r.high.marked);
  EXPECT_TRUE(r.hidden.empty());

  // Content that fits overflows nothing, a mark or not.
  o.high = 6 * kLetter;
  o.high_mark = true;
  r = text_overflow(para, 0, o);
  EXPECT_FALSE(r.high.overflows);
  EXPECT_TRUE(r.hidden.empty());
}

TEST(LayoutTextOverflow, TheFirstCharacterIsClippedAndTheLowEdgeHidesFromItsSide) {
  Font font({'A', 'B'});
  Para para("ABABAB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  // A mark wider than the room: the first letter is clipped, not hidden, and every other one goes.
  GLAYINLINE_TextOverflowOptions o{};
  o.low = 0;
  o.high = 200;
  o.high_mark = true;
  o.high_advance = 400;
  Overflow r = text_overflow(para, 0, o);
  ASSERT_EQ(r.result, GLAYINLINE_OK);
  ASSERT_EQ(r.hidden.size(), 5u);
  EXPECT_EQ(r.hidden[0].start, 1u);
  EXPECT_EQ(r.high.mark_pos, kLetter);   // past the edge: the caller clips it

  // Scrolled to 700..1920 with a mark at the low edge: letters starting before 1100 are hidden except the first, and
  // the mark ends against the first letter left past them, at 1280.
  o = {};
  o.low = 700;
  o.high = 6 * kLetter;
  o.low_mark = true;
  o.low_advance = 400;
  r = text_overflow(para, 0, o);
  ASSERT_EQ(r.result, GLAYINLINE_OK);
  EXPECT_TRUE(r.low.marked);
  EXPECT_FALSE(r.high.overflows);
  ASSERT_EQ(r.hidden.size(), 3u);
  EXPECT_EQ(r.hidden[0].start, 1u);
  EXPECT_EQ(r.hidden[2].start, 3u);
  EXPECT_EQ(r.low.mark_pos, 4 * kLetter - 400);
}

TEST(LayoutTextOverflow, ALineReadUpwardHasItsGlyphsBelowTheirPens) {
  Font font(latin(), true);
  GLAYINLINE_ParagraphOptions options{};
  options.writing_mode = GLAYINLINE_WRITING_SIDEWAYS_LR;
  Para para("AB", {font.face}, options);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_PlacedGlyph last = para.layout.lines[0].runs[0].glyphs[1];
  const double top = last.pen_y - last.advance, bottom = para.layout.lines[0].runs[0].glyphs[0].pen_y;
  for (const bool cut : {false, true}) {
    GLAYINLINE_TextOverflowOptions o{};
    o.low = top + (cut ? 1 : 0);
    o.high = bottom;
    GLAYINLINE_TextOverflowEdge low{}, high{};
    size_t count = 0;
    ASSERT_EQ(glayinline_layout_text_overflow(para.p, &para.layout, 0, &o, &low, &high, nullptr, 0, &count),
        GLAYINLINE_OK);
    EXPECT_EQ(low.overflows, cut);
    EXPECT_FALSE(high.overflows) << cut;
  }
}

TEST(LayoutTextOverflow, ABadRequestIsRefused) {
  Font font({'A', 'B'});
  Para para("AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  size_t count = 0;
  GLAYINLINE_TextOverflowOptions o{};
  o.high = 100;
  EXPECT_EQ(glayinline_layout_text_overflow(para.p, &para.layout, 1, &o, nullptr, nullptr, nullptr, 0, &count),
      GLAYINLINE_ERR_INVALID);
  o.low = 200;
  EXPECT_EQ(glayinline_layout_text_overflow(para.p, &para.layout, 0, &o, nullptr, nullptr, nullptr, 0, &count),
      GLAYINLINE_ERR_INVALID);
  o.low = 0;
  o.high_mark = true;
  o.high_advance = -1;
  EXPECT_EQ(glayinline_layout_text_overflow(para.p, &para.layout, 0, &o, nullptr, nullptr, nullptr, 0, &count),
      GLAYINLINE_ERR_INVALID);
  o.high_advance = NAN;
  EXPECT_EQ(glayinline_layout_text_overflow(para.p, &para.layout, 0, &o, nullptr, nullptr, nullptr, 0, &count),
      GLAYINLINE_ERR_INVALID);
  o.high_advance = 1;
  EXPECT_EQ(glayinline_layout_text_overflow(para.p, &para.layout, 0, nullptr, nullptr, nullptr, nullptr, 0, &count),
      GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_text_overflow(para.p, &para.layout, 0, &o, nullptr, nullptr, nullptr, 0, nullptr),
      GLAYINLINE_ERR_INVALID);
}

TEST(LayoutTextOverflow, InRightToLeftTextTheEndEdgeIsLowAndBytesFollowTheText) {
  // Four Hebrew letters read right to left: the line's end is its left. A mark at the low edge hides the letters
  // there, which are the text's last two.
  Font font({0x05D0, 0x05D1});
  GLAYINLINE_ParagraphOptions po{};
  po.direction = GFNT_BIDI_RTL;
  Para para("\xD7\x90\xD7\x91\xD7\x90\xD7\x91", {font.face}, po);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_TextOverflowOptions o{};
  o.low = 300;
  o.high = 4 * kLetter;
  o.low_mark = true;
  o.low_advance = 300;
  Overflow r = text_overflow(para, 0, o);
  ASSERT_EQ(r.result, GLAYINLINE_OK);
  ASSERT_TRUE(r.low.marked);
  ASSERT_EQ(r.hidden.size(), 2u);
  EXPECT_EQ(r.hidden[0].start, 6u);
  EXPECT_EQ(r.hidden[0].end, 8u);
  EXPECT_EQ(r.hidden[1].start, 4u);
  EXPECT_EQ(r.hidden[1].end, 6u);
  EXPECT_EQ(r.low.mark_pos, 2 * kLetter - 300);
}

TEST(LayoutBalanceClamp, TheLinesAClampKeepsAreBrokenStablyThenBalanced) {
  // css-overflow-4: balance under a line clamp lays out as stable, cuts, and balances what is kept. Seven words of two
  // letters (a space is half a letter) in a measure of eight letters: stable lines hold three words each, so two kept
  // lines hold six, where balancing all three lines first and then cutting would keep fewer.
  Font font(latin_ellipsis());
  const std::string text = "AB AB AB AB AB AB AB";
  GLAYINLINE_ParagraphOptions o{};
  o.max_lines = 2;
  o.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  {
    Para para(text, {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(8 * kLetter), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    EXPECT_TRUE(para.layout.truncated);
    EXPECT_EQ(para.layout.lines[0].end, 9u);
    EXPECT_EQ(para.layout.lines[1].end, 18u);
  }
  // With a mark and a little more room (7 letters 100 of 320, still three words to a line), the last kept line is cut
  // where the mark fits beside it ("AB AB A", 1920 and the mark's 320 in 2340), and what is kept is balanced with the
  // mark counted on the last line: three words, and two and a letter, as even as it gets.
  o.ellipsis = "\xE2\x80\xA6";
  {
    Para para(text, {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(7 * kLetter + 100), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    EXPECT_EQ(para.layout.lines[0].end, 9u);
    EXPECT_EQ(para.layout.lines[1].end, 16u);
    EXPECT_TRUE(para.layout.lines[1].truncated);
  }
}

TEST(LayoutRubyWhiteSpace, InterAnnotationWhiteSpaceIsAColumnOfItsOwn) {
  // <rb>W</rb> <rb>W</rb> with <rt>AB</rt> <rt>BA</rt>: the space between the annotations is paired with the space
  // between the bases. As a plain ruby it would be hidden (its text is its base's) or, collapsing, set as the end of
  // a line, which is nothing; as inter-annotation white space it is one space of the annotation's size.
  Font font({'W', 'A', 'B', ' '});
  GLAYINLINE_TextSpan span = plain_span(font, 3);
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  for (const char * between : {" ", "\n\t ", "  "}) {
    GLAYINLINE_Annotation rubies[3] = {
        ruby_over(span, 0, 1, "AB", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
        ruby_over(span, 1, 2, between, GLAYINLINE_ANNOTATION_ALIGN_CENTER),
        ruby_over(span, 2, 3, "BA", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    for (GLAYINLINE_Annotation & r : rubies) r.style.size = kSize / 2;
    rubies[1].white_space = true;
    o.annotations = rubies;
    o.annotation_count = 3;
    Para para("W W", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << between;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    ASSERT_EQ(line.annotation_count, 3u) << between;
    // A space is a quarter em: 80 at half size.
    EXPECT_EQ(line.annotations[1].box.width, kLetter / 4) << between;
  }
  // Preserved, the white space is kept as it is: two spaces.
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  {
    GLAYINLINE_Annotation rubies[3] = {
        ruby_over(span, 0, 1, "AB", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
        ruby_over(span, 1, 2, "  ", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
        ruby_over(span, 2, 3, "BA", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    for (GLAYINLINE_Annotation & r : rubies) r.style.size = kSize / 2;
    rubies[1].white_space = true;
    o.annotations = rubies;
    Para para("W W", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.lines[0].annotation_count, 3u);
    EXPECT_EQ(para.layout.lines[0].annotations[1].box.width, kLetter / 2);
  }
  // Text that is not white space, or children, is refused.
  {
    GLAYINLINE_Annotation ruby = ruby_over(span, 1, 2, " A", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.white_space = true;
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("W W", {span}, o);
    EXPECT_EQ(para.created, GLAYINLINE_ERR_INVALID);
  }
}

TEST(LayoutRubyShifted, ARubyBaseMovedByVerticalAlignTakesItsAnnotationWithIt) {
  // css-ruby-1 3.3 leaves open how far vertical-align moves ruby boxes; here an annotation stays where it is against
  // its base, however the base is moved: its distance from the base's glyphs is the same for every shift.
  Font font({'X', 'A', 'B'});
  GLAYINLINE_TextSpan plain = plain_span(font, 1);
  GLAYINLINE_TextSpan base = plain_span(font, 2);
  auto gap = [&](GLAYINLINE_Alignment alignment, GLAYINLINE_BaselineShift shift, double value) {
    base.style.alignment = alignment;
    base.style.baseline_shift = shift;
    base.style.baseline_shift_value = value;
    GLAYINLINE_Annotation ruby = ruby_over(base, 1, 3, "BA", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.style.alignment = GLAYINLINE_ALIGNMENT_BASELINE;
    ruby.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_NONE;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XAB", {plain, base}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_EQ(line.annotation_count, 1u);
    const double moved = line.runs[line.run_count - 1].glyphs[0].y - line.runs[0].glyphs[0].y;
    EXPECT_EQ(moved != 0, shift != GLAYINLINE_BASELINE_SHIFT_NONE || alignment != GLAYINLINE_ALIGNMENT_BASELINE)
        << "the base must move for the gap to show anything";
    return line.runs[line.run_count - 1].glyphs[0].y - line.annotations[0].box.y;
  };
  const double still = gap(GLAYINLINE_ALIGNMENT_BASELINE, GLAYINLINE_BASELINE_SHIFT_NONE, 0);
  EXPECT_EQ(gap(GLAYINLINE_ALIGNMENT_BASELINE, GLAYINLINE_BASELINE_SHIFT_LENGTH, 5 * 64), still);
  EXPECT_EQ(gap(GLAYINLINE_ALIGNMENT_BASELINE, GLAYINLINE_BASELINE_SHIFT_LENGTH, -5 * 64), still);
  EXPECT_EQ(gap(GLAYINLINE_ALIGNMENT_BASELINE, GLAYINLINE_BASELINE_SHIFT_SUPER, 0), still);
  EXPECT_EQ(gap(GLAYINLINE_ALIGNMENT_MIDDLE, GLAYINLINE_BASELINE_SHIFT_NONE, 0), still);
}

TEST(LayoutRubyEmphasis, EmphasisMarksOverRubyGoOutsideIt) {
  // css-text-decor-4: where ruby is drawn on the emphasis marks' side, the marks go outside the ruby. "ABCD" with
  // ruby over "BC" and marks over all four: the marks over B and C are beyond the ruby, the others beside it as
  // they would be with no ruby.
  Font font({'A', 'B', 'C', 'D', 0x2022}, true);
  GLAYINLINE_TextSpan span = plain_span(font, 4);
  GLAYINLINE_Annotation items[2] = {ruby_over(span, 1, 3, "DA", GLAYINLINE_ANNOTATION_ALIGN_CENTER), {}};
  items[0].style.size = kSize / 2;
  GLAYINLINE_Annotation & emphasis = items[1];
  emphasis.base_start = 0;
  emphasis.base_end = 4;
  emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  emphasis.position = GLAYINLINE_ANNOTATION_OVER;
  emphasis.style = span.style;
  emphasis.style.size = kSize / 2;
  emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
  emphasis.filled = true;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = items;
  o.annotation_count = 2;
  Para para("ABCD", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  const GLAYINLINE_LineAnnotation * ruby = nullptr;
  std::vector<const GLAYINLINE_LineAnnotation *> marks;
  for (size_t i = 0; i < line.annotation_count; i++) {
    if (line.annotations[i].kind == GLAYINLINE_ANNOTATION_RUBY) ruby = &line.annotations[i];
    else marks.push_back(&line.annotations[i]);
  }
  ASSERT_NE(ruby, nullptr);
  ASSERT_EQ(marks.size(), 4u);
  for (const GLAYINLINE_LineAnnotation * m : marks) {
    const bool over_ruby = m->base_start >= 1 && m->base_end <= 3;
    if (over_ruby) {
      EXPECT_LE(m->box.y + m->box.height, ruby->box.y) << m->base_start;
    }
  }
  EXPECT_EQ(marks[0]->box.y, marks[3]->box.y);
}

TEST(LayoutRubyHidden, ARubyWithItsBasesTextIsShownWhereTheCallerSaysTheyDiffer) {
  Font font({'A', 'B'}, true);
  GLAYINLINE_TextSpan span = plain_span(font, 2);
  auto shown = [&](bool own_text, bool hidden) {
    GLAYINLINE_Annotation item = ruby_over(span, 0, 2, "AB", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    item.own_text = own_text;
    item.hidden = hidden;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &item;
    o.annotation_count = 1;
    Para para("AB", {span}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    return para.layout.lines[0].annotation_count;
  };
  EXPECT_EQ(shown(false, false), 0u);
  EXPECT_EQ(shown(true, false), 1u);
  EXPECT_EQ(shown(true, true), 0u);
}

TEST(LayoutRubyEmphasis, EmptyAndHiddenRubyPutTheMarksOutsideThemToo) {
  // css-text-decor-4: "This includes auto-hidden and empty ruby annotations". The marks over the bases of an empty or
  // a hidden ruby are where they are over a ruby with text.
  Font font({'A', 'B', 'C', 'D', 0x2022}, true);
  GLAYINLINE_TextSpan span = plain_span(font, 4);
  auto mark_y = [&](const char * text, bool hidden) {
    GLAYINLINE_Annotation items[2] = {ruby_over(span, 1, 3, text, GLAYINLINE_ANNOTATION_ALIGN_CENTER), {}};
    items[0].style.size = kSize / 2;
    items[0].hidden = hidden;
    GLAYINLINE_Annotation & emphasis = items[1];
    emphasis.base_start = 0;
    emphasis.base_end = 4;
    emphasis.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
    emphasis.position = GLAYINLINE_ANNOTATION_OVER;
    emphasis.style = span.style;
    emphasis.style.size = kSize / 2;
    emphasis.mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
    emphasis.filled = true;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = items;
    o.annotation_count = 2;
    Para para("ABCD", {span}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    for (size_t i = 0; i < line.annotation_count; i++) {
      if (line.annotations[i].kind == GLAYINLINE_ANNOTATION_EMPHASIS && line.annotations[i].base_start == 1) {
        return line.annotations[i].box.y - line.baseline;
      }
    }
    ADD_FAILURE() << "no mark over B";
    return 0.0;
  };
  const double shown = mark_y("DA", false);
  EXPECT_EQ(mark_y("", false), shown);
  EXPECT_EQ(mark_y("DA", true), shown);
  EXPECT_EQ(mark_y("BC", false), shown);   // auto-hidden
}

namespace {
/** The block ellipsis in two steps: cut @p text's line @p line at @p width, insert "MM" there as an isolated box in
 *  @p mark_size, and lay out again. Returns the cut byte; @p out is laid. */
size_t clamp_with_mark(const Font & font, const std::string & text, double size, double mark_size, double width,
    size_t line, GLAYINLINE_ParagraphOptions o, std::unique_ptr<Para> & out, const std::string & mark_text = "MM",
    double mark_letters = 2, const GLAYINLINE_ParagraphOptions * second = nullptr) {
  GLAYINLINE_TextSpan plain = plain_span(font, text.size());
  plain.style.size = size;
  Para first(text, {plain}, o);
  EXPECT_EQ(first.created, GLAYINLINE_OK);
  EXPECT_EQ(first.lay(width), GLAYINLINE_OK);
  if (first.layout.line_count <= line) {
    ADD_FAILURE() << "no line " << line;
    return 0;
  }
  const double mark = mark_letters * kLetter * mark_size / kSize;
  size_t cut = SIZE_MAX;
  EXPECT_EQ(glayinline_layout_block_ellipsis_cut(first.p, &first.layout, line, mark, &cut), GLAYINLINE_OK);
  const size_t line_start = first.layout.lines[line].start;
  const std::string marked = text.substr(0, cut) + mark_text + text.substr(cut);
  std::vector<GLAYINLINE_TextSpan> spans;
  GLAYINLINE_TextSpan mark_span = plain_span(font, mark_text.size());
  mark_span.style.size = mark_size;
  mark_span.style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_ISOLATE;
  mark_span.style.direction = GLAYINLINE_SPAN_DIRECTION_PARAGRAPH;
  if (cut) {
    spans.push_back(plain);
    spans.back().length = cut;
  }
  spans.push_back(mark_span);
  if (cut < text.size()) {
    spans.push_back(plain);
    spans.back().length = text.size() - cut;
  }
  static std::vector<GLAYINLINE_InlineBox> boxes;
  boxes = {box_of(mark_span, 0, cut, cut + mark_text.size())};
  if (second) o = *second;
  o.boxes = boxes.data();
  o.box_count = 1;
  o.block_ellipsis_box = 1;
  o.block_ellipsis_line_start = line_start;
  out = std::make_unique<Para>(marked, spans, o);
  EXPECT_EQ(out->created, GLAYINLINE_OK);
  EXPECT_EQ(out->lay(width), GLAYINLINE_OK);
  return cut;
}

/** Where the run that starts at @p at (the mark) is put. */
double mark_pos(const GLAYINLINE_Line & line, size_t at) {
  for (size_t r = 0; r < line.run_count; r++) {
    if (line.runs[r].glyph_count && line.runs[r].start == at) return line.runs[r].pos;
  }
  ADD_FAILURE() << "no mark run";
  return -1;
}
}  // namespace

TEST(LayoutBlockEllipsis, EveryCharacterDisplacedLeavesTheMarkAloneWithTheStrut) {
  // Layout's case (a), at this font's scale (a letter 320, a space 160): "XXXX XX" in 1600, clamped at its first
  // line, with a two-letter mark. "XXXX" cannot break before the mark, so all of it is displaced: line 1 is the
  // mark alone, and the text follows on lines 2 and 3, reported.
  Font font({'X', 'M', ' '});
  std::unique_ptr<Para> para;
  const size_t cut = clamp_with_mark(font, "XXXX XX", kSize, kSize, 1600, 0, {}, para);
  EXPECT_EQ(cut, 0u);
  const GLAYINLINE_Layout & l = para->layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].start, 0u);
  EXPECT_EQ(l.lines[0].end, 2u);
  EXPECT_EQ(l.lines[0].extent, 2 * kLetter);
  EXPECT_FALSE(l.lines[0].last);
  EXPECT_EQ(l.lines[1].start, 2u);
  EXPECT_EQ(l.lines[1].end, 7u);
  EXPECT_EQ(l.lines[2].end, 9u);
  EXPECT_EQ(l.lines[1].box.y, l.lines[0].box.y + l.lines[0].box.height);
}

TEST(LayoutBlockEllipsis, TheLineEndsAfterTheMarkAtTheWidthTheCutMeasured) {
  // Layout's case (b): "XX XX XX XX" in 2400, clamped at line 1: the mark fits after "XX XX" (1440 and 640). The
  // space after "XX XX" would hang at the line's end, so css-overflow-4 removes it before the mark goes in: the mark
  // goes before it, and it hangs after the mark at the end of the line, which ends past it. Unjustified, the mark
  // stands where the cut measured, and the displaced "XX XX" follows.
  Font font({'X', 'M', ' '});
  std::unique_ptr<Para> para;
  size_t cut = clamp_with_mark(font, "XX XX XX XX", kSize, kSize, 2400, 0, {}, para);
  EXPECT_EQ(cut, 5u);
  ASSERT_GE(para->layout.line_count, 2u);
  EXPECT_EQ(para->layout.lines[0].end, 8u);
  EXPECT_EQ(mark_pos(para->layout.lines[0], cut), 1440);
  EXPECT_EQ(para->layout.lines[0].extent, 2080);
  EXPECT_EQ(para->layout.lines[1].start, 8u);
  // Justified, the line is not the last, so its 320 of slack goes to its one space; none inside the mark, and none to
  // the space that hangs.
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  cut = clamp_with_mark(font, "XX XX XX XX", kSize, kSize, 2400, 0, o, para);
  EXPECT_EQ(cut, 5u);
  const GLAYINLINE_Line & line = para->layout.lines[0];
  EXPECT_TRUE(line.justified);
  EXPECT_EQ(mark_pos(line, cut), 1760);
  EXPECT_EQ(line.end, 8u);
}

TEST(LayoutBlockEllipsis, TheCutAndTheMarkedLineAgreeOnAFirstLineInAnotherStyle) {
  // As on a ::first-line paragraph: the text in a larger size than the mark, which keeps the ordinary root's. The
  // clamp line ends after the mark, and the mark stands where the cut measured the text before it.
  Font font({'X', 'M', ' '});
  std::unique_ptr<Para> para;
  // At 1.5 the size a letter is 480 and a space 240; the mark at the ordinary size is 640. In 3100: "XX XX XX" is
  // 3360, so line 1 is "XX XX "; the mark fits after "XX XX" (2160 and 640 in 3100).
  const size_t cut = clamp_with_mark(font, "XX XX XX XX", kSize * 3 / 2, kSize, 3100, 0, {}, para);
  EXPECT_EQ(cut, 5u);
  EXPECT_EQ(para->layout.lines[0].end, 8u);
  EXPECT_EQ(mark_pos(para->layout.lines[0], cut), 2160);
}

TEST(LayoutBlockEllipsis, TheLinesBeforeTheMarkedOneEndWhereTheyDid) {
  // Clamped at the second line: the first keeps its text and does not take the mark, though it has room for it.
  Font font({'X', 'M', ' '});
  std::unique_ptr<Para> para;
  const size_t cut = clamp_with_mark(font, "XX XX XX XX XX XX", kSize, kSize, 2400, 1, {}, para);
  EXPECT_EQ(cut, 14u);
  const GLAYINLINE_Layout & l = para->layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].end, 9u);
  EXPECT_EQ(l.lines[1].start, 9u);
  EXPECT_EQ(l.lines[1].end, 17u);
  EXPECT_EQ(mark_pos(l.lines[1], cut), 1440);
  EXPECT_EQ(l.lines[2].start, 17u);
}

TEST(LayoutBlockEllipsis, ABadBoxOrLineStartIsRefused) {
  Font font({'X', 'M', ' '});
  GLAYINLINE_TextSpan a = plain_span(font, 3), mark = plain_span(font, 2);
  const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(mark, 0, 3, 5)};
  GLAYINLINE_ParagraphOptions o{};
  o.boxes = boxes.data();
  o.box_count = 1;
  o.block_ellipsis_box = 2;   // no such box
  EXPECT_EQ(Para("XX MM", {a, mark}, o).created, GLAYINLINE_ERR_INVALID);
  o.block_ellipsis_box = 1;
  o.block_ellipsis_line_start = 4;   // after the box's start
  EXPECT_EQ(Para("XX MM", {a, mark}, o).created, GLAYINLINE_ERR_INVALID);
  o.block_ellipsis_line_start = 0;
  EXPECT_EQ(Para("XX MM", {a, mark}, o).created, GLAYINLINE_OK);
  size_t byte = 0;
  Para plain("XX", {font.face});
  ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(glayinline_layout_block_ellipsis_cut(plain.p, &plain.layout, 1, 0, &byte), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_block_ellipsis_cut(plain.p, &plain.layout, 0, -1, &byte), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_layout_block_ellipsis_cut(plain.p, &plain.layout, 0, 0, nullptr), GLAYINLINE_ERR_INVALID);
}

TEST(LayoutBlockEllipsis, ALineBeforeWithRoomForTheMarkDoesNotTakeIt) {
  // "XX XXXXXXX XX" in 2400, clamped at line 2 ("XXXXXXX "), with "…" (320) as the mark: seven letters and the mark
  // are too wide, so the whole line is displaced and the mark goes at its start. A break is allowed after "…", and
  // line 1 ("XX ", 800) has room for it, but line 1 still ends where it did.
  Font font({'X', ' ', 0x2026});
  std::unique_ptr<Para> para;
  const size_t cut = clamp_with_mark(font, "XX XXXXXXX XX", kSize, kSize, 2400, 1, {}, para, "\xE2\x80\xA6", 1);
  EXPECT_EQ(cut, 3u);
  const GLAYINLINE_Layout & l = para->layout;
  ASSERT_EQ(l.line_count, 4u);
  EXPECT_EQ(l.lines[0].end, 3u);
  EXPECT_EQ(l.lines[1].start, 3u);
  EXPECT_EQ(l.lines[1].end, 6u);
  EXPECT_EQ(l.lines[2].start, 6u);
}

TEST(InitialLetterAlign, TheAlignmentPointsAreTheOnesTheLetterIsSizedBetween) {
  // For every alignment, a letter sized between the points spans exactly under - over, with its under point on the
  // body's under point: what an atomic letter's caller puts its box edges on.
  AlignedLetter a({{"hang", 700}, {"icfb", -120}, {"icft", 880}}, {}, "deva");
  for (int k = 0; k <= GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING; k++) {
    const auto align = (GLAYINLINE_InitialLetterAlign)k;
    double over = -1, under = -1;
    ASSERT_EQ(glayinline_initial_letter_alignment_points(&a.body, align, 1000, 700, 3, &over, &under, nullptr), GLAYINLINE_OK);
    double letter_over = 0, letter_under = 0;
    // The letter's own points per em: one line of it at its own size, a pitch of an em (no leading, since its
    // ascent and descent are an em).
    double one_over = 0, one_under = 0;
    ASSERT_EQ(glayinline_initial_letter_alignment_points(&a.letter, align, kSize, 0, 1, &one_over, &one_under, nullptr), GLAYINLINE_OK);
    letter_over = -one_over / kSize;
    letter_under = one_under / kSize;
    const auto b = a.box(align, 1000, 700, 3);
    EXPECT_NEAR(b.size * (letter_over + letter_under), under - over, 1e-6) << k;
    EXPECT_NEAR(b.baseline + letter_under * b.size, under, 1e-6) << k;
  }
  double over = 0, under = 0;
  // Spelled out: hanging is the body's hang baseline (0.7 em) on line 1 and its baseline on line 3.
  ASSERT_EQ(glayinline_initial_letter_alignment_points(&a.body, GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 1000, 700, 3, &over, &under, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(over, 700 - 0.7 * kSize, 1e-9);
  EXPECT_NEAR(under, 700 + 2000, 1e-9);
  // Leading is the half-leading edges: line 1's top and line 3's bottom.
  ASSERT_EQ(glayinline_initial_letter_alignment_points(&a.body, GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING, 1000, 0.8 * kSize + 180, 3, &over, &under, nullptr), GLAYINLINE_OK);
  EXPECT_NEAR(over, 0, 1e-9);
  EXPECT_NEAR(under, 3000, 1e-9);
  EXPECT_EQ(glayinline_initial_letter_alignment_points(&a.body, (GLAYINLINE_InitialLetterAlign)4, 1000, 700, 3, &over, &under, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_initial_letter_alignment_points(&a.body, GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 1000, 700, 0, &over, &under, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_initial_letter_alignment_points(&a.body, GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 1000, 700, 3, nullptr, &under, nullptr), GLAYINLINE_ERR_INVALID);
  EXPECT_EQ(glayinline_initial_letter_alignment_points(nullptr, GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING, 1000, 700, 3, &over, &under, nullptr), GLAYINLINE_ERR_INVALID);
}

TEST(LayoutBlockEllipsis, AnAnnotationIsNotGivenTheBaseTextsMark) {
  // The mark's box belongs to the base text. Each annotation's text is a paragraph of its own and must not be given
  // the mark (it would name a box its text does not have, and the annotation would be refused).
  Font font({'X', 'M', ' '});
  GLAYINLINE_TextSpan span = plain_span(font, 2);
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 2, "M", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  std::unique_ptr<Para> para;
  EXPECT_EQ(clamp_with_mark(font, "XX XX XX XX", kSize, kSize, 2400, 0, o, para), 5u);
  ASSERT_EQ(para->created, GLAYINLINE_OK);
  ASSERT_GE(para->layout.line_count, 2u);
  EXPECT_EQ(para->layout.lines[0].end, 8u);
  EXPECT_EQ(para->layout.lines[0].annotation_count, 1u);
}

TEST(LayoutBlockEllipsis, TheSpacesBeforeTheMarkAreRemovedNotMeasured) {
  // Layout's "aaaa bbbb cccc" at line-clamp 2: in 1600, "XXXX" and "…" (1280 and 320) fill line 2 exactly. Measured
  // with the space after "XXXX" (160), they would not fit, and the mark would stand alone. The space is removed
  // (it would hang), so the mark follows "XXXX"; the space then hangs after the mark, and the next line starts at
  // "XXXX", with no space left to begin it.
  Font font({'X', ' ', 0x2026});
  std::unique_ptr<Para> para;
  const size_t cut = clamp_with_mark(font, "XXXX XXXX XXXX", kSize, kSize, 1600, 1, {}, para, "\xE2\x80\xA6", 1);
  EXPECT_EQ(cut, 9u);
  const GLAYINLINE_Layout & l = para->layout;
  ASSERT_EQ(l.line_count, 3u);
  EXPECT_EQ(l.lines[1].start, 5u);
  EXPECT_EQ(l.lines[1].end, 13u);
  EXPECT_EQ(mark_pos(l.lines[1], cut), 1280);
  EXPECT_EQ(l.lines[1].extent, 1600);
  EXPECT_EQ(l.lines[2].start, 13u);
  EXPECT_EQ(l.lines[2].extent, 1280);
}

TEST(LayoutBlockEllipsis, APreservedSpaceThatDoesNotHangIsMeasuredAndKept) {
  // Under `break-spaces` a space does not hang, so it is content: measured, and the mark goes after it.
  Font font({'X', ' ', 0x2026});
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES;
  std::unique_ptr<Para> para;
  const size_t cut = clamp_with_mark(font, "XXXX XXXX XXXX", kSize, kSize, 1800, 0, o, para, "\xE2\x80\xA6", 1);
  EXPECT_EQ(cut, 5u);
  EXPECT_EQ(mark_pos(para->layout.lines[0], cut), 1440);
}

TEST(LayoutBlockEllipsis, BalancedLinesAreRebalancedAfterTheMarkGoesIn) {
  // css-overflow-4: balance under a clamp is laid out as stable, and what is kept is rebalanced after the mark is
  // inserted. "XX XX XX XX XXXXXXXX XX" in 3000: stable, line 1 is "XX XX XX" and line 2 "XX" (the long word does
  // not fit after it). Clamped at line 2 with "…" (320), line 2 is "XX…". Rebalanced, the kept text splits two words
  // and two words with the mark (1440 and 1760), where stable it is 2240 and 960.
  Font font({'X', ' ', 0x2026});
  const std::string text = "XX XX XX XX XXXXXXXX XX";
  GLAYINLINE_ParagraphOptions stable{}, balance{};
  stable.text_wrap_style = GLAYINLINE_TEXT_WRAP_STABLE;
  balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  std::unique_ptr<Para> para;
  size_t cut = clamp_with_mark(font, text, kSize, kSize, 3000, 1, stable, para, "\xE2\x80\xA6", 1);
  EXPECT_EQ(cut, 11u);
  ASSERT_GE(para->layout.line_count, 3u);
  EXPECT_EQ(para->layout.lines[0].end, 9u) << "stable, the lines are not rebalanced";
  EXPECT_EQ(para->layout.lines[1].end, 15u);
  cut = clamp_with_mark(font, text, kSize, kSize, 3000, 1, stable, para, "\xE2\x80\xA6", 1, &balance);
  EXPECT_EQ(cut, 11u);
  const GLAYINLINE_Layout & l = para->layout;
  ASSERT_GE(l.line_count, 3u);
  EXPECT_EQ(l.lines[0].end, 6u);
  EXPECT_EQ(l.lines[1].start, 6u);
  EXPECT_EQ(l.lines[1].end, 15u) << "the line that holds the mark still ends after it";
  EXPECT_EQ(mark_pos(l.lines[1], cut), 1440);
  EXPECT_EQ(l.lines[2].start, 15u);
}

TEST(LayoutBlockEllipsis, BalancedLinesAreRebalancedAfterTheMarkGoesInWhenLaidInBoxes) {
  // Layout's case (28.1): the test above, laid out by glayinline_paragraph_layout_boxes in boxes 3000 wide.
  Font font({'X', ' ', 0x2026});
  const std::string text = "XX XX XX XX XXXXXXXX XX";
  GLAYINLINE_ParagraphOptions stable{}, balance{};
  stable.text_wrap_style = GLAYINLINE_TEXT_WRAP_STABLE;
  balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 3000}}; };
  for (const GLAYINLINE_ParagraphOptions * second : {&stable, &balance}) {
    std::unique_ptr<Para> para;
    const size_t cut = clamp_with_mark(font, text, kSize, kSize, 3000, 1, stable, para, "\xE2\x80\xA6", 1, second);
    EXPECT_EQ(cut, 11u);
    GLAYINLINE_FlowOptions o = flow_of(room);
    GLAYINLINE_Layout l{};
    ASSERT_EQ(glayinline_paragraph_layout_boxes(para->p, &o, &l, nullptr), GLAYINLINE_OK);
    ASSERT_GE(l.line_count, 3u);
    const bool balanced = second == &balance;
    EXPECT_EQ(l.lines[0].end, balanced ? 6u : 9u) << balanced;
    EXPECT_EQ(l.lines[1].end, 15u) << balanced << ": the line that holds the mark still ends after it";
    EXPECT_EQ(l.lines[2].start, 15u) << balanced;
    glayinline_layout_free(&l);
    // And against a band for each line.
    FlowBands bands;
    bands.offset = false;
    bands.width = 3000;
    GLAYINLINE_LineConstraint constraint{&bands, flow_band};
    ASSERT_EQ(glayinline_paragraph_layout_flow(para->p, &constraint, &l, nullptr), GLAYINLINE_OK);
    ASSERT_GE(l.line_count, 3u);
    EXPECT_EQ(l.lines[0].end, balanced ? 6u : 9u) << balanced << " in bands";
    EXPECT_EQ(l.lines[1].end, 15u) << balanced << " in bands";
    EXPECT_EQ(l.lines[2].start, 15u) << balanced << " in bands";
    glayinline_layout_free(&l);
  }
}

TEST(LayoutBlockEllipsis, WhatFollowsTheMarkIsNotBalancedWithWhatIsKept) {
  // Clamped at its first line, "XX XX XX XX" in 3000 keeps "XX XX XX…" and lays out "XX" after it. Balanced with
  // that, the two lines would be "XX XX" and "XX…XX", the mark off the line that holds it: what is kept is balanced by
  // itself, a line alone, in every way of laying it out.
  Font font({'X', ' ', 0x2026});
  const std::string text = "XX XX XX XX";
  GLAYINLINE_ParagraphOptions stable{}, balance{};
  stable.text_wrap_style = GLAYINLINE_TEXT_WRAP_STABLE;
  balance.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  std::unique_ptr<Para> para;
  const size_t cut = clamp_with_mark(font, text, kSize, kSize, 3000, 0, stable, para, "\xE2\x80\xA6", 1, &balance);
  EXPECT_EQ(cut, 8u);
  const size_t kept = cut + 3 + 1;   // the mark and the space after it
  ASSERT_GE(para->layout.line_count, 2u);
  EXPECT_EQ(para->layout.lines[0].end, kept);
  Room room;
  room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 3000}}; };
  GLAYINLINE_FlowOptions o = flow_of(room);
  GLAYINLINE_Layout l{};
  ASSERT_EQ(glayinline_paragraph_layout_boxes(para->p, &o, &l, nullptr), GLAYINLINE_OK);
  ASSERT_GE(l.line_count, 2u);
  EXPECT_EQ(l.lines[0].end, kept) << "in boxes";
  glayinline_layout_free(&l);
  FlowBands bands;
  bands.offset = false;
  bands.width = 3000;
  GLAYINLINE_LineConstraint constraint{&bands, flow_band};
  ASSERT_EQ(glayinline_paragraph_layout_flow(para->p, &constraint, &l, nullptr), GLAYINLINE_OK);
  ASSERT_GE(l.line_count, 2u);
  EXPECT_EQ(l.lines[0].end, kept) << "in bands";
  glayinline_layout_free(&l);
}

TEST(LayoutBidiBox, ABoxsUnicodeBidiWrapsAllItsContentOnce) {
  // An override on a box over two spans orders the Hebrew of both left to right as one: the box's formatting
  // characters go round all its content, not round each span.
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  const std::string text = "A\xD7\x90\xD7\x91\xD7\x92" "B";   // A, alef bet, gimel, B
  std::vector<GLAYINLINE_TextSpan> spans = bidi_spans(faces, {1, 4, 2, 1}, 0, GLAYINLINE_UNICODE_BIDI_NORMAL,
      GLAYINLINE_SPAN_DIRECTION_PARAGRAPH);
  {
    Para plain(text, spans, o);
    ASSERT_EQ(plain.created, GLAYINLINE_OK);
    ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(visual_clusters(plain.layout), (std::vector<uint32_t>{0, 5, 3, 1, 7}));
  }
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(spans[1], 0, 1, 7)};
  boxes[0].style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_OVERRIDE;
  boxes[0].style.direction = GLAYINLINE_SPAN_DIRECTION_LTR;
  o.boxes = boxes.data();
  o.box_count = 1;
  Para para(text, spans, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{0, 1, 3, 5, 7}));
  // Nested: a right-to-left override in a child box over gimel alone reverses only it, inside the outer one.
  boxes.push_back(box_of(spans[2], 1, 5, 7));
  boxes[1].style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE;
  boxes[1].style.direction = GLAYINLINE_SPAN_DIRECTION_RTL;
  o.boxes = boxes.data();
  o.box_count = 2;
  Para nested(text, spans, o);
  ASSERT_EQ(nested.created, GLAYINLINE_OK);
  ASSERT_EQ(nested.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(visual_clusters(nested.layout), (std::vector<uint32_t>{0, 1, 3, 5, 7}));
  EXPECT_EQ(cluster_levels(nested.layout)[5], 5);   // LRO 2, then RLI 3 and RLO 5 inside it
}

TEST(LayoutBidiBox, AnIsolateBoxIsOrderedApartFromTheHigherLevelTextBesideIt) {
  // As for a span (UAX #9 BD13): in a right-to-left paragraph, "ABCD" at level 2, then a box isolate over two spans
  // "E" and "F" (level 4 inside its initiator's level 1): the isolate comes before "ABCD" visually, as one.
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  std::vector<GLAYINLINE_TextSpan> spans = bidi_spans(faces, {4, 1, 1}, 0, GLAYINLINE_UNICODE_BIDI_NORMAL,
      GLAYINLINE_SPAN_DIRECTION_PARAGRAPH);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(spans[1], 0, 4, 6)};
  boxes[0].style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_ISOLATE;
  boxes[0].style.direction = GLAYINLINE_SPAN_DIRECTION_PARAGRAPH;
  o.boxes = boxes.data();
  o.box_count = 1;
  Para para("ABCDEF", spans, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(cluster_levels(para.layout)[0], 2);
  EXPECT_EQ(cluster_levels(para.layout)[4], 4);
  EXPECT_EQ(visual_clusters(para.layout), (std::vector<uint32_t>{4, 5, 0, 1, 2, 3}));
}

/** The clusters of line @p li in visual order, and the level of each. */
static std::vector<std::pair<uint32_t, int>> line_clusters(const GLAYINLINE_Layout & layout, size_t li) {
  std::vector<std::pair<uint32_t, int>> out;
  for (size_t k = 0; k < layout.lines[li].run_count; k++) {
    const GLAYINLINE_LineRun & run = layout.lines[li].runs[k];
    for (size_t g = 0; g < run.glyph_count; g++) out.push_back({run.glyphs[g].cluster, run.level});
  }
  return out;
}

/** Where cluster @p cluster comes in line @p li's visual order. */
static size_t visual_index(const GLAYINLINE_Layout & layout, size_t li, uint32_t cluster) {
  const auto all = line_clusters(layout, li);
  for (size_t i = 0; i < all.size(); i++) if (all[i].first == cluster) return i;
  return SIZE_MAX;
}

/** Where line @p li's text begins along it: its first run's place. */
static double line_left(const GLAYINLINE_Layout & layout, size_t li) {
  double left = 1e9;
  for (size_t k = 0; k < layout.lines[li].run_count; k++) left = std::min(left, layout.lines[li].runs[k].pos);
  return left;
}

TEST(LayoutBidiBlock, PlaintextGivesEachBidiParagraphAndItsLinesTheirOwnDirection) {
  // CSS Writing Modes 4 (2.2) and CSS Text 3 (7.3): under a block's `plaintext`, the Hebrew paragraph is right to left
  // whatever the block's direction, so its line starts at the right; the digits after it have no strong character,
  // so their line takes the line before's direction.
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  o.align = GLAYINLINE_ALIGN_START;
  const std::string text = "AB\n\xD7\x90\xD7\x91 !\n12";
  {
    Para plain(text, {font.face}, o);
    ASSERT_EQ(plain.created, GLAYINLINE_OK);
    ASSERT_EQ(plain.lay(64000), GLAYINLINE_OK);
    ASSERT_EQ(plain.layout.line_count, 3u);
    for (size_t li = 0; li < 3; li++) {
      EXPECT_FALSE(plain.layout.lines[li].rtl);
      EXPECT_NEAR(line_left(plain.layout, li), 0, 1e-6);
    }
    EXPECT_GT(visual_index(plain.layout, 1, 8), visual_index(plain.layout, 1, 3));   // "!" right: the paragraph is LTR
  }
  o.unicode_bidi = GLAYINLINE_UNICODE_BIDI_PLAINTEXT;
  Para para(text, {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(64000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 3u);
  EXPECT_FALSE(para.layout.lines[0].rtl);
  EXPECT_TRUE(para.layout.lines[1].rtl);
  EXPECT_TRUE(para.layout.lines[2].rtl);
  EXPECT_NEAR(line_left(para.layout, 0), 0, 1e-6);
  EXPECT_GT(line_left(para.layout, 1), 900);
  EXPECT_GT(line_left(para.layout, 2), 900);
  // "!" at the left: it resolves to the paragraph's own level, 1.
  EXPECT_LT(visual_index(para.layout, 1, 8), visual_index(para.layout, 1, 3));
  EXPECT_EQ(line_clusters(para.layout, 1).front().second, 1);
  // "12" is a paragraph of level 0 (P3), set left to right on a right-to-left line.
  EXPECT_EQ(line_clusters(para.layout, 2).front(), (std::pair<uint32_t, int>{10, 0}));
}

TEST(LayoutBidiBlock, ABlocksOverrideOrdersEveryBidiParagraphOfIt) {
  // `bidi-override` on a left-to-right block reads the Hebrew in logical order on both sides of a forced break: the
  // override is opened again in each bidi paragraph, as CSS's control characters reopened after a separator would be.
  Font font(latin_and_hebrew());
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  const std::string text = "\xD7\x90\xD7\x91\n\xD7\x92\xD7\x93";
  {
    Para plain(text, {font.face}, o);
    ASSERT_EQ(plain.created, GLAYINLINE_OK);
    ASSERT_EQ(plain.lay(64000), GLAYINLINE_OK);
    ASSERT_EQ(plain.layout.line_count, 2u);
    EXPECT_EQ(line_clusters(plain.layout, 1).front().first, 7u);
  }
  o.unicode_bidi = GLAYINLINE_UNICODE_BIDI_OVERRIDE;
  Para para(text, {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(64000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(line_clusters(para.layout, 0).front(), (std::pair<uint32_t, int>{0, 2}));
  EXPECT_EQ(line_clusters(para.layout, 1).front(), (std::pair<uint32_t, int>{5, 2}));
  EXPECT_FALSE(para.layout.lines[1].rtl);
  // `isolate-override` on a block is the same; `embed` and `isolate` do nothing there.
  o.unicode_bidi = GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE;
  Para isolated(text, {font.face}, o);
  ASSERT_EQ(isolated.lay(64000), GLAYINLINE_OK);
  EXPECT_EQ(line_clusters(isolated.layout, 1).front(), (std::pair<uint32_t, int>{5, 2}));
  o.unicode_bidi = GLAYINLINE_UNICODE_BIDI_ISOLATE;
  Para nothing(text, {font.face}, o);
  ASSERT_EQ(nothing.lay(64000), GLAYINLINE_OK);
  EXPECT_EQ(line_clusters(nothing.layout, 1).front().first, 7u);
  // A value past the last is refused.
  o.unicode_bidi = (GLAYINLINE_UnicodeBidi)99;
  Para bad(text, {font.face}, o);
  EXPECT_EQ(bad.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutBidiBox, ABoxsOverrideGoesOnPastAForcedBreakInsideIt) {
  // The box's LRO is still open at the newline, so it is opened again after it (CSS Writing Modes 4, 2.4.2): the
  // Hebrew after the break is in logical order too.
  Font font(latin_and_hebrew());
  const GFNT_Face * faces[] = {font.face};
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_LTR;
  const std::string text = "\xD7\x90\xD7\x91\n\xD7\x92\xD7\x93";
  std::vector<GLAYINLINE_TextSpan> spans = bidi_spans(faces, {9}, 0, GLAYINLINE_UNICODE_BIDI_NORMAL,
      GLAYINLINE_SPAN_DIRECTION_PARAGRAPH);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(spans[0], 0, 0, 9)};
  boxes[0].style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_OVERRIDE;
  boxes[0].style.direction = GLAYINLINE_SPAN_DIRECTION_LTR;
  o.boxes = boxes.data();
  o.box_count = 1;
  Para para(text, spans, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(64000), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(line_clusters(para.layout, 0).front(), (std::pair<uint32_t, int>{0, 2}));
  EXPECT_EQ(line_clusters(para.layout, 1).front(), (std::pair<uint32_t, int>{5, 2}));
}

/** "a b" then, in a box, "b" and Hebrew alef bet, then Hebrew gimel dalet and a period outside it: on one line the
 * reordering puts gimel dalet between the box's "b" and its Hebrew (CSS Writing Modes 4, 2.4.4). */
struct FragmentedBox {
  Font font{latin_and_hebrew()};
  const GFNT_Face * faces[1] = {font.face};
  std::string text = "a b\xD7\x90\xD7\x91 \xD7\x92\xD7\x93.";
  std::vector<GLAYINLINE_TextSpan> spans;
  std::vector<GLAYINLINE_InlineBox> boxes;
  explicit FragmentedBox(bool clone) {
    spans = bidi_spans(faces, {2, 5, 6}, 0, GLAYINLINE_UNICODE_BIDI_NORMAL, GLAYINLINE_SPAN_DIRECTION_PARAGRAPH);
    boxes = {box_of(spans[1], 0, 2, 7, 64, 128, clone)};
  }
  GLAYINLINE_ParagraphOptions options() const {
    GLAYINLINE_ParagraphOptions o{};
    o.direction = GFNT_BIDI_LTR;
    o.boxes = boxes.data();
    o.box_count = boxes.size();
    return o;
  }
};

TEST(LayoutBidiFragments, ACloneBoxHasBothEdgesOnEachOfItsReorderingFragments) {
  FragmentedBox slice(false), clone(true);
  Para sliced(slice.text, slice.spans, slice.options());
  Para cloned(clone.text, clone.spans, clone.options());
  ASSERT_EQ(sliced.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(cloned.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & s = sliced.layout.lines[0], & c = cloned.layout.lines[0];
  ASSERT_EQ(s.box_count, 2u);
  ASSERT_EQ(c.box_count, 2u);
  // Sliced: the start edge on the left fragment, the end edge on the right one.
  EXPECT_TRUE(s.boxes[0].start_edge);
  EXPECT_FALSE(s.boxes[0].end_edge);
  EXPECT_FALSE(s.boxes[1].start_edge);
  EXPECT_TRUE(s.boxes[1].end_edge);
  // Cloned: both on each, and the line is as much longer as the two edges it repeats, measured as it is drawn.
  for (size_t k = 0; k < 2; k++) {
    EXPECT_TRUE(c.boxes[k].start_edge) << k;
    EXPECT_TRUE(c.boxes[k].end_edge) << k;
  }
  EXPECT_NEAR(c.extent - s.extent, 64 + 128, 1e-6);
  EXPECT_NEAR(c.boxes[0].size - s.boxes[0].size, 128, 1e-6);
  EXPECT_NEAR(c.boxes[1].size - s.boxes[1].size, 64, 1e-6);
  // The box's text sits inside its pieces' edges: the second piece starts its glyphs one start edge in.
  double hebrew = 1e9;
  for (size_t k = 0; k < c.run_count; k++) {
    if (c.runs[k].start >= 3 && c.runs[k].end <= 7) hebrew = std::min(hebrew, c.runs[k].pos);
  }
  EXPECT_NEAR(hebrew - c.boxes[1].pos, 64, 1e-6);
}

TEST(LayoutBidiFragments, FragmentsALineBreakPutsSideBySideAreStillTwoPieces) {
  // Narrow enough that the line breaks after the box: "a b" and the Hebrew alef bet now meet on the line, but they
  // are two fragments of the box all the same, as on an infinitely long line.
  for (bool clone : {false, true}) {
    FragmentedBox box(clone);
    Para wide(box.text, box.spans, box.options());
    ASSERT_EQ(wide.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    double width = wide.layout.lines[0].extent;
    size_t lines = 1;
    std::unique_ptr<Para> para;
    while (width > 0 && lines < 2) {
      width -= 8;
      para = std::make_unique<Para>(box.text, box.spans, box.options());
      ASSERT_EQ(para->lay(width), GLAYINLINE_OK);
      lines = para->layout.line_count;
    }
    ASSERT_EQ(lines, 2u) << clone;
    const GLAYINLINE_Line & first = para->layout.lines[0];
    ASSERT_EQ(first.end, 8u) << clone;
    ASSERT_EQ(first.box_count, 2u) << clone;
    EXPECT_NEAR(first.boxes[0].pos + first.boxes[0].size, first.boxes[1].pos, 1e-6) << clone;
    EXPECT_TRUE(first.boxes[0].start_edge) << clone;
    EXPECT_EQ(first.boxes[0].end_edge, clone);
    EXPECT_EQ(first.boxes[1].start_edge, clone);
    EXPECT_TRUE(first.boxes[1].end_edge) << clone;
  }
}

TEST(LayoutBidiFragments, EveryAllocationFailureWithFragmentsIsReportedAndNothingLeaks) {
  FragmentedBox box(true);
  const GLAYINLINE_ParagraphOptions o = box.options();
  size_t requests = SIZE_MAX;
  for (size_t fail = SIZE_MAX; fail == SIZE_MAX || fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Paragraph * p = nullptr;
    GLAYINLINE_Layout l{};
    GLAYINLINE_Result r = glayinlinetest::create_in_64ths(box.text.data(), box.text.size(), box.spans.data(),
        box.spans.size(), &o, failing.get(), &p, nullptr);
    if (r == GLAYINLINE_OK) r = glayinline_paragraph_layout(p, GLAYINLINE_UNBOUNDED, &l, nullptr);
    if (fail == SIZE_MAX) {
      EXPECT_EQ(r, GLAYINLINE_OK);
      requests = failing.requests();
    }
    EXPECT_TRUE(r == GLAYINLINE_OK || r == GLAYINLINE_ERR_OOM) << fail << ": " << r;
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    EXPECT_EQ(failing.live(), 0u) << fail << " leaked";
  }
}

namespace {
/** A paragraph "ABC" (or Hebrew) with these annotations on it, laid out unbounded. */
struct InterCharacter {
  Font font{latin_and_hebrew()};
  const GFNT_Face * faces[1] = {font.face};
  std::vector<GLAYINLINE_Annotation> annotations;
  GLAYINLINE_TextSpan span{};
  explicit InterCharacter(size_t length) {
    span.length = length;
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
  }
  GLAYINLINE_Annotation & add(size_t start, size_t end, const char * text, GLAYINLINE_AnnotationAlign align,
      GLAYINLINE_AnnotationPosition position = GLAYINLINE_ANNOTATION_INTER_CHARACTER) {
    GLAYINLINE_Annotation a{};
    a.base_start = start;
    a.base_end = end;
    a.kind = GLAYINLINE_ANNOTATION_RUBY;
    a.position = position;
    a.style = span.style;
    a.style.size = kSize / 2;
    a.text = text;
    a.text_length = strlen(text);
    a.align = align;
    annotations.push_back(a);
    return annotations.back();
  }
  GLAYINLINE_ParagraphOptions options() const {
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = annotations.data();
    o.annotation_count = annotations.size();
    return o;
  }
};

/** Where the glyph of byte @p cluster begins along line 0. */
double pen_of(const GLAYINLINE_Layout & layout, uint32_t cluster) {
  for (size_t k = 0; k < layout.lines[0].run_count; k++) {
    const GLAYINLINE_LineRun & run = layout.lines[0].runs[k];
    for (size_t g = 0; g < run.glyph_count; g++) {
      if (run.glyphs[g].cluster == cluster) return run.glyphs[g].pen_x;
    }
  }
  return NAN;
}
}  // namespace

TEST(LayoutRubyInterCharacter, AColumnRightOfItsBaseTakesItsWidthInTheLine) {
  // css-ruby-1, "Inter-character Ruby Layout": spliced into the base level right of its base, as an inline block,
  // `vertical-rl`; what follows moves along by the column's width.
  InterCharacter plain(3), ruby(3);
  ruby.add(0, 1, "xy", GLAYINLINE_ANNOTATION_ALIGN_START);
  Para base("ABC", {plain.span}, plain.options());
  Para para("ABC", {ruby.span}, ruby.options());
  ASSERT_EQ(base.created, GLAYINLINE_OK);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(base.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 1u);
  const GLAYINLINE_LineAnnotation & a = line.annotations[0];
  EXPECT_EQ(a.position, GLAYINLINE_ANNOTATION_INTER_CHARACTER);
  EXPECT_TRUE(a.vertical);
  const double width = a.box.width;
  EXPECT_GT(width, 0);
  EXPECT_NEAR(line.extent - base.layout.lines[0].extent, width, 1e-6);
  EXPECT_NEAR(a.box.x, pen_of(base.layout, 1), 1e-6);   // where B was: right after A
  EXPECT_NEAR(pen_of(para.layout, 1), pen_of(base.layout, 1) + width, 1e-6);
  // Its text is a column inside the box: each glyph's pen goes down it, and stays across from its middle.
  for (size_t r = 0; r < a.run_count; r++) {
    for (size_t g = 0; g < a.runs[r].glyph_count; g++) {
      const GLAYINLINE_PlacedGlyph & glyph = a.runs[r].glyphs[g];
      EXPECT_GE(glyph.pen_y, a.box.y - 1e-6);
      EXPECT_LE(glyph.pen_y, a.box.y + a.box.height + 1e-6);
      EXPECT_GE(glyph.x, a.box.x - 1e-6);
      EXPECT_LE(glyph.x, a.box.x + a.box.width + 1e-6);
    }
  }
}

TEST(LayoutRubyInterCharacter, ItIsAsTallAsTheBaseFromItsTopOrItsCenter) {
  // A short annotation is as tall as the base's content box, at it, whichever its alignment. A long one is as long
  // as its text: from the base's top under `ruby-align: start`, else about the base's center, the line holding it.
  InterCharacter s_short(3), c_short(3), s_long(3), c_long(3), plain(3);
  s_short.add(0, 1, "x", GLAYINLINE_ANNOTATION_ALIGN_START);
  c_short.add(0, 1, "x", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  s_long.add(0, 1, "xxxxxxxxxxxx", GLAYINLINE_ANNOTATION_ALIGN_START);
  c_long.add(0, 1, "xxxxxxxxxxxx", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  Para base("ABC", {plain.span}, plain.options());
  Para a1("ABC", {s_short.span}, s_short.options()), a2("ABC", {c_short.span}, c_short.options());
  Para b1("ABC", {s_long.span}, s_long.options()), b2("ABC", {c_long.span}, c_long.options());
  for (Para * p : {&base, &a1, &a2, &b1, &b2}) ASSERT_EQ(p->lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & plain_line = base.layout.lines[0];
  const GLAYINLINE_Rect & s1 = a1.layout.lines[0].annotations[0].box, & s2 = a2.layout.lines[0].annotations[0].box;
  const GLAYINLINE_Rect & l1 = b1.layout.lines[0].annotations[0].box, & l2 = b2.layout.lines[0].annotations[0].box;
  // Short: the base's content box, at the same place for both.
  EXPECT_NEAR(s1.y, s2.y, 1e-6);
  EXPECT_NEAR(s1.height, s2.height, 1e-6);
  EXPECT_NEAR(s1.y - a1.layout.lines[0].baseline, plain_line.box.y - plain_line.baseline + (plain_line.box.height
      - s1.height) / 2, plain_line.box.height);   // within the line
  EXPECT_NEAR(a1.layout.lines[0].box.height, plain_line.box.height, 1e-6);   // the line does not grow
  // Long: taller than the short, top-anchored under start, centered otherwise.
  EXPECT_GT(l1.height, s1.height);
  EXPECT_NEAR(l1.height, l2.height, 1e-6);
  EXPECT_NEAR(l1.y - b1.layout.lines[0].baseline, s1.y - a1.layout.lines[0].baseline, 1e-6);
  EXPECT_NEAR(l2.y + l2.height / 2 - b2.layout.lines[0].baseline, s2.y + s2.height / 2 - a2.layout.lines[0].baseline,
      1);
  // The line holds it: below the base under start, on both sides centered.
  EXPECT_GT(b1.layout.lines[0].descent, plain_line.descent);
  EXPECT_NEAR(b1.layout.lines[0].ascent, plain_line.ascent, 1e-6);
  EXPECT_GT(b2.layout.lines[0].descent, plain_line.descent);
  EXPECT_GT(b2.layout.lines[0].ascent, plain_line.ascent);
  for (const GLAYINLINE_Layout * l : {&b1.layout, &b2.layout}) {
    const GLAYINLINE_Rect & box = l->lines[0].annotations[0].box;
    EXPECT_GE(box.y, l->lines[0].box.y - 1e-6);
    EXPECT_LE(box.y + box.height, l->lines[0].box.y + l->lines[0].box.height + 1e-6);
  }
}

TEST(LayoutRubyInterCharacter, LevelsStackRightwardAndInterlinearRubyCentersOnTheBaseAlone) {
  InterCharacter plain(3), ruby(3);
  ruby.add(0, 1, "x", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.add(0, 1, "WWWWWW", GLAYINLINE_ANNOTATION_ALIGN_CENTER, GLAYINLINE_ANNOTATION_OVER);
  ruby.add(0, 1, "y", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  Para base("ABC", {plain.span}, plain.options());
  Para para("ABC", {ruby.span}, ruby.options());
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(base.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 3u);
  const GLAYINLINE_Rect & first = line.annotations[0].box, & over = line.annotations[1].box,
      & second = line.annotations[2].box;
  EXPECT_NEAR(second.x, first.x + first.width, 1e-6);
  EXPECT_NEAR(pen_of(para.layout, 1), second.x + second.width, 1e-6);
  // The interlinear level is centered on A and its own room, not on the columns: the columns start where that ends.
  const double a_start = pen_of(para.layout, 0);
  EXPECT_NEAR(over.x + over.width / 2, (a_start + first.x) / 2, 1);
}

TEST(LayoutRubyInterCharacter, ItGoesRightOfARightToLeftBaseToo) {
  // Right of the base whatever way it reads: after alef, which is the rightmost of the Hebrew. The paragraph is right
  // to left: in a left-to-right one the ruby over alef alone would be isolated left to right (css-ruby-1 3.5), and
  // would come before bet.
  InterCharacter ruby(4);
  ruby.add(0, 2, "x", GLAYINLINE_ANNOTATION_ALIGN_START);
  GLAYINLINE_ParagraphOptions rtl = ruby.options();
  rtl.direction = GFNT_BIDI_RTL;
  Para para("\xD7\x90\xD7\x91", {ruby.span}, rtl);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 1u);
  const GLAYINLINE_Rect & box = line.annotations[0].box;
  EXPECT_NEAR(box.x + box.width, line.offset + line.extent, 1e-6);   // at the line's right end, after alef
  InterCharacter plain(4);
  GLAYINLINE_ParagraphOptions plain_rtl = plain.options();
  plain_rtl.direction = GFNT_BIDI_RTL;
  Para base("\xD7\x90\xD7\x91", {plain.span}, plain_rtl);
  ASSERT_EQ(base.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_NEAR(line.extent, base.layout.lines[0].extent + box.width, 1e-6);
  EXPECT_NEAR(box.x, base.layout.lines[0].offset + base.layout.lines[0].extent, 1e-6);
  EXPECT_LT(pen_of(para.layout, 0), box.x);
  EXPECT_LT(pen_of(para.layout, 2), pen_of(para.layout, 0));
}

TEST(LayoutRubyInterCharacter, NoLineBreakComesBetweenItAndItsBase) {
  // Wrapped one letter to a line: the column stays on A's line, and the line is as long as both.
  InterCharacter ruby(5);
  ruby.add(0, 1, "x", GLAYINLINE_ANNOTATION_ALIGN_START);
  Para para("A B C", {ruby.span}, ruby.options());
  ASSERT_EQ(para.lay(1), GLAYINLINE_OK);
  ASSERT_GE(para.layout.line_count, 3u);
  ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
  EXPECT_EQ(para.layout.lines[1].annotation_count, 0u);
  const GLAYINLINE_LineAnnotation & a = para.layout.lines[0].annotations[0];
  EXPECT_NEAR(a.box.x + a.box.width, para.layout.lines[0].offset + para.layout.lines[0].extent, 1e-6);
}

TEST(LayoutRubyShifted, TheLineHoldsTheRubyOfAShiftedOrAlignedBase) {
  // Layout's case (28.3): Y<ruby style='vertical-align: ...'>XX<rt>pp</rt></ruby>Y. The ruby moves with its base, and
  // the line holds it: what the base leaves on its other side is filled by the Y beside it, so it is no room the ruby
  // may stand in (a line beside this one would be crossed); and a base aligned to the line's top or bottom is aligned
  // with its ruby, or no growth of the line would hold it.
  Font font({'X', 'Y', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 1), two = plain_span(font, 2);
  struct Case { GLAYINLINE_BaselineShift shift; double value; GLAYINLINE_AnnotationPosition position; double height; };
  const Case cases[] = {
      {GLAYINLINE_BASELINE_SHIFT_NONE, 0, GLAYINLINE_ANNOTATION_OVER, 960},
      {GLAYINLINE_BASELINE_SHIFT_LENGTH, kSize * 3 / 4, GLAYINLINE_ANNOTATION_OVER, 1440},   // 20 + 15 + 10 px
      {GLAYINLINE_BASELINE_SHIFT_LENGTH, -kSize * 3 / 4, GLAYINLINE_ANNOTATION_UNDER, 1440},
      {GLAYINLINE_BASELINE_SHIFT_TOP, 0, GLAYINLINE_ANNOTATION_OVER, 960},
      {GLAYINLINE_BASELINE_SHIFT_BOTTOM, 0, GLAYINLINE_ANNOTATION_UNDER, 960},
      {GLAYINLINE_BASELINE_SHIFT_TOP, 0, GLAYINLINE_ANNOTATION_UNDER, 960},
      {GLAYINLINE_BASELINE_SHIFT_BOTTOM, 0, GLAYINLINE_ANNOTATION_OVER, 960},
  };
  for (const Case & c : cases) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two, 0, 1, 3)};
    boxes[0].style.baseline_shift = c.shift;
    boxes[0].style.baseline_shift_value = c.value;
    GLAYINLINE_Annotation ruby = ruby_over(two, 1, 3, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.position = c.position;
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("YXXY", {one, two, one}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & l = para.layout.lines[0];
    ASSERT_EQ(l.annotation_count, 1u);
    const GLAYINLINE_Rect & a = l.annotations[0].box;
    const std::string what = std::to_string(c.shift) + " " + std::to_string(c.value) + " " + std::to_string(c.position);
    EXPECT_GE(a.y, l.box.y) << what;
    EXPECT_LE(a.y + a.height, l.box.y + l.box.height) << what;
    EXPECT_EQ(l.box.height, c.height) << what;
  }
}

namespace {
size_t annotation_glyphs(const GLAYINLINE_LineAnnotation & a) {
  size_t n = 0;
  for (size_t r = 0; r < a.run_count; r++) n += a.runs[r].glyph_count;
  return n;
}
}  // namespace

TEST(LayoutRubyBreak, AnAnnotationIsDividedOnlyAtItsOwnOpportunitiesAndEachPieceOfTheBaseHoldsItsPiece) {
  // Layout's case (28.2): <rb>XX<br>YY</rb><rt>pppppppp</rt>. css-ruby-1 "Breaking Within Bases": an annotation is
  // broken only at a soft wrap opportunity within it, the pieces about in proportion; "pppppppp" has none, so it stays
  // whole, on the first piece. Each piece of the base is on a line of its own and is as wide as its piece of the
  // annotation, as a base is as wide as its ruby: nothing hangs before the line's start.
  Font font({'X', 'Y', 'p', ' '});
  const GLAYINLINE_TextSpan span = plain_span(font, 5);
  struct Case { const char * text; size_t first, second; };
  // A first piece keeps the space it ends with.
  for (const Case & c : std::vector<Case>{{"pppppppp", 8, 0}, {"pppp pppp", 5, 4}, {"pp pppppp", 3, 6},
       {"pppppp pp", 7, 2}}) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 5, c.text, GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX\nYY", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.text;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << c.text;
    ASSERT_EQ(para.layout.line_count, 2u) << c.text;
    for (size_t li = 0; li < 2; li++) {
      const GLAYINLINE_Line & line = para.layout.lines[li];
      const size_t want = li ? c.second : c.first;
      ASSERT_EQ(line.annotation_count, want ? 1u : 0u) << c.text << " line " << li;
      if (!want) continue;
      const GLAYINLINE_LineAnnotation & a = line.annotations[0];
      EXPECT_EQ(annotation_glyphs(a), want) << c.text << " line " << li;
      EXPECT_GE(a.box.x, line.offset) << c.text << " line " << li;
      EXPECT_LE(a.box.x + a.box.width, line.offset + line.extent) << c.text << " line " << li;
    }
  }
}

namespace {
/** Ruby over each of @p bases (byte ranges) of "AB CD", with these texts, merged. */
std::vector<GLAYINLINE_Annotation> merged_ruby(const GFNT_Face * const * faces,
    const std::vector<std::pair<size_t, size_t>> & bases, const std::vector<const char *> & texts, bool merge) {
  std::vector<GLAYINLINE_Annotation> ruby(bases.size());
  for (size_t i = 0; i < bases.size(); i++) {
    ruby[i].base_start = bases[i].first;
    ruby[i].base_end = bases[i].second;
    ruby[i].kind = GLAYINLINE_ANNOTATION_RUBY;
    ruby[i].position = GLAYINLINE_ANNOTATION_OVER;
    ruby[i].style.faces = faces;
    ruby[i].style.face_count = 1;
    ruby[i].style.size = kSize;
    ruby[i].align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
    ruby[i].merge = merge;
    ruby[i].text = texts[i];
    ruby[i].text_length = strlen(texts[i]);
  }
  return ruby;
}
}  // namespace

TEST(LayoutAnnotation, AnAnnotationsIndexIsTheCallersWhateverWasLeftOutOrMergedBeforeIt) {
  // A hidden annotation is not laid out and merged siblings are one: neither moves the indices after them.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  std::vector<GLAYINLINE_Annotation> ruby = merged_ruby(faces, {{0, 1}, {1, 2}, {3, 4}, {4, 5}},
      {"a", "b", "c", "d"}, false);
  ruby[0].hidden = true;
  ruby[1].merge = false;
  ruby[2].merge = ruby[3].merge = true;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = ruby.data();
  o.annotation_count = ruby.size();
  Para para("AB CD", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 2u);
  EXPECT_EQ(line.annotations[0].annotation_index, 1u);
  EXPECT_EQ(line.annotations[0].part_count, 0u);
  EXPECT_EQ(line.annotations[1].annotation_index, 2u);
  ASSERT_EQ(line.annotations[1].part_count, 2u);
  EXPECT_EQ(line.annotations[1].parts[0].annotation_index, 2u);
  EXPECT_EQ(line.annotations[1].parts[1].annotation_index, 3u);
}

TEST(LayoutAnnotation, AMergedAnnotationSaysWhereEachSiblingsTextIs) {
  // ruby-merge: one text "xyy" over "AB CD"'s "AB" and "CD": its parts are "x" over A..B and "yy" over C..D, side by
  // side in the track, as thick as it.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  std::vector<GLAYINLINE_Annotation> ruby = merged_ruby(faces, {{0, 2}, {2, 5}}, {"x", "yy"}, true);
  for (auto & r : ruby) r.group_break = true;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = ruby.data();
  o.annotation_count = ruby.size();
  Para para("AB CD", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 1u);
  const GLAYINLINE_LineAnnotation & merged = line.annotations[0];
  EXPECT_EQ(merged.annotation_index, 0u);
  ASSERT_EQ(merged.part_count, 2u);
  const GLAYINLINE_AnnotationPart & x = merged.parts[0], & y = merged.parts[1];
  EXPECT_EQ(x.annotation_index, 0u);
  EXPECT_EQ(x.base_start, 0u);
  EXPECT_EQ(x.base_end, 2u);
  EXPECT_EQ(y.annotation_index, 1u);
  EXPECT_EQ(y.base_start, 2u);
  EXPECT_EQ(y.base_end, 5u);
  EXPECT_EQ(x.box.width, kLetter);
  EXPECT_EQ(y.box.width, 2 * kLetter);
  EXPECT_EQ(x.box.x, merged.box.x);
  EXPECT_EQ(y.box.x, x.box.x + x.box.width);
  EXPECT_EQ(y.box.x + y.box.width, merged.box.x + merged.box.width);
  for (const auto * part : {&x, &y}) {
    EXPECT_EQ(part->box.y, merged.box.y);
    EXPECT_EQ(part->box.height, merged.box.height);
  }
}

TEST(LayoutAnnotation, AMergedAnnotationBrokenAcrossLinesHasThePartsWhoseBasesAreOnEach) {
  // "ab cd" merged over "AB" and " CD", broken after "AB ": "ab " is over the first line, "cd" over the second. The
  // first sibling is all on the first line; the second's base begins there (its space) and its text is on the second.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  std::vector<GLAYINLINE_Annotation> ruby = merged_ruby(faces, {{0, 2}, {2, 5}}, {"ab ", "cd"}, true);
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = ruby.data();
  o.annotation_count = ruby.size();
  Para para("AB CD", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & first = para.layout.lines[0], & second = para.layout.lines[1];
  ASSERT_EQ(first.annotation_count, 1u);
  ASSERT_EQ(second.annotation_count, 1u);
  ASSERT_EQ(first.annotations[0].part_count, 2u);
  EXPECT_EQ(first.annotations[0].parts[0].annotation_index, 0u);
  EXPECT_EQ(first.annotations[0].parts[0].box.width, 2 * kLetter + kLetter / 2);   // "ab "
  EXPECT_EQ(first.annotations[0].parts[1].annotation_index, 1u);
  EXPECT_EQ(first.annotations[0].parts[1].base_start, 2u);
  EXPECT_EQ(first.annotations[0].parts[1].base_end, 3u);
  EXPECT_EQ(first.annotations[0].parts[1].box.width, 0);
  ASSERT_EQ(second.annotations[0].part_count, 1u);
  const GLAYINLINE_AnnotationPart & cd = second.annotations[0].parts[0];
  EXPECT_EQ(cd.annotation_index, 1u);
  EXPECT_EQ(cd.base_start, 3u);
  EXPECT_EQ(cd.base_end, 5u);
  EXPECT_EQ(cd.box.width, 2 * kLetter);
  EXPECT_EQ(cd.box.x, second.annotations[0].box.x);
}

TEST(LayoutRubyNested, ARubyInsideARubysBaseStandsBetweenIt) {
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 3);
  auto lay = [&](size_t outer_first) {
    GLAYINLINE_Annotation outer = ruby_over(one, 0, 3, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    GLAYINLINE_Annotation left = ruby_over(one, 0, 1, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    GLAYINLINE_Annotation right = ruby_over(one, 2, 3, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    for (GLAYINLINE_Annotation * r : {&outer, &left, &right}) r->style.size = kSize / 2;
    std::vector<GLAYINLINE_Annotation> all = outer_first ? std::vector<GLAYINLINE_Annotation>{outer, left, right}
        : std::vector<GLAYINLINE_Annotation>{left, right, outer};
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = all.data();
    o.annotation_count = all.size();
    Para para("XXX", {one}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    std::vector<GLAYINLINE_Rect> boxes(3);
    const GLAYINLINE_Line & l = para.layout.lines[0];
    EXPECT_EQ(l.annotation_count, 3u);
    for (size_t i = 0; i < l.annotation_count && i < 3; i++) boxes[i] = l.annotations[i].box;
    const size_t o_at = outer_first ? 0 : 2, a = outer_first ? 1 : 0;
    /* The inner two stand side by side over the base; the outer one stands on them, one annotation up, not two. */
    EXPECT_EQ(boxes[a].y, boxes[a + 1].y) << outer_first;
    EXPECT_EQ(boxes[o_at].y + boxes[o_at].height, boxes[a].y) << outer_first;
  };
  lay(0);
  lay(1);
  /* Crossing bases are refused. */
  GLAYINLINE_Annotation first = ruby_over(one, 0, 2, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  GLAYINLINE_Annotation crossing = ruby_over(one, 1, 3, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  std::vector<GLAYINLINE_Annotation> bad = {first, crossing};
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = bad.data();
  o.annotation_count = bad.size();
  EXPECT_EQ(Para("XXX", {one}, o).created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutRubyNested, AnEmptyBaseIsAnObjectOfNoAdvance) {
  Font font({'X', 'p'});
  GLAYINLINE_InlineObject nothing{};
  nothing.no_line_height = true;
  std::vector<GLAYINLINE_TextSpan> spans = {plain_span(font, 1), plain_span(font, 3), plain_span(font, 1)};
  spans[1].style.inline_object = &nothing;
  GLAYINLINE_Annotation ruby = ruby_over(spans[0], 1, 4, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("X\xEF\xBF\xBC" "X", spans, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & l = para.layout.lines[0];
  ASSERT_EQ(l.annotation_count, 1u);
  EXPECT_GT(l.annotations[0].box.width, 0);
  EXPECT_EQ(l.extent, 2 * kLetter + l.annotations[0].box.width) << "the empty base takes its annotation's width";
}

TEST(LayoutRubyBaseBox, AnAnnotationsBlockEdgesThickenItsTrack) {
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 2);
  struct Out { double track, gap; };
  auto lay = [&](double over, double under) {
    GLAYINLINE_Annotation ruby = ruby_over(one, 0, 2, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.edge_over = over;
    ruby.edge_under = under;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX", {one}, o);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & l = para.layout.lines[0];
    return Out{l.annotations[0].box.height, l.runs[0].glyphs[0].y - l.annotations[0].runs[0].glyphs[0].pen_y};
  };
  const Out plain = lay(0, 0), padded = lay(100, 40);
  EXPECT_EQ(padded.track, plain.track + 140);
  EXPECT_EQ(padded.gap, plain.gap + 40) << "the under edge stands between the base and the annotation's text";
}

TEST(LayoutRubyBaseBox, AnAnnotationsBlockEdgesPastTheGridAreALimit) {
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 2);

  for (int side = 0; side < 2; side++) {
    GLAYINLINE_Annotation ruby = ruby_over(one, 0, 2, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    (side ? ruby.edge_under : ruby.edge_over) = 1e300;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX", {one}, o);
    EXPECT_EQ(para.created, GLAYINLINE_ERR_LIMIT) << side;
  }
}

TEST(LayoutAnnotation, AnAnnotationOfSizeZeroIsValidAsASpanOfSizeZeroIs) {
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 2);
  auto lay = [&](double size, double letter_spacing) {
    GLAYINLINE_Annotation ruby = ruby_over(one, 0, 2, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = size;
    ruby.style.letter_spacing = letter_spacing;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX", {one}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK) << size;
    if (para.created != GLAYINLINE_OK) return 0.0;
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    return para.layout.lines[0].extent;
  };
  const double base = lay(0, 0);
  EXPECT_GT(base, 0);
  EXPECT_GT(lay(0, 2000), base) << "its letter spacing still takes room, which the base is widened to";

  GLAYINLINE_Annotation ruby = ruby_over(one, 0, 2, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = -1;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para refused("XX", {one}, o);
  EXPECT_EQ(refused.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutRubyBaseBox, AnAnnotationStandsOnItsBaseBoxsMarginBox) {
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 2);
  auto reach = [&](double edge) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(one, 0, 0, 2)};
    boxes[0].edge_over = edge;
    GLAYINLINE_Annotation ruby = ruby_over(one, 0, 2, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.base_box = 1;
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX", {one}, o);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & l = para.layout.lines[0];
    return l.runs[0].glyphs[0].y - (l.annotations[0].box.y + l.annotations[0].box.height);
  };
  EXPECT_EQ(reach(100), reach(0) + 100);
}

TEST(LayoutRubyBaseBox, AnAnnotationStandsAgainstItsBaseBoxAndItsTextMovedTowardIt) {
  // Issue 4987 (c): Y<rb><span style='vertical-align: ...'>XX</span></rb><rt>pp</rt>Y. The base container holds its
  // base's margin box (css-ruby-1 "Block-axis Interlinear Layout"): text in the base moved away from the annotation
  // leaves it against the rb's content area, and text moved toward it takes it along. Without a base box the
  // annotation follows the text either way.
  Font font({'X', 'Y', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 1), two = plain_span(font, 2);
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL}) {
    const bool vertical = mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
    // How far the annotation is toward its over side: up the line, or right across the column.
    auto reach = [&](double value, size_t base_box) {
      std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two, 0, 1, 3), box_of(two, 1, 1, 3)};
      boxes[1].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
      boxes[1].style.baseline_shift_value = value;
      GLAYINLINE_Annotation ruby = ruby_over(two, 1, 3, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
      ruby.style.size = kSize / 2;
      ruby.base_box = base_box;
      GLAYINLINE_ParagraphOptions o = boxed(boxes);
      o.writing_mode = mode;
      o.annotations = &ruby;
      o.annotation_count = 1;
      Para para("YXXY", {one, two, one}, o);
      EXPECT_EQ(para.created, GLAYINLINE_OK);
      EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      const GLAYINLINE_Line & l = para.layout.lines[0];
      EXPECT_EQ(l.annotation_count, 1u);
      const GLAYINLINE_Rect & a = l.annotations[0].box;
      return vertical ? a.x - l.runs[0].glyphs[0].x : l.runs[0].glyphs[0].y - (a.y + a.height);
    };
    const char * what = vertical ? "vertical-rl" : "horizontal-tb";
    const double still = reach(0, 1), shift = kSize * 3 / 4;
    EXPECT_EQ(reach(0, 0), still) << what;
    EXPECT_EQ(reach(-shift, 1), still) << what;
    EXPECT_EQ(reach(shift, 1), still + shift) << what;
    EXPECT_EQ(reach(shift, 0), still + shift) << what;
    EXPECT_EQ(reach(-shift, 0), still - shift) << what;
  }
}

TEST(LayoutRubyBaseBox, ABaseBoxMustBeAGivenBoxOverTheBaseOfARuby) {
  Font font({'X', 'Y', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 1), two = plain_span(font, 2);
  struct Case { size_t base_box, start, end; GLAYINLINE_AnnotationKind kind; bool child; GLAYINLINE_Result result; };
  const Case cases[] = {
      {1, 1, 3, GLAYINLINE_ANNOTATION_RUBY, false, GLAYINLINE_OK},
      {1, 1, 2, GLAYINLINE_ANNOTATION_RUBY, false, GLAYINLINE_OK},       // the box may be wider than the base
      {2, 1, 3, GLAYINLINE_ANNOTATION_RUBY, false, GLAYINLINE_ERR_INVALID},
      {1, 0, 2, GLAYINLINE_ANNOTATION_RUBY, false, GLAYINLINE_ERR_INVALID},
      {1, 2, 4, GLAYINLINE_ANNOTATION_RUBY, false, GLAYINLINE_ERR_INVALID},
      {1, 1, 3, GLAYINLINE_ANNOTATION_EMPHASIS, false, GLAYINLINE_ERR_INVALID},
      {1, 1, 3, GLAYINLINE_ANNOTATION_RUBY, true, GLAYINLINE_ERR_INVALID},
  };
  for (const Case & c : cases) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two, 0, 1, 3)};
    GLAYINLINE_Annotation ruby = ruby_over(two, c.start, c.end, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    GLAYINLINE_Annotation child = ruby_over(two, 0, 1, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    if (c.kind == GLAYINLINE_ANNOTATION_EMPHASIS) {
      ruby.kind = c.kind;
      ruby.text = nullptr;
      ruby.text_length = 0;
      ruby.mark_kind = GLAYINLINE_EMPHASIS_MARK_DOT;
    }
    if (c.child) {
      child.base_box = c.base_box;
      ruby.children = &child;
      ruby.child_count = 1;
    }
    else {
      ruby.base_box = c.base_box;
    }
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("YXXY", {one, two, one}, o);
    EXPECT_EQ(para.created, c.result) << c.base_box << " " << c.start << ".." << c.end << " " << c.kind << c.child;
  }
}

TEST(LayoutRubyBaseBox, AChildsBaseBoxIsOneOfItsParentsBoxes) {
  // A ruby nested in the annotation "XXX", whose base is a box holding lowered text: the child stands on the box.
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 2);
  // The child's baseline less the annotation text's, with the text in the box lowered by @p drop.
  auto between = [&](double drop, size_t base_box) {
    std::vector<GLAYINLINE_InlineBox> inner = {box_of(one, 0, 0, 2), box_of(one, 1, 0, 2)};
    inner[1].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
    inner[1].style.baseline_shift_value = -drop;
    GLAYINLINE_Annotation child = ruby_over(one, 0, 2, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    child.base_box = base_box;
    GLAYINLINE_Annotation ruby = ruby_over(one, 0, 2, "XXX", GLAYINLINE_ANNOTATION_ALIGN_CENTER);   // not its base, so not hidden
    const GLAYINLINE_TextSpan parts[] = {plain_span(font, 2), plain_span(font, 1)};
    ruby.spans = parts;   // the box's edge is a span boundary
    ruby.span_count = 2;
    ruby.boxes = inner.data();
    ruby.box_count = inner.size();
    ruby.children = &child;
    ruby.child_count = 1;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX", {one}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_LineAnnotation & outer = para.layout.lines[0].annotations[0];
    EXPECT_EQ(outer.child_count, 1u);
    return outer.children[0].runs[0].glyphs[0].pen_y - outer.runs[0].glyphs[0].pen_y;
  };
  EXPECT_EQ(between(64, 0), between(0, 0)) << "on the text, it goes down with it";
  EXPECT_EQ(between(64, 1), between(0, 1) - 64) << "on the box, it stays";
}

TEST(LayoutRubyBaseBox, AChildsBaseBoxFollowsItsPieceOfADividedAnnotation) {
  // The base is divided by a forced break, the annotation at its space: the second piece has only the second box.
  Font font({'X', 'p', ' '});
  const GLAYINLINE_TextSpan text = plain_span(font, 5);
  const GLAYINLINE_TextSpan parts[] = {plain_span(font, 4), plain_span(font, 3)};
  const std::vector<GLAYINLINE_InlineBox> inner = {box_of(text, 0, 0, 4), box_of(text, 0, 4, 7)};
  GLAYINLINE_Annotation child = ruby_over(text, 4, 7, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  child.base_box = 2;
  GLAYINLINE_Annotation ruby = ruby_over(text, 0, 5, "XXX XXX", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.spans = parts;
  ruby.span_count = 2;
  ruby.boxes = inner.data();
  ruby.box_count = inner.size();
  ruby.children = &child;
  ruby.child_count = 1;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("XX\nXX", {text}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  ASSERT_EQ(para.layout.lines[1].annotation_count, 1u);
  EXPECT_EQ(para.layout.lines[1].annotations[0].child_count, 1u);
}

// text-box-trim on an inline box: its content area is cut to the text-box-edge metrics, the line unchanged.
TEST(LayoutInlineBox, ContentEdgesTrimTheBoxsContentArea) {
  Font font(latin(), false, 500);   // an OS/2 table: x-height 500, cap height 700
  const GLAYINLINE_TextSpan one = plain_span(font, 2);
  struct Area { double ascent, descent, height; };
  auto lay = [&](GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, GLAYINLINE_Result expected) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(one, 0, 0, 2)};
    boxes[0].content_over = over;
    boxes[0].content_under = under;
    Para para("ab", {one}, boxed(boxes));
    EXPECT_EQ(para.created, expected);
    if (para.created != GLAYINLINE_OK) return Area{};
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_BoxPiece & piece = para.layout.lines[0].boxes[0];
    return Area{piece.ascent, piece.descent, para.layout.lines[0].box.height};
  };
  const Area whole = lay(GLAYINLINE_TEXT_EDGE_AUTO, GLAYINLINE_TEXT_EDGE_AUTO, GLAYINLINE_OK);
  const Area same = lay(GLAYINLINE_TEXT_EDGE_TEXT, GLAYINLINE_TEXT_EDGE_LEADING, GLAYINLINE_OK);
  EXPECT_EQ(same.ascent, whole.ascent);
  EXPECT_EQ(same.descent, whole.descent);
  const Area cut = lay(GLAYINLINE_TEXT_EDGE_CAP, GLAYINLINE_TEXT_EDGE_ALPHABETIC, GLAYINLINE_OK);
  EXPECT_LT(cut.ascent, whole.ascent);
  EXPECT_GT(cut.ascent, 0);
  EXPECT_EQ(cut.descent, 0);
  EXPECT_EQ(cut.height, whole.height);
  const Area ex = lay(GLAYINLINE_TEXT_EDGE_EX, GLAYINLINE_TEXT_EDGE_AUTO, GLAYINLINE_OK);
  EXPECT_LT(ex.ascent, cut.ascent);
  lay(GLAYINLINE_TEXT_EDGE_ALPHABETIC, GLAYINLINE_TEXT_EDGE_AUTO, GLAYINLINE_ERR_INVALID);
  lay(GLAYINLINE_TEXT_EDGE_AUTO, GLAYINLINE_TEXT_EDGE_CAP, GLAYINLINE_ERR_INVALID);
}

// U+2028 is of line breaking class BK: a forced break under every white-space-collapse, with the spaces at it removed
// where spaces collapse, and no East Asian segment break rule applying to it.
TEST(LayoutForcedBreak, ALineSeparatorBreaksUnderEveryWhiteSpaceCollapse) {
  Font font({'A', ' ', 0x4E00, 0x2028});
  for (GLAYINLINE_WhiteSpaceCollapse collapse : {GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE,
           GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD, GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES,
           GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS, GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE}) {
    SCOPED_TRACE(collapse);
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = collapse;
    for (const std::string & text : {std::string("A\xE2\x80\xA8" "A"), std::string("\xE4\xB8\x80\xE2\x80\xA8\xE4\xB8\x80")}) {
      Para para(text, {plain_span(font, text.size())}, o);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      ASSERT_EQ(para.layout.line_count, 2u);
      EXPECT_EQ(para.layout.lines[0].extent, kLetter);
      EXPECT_EQ(para.layout.lines[1].extent, kLetter);
    }
  }
  GLAYINLINE_ParagraphOptions collapsed{};
  collapsed.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  const std::string spaced = "A \xE2\x80\xA8 A";
  Para para(spaced, {plain_span(font, spaced.size())}, collapsed);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].extent, kLetter);
  EXPECT_EQ(para.layout.lines[1].extent, kLetter);
}

// A line separator in an annotation's text breaks no line there, as a segment break does not (css-ruby-1 "Suppress
// line breaks"), under either white-space.
TEST(LayoutForcedBreak, AnAnnotationsTextTakesNoForcedBreak) {
  Font font({'A', 'B', ' ', 0x2028});
  const GLAYINLINE_TextSpan span = plain_span(font, 1);
  for (GLAYINLINE_WhiteSpaceCollapse collapse :
      {GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE, GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE}) {
    SCOPED_TRACE(collapse);
    auto advance = [&](const char * text) {
      GLAYINLINE_Annotation ruby = ruby_over(span, 0, 1, text, GLAYINLINE_ANNOTATION_ALIGN_CENTER);
      GLAYINLINE_ParagraphOptions o{};
      o.white_space_collapse = collapse;
      o.annotations = &ruby;
      o.annotation_count = 1;
      Para para("A", {span}, o);
      EXPECT_EQ(para.created, GLAYINLINE_OK);
      EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      const GLAYINLINE_LineAnnotation & over = para.layout.lines[0].annotations[0];
      int32_t total = 0;
      for (size_t r = 0; r < over.run_count; r++) {
        for (size_t g = 0; g < over.runs[r].glyph_count; g++) {
          EXPECT_EQ(over.runs[r].glyphs[g].y, over.runs[0].glyphs[0].y);
          total += over.runs[r].glyphs[g].advance;
        }
      }
      return total;
    };
    EXPECT_EQ(advance("B\xE2\x80\xA8" "B"), advance("B B")) << "the break became a space";
  }
}

// A base box's piece already reaches out over what the ruby hangs: the column counts the overhang once.
TEST(LayoutRubyBaseBox, AnOverhangingAnnotationsColumnIsTheSameWithABaseBox) {
  Font font({'X', 'Y', 'p'});
  for (GLAYINLINE_AnnotationAlign align : {GLAYINLINE_ANNOTATION_ALIGN_START, GLAYINLINE_ANNOTATION_ALIGN_CENTER}) {
    SCOPED_TRACE(align);
    GLAYINLINE_Rect boxes_off[2]{};
    for (int with_box = 0; with_box < 2; with_box++) {
      SCOPED_TRACE(with_box);
      const GLAYINLINE_TextSpan one = plain_span(font, 1);
      GLAYINLINE_Annotation ruby = ruby_over(one, 1, 2, "pppp", align);
      ruby.style.size = kSize / 2;
      ruby.base_align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
      ruby.base_align_set = true;
      std::vector<GLAYINLINE_InlineBox> boxes;
      GLAYINLINE_ParagraphOptions o{};
      if (with_box) {
        boxes = {box_of(one, 0, 1, 2)};
        o = boxed(boxes);
        ruby.base_box = 1;
      }
      o.annotations = &ruby;
      o.annotation_count = 1;
      Para para("YXY", {one, one, one}, o);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      boxes_off[with_box] = para.layout.lines[0].annotations[0].box;
    }
    EXPECT_EQ(boxes_off[1].x, boxes_off[0].x);
    EXPECT_EQ(boxes_off[1].width, boxes_off[0].width);
  }
}

TEST(LayoutRubyBaseBox, AColumnIsAsWideAsItsBaseBoxsMarginBox) {
  // css-ruby-1 3.1.1: the base box's inline-axis edges are part of the column, so a wider annotation spreads less, and
  // a narrower one is centered on the margin box.
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 2);
  auto lay = [&](const char * text, double start, double end) {
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(one, 0, 0, 2, start, end)};
    GLAYINLINE_Annotation ruby = ruby_over(one, 0, 2, text, GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.base_box = 1;
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX", {one}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    return std::vector<double>{line.extent, line.annotations[0].runs[0].glyphs[0].x, line.runs[0].glyphs[0].x};
  };
  // Narrower: centered over the margin box, which the start edge of 3 letters begins.
  EXPECT_EQ(lay("p", 3 * kLetter, kLetter), (std::vector<double>{6 * kLetter, 2.5 * kLetter, 3 * kLetter}));
  // Wider than the text but not than the box with its edges: the base is not spread.
  EXPECT_EQ(lay("pppp", kLetter, kLetter), (std::vector<double>{4 * kLetter, 0, kLetter}));
  // Wider than the margin box: what is over is shared out inside the edges.
  EXPECT_EQ(lay("pppppp", kLetter, kLetter), (std::vector<double>{6 * kLetter, 0, 2 * kLetter}));
}

TEST(LayoutRubyBaseBox, ABaseAlignedToTheLinesTopIsAlignedWithTheAnnotationOnItsBox) {
  // <rb style='vertical-align: top'><span style='vertical-align: -15px'>XX</span></rb><rt>pp</rt>: the annotation
  // stands on the rb, not on its lowered text, and the rb is aligned to the line's top by all that moves with it, its
  // ruby too, so the line holds the ruby.
  Font font({'X', 'Y', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 1), two = plain_span(font, 2);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two, 0, 1, 3), box_of(two, 1, 1, 3)};
  boxes[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_TOP;
  boxes[1].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
  boxes[1].style.baseline_shift_value = -kSize * 3 / 4;
  GLAYINLINE_Annotation ruby = ruby_over(two, 1, 3, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  ruby.base_box = 1;
  GLAYINLINE_ParagraphOptions o = boxed(boxes);
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("YXXY", {one, two, one}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & l = para.layout.lines[0];
  ASSERT_EQ(l.annotation_count, 1u);
  EXPECT_EQ(l.annotations[0].box.y, l.box.y);
}

TEST(LayoutRubyBaseBox, ALineAlignedBoxMakesTheRoomItsRubyIsPlacedInOnAMetricsStep) {
  // A face of 10 px over and 5 under at 10 px is 5 px over its em box, an odd number: on whole pixels 3 of them come off the
  // top and 2 off the foot. The room a box aligned to the line's top or bottom takes for its ruby is by the same halves as
  // the ruby is placed by, so the ruby ends exactly where the line does; by 2.5 and 2.5 it is half a pixel inside the top
  // and half a pixel past the bottom.
  Font font({'X', 'Y', 'p'}, false, 0, 0, {}, {}, {}, 1000, -500);
  for (const bool under : {false, true}) {
    for (const double step : {0.0, 64.0}) {
      GLAYINLINE_TextSpan one = plain_span(font, 1), two = plain_span(font, 2);
      one.style.metrics_step = two.style.metrics_step = step;
      std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two, 0, 1, 3)};
      boxes[0].style.baseline_shift = under ? GLAYINLINE_BASELINE_SHIFT_BOTTOM : GLAYINLINE_BASELINE_SHIFT_TOP;
      GLAYINLINE_Annotation ruby = ruby_over(two, 1, 3, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
      ruby.position = under ? GLAYINLINE_ANNOTATION_UNDER : GLAYINLINE_ANNOTATION_OVER;
      GLAYINLINE_ParagraphOptions o = boxed(boxes);
      o.annotations = &ruby;
      o.annotation_count = 1;
      o.ruby_em_leading = true;
      Para para("YXXY", {one, two, one}, o);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      const GLAYINLINE_Line & l = para.layout.lines[0];
      ASSERT_EQ(l.annotation_count, 1u);
      const GLAYINLINE_Rect & a = l.annotations[0].box;
      if (under) EXPECT_EQ(a.y + a.height, l.box.y + l.box.height) << step;
      else EXPECT_EQ(a.y, l.box.y) << step;
    }
  }
}

TEST(LayoutRubyBaseBox, AMergedAnnotationStandsAgainstEachSiblingsBaseBox) {
  // ruby-merge over two bases whose text is lowered, only the second sibling given its rb: the one track stands
  // against that rb, where the first sibling alone would leave it on the lowered text.
  Font font({'X', 'Y', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 1), two = plain_span(font, 2);
  auto reach = [&](double value, size_t second_box) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two, 0, 1, 3), box_of(two, 0, 3, 5), box_of(two, 2, 3, 5)};
    for (size_t b : {0, 2}) {
      boxes[b].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
      boxes[b].style.baseline_shift_value = value;
    }
    GLAYINLINE_Annotation ruby[2] = {ruby_over(two, 1, 3, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                     ruby_over(two, 3, 5, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    for (auto & r : ruby) {
      r.style.size = kSize / 2;
      r.merge = true;
    }
    ruby[1].base_box = second_box;
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.annotations = ruby;
    o.annotation_count = 2;
    Para para("YXXXXY", {one, two, two, one}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & l = para.layout.lines[0];
    EXPECT_EQ(l.annotation_count, 1u);
    EXPECT_EQ(l.annotations[0].part_count, 2u);
    const GLAYINLINE_Rect & a = l.annotations[0].box;
    return l.runs[0].glyphs[0].y - (a.y + a.height);
  };
  const double still = reach(0, 0), shift = kSize * 3 / 4;
  EXPECT_EQ(reach(-shift, 0), still - shift);
  EXPECT_EQ(reach(-shift, 2), still);
}

TEST(LayoutRubyTrack, TheAnnotationsOfALevelOfOneRubyShareATrackEachMovedByItsOwnShift) {
  // Issue 4987 (b): <ruby><rb>XX</rb><rt style='vertical-align: S'>pp</rt><rb>XX</rb><rt>pp</rt></ruby>. The
  // annotation container holds its annotations' margin boxes (css-ruby-1 "Block-axis Interlinear Layout"): both rt
  // are in one track as thick as the union of theirs, on one baseline, the first moved off it by its own shift.
  // Rubies apart, or annotations not given their bases' boxes, each keep a track of their own.
  Font font({'X', 'Y', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 1), two = plain_span(font, 2);
  const double s = kSize / 4;
  for (GLAYINLINE_WritingMode mode : {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL}) {
    for (double shift : {s, -s}) {
      for (int apart = 0; apart < 3; apart++) {   // one ruby; two rubies; no base boxes
        const bool vertical = mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
        std::vector<GLAYINLINE_InlineBox> boxes = {box_of(two, 0, 1, 5), box_of(two, 1, 1, 3), box_of(two, 1, 3, 5)};
        if (apart == 1) {
          boxes = {box_of(two, 0, 1, 3), box_of(two, 1, 1, 3), box_of(two, 0, 3, 5), box_of(two, 3, 3, 5)};
        }
        GLAYINLINE_Annotation ruby[2] = {ruby_over(two, 1, 3, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                         ruby_over(two, 3, 5, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
        for (auto & r : ruby) r.style.size = kSize / 2;
        ruby[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
        ruby[0].style.baseline_shift_value = shift;
        ruby[0].base_box = apart == 2 ? 0 : 2;
        ruby[1].base_box = apart == 2 ? 0 : apart == 1 ? 4 : 3;
        GLAYINLINE_ParagraphOptions o = boxed(boxes);
        o.writing_mode = mode;
        o.annotations = ruby;
        o.annotation_count = 2;
        Para para("YXXXXY", {one, two, two, one}, o);
        ASSERT_EQ(para.created, GLAYINLINE_OK);
        ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
        const GLAYINLINE_Line & l = para.layout.lines[0];
        ASSERT_EQ(l.annotation_count, 2u);
        const GLAYINLINE_LineAnnotation & a = l.annotations[0], & b = l.annotations[1];
        const std::string what = std::to_string(mode) + " " + std::to_string(shift) + " " + std::to_string(apart);
        // Across the line: the box's near and far sides, and where each annotation's glyphs are.
        const double a_lo = vertical ? a.box.x : a.box.y, a_size = vertical ? a.box.width : a.box.height;
        const double b_lo = vertical ? b.box.x : b.box.y, b_size = vertical ? b.box.width : b.box.height;
        const double a_at = vertical ? a.runs[0].glyphs[0].x : a.runs[0].glyphs[0].y;
        const double b_at = vertical ? b.runs[0].glyphs[0].x : b.runs[0].glyphs[0].y;
        const double toward = vertical ? shift : -shift;   // where the shift moves glyphs: right, or up
        if (!apart) {
          EXPECT_EQ(a_lo, b_lo) << what;
          EXPECT_EQ(a_size, b_size) << what;
          EXPECT_EQ(a_at - b_at, toward) << what;
          EXPECT_EQ(b_size, kSize / 2 + s) << what;
        }
        else {
          EXPECT_NE(a_size, b_size) << what;
          EXPECT_EQ(b_size, kSize / 2) << what;
        }
      }
    }
  }
}

TEST(LayoutRange, AMergedAnnotationsPartsMoveWithItBeyondTheRange) {
  // A width beyond the grid's range lays the paragraph out at the range's end and moves each line by what the real
  // width adds: the parts of a merged annotation go with its box.
  Font font(latin());
  const GLAYINLINE_TextSpan span = plain_span(font, 4);
  GLAYINLINE_Annotation ruby[2] = {ruby_over(span, 0, 2, "ab", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                   ruby_over(span, 2, 4, "cd", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
  for (auto & r : ruby) r.merge = true;
  GLAYINLINE_ParagraphOptions o{};
  o.align = GLAYINLINE_ALIGN_END;
  o.annotations = ruby;
  o.annotation_count = 2;
  Para para("ABCD", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(1e12), GLAYINLINE_OK);
  const GLAYINLINE_LineAnnotation & a = para.layout.lines[0].annotations[0];
  ASSERT_EQ(a.part_count, 2u);
  EXPECT_GT(a.box.x, 1e11);
  EXPECT_EQ(a.parts[0].box.x, a.box.x);
  EXPECT_EQ(a.parts[1].box.x + a.parts[1].box.width, a.box.x + a.box.width);
}

TEST(LayoutRubyTrack, ALevelIsOneRowPastTheTallestBaseAndWhatIsNestedInAny) {
  // css-ruby-1 "Block-axis Interlinear Layout": one annotation container per level, stacked from the base container.
  // Chromium 156 and Firefox 158 put a level in one row where one base's content is taller than the others', and
  // Firefox does where a ruby is nested in one base.
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan small = plain_span(font, 1);
  GLAYINLINE_TextSpan big = small;
  big.style.size = 2 * kSize;
  struct Laid {
    double first, second, height, top;
  };
  // what: 0 the first base is taller, 1 and has no annotation of its own, 2 a ruby is nested in the first base
  auto lay = [&](int what, bool make_tall, GLAYINLINE_AnnotationPosition side) {
    const bool nested = what == 2;
    // The ruby, its first base, a ruby in that base and its base, and the second base.
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(small, 0, 0, 2), box_of(small, 1, 0, 1),
        box_of(small, 2, 0, 1), box_of(small, 3, 0, 1), box_of(small, 1, 1, 2)};
    std::vector<GLAYINLINE_Annotation> ruby = {ruby_over(small, 0, 1, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                               ruby_over(small, 1, 2, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    ruby[0].base_box = 2;
    ruby[1].base_box = 5;
    if (nested) {
      // Listed as met: before the annotations of the ruby it is in.
      ruby.insert(ruby.begin(), ruby_over(small, 0, 1, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER));
      ruby[0].base_box = 4;
    }
    for (auto & r : ruby) {
      r.style.size = kSize / 2;
      r.position = side;
    }
    if (what == 1) ruby.erase(ruby.begin());
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.annotations = ruby.data();
    o.annotation_count = ruby.size();
    const GLAYINLINE_TextSpan first = make_tall && !nested ? big : small;
    Para para("XX", std::vector<GLAYINLINE_TextSpan>{first, small}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_Line & l = para.layout.lines[0];
    Laid laid{-1, -1, l.box.height, l.box.y};
    for (size_t i = 0; i < l.annotation_count; i++) {
      // Each from the line's baseline.
      const double y = l.annotations[i].box.y - l.baseline;
      const size_t first = nested ? 1 : 0;
      if (what != 1 && l.annotations[i].annotation_index == first) laid.first = y;
      if (l.annotations[i].annotation_index == (what == 1 ? 0u : first + 1)) laid.second = y;
    }
    return laid;
  };
  for (GLAYINLINE_AnnotationPosition side : {GLAYINLINE_ANNOTATION_OVER, GLAYINLINE_ANNOTATION_UNDER}) {
    const bool over = side == GLAYINLINE_ANNOTATION_OVER;
    const Laid flat = lay(0, false, side), tall = lay(0, true, side);
    EXPECT_EQ(flat.first, flat.second) << side;
    EXPECT_EQ(tall.first, tall.second) << side;
    if (over) EXPECT_LT(tall.second, flat.second);
    else EXPECT_GT(tall.second, flat.second);
    const Laid bare = lay(1, true, side);
    EXPECT_EQ(bare.second, tall.second) << side;
    // The line holds the raised annotation: as tall as with the tall base's own.
    EXPECT_EQ(bare.height, tall.height) << side;
    const Laid nest = lay(2, false, side);
    EXPECT_EQ(nest.first, nest.second) << side;
    if (over) EXPECT_LT(nest.second, flat.second);
    else EXPECT_GT(nest.second, flat.second);
  }
}

TEST(LayoutRubyTrack, ARowRaisedByABareBaseIsHeldInABoxAlignedToTheLinesTop) {
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan small = plain_span(font, 1);
  GLAYINLINE_TextSpan big = small;
  big.style.size = 2 * kSize;
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(small, 0, 0, 2), box_of(small, 1, 0, 2), box_of(small, 2, 0, 1),
      box_of(small, 2, 1, 2)};  // an aligned box, the ruby in it, and its two bases
  boxes[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_TOP;
  GLAYINLINE_Annotation ruby = ruby_over(small, 1, 2, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  ruby.base_box = 4;
  GLAYINLINE_ParagraphOptions o = boxed(boxes);
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("XX", std::vector<GLAYINLINE_TextSpan>{big, small}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  GLAYINLINE_Result laid = para.lay(GLAYINLINE_UNBOUNDED);
  ASSERT_EQ(laid, GLAYINLINE_OK);
  const GLAYINLINE_Line & l = para.layout.lines[0];
  ASSERT_EQ(l.annotation_count, 1u);
  EXPECT_GE(l.annotations[0].box.y, l.box.y);
}

TEST(LayoutRubyTrack, EachLineOfARubyBrokenAcrossLinesHasATrackOfItsOwn) {
  // <ruby><rb>XX </rb><rt>tall</rt><rb>XX</rb><rt>short</rt></ruby>, broken between the bases: each line holds its
  // own annotation containers (css-ruby-1 "Block-axis Interlinear Layout"), so the tall annotation on the first line
  // neither thickens the second line's track nor grows its line.
  Font font({'X', 'p', ' '});
  const GLAYINLINE_TextSpan three = plain_span(font, 3), two = plain_span(font, 2);
  auto lay = [&](double first_size) {
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(three, 0, 0, 5), box_of(three, 1, 0, 3), box_of(two, 1, 3, 5)};
    GLAYINLINE_Annotation ruby[2] = {ruby_over(three, 0, 3, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                     ruby_over(two, 3, 5, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    ruby[0].style.size = first_size;
    ruby[1].style.size = kSize / 2;
    ruby[0].base_box = 2;
    ruby[1].base_box = 3;
    GLAYINLINE_ParagraphOptions o = boxed(boxes);
    o.annotations = ruby;
    o.annotation_count = 2;
    auto para = std::make_unique<Para>("XX XX", std::vector<GLAYINLINE_TextSpan>{three, two}, o);
    EXPECT_EQ(para->created, GLAYINLINE_OK);
    EXPECT_EQ(para->lay(2.5 * kLetter), GLAYINLINE_OK);
    EXPECT_EQ(para->layout.line_count, 2u);
    return para;
  };
  const auto tall = lay(kSize), short_ = lay(kSize / 2);
  const GLAYINLINE_Line & first = tall->layout.lines[0], & second = tall->layout.lines[1];
  ASSERT_EQ(first.annotation_count, 1u);
  ASSERT_EQ(second.annotation_count, 1u);
  EXPECT_EQ(first.annotations[0].box.height, kSize);
  EXPECT_EQ(second.annotations[0].box.height, kSize / 2);
  EXPECT_EQ(second.box.height, short_->layout.lines[1].box.height);
  EXPECT_GT(first.box.height, short_->layout.lines[0].box.height);
}

TEST(LayoutAnnotation, AMergedNestedAnnotationKeepsItsPartsInEachPieceOfItsBrokenParent) {
  // "AB CD" under "ab cd", broken at the space, with ruby over the annotation's "a" and "b" merged and over "c" and
  // "d" merged: each piece of the annotation is laid out again, and the merged ruby in it still says which sibling's
  // text is where, under the caller's indices.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  std::vector<GLAYINLINE_Annotation> nested = merged_ruby(faces, {{0, 1}, {1, 2}, {3, 4}, {4, 5}},
      {"w", "x", "y", "z"}, true);
  for (auto & n : nested) n.style.size = kSize / 4;
  std::vector<GLAYINLINE_Annotation> outer = merged_ruby(faces, {{0, 5}}, {"ab cd"}, false);
  outer[0].style.size = kSize / 2;
  outer[0].children = nested.data();
  outer[0].child_count = nested.size();
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = outer.data();
  o.annotation_count = 1;
  Para para("AB CD", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  for (size_t li = 0; li < 2; li++) {
    const GLAYINLINE_Line & line = para.layout.lines[li];
    ASSERT_EQ(line.annotation_count, 1u) << li;
    const GLAYINLINE_LineAnnotation & piece = line.annotations[0];
    ASSERT_EQ(piece.child_count, 1u) << li;
    const GLAYINLINE_LineAnnotation & merged = piece.children[0];
    ASSERT_EQ(merged.part_count, 2u) << li;
    EXPECT_EQ(merged.parts[0].annotation_index, 2 * li) << li;
    EXPECT_EQ(merged.parts[1].annotation_index, 2 * li + 1) << li;
    EXPECT_EQ(merged.parts[0].box.x, merged.box.x) << li;
    EXPECT_EQ(merged.parts[1].box.x + merged.parts[1].box.width, merged.box.x + merged.box.width) << li;
  }
}

TEST(LayoutRubyContent, AnAnnotationHoldsItsOwnSpansObjectsAndBoxes) {
  // <ruby>AB<rt><span class=box><small>a</small>b</span><img></rt></ruby>: the annotation's text is in its spans'
  // sizes and holds an inline object, and its box has edges and a piece on the line, where its glyphs are.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const GLAYINLINE_TextSpan base = plain_span(font, 2);
  GLAYINLINE_InlineObject object{};
  object.advance = 900;
  object.ascent = 640;
  object.descent = 128;
  int identity = 0;
  object.user = &identity;
  GLAYINLINE_TextSpan spans[3]{};
  for (auto & s : spans) {
    s.style.faces = faces;
    s.style.face_count = 1;
    s.style.size = kSize;
  }
  spans[0].length = 1;
  spans[0].style.size = kSize / 2;
  spans[1].length = 1;
  spans[2].length = 3;
  spans[2].style.inline_object = &object;
  GLAYINLINE_InlineBox box = box_of(spans[1], 0, 0, 2, 64, 64);
  GLAYINLINE_Annotation ruby = ruby_over(base, 0, 2, "ab\xEF\xBF\xBC", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  ruby.spans = spans;
  ruby.span_count = 3;
  ruby.boxes = &box;
  ruby.box_count = 1;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("AB", {base}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
  const GLAYINLINE_LineAnnotation & a = para.layout.lines[0].annotations[0];
  ASSERT_EQ(a.run_count, 3u);
  EXPECT_EQ(a.runs[0].size, kSize / 2);
  EXPECT_EQ(a.runs[1].size, kSize);
  EXPECT_EQ(a.runs[2].object, &identity);
  EXPECT_EQ(a.box.width, kLetter / 2 + kLetter + 2 * 64 + 900);
  EXPECT_GE(a.box.height, 640 + 128);
  ASSERT_EQ(a.box_count, 1u);
  const GLAYINLINE_BoxPiece & piece = a.boxes[0];
  EXPECT_EQ(piece.box, 0u);
  EXPECT_TRUE(piece.start_edge);
  EXPECT_TRUE(piece.end_edge);
  EXPECT_EQ(piece.pos, a.box.x);
  EXPECT_EQ(piece.size, kLetter / 2 + kLetter + 2 * 64);
  EXPECT_EQ(piece.baseline, a.runs[0].glyphs[0].y);
  EXPECT_EQ(a.runs[0].glyphs[0].pen_x, a.box.x + 64);
}

TEST(LayoutRubyContent, ABoxInAnAnnotationBrokenAcrossLinesHasNoEdgeAtTheBreakAndKeepsItsIndex) {
  // "AB CD" under "ab cd", broken at the space, with boxes over the annotation's "a" and "b c": the first is all on
  // the first line; the second's piece there has only its start edge and its piece on the second line only its end,
  // and each names its box by its index among the annotation's, whatever else the line has.
  Font font(latin());
  const GLAYINLINE_TextSpan span = plain_span(font, 5);
  GLAYINLINE_InlineBox boxes[2] = {box_of(span, 0, 0, 1, 32, 32), box_of(span, 0, 1, 4, 32, 32)};
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 5, "ab cd", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  GLAYINLINE_TextSpan spans[3] = {span, span, span};   // a box is over whole spans
  for (auto & s : spans) s.style.size = kSize / 2;
  spans[0].length = 1;
  spans[1].length = 3;
  spans[2].length = 1;
  ruby.spans = spans;
  ruby.span_count = 3;
  ruby.boxes = boxes;
  ruby.box_count = 2;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("AB CD", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_LineAnnotation & first = para.layout.lines[0].annotations[0];
  const GLAYINLINE_LineAnnotation & second = para.layout.lines[1].annotations[0];
  ASSERT_EQ(first.box_count, 2u);
  EXPECT_EQ(first.boxes[0].box, 0u);
  EXPECT_TRUE(first.boxes[0].start_edge && first.boxes[0].end_edge);
  EXPECT_EQ(first.boxes[1].box, 1u);
  EXPECT_TRUE(first.boxes[1].start_edge);
  EXPECT_FALSE(first.boxes[1].end_edge);
  ASSERT_EQ(second.box_count, 1u);
  EXPECT_EQ(second.boxes[0].box, 1u);
  EXPECT_FALSE(second.boxes[0].start_edge);
  EXPECT_TRUE(second.boxes[0].end_edge);
  EXPECT_EQ(second.boxes[0].pos, second.box.x);
}

TEST(LayoutRubyContent, ANestedAnnotationsBoxesKeepTheirIndicesInEachPieceOfItsBrokenParent) {
  // As above one level down: "ab cd" over "AB CD" and "xy zw" over all of "ab cd", with boxes over its "x" and "z".
  // Broken at the space, the nested annotation's piece on the second line has only the box over "z", by its index.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const GLAYINLINE_TextSpan span = plain_span(font, 5);
  std::vector<GLAYINLINE_Annotation> nested = merged_ruby(faces, {{0, 5}}, {"xy zw"}, false);
  nested[0].style.size = kSize / 4;
  GLAYINLINE_TextSpan small = span;
  small.style.size = kSize / 4;
  GLAYINLINE_InlineBox boxes[2] = {box_of(small, 0, 0, 1, 16, 16), box_of(small, 0, 3, 4, 16, 16)};
  nested[0].boxes = boxes;
  nested[0].box_count = 2;
  GLAYINLINE_TextSpan spans[4] = {small, small, small, small};   // a box is over whole spans
  spans[0].length = 1;
  spans[1].length = 2;
  spans[2].length = 1;
  spans[3].length = 1;
  nested[0].spans = spans;
  nested[0].span_count = 4;
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 5, "ab cd", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  ruby.style.size = kSize / 2;
  ruby.children = nested.data();
  ruby.child_count = 1;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para para("AB CD", {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  for (size_t li = 0; li < 2; li++) {
    const GLAYINLINE_LineAnnotation & piece = para.layout.lines[li].annotations[0];
    ASSERT_EQ(piece.child_count, 1u) << li;
    ASSERT_EQ(piece.children[0].box_count, 1u) << li;
    EXPECT_EQ(piece.children[0].boxes[0].box, li) << li;
    EXPECT_TRUE(piece.children[0].boxes[0].start_edge && piece.children[0].boxes[0].end_edge) << li;
  }
}

TEST(LayoutRubyContent, AnAnnotationsOwnContentMustCoverItsTextAndIsRubysAlone) {
  // Merged siblings may each have content of their own (MergedSiblingsKeepTheirSpansAndBoxesUnderTheirOwnIndices).
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const GLAYINLINE_TextSpan base = plain_span(font, 4);
  GLAYINLINE_TextSpan spans[2]{};
  for (auto & s : spans) {
    s.style.faces = faces;
    s.style.face_count = 1;
    s.style.size = kSize / 2;
    s.length = 1;
  }
  enum Wrong { NONE, SHORT, LONG, MERGED, EMPHASIS };
  for (Wrong wrong : {NONE, SHORT, LONG, MERGED, EMPHASIS}) {
    GLAYINLINE_Annotation ruby[2] = {ruby_over(base, 0, 2, "ab", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                     ruby_over(base, 2, 4, "cd", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    ruby[0].spans = spans;
    ruby[0].span_count = wrong == SHORT ? 1 : 2;
    if (wrong == LONG) ruby[0].text_length = 1, ruby[0].base_end = 2;
    if (wrong == MERGED) ruby[0].merge = ruby[1].merge = true;
    if (wrong == EMPHASIS) {
      ruby[0].kind = GLAYINLINE_ANNOTATION_EMPHASIS;
      ruby[0].mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
    }
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = ruby;
    o.annotation_count = 2;
    Para para("ABCD", {base}, o);
    EXPECT_EQ(para.created, wrong == NONE || wrong == MERGED ? GLAYINLINE_OK : GLAYINLINE_ERR_INVALID) << wrong;
  }
}

TEST(LayoutRubyContent, MergedSiblingsKeepTheirSpansAndBoxesUnderTheirOwnIndices) {
  // ruby-merge: merge over "AB" and " CD", one with a box over its "x", the other with spans and two boxes: the merged
  // annotation's pieces are its parts', each naming a box among its own sibling's.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const GLAYINLINE_TextSpan one = plain_span(font, 1);
  for (bool merge : {true, false}) {
    std::vector<GLAYINLINE_Annotation> ruby = merged_ruby(faces, {{0, 2}, {2, 5}}, {"x", "yz"}, merge);
    GLAYINLINE_InlineBox first[1] = {box_of(one, 0, 0, 1, 32, 0)};
    GLAYINLINE_InlineBox second[2] = {box_of(one, 0, 0, 1), box_of(one, 0, 1, 2, 0, 32)};
    GLAYINLINE_TextSpan spans[2] = {one, one};
    ruby[0].boxes = first;
    ruby[0].box_count = 1;
    ruby[1].spans = spans;
    ruby[1].span_count = 2;
    ruby[1].boxes = second;
    ruby[1].box_count = 2;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = ruby.data();
    o.annotation_count = ruby.size();
    Para para("AB CD", {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << merge;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << merge;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    if (!merge) {
      ASSERT_EQ(line.annotation_count, 2u);
      ASSERT_EQ(line.annotations[0].box_count, 1u);
      ASSERT_EQ(line.annotations[1].box_count, 2u);
      EXPECT_EQ(line.annotations[1].boxes[1].box, 1u);
      continue;
    }
    ASSERT_EQ(line.annotation_count, 1u);
    const GLAYINLINE_LineAnnotation & a = line.annotations[0];
    EXPECT_EQ(a.box.width, 3 * kLetter + 64) << "the boxes' edges are in its width";
    ASSERT_EQ(a.part_count, 2u);
    ASSERT_EQ(a.box_count, 3u);
    EXPECT_EQ(a.parts[0].box_first, 0u);
    EXPECT_EQ(a.parts[0].box_count, 1u);
    EXPECT_EQ(a.parts[1].box_first, 1u);
    EXPECT_EQ(a.parts[1].box_count, 2u);
    EXPECT_EQ(a.boxes[0].box, 0u);
    EXPECT_EQ(a.boxes[1].box, 0u) << "the second sibling's first box";
    EXPECT_EQ(a.boxes[2].box, 1u);
    EXPECT_TRUE(a.boxes[0].start_edge);
    EXPECT_TRUE(a.boxes[2].end_edge);
    EXPECT_LT(a.boxes[0].pos, a.boxes[1].pos);
    EXPECT_LT(a.boxes[1].pos, a.boxes[2].pos);
  }
}

TEST(LayoutRubyContent, MergeAutoMeasuresAnAnnotationWithItsBoxesAndFallsBackKeepingThem) {
  // ruby-merge: auto over "AB" and "CD", annotations "xy" and "zw" as wide as their bases: separate, each with its box.
  // Edges on the second's box make it wider than its base, so they are merged, and keep their boxes in their parts.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const GLAYINLINE_TextSpan two = plain_span(font, 2);
  for (double edge : {0.0, 32.0}) {
    std::vector<GLAYINLINE_Annotation> ruby = merged_ruby(faces, {{0, 2}, {2, 4}}, {"xy", "zw"}, false);
    GLAYINLINE_InlineBox first[1] = {box_of(two, 0, 0, 2)};
    GLAYINLINE_InlineBox second[1] = {box_of(two, 0, 0, 2, edge, edge)};
    ruby[0].boxes = first;
    ruby[0].box_count = 1;
    ruby[1].boxes = second;
    ruby[1].box_count = 1;
    for (auto & r : ruby) r.merge_auto = true;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = ruby.data();
    o.annotation_count = ruby.size();
    Para para("ABCD", {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << edge;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << edge;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    if (edge == 0) {
      ASSERT_EQ(line.annotation_count, 2u);
      for (size_t i = 0; i < 2; i++) {
        ASSERT_EQ(line.annotations[i].box_count, 1u) << i;
        EXPECT_EQ(line.annotations[i].boxes[0].box, 0u) << i;
        EXPECT_EQ(line.annotations[i].annotation_index, i);
      }
      continue;
    }
    ASSERT_EQ(line.annotation_count, 1u) << "wider than its base with its box's edges";
    const GLAYINLINE_LineAnnotation & a = line.annotations[0];
    ASSERT_EQ(a.part_count, 2u);
    ASSERT_EQ(a.box_count, 2u);
    EXPECT_EQ(a.parts[1].box_first, 1u);
    EXPECT_EQ(a.parts[1].box_count, 1u);
    EXPECT_EQ(a.boxes[1].box, 0u);
  }
}

TEST(LayoutRubyContent, AMergedNestedAnnotationsBoxesStayItsSiblingsInEachPieceOfItsBrokenParent) {
  // As AMergedNestedAnnotationKeepsItsPartsInEachPieceOfItsBrokenParent, each nested sibling with a box over its
  // text: in each piece the merged ruby's pieces are its parts', each its sibling's box 0.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  const GLAYINLINE_TextSpan one = plain_span(font, 1, kSize / 4);
  std::vector<GLAYINLINE_Annotation> nested = merged_ruby(faces, {{0, 1}, {1, 2}, {3, 4}, {4, 5}},
      {"w", "x", "y", "z"}, true);
  GLAYINLINE_InlineBox boxes[4] = {box_of(one, 0, 0, 1), box_of(one, 0, 0, 1), box_of(one, 0, 0, 1),
      box_of(one, 0, 0, 1)};
  for (size_t i = 0; i < 4; i++) {
    nested[i].style.size = kSize / 4;
    nested[i].boxes = &boxes[i];
    nested[i].box_count = 1;
  }
  std::vector<GLAYINLINE_Annotation> outer = merged_ruby(faces, {{0, 5}}, {"ab cd"}, false);
  outer[0].style.size = kSize / 2;
  outer[0].children = nested.data();
  outer[0].child_count = nested.size();
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = outer.data();
  o.annotation_count = 1;
  Para para("AB CD", {font.face}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(3 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  for (size_t li = 0; li < 2; li++) {
    const GLAYINLINE_LineAnnotation & piece = para.layout.lines[li].annotations[0];
    ASSERT_EQ(piece.child_count, 1u) << li;
    const GLAYINLINE_LineAnnotation & merged = piece.children[0];
    ASSERT_EQ(merged.part_count, 2u) << li;
    ASSERT_EQ(merged.box_count, 2u) << li;
    for (size_t k = 0; k < 2; k++) {
      EXPECT_EQ(merged.parts[k].annotation_index, 2 * li + k) << li;
      EXPECT_EQ(merged.parts[k].box_first, k) << li;
      EXPECT_EQ(merged.parts[k].box_count, 1u) << li;
      EXPECT_EQ(merged.boxes[k].box, 0u) << li << " " << k;
    }
  }
}

TEST(LayoutRubyBreak, AnAnnotationThatDoesNotWrapIsNotDividedWhereItsBaseIs) {
  // Layout's case (3.9e1): <ruby>XX<br>YY<rt style="white-space: nowrap">pp pp</rt></ruby>. Wrapping, the annotation is
  // divided at its space, a piece over each piece of the base; not wrapping, it has no soft wrap opportunity and stays
  // whole on the first.
  Font font({'X', 'Y', 'p', ' '});
  const GLAYINLINE_TextSpan span = plain_span(font, 5);
  for (bool no_wrap : {false, true}) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 5, "pp pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.has_white_space = true;
    ruby.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    ruby.no_wrap = no_wrap;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("XX\nYY", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << no_wrap;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << no_wrap;
    ASSERT_EQ(para.layout.line_count, 2u);
    ASSERT_EQ(para.layout.lines[0].annotation_count, 1u) << no_wrap;
    EXPECT_EQ(annotation_glyphs(para.layout.lines[0].annotations[0]), no_wrap ? 5u : 3u);
    EXPECT_EQ(para.layout.lines[1].annotation_count, no_wrap ? 0u : 1u);
  }
}

TEST(LayoutRubyContent, AnAnnotationsWhiteSpaceIsCollapsedAsItsOwnSays) {
  // "a  b" over "XXXX" in half-size text: collapsed, one space (a half letter wide at that size, a quarter of the
  // text's); preserved, both. The annotation's own white-space-collapse decides, whichever the paragraph's.
  Font font({'X', 'a', 'b', ' '});
  const GLAYINLINE_TextSpan span = plain_span(font, 4);
  struct Case {
    GLAYINLINE_WhiteSpaceCollapse block;
    bool own;
    GLAYINLINE_WhiteSpaceCollapse annotation;
    double width;   // in letters of the text
  } cases[] = {
      {GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE, false, GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE, 1.25},
      {GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE, false, GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE, 1.5},
      {GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE, true, GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE, 1.5},
      {GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE, true, GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE, 1.25},
  };
  for (const Case & c : cases) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 4, "a  b", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.has_white_space = c.own;
    ruby.white_space_collapse = c.annotation;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    o.white_space_collapse = c.block;
    Para para("XXXX", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
    EXPECT_EQ(para.layout.lines[0].annotations[0].box.width, c.width * kLetter)
        << c.block << " " << c.own << " " << c.annotation;
  }
  GLAYINLINE_Annotation bad = ruby_over(span, 0, 4, "a  b", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  bad.has_white_space = true;
  bad.white_space_collapse = (GLAYINLINE_WhiteSpaceCollapse)99;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = &bad;
  o.annotation_count = 1;
  Para para("XXXX", {span}, o);
  EXPECT_EQ(para.created, GLAYINLINE_ERR_INVALID);
  bad.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;   // an emphasis mark has no text of its own
  bad.kind = GLAYINLINE_ANNOTATION_EMPHASIS;
  bad.mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
  bad.text = "*";
  bad.text_length = 1;
  Para emphasis("XXXX", {span}, o);
  EXPECT_EQ(emphasis.created, GLAYINLINE_ERR_INVALID);
  bad.has_white_space = false;
  Para control("XXXX", {span}, o);
  EXPECT_EQ(control.created, GLAYINLINE_OK);
}

TEST(LayoutClamp, AClampWithNoMarkRebalancesTheLinesItKeeps) {
  // css-overflow-4: under a line clamp the lines are broken stably, cut, and with text-wrap-style: balance what is kept
  // is rebalanced, with or without a mark. Eight one-letter words and a seven-letter one, seven letters wide: stably
  // five words, three, and the long one; the clamp keeps two lines, which balance as four and four.
  Font font(latin());
  const char * text = "A A A A A A A A XXXXXXX";
  const GLAYINLINE_TextSpan span = plain_span(font, strlen(text));
  struct Case { GLAYINLINE_TextWrapStyle style; size_t clamp; size_t second, third; } cases[] = {
      {GLAYINLINE_TEXT_WRAP_BALANCE, 16, 8, 16},
      {GLAYINLINE_TEXT_WRAP_STABLE, 16, 10, 16},   // stable: the clamp changes nothing
      {GLAYINLINE_TEXT_WRAP_BALANCE, 0, 8, 16},    // no clamp: the whole text balances, the same here
  };
  for (const Case & c : cases) {
    GLAYINLINE_ParagraphOptions o{};
    o.text_wrap_style = c.style;
    o.clamp_end = c.clamp;
    Para para(text, {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(7 * kLetter), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 3u) << c.style << " " << c.clamp;
    EXPECT_EQ(para.layout.lines[1].start, c.second) << c.style << " " << c.clamp;
    EXPECT_EQ(para.layout.lines[2].start, c.third) << c.style << " " << c.clamp;
  }
  // The same in line boxes and in a flow, whose optimizers rebalance on their own.
  for (const Case & c : cases) {
    GLAYINLINE_ParagraphOptions o{};
    o.text_wrap_style = c.style;
    o.clamp_end = c.clamp;
    Para para(text, {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    Room room;
    room.answer = [](double, double, double *) { return std::vector<GLAYINLINE_Segment>{{0, 7 * kLetter}}; };
    GLAYINLINE_FlowOptions boxes = flow_of(room);
    FlowBands context;
    context.offset = false;
    context.width = 7 * kLetter;
    GLAYINLINE_LineConstraint constraint{&context, flow_band};
    for (bool flow : {false, true}) {
      GLAYINLINE_Layout l{};
      ASSERT_EQ(flow ? glayinline_paragraph_layout_flow(para.p, &constraint, &l, nullptr)
                     : glayinline_paragraph_layout_boxes(para.p, &boxes, &l, nullptr), GLAYINLINE_OK);
      ASSERT_EQ(l.line_count, 3u) << flow << " " << c.style << " " << c.clamp;
      EXPECT_EQ(l.lines[1].start, c.second) << flow << " " << c.style << " " << c.clamp;
      EXPECT_EQ(l.lines[2].start, c.third) << flow << " " << c.style << " " << c.clamp;
      glayinline_layout_free(&l);
    }
  }
  // The clamp cuts where the caller says, the lines kept balanced within it: kept three words of the five.
  GLAYINLINE_ParagraphOptions o{};
  o.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
  o.clamp_end = 6;
  Para one(text, {span}, o);
  ASSERT_EQ(one.lay(7 * kLetter), GLAYINLINE_OK);
  EXPECT_EQ(one.layout.lines[1].start, 6u);
  // The clamp is the base text's: an annotation's text, shorter than the cut is far, is not clamped by it.
  GLAYINLINE_Annotation ruby = ruby_over(span, 0, 1, "x", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  o.clamp_end = 16;
  o.annotations = &ruby;
  o.annotation_count = 1;
  Para annotated(text, {span}, o);
  EXPECT_EQ(annotated.created, GLAYINLINE_OK);
  o.annotations = nullptr;
  o.annotation_count = 0;
  o.clamp_end = strlen(text) + 1;   // past the text
  Para past(text, {span}, o);
  EXPECT_EQ(past.created, GLAYINLINE_ERR_INVALID);
  const char * cjk = "\xE4\xB8\x80";   // a clamp inside a character
  o.clamp_end = 1;
  Para inside(cjk, {plain_span(font, 3)}, o);
  EXPECT_EQ(inside.created, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutAnnotation, SiblingsWithDifferentWhiteSpaceAreNotMerged) {
  // One merged annotation is set with one white-space: siblings whose own differ cannot be one under ruby-merge.
  Font font(latin());
  const GFNT_Face * faces[] = {font.face};
  for (bool differ : {false, true}) {
    std::vector<GLAYINLINE_Annotation> ruby = merged_ruby(faces, {{0, 2}, {2, 5}}, {"x", "yy"}, true);
    for (auto & r : ruby) r.has_white_space = true;
    ruby[1].no_wrap = differ;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = ruby.data();
    o.annotation_count = ruby.size();
    Para para("AB CD", {font.face}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << differ;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(para.layout.lines[0].annotation_count, differ ? 2u : 1u) << differ;
  }
}

namespace {
/** The clusters of a line's glyphs in the order they are placed along it. */
std::vector<size_t> visual_clusters(const GLAYINLINE_Line & line) {
  std::vector<std::pair<double, size_t>> at;
  for (size_t r = 0; r < line.run_count; r++) {
    for (size_t g = 0; g < line.runs[r].glyph_count; g++) {
      at.push_back({line.runs[r].glyphs[g].x, line.runs[r].glyphs[g].cluster});
    }
  }
  std::sort(at.begin(), at.end());
  std::vector<size_t> out;
  for (const auto & a : at) out.push_back(a.second);
  return out;
}
}  // namespace

TEST(LayoutRubyBidi, EachRubyBaseIsIsolatedSoItsTextStaysTogether) {
  // css-ruby-1 3.5: "Aב" and "גB" are two rubies' bases. Unisolated, the two Hebrew letters would be one right-to-left
  // run, A ג ב B, and the first base would be on both sides of the second's ג; isolated, each base keeps its text
  // together, A ב ג B, and its annotation is centered over it.
  Font font(latin_and_hebrew());
  const char * text = "AבגB";
  const GLAYINLINE_TextSpan span = plain_span(font, strlen(text));
  GLAYINLINE_Annotation ruby[2] = {ruby_over(span, 0, 3, "x", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                   ruby_over(span, 3, 6, "x", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
  for (auto & r : ruby) r.style.size = kSize / 4;
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = ruby;
  o.annotation_count = 2;
  Para para(text, {span}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  EXPECT_EQ(visual_clusters(line), (std::vector<size_t>{0, 1, 3, 5}));
  ASSERT_EQ(line.annotation_count, 2u);
  EXPECT_EQ(line.annotations[0].box.x + line.annotations[0].box.width / 2, kLetter);
  EXPECT_EQ(line.annotations[1].box.x + line.annotations[1].box.width / 2, 3 * kLetter);

  Para plain(text, {span});   // control: with no ruby the text reorders as one paragraph
  ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(visual_clusters(plain.layout.lines[0]), (std::vector<size_t>{0, 3, 1, 5}));
}

TEST(LayoutRubyBidi, TheRubyBoxIsIsolatedAndOrdersItsBasesByItsDirection) {
  // <ruby dir=rtl><rb>A</rb><rt>a</rt><rb>B</rb><rt>b</rt></ruby> in a left-to-right paragraph: the ruby container is
  // isolated in its own direction, whatever its unicode-bidi, and its bases are ordered right to left, B then A, each
  // annotation over its own base.
  Font font(latin());
  const GLAYINLINE_TextSpan span = plain_span(font, 1);   // a box is over whole spans
  for (bool ruby_boxes : {false, true}) {
    GLAYINLINE_InlineBox boxes[3] = {box_of(span, 0, 0, 2), box_of(span, 1, 0, 1), box_of(span, 1, 1, 2)};
    boxes[0].style.direction = GLAYINLINE_SPAN_DIRECTION_RTL;
    GLAYINLINE_Annotation ruby[2] = {ruby_over(span, 0, 1, "a", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
                                     ruby_over(span, 1, 2, "b", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    for (auto & r : ruby) r.style.size = kSize / 4;
    if (ruby_boxes) {
      ruby[0].base_box = 2;
      ruby[1].base_box = 3;
    }
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = ruby;
    o.annotation_count = 2;
    o.boxes = boxes;
    o.box_count = 3;
    Para para("AB", {span, span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << ruby_boxes;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << ruby_boxes;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    // Unnamed as ruby, the box's unicode-bidi: normal opens nothing, and the letters stay in order.
    EXPECT_EQ(visual_clusters(line), ruby_boxes ? (std::vector<size_t>{1, 0}) : (std::vector<size_t>{0, 1}));
    ASSERT_EQ(line.annotation_count, 2u);
    EXPECT_EQ(line.annotations[0].box.x + line.annotations[0].box.width / 2, (ruby_boxes ? 1.5 : 0.5) * kLetter);
  }
}

TEST(LayoutRubyBidi, AnAnnotationTakesItsContainersDirection) {
  // css-ruby-1 3.5: an annotation's text has its container's direction, not the one its own first strong letter would
  // give. "Aב" over Hebrew in a right-to-left paragraph reads right to left: bet left of A. Its own direction, where it
  // has one, wins; in a left-to-right paragraph A comes first.
  Font font(latin_and_hebrew());
  const GLAYINLINE_TextSpan span = plain_span(font, 4);
  for (int arm = 0; arm < 3; arm++) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 4, "A\xD7\x91", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    if (arm == 1) ruby.style.direction = GLAYINLINE_SPAN_DIRECTION_LTR;
    GLAYINLINE_ParagraphOptions o{};
    o.direction = arm == 2 ? GFNT_BIDI_LTR : GFNT_BIDI_RTL;
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("\xD7\x90\xD7\x91", {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << arm;
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK) << arm;
    ASSERT_EQ(para.layout.lines[0].annotation_count, 1u) << arm;
    const GLAYINLINE_LineAnnotation & a = para.layout.lines[0].annotations[0];
    std::vector<uint32_t> order;
    for (size_t r = 0; r < a.run_count; r++) {
      for (size_t g = 0; g < a.runs[r].glyph_count; g++) order.push_back(a.runs[r].glyphs[g].cluster);
    }
    EXPECT_EQ(order, arm == 0 ? (std::vector<uint32_t>{1, 0}) : (std::vector<uint32_t>{0, 1})) << arm;
  }
}

TEST(LayoutRubyAlign, AnAnnotationIsSpreadTheSameWhateverTheBlocksTextJustifyAndNeverSqueezed) {
  // text-justify: no-compress on an annotation is met by never compressing (compression is optional in css-text-4).
  // An annotation is spread at its own text-justify: ruby opportunities, so the block's text-justify, whatever it is,
  // changes nothing; and an annotation wider than its base keeps every letter's whole advance, in a justified line too.
  Font font({0x4E00, 0x4E8C, 0x4E09, 0x56DB, 0x4E94, ' '});
  const GLAYINLINE_TextSpan span = plain_span(font, 12);
  for (GLAYINLINE_Justify justify : {GLAYINLINE_JUSTIFY_AUTO, GLAYINLINE_JUSTIFY_INTER_WORD,
           GLAYINLINE_JUSTIFY_INTER_CHARACTER, GLAYINLINE_JUSTIFY_NONE}) {
    for (GLAYINLINE_AnnotationAlign align : {GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN,
             GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND}) {
      GLAYINLINE_Annotation ruby = ruby_over(span, 0, 12, "一二", align);
      ruby.style.size = kSize / 2;
      GLAYINLINE_ParagraphOptions o{};
      o.justify = justify;
      o.annotations = &ruby;
      o.annotation_count = 1;
      Para para("一二三四", {span}, o);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      const GLAYINLINE_LineAnnotation & a = para.layout.lines[0].annotations[0];
      ASSERT_EQ(a.run_count, 1u);
      ASSERT_EQ(a.runs[0].glyph_count, 2u);
      const bool between = align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN;
      EXPECT_EQ(a.runs[0].glyphs[0].x, (GFNT_F26Dot6)((between ? 0 : 0.75) * kLetter)) << justify << " " << align;
      EXPECT_EQ(a.runs[0].glyphs[1].x, (GFNT_F26Dot6)((between ? 3.5 : 2.75) * kLetter)) << justify << " " << align;
    }
    // Too long: five full-size ideographs over two, in a justified line that is not the last.
    const GLAYINLINE_TextSpan two = plain_span(font, 6);
    GLAYINLINE_Annotation ruby = ruby_over(two, 0, 6, "一二三四五", GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN);
    GLAYINLINE_ParagraphOptions o{};
    o.justify = justify;
    o.align = GLAYINLINE_ALIGN_JUSTIFY;
    o.annotations = &ruby;
    o.annotation_count = 1;
    GLAYINLINE_TextSpan rest = plain_span(font, 17);
    Para para("一二 三四五 四四", {two, rest}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(7 * kLetter), GLAYINLINE_OK);
    ASSERT_GE(para.layout.line_count, 2u);
    EXPECT_EQ(para.layout.lines[0].justified, justify != GLAYINLINE_JUSTIFY_NONE) << justify;
    ASSERT_GE(para.layout.lines[0].annotation_count, 1u);
    const GLAYINLINE_LineAnnotation & a = para.layout.lines[0].annotations[0];
    std::vector<GFNT_F26Dot6> xs;
    for (size_t r = 0; r < a.run_count; r++) {
      for (size_t g = 0; g < a.runs[r].glyph_count; g++) xs.push_back(a.runs[r].pos + a.runs[r].glyphs[g].x - a.runs[0].pos);
    }
    ASSERT_EQ(xs.size(), 5u) << justify;
    for (size_t g = 1; g < xs.size(); g++) EXPECT_GE(xs[g] - xs[g - 1], kLetter) << justify << " " << g;
    EXPECT_GE(a.box.width, 5 * kLetter) << justify;
  }
}

TEST(LayoutBlockEllipsis, AMarkInsideADividedRubyBaseCutsTheAnnotationToTheKeptPart) {
  // Layout's 3.9e2: "aa <ruby>bb<br>cc<rt>r s</rt></ruby> dd ee" clamped at its first line. The line ends at the forced
  // break, which is where the cut goes when the mark fits there (css-overflow-4: the mark follows the line's content),
  // so the mark lands inside the base's range. The base is then the bytes either side of the mark, and its annotation
  // is divided as it is without the mark: the first piece centered over "bb" alone, the rest over "cc" on the next
  // line, which the clamp drops. The forced break still ends the mark's line. A first piece wider than "bb" widens
  // it as without the mark: the mark is not room for it. So too for a base divided at a soft opportunity, where the
  // mark goes in at that opportunity and the space before it hangs after the mark.
  Font font({'a', 'b', 'c', 'd', 'e', 'r', 's', 't', 'u', 'M', ' ', '\n'});
  struct Case { const char * text; double width; const char * annotation; double size; };
  for (const Case & c : {Case{"aa bb\ncc dd ee", 9, "r s", 0.5}, Case{"aa bb\ncc dd ee", 9, "r s t u", 0.5},
           Case{"aa bb\ncc dd ee", 9, "rrr s", 0.5}, Case{"aa bb\ncc dd ee", 9, "rrr s", 1},
           Case{"aa bb\ncc dd ee", 9, "rrrr s", 1}, Case{"aa bb cc dd ee", 6.5, "r s", 0.5},
           Case{"aa bb cc dd ee", 6.5, "r s t u", 0.5}, Case{"aa bb cc dd ee", 7.5, "rrrr s", 1}}) {
    const std::string text = c.text;
    const char * annotation = c.annotation;
    GLAYINLINE_TextSpan plain = plain_span(font, text.size());
    GLAYINLINE_Annotation ruby = ruby_over(plain, 3, 8, annotation, GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize * c.size;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para first(text, {plain}, o);
    ASSERT_EQ(first.created, GLAYINLINE_OK);
    ASSERT_EQ(first.lay(c.width * kLetter), GLAYINLINE_OK);
    ASSERT_EQ(first.layout.lines[0].end, 6u) << c.text << " " << annotation;
    ASSERT_EQ(first.layout.lines[0].annotation_count, 1u) << annotation;
    const size_t kept = annotation_glyphs(first.layout.lines[0].annotations[0]);
    const GLAYINLINE_Rect kept_box = first.layout.lines[0].annotations[0].box;
    size_t cut = SIZE_MAX;
    ASSERT_EQ(glayinline_layout_block_ellipsis_cut(first.p, &first.layout, 0, 2 * kLetter, &cut), GLAYINLINE_OK);
    EXPECT_EQ(cut, 5u) << annotation << ": at the end of the line's content";
    if (cut != 5) continue;
    const std::string marked = text.substr(0, cut) + "MM" + text.substr(cut);
    GLAYINLINE_TextSpan mark = plain_span(font, 2);
    mark.style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_ISOLATE;
    GLAYINLINE_TextSpan before = plain, after = plain;
    before.length = cut;
    after.length = text.size() - cut;
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(mark, 0, cut, cut + 2)};
    GLAYINLINE_Annotation over_mark = ruby;
    over_mark.base_end += 2;
    o.annotations = &over_mark;
    o.boxes = boxes.data();
    o.box_count = 1;
    o.block_ellipsis_box = 1;
    o.block_ellipsis_line_start = 0;
    Para para(marked, {before, mark, after}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << annotation;
    ASSERT_EQ(para.lay(c.width * kLetter), GLAYINLINE_OK) << annotation;
    ASSERT_GE(para.layout.line_count, 2u);
    const GLAYINLINE_Line & line = para.layout.lines[0];
    EXPECT_EQ(line.end, 8u) << annotation << ": the forced break or hanging space ends the mark's line";
    EXPECT_EQ(para.layout.lines[1].start, 8u) << annotation;
    EXPECT_EQ(mark_pos(line, cut), first.layout.lines[0].extent) << annotation << " " << c.size;
    ASSERT_EQ(line.annotation_count, 1u) << annotation;
    const GLAYINLINE_LineAnnotation & a = line.annotations[0];
    EXPECT_EQ(annotation_glyphs(a), kept) << annotation << " " << c.size << ": divided as without the mark";
    // The base's room on the line: from the end of the space before it to the mark.
    double bb_lo = 0;
    const double bb_hi = mark_pos(line, cut);
    for (size_t r = 0; r < line.run_count; r++) {
      for (size_t g = 0; g < line.runs[r].glyph_count; g++) {
        const GLAYINLINE_PlacedGlyph & glyph = line.runs[r].glyphs[g];
        if (glyph.cluster == 2) bb_lo = line.runs[r].pos + glyph.x + glyph.advance;
      }
    }
    if (std::string(c.text).find('\n') != std::string::npos) {
      // Where the base's piece ends at the forced break, it is placed as without the mark, widened or not.
      EXPECT_EQ(a.box.x, kept_box.x) << c.text << " " << annotation << " " << c.size;
    }
    else {
      // Without the mark it would be centered over "bb " and the space that hangs; with it, over "bb" alone.
      EXPECT_NEAR(a.box.x + a.box.width / 2, (bb_lo + bb_hi) / 2, 1) << c.text << " " << annotation << " " << c.size
          << ": centered over bb";
    }
    EXPECT_EQ(a.box.width, kept_box.width) << c.text << " " << annotation << " " << c.size;
  }
}

TEST(LayoutRubySelection, ARangeRectangleIsTheTextsOwnHeightWhateverTheAnnotationsAddToTheLine) {
  // A selection rectangle is the base text's ascent and descent. A line's metrics hold its annotations' growth: the
  // greatest on each side, none where the annotation fits in the half-leading (css-ruby-1). The text's own is the line's
  // less that growth, not less every annotation on the line: two side by side share one track, and one in the
  // leading added nothing.
  Font font({'A', 'B', 'C', 'D', 'r'});
  for (double line_height : {0.0, 3.0}) {
    GLAYINLINE_TextSpan span = plain_span(font, 4);
    if (line_height) span.style.line_height = {GLAYINLINE_LINE_HEIGHT_MULTIPLE, line_height};
    Para plain("ABCD", {span}, GLAYINLINE_ParagraphOptions{});
    ASSERT_EQ(plain.created, GLAYINLINE_OK);
    ASSERT_EQ(plain.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    GLAYINLINE_Rect want{};
    size_t n = 0;
    ASSERT_EQ(glayinline_layout_range_rects(plain.p, &plain.layout, 0, 4, &want, 1, &n), GLAYINLINE_OK);
    ASSERT_EQ(n, 1u);
    for (size_t count : {1, 2}) {
      GLAYINLINE_Annotation rubies[2] = {ruby_over(span, 0, 2, "rr", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
          ruby_over(span, 2, 4, "rr", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
      for (GLAYINLINE_Annotation & r : rubies) r.style.size = kSize / 2;
      GLAYINLINE_ParagraphOptions o{};
      o.annotations = rubies;
      o.annotation_count = count;
      Para para("ABCD", {span}, o);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      GLAYINLINE_Rect got{};
      ASSERT_EQ(glayinline_layout_range_rects(para.p, &para.layout, 0, 4, &got, 1, &n), GLAYINLINE_OK);
      ASSERT_EQ(n, 1u);
      EXPECT_EQ(got.height, want.height) << line_height << " " << count;
      EXPECT_EQ(got.y + got.height, para.layout.lines[0].baseline + want.y + want.height - plain.layout.lines[0].baseline)
          << line_height << " " << count << ": the rectangle's bottom is the text's, at its baseline";
    }
  }
}

// ---- the line height quirks' primitives (ParagraphOptions::removed_space_no_height, InlineObject::no_line_height,
// InlineBox::no_strut), in rows and in columns

namespace {

/** The first line's ascent and descent of @p text over @p spans, in @p mode, at @p width. */
std::pair<double, double> first_line_extents(const std::string & text, std::vector<GLAYINLINE_TextSpan> spans,
    GLAYINLINE_ParagraphOptions options, GLAYINLINE_WritingMode mode, double width = GLAYINLINE_UNBOUNDED) {
  options.writing_mode = mode;
  // The quirk's white space, collapsible, unless the test asks for another.
  if (options.white_space_collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE) {
    options.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  }
  Para para(text, std::move(spans), options);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  if (para.created != GLAYINLINE_OK || para.lay(width) != GLAYINLINE_OK || !para.layout.line_count) return {-1, -1};
  return {para.layout.lines[0].ascent, para.layout.lines[0].descent};
}

const GLAYINLINE_WritingMode kQuirkModes[] = {GLAYINLINE_WRITING_HORIZONTAL_TB, GLAYINLINE_WRITING_VERTICAL_RL,
    GLAYINLINE_WRITING_VERTICAL_LR};

}  // namespace

TEST(LayoutQuirks, ASpaceRemovedAtALinesEndOrStartAddsNothingToItsHeight) {
  Font font(latin());
  for (GLAYINLINE_WritingMode mode : kQuirkModes) {
    // "AB" small, a space three times the size, "CD" small; the break is at the space, which ends the first line.
    const auto spans = [&] {
      return std::vector<GLAYINLINE_TextSpan>{plain_span(font, 2), plain_span(font, 1, 3 * kSize), plain_span(font, 2)};
    };
    const auto small = first_line_extents("AB", {plain_span(font, 2)}, {}, mode);
    const auto big = first_line_extents(" ", {plain_span(font, 1, 3 * kSize)}, {}, mode);
    GLAYINLINE_ParagraphOptions quirk{};
    quirk.removed_space_no_height = true;
    EXPECT_EQ(first_line_extents("AB CD", spans(), {}, mode, 3 * kLetter), big) << "measured as any character " << mode;
    EXPECT_EQ(first_line_extents("AB CD", spans(), quirk, mode, 3 * kLetter), small) << mode;
    // At the start of a line, and before a forced break.
    const auto lead = [&] {
      return std::vector<GLAYINLINE_TextSpan>{plain_span(font, 1, 3 * kSize), plain_span(font, 2)};
    };
    EXPECT_EQ(first_line_extents(" AB", lead(), quirk, mode), small) << mode;
    const auto before_break = [&] {
      return std::vector<GLAYINLINE_TextSpan>{plain_span(font, 2), plain_span(font, 1, 3 * kSize), plain_span(font, 3)};
    };
    GLAYINLINE_ParagraphOptions breaks = quirk;
    breaks.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
    EXPECT_EQ(first_line_extents("AB \nCD", before_break(), breaks, mode), small) << mode;
    breaks.removed_space_no_height = false;
    EXPECT_EQ(first_line_extents("AB \nCD", before_break(), breaks, mode), big) << mode;
    // A space between words stays on the line and counts.
    EXPECT_EQ(first_line_extents("AB CD", spans(), quirk, mode), big) << mode;
  }
}

TEST(LayoutQuirks, ASpaceCollapsedAwayInsideALineAddsNothingToItsHeight) {
  Font font(latin());
  for (GLAYINLINE_WritingMode mode : kQuirkModes) {
    // "AB " small, then a space three times the size, which collapses into the first, then "CD" small.
    const auto small = first_line_extents("AB", {plain_span(font, 2)}, {}, mode);
    const auto big = first_line_extents(" ", {plain_span(font, 1, 3 * kSize)}, {}, mode);
    const std::vector<GLAYINLINE_TextSpan> removed = {plain_span(font, 3), plain_span(font, 1, 3 * kSize), plain_span(font, 2)};
    GLAYINLINE_ParagraphOptions quirk{};
    quirk.removed_space_no_height = true;
    EXPECT_EQ(first_line_extents("AB  CD", removed, quirk, mode), small) << mode;
    EXPECT_EQ(first_line_extents("AB  CD", removed, {}, mode), big) << "measured as any character " << mode;
    // The kept space is the big one: it stays on the line and counts.
    const std::vector<GLAYINLINE_TextSpan> kept = {plain_span(font, 2), plain_span(font, 1, 3 * kSize), plain_span(font, 3)};
    EXPECT_EQ(first_line_extents("AB  CD", kept, quirk, mode), big) << mode;
    // A big box holding only the collapsed space, then an object: the box's strut does not count either.
    GLAYINLINE_InlineObject object{};
    object.advance = kLetter;
    object.ascent = 64;
    std::vector<GLAYINLINE_TextSpan> with_object = {plain_span(font, 3), plain_span(font, 1, 3 * kSize), plain_span(font, 3)};
    with_object[2].style.inline_object = &object;
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(with_object[1], 0, 3, 4)};
    GLAYINLINE_ParagraphOptions boxed_quirk = boxed(boxes, quirk);
    EXPECT_EQ(first_line_extents("AB  \xEF\xBF\xBC", with_object, boxed_quirk, mode), small) << mode;
  }
}

TEST(LayoutQuirks, LinePaddingDoesNotKeepARemovedSpacesHeight) {
  // line-padding is room at a line's ends, not a box edge: the space removed at the end still adds no height.
  Font font(latin());
  const auto small = first_line_extents("AB", {plain_span(font, 2)}, {}, GLAYINLINE_WRITING_HORIZONTAL_TB);
  std::vector<GLAYINLINE_TextSpan> spans = {plain_span(font, 2), plain_span(font, 1, 3 * kSize), plain_span(font, 2)};
  for (auto & span : spans) span.style.line_padding = 64;
  GLAYINLINE_ParagraphOptions quirk{};
  quirk.removed_space_no_height = true;
  EXPECT_EQ(first_line_extents("AB CD", spans, quirk, GLAYINLINE_WRITING_HORIZONTAL_TB, 3 * kLetter), small);
}

TEST(LayoutQuirks, ARemovedSpaceDoesNotMakeItsBoxsStrutCount) {
  Font font(latin());
  for (GLAYINLINE_WritingMode mode : kQuirkModes) {
    // "AB" outside any box, then a box of three times the size holding a space and "CD": the break leaves the box's
    // space alone on the first line.
    GLAYINLINE_TextSpan big_box = plain_span(font, 3, 3 * kSize);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(big_box, 0, 2, 5)};
    const auto spans = [&] {
      return std::vector<GLAYINLINE_TextSpan>{plain_span(font, 2), plain_span(font, 1), plain_span(font, 2)};
    };
    const auto small = first_line_extents("AB", {plain_span(font, 2)}, {}, mode);
    GLAYINLINE_ParagraphOptions quirk = boxed(boxes);
    quirk.removed_space_no_height = true;
    EXPECT_NE(first_line_extents("AB CD", spans(), boxed(boxes), mode, 3 * kLetter), small) << mode;
    EXPECT_EQ(first_line_extents("AB CD", spans(), quirk, mode, 3 * kLetter), small) << mode;
  }
}

TEST(LayoutQuirks, AnObjectWithNoLineHeightTakesNoPartInItsLine) {
  Font font(latin());
  GLAYINLINE_InlineObject object{};
  object.advance = 0;
  object.ascent = 2000;
  object.descent = 1000;
  for (GLAYINLINE_WritingMode mode : kQuirkModes) {
    const auto spans = [&] {
      std::vector<GLAYINLINE_TextSpan> s{plain_span(font, 1), plain_span(font, 3), plain_span(font, 1)};
      s[1].style.inline_object = &object;
      return s;
    };
    const std::string text = "A\xEF\xBF\xBC" "B";
    const auto small = first_line_extents("AB", {plain_span(font, 2)}, {}, mode);
    object.no_line_height = false;
    EXPECT_NE(first_line_extents(text, spans(), {}, mode), small) << mode;
    object.no_line_height = true;
    EXPECT_EQ(first_line_extents(text, spans(), {}, mode), small) << mode;
    // Nor does it make the strut of a box it is in count: here a box three times the size holding only the object.
    GLAYINLINE_TextSpan big = plain_span(font, 3, 3 * kSize);
    const std::vector<GLAYINLINE_InlineBox> boxes = {box_of(big, 0, 1, 4)};
    EXPECT_EQ(first_line_extents(text, spans(), boxed(boxes), mode), small) << mode;
    object.no_line_height = false;
    EXPECT_NE(first_line_extents(text, spans(), boxed(boxes), mode), small) << mode;
    // A line of nothing else has no height.
    object.no_line_height = true;
    std::vector<GLAYINLINE_TextSpan> alone{plain_span(font, 3)};
    alone[0].style.inline_object = &object;
    EXPECT_EQ(first_line_extents("\xEF\xBF\xBC", alone, {}, mode), std::make_pair(0.0, 0.0)) << mode;
    // So under a line height, which measures each run's inline box.
    alone[0].style.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
    alone[0].style.line_height.value = 3 * kSize;
    EXPECT_EQ(first_line_extents("\xEF\xBF\xBC", alone, {}, mode), std::make_pair(0.0, 0.0)) << mode;
  }
}

TEST(LayoutQuirks, ABoxWithNoStrutKeepsItsShiftForItsContent) {
  Font font(latin());
  for (GLAYINLINE_WritingMode mode : kQuirkModes) {
    // "A", then a box three times the size, raised 128, holding a small "B".
    GLAYINLINE_TextSpan big = plain_span(font, 1, 3 * kSize);
    big.style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
    big.style.baseline_shift_value = 128;
    std::vector<GLAYINLINE_InlineBox> boxes = {box_of(big, 0, 1, 2)};
    const auto spans = [&] { return std::vector<GLAYINLINE_TextSpan>{plain_span(font, 1), plain_span(font, 1)}; };
    // The reference: "B" raised 128 by its own span, with no box.
    std::vector<GLAYINLINE_TextSpan> raised = spans();
    raised[1].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_LENGTH;
    raised[1].style.baseline_shift_value = 128;
    const auto expected = first_line_extents("AB", raised, {}, mode);
    EXPECT_NE(first_line_extents("AB", spans(), boxed(boxes), mode), expected) << "its strut counts " << mode;
    boxes[0].no_strut = true;
    EXPECT_EQ(first_line_extents("AB", spans(), boxed(boxes), mode), expected) << mode;
    // Aligned to the line's top, it is aligned by its content: the line is as tall as the text alone.
    boxes[0].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_TOP;
    const auto plain = first_line_extents("AB", {plain_span(font, 2)}, {}, mode);
    const auto top = first_line_extents("AB", spans(), boxed(boxes), mode);
    EXPECT_EQ(top.first + top.second, plain.first + plain.second) << mode;
    boxes[0].no_strut = false;
    const auto counted = first_line_extents("AB", spans(), boxed(boxes), mode);
    EXPECT_GT(counted.first + counted.second, plain.first + plain.second) << mode;
  }
}

TEST(LayoutRubyBaseBox, ARubyInABaseKeepsOutOfTheOuterBasesEdges) {
  // The outer column is widened to sixteen letters; the inner ruby's column is what is left inside the outer base
  // box's padding, and its annotation is spread over that alone.
  Font font({'X', 'p', 0x4E00});
  const GLAYINLINE_TextSpan one = plain_span(font, 1);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(one, 0, 0, 1, 320, 320), box_of(one, 1, 0, 1)};
  GLAYINLINE_Annotation outer = ruby_over(one, 0, 1, "pppppppppppppppp", GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND);
  GLAYINLINE_Annotation inner = ruby_over(one, 0, 1, "\xE4\xB8\x80\xE4\xB8\x80", GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND);
  outer.style.size = inner.style.size = kSize / 2;
  outer.base_box = 1;
  inner.base_box = 2;
  const std::vector<GLAYINLINE_Annotation> all = {inner, outer};
  GLAYINLINE_ParagraphOptions o = boxed(boxes);
  o.annotations = all.data();
  o.annotation_count = all.size();
  Para para("X", {one}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  ASSERT_EQ(line.annotation_count, 2u);
  EXPECT_EQ(line.extent, 2560);
  EXPECT_EQ(line.annotations[0].annotation_index, 0u);
  EXPECT_EQ(line.annotations[0].box.x, 720) << "half a share of the 1920 column inside the padding, not of 2560";
  EXPECT_EQ(line.annotations[0].box.width, 1120);
}

TEST(LayoutRubyMerge, AMergedRunIsAlignedByTheContainersRubyAlignAndTextJustify) {
  // css-ruby-1 3.1.1: merged content is aligned by the annotation container's ruby-align, not by its boxes', which may
  // differ. The run below is short of its bases' width, so the alignment shows.
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 2);
  auto lay = [&](GLAYINLINE_AnnotationAlign first, GLAYINLINE_AnnotationAlign second, bool container, bool auto_merge) {
    std::vector<GLAYINLINE_Annotation> all = {ruby_over(one, 0, 1, "p", first), ruby_over(one, 1, 2, "p", second)};
    for (auto & a : all) {
      a.style.size = kSize / 2;
      a.merge = !auto_merge;
      a.merge_auto = auto_merge;
      a.has_merged_align = container;
      a.merged_align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
    }
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = all.data();
    o.annotation_count = all.size();
    Para para("XX", {one}, o);
    if (para.created != GLAYINLINE_OK) return std::vector<double>{-1};
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    std::vector<double> out;
    const GLAYINLINE_Line & line = para.layout.lines[0];
    for (size_t i = 0; i < line.annotation_count; i++) {
      out.push_back(line.annotations[i].box.x);
      out.push_back(line.annotations[i].box.width);
    }
    return out;
  };
  const auto start = GLAYINLINE_ANNOTATION_ALIGN_START;
  const auto center = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  EXPECT_EQ(lay(start, center, false, false).size(), 4u) << "they differ, so each merges alone";
  const std::vector<double> merged = lay(center, center, false, false);
  ASSERT_EQ(merged.size(), 2u);
  EXPECT_EQ(merged, lay(start, center, true, false));
  EXPECT_NE(merged, lay(start, start, false, false)) << "the control: start alignment stands elsewhere";
  // `auto` with room for each over its base stays separate, each aligned by its own.
  EXPECT_EQ(lay(start, start, true, true), lay(start, start, false, true));
  EXPECT_EQ(lay(start, center, true, true).size(), 4u);
}

TEST(LayoutRubyMerge, AMergedRunKeepsTheRubiesAndMarksOfItsAnnotations) {
  // Two merged annotations, each with a ruby of its own over its letter: the joined text has both, each over its own.
  Font font({0x4E00, 'p', 'q', ' '});
  const GLAYINLINE_TextSpan one = plain_span(font, 6), small = plain_span(font, 2);
  GLAYINLINE_Annotation inner_a = ruby_over(small, 0, 1, "q", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  GLAYINLINE_Annotation inner_b = ruby_over(small, 1, 2, "q", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  inner_a.style.size = inner_b.style.size = kSize / 4;
  auto lay = [&](bool merge, std::vector<double> * out, double width = GLAYINLINE_UNBOUNDED) {
    std::vector<GLAYINLINE_Annotation> all = {ruby_over(one, 0, 3, "pp ", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
        ruby_over(one, 3, 6, "pp", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
    for (auto & a : all) {
      a.style.size = kSize / 2;
      a.merge = merge;
    }
    /* The inner ruby of the second is over the second letter of its own text. */
    all[0].children = &inner_a;
    all[1].children = &inner_b;
    all[0].child_count = all[1].child_count = 1;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = all.data();
    o.annotation_count = all.size();
    Para para("\xE4\xB8\x80\xE4\xB8\x80", {one}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(width), GLAYINLINE_OK);
    for (size_t l = 0; l < para.layout.line_count; l++)
    for (size_t i = 0; i < para.layout.lines[l].annotation_count; i++) {
      const GLAYINLINE_Line & line = para.layout.lines[l];
      const GLAYINLINE_LineAnnotation & a = line.annotations[i];
      out->push_back((double)a.child_count);
      for (size_t c = 0; c < a.child_count; c++) out->push_back(a.children[c].box.x);
    }
  };
  std::vector<double> apart, joined;
  lay(false, &apart);
  lay(true, &joined);
  ASSERT_EQ(joined.size(), 3u) << "one annotation with both inner ones";
  EXPECT_EQ(joined[0], 2);
  EXPECT_LT(joined[1], joined[2]);
  // Broken between the bases, each line keeps its own.
  std::vector<double> broken;
  lay(true, &broken, kLetter);
  ASSERT_EQ(broken.size(), 4u) << "two lines, one inner ruby on each";
  EXPECT_EQ(broken[0], 1);
  EXPECT_EQ(broken[2], 1);
}

TEST(LayoutTextOverflow, AClusterSeenElsewhereIsJudgedWhereItIsSeen) {
  // The second letter is drawn (by a transform) past the visible edge: the line does not overflow by its layout, but
  // does by what is seen, and that letter is what the mark hides.
  Font font({'A', 'B'});
  Para para("AB", {font.face});
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  GLAYINLINE_TextOverflowOptions o{};
  o.high = 2 * kLetter;
  o.high_mark = true;
  o.high_advance = 100;
  Overflow r = text_overflow(para, 0, o);
  ASSERT_EQ(r.result, GLAYINLINE_OK);
  EXPECT_FALSE(r.high.overflows);
  const GLAYINLINE_ClusterExtent moved = {1, kLetter + 500, 2 * kLetter + 500};
  o.extents = &moved;
  o.extent_count = 1;
  r = text_overflow(para, 0, o);
  EXPECT_TRUE(r.high.overflows);
  ASSERT_EQ(r.hidden.size(), 1u);
  EXPECT_EQ(r.hidden[0].start, 1u);
  EXPECT_EQ(r.high.mark_pos, kLetter) << "beside the letter that is left";
  const GLAYINLINE_ClusterExtent bad = {1, 10, 0};
  o.extents = &bad;
  EXPECT_EQ(text_overflow(para, 0, o).result, GLAYINLINE_ERR_INVALID);
}

TEST(LayoutEmptyBoxes, ABoxOfCollapsedSpaceAloneStaysOnTheLineBeforeAWrap) {
  // XX <span> </span>YYY: the box's space collapses into the one before it, so the box holds nothing, and as an empty
  // one it is on the line before the wrap.
  Font font(latin());
  GLAYINLINE_TextSpan word = plain_span(font, 3), inside = plain_span(font, 1), rest = plain_span(font, 2);
  std::vector<GLAYINLINE_InlineBox> boxes = {box_of(word, 0, 3, 4, 80)};
  GLAYINLINE_ParagraphOptions o = boxed(boxes);
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  Para para("AB  CD", {word, inside, rest}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(2 * kLetter + 80), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter + 80);
  EXPECT_EQ(para.layout.lines[1].extent, 2 * kLetter);
  ASSERT_EQ(para.layout.lines[0].box_count, 1u);
  EXPECT_EQ(para.layout.lines[1].box_count, 0u);
}

TEST(LayoutRubyMerge, AForcedBreakInAMergedBaseLeavesEachBaseItsPart) {
  // <rb>XXXX<br>X</rb><rb>X</rb><rt>ppp</rt><rt>p</rt> merged, with nowhere for the joined text to wrap: the first
  // base's "ppp" stays with its first piece, and the second base's "p" is over it on the second line.
  Font font({'X', 'p', '\n'});
  const GLAYINLINE_TextSpan one = plain_span(font, 7);
  std::vector<GLAYINLINE_Annotation> all = {ruby_over(one, 0, 6, "ppp", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
      ruby_over(one, 6, 7, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
  for (auto & a : all) {
    a.style.size = kSize / 2;
    a.merge = true;
  }
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  o.annotations = all.data();
  o.annotation_count = all.size();
  Para para("XXXX\nXX", {one}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & second = para.layout.lines[1];
  ASSERT_EQ(second.annotation_count, 1u);
  // The first base's last X is on this line too, with none of its text.
  ASSERT_EQ(second.annotations[0].part_count, 2u);
  EXPECT_EQ(second.annotations[0].parts[0].box.width, 0);
  EXPECT_EQ(second.annotations[0].parts[1].annotation_index, 1u);
  EXPECT_EQ(second.annotations[0].parts[1].box.width, 160);
  ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
  EXPECT_EQ(para.layout.lines[0].annotations[0].parts[0].box.width, 3 * 160);
}

TEST(LayoutRubyMerge, AForcedBreakInABaseDividesOnlyThatBasesText) {
  // Merged "p p" and a long second text that wraps: a forced break divides the first base, and the second base's text,
  // all of it, stays with it on the second line.
  Font font({'X', 'p', ' ', '\n'});
  const GLAYINLINE_TextSpan one = plain_span(font, 10);
  std::vector<GLAYINLINE_Annotation> all = {ruby_over(one, 0, 9, "p p", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
      ruby_over(one, 9, 10, "p p p p p p", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
  for (auto & a : all) {
    a.style.size = kSize / 2;
    a.merge = true;
  }
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  o.annotations = all.data();
  o.annotation_count = all.size();
  Para para("XXXX\nXXXXX", {one}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_Line & second = para.layout.lines[1];
  ASSERT_EQ(second.annotation_count, 1u);
  ASSERT_EQ(second.annotations[0].part_count, 2u);
  EXPECT_EQ(second.annotations[0].parts[1].box.width, 6 * 160 + 5 * 80) << "the second base's, whole";
  ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
  EXPECT_EQ(para.layout.lines[0].annotations[0].part_count, 1u);
}

TEST(LayoutRubyInterCharacter, TheAnnotationsUnderEdgeIsOnTheColumnsLeft) {
  Font font({'X', 'p'});
  const GLAYINLINE_TextSpan one = plain_span(font, 1);
  auto lay = [&](double under) {
    GLAYINLINE_Annotation ruby = ruby_over(one, 0, 1, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.style.size = kSize / 2;
    ruby.position = GLAYINLINE_ANNOTATION_INTER_CHARACTER;
    ruby.edge_under = under;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para("X", {one}, o);
    EXPECT_EQ(para.created, GLAYINLINE_OK);
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_LineAnnotation & a = para.layout.lines[0].annotations[0];
    return std::make_pair(a.box.width, a.runs[0].glyphs[0].x - a.box.x);
  };
  const auto plain = lay(0), edged = lay(100);
  EXPECT_EQ(edged.first, plain.first + 100);
  EXPECT_EQ(edged.second, plain.second + 100);
}

TEST(LayoutRubyNested, APieceOfADividedAnnotationCountsInItsWholeText) {
  // A wrapping annotation holding a ruby, divided by a forced break in its base: each piece's bytes and its child's
  // base are offsets in the whole annotation text.
  Font font({'X', 'p', 'r', ' ', '\n'});
  const GLAYINLINE_TextSpan one = plain_span(font, 17);
  GLAYINLINE_Annotation inner = ruby_over(one, 8, 9, "r", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  inner.style.size = kSize / 4;
  GLAYINLINE_Annotation outer = ruby_over(one, 0, 17, "p p p p p p", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  outer.style.size = kSize / 2;
  outer.children = &inner;
  outer.child_count = 1;
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  o.annotations = &outer;
  o.annotation_count = 1;
  Para para("XXXXXXXX\nXXXXXXXX", {one}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  const GLAYINLINE_LineAnnotation & second = para.layout.lines[1].annotations[0];
  ASSERT_EQ(second.run_count, 1u);
  EXPECT_EQ(second.runs[0].glyphs[0].cluster, 6u);
  ASSERT_EQ(second.child_count, 1u);
  EXPECT_EQ(second.children[0].base_start, 8u);
  EXPECT_EQ(second.children[0].base_end, 9u);
}

TEST(LayoutRubyNested, AMergedRubyWithBaseBoxesSurvivesADividedAnnotation) {
  // Two merged rubies inside a wrapping annotation, each on an inline box of the annotation; a forced break divides
  // the annotation, and each sibling keeps its own base box.
  Font font({'X', 'a', 'b', 'p', 'q', ' ', '\n'});
  const GLAYINLINE_TextSpan one = plain_span(font, 5);
  GLAYINLINE_Annotation inner[2] = {ruby_over(one, 0, 1, "p", GLAYINLINE_ANNOTATION_ALIGN_CENTER),
      ruby_over(one, 1, 2, "q", GLAYINLINE_ANNOTATION_ALIGN_CENTER)};
  for (int i = 0; i < 2; i++) {
    inner[i].style.size = kSize / 4;
    inner[i].merge = true;
    inner[i].base_box = i + 1;
  }
  GLAYINLINE_InlineBox boxes[2] = {};
  boxes[0].start = 0;
  boxes[0].end = 1;
  boxes[1].start = 1;
  boxes[1].end = 2;
  boxes[0].style = boxes[1].style = one.style;
  boxes[0].style.size = boxes[1].style.size = kSize / 2;
  GLAYINLINE_Annotation outer = ruby_over(one, 0, 5, "ab ab", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
  outer.style.size = kSize / 2;
  outer.boxes = boxes;
  outer.box_count = 2;
  GLAYINLINE_TextSpan spans[3] = {one, one, one};   // cut at the boxes' edges
  spans[0].length = spans[1].length = 1;
  spans[2].length = 3;
  for (auto & span : spans) span.style.size = kSize / 2;
  outer.spans = spans;
  outer.span_count = 3;
  outer.children = inner;
  outer.child_count = 2;
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS;
  o.annotations = &outer;
  o.annotation_count = 1;
  Para para("XX\nXX", {one}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  ASSERT_EQ(para.layout.line_count, 2u);
  ASSERT_EQ(para.layout.lines[0].annotation_count, 1u);
  EXPECT_EQ(para.layout.lines[0].annotations[0].child_count, 1u);
}

TEST(InitialLetter, HasNoMostLinesAndRefusesOnlyWhatIsNotANumber) {
  Font font(latin());
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextStyle body{};
  body.faces = faces;
  body.face_count = 1;
  body.size = kSize;
  GLAYINLINE_InitialLetterBox two{}, many{};
  ASSERT_EQ(glayinline_initial_letter_box(&body, &body, 20, 15, 2, 0, &two, nullptr), GLAYINLINE_OK);
  ASSERT_EQ(glayinline_initial_letter_box(&body, &body, 20, 15, 5000, 6000, &many, nullptr), GLAYINLINE_OK);
  EXPECT_EQ(many.extent, 20 * 6000.0);
  EXPECT_NEAR(many.size - kSize, 4999 * (two.size - kSize), 1e-6);
  double over = 0, under = 0;
  EXPECT_EQ(glayinline_initial_letter_alignment_points(&body, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, 20, 15, 5000, &over,
      &under, nullptr), GLAYINLINE_OK);
  // Too large for a double, or for a sink when it is the size rounded down.
  EXPECT_EQ(glayinline_initial_letter_box(&body, &body, 1e10, 15, 1e300, 1, &many, nullptr), GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(glayinline_initial_letter_box(&body, &body, 20, 15, 1e30, 0, &many, nullptr), GLAYINLINE_ERR_LIMIT);
  EXPECT_EQ(many.extent, 20 * 6000.0) << "written only on success";
}

TEST(LayoutBoxFragments, ReorderingCanDivideMoreBoxesThanThereAreUnits) {
  // Three letters, of which "a" and alef are in forty nested boxes and bet is not: reordering puts bet between the
  // two, so every one of the boxes is in two pieces.
  Font font({'a', 0x5D0, 0x5D1});
  const std::string text = "a\xD7\x90\xD7\x91";
  const GLAYINLINE_TextSpan base = plain_span(font, 1);
  GLAYINLINE_TextSpan a = base, alef = base, bet = base;
  alef.length = bet.length = 2;
  std::vector<GLAYINLINE_InlineBox> boxes;
  for (size_t i = 0; i < 40; i++) boxes.push_back(box_of(base, i, 0, 3, 64, 64, true));
  Para para(text, {a, alef, bet}, boxed(boxes));
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_Line & line = para.layout.lines[0];
  std::vector<size_t> pieces(boxes.size());
  for (size_t i = 0; i < line.box_count; i++) {
    pieces[line.boxes[i].box]++;
    EXPECT_TRUE(line.boxes[i].start_edge && line.boxes[i].end_edge) << "a cloned box's pieces have both edges";
  }
  EXPECT_EQ(pieces, std::vector<size_t>(boxes.size(), 2));
}

namespace {

/** The processor time to make and lay out a paragraph of @p depth nested boxes around as many spans. */
double nested_boxes_seconds(const Font & font, int kind, size_t depth) {
  const GLAYINLINE_TextSpan base = plain_span(font, 1);
  std::string text;
  std::vector<GLAYINLINE_TextSpan> spans;
  std::vector<size_t> at{0};
  GLAYINLINE_TextRules rules{};
  for (size_t i = 0; i < depth; i++) {
    /* Now and then a right-to-left letter, so that reordering divides the boxes around it. */
    const bool rtl = kind == 2 && i % 1000 == 500;
    text += rtl ? "\xD7\x90" : "X";
    GLAYINLINE_TextSpan span = base;
    span.length = rtl ? 2 : 1;
    spans.push_back(span);
    at.push_back(text.size());
  }
  std::vector<GLAYINLINE_InlineBox> boxes;
  for (size_t i = 0; i < depth; i++) {
    GLAYINLINE_InlineBox box = box_of(base, i, at[i], at[depth], 0, 0, kind == 2);
    if (kind == 1) box.style.baseline_shift = i % 2 ? GLAYINLINE_BASELINE_SHIFT_NONE : GLAYINLINE_BASELINE_SHIFT_TOP;
    if (kind == 3) box.start = box.end = 0;
    if (kind == 4) {
      box.text_rules = &rules;
      box.wrap_inside = GLAYINLINE_WRAP_INSIDE_AVOID;
    }
    boxes.push_back(box);
  }
  GLAYINLINE_ParagraphOptions options = boxed(boxes);
  GLAYINLINE_Annotation ruby{};
  if (kind == 5) {
    ruby = ruby_over(base, 0, at[depth], "a", GLAYINLINE_ANNOTATION_ALIGN_CENTER);
    ruby.base_box = 1;
    options.annotations = &ruby;
    options.annotation_count = 1;
  }
  const std::clock_t from = std::clock();
  Para para(text, spans, options);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  /* Not Para::lay, which records what it lays out: these are too big for the golden snapshot. */
  for (double width : {(double)GLAYINLINE_UNBOUNDED, 2000.0}) {
    glayinline_layout_free(&para.layout);
    EXPECT_EQ(glayinline_paragraph_layout(para.p, width, &para.layout, nullptr), GLAYINLINE_OK);
  }
  return (double)(std::clock() - from) / CLOCKS_PER_SEC;
}

}  // namespace

TEST(LayoutBoxDepth, TheTimeGrowsWithTheDepthAndNotWithItsSquare) {
  Font font({'a', 0x5D0, 'X'});
  const char * kinds[] = {"plain", "aligned to the top", "divided by reordering", "empty", "with text rules", "in a ruby base"};
  for (int kind = 0; kind < 6; kind++) {
    SCOPED_TRACE(kinds[kind]);
    const double small = std::max(nested_boxes_seconds(font, kind, 2000), 0.001);
    const double large = nested_boxes_seconds(font, kind, 32000);
    /* Sixteen times the boxes: about sixteen times as long, where the square would be 256. */
    EXPECT_LT(large / small, 80.0) << small << " s and " << large << " s";
  }
}

TEST(LayoutBoxAlignment, ABoxThatHoldsOnlyAnAlignedOneCountsOnceInWhatMovesWithItsOwn) {
  // An outer box at the line's top holds a taller box, which holds nothing but another box at the top. The taller
  // box's strut moves with the outer one, so the line is as tall as it, however many spans are inside.
  Font font({'X'});
  const GLAYINLINE_TextSpan base = plain_span(font, 1);
  for (GLAYINLINE_BaselineShift shift : {GLAYINLINE_BASELINE_SHIFT_TOP, GLAYINLINE_BASELINE_SHIFT_BOTTOM}) {
    double height = 0;
    for (size_t n : {1u, 2u, 6u}) {
      const std::string text(n, 'X');
      std::vector<GLAYINLINE_TextSpan> spans(n, base);
      for (auto & span : spans) span.length = 1;
      std::vector<GLAYINLINE_InlineBox> boxes = {box_of(base, 0, 0, n), box_of(base, 1, 0, n)};
      /* A box each, so that what follows the chain is taken span by span. */
      for (size_t i = 0; i < n; i++) boxes.push_back(box_of(base, 2, i, i + 1));
      boxes[0].style.baseline_shift = shift;
      boxes[1].style.size = 3 * kSize;
      for (size_t i = 0; i < n; i++) boxes[2 + i].style.baseline_shift = shift;
      Para para(text, spans, boxed(boxes));
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
      if (n == 1) height = para.layout.height;
      EXPECT_EQ(para.layout.height, height) << n << " spans, shift " << shift;
    }
    /* The taller box's strut: three times a line of the small text. */
    Para alone("X", {base});
    ASSERT_EQ(alone.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    EXPECT_EQ(height, 3 * alone.layout.height) << "shift " << shift;
  }
}

namespace {

struct AnchorCase {
  const char * name;
  const char * text;
  size_t offset;
  size_t box;      // 1 + the box that holds the anchor, or 0
  double width;    // in characters
  size_t line;
  double position; // in characters
};

/** Lay each case out with a box of one character's padding (or as @p edged says) over [box_start, box_end). */
void expect_anchors(const std::vector<AnchorCase> & cases, GLAYINLINE_ParagraphOptions options, size_t box_start = 0,
    size_t box_end = 0, double edge_start = 0, double edge_end = 0) {
  Font font({'a', 'b', 'c', '-', ' ', 0x5D0, 0x5D1, 0x5D2, 0x5D3}, false, 0, 0,
      {{'a', 500}, {'b', 500}, {'c', 500}, {'-', 500}, {' ', 500}, {0x5D0, 500}, {0x5D1, 500}, {0x5D2, 500},
          {0x5D3, 500}});
  const GLAYINLINE_TextSpan base = plain_span(font, 1);
  Para one("a", {base});
  ASSERT_EQ(one.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const double ch = one.layout.lines[0].extent;
  for (const AnchorCase & c : cases) {
    const std::string text = c.text;
    GLAYINLINE_TextSpan span = plain_span(font, text.size());
    std::vector<GLAYINLINE_InlineBox> boxes;
    GLAYINLINE_ParagraphOptions o = options;
    std::vector<GLAYINLINE_TextSpan> spans = {span};
    if (box_end > box_start) {
      /* A span ends where a box does. */
      boxes = {box_of(span, 0, box_start, box_end, edge_start * ch, edge_end * ch)};
      o = boxed(boxes, o);
      spans.clear();
      size_t at = 0;
      for (size_t end : {box_start, box_end, text.size()}) {
        if (end == at) continue;
        spans.push_back(span);
        spans.back().length = end - at;
        at = end;
      }
    }
    o.text_indent *= ch;
    Para para(text, spans, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.name;
    ASSERT_EQ(para.lay(c.width * ch), GLAYINLINE_OK) << c.name;
    GLAYINLINE_Anchor anchor{};
    ASSERT_EQ(glayinline_layout_anchor(para.p, &para.layout, c.offset, c.box, c.box, &anchor), GLAYINLINE_OK) << c.name;
    EXPECT_TRUE(anchor.shown) << c.name;
    EXPECT_EQ(anchor.line, c.line) << c.name;
    EXPECT_NEAR(anchor.position / ch, c.position, 1e-6) << c.name;
  }
}

}  // namespace

/* The expected places are those of an out-of-flow box in Chromium 156, which are also where its own and Firefox 158's
 * inline box of no width stands. */
TEST(LayoutAnchor, ItStandsWhereAnInlineBoxOfNoWidthWould) {
  GLAYINLINE_ParagraphOptions normal{};
  normal.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  expect_anchors({
      {"after the space a line is broken at", "aaaa bbbb", 5, 0, 5, 0, 4},
      {"before that space", "aaaa bbbb", 4, 0, 5, 0, 4},
      {"after a hyphen", "aaaa-bbbb", 5, 0, 5, 0, 5},
      {"before a word that does not fit", "aa bbbbbbbb", 3, 0, 5, 0, 2},
      {"in a run that collapses to one space", "a  b", 2, 0, 20, 0, 2},
      {"after leading space", " b", 1, 0, 20, 0, 0},
      {"at the end after a space", "a ", 2, 0, 20, 0, 1},
      {"alone", "", 0, 0, 20, 0, 0},
      {"in nothing but space", "  ", 1, 0, 20, 0, 0},
  }, normal);
  GLAYINLINE_ParagraphOptions centred = normal;
  centred.align = GLAYINLINE_ALIGN_CENTER;
  expect_anchors({
      {"alone, centered", "", 0, 0, 20, 0, 10},
      {"after removed space, centered", "aa ", 3, 0, 10, 0, 6},
  }, centred);
  GLAYINLINE_ParagraphOptions indented = normal;
  indented.text_indent = 2;
  expect_anchors({{"alone, indented", "", 0, 0, 20, 0, 2}}, indented);
  GLAYINLINE_ParagraphOptions kept{};
  kept.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
  expect_anchors({
      {"before a forced break", "ab\nc", 2, 0, 20, 0, 2},
      {"after one", "ab\nc", 3, 0, 20, 1, 0},
      {"after the break that ends the text", "ab\n", 3, 0, 20, 1, 0},
      {"after preserved space a line is broken at", "aaa b", 4, 0, 3, 1, 0},
  }, kept);
}

TEST(LayoutAnchor, ItTakesTheLineDirectionWhereDirectionsDiffer) {
  GLAYINLINE_ParagraphOptions ltr{};
  ltr.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  expect_anchors({
      {"inside right-to-left text", "aאבגדb", 5, 0, 10, 0, 3},
      {"before it", "abאב", 2, 0, 10, 0, 2},
      {"after it", "אבab", 4, 0, 10, 0, 2},
      {"at a space inside it", "ab אב גד cd", 8, 0, 20, 0, 5},
      {"at the end of it", "abאב", 6, 0, 10, 0, 4},
  }, ltr);
  GLAYINLINE_ParagraphOptions rtl = ltr;
  rtl.direction = GFNT_BIDI_RTL;
  expect_anchors({
      {"alone", "", 0, 0, 10, 0, 10},
      {"in left-to-right text", "aabb", 2, 0, 10, 0, 8},
      {"in right-to-left text", "אבגד", 4, 0, 10, 0, 8},
      {"at the end of it", "אב", 4, 0, 10, 0, 8},
      {"at the end after left-to-right text", "אבab", 6, 0, 10, 0, 6},
  }, rtl);
}

TEST(LayoutAnchor, ItIsInsideTheEdgesOfTheBoxThatHoldsItAndOutsideTheOthers) {
  GLAYINLINE_ParagraphOptions normal{};
  normal.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  expect_anchors({{"first in a box", "ab", 1, 1, 20, 0, 2}, {"before it", "ab", 1, 0, 20, 0, 1}}, normal, 1, 2, 1, 1);
  expect_anchors({{"last in a box", "bc", 1, 1, 20, 0, 2}, {"after it", "bc", 1, 0, 20, 0, 3}}, normal, 0, 1, 1, 1);
  expect_anchors({{"last in a box at the end", "ab", 2, 1, 20, 0, 3}, {"after it", "ab", 2, 0, 20, 0, 4}}, normal, 1,
      2, 1, 1);
  expect_anchors({{"first in a box on the next line", "aaaa bbb", 5, 1, 5, 1, 1},
      {"before a box on the next line", "aaaa bbb", 5, 0, 5, 0, 4}}, normal, 5, 8, 1, 0);
}

TEST(LayoutAnchor, ItIsNotShownWhereTheTextWasCutOffAndRefusesWhatIsNotAPlace) {
  Font font({'a', ' ', 0x5D0});
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  o.max_lines = 1;
  const std::string text = "a a a א";
  Para para(text, {plain_span(font, text.size())}, o);
  ASSERT_EQ(para.lay(8), GLAYINLINE_OK);
  GLAYINLINE_Anchor anchor{};
  ASSERT_EQ(glayinline_layout_anchor(para.p, &para.layout, 4, 0, 0, &anchor), GLAYINLINE_OK);
  EXPECT_FALSE(anchor.shown);
  EXPECT_EQ(glayinline_layout_anchor(para.p, &para.layout, 7, 0, 0, &anchor), GLAYINLINE_ERR_INVALID)
      << "inside a character";
  EXPECT_EQ(glayinline_layout_anchor(para.p, &para.layout, 9, 0, 0, &anchor), GLAYINLINE_ERR_INVALID) << "past the end";
  EXPECT_EQ(glayinline_layout_anchor(para.p, &para.layout, 0, 1, 1, &anchor), GLAYINLINE_ERR_INVALID) << "no such box";
}


namespace {

/** An inline box of an anchor case: its bytes, its holder, and one character of padding on each side. */
struct CaseBox {
  size_t start, end, parent;
};

struct EmptyCase {
  const char * name;
  const char * text;
  std::vector<CaseBox> boxes;
  size_t offset, box, before;
  double width;    // in characters
  size_t line;
  double position; // in characters
};

/** A font whose letters are all half an em, and the advance of one at the span's size. */
struct Half {
  Font font{{'a', 'b', ' ', 0x5D0, 0x5D1, 0x5D2}, false, 0, 0,
      {{'a', 500}, {'b', 500}, {' ', 500}, {0x5D0, 500}, {0x5D1, 500}, {0x5D2, 500}}};
  double ch = 0;

  Half() {
    Para one("a", {plain_span(font, 1)});
    EXPECT_EQ(one.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ch = one.layout.lines[0].extent;
  }
};

void expect_among_empties(const std::vector<EmptyCase> & cases, GLAYINLINE_ParagraphOptions options) {
  Half half;
  const double ch = half.ch;

  for (const EmptyCase & c : cases) {
    const std::string text = c.text;
    const GLAYINLINE_TextSpan span = plain_span(half.font, text.size());
    std::vector<GLAYINLINE_InlineBox> boxes;
    std::set<size_t> cuts = {text.size()};

    for (const CaseBox & b : c.boxes) {
      boxes.push_back(box_of(span, b.parent, b.start, b.end, ch, ch));
      cuts.insert(b.start);
      cuts.insert(b.end);
    }
    std::vector<GLAYINLINE_TextSpan> spans;
    size_t at = 0;
    for (size_t end : cuts) {
      if (end == at) continue;
      spans.push_back(span);
      spans.back().length = end - at;
      at = end;
    }
    if (spans.empty()) spans.push_back(span);
    Para para(text, spans, boxed(boxes, options));
    ASSERT_EQ(para.created, GLAYINLINE_OK) << c.name;
    ASSERT_EQ(para.lay(c.width * ch), GLAYINLINE_OK) << c.name;
    GLAYINLINE_Anchor anchor{};
    ASSERT_EQ(glayinline_layout_anchor(para.p, &para.layout, c.offset, c.box, c.before, &anchor), GLAYINLINE_OK)
        << c.name;
    EXPECT_EQ(anchor.line, c.line) << c.name;
    EXPECT_NEAR(anchor.position / ch, c.position, 1e-6) << c.name;
    ASSERT_LT(anchor.line, para.layout.line_count) << c.name;
    EXPECT_EQ(anchor.box.y, para.layout.lines[anchor.line].box.y) << c.name;
    EXPECT_FALSE(anchor.vertical) << c.name;
  }
}

}  // namespace

/* The expected places are those of an out-of-flow box in Chromium 156 and Firefox 158, which agree on every one. */
TEST(LayoutAnchor, AnEmptyBoxsEdgesLieBeforeItOrAfterItAsTheBoxDoes) {
  GLAYINLINE_ParagraphOptions normal{};
  normal.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
  GLAYINLINE_ParagraphOptions centred = normal;
  centred.align = GLAYINLINE_ALIGN_CENTER;
  expect_among_empties({
      {"alone, after one", "", {{0, 0, 0}}, 0, 0, 1, 10, 0, 6},
      {"alone, before one", "", {{0, 0, 0}}, 0, 0, 0, 10, 0, 4},
      {"alone, between two", "", {{0, 0, 0}, {0, 0, 0}}, 0, 0, 1, 10, 0, 5},
  }, centred);
  expect_among_empties({
      {"at the end, after one", "aa", {{2, 2, 0}}, 2, 0, 1, 10, 0, 4},
      {"at the end, before one", "aa", {{2, 2, 0}}, 2, 0, 0, 10, 0, 2},
      {"inside text, after one", "aabb", {{2, 2, 0}}, 2, 0, 1, 20, 0, 4},
      {"inside text, before one", "aabb", {{2, 2, 0}}, 2, 0, 0, 20, 0, 2},
      {"at the start, after one", "bb", {{0, 0, 0}}, 0, 0, 1, 20, 0, 2},
      {"at the start, before one", "bb", {{0, 0, 0}}, 0, 0, 0, 20, 0, 0},
      {"held by one", "aabb", {{2, 2, 0}}, 2, 1, 1, 20, 0, 3},
      {"held by one, after its child", "aabb", {{2, 2, 0}, {2, 2, 1}}, 2, 1, 2, 20, 0, 5},
      {"held by one, before its child", "aabb", {{2, 2, 0}, {2, 2, 1}}, 2, 1, 1, 20, 0, 3},
      {"after a space and one", "aa  bb", {{3, 3, 0}}, 3, 0, 1, 20, 0, 5},
      {"after a space, before one", "aa  bb", {{3, 3, 0}}, 3, 0, 0, 20, 0, 3},
      {"after one and a space", "aa bb", {{2, 2, 0}}, 3, 0, 1, 20, 0, 5},
      {"where a line is broken, after one", "aaaa bbbb", {{5, 5, 0}}, 5, 0, 1, 5, 1, 0},
      {"where a line is broken, before one", "aaaa bbbb", {{5, 5, 0}}, 5, 0, 0, 5, 0, 4},
  }, normal);
  GLAYINLINE_ParagraphOptions kept{};
  expect_among_empties({
      {"after a forced break and one", "aa\nbb", {{3, 3, 0}}, 3, 0, 1, 20, 1, 2},
      {"after a forced break, before one", "aa\nbb", {{3, 3, 0}}, 3, 0, 0, 20, 1, 0},
      {"after the last break and one", "aa\n", {{3, 3, 0}}, 3, 0, 1, 20, 1, 2},
      {"after the last break, before one", "aa\n", {{3, 3, 0}}, 3, 0, 0, 20, 1, 0},
  }, kept);
  GLAYINLINE_ParagraphOptions rtl = normal;
  rtl.direction = GFNT_BIDI_RTL;
  expect_among_empties({
      {"right to left, after one", "", {{0, 0, 0}}, 0, 0, 1, 10, 0, 8},
      {"right to left, before one", "", {{0, 0, 0}}, 0, 0, 0, 10, 0, 10},
      {"right to left in text, after one", "אבג", {{4, 4, 0}}, 4, 0, 1, 10, 0, 6},
      {"right to left in text, before one", "אבג", {{4, 4, 0}}, 4, 0, 0, 10, 0, 8},
  }, rtl);
  Half half;
  Para para("", {plain_span(half.font, 0)}, normal);
  ASSERT_EQ(para.lay(20 * half.ch), GLAYINLINE_OK);
  GLAYINLINE_Anchor anchor{};
  EXPECT_EQ(glayinline_layout_anchor(para.p, &para.layout, 0, 0, 1, &anchor), GLAYINLINE_ERR_INVALID)
      << "more boxes before it than there are";
}

namespace {

/** A centered ruby annotation over [start, end) of the paragraph, in letters half the size of its own. */
GLAYINLINE_Annotation ruby_over(const GLAYINLINE_TextSpan & span, size_t start, size_t end, const std::string & text) {
  GLAYINLINE_Annotation ruby{};

  ruby.base_start = start;
  ruby.base_end = end;
  ruby.kind = GLAYINLINE_ANNOTATION_RUBY;
  ruby.position = GLAYINLINE_ANNOTATION_OVER;
  ruby.style = span.style;
  ruby.style.size = span.style.size / 2;
  ruby.text = text.c_str();
  ruby.text_length = text.size();
  ruby.align = GLAYINLINE_ANNOTATION_ALIGN_CENTER;
  return ruby;
}

/** Where the annotation anchor at @p offset is on the one line of @p para, in characters of the paragraph's text. */
double in_ruby(Para & para, double ch, const std::vector<size_t> & path, size_t offset, size_t box = 0,
    size_t before = 0, size_t line = 0) {
  GLAYINLINE_Anchor anchor{};
  EXPECT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path.data(), path.size(), offset, box, before,
      &anchor), GLAYINLINE_OK);
  EXPECT_TRUE(anchor.shown);
  EXPECT_EQ(anchor.line, line);
  return anchor.position / ch;
}

}  // namespace

/* Where Firefox 158 puts an absolutely positioned box in an `rt` under `ruby-align: center`. Chromium 156 agrees in the
 * middle of the text and puts one at either end of it at that end of the column. */
TEST(LayoutAnchor, InARubyAnnotationItStandsInTheTextAsItWasSet) {
  Half half;
  const double ch = half.ch;
  const std::string base = "bbbbbbbb", rt = "aaaa", with_box = "aaaa";
  const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
  {
    const GLAYINLINE_Annotation ruby = ruby_over(span, 0, 8, rt);
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    EXPECT_NEAR(in_ruby(para, ch, {0}, 0), 3, 1e-6);
    EXPECT_NEAR(in_ruby(para, ch, {0}, 2), 4, 1e-6);
    EXPECT_NEAR(in_ruby(para, ch, {0}, 4), 5, 1e-6);
    GLAYINLINE_Anchor anchor{};
    const size_t path[] = {0, 0};
    ASSERT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 1, 2, 0, 0, &anchor), GLAYINLINE_OK);
    EXPECT_EQ(anchor.box.y, para.layout.lines[0].annotations[0].box.y) << "the track's box";
    EXPECT_EQ(anchor.box.height, para.layout.lines[0].annotations[0].box.height);
    EXPECT_FALSE(anchor.vertical);
    EXPECT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 2, 0, 0, 0, &anchor),
        GLAYINLINE_ERR_INVALID) << "no such nested annotation";
    EXPECT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 0, 0, 0, 0, &anchor),
        GLAYINLINE_ERR_INVALID);
    EXPECT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 1, 5, 0, 0, &anchor),
        GLAYINLINE_ERR_INVALID) << "past its text";
    EXPECT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 1, 0, 1, 1, &anchor),
        GLAYINLINE_ERR_INVALID) << "it has no box";
  }
  {
    /* An empty box in the annotation, of one of its characters of padding on each side. */
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 8, rt);
    GLAYINLINE_TextSpan half_size = span;
    half_size.style.size = span.style.size / 2;
    half_size.length = 2;
    const GLAYINLINE_TextSpan spans[] = {half_size, half_size};
    const GLAYINLINE_InlineBox box = box_of(half_size, 0, 2, 2, ch / 2, ch / 2);
    ruby.spans = spans;
    ruby.span_count = 2;
    ruby.boxes = &box;
    ruby.box_count = 1;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    EXPECT_NEAR(in_ruby(para, ch, {0}, 2, 0, 1), 4.5, 1e-6) << "after the box";
    EXPECT_NEAR(in_ruby(para, ch, {0}, 2, 0, 0), 3.5, 1e-6) << "before it";
    EXPECT_NEAR(in_ruby(para, ch, {0}, 2, 1, 1), 4, 1e-6) << "in it";
  }
  {
    /* Nothing but the out-of-flow box: the middle of the column. */
    const std::string x = "xbbbb";
    const GLAYINLINE_TextSpan whole = plain_span(half.font, x.size());
    const std::string nothing;
    const GLAYINLINE_Annotation ruby = ruby_over(whole, 1, 5, nothing);
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(x, {whole}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    const GLAYINLINE_Rect column = para.layout.lines[0].annotations[0].box;
    EXPECT_NEAR(column.x + column.width / 2, in_ruby(para, ch, {0}, 0) * ch, 1e-6);
  }
}

/* Chromium 156 and Firefox 158 both put an absolutely positioned box at either end of an `rt` under `ruby-align:
 * space-around` at that end of its column. */
TEST(LayoutAnchor, UnderSpaceAroundTheEndsOfAnAnnotationsTextAreTheEndsOfItsColumn) {
  Half half;
  const double ch = half.ch;
  const std::string base = "bbbbbbbb";
  const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
  for (const std::string & rt : {std::string("aaaa"), std::string("aa aa")}) {
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 8, rt);
    ruby.align = GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND;
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    EXPECT_NEAR(in_ruby(para, ch, {0}, 0), 0, 1e-6) << rt;
    EXPECT_NEAR(in_ruby(para, ch, {0}, rt.size()), 8, 1e-6) << rt;
    const double inside = in_ruby(para, ch, {0}, 1);
    EXPECT_GT(inside, 0.4) << rt;
    EXPECT_LT(inside, 8) << rt;

    GLAYINLINE_ParagraphOptions up = o;
    up.writing_mode = GLAYINLINE_WRITING_SIDEWAYS_LR;
    Para column(base, {span}, up);
    ASSERT_EQ(column.lay(20 * ch), GLAYINLINE_OK);
    GLAYINLINE_Anchor anchor{};
    const size_t path[] = {0};
    /* Read upward: the text's start is at the foot. */
    ASSERT_EQ(glayinline_layout_annotation_anchor(column.p, &column.layout, path, 1, 0, 0, 0, &anchor), GLAYINLINE_OK);
    EXPECT_NEAR((column.layout.height - anchor.position) / ch, 0, 1e-6) << rt;
    ASSERT_EQ(glayinline_layout_annotation_anchor(column.p, &column.layout, path, 1, rt.size(), 0, 0, &anchor),
        GLAYINLINE_OK);
    EXPECT_NEAR((column.layout.height - anchor.position) / ch, 8, 1e-6) << rt;
  }
  {
    const std::string rt = "אב";
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, 8, rt);
    ruby.align = GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &ruby;
    o.annotation_count = 1;
    o.direction = GFNT_BIDI_RTL;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    /* The line begins at the right, and so does the column on it. */
    const double left = para.layout.lines[0].offset / ch;
    EXPECT_NEAR(in_ruby(para, ch, {0}, 0), left + 8, 1e-6);
    EXPECT_NEAR(in_ruby(para, ch, {0}, rt.size()), left, 1e-6);
  }
}

TEST(LayoutAnchor, InAHiddenRubyItIsNotShown) {
  Half half;
  const std::string base = "bbbb", same = "cc";
  const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
  GLAYINLINE_Annotation ruby[] = {ruby_over(span, 0, 2, same), ruby_over(span, 2, 4, same)};
  ruby[0].text = base.c_str();
  ruby[0].text_length = 2; /* its base's own text: auto-hidden */
  GLAYINLINE_ParagraphOptions o{};
  o.annotations = ruby;
  o.annotation_count = 2;
  Para para(base, {span}, o);
  ASSERT_EQ(para.lay(20 * half.ch), GLAYINLINE_OK);
  for (size_t index = 0; index < 2; index++) {
    GLAYINLINE_Anchor anchor{};
    anchor.shown = index == 0;
    ASSERT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, &index, 1, 1, 0, 0, &anchor), GLAYINLINE_OK);
    EXPECT_EQ(anchor.shown, index == 1) << index;
  }
}

TEST(LayoutAnchor, InAnAnnotationThatIsMergedNestedBrokenOrUpright) {
  Half half;
  const double ch = half.ch;
  const std::string aa = "aa", bb = "bb";
  {
    /* Two merged: the second is named by its own index, and its offsets are in its own text. */
    const std::string base = "bbbbbbbb";
    const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
    GLAYINLINE_Annotation ruby[] = {ruby_over(span, 0, 4, aa), ruby_over(span, 4, 8, bb)};
    ruby[0].merge = ruby[1].merge = true;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = ruby;
    o.annotation_count = 2;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.lines[0].annotation_count, 1u) << "control: they are merged";
    const double start = in_ruby(para, ch, {0}, 0);
    EXPECT_NEAR(in_ruby(para, ch, {1}, 0), start + 1, 1e-6);
    EXPECT_NEAR(in_ruby(para, ch, {1}, 2), start + 2, 1e-6);
  }
  {
    /* A nested one: the path goes down to it. */
    const std::string base = "bbbbbbbb", inner = "aaaaaaaa";
    const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
    GLAYINLINE_Annotation outer = ruby_over(span, 0, 8, inner);
    GLAYINLINE_Annotation child = ruby_over(span, 0, 8, aa);
    child.style.size = span.style.size / 4;
    outer.children = &child;
    outer.child_count = 1;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = &outer;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.lines[0].annotations[0].child_count, 1u);
    const GLAYINLINE_Rect track = para.layout.lines[0].annotations[0].children[0].box;
    const double at = in_ruby(para, ch, {0, 0}, 1);
    EXPECT_NEAR(at, track.x / ch + track.width / ch / 2, 1e-6) << "the middle of two letters centered";
  }
  {
    /* Broken with its base: each place is on the piece that has it. */
    const std::string base = "bbbb bbbb", rt = "aaaa aaaa";
    const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
    const GLAYINLINE_Annotation ruby = ruby_over(span, 0, 9, rt);
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(5 * ch), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    EXPECT_NEAR(in_ruby(para, ch, {0}, 2, 0, 0, 0), 2, 1e-6);
    EXPECT_NEAR(in_ruby(para, ch, {0}, 7, 0, 0, 1), 2, 1e-6);
  }
  {
    /* In a column the position is a y. */
    const std::string base = "bbbbbbbb", rt = "aaaa";
    const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
    const GLAYINLINE_Annotation ruby = ruby_over(span, 0, 8, rt);
    GLAYINLINE_ParagraphOptions o{};
    o.writing_mode = GLAYINLINE_WRITING_SIDEWAYS_LR;
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    GLAYINLINE_Anchor anchor{};
    const size_t path[] = {0};
    ASSERT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 1, 1, 0, 0, &anchor), GLAYINLINE_OK);
    EXPECT_TRUE(anchor.vertical);
    /* Read upward: from the foot, past the 3 characters before the column's text and 1/2 of its own letters. */
    EXPECT_NEAR((para.layout.height - anchor.position) / ch, 3.5, 1e-6);
  }
  {
    /* Between characters the annotation is a column in a row, and an emphasis mark has no text to stand in. */
    const std::string base = "bbbb", rt = "aa", mark = "a";
    const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
    GLAYINLINE_Annotation both[] = {ruby_over(span, 0, 4, rt), ruby_over(span, 0, 4, mark)};
    both[0].position = GLAYINLINE_ANNOTATION_INTER_CHARACTER;
    both[1].kind = GLAYINLINE_ANNOTATION_EMPHASIS;
    both[1].mark_kind = GLAYINLINE_EMPHASIS_MARK_STRING;
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = both;
    o.annotation_count = 2;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(20 * ch), GLAYINLINE_OK);
    GLAYINLINE_Anchor start{}, end{};
    const size_t path[] = {0}, emphasis[] = {1};
    ASSERT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 1, 0, 0, 0, &start), GLAYINLINE_OK);
    ASSERT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 1, 2, 0, 0, &end), GLAYINLINE_OK);
    EXPECT_TRUE(start.vertical);
    EXPECT_NEAR((end.position - start.position) / ch, 1, 1e-6) << "two half-size characters down";
    EXPECT_NEAR((start.position + end.position) / 2, start.box.y + start.box.height / 2, 1e-6);
    EXPECT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, emphasis, 1, 0, 0, 0, &start),
        GLAYINLINE_ERR_INVALID);
  }
  {
    /* A line that was cut off has no annotation to stand in. */
    const std::string base = "bb bbbb", rt = "aa";
    const GLAYINLINE_TextSpan span = plain_span(half.font, base.size());
    const GLAYINLINE_Annotation ruby = ruby_over(span, 3, 7, rt);
    GLAYINLINE_ParagraphOptions o{};
    o.white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE;
    o.max_lines = 1;
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    ASSERT_EQ(para.lay(4 * ch), GLAYINLINE_OK);
    GLAYINLINE_Anchor anchor{};
    const size_t path[] = {0};
    ASSERT_EQ(glayinline_layout_annotation_anchor(para.p, &para.layout, path, 1, 1, 0, 0, &anchor), GLAYINLINE_OK);
    EXPECT_FALSE(anchor.shown);
  }
}

TEST(LayoutParagraph, AnEmptyRightToLeftParagraphIsARightToLeftLine) {
  Font font({'a'});
  GLAYINLINE_ParagraphOptions o{};
  o.direction = GFNT_BIDI_RTL;
  Para para("", {plain_span(font, 0)}, o);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(20), GLAYINLINE_OK);
  EXPECT_TRUE(para.layout.lines[0].rtl);
  EXPECT_EQ(para.layout.lines[0].offset, 20.0) << "it begins at the right";
}

namespace {

/** What a paragraph's first line looks like from outside: where each kept character is, and what a point on it hits. */
struct Seen {
  double extent = 0;
  std::vector<double> carets;   // before each kept character, and at the end
  std::vector<size_t> hits;     // the offsets a point in each character's first quarter gives, as indices of `kept`
  std::vector<size_t> widths;   // the selection rectangles each character gives
};

/** @p kept: the byte offsets of the characters that collapsing leaves. */
Seen seen(const std::string & text, const std::vector<size_t> & kept, const std::vector<GLAYINLINE_TextSpan> & spans,
    const GLAYINLINE_ParagraphOptions & o, double width = GLAYINLINE_UNBOUNDED) {
  Seen out;
  Para para(text, spans, o);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  if (para.created != GLAYINLINE_OK || para.lay(width) != GLAYINLINE_OK) return out;
  out.extent = para.layout.lines[0].extent;
  std::vector<size_t> at = kept;
  at.push_back(text.size());
  for (size_t offset : at) {
    GLAYINLINE_Caret caret{};
    EXPECT_EQ(glayinline_layout_caret(para.p, &para.layout, offset, GLAYINLINE_AFFINITY_DOWNSTREAM, &caret), GLAYINLINE_OK);
    out.carets.push_back(caret.x);
  }
  for (size_t i = 0; i < kept.size(); ++i) {
    GLAYINLINE_Hit hit{};
    EXPECT_EQ(glayinline_layout_hit_test(para.p, &para.layout, out.carets[i] + (out.carets[i + 1] - out.carets[i]) / 4,
                  para.layout.lines[0].box.y + 1, &hit), GLAYINLINE_OK);
    out.hits.push_back(static_cast<size_t>(std::find(kept.begin(), kept.end(), hit.offset) - kept.begin()));
    GLAYINLINE_Rect rects[4]{};
    size_t count = 0;
    EXPECT_EQ(glayinline_layout_range_rects(para.p, &para.layout, kept[i], at[i + 1], rects, 4, &count), GLAYINLINE_OK);
    EXPECT_EQ(count, 1u);
    out.widths.push_back(static_cast<size_t>(rects[0].width));
  }
  return out;
}

/** 'A', 'V', the space, two Hebrew letters and two ideographs, with one pair kerned by a tenth of an em. */
Font kerned_font(uint16_t first, uint16_t second, GFNT_Tag script = GFNT_TAG('D', 'F', 'L', 'T')) {
  return Font({'A', 'V', ' ', 0x5D0, 0x5D1, 0x4E00, 0x4E8C}, false, 0, 0, {},
      {{GFNT_TAG('G', 'P', 'O', 'S'), one_kern(first, second, -100, script)}});
}

GLAYINLINE_ParagraphOptions collapsing(GLAYINLINE_WhiteSpaceCollapse how = GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE) {
  GLAYINLINE_ParagraphOptions o{};
  o.white_space_collapse = how;
  return o;
}

}  // namespace

TEST(LayoutCollapsedShaping, ARunOfSpacesKernsAsTheOneItLeaves) {
  // CSS Text 3, 4.1.1: white space is collapsed before the text is set, so four spaces are the one that stays.
  Font font = kerned_font(3, 2);   // the space before 'V'
  const double kern = kSize / 10;
  const Seen one = seen("A V", {0, 1, 2}, {plain_span(font, 3)}, collapsing());
  EXPECT_NEAR(one.extent, 2 * kLetter + kSpace - kern, 1);
  EXPECT_EQ(one.hits, (std::vector<size_t>{0, 1, 2}));
  for (const std::string & gap : {std::string("    "), std::string(" \n\t "), std::string(200, ' ')}) {
    const std::string text = "A" + gap + "V";
    const Seen many = seen(text, {0, 1, text.size() - 1}, {plain_span(font, text.size())}, collapsing());
    EXPECT_EQ(many.extent, one.extent);
    EXPECT_EQ(many.carets, one.carets);
    EXPECT_EQ(many.hits, one.hits);
    EXPECT_EQ(many.widths, one.widths);
    // A place among the removed spaces is where the text after them starts.
    Para para(text, {plain_span(font, text.size())}, collapsing());
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    GLAYINLINE_Caret caret{};
    ASSERT_EQ(glayinline_layout_caret(para.p, &para.layout, 3, GLAYINLINE_AFFINITY_DOWNSTREAM, &caret), GLAYINLINE_OK);
    EXPECT_EQ(caret.x, one.carets[2]);
  }
  // White space before and after the text, and between two boxes of one style.
  const std::string around = "  A \n V  ";
  const Seen trimmed = seen(around, {2, 3, 6}, {plain_span(font, 5), plain_span(font, 4)}, collapsing());
  EXPECT_EQ(std::vector<double>(trimmed.carets.begin(), trimmed.carets.begin() + 3),
      std::vector<double>(one.carets.begin(), one.carets.begin() + 3));
  // Spaces that are kept are each set, and only the last is beside the 'V'.
  const Seen kept = seen("A  V", {0, 1, 2, 3}, {plain_span(font, 4)}, collapsing(GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE));
  EXPECT_NEAR(kept.extent, one.extent + kSpace, 1);
}

TEST(LayoutCollapsedShaping, RightToLeftTextKernsAcrossTheCollapsedRun) {
  Font font = kerned_font(3, 4, GFNT_TAG('h', 'e', 'b', 'r'));   // the space before alef
  GLAYINLINE_ParagraphOptions o = collapsing();
  o.direction = GFNT_BIDI_RTL;
  const std::string bet = "\xD7\x91", alef = "\xD7\x90";
  const Seen one = seen(bet + " " + alef, {0, 2, 3}, {plain_span(font, 5)}, o);
  const Seen many = seen(bet + "    " + alef, {0, 2, 6}, {plain_span(font, 8)}, o);
  const Seen none = seen(alef + " " + bet, {0, 2, 3}, {plain_span(font, 5)}, o);
  EXPECT_LT(one.extent, none.extent) << "the pair is kerned";
  EXPECT_EQ(many.extent, one.extent);
  EXPECT_EQ(many.carets, one.carets);
  EXPECT_EQ(many.hits, one.hits);
  EXPECT_EQ(many.widths, one.widths);
}

TEST(LayoutCollapsedShaping, ARemovedSegmentBreakIsNotBetweenTheTwoItStoodBetween) {
  // Between two ideographs a segment break is removed (CSS Text 3, 4.1.3), so they are neighbours.
  Font font = kerned_font(6, 7);
  const std::string one = "\xE4\xB8\x80", two = "\xE4\xBA\x8C";
  const Seen joined = seen(one + two, {0, 3}, {plain_span(font, 6)}, collapsing());
  const Seen broken = seen(one + "\n  " + two, {0, 6}, {plain_span(font, 9)}, collapsing());
  EXPECT_NEAR(joined.extent, 2 * kLetter - kSize / 10, 1);
  EXPECT_EQ(broken.extent, joined.extent);
  EXPECT_EQ(broken.carets, joined.carets);
  EXPECT_EQ(broken.hits, joined.hits);

  // A line broken there has each side shaped on its own, as between the two alone.
  Para cut(one + "\n  " + two, {plain_span(font, 9)}, collapsing());
  ASSERT_EQ(cut.lay(kLetter), GLAYINLINE_OK);
  ASSERT_EQ(cut.layout.line_count, 2u);
  EXPECT_EQ(cut.layout.lines[0].extent, kLetter) << "no pair to kern at the line's end";
  EXPECT_EQ(cut.layout.lines[1].extent, kLetter);

  // What is shaped again reaches back over the removed break, to where the text may be cut.
  Font chain = kerned_font(6, 6);
  Para reach(one + "\n" + one + one, {plain_span(chain, 10)}, collapsing());
  ASSERT_EQ(reach.lay(2 * kLetter), GLAYINLINE_OK);
  ASSERT_EQ(reach.layout.line_count, 2u);
  EXPECT_EQ(reach.layout.lines[0].extent, 2 * kLetter - kSize / 10) << "one pair is left on the line";
  EXPECT_EQ(reach.layout.lines[1].extent, kLetter);

  // In a column the removed break takes the way up of the text it is in, and does not divide it.
  GLAYINLINE_ParagraphOptions column = collapsing();
  column.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
  Para down(one + "\n" + two, {plain_span(font, 7)}, column);
  ASSERT_EQ(down.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(down.layout.lines[0].run_count, 1u);
}

TEST(LayoutCollapsedShaping, ALigatureFormsAcrossDiscardedWhiteSpace) {
  Fixture font;
  const GFNT_Face * faces[1] = {font.face};
  GLAYINLINE_TextSpan span{};
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = kSize;
  const GLAYINLINE_ParagraphOptions discard = collapsing(GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD);
  span.length = 2;
  const Seen joined = seen("fi", {0, 1}, {span}, discard);
  span.length = 5;
  const Seen apart = seen("f \n i", {0, 4}, {span}, discard);
  EXPECT_EQ(apart.extent, joined.extent);
  EXPECT_EQ(apart.carets, joined.carets) << "the ligature is divided in two, not among what was removed";
  EXPECT_EQ(apart.hits, joined.hits);
  Para para("f \n i", {span}, discard);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(line_glyphs(para.layout).size(), 1u);
}

TEST(LayoutCollapsedShaping, AFeaturesRangeStaysOnItsCharacters) {
  Font font({'a', 'c', ' '}, false, 0, 0, {},
      {{GFNT_TAG('G', 'S', 'U', 'B'), single_substitution(GFNT_TAG('s', 's', '0', '1'), 1, 2)}});
  const GFNT_ShapeFeature last{GFNT_TAG('s', 's', '0', '1'), 1, 4, 5}, gone{GFNT_TAG('s', 's', '0', '1'), 1, 2, 4};
  auto glyphs = [&](const GFNT_ShapeFeature & feature, bool by_face) {
    const GFNT_ShapeFeature * lists[1] = {&feature};
    const size_t counts[1] = {1};
    GLAYINLINE_TextSpan span = plain_span(font, 6);
    span.style.features = &feature;
    span.style.feature_count = 1;
    if (by_face) {
      span.style.face_features = lists;
      span.style.face_feature_counts = counts;
    }
    Para para("a   aa", {span}, collapsing());
    std::vector<uint32_t> out;
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    for (size_t r = 0; r < para.layout.lines[0].run_count; r++) {
      const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[r];
      for (size_t g = 0; g < run.glyph_count; g++) out.push_back(run.glyphs[g].glyph);
    }
    return out;
  };
  for (bool by_face : {false, true}) {
    EXPECT_EQ(glyphs(last, by_face), (std::vector<uint32_t>{1, 3, 3, 3, 2, 1}));
    EXPECT_EQ(glyphs(gone, by_face), (std::vector<uint32_t>{1, 3, 3, 3, 1, 1}));
  }
}

TEST(LayoutCollapsedShaping, AFaceWithNoSpaceShowsNothingForARemovedOne) {
  Font ideographs({0x4E00, 0x4E8C}), space({' '});
  const std::vector<const GFNT_Face *> faces = {ideographs.face, space.face};
  Para para("\xE4\xB8\x80\n\xE4\xBA\x8C", faces, collapsing());
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.lines[0].extent, 2 * kLetter);
  for (size_t r = 0; r < para.layout.lines[0].run_count; r++) {
    const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[r];
    for (size_t g = 0; g < run.glyph_count; g++) EXPECT_NE(run.glyphs[g].glyph, 0u);
  }
}

TEST(LayoutCollapsedShaping, ARemovedSpaceIsNoJustificationOpportunity) {
  Font font = kerned_font(3, 2);
  GLAYINLINE_ParagraphOptions o = collapsing();
  o.align = GLAYINLINE_ALIGN_JUSTIFY;
  o.align_last = GLAYINLINE_ALIGN_LAST_JUSTIFY;
  const Seen one = seen("A V A", {0, 1, 2, 3, 4}, {plain_span(font, 5)}, o, 8 * kLetter);
  const Seen many = seen("A    V A", {0, 1, 5, 6, 7}, {plain_span(font, 8)}, o, 8 * kLetter);
  EXPECT_EQ(one.extent, 8 * kLetter);
  EXPECT_EQ(many.extent, one.extent);
  EXPECT_EQ(many.carets, one.carets) << "each gap takes half of the room";
}

TEST(LayoutCollapsedShaping, ARemovedSpaceTakesNoRoomInARubyBase) {
  // A base narrower than its annotation is spread at its justification opportunities, which a removed space is not.
  Font font({0x4E00, 0x4E8C, 'A', 'B', ' '});
  auto places = [&](const std::string & base) {
    const GLAYINLINE_TextSpan span = plain_span(font, base.size());
    GLAYINLINE_Annotation ruby = ruby_over(span, 0, base.size(), "ABABAB", GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND);
    GLAYINLINE_ParagraphOptions o = collapsing();
    o.annotations = &ruby;
    o.annotation_count = 1;
    Para para(base, {span}, o);
    std::vector<double> out;
    EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[0];
    out.push_back(run.glyphs[0].x);
    out.push_back(run.glyphs[run.glyph_count - 1].x);
    return out;
  };
  EXPECT_EQ(places("A A"), (std::vector<double>{0.875 * kLetter, 4.125 * kLetter}));
  EXPECT_EQ(places("A    A"), places("A A"));
  EXPECT_EQ(places("\xE4\xB8\x80\n \xE4\xBA\x8C"), places("\xE4\xB8\x80\xE4\xBA\x8C"));
}

TEST(LayoutCollapsedShaping, ARemovedSpaceTakesNoSpacing) {
  Font font = kerned_font(3, 2);
  GLAYINLINE_TextSpan span = plain_span(font, 6);
  span.style.letter_spacing = 16;
  Para para("A    V", {span}, collapsing());
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const GLAYINLINE_LineRun & run = para.layout.lines[0].runs[0];
  ASSERT_EQ(run.glyph_count, 6u) << "each removed space can still be named";
  for (size_t g = 2; g < 5; g++) {
    EXPECT_EQ(run.glyphs[g].cluster, g);
    EXPECT_EQ(run.glyphs[g].advance, 0);
    EXPECT_EQ(run.glyphs[g].natural_advance, 0);
  }
}

TEST(LayoutCollapsedShaping, EveryAllocationMayFail) {
  Font font = kerned_font(3, 2);
  const std::string text = " A   V\n A";
  const GFNT_ShapeFeature on{GFNT_TAG('k', 'e', 'r', 'n'), 1, 0, 6};
  const GFNT_ShapeFeature * lists[1] = {&on};
  const size_t counts[1] = {1};
  GLAYINLINE_TextSpan span = plain_span(font, text.size());
  span.style.features = &on;
  span.style.feature_count = 1;
  span.style.face_features = lists;
  span.style.face_feature_counts = counts;
  const GLAYINLINE_ParagraphOptions o = collapsing();
  size_t requests = 1;
  for (size_t fail = static_cast<size_t>(-1); fail == static_cast<size_t>(-1) || fail < requests; ++fail) {
    glayinlinetest::FailingAllocator failing(fail);
    GLAYINLINE_Paragraph * p = nullptr;
    const GLAYINLINE_Result r = glayinlinetest::create_in_64ths(text.data(), text.size(), &span, 1, &o, failing.get(), &p,
        nullptr);
    EXPECT_EQ(r, failing.failed() ? GLAYINLINE_ERR_OOM : GLAYINLINE_OK) << "request " << fail;
    if (fail == static_cast<size_t>(-1)) requests = failing.requests();
    glayinline_paragraph_free(p);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
  EXPECT_GT(requests, 1u);
}
