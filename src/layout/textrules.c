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
 * Character and text rules the layout shares: white-space, word-break and
 * ideograph predicates, text-autospace and text-spacing-trim.
 */

#include "engine.h"
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/unicode/bidi.h>
#include <ghoti.io/unicode/break.h>
#include <ghoti.io/unicode/case.h>
#include <ghoti.io/unicode/char.h>
#include <ghoti.io/unicode/norm.h>
#include <ghoti.io/unicode/script.h>
#include <ghoti.io/unicode/utf.h>
#include <stdlib.h>
#include <string.h>
#include "kashida.h"
#include "layout_internal.h"

bool glayinline_lay_is_newline(uint32_t cp) {
  return cp == 0x0A || cp == 0x0B || cp == 0x0C || cp == 0x0D || cp == 0x85
      || cp == 0x2028 || cp == 0x2029;
}

bool glayinline_lay_css_segment_break(uint32_t cp) {
  return cp == 0x0A || cp == 0x0D;
}

bool glayinline_lay_css_collapsible_space(uint32_t cp) {
  return cp == 0x20 || cp == 0x09 || glayinline_lay_css_segment_break(cp);
}

bool glayinline_lay_hard_break(GLAYINLINE_WhiteSpaceCollapse collapse, uint32_t cp) {
  /* The BK and NL line-breaking classes force a break whatever white space does (CSS Text, "Forced Line Breaking"):
   * only segment breaks, LF and CR, are white space that collapses. */
  if (glayinline_lay_is_newline(cp) && !glayinline_lay_css_segment_break(cp)) return true;
  if (collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE
      || collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD
      || collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES) {
    return false;
  }
  if (collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS) {
    return glayinline_lay_css_segment_break(cp);
  }
  return glayinline_lay_is_newline(cp);
}

/** CSS Text's typographic-letter classes used by word-break. */
static GUNI_LineBreak word_break_class(uint32_t cp, GUNI_LineBreakTailoring tailoring) {
  return guni_line_break_resolve(guni_line_break(cp), guni_general_category(cp), tailoring);
}

bool glayinline_lay_word_break_letter(uint32_t cp, GUNI_LineBreakTailoring tailoring) {
  GUNI_LineBreak lb = word_break_class(cp, tailoring);

  return lb == GUNI_LB_ALPHABETIC || lb == GUNI_LB_IDEOGRAPHIC || lb == GUNI_LB_NUMERIC
      || lb == GUNI_LB_COMPLEX_CONTEXT;
}

/** What `word-break: keep-all` keeps together: letters, numerals, ideographs and Hangul syllables and jamo. A letter
 * that may not start a line (a small kana, U+3005) is still a letter, so a line does not end after it either. */
static bool keep_all_class(uint32_t cp, GUNI_LineBreakTailoring tailoring) {
  const GUNI_LineBreak lb = word_break_class(cp, tailoring);

  return lb == GUNI_LB_ALPHABETIC || lb == GUNI_LB_IDEOGRAPHIC || lb == GUNI_LB_NUMERIC || lb == GUNI_LB_H2
      || lb == GUNI_LB_H3 || lb == GUNI_LB_JL || lb == GUNI_LB_JV || lb == GUNI_LB_JT
      || ((lb == GUNI_LB_NS || lb == GUNI_LB_CJ)
          && (GUNI_GC_MASK(guni_general_category(cp)) & (GUNI_GC_MASK_L | GUNI_GC_MASK_N)));
}

bool glayinline_lay_keep_all_pair(uint32_t left, uint32_t right, GUNI_LineBreakTailoring tailoring) {
  /* Thai, Lao, Khmer and Myanmar write words without spaces: the dictionary's break between two of them is
   * the break between words, which keep-all keeps. */
  if (guni_line_break(left) == GUNI_LB_COMPLEX_CONTEXT && guni_line_break(right) == GUNI_LB_COMPLEX_CONTEXT) {
    return false;
  }
  return (guni_script(left) == GUNI_SCRIPT_HANGUL && guni_script(right) == GUNI_SCRIPT_HANGUL)
      || (keep_all_class(left, tailoring) && keep_all_class(right, tailoring));
}

bool glayinline_lay_hangs(uint32_t cp) {
  /* The space and the ideographic space hang at the end of a line; the other space separators (the em, en and
   * thin spaces among them) do not, and neither do the no-break ones. Chromium 154 and Firefox 153.4 agree on
   * every one tried (right-aligned text ending in each). */
  return cp == 0x20 || cp == 0x3000 || glayinline_lay_is_newline(cp);
}

/**
 * Whether a character is one that justification opens gaps beside as it does between
 * ideographs. The set is what Chromium 154 does, measured block by block on a font made for the
 * purpose (css_layout_diff.py): the CJK radicals, symbols and punctuation, kana, bopomofo,
 * enclosed and compatibility forms, the ideographs and their extensions, the vertical and
 * small-form variants and the full- and half-width forms are in; Hangul, Yi, the katakana
 * phonetic extensions, and every other script are not.
 */
