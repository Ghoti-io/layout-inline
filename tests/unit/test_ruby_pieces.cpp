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
 * Ruby whose base is divided by a soft wrap (css-ruby-1, "Breaking Within Bases"). Each line's piece of a base, with its
 * piece of each annotation, is a ruby of its own, so a line is held to the same pieces set as a paragraph by themselves:
 * its width, where each glyph is, and where the annotations are. The division of the annotations and the choice of the
 * break are done again here from their description, not asked of the library.
 */

#include "test_helpers.h"
#include "sfnt_builder.h"

#include <ghoti.io/font/blob.h>
#include <ghoti.io/layout-inline/layout.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace {

/** A font of 1000 units per em with 'A' to 'F' and the space, each of its own width. */
struct Font {
  std::vector<uint8_t> bytes;
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;

  Font() {
    const std::vector<std::pair<uint16_t, uint16_t>> chars = {
        {' ', 250}, {'A', 440}, {'B', 510}, {'C', 630}, {'D', 370}, {'E', 590}, {'F', 460}};
    std::vector<glayinlinetest::Segment4> segments;
    std::vector<std::pair<uint16_t, int16_t>> metrics = {{500, 0}};
    for (const auto & c : chars) {
      segments.push_back({c.first, c.first, static_cast<int16_t>(metrics.size() - c.first), {}});
      metrics.push_back({c.second, 0});
    }
    segments.push_back({0xFFFF, 0xFFFF, 1, {}});
    const uint16_t glyphs = static_cast<uint16_t>(metrics.size());
    bytes = glayinlinetest::build_sfnt(GFNT_FLAVOUR_TRUETYPE,
        {{GFNT_TAG('h', 'e', 'a', 'd'), glayinlinetest::build_head(1000, 0)},
            {GFNT_TAG('h', 'h', 'e', 'a'), glayinlinetest::build_hhea(800, -200, 0, glyphs)},
            {GFNT_TAG('h', 'm', 't', 'x'), glayinlinetest::build_hmtx(metrics)},
            {GFNT_TAG('m', 'a', 'x', 'p'), glayinlinetest::build_maxp(glyphs)},
            {GFNT_TAG('c', 'm', 'a', 'p'),
                glayinlinetest::build_cmap({{3, 1, glayinlinetest::build_cmap_format4(segments)}})}});
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(), GFNT_BLOB_BORROWED, nullptr, nullptr, &blob, nullptr),
        GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, nullptr), GFNT_OK);
  }
  Font(const Font &) = delete;
  Font & operator=(const Font &) = delete;
  ~Font() {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
  }
};

constexpr double kSize = 100;

struct Ruby {
  size_t start, end;
  std::string text;
  GLAYINLINE_AnnotationAlign align;
  GLAYINLINE_AnnotationPosition position = GLAYINLINE_ANNOTATION_OVER;
  GLAYINLINE_RubyOverhang overhang = GLAYINLINE_RUBY_OVERHANG_NONE;
  bool stands_in = false;   // for none of the annotation, narrower than any base: what is beside it still is a base
};

struct Set {
  std::string text;
  std::vector<Ruby> rubies;
  bool letters = false;   // word-break: break-all
  bool anywhere = false;  // overflow-wrap: anywhere
  bool rtl = false;       // the paragraph's, and all its letters are overridden to it
};

struct Para {
  const GFNT_Face * faces[1];
  Set set;
  GLAYINLINE_Paragraph * p = nullptr;
  GLAYINLINE_Layout layout{};
  GLAYINLINE_Result created;

