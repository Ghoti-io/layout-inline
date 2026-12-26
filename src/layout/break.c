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
 * Line breaking: greedy, balanced and the last-line adjustment.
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

static size_t break_lines(const LI_Paragraph * p, LI_Room room,
    size_t * starts, bool * hyphened, size_t * cand_at, GFNT_F26Dot6 * cand_fit,
    GFNT_F26Dot6 * band_starts, GFNT_F26Dot6 * band_widths);



int64_t glayinline_lay_tab_stop(const LI_Paragraph * p, const Unit * u) {
  if (!u->tab) return 0;
  const int64_t own = p->cp_rules ? glayinline_lay_i64(glayinline_lay_cp_rules(p, u->cp_start)->tab_width) : 0;
  return own > 0 ? own : p->tab_width;
}

int64_t glayinline_lay_tab_width_at(const LI_Paragraph * p, size_t j, int64_t pos, int64_t origin) {
  const Unit * u = &p->units[j];
  const int64_t edges = (int64_t)u->rare->edge_before + u->rare->edge_after;
  const int64_t stop = glayinline_lay_tab_stop(p, u);

  if (stop <= 0) return u->width + edges;
  /* The tab's glyph starts after its start edge, and goes to the next stop from there. */
  int64_t remainder = (pos + u->rare->edge_before + origin) % stop;
  if (remainder < 0) remainder += stop;
  int64_t way = stop - remainder;
  /* "If this distance is less than 0.5ch, then the subsequent tab stop is used instead" (CSS Text 3, 4.1.2). */
  if (way < u->rare->tab_least) way += stop;
  return way + u->rare->ruby_added + edges;
}

/** Whether a unit is white space that a block ellipsis after it takes away (css-overflow-4): what would hang at a line's end, of every
 *  space separator but the no-break space. */
static bool ellipsis_takes(const LI_Paragraph * p, const Unit * u) {
  const uint32_t cp = p->cps[u->cp_start];

  if (u->hard || !glayinline_lay_spaces_hang(p, u)) return false;
  return u->space || (u->cp_end == u->cp_start + 1 && cp != 0xA0 && !u->object
      && (guni_general_category_mask(cp) & GUNI_GC_MASK(GUNI_GC_SPACE_SEPARATOR)));
}

size_t glayinline_lay_past_ellipsis_spaces(const LI_Paragraph * p, size_t at) {
  while (at < p->unit_count && ellipsis_takes(p, &p->units[at])) at++;
  return at;
}

/** Whether there is a `hyphenate-limit-zone` at all. */
static bool has_zone(const LI_Paragraph * p) {
  return p->options.hyphenate_limit_zone_of || p->options.hyphenate_limit_zone > 0
      || p->options.hyphenate_limit_zone_fraction > 0;
}

/** The zone of a line of room @p width, in 26.6. */
static int64_t zone_of(const LI_Paragraph * p, int64_t width) {
  if (!p->options.hyphenate_limit_zone_of) {
    return p->options.hyphenate_limit_zone + ((width * p->options.hyphenate_limit_zone_fraction) >> 16);
  }
  const double units = p->options.units_per_caller > 0 ? p->options.units_per_caller : 64;
  const double zone = p->options.hyphenate_limit_zone_of(p->options.hyphenate_limit_zone_ctx, glayinline_lay_f64(width) / units)
      * units;
  if (!(zone > 0)) return 0;
  return zone < (double)INT32_MAX ? glayinline_lay_i64(zone) : INT32_MAX;
}

/** The band of a line in a paragraph of one measure, before its indent. */
static LI_Band measure_band(LI_Room room) {
  return (LI_Band){.width = room.width, .width_part = room.part};
}

static LI_Room band_room(const LI_Band * band) {
  return (LI_Room){band->width, band->width_part};
}

/** Whether the opportunity before unit @p boundary is one `auto-phrase` looks at: in Japanese text, under it. */
static bool phrase_judged(const LI_Paragraph * p, size_t boundary) {
  if (!boundary || boundary >= p->unit_count
      || glayinline_lay_unit_rules(p, &p->units[boundary - 1])->word_break != GLAYINLINE_WORD_BREAK_AUTO_PHRASE) return false;
  return p->styles[p->runs[p->units[boundary - 1].run].span].content_language == GLAYINLINE_CONTENT_LANGUAGE_JAPANESE
      && p->styles[p->runs[p->units[boundary].run].span].content_language == GLAYINLINE_CONTENT_LANGUAGE_JAPANESE;
}

/** Whether a line that has overflowed at unit @p j, @p total wide there, fits again where its unbreakable piece ends: a box's
 * negative margin takes room back, and the margin is part of the line that holds the box's edge (CSS Text 3, 5.1; CSS 2 9.4.2).
 * @p end is where the piece ends. */
static bool comes_back(const LI_Paragraph * p, size_t start, size_t j, size_t limit, const bool * allowed, int64_t total,
    GFNT_F26Dot6 tab_origin, GFNT_F26Dot6 part, GFNT_F26Dot6 width, size_t * end) {
  size_t k = j;
  while (k + 1 < limit && !p->units[k].hard
      && !((!allowed || allowed[k + 1]) && (p->units[k].opportunity || p->units[k + 1].space))) {
    k++;
    total += p->units[k - 1].autospace_after;
    total += glayinline_lay_eff_width_at(p, start, k, total, tab_origin);
  }
  *end = k;
  return total + glayinline_lay_over(p, start, k + 1, part) + p->units[k].rare->line_trail <= width;
}

/** Whether @p cp is written Japanese: kana, a Han character, or wide punctuation. */
static bool japanese_character(uint32_t cp) {
  return (cp >= 0x3000 && cp < 0xA000) || (cp >= 0xFF00 && cp < 0xFFF0) || (cp >= 0x20000 && cp < 0x40000);
}

bool glayinline_lay_within_phrase(const LI_Paragraph * p, size_t line_start, size_t boundary) {
  /* The model knows Japanese: a break in other text of a Japanese element is left as it is. */
  return phrase_judged(p, boundary) && japanese_character(p->cps[p->units[boundary - 1].cp_end - 1])
      && japanese_character(p->cps[p->units[boundary].cp_start])
      && glayinline_lay_phrase_score_at(p, line_start, boundary) <= 0;
}

int32_t glayinline_lay_phrase_score_at(const LI_Paragraph * p, size_t line_start, size_t boundary) {
  const Unit * first, * left;
  const LI_TextStyle * line_style, * left_style, * right_style;

  if (line_start >= boundary || boundary >= p->unit_count
      || glayinline_lay_unit_rules(p, &p->units[boundary - 1])->word_break != GLAYINLINE_WORD_BREAK_AUTO_PHRASE) return 0;
  first = &p->units[line_start];
  left = &p->units[boundary - 1];
  line_style = &p->styles[p->runs[first->run].span];
  left_style = &p->styles[p->runs[left->run].span];
  if (line_style->content_language != GLAYINLINE_CONTENT_LANGUAGE_JAPANESE
      || left_style->content_language != GLAYINLINE_CONTENT_LANGUAGE_JAPANESE) return 0;
  if (boundary < p->unit_count) {
    const Unit * right = &p->units[boundary];
    right_style = &p->styles[p->runs[right->run].span];
    if (right_style->content_language != GLAYINLINE_CONTENT_LANGUAGE_JAPANESE) return 0;
  }
  /* A zero width space (`<wbr>` among them) is the author's own opportunity, in a phrase too (as Chromium). */
  if (p->cps[left->cp_end - 1] == 0x200B) return 1;
  return glayinline_phrase_japanese_boundary_score(p->cps, p->length, first->cp_start, left->cp_end);
}