bool glayinline_lay_is_ideographic(uint32_t cp) {
  return (cp >= 0x2E80 && cp <= 0x2FFF)
      || (cp >= 0x3001 && cp <= 0x30FF)    // U+3000 is a space
      || (cp >= 0x3100 && cp <= 0x312F)
      || (cp >= 0x3190 && cp <= 0x319F)
      || (cp >= 0x3200 && cp <= 0x4DBF)
      || (cp >= 0x4E00 && cp <= 0x9FFF)
      || (cp >= 0xF900 && cp <= 0xFAFF)
      || (cp >= 0xFE10 && cp <= 0xFE1F)
      || (cp >= 0xFE30 && cp <= 0xFE6F)
      || (cp >= 0xFF01 && cp <= 0xFF9F)
      || (cp >= 0xFFE0 && cp <= 0xFFEE)
      || (cp >= 0x1B000 && cp <= 0x1B16F)
      || (cp >= 0x1F200 && cp <= 0x1F2FF)
      || (cp >= 0x20000 && cp <= 0x3FFFF);
}

/*
 * The space-discarding character set: the blocks css-text-4's Appendix F lists for Unicode 13.0, and the blocks
 * added since whose initially allocated contents are at least half Han, Hiragana, Katakana or Yi, as the appendix
 * says of later versions. Under the pinned UCD (17.0) those are Kana Extended-B (14.0) and CJK Extensions H (15.0),
 * I (15.1) and J (17.0); `SpaceDiscardingSetFollowsItsRuleForEveryBlock` derives the set from the UCD and holds this
 * table to it.
 */
static const uint32_t space_discarding_blocks[][2] = {
    {0x2E80, 0x2EFF}, {0x2F00, 0x2FDF}, {0x2FF0, 0x2FFF}, {0x3000, 0x303F}, {0x3040, 0x309F}, {0x30A0, 0x30FF},
    {0x3130, 0x318F}, {0x3190, 0x319F}, {0x31C0, 0x31EF}, {0x31F0, 0x31FF}, {0x3300, 0x33FF}, {0x3400, 0x4DBF},
    {0x4E00, 0x9FFF}, {0xA000, 0xA48F}, {0xA490, 0xA4CF}, {0xF900, 0xFAFF}, {0xFE10, 0xFE1F}, {0xFE30, 0xFE4F},
    {0xFE50, 0xFE6F}, {0xFF00, 0xFFEF}, {0x1AFF0, 0x1AFFF}, {0x1B000, 0x1B0FF}, {0x1B100, 0x1B12F},
    {0x1B130, 0x1B16F}, {0x20000, 0x2A6DF}, {0x2A700, 0x2B73F}, {0x2B740, 0x2B81F}, {0x2B820, 0x2CEAF},
    {0x2CEB0, 0x2EBEF}, {0x2EBF0, 0x2EE5F}, {0x2F800, 0x2FA1F}, {0x30000, 0x3134F}, {0x31350, 0x323AF},
    {0x323B0, 0x3347F},
};

bool glayinline_space_discarding(uint32_t cp) {
  for (size_t i = 0; i < sizeof space_discarding_blocks / sizeof space_discarding_blocks[0]; i++) {
    if (cp >= space_discarding_blocks[i][0] && cp <= space_discarding_blocks[i][1]) return true;
  }
  return false;
}

/** Fullwidth, Wide or Halfwidth, with an emoji of Wide or Neutral width taken as Ambiguous. */
static bool east_asian_wide(uint32_t cp) {
  const GUNI_EastAsianWidth w = guni_east_asian_width(cp);

  if ((w == GUNI_EAW_WIDE || w == GUNI_EAW_NEUTRAL) && guni_has_property(cp, GUNI_PROP_EMOJI)) return false;
  return w == GUNI_EAW_FULLWIDTH || w == GUNI_EAW_WIDE || w == GUNI_EAW_HALFWIDTH;
}

static bool east_asian_ambiguous(uint32_t cp) {
  const GUNI_EastAsianWidth w = guni_east_asian_width(cp);

  return w == GUNI_EAW_AMBIGUOUS
      || ((w == GUNI_EAW_WIDE || w == GUNI_EAW_NEUTRAL) && guni_has_property(cp, GUNI_PROP_EMOJI));
}

static bool wide_not_hangul(uint32_t cp) {
  return east_asian_wide(cp) && guni_script(cp) != GUNI_SCRIPT_HANGUL;
}

bool glayinline_segment_break_removed(uint32_t before, uint32_t after, GLAYINLINE_ContentLanguage language) {
  if (before == 0x200B || after == 0x200B) return true;
  if (glayinline_space_discarding(before) && glayinline_space_discarding(after)) return true;
  if (wide_not_hangul(before) && wide_not_hangul(after)) return true;
  if (language == GLAYINLINE_CONTENT_LANGUAGE_JAPANESE || language == GLAYINLINE_CONTENT_LANGUAGE_CHINESE_SIMPLIFIED
      || language == GLAYINLINE_CONTENT_LANGUAGE_CHINESE_TRADITIONAL) {
    const uint32_t ps = GUNI_GC_MASK_P | GUNI_GC_MASK_S;
    if (east_asian_ambiguous(before) && (guni_general_category_mask(before) & ps) && wide_not_hangul(after)) return true;
    if (east_asian_ambiguous(after) && (guni_general_category_mask(after) & ps) && wide_not_hangul(before)) return true;
  }
  return false;
}

