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
 * How much of a block's first and last line boxes `text-box-trim` takes away.
 */

#include "engine.h"
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/metrics.h>
#include <math.h>
#include "layout_internal.h"

GLAYINLINE_Result glayinline_text_box_trim(const GLAYINLINE_Layout * layout, const GLAYINLINE_TextStyle * root,
    GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, double * trim_start, double * trim_end,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Line * first, * last;
  const GFNT_Variation * variation;
  GFNT_LineMetrics metrics;
  GFNT_Error font_error;
  GFNT_Result got;
  GLAYINLINE_Result r;
  uint16_t upem = 0;
  double over_height = 0, under_depth = 0, ratio;

  glayinline_error_clear(error);
  if (!layout || !root || !trim_start || !trim_end || !layout->lines || !layout->line_count) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((unsigned)over > GLAYINLINE_TEXT_EDGE_ALPHABETIC || (unsigned)under > GLAYINLINE_TEXT_EDGE_ALPHABETIC
      || over == GLAYINLINE_TEXT_EDGE_ALPHABETIC || under == GLAYINLINE_TEXT_EDGE_CAP
      || under == GLAYINLINE_TEXT_EDGE_EX) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a text box edge is not one that side can have (over: text, cap or ex; under: text or alphabetic)");
  }
  if (layout->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB) {
    return glayinline_error_set(error, GLAYINLINE_ERR_UNSUPPORTED, 0, GFNT_GLYPH_NONE,
        "text-box-trim is built for horizontal text only");
  }
  if (!root->faces || !root->face_count || !root->faces[0] || !isfinite(root->size) || !(root->size > 0)
      || root->size_adjust.metric != GLAYINLINE_SIZE_ADJUST_NONE) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the root style needs a face and a size, and font-size-adjust is not applied here");
  }
  variation = root->face_variations ? root->face_variations[0] : root->variation;
  if (over == GLAYINLINE_TEXT_EDGE_AUTO) {
    over = GLAYINLINE_TEXT_EDGE_TEXT;
  }
  if (under == GLAYINLINE_TEXT_EDGE_AUTO) {
    under = GLAYINLINE_TEXT_EDGE_TEXT;
  }
  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(root->faces[0], &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  if (over == GLAYINLINE_TEXT_EDGE_TEXT || under == GLAYINLINE_TEXT_EDGE_TEXT) {
    if ((got = gfnt_face_line_metrics(root->faces[0], root->line_metrics, variation, &metrics, &font_error))
        != GFNT_OK) {
      return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's line metrics");
    }
    if (over == GLAYINLINE_TEXT_EDGE_TEXT) {
      over_height = (double)metrics.ascent * root->size / upem;
    }
    if (under == GLAYINLINE_TEXT_EDGE_TEXT) {
      under_depth = (double)-metrics.descent * root->size / upem;
    }
  }
  if (over == GLAYINLINE_TEXT_EDGE_CAP || over == GLAYINLINE_TEXT_EDGE_EX) {
    if ((r = glayinline_lay_face_height_ratio(root->faces[0], variation, over == GLAYINLINE_TEXT_EDGE_EX, 0, &ratio,
        error)) != GLAYINLINE_OK) {
      return r;
    }
    over_height = ratio * root->size;
  }
  first = &layout->lines[0];
  last = &layout->lines[layout->line_count - 1];
  // `leading` is the line box's own edge: nothing is trimmed on that side.
  *trim_start = over == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : (first->baseline - first->box.y) - over_height;
  *trim_end = under == GLAYINLINE_TEXT_EDGE_LEADING ? 0
      : (last->box.y + last->box.height - last->baseline) - under_depth;
  return GLAYINLINE_OK;
}
