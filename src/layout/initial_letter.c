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

GLAYINLINE_Result glayinline_initial_letter_box(const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter,
    double pitch, double first_baseline, size_t lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error) {
  double body_cap, letter_cap, size;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!body || !letter || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (!isfinite(pitch) || !(pitch > 0) || !isfinite(first_baseline) || first_baseline < 0 || !isfinite(body->size)
      || !(body->size > 0) || lines < 1 || lines > LETTER_LINES_MAX || sink > lines) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's lines, pitch, baseline or body size is out of range");
  }
  if (!sink) {
    sink = lines;
  }
  if ((r = cap_ratio(body, "the body style has no face", &body_cap, error)) != GLAYINLINE_OK
      || (r = cap_ratio(letter, "the letter style has no face", &letter_cap, error)) != GLAYINLINE_OK) {
    return r;
  }
  size = ((double)(lines - 1) * pitch + body_cap * body->size) / letter_cap;
  if (!isfinite(size) || !(size > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's size is out of range");
  }
  out->size = size;
  out->baseline = first_baseline + (double)(sink - 1) * pitch;
  out->extent = (double)sink * pitch;
  return GLAYINLINE_OK;
}