bool glayinline_lay_hyphenate_ok(const LI_Paragraph * p, size_t run) {
  return !p->options.hyphenate_limit_lines_given || run < p->options.hyphenate_limit_lines;
}

BreakResult glayinline_lay_break_one_line_to(const LI_Paragraph * p, size_t start, size_t limit, const bool * allowed,
    LI_Room room, GFNT_F26Dot6 tab_origin, bool hyphenate, size_t * cand_at,
    GFNT_F26Dot6 * cand_fit) {
  const GFNT_F26Dot6 width = room.width;
  BreakResult result = {limit, false};
  size_t i = start;

  if (p->ell_box_hi) {
    /* The block ellipsis: its line ends exactly after the box, and the lines before it end by that line's start. */
    if (start == p->ell_line_unit || (start > p->ell_line_unit && start < p->ell_box_hi)) {
      /* The spaces the cut put after the mark hang at this line's end, which removes them (css-text-4 phase II). */
      result.end = glayinline_lay_past_ellipsis_spaces(p, p->ell_box_hi);
      /* The forced break that ended the line the cut was made on still ends it: the mark goes before it, and the
       * text after it stays on the next line, not after an empty one. */
      if (result.end < p->unit_count && p->units[result.end].hard && p->units[result.end].space) result.end++;
      return result;
    }
    if (start < p->ell_line_unit && limit > p->ell_line_unit) {
      limit = p->ell_line_unit;
      result.end = limit;
    }
  }
  if (p->clamp_unit && start < p->clamp_unit && limit > p->clamp_unit) {
    /* A clamp with no mark: the lines kept end by its cut. */
    limit = p->clamp_unit;
    result.end = limit;
  }
  /* A line that starts inside a cloned element repeats that element's start edge. */
  GFNT_F26Dot6 total = start < p->unit_count ? p->units[start].rare->line_lead : 0, fit = 0;
  size_t emergency_at = 0;
  GFNT_F26Dot6 emergency_fit = 0;
  size_t cands = 0;
  bool unhyphened = false;          /* one of them ends the line without a hyphen */
  bool have_emergency = false;
  bool bounded = width != LI_LAYOUT_UNBOUNDED;
  LI_RubyReach reach = {0};
  GFNT_F26Dot6 content_trail = 0;   /* the room the last unit that does not hang takes where a line ends after it */
  /* A line that ends inside a ruby base is as wide as its piece of it, but the base may fit whole, which is known where it
   * ends: until then a piece that does not fit ends nothing. */
  GFNT_F26Dot6 kept = 0;            /* fit, with the bases on the line whole */
  size_t first_over = SIZE_MAX;     /* the first unit in a base that a line could end after, though it does not fit */
  int64_t begun = 0;                /* what the last piece of the base the line starts in has added */
  int64_t rooms = 0;                /* what the units of the base at hand have for its ruby */
  const size_t goes_on = p->ruby_divisible ? glayinline_lay_ruby_goes_on(p, start) : 0;
  size_t over_until = 0;            /* units before this one may overflow: the piece they are in fits */

  for (size_t j = i; j < limit; j++) {
    const Unit * u = &p->units[j];
    /* Where the line may end after this unit: anywhere, unless the caller named the boundaries that are allowed. */
    const bool ok = !allowed || allowed[j + 1];
    int64_t trim_current = 0, trim_previous = 0;

    fit = kept;
    if (j > start) total += p->units[j - 1].autospace_after;
    glayinline_lay_text_spacing_trims(p, j, j == start, j > start, &trim_current, &trim_previous);
    if (trim_previous) {
      total -= trim_previous;
      fit -= trim_previous;
      const size_t before = glayinline_lay_adjoins(p, j);
      for (size_t k = cands; k > 0; k--) {
        if (cand_at[k - 1] >= before) cand_fit[k - 1] -= trim_previous;
      }
      if (have_emergency && emergency_at >= before) emergency_fit -= trim_previous;
    }
    int64_t unit_width = glayinline_lay_eff_width_at(p, start, j, total, tab_origin);
    /* At most what the unit occupies: nothing from one negative spacing has given a negative width. */
    trim_current = glayinline_lay_trim_clamp(p, j, trim_current, unit_width);
    total += unit_width - trim_current;
    if (p->annotation_count) {
      LI_RubyGive ruby;
      glayinline_lay_ruby_reach(p, start, j, &reach);
      while (glayinline_lay_ruby_giveback(p, start, j, &reach, &ruby)) {
        total -= ruby.amount;
        glayinline_lay_ruby_note_give(p, &reach, &ruby);
      }
      glayinline_lay_ruby_past(p, j, unit_width, &reach);
      /* The base the line starts in ends: this is its last piece. */
      if (j + 1 == goes_on) total += begun = glayinline_lay_ruby_pieces(p, start, goes_on, NULL, NULL);
    }
    if (!u->space || !glayinline_lay_spaces_hang(p, u)) {
      fit = total + glayinline_lay_over(p, start, j + 1, room.part);
      content_trail = u->rare->line_trail;
      if (bounded && !u->space
          && (u->opportunity || j + 1 == p->unit_count || p->units[j + 1].space)) {
        /* A closing mark or a stop that hangs off the end edge takes no room where the line ends after it. */
        fit -= p->hang_mixed
            ? glayinline_lay_hang_line(p, start, j + 1, fit, width, NULL, NULL, NULL, NULL, NULL)
            : glayinline_lay_hang_end(p, j, j + 1, unit_width - trim_current, fit, width);
      }
    }
    /* Where the line must end after this unit (the text's end, a forced break), its end room (line-padding) is taken
     * there too, as at a break. */
    const bool must_end = j + 1 == p->unit_count || glayinline_lay_ends_line(u) || p->units[j + 1].hard;
    if (must_end) fit += content_trail;
    if (j + 1 == limit && limit < p->unit_count && u->hyphen) {
      /* A stop at a hyphenation point ends the line with its hyphen, so the hyphen has to fit as at any other break. */
      fit += glayinline_lay_hyphen_over(p, start, j + 1, j + 1, u, room.part);
    }
    if (u->hard) {
      result.end = j + 1;
      break;
    }
    kept = fit;
    const size_t inside = p->ruby_divisible && bounded ? glayinline_lay_ruby_inside(p, j) : 0;
    rooms = inside ? rooms + u->rare->ruby_added : 0;
    if (inside && !must_end) {
      /* (The spaces after a unit go with it: the opportunity is after them.) */
      const bool before_space = p->units[j + 1].space && glayinline_lay_spaces_hang(p, &p->units[j + 1]);
      const bool may_end = ok && j + 1 < limit
          && ((u->emergency && !before_space) || (u->opportunity && (hyphenate || !u->hyphen)));
      const bool over = kept - rooms > width;   /* the base alone does not fit */
      if (may_end) {
        const int64_t here = kept - begun + glayinline_lay_ruby_pieces(p, start, j + 1, NULL, NULL)
            + glayinline_lay_ruby_hung(&reach, j + 1);
        fit = here > INT32_MAX ? INT32_MAX : (GFNT_F26Dot6)here;
        if (fit > width && first_over == SIZE_MAX) first_over = j;
      }
      if (over && fit <= width) fit = width + 1;
      if (!over && (!may_end || fit > width)) continue;
    }
    if (ok && bounded && u->emergency && j + 1 < limit
        && (fit <= width || (glayinline_lay_going(p, j + 1) && (int64_t)fit + u->rare->line_trail <= width))) {
      emergency_at = j;
      emergency_fit = fit + (must_end ? 0 : u->rare->line_trail);   /* a cloned end edge repeats where a line ends inside its element */
      have_emergency = true;
    }
    if (ok && bounded && u->opportunity
        && fit > width && glayinline_lay_text_spacing_end_fit_trim(p, j)
        && glayinline_lay_text_spacing_punctuation(p, u) == TEXT_SPACING_CLOSE) {
      int64_t trim_end = glayinline_lay_text_spacing_half_ic(p, j);
      if (trim_end && fit + u->rare->line_trail - trim_end <= width) {
        result.end = j + 1;
        break;
      }
    }
    if (ok && bounded && u->opportunity && fit > width && j + 1 < limit && glayinline_lay_going(p, j + 1)
        && (int64_t)fit + u->rare->line_trail <= width) {
      /* It fits without the edges that go on to the next line. */
      result.end = j + 1;
      break;
    }
    if (p->negative_edges && bounded && fit > width) {
      size_t end = 0;
      if (j < over_until) continue;
      if (comes_back(p, start, j, limit, allowed, total, tab_origin, room.part, width, &end) && end > j) {
        over_until = end;
        continue;
      }
    }
    if (bounded && fit > width && cands) {
      size_t k = cands;

      while (k > 0) {
        const Unit * c = &p->units[cand_at[k - 1]];

        if ((!c->hyphen && !c->rare->line_trail)
            || cand_fit[k - 1] + (c->hyphen ? glayinline_lay_hyphen_over(p, start, cand_at[k - 1] + 1, cand_at[k - 1] + 1, c, room.part) : 0)
                <= width) {
          break;
        }
        k--;
      }
      if (!k && have_emergency && emergency_at < j && emergency_fit <= width) {
        result.end = emergency_at + 1;
        break;
      }
      if (k && p->units[cand_at[k - 1]].hyphen && has_zone(p)) {
        /* css-text-4 hyphenate-limit-zone: a line whose last break before the hyphenation point leaves no more room
         * than the zone unfilled ends there, and the word is not pulled back up. */
        /* (What fits is measured with the tolerance off it, which is no part of what is left unfilled.) */
        const int64_t zone = zone_of(p, width) + (p->options.fit_tolerance + LI_PART_ONE - 1) / LI_PART_ONE;
        for (size_t c = k - 1; c-- > 0;) {
          if (p->units[cand_at[c]].hyphen) continue;
          if ((int64_t)width - cand_fit[c] <= zone) k = c + 1;
          break;
        }
      }
      if (k > 1) {
        /* wrap-before/-after: avoid and wrap-inside: avoid: the last that fits of the lowest avoid rank. */
        size_t lowest = k - 1;
        for (size_t c = k - 1; c-- > 0;) {
          if (p->units[cand_at[c]].avoid < p->units[cand_at[lowest]].avoid) lowest = c;
        }
        k = lowest + 1;
      }
      if (k && p->any_phrase) {
        size_t preferred = SIZE_MAX;

        /* The last phrase boundary that fits; when none does, the last opportunity that fits. */
        for (size_t c = 0; c < k; c++) {
          if (p->units[cand_at[c]].avoid == p->units[cand_at[k - 1]].avoid
              && glayinline_lay_phrase_score_at(p, start, cand_at[c] + 1) > 0) preferred = c;
        }
        if (preferred != SIZE_MAX) k = preferred + 1;
      }
      k = k ? k - 1 : 0;
      result.end = cand_at[k] + 1;
      result.hyphen = p->units[cand_at[k]].hyphen;
      break;
    }
    if (bounded && fit > width && !cands && have_emergency && emergency_at < j) {
      result.end = emergency_at + 1;
      break;
    }
    if (bounded && fit > width && !cands && first_over != SIZE_MAX) {
      /* Not one piece fits: the shortest goes on a line of its own. */
      result.end = first_over + 1;
      result.hyphen = p->units[first_over].opportunity && p->units[first_over].hyphen;
      break;
    }
    if (ok && bounded && fit > width && !cands && u->emergency && j + 1 < limit
        && (glayinline_lay_cut_rules(p, u)->overflow_wrap != GLAYINLINE_OVERFLOW_WRAP_NORMAL
            || glayinline_lay_cut_rules(p, u)->word_break == GLAYINLINE_WORD_BREAK_BREAK_WORD)) {
      // Not even one cluster fits: it goes on a line of its own, as `overflow-wrap: anywhere` and `break-word`
      // break "at least by a cluster" (Chromium 154 and Firefox 153.4 agree, `repro/layout-trailing`).
      result.end = j + 1;
      // The spaces that follow hang off its end, as after any break.
      while (result.end < limit && p->units[result.end].space && !glayinline_lay_ends_line(&p->units[result.end - 1])
          && glayinline_lay_unit_collapse(p, &p->units[result.end])
              != GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES) {
        result.end++;
      }
      break;
    }
    /* `auto-phrase` suppresses hyphenation unless that alone keeps a word from overflowing its line. */
    if (ok && u->opportunity && j + 1 < limit && (hyphenate || !u->hyphen)
        && !(u->hyphen && unhyphened && glayinline_lay_unit_rules(p, u)->word_break == GLAYINLINE_WORD_BREAK_AUTO_PHRASE)) {
      if (bounded && fit > width) {
        result.end = j + 1;
        result.hyphen = u->hyphen;
        break;
      }
      cand_at[cands] = j;
      cand_fit[cands++] = fit + (must_end ? 0 : u->rare->line_trail);
      unhyphened = unhyphened || !u->hyphen;
    }
    if (u->forced && j + 1 < limit) {
      /* wrap-before/-after: line, which fit or had nowhere earlier to break. */
      result.end = j + 1;
      break;
    }
  }
  if (result.end == limit && limit < p->unit_count && limit > start && p->units[limit - 1].hyphen) {
    result.hyphen = true;
  }
  return result;
}

