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
 * The size and place of an initial letter.
 */

#include "engine.h"
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/metrics.h>
#include <math.h>
#include "layout_internal.h"

/** The most lines an initial letter may span. */
#define LETTER_LINES_MAX 1000

static GLAYINLINE_Result cap_ratio(const GLAYINLINE_TextStyle * style, const char * what, double * out,
    GLAYINLINE_Error * error) {
  const GFNT_Variation * variation = style->face_variations ? style->face_variations[0] : style->variation;
  double ratio = 0;
  GLAYINLINE_Result r;

  if (!style->faces || !style->face_count || !style->faces[0]) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, what);
  }
  if ((r = glayinline_lay_face_height_ratio(style->faces[0], variation, false, 0, &ratio, error)) != GLAYINLINE_OK) {
    return r;
  }
  *out = ratio;
  return GLAYINLINE_OK;
}

/**
 * Where a style's alignment points for @p align lie, per em: the over point's height above the alphabetic baseline and the
 * under point's depth below it. `alphabetic` is the cap height and the baseline; `ideographic` the ideographic character
 * face's edges (BASE `icft` and `icfb`; the ascent and descent where the face has none, as CSS Inline 3's Appendix A allows);
 * `hanging` the BASE `hang` baseline (the .6em that the Appendix suggests without one) and the baseline; `leading` the
 * ascent and descent, which the caller adds a body's half-leading to.
 */
static GLAYINLINE_Result align_ratios(const GLAYINLINE_TextStyle * style, GLAYINLINE_InitialLetterAlign align, double * over,
    double * under, GLAYINLINE_Error * error) {
  const GFNT_Variation * variation = style->face_variations ? style->face_variations[0] : style->variation;
  GFNT_LineMetrics metrics;
  GFNT_Error font_error;
  GFNT_Result got;
  uint16_t upem = 0;
  double coordinate;
  int32_t value;

  if (align == GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC) {
    *under = 0;
    return cap_ratio(style, "a style has no face", over, error);
  }
  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(style->faces[0], &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  if ((got = gfnt_face_line_metrics(style->faces[0], style->line_metrics, variation, &metrics, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's line metrics");
  }
  *over = (double)metrics.ascent / upem;
  *under = (double)-metrics.descent / upem;
  if (align == GLAYINLINE_INITIAL_LETTER_ALIGN_IDEOGRAPHIC) {
    if (glayinline_lay_ideographic_baseline(style->faces[0], variation, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, true, &coordinate)) {
      *over = coordinate / upem;
    }
    if (glayinline_lay_ideographic_baseline(style->faces[0], variation, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, false, &coordinate)) {
      *under = -coordinate / upem;
    }
  }
  else if (align == GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING) {
    static const char scripts[][5] = {"deva", "beng", "guru", "gujr", "orya", "taml", "telu", "knda", "mlym", "sinh", "tibt"};

    *over = 0.6;
    *under = 0;
    for (size_t i = 0; i < sizeof scripts / sizeof scripts[0]; i++) {
      if (gfnt_face_baseline(style->faces[0], GFNT_TAG('h', 'a', 'n', 'g'), 0,
              GFNT_TAG(scripts[i][0], scripts[i][1], scripts[i][2], scripts[i][3]), variation, 0, &value)) {
        *over = (double)value / upem;
        break;
      }
    }
  }
  return GLAYINLINE_OK;
}

/** Check the body's side of an alignment: the align, the pitch, the first baseline, the size, the lines and a face. */
static GLAYINLINE_Result body_args_valid(const GLAYINLINE_TextStyle * body, GLAYINLINE_InitialLetterAlign align, double pitch,
    double first_baseline, size_t lines, GLAYINLINE_Error * error) {
  if ((unsigned)align > GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "an initial letter's alignment is not known");
  }
  if (!isfinite(pitch) || !(pitch > 0) || !isfinite(first_baseline) || first_baseline < 0 || !isfinite(body->size)
      || !(body->size > 0) || lines < 1 || lines > LETTER_LINES_MAX) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's lines, pitch, baseline or body size is out of range");
  }
  if (!body->faces || !body->face_count || !body->faces[0]) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "an initial letter's style has no face");
  }
  return GLAYINLINE_OK;
}

