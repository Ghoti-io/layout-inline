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

/**
 * An ideographic baseline from the face's BASE table, in font units above the origin of its glyphs (CSS Inline 3 takes the
 * `ideographic` edges from the ideographic em box's `idtp` and `ideo` and the `ideographic-ink` ones from the character
 * face's `icft` and `icfb`). The table's own entry for the script that CJK text is set in, or its default script's.
 */
bool glayinline_lay_ideographic_baseline(const GFNT_Face * face, const GFNT_Variation * variation, GLAYINLINE_TextEdge edge,
    bool over, double * out) {
  int32_t value;

  if (edge == GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK
      && gfnt_face_baseline(face, over ? GFNT_TAG('i', 'c', 'f', 't') : GFNT_TAG('i', 'c', 'f', 'b'), 0,
          GFNT_TAG('h', 'a', 'n', 'i'), variation, 0, &value)) {
    *out = value;
    return true;
  }
  if (gfnt_face_baseline(face, over ? GFNT_TAG('i', 'd', 't', 'p') : GFNT_TAG('i', 'd', 'e', 'o'), 0,
          GFNT_TAG('h', 'a', 'n', 'i'), variation, 0, &value)) {
    *out = value;
    return true;
  }
  return false;
}

/**
 * How far a text box edge of @p face at @p size is above (@p over) or below the origin of its glyphs, given the line
 * metrics' @p ascent or descent in @p height, which TEXT, AUTO and LEADING keep. The ideographic edges are the table's
 * baselines where the face has them. Where it does not, CSS Inline 3's Appendix A lets the ascent and descent stand in
 * for them (they "typically match" in a CJK face); Firefox 158.0.1 does the same for `ideographic` and ignores BASE
 * (measured; Chromium 156 rejects the keyword). The synthesis from the em box that the Appendix also describes is a
 * heuristic the UA "may" use, and is not used here.
 */
GLAYINLINE_Result glayinline_lay_text_edge(const GFNT_Face * face, const GFNT_Variation * variation,
    GLAYINLINE_TextEdge edge, bool over, double size, uint16_t upem, double * height, GLAYINLINE_Error * error) {
  if (edge == GLAYINLINE_TEXT_EDGE_CAP || edge == GLAYINLINE_TEXT_EDGE_EX) {
    double ratio;
    bool found;
    const GLAYINLINE_Result r = glayinline_lay_face_height_ratio(glayinline_allocator_default(), face, variation,
        edge == GLAYINLINE_TEXT_EDGE_EX, 0, &ratio, &found, error);
    if (r != GLAYINLINE_OK) return r;
    *height = ratio * size;
  }
  else if (edge == GLAYINLINE_TEXT_EDGE_ALPHABETIC) {
    LI_FaceBaselines table;

    glayinline_lay_face_baselines(face, variation, 0, upem, &table);
    *height = (over ? 1.0 : -1.0) * table.alphabetic * size / upem;
  }
  else if (edge == GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC || edge == GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK) {
    double coordinate;
    if (glayinline_lay_ideographic_baseline(face, variation, edge, over, &coordinate)) {
      *height = (over ? coordinate : -coordinate) * size / upem;
    }
  }
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_face_height(const GFNT_Face * face, const GFNT_Variation * variation, bool cap,
    const GLAYINLINE_Allocator * allocator, double * em, bool * found, GLAYINLINE_Error * error) {
  double ratio = 0;
  bool shown = false;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!face || !em) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a height needs a face and somewhere to go");
  }
  if ((r = glayinline_lay_face_height_ratio(allocator ? allocator : glayinline_allocator_default(), face, variation, !cap, 0,
           &ratio, &shown, error)) != GLAYINLINE_OK) {
    return r;
  }
  *em = ratio;
  if (found) *found = shown;
  return GLAYINLINE_OK;
}

const GFNT_Face * glayinline_lay_first_font(const GLAYINLINE_TextStyle * style, const GFNT_Variation ** variation) {
  size_t first;

  *variation = NULL;
  if (!style->faces || !style->face_count || !style->faces[0]) {
    return NULL;
  }
  first = gfnt_first_available_face(style->faces, style->face_count);
  *variation = style->face_variations ? style->face_variations[first] : style->variation;
  return style->faces[first];
}

GLAYINLINE_Result glayinline_face_size(const GLAYINLINE_TextStyle * style, size_t face, double * size,
    GLAYINLINE_Error * error) {
  const GFNT_Face * reference;
  const GFNT_Variation * variation;
  const GLAYINLINE_SizeAdjust * adjust;
  double factor = 1.0;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!style || !size || !(reference = glayinline_lay_first_font(style, &variation))
      || face >= style->face_count || !style->faces[face] || !__builtin_isfinite(style->size)
      || !(style->size >= 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "the style needs a face and a size");
  }
  adjust = &style->size_adjust;
  if ((unsigned)adjust->metric > GLAYINLINE_SIZE_ADJUST_IC_HEIGHT || (adjust->metric != GLAYINLINE_SIZE_ADJUST_NONE
      && !adjust->from_font && !(__builtin_isfinite(adjust->value) && adjust->value >= 0))) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "size_adjust has no such metric, or a value that is negative or not a number");
  }
  if ((r = glayinline_lay_size_adjust_factor(glayinline_allocator_default(), adjust->metric, adjust->from_font,
          adjust->value, reference, variation, style->faces[face],
          style->face_variations ? style->face_variations[face] : style->variation, 0, &factor, error)) != GLAYINLINE_OK) {
    return r;
  }
  factor *= style->size;
  if (!__builtin_isfinite(factor)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the size, after font-size-adjust, is not finite");
  }
  *size = factor;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_first_font_size(const GLAYINLINE_TextStyle * style, double * size, GLAYINLINE_Error * error) {
  return glayinline_face_size(style, style && style->faces ? gfnt_first_available_face(style->faces, style->face_count) : 0, size, error);
}