BreakResult glayinline_lay_break_one_line(const LI_Paragraph * p, size_t start,
    LI_Room room, GFNT_F26Dot6 tab_origin, bool hyphenate, size_t * cand_at,
    GFNT_F26Dot6 * cand_fit) {
  return glayinline_lay_break_one_line_to(p, start, p->unit_count, NULL, room, tab_origin, hyphenate, cand_at,
      cand_fit);
}

/**
 * The paragraph's first-line or hanging indent of a line, which glayinline_lay_indent_band() applies to a callback band:
 * @p line is the line's number and @p start_unit the unit it starts at. With `indent_each_line` the lines that count as first are the paragraph's
 * first and each that follows a forced break (CSS Text 3, `text-indent: each-line`); without it, only the paragraph's first is one,
 * where that is its element's first formatted line.
 */
bool glayinline_lay_line_indented(const LI_Paragraph * p, size_t line, size_t start_unit) {
  const bool first = p->options.indent_each_line
      ? (start_unit == 0 || (start_unit <= p->unit_count && glayinline_lay_ends_line(&p->units[start_unit - 1])))
      : line == 0 && !p->options.first_line_is_later;

  return first != p->options.hanging_indent;
}

GFNT_F26Dot6 glayinline_lay_tab_origin(const LI_Paragraph * p, size_t unit, GFNT_F26Dot6 start, GFNT_F26Dot6 width,
    GFNT_F26Dot6 container) {
  if (!p->options.tabs_from_container) return 0;
  if (!glayinline_lay_unit_rtl(p, unit)) return start;
  if (!container || container == LI_LAYOUT_UNBOUNDED || width == LI_LAYOUT_UNBOUNDED) return 0;
  const int64_t before = (int64_t)container - start - width;

  return before > INT32_MAX ? INT32_MAX : before < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)before;
}