  Para(const Font & font, Set given) : faces{font.face}, set(std::move(given)) {
    GLAYINLINE_TextSpan span{};
    span.style.faces = faces;
    span.style.face_count = 1;
    span.style.size = kSize;
    if (set.rtl) {
      span.style.unicode_bidi = GLAYINLINE_UNICODE_BIDI_OVERRIDE;
      span.style.direction = GLAYINLINE_SPAN_DIRECTION_RTL;
    }
    std::vector<GLAYINLINE_Annotation> notes;
    for (const Ruby & r : set.rubies) {
      GLAYINLINE_Annotation a{};
      a.base_start = r.start;
      a.base_end = r.end;
      a.kind = GLAYINLINE_ANNOTATION_RUBY;
      a.position = r.position;
      a.style = span.style;
      a.style.size = kSize / 2;
      a.text = r.text.data();
      a.text_length = r.text.size();
      a.align = r.align;
      a.overhang = r.overhang;
      notes.push_back(a);
    }
    /* A base is isolated from the text around it, so each is a span of its own, as is what is between them. */
    std::vector<GLAYINLINE_TextSpan> spans;
    std::vector<size_t> bounds = {0, set.text.size()};
    for (const Ruby & r : set.rubies) bounds.insert(bounds.end(), {r.start, r.end});
    std::sort(bounds.begin(), bounds.end());
    for (size_t i = 1; i < bounds.size(); i++) {
      span.length = bounds[i] - bounds[i - 1];
      if (span.length) spans.push_back(span);
    }
    GLAYINLINE_ParagraphOptions o{};
    o.annotations = notes.data();
    o.annotation_count = notes.size();
    o.direction = set.rtl ? GFNT_BIDI_RTL : GFNT_BIDI_LTR;
    if (set.letters) o.word_break = GLAYINLINE_WORD_BREAK_BREAK_ALL;
    if (set.anywhere) o.overflow_wrap = GLAYINLINE_OVERFLOW_WRAP_ANYWHERE;
    created = glayinline_paragraph_create(set.text.data(), set.text.size(), spans.data(), spans.size(), &o, nullptr, &p, nullptr);
  }
  Para(const Para &) = delete;
  Para & operator=(const Para &) = delete;
  ~Para() {
    glayinline_layout_free(&layout);
    glayinline_paragraph_free(p);
  }
  GLAYINLINE_Result lay(double width) {
    glayinline_layout_free(&layout);
    return glayinline_paragraph_layout(p, width, &layout, nullptr);
  }
};

/**
 * Where the text of @p r is divided where its base is at @p at: at the nearest share, after a space, or after any letter
 * where @p letters (it is broken as the paragraph is), or at its start or end.
 */
size_t divided(const Ruby & r, size_t at, bool letters) {
  const size_t n = r.text.size(), base = r.end - r.start;
  if (at <= r.start) return 0;
  if (at >= r.end) return n;
  size_t best = 0;
  auto off = [&](size_t cut) {
    const size_t here = cut * base, want = (at - r.start) * n;
    return here > want ? here - want : want - here;
  };
  for (size_t cut = 1; cut <= n; cut++) {
    if (cut < n && !((letters || r.text[cut - 1] == ' ') && r.text[cut] != ' ')) continue;
    if (off(cut) <= off(best)) best = cut;
  }
  return best;
}