/** CSS Text's ideograph class for text-autospace (narrower than justification's measured set). */
static bool autospace_ideograph(uint32_t cp) {
  return (cp >= 0x3041 && cp <= 0x30FF
          && !(guni_general_category_mask(cp) & GUNI_GC_MASK_P))
      || (cp >= 0x31C0 && cp <= 0x31FF) || guni_script(cp) == GUNI_SCRIPT_HAN;
}

uint32_t glayinline_lay_autospace_base_cp(const LI_Paragraph * p, const Unit * unit) {
  for (size_t i = unit->cp_start; i < unit->cp_end; i++) {
    if (!(guni_general_category_mask(p->cps[i]) & GUNI_GC_MASK_M)) return p->cps[i];
  }
  return p->cps[unit->cp_start];
}

static bool autospace_non_ideographic_letter(const LI_Paragraph * p, const Unit * unit,
    uint32_t cp) {
  uint32_t category = guni_general_category_mask(cp);
  GUNI_EastAsianWidth width = guni_east_asian_width(cp);

  if (autospace_ideograph(cp) || width == GUNI_EAW_WIDE || width == GUNI_EAW_FULLWIDTH
      || (p->vertical && p->runs[unit->run].orient == GLAYINLINE_ORIENT_RUN_UPRIGHT)) {
    return false;
  }
  return (category & (GUNI_GC_MASK_L | GUNI_GC_MASK_M)) != 0;
}

static bool autospace_non_ideographic_number(const LI_Paragraph * p, const Unit * unit,
    uint32_t cp) {
  GUNI_EastAsianWidth width = guni_east_asian_width(cp);

  return guni_general_category(cp) == GUNI_GC_DECIMAL_NUMBER
      && width != GUNI_EAW_FULLWIDTH
      && !(p->vertical && p->runs[unit->run].orient == GLAYINLINE_ORIENT_RUN_UPRIGHT);
}

/** What applies inside the span of @p unit: its own text-autospace and text-spacing-trim. */
static const LI_Spacing * spacing_of(const LI_Paragraph * p, const Unit * unit) {
  return &p->styles[p->runs[unit->run].span].own;
}

/**
 * What applies between @p left and @p right, which are neighbours: the span's own where both are in it, else what
 * the element that contains the boundary gives, which the later span carries as the values at its start.
 */
static const LI_Spacing * spacing_between(const LI_Paragraph * p, const Unit * left, const Unit * right) {
  const size_t a = p->runs[left->run].span, b = p->runs[right->run].span;

  return a == b ? &p->styles[a].own : &p->styles[b].edge;
}

static unsigned level_of(const LI_Paragraph * p, size_t j) {
  return p->runs[p->units[j].run].level;
}

/**
 * Units @p j and @p j + 1 are at different levels: the unit of the deeper text that stands beside the other unit once the line is
 * reordered. The deeper text is taken whole, as on one line.
 */
static const Unit * beside_embedded(const LI_Paragraph * p, size_t j) {
  const bool after = level_of(p, j) < level_of(p, j + 1);   // the deeper text follows
  unsigned outer = level_of(p, after ? j : j + 1);
  size_t lo = after ? j + 1 : j, hi = lo + 1;   // [lo, hi): what is deeper than `outer`, there
  bool start = after;   // the end of it that is wanted, in the direction of `outer`

  while (after ? hi < p->unit_count && level_of(p, hi) > outer : lo > 0 && level_of(p, lo - 1) > outer) {
    if (after) hi++;
    else lo--;
  }
  for (;;) {
    unsigned least = level_of(p, lo);
    size_t at;

    for (size_t k = lo + 1; k < hi; k++) {
      if (level_of(p, k) < least) least = level_of(p, k);
    }
    start = start == ((least - outer) % 2 == 0);
    at = start ? lo : hi - 1;
    if (level_of(p, at) == least) return &p->units[at];
    outer = least;
    if (start) {
      for (hi = lo + 1; level_of(p, hi) > outer; hi++) {
      }
    }
    else {
      for (lo = hi - 1; level_of(p, lo - 1) > outer; lo--) {
      }
    }
  }
}

/**
 * The CSS 0.125ic advance at an ideograph/non-ideograph boundary. With @p through_space the two units
 * have a space between them (`text-autospace: replace`), which is the reason they are not adjacent.
 */