GFNT_F26Dot6 glayinline_lay_line_indent(const LI_Paragraph * p, size_t line, size_t start_unit) {
  return glayinline_lay_line_indented(p, line, start_unit) ? p->options.text_indent : 0;
}

bool glayinline_lay_indent_band(const LI_Paragraph * p, size_t line, size_t start_unit, LI_Band * band) {
  const GFNT_F26Dot6 indent = p->options.text_indent;
  if ((!indent && !p->options.text_indent_part) || !glayinline_lay_line_indented(p, line, start_unit)) return true;
  /* The indent is from the start edge (CSS Text 3, 8.1): the band's far end in a right-to-left
   * paragraph, where narrowing the band moves that edge and the near one stays. Bands are in the
   * line's logical frame; sideways-lr is turned after alignment. */
  const bool rtl = glayinline_lay_unit_rtl(p, start_unit);
  int64_t start = (int64_t)band->start + (rtl ? 0 : indent);
  int64_t width = (int64_t)band->width - indent;
  if (band->width == LI_LAYOUT_UNBOUNDED && indent < 0) {
    width = LI_LAYOUT_UNBOUNDED;
  }
  if (width < 0) width = 0;
  if (start < INT32_MIN || start > INT32_MAX || width > INT32_MAX
      || start + width > INT32_MAX) return false;
  band->start = (GFNT_F26Dot6)start;
  band->width = (GFNT_F26Dot6)width;
  if (!rtl) band->start_part += p->options.text_indent_part;
  if (width != LI_LAYOUT_UNBOUNDED) band->width_part -= p->options.text_indent_part;
  return true;
}



/**
 * Whether the text from @p start is the paragraph's last line when it is line @p line: the line before is then its last
 * full line. It is asked without hyphenation points, as the last line cannot end at one and the last full line may
 * not: a rest that only they divide would come to one line again, its last full line being made to give its point up.
 */
static bool rest_is_last_line(const LI_Paragraph * p, size_t line, size_t start, LI_Room room,
    size_t * cand_at, GFNT_F26Dot6 * cand_fit) {
  LI_Band band = measure_band(room);

  if (start >= p->unit_count) return false;
  if (!glayinline_lay_indent_band(p, line, start, &band)) band = measure_band(room);
  return glayinline_lay_break_one_line(p, start, band_room(&band),
      glayinline_lay_tab_origin(p, start, band.start, band.width, room.width), false,
      cand_at, cand_fit).end >= p->unit_count;
}

/**
 * Break line @p line of the paragraph from @p start in @p band, after @p *run successive lines that ended at
 * hyphenation points, as `hyphenate-limit-lines` and `hyphenate-limit-last: always` allow: past the limit no point ends
 * the line, nor does one end the last full line (the rest fitting on the next line at the measure @p room). Counts
 * the run on.
 */
static BreakResult break_kept(const LI_Paragraph * p, size_t line, size_t start, const LI_Band * band,
    LI_Room room, size_t * run, size_t * cand_at, GFNT_F26Dot6 * cand_fit) {
  const GFNT_F26Dot6 tab_origin = glayinline_lay_tab_origin(p, start, band->start, band->width, room.width);
  BreakResult result = glayinline_lay_break_one_line(p, start, band_room(band), tab_origin,
      glayinline_lay_hyphenate_ok(p, *run), cand_at, cand_fit);

  if (result.hyphen && p->options.hyphenate_limit_last == GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS
      && rest_is_last_line(p, line + 1, result.end, room, cand_at, cand_fit)) {
    result = glayinline_lay_break_one_line(p, start, band_room(band), tab_origin, false, cand_at, cand_fit);
  }
  *run = result.hyphen ? *run + 1 : 0;
  return result;
}

bool glayinline_lay_hyphen_line_ok(const LI_Paragraph * p, size_t run, size_t index, size_t count, bool ends_paragraph) {
  return glayinline_lay_hyphenate_ok(p, run)
      && !(ends_paragraph && p->options.hyphenate_limit_last == GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS && index + 2 == count);
}

bool glayinline_lay_hyphen_limits_hold(const LI_Paragraph * p, const size_t * starts, const bool * hyphened,
    size_t first, size_t count, size_t run_before, bool ends_paragraph) {
  size_t run = run_before, last;

  for (size_t l = first; l < first + count; l++) {
    if (hyphened[l] && !glayinline_lay_hyphenate_ok(p, run)) return false;
    run = hyphened[l] ? run + 1 : 0;
  }
  if (!ends_paragraph || p->options.hyphenate_limit_last != GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS || count < 2) {
    return true;
  }
  last = first + count - 1;
  if (starts[last] >= p->unit_count) {
    if (last == first) return true;
    last--;
  }
  return last == first || !hyphened[last - 1];
}

/** Greedy line count for one forced-break group at a candidate measure. */
static size_t count_group_lines(const LI_Paragraph * p, size_t start, size_t end,
    size_t first_line, LI_Room room, size_t * starts, bool * hyphened,
    GFNT_F26Dot6 * band_starts, GFNT_F26Dot6 * band_widths,
    size_t * cand_at, GFNT_F26Dot6 * cand_fit) {
  size_t lines = 0, run = 0;

  while (start < end) {
    LI_Band band = measure_band(room);
    BreakResult result;

    if (!glayinline_lay_indent_band(p, first_line + lines, start, &band)) band = measure_band(room);
    result = break_kept(p, first_line + lines, start, &band, room, &run, cand_at, cand_fit);
    if (result.end <= start || result.end > end) return SIZE_MAX;
    starts[first_line + lines] = start;
    hyphened[first_line + lines] = result.hyphen;
    band_starts[first_line + lines] = band.start;
    band_widths[first_line + lines] = band.width;
    start = result.end;
    lines++;
  }
  return lines;
}