/**
 * The body's over point's height above its baseline and under point's depth below it, in pixels; for `leading` each widened
 * by the half-leading of a line of @p pitch. One measure for the letter's size and for an atomic letter's caller.
 */
static GLAYINLINE_Result body_points(const GLAYINLINE_TextStyle * body, GLAYINLINE_InitialLetterAlign align, double pitch,
    double * over, double * under, GLAYINLINE_Error * error) {
  double body_over, body_under;
  GLAYINLINE_Result r;

  if ((r = align_ratios(body, align, &body_over, &body_under, error)) != GLAYINLINE_OK) {
    return r;
  }
  body_over *= body->size;
  body_under *= body->size;
  if (align == GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING) {
    /* The body's edges are the half-leading edges of its line: the line box's own, in the line's pitch. */
    const double half_leading = (pitch - (body_over + body_under)) / 2;

    body_over += half_leading;
    body_under += half_leading;
  }
  *over = body_over;
  *under = body_under;
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result initial_letter_alignment_points_inner(const GLAYINLINE_TextStyle * body,
    GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline, size_t lines, double * over, double * under,
    GLAYINLINE_Error * error) {
  double body_over, body_under;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!body || !over || !under) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = body_args_valid(body, align, pitch, first_baseline, lines, error)) != GLAYINLINE_OK
      || (r = body_points(body, align, pitch, &body_over, &body_under, error)) != GLAYINLINE_OK) {
    return r;
  }
  *over = first_baseline - body_over;
  *under = first_baseline + (double)(lines - 1) * pitch + body_under;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_initial_letter_alignment_points(const GLAYINLINE_TextStyle * body,
    GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline, size_t lines, double * over, double * under,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error,
      initial_letter_alignment_points_inner(body, align, pitch, first_baseline, lines, over, under, &found), &found);
}

static GLAYINLINE_Result initial_letter_box_aligned_inner(const GLAYINLINE_TextStyle * body,
    const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline,
    size_t lines, size_t sink, GLAYINLINE_InitialLetterBox * out, GLAYINLINE_Error * error) {
  double body_over, body_under, letter_over, letter_under, size;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!body || !letter || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = body_args_valid(body, align, pitch, first_baseline, lines, error)) != GLAYINLINE_OK) {
    return r;
  }
  if (sink > lines) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's lines, pitch, baseline or body size is out of range");
  }
  if (!sink) {
    sink = lines;
  }
  if (!body->faces || !body->face_count || !body->faces[0] || !letter->faces || !letter->face_count || !letter->faces[0]) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "an initial letter's style has no face");
  }
  if ((r = body_points(body, align, pitch, &body_over, &body_under, error)) != GLAYINLINE_OK
      || (r = align_ratios(letter, align, &letter_over, &letter_under, error)) != GLAYINLINE_OK) {
    return r;
  }
  if (!(letter_over + letter_under > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's face has no height between its alignment points");
  }
  size = ((double)(lines - 1) * pitch + body_over + body_under) / (letter_over + letter_under);
  if (!isfinite(size) || !(size > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's size is out of range");
  }
  out->size = size;
  /* The letter's under point meets the body's under point on line `sink`. */
  out->baseline = first_baseline + (double)(sink - 1) * pitch + body_under - letter_under * size;
  out->extent = (double)sink * pitch;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_initial_letter_box_aligned(const GLAYINLINE_TextStyle * body,
    const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline,
    size_t lines, size_t sink, GLAYINLINE_InitialLetterBox * out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, initial_letter_box_aligned_inner(body, letter, align, pitch, first_baseline, lines, sink, out, &found), &found);
}

static GLAYINLINE_Result initial_letter_box_inner(const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter,
    double pitch, double first_baseline, size_t lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error) {
  return glayinline_initial_letter_box_aligned(body, letter, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch,
      first_baseline, lines, sink, out, error);
}

GLAYINLINE_Result glayinline_initial_letter_box(const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter,
    double pitch, double first_baseline, size_t lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, initial_letter_box_inner(body, letter, pitch, first_baseline, lines, sink, out, &found), &found);
}