static GFNT_F26Dot6 autospace_gap(const LI_Paragraph * p, const Unit * left, const Unit * right,
    bool through_space) {
  bool left_ideo, right_ideo, left_alpha, right_alpha, left_number, right_number;
  const Unit * ideograph;
  const LI_TextStyle * style;
  const LI_Spacing * spacing = spacing_between(p, left, right);
  int64_t ic, gap;

  if (spacing->autospace == GLAYINLINE_TEXT_AUTOSPACE_NONE || left->hard || right->hard
      || left->object || right->object || left->space || right->space
      || (!through_space && glayinline_lay_adjoins(p, (size_t)(right - p->units)) != (size_t)(left - p->units))) {
    return 0;
  }
  if (!through_space && p->runs[left->run].level != p->runs[right->run].level) {
    /* "Interaction with Bidirectional Text": what counts is what the line shows side by side. */
    const Unit * inner = beside_embedded(p, (size_t)(left - p->units));

    if (p->runs[left->run].level < p->runs[right->run].level) right = inner;
    else left = inner;
    if (inner->object || inner->space) return 0;
  }
  uint32_t left_cp = glayinline_lay_autospace_base_cp(p, left), right_cp = glayinline_lay_autospace_base_cp(p, right);

  left_ideo = autospace_ideograph(left_cp);
  right_ideo = autospace_ideograph(right_cp);
  left_alpha = autospace_non_ideographic_letter(p, left, left_cp);
  right_alpha = autospace_non_ideographic_letter(p, right, right_cp);
  left_number = autospace_non_ideographic_number(p, left, left_cp);
  right_number = autospace_non_ideographic_number(p, right, right_cp);
  if (spacing->autospace == GLAYINLINE_TEXT_AUTOSPACE_ALPHA) {
    if (!((left_ideo && right_alpha) || (left_alpha && right_ideo))) return 0;
  }
  else if (spacing->autospace == GLAYINLINE_TEXT_AUTOSPACE_NUMERIC) {
    if (!((left_ideo && right_number) || (left_number && right_ideo))) return 0;
  }
  else if (!((left_ideo && (right_alpha || right_number))
          || ((left_alpha || left_number) && right_ideo))) {
    return 0;
  }
  ideograph = left_ideo ? left : right;
  style = &p->styles[p->runs[ideograph->run].span];
  ic = p->ideographic_advance[p->runs[ideograph->run].span];
  if (ic <= 0) ic = style->size;
  /* text-autospace-size times ic, rounded half up; 0.125 is the initial value. */
  gap = (ic * spacing->size + 0x8000) >> 16;
  return gap > INT32_MAX ? INT32_MAX : (GFNT_F26Dot6)gap;
}

bool glayinline_lay_gap_is_of_next(const LI_Paragraph * p, size_t j) {
  return p->runs[p->units[j + 1].run].level < p->runs[p->units[j].run].level;
}

bool glayinline_lay_passed_over(const LI_Paragraph * p, const Unit * u) {
  if (u->object || u->combined || u->space || u->tab || u->base_width) return false;
  for (size_t i = u->cp_start; i < u->cp_end; i++) {
    if (guni_general_category(p->cps[i]) != GUNI_GC_CF) return false;
  }
  return u->cp_end > u->cp_start;
}

size_t glayinline_lay_next_seen(const LI_Paragraph * p, size_t j, size_t end) {
  for (j++; j < end && glayinline_lay_passed_over(p, &p->units[j]);) j++;
  return j;
}

size_t glayinline_lay_adjoins(const LI_Paragraph * p, size_t j) {
  while (j > 0 && p->units[j - 1].collapsed_away) j--;
  return j ? j - 1 : SIZE_MAX;
}

/** Return the CSS 0.125ic advance at an ideograph/non-ideograph boundary. */
GFNT_F26Dot6 glayinline_lay_autospace_boundary(const LI_Paragraph * p,
    const Unit * left, const Unit * right) {
  return autospace_gap(p, left, right, false);
}

/**
 * `text-autospace: replace` (pinned CSS Text 4, text-autospace: replace): the gap that takes the place of the one U+0020 @p space between
 * @p left and @p right, or 0 where it does not apply. Only U+0020 is replaced; a space of any other kind, or
 * more than one, stops the autospacing as it does under `insert`.
 */
GFNT_F26Dot6 glayinline_lay_autospace_replace(const LI_Paragraph * p, const Unit * left, const Unit * space,
    const Unit * right) {
  if (!spacing_between(p, left, right)->replace || !space->space || space->hard || space->object
      || space->cp_end != space->cp_start + 1 || p->cps[space->cp_start] != 0x20
      || left->cp_end != space->cp_start || space->cp_end != right->cp_start) {
    return 0;
  }
  return autospace_gap(p, left, right, true);
}

#define TEXT_SPACING_GC_OPEN (GUNI_GC_MASK(GUNI_GC_INITIAL_PUNCTUATION) \
    | GUNI_GC_MASK(GUNI_GC_OPEN_PUNCTUATION))
#define TEXT_SPACING_GC_CLOSE (GUNI_GC_MASK(GUNI_GC_FINAL_PUNCTUATION) \
    | GUNI_GC_MASK(GUNI_GC_CLOSE_PUNCTUATION))

