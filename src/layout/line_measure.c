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
 * Measuring a line: its metrics, inline boxes and the strings shaped for hyphens and ellipses.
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

/** Shape a short string in a span's style and first face. */
GLAYINLINE_Result glayinline_lay_shape_string(const LI_Paragraph * p, size_t span,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force,
    GLAYINLINE_Error * error) {
  return glayinline_lay_shape_string_dir(p, span, text, text_count, glyphs, count, total, run, force, -1,
      ELL_GLYPHS, error);
}

/** As glayinline_lay_shape_string(), in a given direction: @p rtl 1 or 0, or -1 for the paragraph's own. */
GLAYINLINE_Result glayinline_lay_shape_string_dir(const LI_Paragraph * p, size_t span,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force, int rtl,
    size_t cap, GLAYINLINE_Error * error) {
  return glayinline_lay_shape_string_face(p, span, 0, text, text_count, glyphs, count, total, run, force, rtl, cap,
      error);
}

/** As glayinline_lay_shape_string_dir(), with the span's face number @p face in place of the first. */
GLAYINLINE_Result glayinline_lay_shape_string_face(const LI_Paragraph * p, size_t span, size_t face,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force, int rtl,
    size_t cap, GLAYINLINE_Error * error) {
  const LI_TextStyle * style = &p->styles[span];
  GFNT_ShapeOptions so;
  GFNT_FaceRuns fr;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  uint16_t upem = 0;
  GFNT_F16Dot16 scale;
  uint8_t orient = GLAYINLINE_ORIENT_RUN_HORIZONTAL;
  bool upright;

  memset(&so, 0, sizeof so);
  memset(&fr, 0, sizeof fr);
  glayinline_lay_shape_options(p, style, &so);
  if (face) {
    // One face of the list, at its own location.
    so.face_variations = NULL;
    so.variation = glayinline_lay_face_variation(style, face);
  }
  if (text_count) {
    if (force >= 0) {
      orient = (uint8_t)force;
    }
    else if ((r = glayinline_lay_string_orientation(p, span, text[0], 0, &orient, error)) != GLAYINLINE_OK) {
      return r;
    }
  }
  upright = text_count && orient == GLAYINLINE_ORIENT_RUN_UPRIGHT;
  so.direction = upright ? GFNT_DIRECTION_TTB
                         : (rtl >= 0 ? rtl : (p->para_level & 1)) ? GFNT_DIRECTION_RTL
                                                                  : GFNT_DIRECTION_LTR;
  *count = 0;
  *total = 0;
  {
    GFNT_Error font_error;
    GFNT_Result fr_result;

    gfnt_error_clear(&font_error);
    fr_result = gfnt_faces_shape(style->faces + face, 1, text, text_count, &so, p->allocator, &fr,
        &font_error);
    if (fr_result != GFNT_OK) {
      return glayinline_lay_error_font(error, fr_result, &font_error, 0,
          "could not shape a span's text to measure it");
    }
  }
  memset(run, 0, sizeof *run);
  run->face = style->faces[face];
  run->face_index = face;
  run->span = span;
  run->level = p->para_level;
  run->orient = orient;
  if ((r = glayinline_lay_face_size(p, style, face, run->face, 0, &run->size, error)) != GLAYINLINE_OK
      || (r = glayinline_lay_scale_metrics(run->face, style, run, &upem, 0, error)) != GLAYINLINE_OK) {
    gfnt_face_runs_free(&fr);
    return r;
  }
  if (!glayinline_lay_set_inline_metrics(p, run, style)) {
    gfnt_face_runs_free(&fr);
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a span has invalid computed line metrics");
  }
  int64_t scale_wide = ((int64_t)run->size * 1024 + upem / 2) / upem;
  if (scale_wide > INT32_MAX) {
    gfnt_face_runs_free(&fr);
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "span size exceeds the supported metric range");
  }
  scale = (GFNT_F16Dot16)scale_wide;
  /* One face is shaped, so one run comes back; its synthetic scales are the string's. */
  if (fr.count) {
    run->small_caps_scale = fr.runs[0].run.small_caps_scale;
    run->position_scale = fr.runs[0].run.position_scale;
  }
  for (size_t k = 0; k < fr.count; k++) {
    for (size_t g = 0; g < fr.runs[k].run.count && *count < cap; g++) {
      const GFNT_ShapedGlyph * sg = &fr.runs[k].run.glyphs[g];
      PGlyph * pg = &glyphs[(*count)++];

      if (r == GLAYINLINE_OK) {
        r = glayinline_lay_take_glyph(pg, sg, run, style, scale, upright, p->allocator);
      }
      else {
        memset(pg, 0, sizeof *pg);
        pg->glyph = sg->glyph;
        pg->cluster = (uint32_t)sg->cluster;
      }
      *total += pg->advance;
    }
  }
  gfnt_face_runs_free(&fr);
  return r;
}