/** The width of the units [start, content_end) set from a line's start: its cloned lead edge, autospace, the
 *  text-spacing trims, and what ruby gives back to its neighbors; nothing is taken off the end. The line ends before unit
 *  @p end, which is what a base it divides goes by. */
static int64_t units_width(const LI_Paragraph * p, size_t start, size_t content_end, size_t end, int64_t tab_origin) {
  int64_t width = 0;
  int64_t pos = 0;
  LI_RubyReach reach = {.line_end = end};

  if (content_end > start) {
    /* The cloned edges that a line repeats where it starts and where it ends inside an element. */
    width = pos = p->units[start].rare->line_lead;
  }
  for (size_t i = start; i < content_end; i++) {
    int64_t advance, trim_here, trim_before;
    if (i > start) {
      const Unit * previous = &p->units[i - 1];
      width += previous->autospace_after;
      pos += previous->autospace_after;
    }
    glayinline_lay_text_spacing_trims(p, i, i == start, i > start, &trim_here, &trim_before);
    if (trim_before) {
      const size_t before = glayinline_lay_adjoins(p, i);
      if (trim_before > p->units[before].width) trim_before = p->units[before].width;
      width -= trim_before;
      pos -= trim_before;
    }
    if (trim_here) {
      int64_t trim = trim_here;
      advance = glayinline_lay_eff_width_at(p, start, i, pos, tab_origin);
      trim = glayinline_lay_trim_clamp(p, i, trim, advance);
      advance -= trim;
    }
    else {
      advance = glayinline_lay_eff_width_at(p, start, i, pos, tab_origin);
    }
    width += advance;
    pos += advance;
    /* Ruby that hangs over a neighbor takes less room: count it as placement does. */
    LI_RubyGive ruby;
    if (i + 1 >= content_end || !p->annotation_count) continue;
    if (i == start) glayinline_lay_ruby_reach(p, start, i, &reach);
    glayinline_lay_ruby_past(p, i, advance, &reach);
    glayinline_lay_ruby_reach(p, start, i + 1, &reach);
    while (glayinline_lay_ruby_giveback(p, start, i + 1, &reach, &ruby)) {
      const int64_t taken = ruby.amount > width ? width : ruby.amount;
      width -= taken;
      pos -= taken;
    }
  }
  return width + glayinline_lay_ruby_pieces(p, start, end, NULL, NULL);
}

/** Width of a candidate line, to hold to the room @p available less @p part, excluding collapsed hanging spaces and
 *  its forced break unit. A mark is to stand on it too, of which the grid leaves @p with out; its steps are the caller's to add. */
static int64_t balanced_line_width_with(const LI_Paragraph * p, size_t start, size_t end,
    bool hyphenate, int64_t tab_origin, int64_t available, LI_Part part, int64_t with) {
  int64_t width = 0, hyphen = 0, hyphen_part = 0;
  size_t content_end = end;

  if (content_end > start && p->units[content_end - 1].hard) content_end--;
  while (content_end > start && p->units[content_end - 1].space
      && glayinline_lay_spaces_hang(p, &p->units[content_end - 1])) content_end--;
  if (hyphenate && content_end > start && p->units[content_end - 1].hyphen) {
    hyphen = glayinline_lay_hyphen_room(p, &p->units[content_end - 1], &hyphen_part);
  }
  width = units_width(p, start, content_end, end, tab_origin) + hyphen
      + glayinline_lay_over_with(p, start, content_end, part, with + hyphen_part);
  if (content_end > start) width += p->units[content_end - 1].rare->line_trail;
  if (!hyphenate) {
    size_t last;

    if (p->hang_mixed) {
      width -= glayinline_lay_hang_line(p, start, end, width, available, NULL, NULL, NULL, NULL, NULL);
    }
    else if (glayinline_lay_hang_end_unit(p, start, end, &last)) {
      width -= glayinline_lay_hang_end(p, last, last + 1, p->units[last].width, width, available);
    }
  }
  /* Match glayinline_lay_measure_line's end punctuation trim: when it is needed to fit, or always. */
  if (content_end > start
      && (width > available || glayinline_lay_text_spacing_end_always_trim(p, content_end - 1))
      && glayinline_lay_text_spacing_end_fit_trim(p, content_end - 1)) {
    size_t last = content_end - 1;
    if (glayinline_lay_text_spacing_punctuation(p, &p->units[last]) == TEXT_SPACING_CLOSE) {
      int64_t trim = glayinline_lay_text_spacing_half_ic(p, last);
      if (trim > p->units[last].width) trim = p->units[last].width;
      if (trim > 0 && (glayinline_lay_text_spacing_end_always_trim(p, last) || width - trim <= available)) width -= trim;
    }
  }
  return width;
}

static int64_t balanced_line_width(const LI_Paragraph * p, size_t start, size_t end,
    bool hyphenate, int64_t tab_origin, int64_t available, LI_Part part) {
  return balanced_line_width_with(p, start, end, hyphenate, tab_origin, available, part, 0);
}

bool glayinline_lay_zone_refuses(const LI_Paragraph * p, size_t start, size_t end, LI_Room room, int64_t tab_origin) {
  if (end <= start || !p->units[end - 1].hyphen || !has_zone(p)) {
    return false;
  }
  const int64_t zone = zone_of(p, room.width);
  for (size_t k = end - 1; k > start; k--) {
    const Unit * u = &p->units[k - 1];
    if (!u->opportunity || u->hyphen) continue;
    return room.width - balanced_line_width(p, start, k, false, tab_origin, room.width, room.part) <= zone;
  }
  return false;
}

/** Fixed-point variance score for a line sequence; smaller means better balance. */
static uint64_t balance_variance(const LI_Paragraph * p, size_t first_line,
    size_t line_count, size_t end, const size_t * starts, const bool * hyphened,
    const GFNT_F26Dot6 * band_starts, const GFNT_F26Dot6 * band_widths, LI_Room room) {
  int64_t widths[10], total = 0, largest = 0;
  uint64_t score = 0;

  for (size_t i = 0; i < line_count; i++) {
    size_t line_end = i + 1 < line_count ? starts[first_line + i + 1] : end;
    widths[i] = balanced_line_width(p, starts[first_line + i], line_end,
        hyphened[first_line + i], glayinline_lay_tab_origin(p, starts[first_line + i], band_starts[first_line + i], band_widths[first_line + i], room.width), INT64_MAX, 0);
    if (widths[i] > largest) largest = widths[i];
  }
  /* Keep the sum of at most ten squared deltas inside uint64_t, even for an
   * unbreakable line whose advance is much larger than the requested width. */
  while (largest > INT64_C(900000000)) {
    largest >>= 1;
    for (size_t i = 0; i < line_count; i++) widths[i] >>= 1;
  }
  for (size_t i = 0; i < line_count; i++) {
    total += widths[i];
  }
  const int64_t average = total / (int64_t)line_count;
  for (size_t i = 0; i < line_count; i++) {
    int64_t delta = widths[i] - average;
    if (delta < 0) delta = -delta;
    score += (uint64_t)(delta * delta);
  }
  return score;
}