uint32_t glayinline_lay_text_spacing_cp(const LI_Paragraph * p, const Unit * unit) {
  return glayinline_lay_autospace_base_cp(p, unit);
}

bool glayinline_lay_text_spacing_ideograph(uint32_t cp) {
  uint32_t category = guni_general_category_mask(cp);
  GUNI_EastAsianWidth width = guni_east_asian_width(cp);

  return guni_script(cp) == GUNI_SCRIPT_HAN
      && !(category & GUNI_GC_MASK_P)
      && (width == GUNI_EAW_WIDE || width == GUNI_EAW_FULLWIDTH);
}

TextSpacingPunctuation glayinline_lay_text_spacing_punctuation(const LI_Paragraph * p,
    const Unit * unit) {
  uint32_t cp = glayinline_lay_text_spacing_cp(p, unit);
  uint32_t category = guni_general_category_mask(cp);
  bool in_cjk_block = cp >= 0x3000 && cp <= 0x303F;
  bool fullwidth = in_cjk_block || guni_east_asian_width(cp) == GUNI_EAW_FULLWIDTH;

  if (cp == 0x00B7 || cp == 0x2027 || cp == 0x30FB) return TEXT_SPACING_MIDDLE;
  if ((cp == 0x2018 || cp == 0x201C)
      || (fullwidth && (category & TEXT_SPACING_GC_OPEN))) {
    return TEXT_SPACING_OPEN;
  }
  if ((cp == 0x2019 || cp == 0x201D)
      || (fullwidth && (category & TEXT_SPACING_GC_CLOSE))) {
    return TEXT_SPACING_CLOSE;
  }
  /* CSS Text 4 (fullwidth-ambiguous): the colon and dot marks are closing or middle-dot "as appropriate", by
   * language convention, which its table gives: Simplified Chinese closing/closing, Traditional Chinese middle
   * dot/middle dot, Korean and Japanese middle dot for the colon and closing for the dot. With no language
   * the Simplified Chinese reading is used. */
  if (cp == 0xFF1A || cp == 0xFF1B || cp == 0x3001 || cp == 0x3002 || cp == 0xFF0C || cp == 0xFF0E) {
    const GLAYINLINE_ContentLanguage language = p->styles[p->runs[unit->run].span].content_language;
    const bool colon = cp == 0xFF1A || cp == 0xFF1B;

    if (language == GLAYINLINE_CONTENT_LANGUAGE_CHINESE_TRADITIONAL
        || (colon && (language == GLAYINLINE_CONTENT_LANGUAGE_JAPANESE
            || language == GLAYINLINE_CONTENT_LANGUAGE_KOREAN))) {
      return TEXT_SPACING_MIDDLE;
    }
    return TEXT_SPACING_CLOSE;
  }
  return TEXT_SPACING_NONE;
}

bool glayinline_lay_text_spacing_fullwidth(const LI_Paragraph * p, const Unit * unit) {
  const PRun * run = &p->runs[unit->run];
  const LI_TextStyle * style = &p->styles[run->span];
  int64_t ic = p->ideographic_advance[run->span] > 0
      ? p->ideographic_advance[run->span] : style->size;

  if (unit->object || unit->tab || ic <= 0
      || glayinline_lay_text_spacing_punctuation(p, unit) == TEXT_SPACING_NONE) {
    return false;
  }
  /* CSS leaves proportional punctuation alone. A narrow punctuation advance therefore does not
   * acquire a synthetic half-width trim merely because its code point is fullwidth. */
  int64_t delta = (int64_t)unit->base_width - style->letter_spacing.steps - ic;
  if (delta < 0) delta = -delta;
  return delta * 8 <= ic;
}

/** What unit @p index gives up where it is set half-width (measure_halves(), when the units are made). */
int64_t glayinline_lay_text_spacing_half_ic(const LI_Paragraph * p, size_t index) {
  return p->units[index].rare->half_trim;
}

static bool text_spacing_is_space(const Unit * unit, const LI_Paragraph * p) {
  return unit->cp_end == unit->cp_start + 1 && p->cps[unit->cp_start] == 0x3000;
}

bool glayinline_lay_text_spacing_trims_all(const LI_Paragraph * p, size_t unit) {
  return spacing_of(p, &p->units[unit])->trim_all;
}

bool glayinline_lay_text_spacing_open_at_start(const LI_Paragraph * p, size_t start) {
  if (start >= p->unit_count
      || glayinline_lay_text_spacing_punctuation(p, &p->units[start]) != TEXT_SPACING_OPEN) return false;
  if (spacing_of(p, &p->units[start])->trim_start == GLAYINLINE_TRIM_START_TRIM) return true;
  if (spacing_of(p, &p->units[start])->trim_start != GLAYINLINE_TRIM_START_SPACE_FIRST) return false;
  return start > 0 && !glayinline_lay_ends_line(&p->units[start - 1]);
}