std::string without_last_spaces(std::string s) {
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

/** What is on the line of bytes [@p start, @p end) of @p whole, as a paragraph of its own. */
Set pieces(const Set & whole, size_t start, size_t end) {
  Set out = whole;
  out.letters = out.anywhere = false;
  out.text = without_last_spaces(whole.text.substr(start, end - start));
  out.rubies.clear();
  for (Ruby r : whole.rubies) {
    const size_t lo = std::max(start, r.start), hi = std::min(end, r.end);
    if (lo >= hi) continue;
    const size_t from = divided(r, lo, whole.letters), to = divided(r, hi, whole.letters);
    r.text = without_last_spaces(r.text.substr(from, to - from));
    if (lo != r.start || hi != r.end) r.overhang = GLAYINLINE_RUBY_OVERHANG_NONE;
    r.start = lo - start;
    r.end = std::min(hi - start, out.text.size());
    r.stands_in = r.text.empty();
    if (r.stands_in) r.text = "E";
    if (r.end > r.start) out.rubies.push_back(r);
  }
  return out;
}

struct Seen {
  double extent = 0;
  std::vector<double> glyphs;
  std::vector<double> notes;
};

void see(const GLAYINLINE_LineRun * runs, size_t count, const std::string & text, double from, std::vector<double> * out) {
  for (size_t r = 0; r < count; r++) {
    for (size_t g = 0; g < runs[r].glyph_count; g++) {
      if (text[runs[r].glyphs[g].cluster] != ' ') out->push_back(runs[r].glyphs[g].x - from);
    }
  }
}

/** What line @p line shows, from the left end of its content in a line @p width wide. */
Seen seen(const Para & para, size_t line, double width) {
  const GLAYINLINE_Line & l = para.layout.lines[line];
  Seen out;
  const double from = para.set.rtl ? width - l.extent : 0;
  out.extent = l.extent;
  see(l.runs, l.run_count, para.set.text, from, &out.glyphs);
  for (size_t a = 0; a < l.annotation_count; a++) {
    if (para.set.rubies[l.annotations[a].annotation_index].stands_in) continue;
    see(l.annotations[a].runs, l.annotations[a].run_count, para.set.rubies[l.annotations[a].annotation_index].text,
        from, &out.notes);
  }
  return out;
}

void expect_near(const std::vector<double> & a, const std::vector<double> & b, const char * what) {
  ASSERT_EQ(a.size(), b.size()) << what;
  for (size_t i = 0; i < a.size(); i++) EXPECT_NEAR(a[i], b[i], 0.02) << what << " " << i;
}

double width_of(const Font & font, const Set & set) {
  Para para(font, set);
  EXPECT_EQ(para.created, GLAYINLINE_OK);
  EXPECT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  return para.layout.line_count ? para.layout.lines[0].extent : 0;
}

struct Counted {
  int divided = 0;
};

/** Lay @p set out at @p width and hold every line to its pieces, and every break to the ones that were possible. */
void check(const Font & font, const Set & set, double width, Counted * counted) {
  Para para(font, set), broken(font, set);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(width), GLAYINLINE_OK);
  /* A line in no room ends wherever one can. */
  ASSERT_EQ(broken.lay(0), GLAYINLINE_OK);
  std::vector<size_t> ends;
  double widest = 0;
  for (size_t i = 0; i < broken.layout.line_count; i++) {
    ends.push_back(broken.layout.lines[i].end);
    widest = std::max(widest, broken.layout.lines[i].extent);
  }
  double min = 0;
  ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
  EXPECT_NEAR(min, widest, 0.02) << "min-content is the widest of the lines in no room";
  for (size_t i = 0; i < para.layout.line_count; i++) {
    const size_t start = para.layout.lines[i].start, end = para.layout.lines[i].end;
    SCOPED_TRACE(::testing::Message() << "line " << i << " [" << start << ", " << end << ")");
    const Set own = pieces(set, start, end);
    Para one(font, own);
    ASSERT_EQ(one.created, GLAYINLINE_OK);
    ASSERT_EQ(one.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(one.layout.line_count, 1u);
    const Seen is = seen(para, i, width), should = seen(one, 0, one.layout.lines[0].extent);
    EXPECT_NEAR(is.extent, should.extent, 0.02);
    /* Two bases cut to the same piece are still one in the other, each spread by itself; the model has them as one base. */
    if (own.rubies.size() == 2 && (set.rubies[0].start != set.rubies[1].start || set.rubies[0].end != set.rubies[1].end)
        && own.rubies[0].start == own.rubies[1].start
        && own.rubies[0].end == own.rubies[1].end) continue;
    expect_near(is.glyphs, should.glyphs, "glyph");
    expect_near(is.notes, should.notes, "annotation glyph");
    for (const Ruby & r : set.rubies) {
      if ((start > r.start && start < r.end) || (end > r.start && end < r.end)) counted->divided++;
    }
    /* The last place to end that fits, one that overflow-wrap makes only where no other does; or the first of all. */
    size_t fits = 0, fits_unasked = 0, first = 0;
    for (size_t at : ends) {
      if (at <= start) continue;
      if (!first) first = at;
      if (width_of(font, pieces(set, start, at)) > width + 1e-6) continue;
      const bool unasked = !set.anywhere || at == set.text.size() || (set.text[at - 1] == ' ' && set.text[at] != ' ');
      (unasked ? fits_unasked : fits) = at;
    }
    EXPECT_EQ(end, fits_unasked ? fits_unasked : fits ? fits : first);
  }
}

/** Words of the three letters from @p letter on: an annotation that is its base's text again would be hidden. */
std::string random_text(std::mt19937 & random, size_t length, int spaces, char letter = 'A') {
  std::string out;
  for (size_t i = 0; i < length; i++) {
    const bool space = i && i + 1 < length && out.back() != ' ' && static_cast<int>(random() % 100) < spaces;
    out += space ? ' ' : static_cast<char>(letter + random() % 3);
  }
  return out;
}

}  // namespace