/** An ink box in line coordinates, or nothing. */
typedef struct {
  bool set;
  GFNT_F26Dot6 l, t, r, b;
} InkBox;

bool glayinline_lay_inline_shift(const LI_Paragraph * p, const PRun * run,
    GFNT_F26Dot6 line_ascent, GFNT_F26Dot6 line_descent, GFNT_F26Dot6 * out) {
  const PRun * root = &p->fallback_metrics;
  int64_t shift;
  if (run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_TOP) {
    shift = (int64_t)line_ascent - run->inline_ascent;
  } else if (run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_BOTTOM) {
    shift = (int64_t)run->inline_descent - line_descent;
  } else {
    switch (run->alignment) {
      case GLAYINLINE_ALIGNMENT_TEXT_TOP: shift = (int64_t)root->inline_ascent - run->inline_ascent; break;
      case GLAYINLINE_ALIGNMENT_TEXT_BOTTOM: shift = (int64_t)run->inline_descent - root->inline_descent; break;
      case GLAYINLINE_ALIGNMENT_MIDDLE:
        shift = ((int64_t)root->x_height - run->inline_ascent + run->inline_descent) / 2;
        break;
      default: shift = 0; break;
    }
    shift += run->shift;
  }
  if (shift < INT32_MIN || shift > INT32_MAX) return false;
  *out = (GFNT_F26Dot6)shift;
  return true;
}