/** Reflow the end of a short final line within its forced-break group. */
static void avoid_short_last_line(const LI_Paragraph * p, LI_Room room, size_t line_count,
    GFNT_F26Dot6 * band_starts, GFNT_F26Dot6 * band_widths,
    size_t * starts, bool * hyphened) {
  const LI_Part inner = room.part - p->options.text_indent_part;
  size_t group_start = 0, first_line = 0;

  while (group_start < p->unit_count) {
    size_t group_end = group_start;
    size_t after_group = first_line;

    while (group_end < p->unit_count && !glayinline_lay_ends_line(&p->units[group_end])) group_end++;
    if (group_end < p->unit_count) group_end++;
    while (after_group < line_count && starts[after_group] < group_end) after_group++;
    if (after_group - first_line >= 2) {
      const size_t last = after_group - 1;
      const size_t previous = last - 1;
      const size_t last_start = starts[last];
      const size_t previous_start = starts[previous];
      /* A line's indent goes by its number and by what is before it, and neither moves. */
      const LI_Part last_part = glayinline_lay_line_indented(p, last, last_start) ? inner : room.part;
      const LI_Part previous_part = glayinline_lay_line_indented(p, previous, previous_start) ? inner : room.part;
      const int64_t last_width = balanced_line_width(p, last_start, group_end,
          hyphened[last], glayinline_lay_tab_origin(p, last_start, band_starts[last], band_widths[last], room.width),
          band_widths[last], last_part);
      const int64_t available = band_widths[last];
      size_t best_boundary = 0;
      int64_t best_last_width = INT64_MAX;

      /* One third of the line measure is Ghoti's documented short-line threshold. */
      if (last_start > previous_start && last_width < available / 3) {
        /* Only whitespace opportunities delimit words; character and hyphen breaks do not. */
        for (size_t boundary = last_start; boundary > previous_start + 1;) {
          int64_t before_width, after_width;
          boundary--;
          if (!p->units[boundary - 1].opportunity || !p->units[boundary - 1].space) continue;
          before_width = balanced_line_width(p, previous_start, boundary,
              p->units[boundary - 1].hyphen,
              glayinline_lay_tab_origin(p, previous_start, band_starts[previous], band_widths[previous], room.width),
              band_widths[previous], previous_part);
          after_width = balanced_line_width(p, boundary, group_end, false,
              glayinline_lay_tab_origin(p, last_start, band_starts[last], band_widths[last], room.width), available, last_part);
          if (before_width <= band_widths[previous] && after_width <= available
              && after_width >= available / 3 && after_width > last_width
              && after_width < best_last_width) {
            best_boundary = boundary;
            best_last_width = after_width;
          }
        }
      }
      if (best_boundary) {
        starts[last] = best_boundary;
        hyphened[previous] = p->units[best_boundary - 1].hyphen;
        hyphened[last] = false;
      }
    }
    group_start = group_end;
    first_line = after_group;
  }
}

/** The place of the lines of one group in a paragraph with one measure: its lines start at `first_line` on. */
typedef struct {
  const LI_Paragraph * p;
  size_t first_line;
  LI_Room room;
  size_t reserve_line;   ///< The line that also holds the truncation mark, or SIZE_MAX.
  LI_Length reserve;     ///< The mark's advance.
} GroupPlace;

static BalanceVerdict group_line_fits(void * ctx, size_t slot, size_t start, size_t end, bool hyphenated,
    int64_t * width) {
  const GroupPlace * place = ctx;
  LI_Band band = measure_band(place->room);

  if (!glayinline_lay_indent_band(place->p, place->first_line + slot, start, &band)) band = measure_band(place->room);
  const LI_Length mark = place->first_line + slot == place->reserve_line ? place->reserve : (LI_Length){0, 0};
  const int64_t used = balanced_line_width_with(place->p, start, end, hyphenated,
      glayinline_lay_tab_origin(place->p, start, band.start, band.width, place->room.width), band.width, band.width_part, mark.part) + mark.steps;
  /* The space left in the line is what is balanced, and a line with the indent has less room: its width is reported
   * as the width plus the room it lacks against the full measure, which differs from the space left by a constant. */
  *width = used + ((int64_t)place->room.width - band.width);
  if (used > band.width) return BALANCE_TOO_WIDE;
  if (hyphenated && glayinline_lay_zone_refuses(place->p, start, end, band_room(&band),
          glayinline_lay_tab_origin(place->p, start, band.start, band.width, place->room.width))) {
    return BALANCE_UNUSABLE;
  }
  return BALANCE_FITS;
}