static GLAYINLINE_Result text_box_trim_inner(const GLAYINLINE_Layout * layout, const GLAYINLINE_TextStyle * root,
    GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, double * trim_start, double * trim_end,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Line * first, * last;
  const GFNT_Face * face;
  const GFNT_Variation * variation;
  GFNT_LineMetrics metrics;
  GFNT_Error font_error;
  GFNT_Result got;
  GLAYINLINE_Result r;
  uint16_t upem = 0;
  double size, factor = 1.0, ascent, descent, over_height = 0, under_depth = 0;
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
  face = glayinline_lay_first_font(root, &variation);
  if (!face || !__builtin_isfinite(root->size) || !(root->size >= 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the root style needs a face and a size");
  }
  if ((r = glayinline_lay_size_adjust_factor(glayinline_allocator_default(), root->size_adjust.metric,
          root->size_adjust.from_font, root->size_adjust.value, face, variation, face, variation,
          0, &factor, error)) != GLAYINLINE_OK) {
    return r;
  }
  size = root->size * factor;
  if (!__builtin_isfinite(size) || !(size >= 0)) { /* (0 is a size: all its edges are the baseline) */
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the root style's size, after font-size-adjust, is out of range");
  }
  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(face, &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  if ((got = gfnt_face_line_metrics(face, root->line_metrics, variation, &metrics, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's line metrics");
  }
  ascent = glayinline_metric_on_grid((double)metrics.ascent * size / upem, root->metrics_step);
  descent = glayinline_metric_on_grid((double)-metrics.descent * size / upem, root->metrics_step);
  over_height = ascent;   /* `text` */
  under_depth = descent;
  if ((r = glayinline_lay_text_edge(face, variation, over, true, size, upem, &over_height, error))
          != GLAYINLINE_OK
      || (r = glayinline_lay_text_edge(face, variation, under, false, size, upem, &under_depth, error))
          != GLAYINLINE_OK) {
    return r;
  }
  first = &layout->lines[0];
  last = &layout->lines[layout->line_count - 1];
  if (!vertical) {
    // `leading` is the line box's own edge: nothing is trimmed on that side.
    /* The edges are measured from the origin of the root's glyphs, under the line's (dominant) one by the root's height. */
    const double lift = layout->dominant_baseline_height;
    *trim_start = over == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : (first->baseline + lift - first->box.y) - over_height;
    *trim_end = under == GLAYINLINE_TEXT_EDGE_LEADING ? 0
        : (last->box.y + last->box.height - last->baseline - lift) - under_depth;
    return GLAYINLINE_OK;
  }
  {
    /*
     * The root's content area has its ascent on the over side, which is the right in `vertical-rl` and `sideways-rl`,
     * and the left in `sideways-lr` (measured in Chromium 156 with Latin and CJK faces, a taller span on the line
     * changing nothing). In `vertical-lr` the first line is on the under side.
     */
    const bool start_is_over = layout->writing_mode != GLAYINLINE_WRITING_VERTICAL_LR;
    /* The axis is the line's descent from its left edge and its ascent from its right. The content area is about the
     * dominant baseline there: centred on a central one, standing on an alphabetic one (the sideways modes and
     * text-orientation: sideways under `auto`), its ascent toward the over side. */
    const bool over_left = layout->writing_mode == GLAYINLINE_WRITING_SIDEWAYS_LR;
    const double over_reach = ascent - layout->dominant_baseline_height;
    const double under_reach = descent + layout->dominant_baseline_height;
    const double first_over = (over_left ? first->descent : first->ascent) - over_reach;
    const double first_under = (over_left ? first->ascent : first->descent) - under_reach;
    const double last_over = (over_left ? last->descent : last->ascent) - over_reach;
    const double last_under = (over_left ? last->ascent : last->descent) - under_reach;
    const double over_first = over == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : first_over + (ascent - over_height);
    const double over_last = over == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : last_over + (ascent - over_height);
    const double under_first = under == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : first_under + (descent - under_depth);
    const double under_last = under == GLAYINLINE_TEXT_EDGE_LEADING ? 0 : last_under + (descent - under_depth);

    *trim_start = start_is_over ? over_first : under_first;
    *trim_end = start_is_over ? under_last : over_last;
  }
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_text_box_trim(const GLAYINLINE_Layout * layout, const GLAYINLINE_TextStyle * root,
    GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, double * trim_start, double * trim_end,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, text_box_trim_inner(layout, root, over, under, trim_start, trim_end, &found), &found);
}