/** Measure the shaped units that will be placed on one line. */
LayoutLineState glayinline_lay_measure_line(const LI_Paragraph * p, size_t start, size_t end,
    GFNT_F26Dot6 width, GFNT_F26Dot6 top_y, GFNT_F26Dot6 tab_origin, GFNT_F26Dot6 * ew,
    GFNT_F26Dot6 * tabadv, GFNT_F26Dot6 * ruby_reclaim, GFNT_F26Dot6 * spacing_trim) {
  LayoutLineState state = {0};
  GFNT_F26Dot6 pos = 0;
  int64_t annotation_over = 0, annotation_under = 0;
  bool inline_mode = p->options.strut;
  bool inline_has_box = false, annotation_on_line = false;

  for (size_t j = start; j < end; j++) {
    const PRun * run = &p->runs[p->units[j].run];
    const LI_TextStyle * style = &p->styles[run->span];
    if (style->line_height.kind != GLAYINLINE_LINE_HEIGHT_NORMAL
        || run->alignment != GLAYINLINE_ALIGNMENT_BASELINE
        || run->baseline_shift != GLAYINLINE_BASELINE_SHIFT_NONE) inline_mode = true;
  }
  for (size_t i = 0; i < p->annotation_count; i++) {
    if (p->annotations[i].unit_end > start && p->annotations[i].unit_start < end) {
      inline_mode = true;
      annotation_on_line = true;
    }
  }
  if (inline_mode) {
    state.ascent = state.descent = INT32_MIN;
    state.gap = -1; /* sentinel: placement uses the union box */
  }

  state.unit_start = start;
  state.unit_end = end;
  state.available_width = width;
  state.top_y = top_y;
  for (size_t j = start; j < end; j++) spacing_trim[j] = 0;
  for (size_t j = start; j < end; j++) {
    const Unit * unit = &p->units[j];
    const PRun * run = &p->runs[unit->run];
    int64_t trim_current = 0, trim_previous = 0;
    size_t group_start = 0;
    const PAnnotation * group = NULL;
    GFNT_F26Dot6 refund = glayinline_lay_ruby_right_refund(p, start, j, &group, &group_start);

    if (unit->g_hi > unit->g_lo) ruby_reclaim[unit->g_hi - 1] = 0;
    if (refund) {
      if (!group) {
        state.invalid = true;
      }
      else {
        GFNT_F26Dot6 left = refund;
        for (size_t k = j; k > group_start && left > 0;) {
          Unit * base = &p->units[--k];
          GFNT_F26Dot6 share = glayinline_lay_ruby_unit_share(group, k, group->break_extra);
          if (share > left) share = left;
          if (share > ew[k]) {
            state.invalid = true;
            break;
          }
          ew[k] -= share;
          pos -= share;
          left -= share;
          if (base->g_hi > base->g_lo) ruby_reclaim[base->g_hi - 1] += share;
        }
        if (left) state.invalid = true;
      }
    }

    if (j > start && p->units[j - 1].autospace_after) {
      ew[j - 1] += p->units[j - 1].autospace_after;
      pos += p->units[j - 1].autospace_after;
    }
    glayinline_lay_text_spacing_trims(p, j, j == start, j > start, &trim_current, &trim_previous);
    /* A trim takes at most what the unit occupies; a unit that negative spacing has given a negative
     * width has nothing to give, and keeps its width. */
    if (j > start && trim_previous > ew[j - 1]) trim_previous = ew[j - 1] > 0 ? ew[j - 1] : 0;
    if (trim_previous) {
      ew[j - 1] -= (GFNT_F26Dot6)trim_previous;
      pos -= trim_previous;
      spacing_trim[j - 1] += (GFNT_F26Dot6)trim_previous;
    }
    /* A line that starts inside a cloned element repeats that element's start edge before its first unit. */
    ew[j] = glayinline_lay_eff_width_at(p, unit, pos + (j == start ? unit->line_lead : 0), tab_origin);
    if (j == start) ew[j] += unit->line_lead;
    trim_current = glayinline_lay_trim_clamp(p, j, trim_current, ew[j]);
    ew[j] -= (GFNT_F26Dot6)trim_current;
    spacing_trim[j] += (GFNT_F26Dot6)trim_current;
    pos += ew[j];
    if (unit->tab) {
      tabadv[unit->g_lo] = ew[j] - unit->edge_before - unit->edge_after - (j == start ? unit->line_lead : 0);   /* the tab glyph's own distance */
    }
    if (inline_mode) {
      int64_t a = run->inline_ascent, d = run->inline_descent;
      GFNT_F26Dot6 shift = 0;
      if (run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_TOP
          || run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_BOTTOM) continue;
      if (!glayinline_lay_inline_shift(p, run, 0, 0, &shift)) {
        state.invalid = true;
        continue;
      }
      a += shift; d -= shift;
      if (a < INT32_MIN || a > INT32_MAX || d < INT32_MIN || d > INT32_MAX) {
        state.invalid = true;
        continue;
      }
      inline_has_box = true;
      if (a > state.ascent) state.ascent = a;
      if (d > state.descent) state.descent = d;
    } else {
      int64_t thickness = (int64_t)run->ascent + run->descent + run->gap;
      if (thickness < INT32_MIN || thickness > INT32_MAX) {
        state.invalid = true;
        continue;
      }
      if (run->ascent > state.ascent) state.ascent = run->ascent;
      if (run->descent > state.descent) state.descent = run->descent;
      if (run->gap > state.gap) state.gap = run->gap;
      if (thickness > state.thickness) {
        state.thickness = (GFNT_F26Dot6)thickness;
      }
    }
  }
  if (inline_mode && p->options.strut) {
    const PRun * root = &p->fallback_metrics;
    int64_t a = (int64_t)root->inline_ascent + root->shift;
    int64_t d = (int64_t)root->inline_descent - root->shift;
    if (a < INT32_MIN || a > INT32_MAX || d < INT32_MIN || d > INT32_MAX) {
      state.invalid = true;
    }
    inline_has_box = true;
    if (a > state.ascent) state.ascent = a;
    if (d > state.descent) state.descent = d;
  }
  for (size_t i = 0; i < p->annotation_count; i++) {
    const PAnnotation * annotation = &p->annotations[i];
    int64_t height;
    if (annotation->unit_end <= start || annotation->unit_start >= end) continue;
    height = (int64_t)annotation->ascent + annotation->descent;
    if (annotation->descriptor.position == GLAYINLINE_ANNOTATION_UNDER) annotation_under += height;
    else annotation_over += height;
  }
  if (annotation_over > INT32_MAX || annotation_under > INT32_MAX) state.invalid = true;
  if (annotation_over > 0) {
    int64_t a = (int64_t)state.ascent + annotation_over;
    if (a > INT32_MAX) state.invalid = true;
    else state.ascent = (GFNT_F26Dot6)a;
  }
  if (annotation_under > 0) {
    int64_t d = (int64_t)state.descent + annotation_under;
    if (d > INT32_MAX) state.invalid = true;
    else state.descent = (GFNT_F26Dot6)d;
  }
  if (annotation_on_line) inline_has_box = true;
  if (inline_mode && !inline_has_box && start < end) {
    const PRun * run = &p->runs[p->units[start].run];
    state.ascent = run->inline_ascent;
    state.descent = run->inline_descent;
  }
  if (inline_mode && start < end) {
    for (size_t j = start; j < end; j++) {
      const PRun * run = &p->runs[p->units[j].run];
      int64_t a, d;
      GFNT_F26Dot6 shift;
      if (run->baseline_shift != GLAYINLINE_BASELINE_SHIFT_TOP
          && run->baseline_shift != GLAYINLINE_BASELINE_SHIFT_BOTTOM) continue;
      if (!glayinline_lay_inline_shift(p, run, state.ascent, state.descent, &shift)) {
        state.invalid = true;
        continue;
      }
      a = (int64_t)run->inline_ascent + shift;
      d = (int64_t)run->inline_descent - shift;
      if (a < INT32_MIN || a > INT32_MAX || d < INT32_MIN || d > INT32_MAX) {
        state.invalid = true;
        continue;
      }
      if (a > state.ascent) state.ascent = (GFNT_F26Dot6)a;
      if (d > state.descent) state.descent = (GFNT_F26Dot6)d;
    }
  }
  state.hang_from = end;
  if (state.hang_from > start && p->units[state.hang_from - 1].hard) {
    state.hang_from--;
  }
  while (glayinline_lay_spaces_hang(p)
      && state.hang_from > start && p->units[state.hang_from - 1].space) {
    state.hang_from--;
  }
  /* ... and a cloned end edge after the last unit that does not hang, where the line ends inside its element. */
  if (state.hang_from > start) ew[state.hang_from - 1] += p->units[state.hang_from - 1].line_trail;
  for (size_t j = start; j < state.hang_from; j++) {
    state.natural += ew[j];
  }
  /* What hangs takes no room, but an end edge after it stays against the text before it (placement puts it there). */
  for (size_t j = state.hang_from; j < end; j++) {
    if (j > start) state.natural += p->units[j].edge_after;
  }
  if (start == 0 && glayinline_lay_hang_start(p, 0)) state.start_hang = 1;
  if (p->hang_mixed && state.hang_from > start) {
    /* The units at the line's visual edges, found from its visual order, hang. */
    size_t su, eu;
    int64_t sa, ea;

    glayinline_lay_hang_line(p, start, state.hang_from, state.natural, width, ew, &su, &sa, &eu, &ea);
    if (sa > 0) {
      ew[su] -= (GFNT_F26Dot6)sa;
      state.natural -= (GFNT_F26Dot6)sa;
      spacing_trim[su] += (GFNT_F26Dot6)sa;
      state.start_hang = su + 1;
    }
    if (ea > 0) {
      ew[eu] -= (GFNT_F26Dot6)ea;
      state.natural -= (GFNT_F26Dot6)ea;
      spacing_trim[eu] += (GFNT_F26Dot6)ea;
      state.end_hang = eu + 1;
    }
  }
  else if (state.hang_from > start) {
    /* A closing mark or a stop that hangs takes no room, and the line is that much narrower. */
    const size_t last = state.hang_from - 1;
    const int64_t hung = ew[last] > 0
        ? glayinline_lay_hang_end(p, last, last + 1, ew[last], state.natural, width) : 0;

    if (hung > 0) {
      ew[last] -= (GFNT_F26Dot6)hung;
      state.natural -= (GFNT_F26Dot6)hung;
      spacing_trim[last] += (GFNT_F26Dot6)hung;
      state.end_hang = last + 1;
    }
  }
  if (state.hang_from > start && !state.end_hang
      && (state.natural > width || glayinline_lay_text_spacing_end_always_trim(p, state.hang_from - 1))
      && glayinline_lay_text_spacing_end_fit_trim(p, state.hang_from - 1)) {
    size_t last = state.hang_from - 1;
    if (glayinline_lay_text_spacing_punctuation(p, &p->units[last]) == TEXT_SPACING_CLOSE) {
      int64_t trim_end = glayinline_lay_text_spacing_half_ic(p, last);
      if (trim_end && (glayinline_lay_text_spacing_end_always_trim(p, last) || state.natural - trim_end <= width)
          && trim_end <= ew[last]) {
        ew[last] -= (GFNT_F26Dot6)trim_end;
        state.natural -= (GFNT_F26Dot6)trim_end;
        spacing_trim[last] += (GFNT_F26Dot6)trim_end;
      }
    }
  }
  if (start == end && !p->options.strut) {
    const PRun * run = start < p->unit_count ? &p->runs[p->units[start].run]
                                              : &p->fallback_metrics;
    const PRun * source = p->run_count ? (start > 0 ? &p->runs[p->units[start - 1].run] : run)
                                        : run;

    state.ascent = source->ascent;
    state.descent = source->descent;
    state.gap = source->gap;
    state.thickness = state.ascent + state.descent + state.gap;
  }
  if (inline_mode) {
    int64_t thickness = (int64_t)state.ascent + state.descent;
    if (thickness < INT32_MIN || thickness > INT32_MAX) state.invalid = true;
    else state.thickness = (GFNT_F26Dot6)thickness;
  }
  return state;
}