/** Whether an opening mark collapses against its previous character on this line. */
bool glayinline_lay_text_spacing_trim_open_pair(const LI_Paragraph * p, size_t left, size_t right) {
  const Unit * before = &p->units[left], *open = &p->units[right];
  TextSpacingPunctuation previous = glayinline_lay_text_spacing_punctuation(p, before);
  TextSpacingPunctuation current = glayinline_lay_text_spacing_punctuation(p, open);
  const LI_TextStyle * before_style = &p->styles[p->runs[before->run].span];
  const LI_TextStyle * open_style = &p->styles[p->runs[open->run].span];

  if (spacing_between(p, before, open)->trim_adjacent == GLAYINLINE_TRIM_ADJACENT_SPACE || before->hard) {
    return false;
  }
  return current == TEXT_SPACING_OPEN
      && (previous == TEXT_SPACING_OPEN || previous == TEXT_SPACING_MIDDLE
          || text_spacing_is_space(before, p)
          || (previous == TEXT_SPACING_CLOSE && before_style->size >= open_style->size)
          || (guni_general_category_mask(glayinline_lay_text_spacing_cp(p, before))
              & TEXT_SPACING_GC_OPEN));
}

/** Whether a closing mark collapses against its following character on this line. */
bool glayinline_lay_text_spacing_trim_close_pair(const LI_Paragraph * p, size_t left, size_t right) {
  const Unit * close = &p->units[left], *after = &p->units[right];
  TextSpacingPunctuation previous = glayinline_lay_text_spacing_punctuation(p, close);
  TextSpacingPunctuation current = glayinline_lay_text_spacing_punctuation(p, after);
  const LI_TextStyle * close_style = &p->styles[p->runs[close->run].span];
  const LI_TextStyle * after_style = &p->styles[p->runs[after->run].span];

  if (spacing_between(p, close, after)->trim_adjacent == GLAYINLINE_TRIM_ADJACENT_SPACE || close->hard) {
    return false;
  }
  return previous == TEXT_SPACING_CLOSE
      && (current == TEXT_SPACING_CLOSE || current == TEXT_SPACING_MIDDLE
          || text_spacing_is_space(after, p)
          || (current == TEXT_SPACING_OPEN && after_style->size > close_style->size)
          || (guni_general_category_mask(glayinline_lay_text_spacing_cp(p, after))
              & TEXT_SPACING_GC_CLOSE));
}

/**
 * Whether a closing mark at the end of a line may be trimmed to make the line fit: every value but
 * `space-all`, which never trims, and `trim-all`, which has trimmed every mark already.
 */
bool glayinline_lay_text_spacing_end_fit_trim(const LI_Paragraph * p, size_t last) {
  const LI_Spacing * spacing = spacing_of(p, &p->units[last]);

  return !spacing->trim_all && spacing->trim_end != GLAYINLINE_TRIM_END_SPACE;
}

/** Whether a closing mark at the end of every line is trimmed, fit or not (`trim-both`). */
bool glayinline_lay_text_spacing_end_always_trim(const LI_Paragraph * p, size_t last) {
  const LI_Spacing * spacing = spacing_of(p, &p->units[last]);

  return !spacing->trim_all && spacing->trim_end == GLAYINLINE_TRIM_END_TRIM;
}

/**
 * What unit @p j gives up (@p current) and what the unit it adjoins does (@p previous, of glayinline_lay_adjoins()), at the boundary
 * between them. @p line_start says unit @p j begins a line, @p pair_allowed that it has a neighbour the
 * adjacent-pair rules look at. `trim-all` ignores both: every opening, closing and middle-dot mark gives up
 * half an ic, wherever it is and whatever is beside it.
 */
void glayinline_lay_text_spacing_trims(const LI_Paragraph * p, size_t j, bool line_start, bool pair_allowed,
    int64_t * current, int64_t * previous) {
  *current = 0;
  *previous = 0;
  if (line_start && glayinline_lay_hang_start(p, j)) {
    /* The callers clamp this to what the unit occupies: the whole glyph hangs off the start edge. */
    *current = GLAYINLINE_HANG_ALL;
  }
  else if (spacing_of(p, &p->units[j])->trim_all) {
    *current = glayinline_lay_text_spacing_half_ic(p, j);
  }
  else if (line_start && glayinline_lay_text_spacing_open_at_start(p, j)) {
    *current = glayinline_lay_text_spacing_half_ic(p, j);
  }
  else if (pair_allowed && j > 0) {
    const size_t before = p->units[j].collapsed_away ? SIZE_MAX : glayinline_lay_adjoins(p, j);

    if (before != SIZE_MAX && glayinline_lay_text_spacing_trim_open_pair(p, before, j)) {
      *current = glayinline_lay_text_spacing_half_ic(p, j);
    }
    if (before != SIZE_MAX && glayinline_lay_text_spacing_trim_close_pair(p, before, j)) {
      *previous = glayinline_lay_text_spacing_half_ic(p, before);
    }
  }
}

/* ---- hanging-punctuation (CSS Text 4) ---- */

/** The one code point of a unit that is exactly one, else 0: a mark that is a cluster of several does not hang. */
static uint32_t hang_cp(const LI_Paragraph * p, const Unit * unit) {
  return unit->cp_end == unit->cp_start + 1 && !unit->object && !unit->tab ? p->cps[unit->cp_start] : 0;
}

