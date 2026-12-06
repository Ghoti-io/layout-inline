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
  double size, factor = 1.0, ascent, descent, over_height = 0, under_depth = 0, ratio;
  bool vertical;

  glayinline_error_clear(error);
  if (!layout || !root || !trim_start || !trim_end || !layout->lines || !layout->line_count) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((unsigned)over > GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK || (unsigned)under > GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK
      || over == GLAYINLINE_TEXT_EDGE_ALPHABETIC || under == GLAYINLINE_TEXT_EDGE_CAP
      || under == GLAYINLINE_TEXT_EDGE_EX) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a text box edge is not one that side can have (over: text, cap, ex or ideographic; under: text, alphabetic or "
        "ideographic)");
  }
  vertical = layout->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  if (!root->faces || !root->face_count || !root->faces[0] || !isfinite(root->size) || !(root->size > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the root style needs a face and a size");
  }
  variation = root->face_variations ? root->face_variations[0] : root->variation;
  if (root->size_adjust.metric != GLAYINLINE_SIZE_ADJUST_NONE) {
    if ((r = glayinline_lay_size_adjust_factor(glayinline_allocator_default(), root->size_adjust.metric,
            root->size_adjust.from_font, root->size_adjust.value, root->faces[0], variation, root->faces[0], variation,
            0, &factor, error)) != GLAYINLINE_OK) {
      return r;
    }
  }
  size = root->size * factor;
  if (!isfinite(size) || !(size > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the root style's size, after font-size-adjust, is not more than zero");
  }
  /*
   * `auto`, `ideographic` and `ideographic-ink` need no case of their own: Chromium 156 trims all three as `text`
   * (measured), which is what the heights below start as.
   */
  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(root->faces[0], &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  if ((got = gfnt_face_line_metrics(root->faces[0], root->line_metrics, variation, &metrics, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's line metrics");
  }
  ascent = (double)metrics.ascent * size / upem;
  descent = (double)-metrics.descent * size / upem;
  over_height = ascent;   /* `text` */
  under_depth = descent;
  if (over == GLAYINLINE_TEXT_EDGE_CAP || over == GLAYINLINE_TEXT_EDGE_EX) {
    if ((r = glayinline_lay_face_height_ratio(root->faces[0], variation, over == GLAYINLINE_TEXT_EDGE_EX, 0, &ratio,
        error)) != GLAYINLINE_OK) {
      return r;
    }
    over_height = ratio * size;
  }
  if (under == GLAYINLINE_TEXT_EDGE_ALPHABETIC) {
    under_depth = 0;
  }
  first = &layout->lines[0];
  last = &layout->lines[layout->line_count - 1];
  if (!vertical) {
    // `leading` is the line box's own edge: nothing is trimmed on that side.
    *trim_start = over == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : (first->baseline - first->box.y) - over_height;
    *trim_end = under == GLAYINLINE_TEXT_EDGE_LEADING ? 0
        : (last->box.y + last->box.height - last->baseline) - under_depth;
    return GLAYINLINE_OK;
  }
  {
    /*
     * A column's baseline is its central axis, so the edges are placed as the browsers do (measured: Chromium 156,
     * Latin and CJK faces, a taller span on the line changing nothing): the root's content area sits centred in the
     * line's thickness with its ascent on the over side, which is the right in `vertical-rl` and `sideways-rl`, and the
     * left in `sideways-lr`. In `vertical-lr` the first line is on the under side.
     */
    const bool start_is_over = layout->writing_mode != GLAYINLINE_WRITING_VERTICAL_LR;
    const double first_half = (first->box.width - (ascent + descent)) / 2;
    const double last_half = (last->box.width - (ascent + descent)) / 2;
    const double over_first = over == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : first_half + (ascent - over_height);
    const double over_last = over == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : last_half + (ascent - over_height);
    const double under_first = under == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : first_half + (descent - under_depth);
    const double under_last = under == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : last_half + (descent - under_depth);

    *trim_start = start_is_over ? over_first : under_first;
    *trim_end = start_is_over ? under_last : over_last;
  }
  return GLAYINLINE_OK;
}