/** Balance short forced-break groups by selecting soft-wrap points near their average line width. */
size_t glayinline_lay_break_lines_balanced(const LI_Paragraph * p, LI_Room room,
    size_t * starts, bool * hyphened, size_t * cand_at, GFNT_F26Dot6 * cand_fit,
    GFNT_F26Dot6 * band_starts, GFNT_F26Dot6 * band_widths) {
  size_t lines = 0, group_start = 0;

  if (p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE) {
    lines = break_lines(p, room, starts, hyphened, cand_at, cand_fit,
        band_starts, band_widths);
    if (room.width != LI_LAYOUT_UNBOUNDED && lines > 1) {
      avoid_short_last_line(p, room, lines, band_starts, band_widths, starts, hyphened);
    }
    return lines;
  }
  if (room.width == LI_LAYOUT_UNBOUNDED || p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_AUTO
      || p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_STABLE) {
    return break_lines(p, room, starts, hyphened, cand_at, cand_fit,
        band_starts, band_widths);
  }
  /* css-overflow-4: balance under a line clamp is laid out as `stable` first; what the clamp keeps is rebalanced after
   * the cut (glayinline_lay_rebalance_kept()). Text that the clamp does not cut is balanced as usual. */
  if (p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE && p->options.max_lines) {
    lines = break_lines(p, room, starts, hyphened, cand_at, cand_fit, band_starts, band_widths);
    if (lines > p->options.max_lines) return lines;
    lines = 0;
  }
  if (!p->unit_count) return break_lines(p, room, starts, hyphened, cand_at, cand_fit,
      band_starts, band_widths);
  while (group_start < p->unit_count) {
    size_t group_end = group_start;
    size_t auto_lines, point_count = 0, group_first_line = lines;
    bool balanced = false;
    while (group_end < p->unit_count && !glayinline_lay_ends_line(&p->units[group_end])) group_end++;
    if (group_end < p->unit_count) group_end++;
    auto_lines = count_group_lines(p, group_start, group_end, lines, room, starts,
        hyphened, band_starts, band_widths, cand_at, cand_fit);
    if (p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE && auto_lines > 1 && auto_lines <= 10
        && auto_lines != SIZE_MAX && !p->any_phrase) {
      /* The greedy lines are in place; the optimum replaces them, or they stay. */
      GroupPlace place = {p, group_first_line, room, SIZE_MAX, {0, 0}};
      size_t * group_starts = starts + group_first_line;
      bool * group_hyphened = hyphened + group_first_line;
      size_t group_bounds[11];
      bool group_hyphens[10];

      memcpy(group_bounds, group_starts, auto_lines * sizeof *group_bounds);
      memcpy(group_hyphens, group_hyphened, auto_lines * sizeof *group_hyphens);
      if (glayinline_lay_balance_optimum(p, group_start, group_end, auto_lines, 0, group_end >= p->unit_count,
              group_line_fits, &place, group_bounds, group_hyphens)
          && glayinline_lay_hyphen_limits_hold(p, group_bounds, group_hyphens, 0, auto_lines, 0,
              group_end >= p->unit_count)) {
        /* The bands stay: a line's band depends on its number and on whether it follows a forced break, and neither moves. */
        for (size_t l = 0; l < auto_lines; l++) {
          group_starts[l] = group_bounds[l];
          group_hyphened[l] = group_hyphens[l];
        }
      }
      lines += auto_lines;
      group_start = group_end;
      balanced = true;
    }
    else if (auto_lines > 1 && auto_lines <= 10 && auto_lines != SIZE_MAX) {
      const uint64_t auto_variance = balance_variance(p, group_first_line, auto_lines,
          group_end, starts, hyphened, band_starts, band_widths, room);
      if (p->any_phrase) {
        for (size_t i = group_start; i + 1 < group_end; i++) {
          if (p->units[i].opportunity) cand_at[point_count++] = i + 1;
        }
      }
      if (!point_count) {
        for (size_t i = group_start; i + 1 < group_end; i++) {
          if (p->units[i].opportunity) cand_at[point_count++] = i + 1;
        }
      }
      cand_at[point_count++] = group_end;
      if (point_count >= auto_lines) {
        size_t current = group_start, next_point = 0, run = 0;
        bool feasible = true;
        for (size_t line = 0; line + 1 < auto_lines; line++) {
          const bool may_hyphenate = glayinline_lay_hyphen_line_ok(p, run, line, auto_lines, group_end >= p->unit_count);
          const size_t lines_left = auto_lines - line;
          const size_t max_point = point_count - lines_left;
          LI_Band band = measure_band(room);
          int64_t remaining, target;
          int64_t best_difference = INT64_MAX;
          size_t best_point = SIZE_MAX, best_end = 0;
          uint32_t line_min = UINT32_MAX;

          if (!glayinline_lay_indent_band(p, lines + line, current, &band)) band = measure_band(room);
          remaining = balanced_line_width(p, current, group_end, false,
              glayinline_lay_tab_origin(p, current, band.start, band.width, room.width), INT64_MAX, 0);
          target = remaining / (int64_t)lines_left;
          for (size_t point = next_point; point <= max_point; point++) {
            size_t end = cand_at[point];
            int64_t candidate_width = balanced_line_width(p, current, end, end < group_end,
                glayinline_lay_tab_origin(p, current, band.start, band.width, room.width), band.width, band.width_part);
            int64_t difference = candidate_width - target;
            bool has_preferred = false;
            if (p->any_phrase
                && end < group_end) {
              for (size_t candidate = next_point; candidate <= max_point; candidate++) {
                size_t candidate_end = cand_at[candidate];
                if (candidate_end >= end) break;
                if (glayinline_lay_phrase_score_at(p, current, candidate_end) > 0
                    && balanced_line_width(p, current, candidate_end, true,
                        glayinline_lay_tab_origin(p, current, band.start, band.width, room.width), band.width, band.width_part)
                        <= band.width) {
                  has_preferred = true;
                }
              }
            }
            if (glayinline_lay_break_avoided(p->units, p->unit_count, end, &line_min)) continue;
            if (has_preferred && glayinline_lay_phrase_score_at(p, current, end) <= 0) continue;
            if (end < group_end && p->units[end - 1].hyphen
                && (!may_hyphenate || glayinline_lay_zone_refuses(p, current, end, band_room(&band),
                        glayinline_lay_tab_origin(p, current, band.start, band.width, room.width)))) {
              continue;
            }
            if (difference < 0) difference = -difference;
            if (candidate_width <= band.width && difference < best_difference) {
              best_difference = difference;
              best_point = point;
              best_end = end;
            }
          }
          if (best_point == SIZE_MAX) {
            feasible = false;
            break;
          }
          starts[lines] = current;
          band_starts[lines] = band.start;
          band_widths[lines] = band.width;
          hyphened[lines] = best_end < group_end
              && p->units[best_end - 1].hyphen;
          run = hyphened[lines] ? run + 1 : 0;
          lines++;
          current = best_end;
          next_point = best_point + 1;
        }
        if (feasible) {
          LI_Band band = measure_band(room);
          if (!glayinline_lay_indent_band(p, lines, current, &band)) band = measure_band(room);
          int64_t last_width = balanced_line_width(p, current, group_end, false,
              glayinline_lay_tab_origin(p, current, band.start, band.width, room.width), band.width, band.width_part);
          if (last_width <= band.width) {
            starts[lines] = current;
            band_starts[lines] = band.start;
            band_widths[lines] = band.width;
            hyphened[lines] = false;
            lines++;
            if (balance_variance(p, group_first_line, auto_lines, group_end,
                    starts, hyphened, band_starts, band_widths, room) < auto_variance
                && glayinline_lay_hyphen_limits_hold(p, starts, hyphened, group_first_line, auto_lines, 0,
                    group_end >= p->unit_count)) {
              group_start = group_end;
              balanced = true;
            }
          }
        }
      }
    }
    if (!balanced) {
      size_t run = 0;

      lines = group_first_line;
      while (group_start < group_end) {
        LI_Band band = measure_band(room);
        BreakResult result;

        if (!glayinline_lay_indent_band(p, lines, group_start, &band)) band = measure_band(room);
        starts[lines] = group_start;
        band_starts[lines] = band.start;
        band_widths[lines] = band.width;
        result = break_kept(p, lines, group_start, &band, room, &run, cand_at, cand_fit);
        if (result.end <= group_start || result.end > group_end) {
          result.end = group_end;
          result.hyphen = false;
        }
        hyphened[lines++] = result.hyphen;
        group_start = result.end;
      }
    }
  }
  if (p->units[p->unit_count - 1].hard) {
    LI_Band band = measure_band(room);
    (void)glayinline_lay_indent_band(p, lines, p->unit_count, &band);
    band_starts[lines] = band.start;
    band_widths[lines] = band.width;
    hyphened[lines] = false;
    starts[lines++] = p->unit_count;
  }
  return lines;
}