/** Opening bracket or quote (Ps, Pf, Pi), the ASCII quotes and the ideographic space: what `first` hangs. */
static bool hang_opening(uint32_t cp) {
  return cp == 0x27 || cp == 0x22 || cp == 0x3000
      || (guni_general_category_mask(cp) & (GUNI_GC_MASK(GUNI_GC_OPEN_PUNCTUATION)
          | GUNI_GC_MASK(GUNI_GC_FINAL_PUNCTUATION) | GUNI_GC_MASK(GUNI_GC_INITIAL_PUNCTUATION)));
}

/** Closing bracket or quote (Pe, Pf, Pi) and the ASCII quotes: what `last` hangs. */
static bool hang_closing(uint32_t cp) {
  return cp == 0x27 || cp == 0x22
      || (guni_general_category_mask(cp) & (GUNI_GC_MASK(GUNI_GC_CLOSE_PUNCTUATION)
          | GUNI_GC_MASK(GUNI_GC_FINAL_PUNCTUATION) | GUNI_GC_MASK(GUNI_GC_INITIAL_PUNCTUATION)));
}

/** The stops and commas of the specification's table, which `force-end` and `allow-end` hang. */
static bool hang_stop(uint32_t cp) {
  switch (cp) {
    case 0x002C: case 0x002E: case 0x060C: case 0x06D4: case 0x3001: case 0x3002: case 0xFF0C: case 0xFF0E:
    case 0xFE50: case 0xFE51: case 0xFE52: case 0xFF61: case 0xFF64:
      return true;
    default:
      return false;
  }
}

/** The bidirectional level of unit @p k. */
static unsigned hang_level(const LI_Paragraph * p, size_t k) {
  return p->runs[p->units[k].run].level;
}

/**
 * The unit at one visual end of the units [a, b), all at @p level or above, once the line is put in visual order
 * (UAX #9, L2: from the highest level down to the lowest odd one, every sequence at that level or higher is reversed).
 * Each level from @p odd_floor (the lowest odd level on the line) up reverses what it holds, so the sequence of items
 * at @p level, an item being a unit at exactly that level or a block of higher ones, is reversed when
 * `level >= odd_floor`; the left end of a reversed sequence is the right end of its last item, and the right end of
 * the first item is the left end of a reversed sequence's.
 */
static size_t hang_visual_end(const LI_Paragraph * p, size_t a, size_t b, unsigned odd_floor, unsigned level,
    bool right) {
  const bool last_item = right != (level >= odd_floor);

  if (!last_item) {
    size_t e = a;

    if (hang_level(p, a) == level) return a;
    while (e < b && hang_level(p, e) > level) e++;
    return hang_visual_end(p, a, e, odd_floor, level + 1, false);
  }
  else {
    size_t s = b;

    if (hang_level(p, b - 1) == level) return b - 1;
    while (s > a && hang_level(p, s - 1) > level) s--;
    return hang_visual_end(p, s, b, odd_floor, level + 1, true);
  }
}

bool glayinline_lay_hang_is_mixed(const LI_Paragraph * p) {
  if (!p->any_hanging) return false;
  for (size_t j = 0; j < p->unit_count; j++) {
    if (hang_level(p, j) != glayinline_lay_level_at(p, p->units[j].cp_start)) return true;
  }
  return false;
}

/** The inline box edge (padding and border) on the side of unit @p k that faces the line's end (@p end_side) or start. */
static GFNT_F26Dot6 hang_facing_edge(const LI_Paragraph * p, size_t k, bool end_side) {
  const Unit * unit = &p->units[k];

  return end_side == !glayinline_lay_unit_rtl(p, k) ? unit->rare->edge_right : unit->rare->edge_left;
}

bool glayinline_lay_hang_start(const LI_Paragraph * p, size_t j) {
  const Unit * unit;

  if (j != 0 || j >= p->unit_count || p->options.first_line_is_later
      || !(glayinline_lay_cp_rules(p, p->units[j].cp_start)->hanging_punctuation & GLAYINLINE_HANGING_FIRST)) return false;
  /* A paragraph with a mark at another level has its edges found line by line, from the visual order. */
  if (p->hang_mixed) return false;
  unit = &p->units[j];
  /* Room between the glyph and the edge (an inline box's padding or border, a cloned edge) keeps it where it is. */
  return hang_facing_edge(p, j, false) == 0 && unit->rare->line_lead == unit->rare->line_pad && hang_opening(hang_cp(p, unit));
}

bool glayinline_lay_hang_end_unit(const LI_Paragraph * p, size_t start, size_t end, size_t * last) {
  while (end > start && (p->units[end - 1].hard
      || (p->units[end - 1].space && glayinline_lay_spaces_hang(p, &p->units[end - 1])))) end--;
  if (end <= start) return false;
  *last = end - 1;
  return true;
}

