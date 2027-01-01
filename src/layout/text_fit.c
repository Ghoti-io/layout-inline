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
 * The line scaling factors of CSS Text 5's `text-fit`.
 */

#include "engine.h"
#include <math.h>
#include "layout_internal.h"

static bool word_separator_at(const LI_Paragraph * p, size_t byte) {
  size_t lo = 0, hi = p->length;

  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;

    if (p->cp_byte[mid] < byte) lo = mid + 1;
    else hi = mid;
  }
  return lo < p->length && glayinline_lay_is_word_separator(p->cps[lo]);
}

/** The total inline size of a line's scalable parts: its text (a hanging space and an inline object are not) and the
 *  spacing that is proportional to the font size (`text-autospace`, and the letter- and word-spacing a span says is). */
static bool scalable_size(const LI_Paragraph * p, const LI_Layout * l, const LI_Line * line, LI_GlyphBuffer * buffer,
    int64_t * out) {
  int64_t total = 0;
  size_t lo = 0, hi = p->unit_count;

  for (size_t r = 0; r < line->run_count; r++) {
    const LI_LineRun * run = &line->runs[r];

    if (run->hanging || run->object) continue;
    const LI_TextStyle * style = &p->styles[run->span];
    const bool spaced = !run->hyphen && !run->ellipsis && (style->letter_spacing_scales || style->word_spacing_scales);

    const LI_PlacedGlyph * glyphs;

    if (!glayinline_lay_run_glyphs(l, run, buffer, &glyphs)) return false;
    for (size_t g = 0; g < run->glyph_count; g++) {
      const LI_PlacedGlyph * glyph = &glyphs[g];

      total += glyph->natural_advance;
      /* What spacing added after the glyph, less what of it is a length. */
      int64_t added = (int64_t)glyph->advance - glyph->natural_advance - glyph->space_before;

      if (!spaced || !added) continue;
      if (!style->letter_spacing_scales) added -= style->letter_spacing.steps;
      if (!style->word_spacing_scales && word_separator_at(p, glyph->cluster)) added -= style->word_spacing.steps;
      if (style->letter_spacing_scales || word_separator_at(p, glyph->cluster)) total += added;
    }
  }
  /* The first unit at or after the line's first byte. */
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;

    if (p->cp_byte[p->units[mid].cp_start] < line->start) lo = mid + 1;
    else hi = mid;
  }
  for (size_t j = lo; j + 1 < p->unit_count && p->cp_byte[p->units[j + 1].cp_start] < line->end; j++) {
    /* A gap lies between two units of the line, which is why the last one's is not counted. */
    if (p->units[j].autospace_after > 0) total += p->units[j].autospace_after;
  }
  *out = total;
  return true;
}

/** The ratio that would make a line's scalable parts fill its room exactly: the specification's (A + B) / A. A line with
 *  nothing to scale has 1; fixed parts that overflow by more than the scalable ones leave 0. */
static bool raw_factor(const LI_Paragraph * p, const LI_Layout * l, const LI_Line * line, LI_GlyphBuffer * buffer,
    double * out) {
  const bool vertical = l->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  const int64_t room = vertical ? line->box.height : line->box.width;
  int64_t scalable;
  if (!scalable_size(p, l, line, buffer, &scalable)) return false;
  /* The room left over, counting the spaces that hang: negative where the text overflows. */
  const double raw = scalable > 0 ? glayinline_lay_f64(scalable + room - line->extent) / glayinline_lay_f64(scalable) : 1.0;

  *out = raw < 0 ? 0 : raw;
  return true;
}

GLAYINLINE_Result glayinline_engine_text_fit(const LI_Paragraph * p, const LI_Layout * l, unsigned mode, unsigned scope,
    double limit, double * out, size_t capacity, size_t * count) {
  double smallest = 1.0;
  LI_GlyphBuffer buffer = {NULL, 0};
  GLAYINLINE_Result result = GLAYINLINE_OK;

  if (mode > 2 || scope > 2 || !count || (capacity && !out) || !(limit >= 0) || __builtin_isinf(limit)) {
    return GLAYINLINE_ERR_INVALID;
  }
  *count = l->line_count;
  if (scope == 0 && mode != 0) {
    /* One factor for all lines: the smallest. What follows a last forced break holds no text and is no line box (CSS 2,
     * 9.4.2: one with no text, no preserved white space and nothing else in it is "treated as not existing"). */
    bool any = false;
    for (size_t i = 0; i < l->line_count; i++) {
      double raw;

      if (l->lines[i].start == l->lines[i].end) continue;
      if (!raw_factor(p, l, &l->lines[i], &buffer, &raw)) {
        result = GLAYINLINE_ERR_OOM;
        break;
      }
      if (!any || raw < smallest) smallest = raw;
      any = true;
    }
  }
  for (size_t i = 0; result == GLAYINLINE_OK && i < l->line_count && i < capacity; i++) {
    double f = smallest;

    if (scope != 0 && !raw_factor(p, l, &l->lines[i], &buffer, &f)) {
      result = GLAYINLINE_ERR_OOM;
      break;
    }

    if (mode == 0 || (scope == 1 && l->lines[i].last)) {
      f = 1.0;
    }
    else if (mode == 1) {
      if (f < 1.0) f = 1.0;
      if (limit >= 1.0 && f > limit) f = limit;   /* a limit under 100% on `grow` is no limit */
    }
    else {
      if (f > 1.0) f = 1.0;
      if (limit > 0 && limit <= 1.0 && f < limit) f = limit;   /* and a limit over 100% on `shrink` */
    }
    out[i] = f;
  }
  glayinline_lay_glyph_buffer_free(l, &buffer);
  return result;
}