static size_t break_lines(const LI_Paragraph * p, LI_Room room,
    size_t * starts, bool * hyphened, size_t * cand_at, GFNT_F26Dot6 * cand_fit,
    GFNT_F26Dot6 * band_starts, GFNT_F26Dot6 * band_widths) {
  size_t lines = 0, run = 0;
  size_t i = 0;

  if (p->unit_count == 0) {
    starts[0] = 0;
    hyphened[0] = false;
    LI_Band band = measure_band(room);
    if (!glayinline_lay_indent_band(p, 0, 0, &band)) return 1;
    band_starts[0] = band.start;
    band_widths[0] = band.width;
    return 1;
  }
  while (i < p->unit_count) {
    BreakResult result;

    starts[lines] = i;
    LI_Band band = measure_band(room);
    if (!glayinline_lay_indent_band(p, lines, i, &band)) {
      // Creation has no error channel here; an unrepresentable indent is rejected by layout.
      band = measure_band(room);
    }
    band_starts[lines] = band.start;
    band_widths[lines] = band.width;
    result = break_kept(p, lines, i, &band, room, &run, cand_at, cand_fit);
    hyphened[lines++] = result.hyphen;
    i = result.end;
  }
  // A text ending in a newline has an empty last line.
  if (p->units[p->unit_count - 1].hard) {
    LI_Band band = measure_band(room);
    (void)glayinline_lay_indent_band(p, lines, p->unit_count, &band);
    band_starts[lines] = band.start;
    band_widths[lines] = band.width;
    hyphened[lines] = false;
    starts[lines++] = p->unit_count;
  }
  return lines;
}

/**
 * Rebalance the first @p kept lines, which a line clamp keeps, as css-overflow-4 says for `text-wrap-style: balance`:
 * each forced-break group among them is balanced as its own set, the last ending at @p limit (where the clamp cut the
 * text, less what the truncation mark displaced), and the last line holding the mark (@p reserve) as well as its text.
 * The lines are the stable ones on entry; a group that cannot be balanced keeps them.
 */
void glayinline_lay_rebalance_kept(const LI_Paragraph * p, LI_Room room, size_t kept, size_t limit,
    LI_Length reserve, size_t * starts, bool * hyphened) {
  if (p->any_phrase) return;
  for (size_t first = 0; first < kept;) {
    size_t last = first + 1;

    while (last < kept && !(starts[last] > 0 && glayinline_lay_ends_line(&p->units[starts[last] - 1]))) last++;
    const size_t n = last - first;
    const size_t end = last < kept ? starts[last] : limit;
    if (n >= 2 && n <= 10) {
      GroupPlace place = {p, first, room, kept - 1, reserve};
      size_t bounds[11];
      bool hyphens[10];

      memcpy(bounds, starts + first, n * sizeof *bounds);
      memcpy(hyphens, hyphened + first, n * sizeof *hyphens);
      if (glayinline_lay_balance_optimum(p, starts[first], end, n, 0, false, group_line_fits, &place, bounds, hyphens)
          && glayinline_lay_hyphen_limits_hold(p, bounds, hyphens, 0, n, 0, false)) {
        memcpy(starts + first, bounds, n * sizeof *bounds);
        memcpy(hyphened + first, hyphens, n * sizeof *hyphens);
      }
    }
    first = last;
  }
}

/** The end of the line from @p start to @p end once a mark of @p reserve is put at its end in @p room: as many of its
 *  units as fit beside the mark. */
size_t glayinline_lay_clamp_cut(const LI_Paragraph * p, size_t line, size_t start, size_t end, LI_Room room,
    LI_Length reserve) {
  LI_Band band = measure_band(room);

  if (!glayinline_lay_indent_band(p, line, start, &band)) band = measure_band(room);
  const int64_t tab_origin = glayinline_lay_tab_origin(p, start, band.start, band.width, room.width);
  while (end > start && balanced_line_width_with(p, start, end, false, tab_origin, band.width, band.width_part, reserve.part)
      + reserve.steps > band.width) end--;
  return end;
}

/** Where the content that ends before unit @p x ends without the spaces that would hang there. */
static size_t without_ellipsis_spaces(const LI_Paragraph * p, size_t start, size_t x) {
  while (x > start && ((p->units[x - 1].hard && p->units[x - 1].space) || ellipsis_takes(p, &p->units[x - 1]))) x--;
  return x;
}

/** The room the units [start, content_end) take with the mark after them, a cloned element's end edge repeated where the
 *  line ends inside it. */
static int64_t ellipsis_need(const LI_Paragraph * p, size_t start, size_t content_end, size_t x, int64_t tab_origin,
    LI_Room room, LI_Length reserve) {
  return (int64_t)units_width(p, start, content_end, x, tab_origin)
      + (content_end > start ? p->units[content_end - 1].rare->line_trail : 0)
      + glayinline_lay_over_with(p, start, content_end, room.part, reserve.part) + reserve.steps;
}

/**
 * The block ellipsis cut on the line [start, end): at the last soft wrap opportunity (not an overflow-wrap one, not a
 * hyphenation point), or before the forced break that ends the line, at which the units from @p start and @p reserve
 * fit @p room: the unit the mark goes before. The spaces before the opportunity that would hang at a line's end are
 * not measured: css-overflow-4 removes them before the mark goes in, so the mark goes before them, and the line that
 * holds it ends past them (they hang after it). When no opportunity leaves room, the line is cut between any two
 * typographic character units of what is before the first, whatever forbids a break there: `nowrap`, `word-break`, a
 * no-break space or a joiner. @p start when not one of them fits beside the mark.
 */
size_t glayinline_lay_ellipsis_cut(const LI_Paragraph * p, size_t start, size_t end, int64_t tab_origin,
    LI_Room room, LI_Length reserve) {
  const GUNI_BreakOptions graphemes = {.kind = GUNI_BREAK_GRAPHEME};
  size_t best = start, last = end < p->unit_count ? end : p->unit_count;
  bool found = false;

  for (size_t x = start + 1; x <= end && x <= p->unit_count; x++) {
    const Unit * u = &p->units[x - 1];
    /* A forced break is an opportunity too: the line's content ends before it, and the mark can follow that. */
    if (!u->hard && !u->opportunity && x < p->unit_count) continue;
    const size_t content_end = without_ellipsis_spaces(p, start, x);
    const int64_t need = ellipsis_need(p, start, content_end, x, tab_origin, room, reserve);
    /* A line that ends at a hyphenation point shows its hyphen before the mark. */
    const bool hyphen = !u->hard && u->hyphen && content_end == x && x < p->unit_count;
    if (need + (hyphen ? glayinline_lay_hyphen_over(p, start, x, x, u, room.part) : 0) <= room.width) {
      best = content_end;
      found = true;
    }
    else if (!hyphen || need > room.width) {
      last = x;
      break;
    }
    if (glayinline_lay_ends_line(u)) break;
  }
  if (found) return best;
  for (size_t x = last; x > start; x--) {
    /* (A cluster of the font's may be part of a grapheme cluster, as a number sign is of the one it begins.) */
    if (x < p->unit_count && !guni_break_at_codepoints(&graphemes, p->cps, p->length, p->units[x].cp_start)) continue;
    const size_t content_end = without_ellipsis_spaces(p, start, x);
    if (ellipsis_need(p, start, content_end, x, tab_origin, room, reserve) <= room.width) return content_end;
  }
  return start;
}