TEST(RubyPieces, EachPieceIsARubyOfItsOwn) {
  Font font;
  Counted counted;
  std::mt19937 random(20261224);
  for (int round = 0; round < 600; round++) {
    Set set;
    const size_t before = random() % 5, base = 2 + random() % 10, after = random() % 5;
    set.text = random_text(random, before, 20) + random_text(random, base, 30) + random_text(random, after, 20);
    set.letters = random() % 2;
    set.anywhere = !set.letters && random() % 2;
    const int levels = 1 + random() % 2;
    for (int l = 0; l < levels; l++) {
      set.rubies.push_back({before, before + base, random_text(random, 2 + random() % 30, 25, 'D'),
          static_cast<GLAYINLINE_AnnotationAlign>(random() % 4),
          l ? GLAYINLINE_ANNOTATION_UNDER : GLAYINLINE_ANNOTATION_OVER});
    }
    if (levels == 2) set.rubies[1].align = set.rubies[0].align;
    const double width = 40 + random() % 900;
    SCOPED_TRACE(::testing::Message() << "round " << round << " '" << set.text << "' [" << before << ", " << before + base
                                      << ") '" << set.rubies[0].text << "' '" << (levels == 2 ? set.rubies[1].text : "")
                                      << "' align " << set.rubies[0].align << " letters " << set.letters << " anywhere "
                                      << set.anywhere << " width " << width);
    check(font, set, width, &counted);
    if (HasFailure()) return;
  }
  EXPECT_GT(counted.divided, 300);
}

// Two bases side by side in text they may hang over: a whole one hangs, a piece does not, and a line that starts, ends, or
// both, in a base takes nothing for it from its neighbors.
TEST(RubyPieces, ADividedBaseHangsOverNothing) {
  Font font;
  Counted counted;
  std::mt19937 random(7);
  for (int round = 0; round < 600; round++) {
    Set set;
    set.letters = random() % 2;
    set.anywhere = !set.letters && random() % 2;
    set.rtl = random() % 3 == 0;
    for (int part = 0; part < 2; part++) {
      set.text += random_text(random, random() % 4, 20);
      const size_t start = set.text.size(), base = 1 + random() % 7;
      set.text += random_text(random, base, 30);
      set.rubies.push_back({start, start + base, random_text(random, 2 + random() % 24, 25, 'D'),
          static_cast<GLAYINLINE_AnnotationAlign>(random() % 4), GLAYINLINE_ANNOTATION_OVER,
          static_cast<GLAYINLINE_RubyOverhang>(random() % 3)});
    }
    set.text += random_text(random, random() % 4, 20);
    const double width = 40 + random() % 900;
    SCOPED_TRACE(::testing::Message() << "round " << round << " '" << set.text << "' [" << set.rubies[0].start << ", "
                                      << set.rubies[0].end << ") '" << set.rubies[0].text << "' align " << set.rubies[0].align
                                      << " hangs " << set.rubies[0].overhang << " [" << set.rubies[1].start << ", "
                                      << set.rubies[1].end << ") '" << set.rubies[1].text << "' align " << set.rubies[1].align
                                      << " hangs " << set.rubies[1].overhang << " letters " << set.letters << " anywhere "
                                      << set.anywhere << " rtl " << set.rtl << " width " << width);
    check(font, set, width, &counted);
    if (HasFailure()) return;
  }
  EXPECT_GT(counted.divided, 300);
}

// A ruby in a base: the room of the inner one is content of the outer, whichever of the two a line divides.
TEST(RubyPieces, ABaseInABaseIsDividedWithIt) {
  Font font;
  Counted counted;
  std::mt19937 random(11);
  for (int round = 0; round < 600; round++) {
    Set set;
    set.letters = random() % 2;
    set.anywhere = !set.letters && random() % 2;
    set.rtl = random() % 3 == 0;
    set.text = random_text(random, random() % 4, 20);
    const size_t outer = set.text.size();
    set.text += random_text(random, random() % 4, 20);
    const size_t inner = set.text.size(), length = 1 + random() % 6;
    set.text += random_text(random, length, 30);
    const size_t second = set.text.size();
    set.text += random_text(random, random() % 5, 20);
    const size_t end = set.text.size();
    set.text += random_text(random, random() % 4, 20);
    if (end - outer == length) continue;
    set.rubies.push_back({outer, end, random_text(random, 2 + random() % 30, 25, 'D'),
        static_cast<GLAYINLINE_AnnotationAlign>(random() % 4), GLAYINLINE_ANNOTATION_UNDER});
    set.rubies.push_back({inner, second, random_text(random, 2 + random() % 20, 25, 'D'),
        static_cast<GLAYINLINE_AnnotationAlign>(random() % 4)});
    const double width = 40 + random() % 900;
    SCOPED_TRACE(::testing::Message() << "round " << round << " '" << set.text << "' [" << outer << ", " << end << ") '"
                                      << set.rubies[0].text << "' align " << set.rubies[0].align << " [" << inner << ", "
                                      << second << ") '" << set.rubies[1].text << "' align " << set.rubies[1].align
                                      << " letters " << set.letters << " anywhere " << set.anywhere << " rtl " << set.rtl
                                      << " width " << width);
    check(font, set, width, &counted);
    if (HasFailure()) return;
  }
  EXPECT_GT(counted.divided, 300);
}