int64_t glayinline_lay_trim_clamp(const LI_Paragraph * p, size_t j, int64_t trim, int64_t width) {
  if (trim == GLAYINLINE_HANG_ALL) {
    /* The mark hangs whole, but a box's padding or border on its far side stays in the line. */
    width -= hang_facing_edge(p, j, true);
  }
  return trim > width ? (width > 0 ? width : 0) : trim;
}

int64_t glayinline_lay_hang_end(const LI_Paragraph * p, size_t last, size_t line_end, int64_t effective, int64_t fit,
    int64_t width) {
  const Unit * unit = &p->units[last];
  const uint32_t cp = hang_cp(p, unit);
  const unsigned mode = glayinline_lay_cp_rules(p, unit->cp_start)->hanging_punctuation;
  bool final_line = true;

  if (!(mode & (GLAYINLINE_HANGING_LAST | GLAYINLINE_HANGING_FORCE_END | GLAYINLINE_HANGING_ALLOW_END))
      || !cp || hang_facing_edge(p, last, true) != 0 || unit->rare->line_trail != unit->rare->line_pad) return 0;
  /* So does that of a box which ends or begins past it in the white space that goes at the line's end. */
  for (size_t k = last + 1; k < p->unit_count && p->units[k].space && !p->units[k].hard && glayinline_lay_spaces_hang(p, &p->units[k]); k++) {
    if (p->units[k].rare->edge_left != 0 || p->units[k].rare->edge_right != 0) return 0;
  }
  /* What is on the far side of the mark, the padding or border of a box that starts at it, stays in the line. */
  effective -= hang_facing_edge(p, last, false);
  if (effective <= 0) return 0;
  if (hang_stop(cp)) {
    if (mode & GLAYINLINE_HANGING_FORCE_END) return effective;
    if ((mode & GLAYINLINE_HANGING_ALLOW_END) && width != LI_LAYOUT_UNBOUNDED && fit > width) {
      return fit - width < effective ? fit - width : effective;   /* what does not fit hangs, and no more */
    }
    return 0;
  }
  if ((mode & GLAYINLINE_HANGING_LAST) && hang_closing(cp)) {
    /* The block ellipsis's line is the last one shown, and the mark is subject to this (css-overflow-4). */
    if (p->ell_box_hi && last >= p->ell_box_lo && last < p->ell_box_hi) return effective;
    if (p->options.last_line_is_earlier) return 0;
    /* (A forced break is a space unit too. The first unit that is not one settles it, which keeps a paragraph of many
     * closing marks linear.) */
    for (size_t k = line_end; final_line && k < p->unit_count; k++) {
      final_line = p->units[k].space;
    }
    if (final_line) return effective;
  }
  return 0;
}

int64_t glayinline_lay_hang_line(const LI_Paragraph * p, size_t start, size_t end, int64_t fit, int64_t width,
    const GFNT_F26Dot6 * effective, size_t * start_unit, int64_t * start_amount, size_t * end_unit,
    int64_t * end_amount) {
  size_t last, left, right, su, eu;
  unsigned odd_floor = 256, lowest = 256;
  int64_t sa = 0, ea = 0;

  if (start_unit) *start_unit = SIZE_MAX;
  if (end_unit) *end_unit = SIZE_MAX;
  if (start_amount) *start_amount = 0;
  if (end_amount) *end_amount = 0;
  if (!glayinline_lay_hang_end_unit(p, start, end, &last)) return 0;
  end = last + 1;
  for (size_t k = start; k < end; k++) {
    const unsigned level = hang_level(p, k);

    if (level < lowest) lowest = level;
    if ((level & 1) && level < odd_floor) odd_floor = level;
  }
  left = hang_visual_end(p, start, end, odd_floor, lowest, false);
  right = hang_visual_end(p, start, end, odd_floor, lowest, true);
  su = glayinline_lay_unit_rtl(p, start) ? right : left;
  eu = glayinline_lay_unit_rtl(p, start) ? left : right;
  /* The first formatted line only: an opening mark at the start edge, with nothing between it and the edge. */
  if (start == 0 && !p->options.first_line_is_later && (p->any_hanging & GLAYINLINE_HANGING_FIRST)
      && hang_opening(hang_cp(p, &p->units[su])) && hang_facing_edge(p, su, false) == 0
      && (su != 0 || p->units[0].rare->line_lead == p->units[0].rare->line_pad)) {
    sa = (effective ? effective[su] : p->units[su].width) - hang_facing_edge(p, su, true);
    if (sa < 0) sa = 0;
  }
  ea = glayinline_lay_hang_end(p, eu, end, effective ? effective[eu] : p->units[eu].width, fit - sa, width);
  if (su == eu) {
    /* One mark is at one edge only; the line's single unit is not the end of both. */
    if (sa) ea = 0;
  }
  if (start_unit) *start_unit = sa ? su : SIZE_MAX;
  if (end_unit) *end_unit = ea ? eu : SIZE_MAX;
  if (start_amount) *start_amount = sa;
  if (end_amount) *end_amount = ea;
  return sa + ea;
}