// A forced break divides a base as a soft wrap does: "D " and "D" over "A" and "A", the space of the first hanging, and a
// longer annotation's pieces each as wide as they are without it.
TEST(RubyPieces, TheSpaceAnAnnotationsPieceEndsWithHangsAtAForcedBreakToo) {
  Font font;
  for (const char * text : {"D D", "DDDD DDDD"}) {
    Para para(font, {"A\nA", {{0, 3, text, GLAYINLINE_ANNOTATION_ALIGN_CENTER}}});
    ASSERT_EQ(para.created, GLAYINLINE_OK);
    ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
    ASSERT_EQ(para.layout.line_count, 2u);
    const double wide = std::string(text) == "D D" ? 44 : 4 * 18.5;
    EXPECT_NEAR(para.layout.lines[0].extent, wide, 0.02) << text;
    EXPECT_NEAR(para.layout.lines[1].extent, wide, 0.02) << text;
  }
}

// A whole ruby hangs over the spaces before it and a divided one does not, so the first piece can be too wide for a room
// that all of the base fits in: the line does not end at the first opportunity that is too far, while the base may
// still fit.
TEST(RubyPieces, ABaseThatFitsWholeIsNotDividedWhereAPieceOfItDoesNot) {
  Font font;
  const Set set{"AAAA  A D", {{6, 9, "DDDDDDDDDDDDDD D", GLAYINLINE_ANNOTATION_ALIGN_CENTER, GLAYINLINE_ANNOTATION_OVER,
      GLAYINLINE_RUBY_OVERHANG_SPACES}}};
  Para para(font, set);
  ASSERT_EQ(para.created, GLAYINLINE_OK);
  ASSERT_EQ(para.lay(GLAYINLINE_UNBOUNDED), GLAYINLINE_OK);
  const double whole = para.layout.lines[0].extent;
  const double piece = 4 * 44 + 2 * 25 + 14 * 18.5;   // "AAAA  ", and the annotation's first word over "A"
  ASSERT_LT(whole, piece) << "the ruby hangs by more than its last word is long";
  ASSERT_EQ(para.lay(whole), GLAYINLINE_OK);
  EXPECT_EQ(para.layout.line_count, 1u);
}

// "there exists a soft wrap opportunity within ... the content of each base/annotation box": over an annotation of one word
// a base stays whole, under overflow-wrap and word-break too, whichever of its annotations it is.
TEST(RubyPieces, AnAnnotationOfOneWordKeepsItsBaseWhole) {
  Font font;
  for (const bool anywhere : {false, true}) {
    for (const size_t words : {1, 2}) {
      Set set{"AAA AAA", {{0, 7, "D D", GLAYINLINE_ANNOTATION_ALIGN_CENTER}}};
      set.anywhere = anywhere;
      if (words == 1) set.rubies.push_back({0, 7, "DD", GLAYINLINE_ANNOTATION_ALIGN_CENTER, GLAYINLINE_ANNOTATION_UNDER});
      Para para(font, set);
      ASSERT_EQ(para.created, GLAYINLINE_OK);
      ASSERT_EQ(para.lay(100), GLAYINLINE_OK);
      EXPECT_EQ(para.layout.line_count == 1, words == 1) << anywhere << " " << words;
      double min = 0;
      ASSERT_EQ(glayinline_paragraph_min_content(para.p, &min), GLAYINLINE_OK);
      EXPECT_EQ(min > 288, words == 1) << anywhere << " " << words;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
