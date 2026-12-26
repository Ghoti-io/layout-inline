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
 * Making a paragraph: itemise, shape and keep the units.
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
#include <ghoti.io/unicode/set.h>
#include <ghoti.io/unicode/utf.h>
#include <stdlib.h>
#include <string.h>
#include "kashida.h"
#include "layout_internal.h"

static GFNT_F26Dot6 scale_v(GFNT_F26Dot6 v, GFNT_F16Dot16 scale) {
  int64_t t = (int64_t)v * scale;

  return (GFNT_F26Dot6)((t >= 0 ? t + 32768 : t - 32768) / 65536);
}

/** The outline box of a glyph in pixels, read once. Only an OOM is an error. */
GLAYINLINE_Result glayinline_lay_glyph_ink(PGlyph * pg, const GFNT_Face * face, const GFNT_Variation * variation,
    GFNT_F16Dot16 scale, const GLAYINLINE_Allocator * allocator) {
  GFNT_Outline * outline = NULL;
  GFNT_Box box;
  GFNT_Result r;

  pg->has_ink = false;
  r = gfnt_face_glyph_outline(face, pg->glyph, variation, allocator,
      &outline, NULL);
  if (r == GFNT_ERR_OOM) {
    return GLAYINLINE_ERR_OOM;
  }
  if (r != GFNT_OK) {
    return GLAYINLINE_OK;
  }
  if (gfnt_outline_bounds(outline, &box) == GFNT_OK && !gfnt_box_is_empty(&box)) {
    pg->has_ink = true;
    pg->ix0 = scale_v(box.x_min, scale);
    pg->iy0 = scale_v(box.y_min, scale);
    pg->ix1 = scale_v(box.x_max, scale);
    pg->iy1 = scale_v(box.y_max, scale);
  }
  gfnt_outline_destroy(outline);
  return GLAYINLINE_OK;
}

const GFNT_Variation * glayinline_lay_face_variation(const LI_TextStyle * style, size_t face) {
  return style->face_variations && face < style->face_count ? style->face_variations[face] : style->variation;
}

size_t glayinline_lay_first_face(const LI_TextStyle * style) {
  return gfnt_first_available_face(style->faces, style->face_count);
}

/** The advance of one character, along the line or (@p vertical) down it, in font units; false without a glyph. */
static GLAYINLINE_Result character_advance(const GLAYINLINE_Allocator * allocator, const GFNT_Face * face,
    const GFNT_Variation * variation, uint32_t cp, bool vertical, size_t offset, int32_t * out, bool * found,
    GLAYINLINE_Error * error) {
  GFNT_ShapeOptions so;
  GFNT_ShapedRun run;
  GFNT_Error font_error;
  GFNT_Result got;

  memset(&so, 0, sizeof so);
  memset(&run, 0, sizeof run);
  gfnt_error_clear(&font_error);
  so.variation = variation;
  so.direction = vertical ? GFNT_DIRECTION_TTB : GFNT_DIRECTION_LTR;
  got = gfnt_face_shape(face, &cp, 1, &so, allocator, &run, &font_error);
  if (got != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, offset,
        "could not shape a character to measure a face for font-size-adjust");
  }
  *found = run.count == 1 && run.glyphs[0].glyph != 0;
  *out = *found ? (vertical ? -run.glyphs[0].y_advance : run.glyphs[0].x_advance) : 0;
  gfnt_shaped_run_free(&run);
  return GLAYINLINE_OK;
}

/*
 * The height a face's letters show where its OS/2 table does not give it, in 1/64 of a font unit; 0: none can be measured.
 * CSS Values 4, `ex` and `cap`: "UAs may determine the x-height from the height of a lowercase glyph". The glyph is the
 * "x" the height is named for, and the "H" for the cap height, as in both browsers (measured: Chromium 159, Firefox 162);
 * a face without an "x" is measured by that section's own heuristic, the "o" less how far it goes below the baseline.
 */
static GLAYINLINE_Result letter_height(const GLAYINLINE_Allocator * allocator, const GFNT_Face * face,
    const GFNT_Variation * variation, bool ex, size_t offset, int64_t * out, GLAYINLINE_Error * error) {
  GFNT_Outline * outline = NULL;
  GFNT_Box box;
  GFNT_Error font_error;
  GFNT_Result got;
  uint32_t glyph = 0;
  const bool flat = gfnt_face_glyph_for_codepoint(face, ex ? 0x78 : 0x48, &glyph, NULL) == GFNT_OK && glyph;

  *out = 0;
  if (!flat && (!ex || gfnt_face_glyph_for_codepoint(face, 0x6F, &glyph, NULL) != GFNT_OK || !glyph)) {
    return GLAYINLINE_OK;
  }
  gfnt_error_clear(&font_error);
  got = gfnt_face_glyph_outline(face, glyph, variation, allocator, &outline, &font_error);
  if (got == GFNT_ERR_OOM) {
    return glayinline_lay_error_font(error, got, &font_error, offset, "could not read a glyph to measure a face's height");
  }
  if (got != GFNT_OK) {
    return GLAYINLINE_OK;   /* an outline that cannot be read measures nothing */
  }
  if (gfnt_outline_bounds(outline, &box) == GFNT_OK && !gfnt_box_is_empty(&box)) {
    *out = (int64_t)box.y_max + (!flat && box.y_min < 0 ? box.y_min : 0);
    if (*out < 0) *out = 0;
  }
  gfnt_outline_destroy(outline);
  return GLAYINLINE_OK;
}

/**
 * A face's x-height (@p ex) or cap height over its em, at its location: OS/2's value, varied by MVAR, or its letters' where
 * that has none. @p found false: neither says, and it is 0.5 for the x-height and the ascent for the cap height.
 */
GLAYINLINE_Result glayinline_lay_face_height_ratio(const GLAYINLINE_Allocator * allocator, const GFNT_Face * face,
    const GFNT_Variation * variation, bool ex, size_t offset, double * out, bool * found, GLAYINLINE_Error * error) {
  GLAYINLINE_Result r;
  int64_t letter = 0;
  GFNT_Error font_error;
  GFNT_Result got;
  uint16_t upem = 0;
  int32_t value = 0;
  const GFNT_Os2 * os2 = NULL;

  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(face, &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, offset, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, offset, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  got = gfnt_face_os2(face, &os2, &font_error);
  if (got != GFNT_OK && got != GFNT_ERR_UNSUPPORTED) {
    return glayinline_lay_error_font(error, got, &font_error, offset, "could not read a face's OS/2 table");
  }
  value = got == GFNT_OK ? (ex ? os2->x_height : os2->cap_height) : 0;
  if (value > 0) {
    got = gfnt_face_mvar_value(face, ex ? GFNT_TAG('x', 'h', 'g', 't') : GFNT_TAG('c', 'p', 'h', 't'), value,
        variation, &value, &font_error);
    if (got != GFNT_OK) {
      return glayinline_lay_error_font(error, got, &font_error, offset, "could not vary a face's OS/2 metric");
    }
  }
  if (value <= 0 && (r = letter_height(allocator, face, variation, ex, offset, &letter, error)) != GLAYINLINE_OK) {
    return r;
  }
  *found = value > 0 || letter > 0;
  if (value > 0) {
    *out = (double)value / upem;
  }
  else if (letter > 0) {
    *out = (double)letter / 64.0 / upem;
  }
  else if (ex) {
    *out = 0.5;
  }
  else {
    GFNT_LineMetrics m;

    got = gfnt_face_line_metrics(face, GFNT_LINE_METRICS_FONT, variation, &m, &font_error);
    if (got != GFNT_OK) {
      return glayinline_lay_error_font(error, got, &font_error, offset, "could not read a face's line metrics");
    }
    *out = (double)m.ascent / upem;
  }
  return GLAYINLINE_OK;
}

/*
 * A face's aspect for font-size-adjust: its metric over its em, at its location. Where the face does not show
 * the metric, CSS Values 4's fallback for the matching unit: 0.5 for ex and ch, the ascent for cap, 1 for ic.
 */
static GLAYINLINE_Result face_aspect(const GLAYINLINE_Allocator * allocator, GLAYINLINE_SizeAdjustMetric metric,
    const GFNT_Variation * variation, const GFNT_Face * face, size_t offset, double * out, GLAYINLINE_Error * error) {
  GFNT_Error font_error;
  GFNT_Result got;
  GLAYINLINE_Result r;
  uint16_t upem = 0;
  int32_t value = 0;
  bool found = false;

  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(face, &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, offset, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, offset, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  if (metric == GLAYINLINE_SIZE_ADJUST_EX_HEIGHT || metric == GLAYINLINE_SIZE_ADJUST_CAP_HEIGHT) {
    if ((r = glayinline_lay_face_height_ratio(allocator, face, variation, metric == GLAYINLINE_SIZE_ADJUST_EX_HEIGHT,
        offset, out, &found, error)) != GLAYINLINE_OK) {
      return r;
    }
  }
  else {
    const bool ch = metric == GLAYINLINE_SIZE_ADJUST_CH_WIDTH;

    r = character_advance(allocator, face, variation, ch ? 0x30 : 0x6C34, metric == GLAYINLINE_SIZE_ADJUST_IC_HEIGHT,
        offset, &value, &found, error);
    if (r != GLAYINLINE_OK) {
      return r;
    }
    *out = found ? (double)value / upem : ch ? 0.5 : 1.0;
  }
  if (!(*out > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, offset, GFNT_GLYPH_NONE,
        "a face's metric for font-size-adjust is not more than zero");
  }
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_lay_size_adjust_factor(const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_SizeAdjustMetric metric, bool from_font, double wanted, const GFNT_Face * first_face,
    const GFNT_Variation * first_variation, const GFNT_Face * face, const GFNT_Variation * variation, size_t offset,
    double * out, GLAYINLINE_Error * error) {
  double own;
  GLAYINLINE_Result r;

  /* A face may have a multiplier of its own, `size-adjust`. */
  if (metric == GLAYINLINE_SIZE_ADJUST_NONE) {
    *out = gfnt_face_size_adjust(face) / 65536.0;
    return GLAYINLINE_OK;
  }
  if (from_font) {
    if ((r = face_aspect(allocator, metric, first_variation, first_face, offset, &wanted, error)) != GLAYINLINE_OK) {
      return r;
    }
    wanted *= gfnt_face_size_adjust(first_face) / 65536.0;
    if (wanted == 0) {
      *out = 0;
      return GLAYINLINE_OK;
    }
  }
  else if (wanted == 0) {
    *out = 0;   /* `font-size-adjust: 0` sets the text at size 0 (CSS Fonts 5) */
    return GLAYINLINE_OK;
  }
  if ((r = face_aspect(allocator, metric, variation, face, offset, &own, error)) != GLAYINLINE_OK) {
    return r;
  }
  /* The metric matched is the one the face's multiplier scales, so the multiplier is in it and in the size: "applying
     'font-size-adjust' and 'size-adjust' together means that 'size-adjust' appears to have no effect" (CSS Fonts 5). */
  *out = wanted / own;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_lay_face_size(const LI_Paragraph * p, const LI_TextStyle * style, size_t face_index,
    const GFNT_Face * face, size_t offset, GFNT_F26Dot6 * out, double * exact, GLAYINLINE_Error * error) {
  const double size = style->exact_size > 0 ? style->exact_size : (double)style->size;
  double factor, used, unused;
  size_t first;
  GLAYINLINE_Result r;

  if (!exact) exact = &unused;
  *exact = 0;
  if (style->size == 0 || (style->size_adjust.metric == GLAYINLINE_SIZE_ADJUST_NONE && gfnt_face_size_adjust(face) == 0x10000)) {
    *out = style->size;
    if (style->size) *exact = size;
    return GLAYINLINE_OK;
  }
  first = glayinline_lay_first_face(style);
  if ((r = glayinline_lay_size_adjust_factor(p->allocator, style->size_adjust.metric, style->size_adjust.from_font,
          style->size_adjust.value, style->faces[first], glayinline_lay_face_variation(style, first), face,
          glayinline_lay_face_variation(style, face_index), offset, &factor, error)) != GLAYINLINE_OK) {
    return r;
  }
  if (factor == 0) {
    *out = 0;
    return GLAYINLINE_OK;
  }
  used = size * factor;
  if (!(used >= 1.0 && used <= (double)(INT32_MAX / 4))) {
    return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, offset, GFNT_GLYPH_NONE,
        "font-size-adjust or size-adjust gives a face a size the layout cannot hold");
  }
  *out = (GFNT_F26Dot6)(used + 0.5);
  *exact = used;
  return GLAYINLINE_OK;
}

void glayinline_lay_shape_options(const LI_Paragraph * p, const LI_TextStyle * style, GFNT_ShapeOptions * so) {
  /* caller_scale is the engine's 26.6 units per CSS pixel (64 when the API did not scale). */
  const double per_px = p->options.caller_scale > 0 ? p->options.caller_scale : (double)GFNT_F26DOT6_ONE;
  const double px26 = (double)style->size * (double)GFNT_F26DOT6_ONE / per_px;

  so->language = style->language;
  so->variation = style->variation;
  so->face_variations = style->face_variations;   /* a list longer than the style's is given its own */
  so->caps = style->caps;
  so->position = style->position;
  so->forbid_synthesis = style->forbid_synthesis;
  so->font_size_px = px26 >= (double)INT32_MAX ? INT32_MAX : (GFNT_F26Dot6)(px26 + 0.5);
  /* Upright glyphs of a face with no vertical metrics stand on the baseline at the ascender, as both browsers set them. */
  so->vertical_origin_ascender = true;
}

void glayinline_lay_shape_beside(const uint32_t * cps, const bool * collapsed, const bool * apart, size_t n, size_t lo, size_t hi,
    GFNT_ShapeOptions * so) {
  /* What font looks through for the letter next to the run, past the marks on it. */
  enum { BESIDE_MAX = 32 };
  size_t end = lo, start;

  /* White space that collapsing removed is not between the two sides of it. */
  while (end > 0 && collapsed && collapsed[end - 1] && !(apart && apart[end])) end--;
  for (start = end; start > 0 && end - start < BESIDE_MAX && !(apart && apart[start]) && !(collapsed && collapsed[start - 1]);) start--;
  so->context_before = cps + start;
  so->context_before_count = end - start;
  for (start = hi; start < n && collapsed && collapsed[start] && !(apart && apart[start]);) start++;
  for (end = start; end < n && end - start < BESIDE_MAX && !(apart && apart[end]) && !(collapsed && collapsed[end]);) end++;
  so->context_after = cps + start;
  so->context_after_count = end - start;
}

/** Record that shaping is broken before character @p at. */
static GLAYINLINE_Result set_apart(LI_Paragraph * p, size_t n, size_t at, GLAYINLINE_Error * error) {
  if (at == 0 || at >= n) return GLAYINLINE_OK;
  if (!p->apart && !(p->apart = p->allocator->calloc_fn(p->allocator->ctx, n, sizeof *p->apart))) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for where shaping is broken");
  }
  p->apart[at] = true;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_lay_take_glyph(PGlyph * pg, const GFNT_ShapedGlyph * sg, const PRun * run,
    const LI_TextStyle * style, uint16_t upem, GFNT_F16Dot16 scale, bool upright, const GLAYINLINE_Allocator * allocator) {
  const double advance = (double)(upright ? -sg->y_advance : sg->x_advance) * run->exact_size / upem;
  int64_t ink_scale = scale;

  memset(pg, 0, sizeof *pg);
  pg->glyph = sg->glyph;
  pg->cluster = (uint32_t)sg->cluster;
  /* A whole number of steps where the grid was made for this face and size, since both factors and the quotient are whole. */
  pg->advance = !glayinline_lay_held(advance) ? (advance < 0 ? INT32_MIN : INT32_MAX) : (GFNT_F26Dot6)glayinline_lay_unit(advance);
  if (glayinline_lay_held(advance)) pg->part = (LI_Part)glayinline_lay_unit((advance - (double)pg->advance) * (double)LI_PART_ONE);
  pg->dx = gfnt_units_to_pixels(sg->x_offset, scale);
  pg->dy = gfnt_units_to_pixels(sg->y_offset, scale);
  pg->synthetic = sg->synthetic;
  pg->unsafe = (sg->flags & GFNT_GLYPH_UNSAFE_TO_BREAK) != 0;
  /* font has scaled a synthetic glyph's advance and offsets; its outline is drawn at the run's scale. */
  if ((sg->synthetic & GFNT_SYNTHETIC_SMALL_CAP) && run->small_caps_scale > 0) {
    ink_scale = (ink_scale * run->small_caps_scale + 8192) >> 14;
  }
  if ((sg->synthetic & GFNT_SYNTHETIC_POSITION) && run->position_scale > 0) {
    ink_scale = (ink_scale * run->position_scale + 8192) >> 14;
  }
  return glayinline_lay_glyph_ink(pg, run->face, glayinline_lay_face_variation(style, run->face_index),
      (GFNT_F16Dot16)ink_scale, allocator);
}

static bool provider_skips(uint32_t cp) {
  GUNI_GeneralCategory gc = guni_general_category(cp);

  return gc == GUNI_GC_CC || gc == GUNI_GC_CF || gc == GUNI_GC_ZS;
}

bool glayinline_lay_face_maps(const GFNT_Face * face, uint32_t cp) {
  uint32_t g = 0;

  return gfnt_face_glyph_for_codepoint(face, cp, &g, NULL) == GFNT_OK && g != 0;
}

void glayinline_lay_face_baselines(const GFNT_Face * face, const GFNT_Variation * variation, GFNT_Tag script,
    uint16_t upem, LI_FaceBaselines * out) {
  static const GFNT_Tag hanging_scripts[] = {GFNT_TAG('d', 'e', 'v', 'a'), GFNT_TAG('b', 'e', 'n', 'g'),
      GFNT_TAG('g', 'u', 'r', 'u'), GFNT_TAG('t', 'i', 'b', 't')};
  int32_t value, under = 0, over = 0;
  bool have_under, have_over;

  memset(out, 0, sizeof *out);
  /* css-inline-3 A.2 assigns the alphabetic baseline to `romn`, which can be off the origin. */
  if (!(script && gfnt_face_baseline(face, GFNT_TAG('r', 'o', 'm', 'n'), 0, script, variation, 0, &out->alphabetic))
      && !gfnt_face_baseline(face, GFNT_TAG('r', 'o', 'm', 'n'), 0, GFNT_TAG('l', 'a', 't', 'n'), variation, 0, &out->alphabetic)) {
    out->alphabetic = 0;
  }
  have_under = (script && gfnt_face_baseline(face, GFNT_TAG('i', 'd', 'e', 'o'), 0, script, variation, 0, &under))
      || gfnt_face_baseline(face, GFNT_TAG('i', 'd', 'e', 'o'), 0, GFNT_TAG('h', 'a', 'n', 'i'), variation, 0, &under);
  have_over = (script && gfnt_face_baseline(face, GFNT_TAG('i', 'd', 't', 'p'), 0, script, variation, 0, &over))
      || gfnt_face_baseline(face, GFNT_TAG('i', 'd', 't', 'p'), 0, GFNT_TAG('h', 'a', 'n', 'i'), variation, 0, &over);
  /* The two ideographic baselines are an em apart where only one is given, and the central one is halfway between
   * them (css-inline-3 4.1 and A.2). */
  if (have_under && !have_over) over = under + (int32_t)upem;
  if (have_over && !have_under) under = over - (int32_t)upem;
  if (have_under || have_over) {
    out->have_ideographic = out->have_central = true;
    out->ideographic = under;
    out->central = (int32_t)(((int64_t)under + over) / 2);
  }
  out->have_hanging = script && gfnt_face_baseline(face, GFNT_TAG('h', 'a', 'n', 'g'), 0, script, variation, 0, &value);
  for (size_t i = 0; !out->have_hanging && i < sizeof hanging_scripts / sizeof hanging_scripts[0]; i++) {
    out->have_hanging = gfnt_face_baseline(face, GFNT_TAG('h', 'a', 'n', 'g'), 0, hanging_scripts[i], variation, 0, &value);
  }
  if (out->have_hanging) out->hanging = value;
  out->have_math = (script && gfnt_face_baseline(face, GFNT_TAG('m', 'a', 't', 'h'), 0, script, variation, 0, &value))
      || gfnt_face_baseline(face, GFNT_TAG('m', 'a', 't', 'h'), 0, GFNT_TAG('m', 'a', 't', 'h'), variation, 0, &value);
  if (out->have_math) out->math = value;
}

double glayinline_lay_metric_below(double metric, double step) {
  if (!(step > 0)) return metric;
  /* A quotient short of a whole number by no more than the arithmetic's error is that number. */
  const double steps = metric / step + 0x1p-20;
  if (!(steps > -0x1p52 && steps < 0x1p52)) return metric;
  int64_t whole = glayinline_lay_i64(steps);
  if (glayinline_lay_f64(whole) > steps) whole--;
  return glayinline_lay_f64(whole) * step;
}

double glayinline_metric_on_grid(double metric, double step) {
  return step > 0 && metric - metric == 0 && step - step == 0 ? glayinline_lay_metric_below(metric + step / 2, step) : metric;
}

double glayinline_line_height_used(GLAYINLINE_LineHeight line_height, double size) {
  const double step = line_height.step;

  switch (line_height.kind) {
    case GLAYINLINE_LINE_HEIGHT_MULTIPLE:
      return glayinline_lay_metric_below(glayinline_metric_on_grid(size, step) * line_height.value, step);
    case GLAYINLINE_LINE_HEIGHT_LENGTH:
      return glayinline_metric_on_grid(line_height.value, step);
    case GLAYINLINE_LINE_HEIGHT_NORMAL:
      break;
  }
  return 0;
}

/*
 * A metric of @p units font units at @p run's size, on @p step's grid. A whole number of steps is seldom one of engine
 * units, and is not rounded to them: a baseline is a sum of these, and rounding each would put one that belongs halfway
 * between two device pixels under the half (a painter's snap then takes the wrong one).
 */
static double metric_at(int32_t units, GFNT_F16Dot16 scale, const PRun * run, uint16_t upem, double step) {
  if (!(step > 0)) return (double)gfnt_units_to_pixels(units, scale);
  /* From the size itself: the scale is rounded, which could move a metric halfway between two steps. */
  return glayinline_metric_on_grid((double)units * (double)run->size / upem, step);
}

GLAYINLINE_Result glayinline_lay_scale_metrics(const GLAYINLINE_Allocator * allocator, const GFNT_Face * face,
    const LI_TextStyle * style, PRun * run, uint16_t * upem_out, size_t offset, GLAYINLINE_Error * error) {
  GFNT_LineMetrics m;
  uint16_t upem = 0;
  GFNT_F16Dot16 scale;
  GFNT_Error font_error;
  GFNT_Result got;

  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(face, &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, offset, "could not read a face's units per em");
  }
  if (upem == 0) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, offset, GFNT_GLYPH_NONE,
        "a face has no units per em");
  }
  if ((got = gfnt_face_line_metrics(face, style->line_metrics, glayinline_lay_face_variation(style, run->face_index),
           &m, &font_error))
      != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, offset, "could not read a face's line metrics");
  }
  if (upem_out) {
    *upem_out = upem;
  }
  scale = (GFNT_F16Dot16)(((int64_t)run->size * 1024 + upem / 2) / upem);
  run->exact_ascent = metric_at(m.ascent, scale, run, upem, style->metrics_step);
  run->exact_descent = metric_at(-m.descent, scale, run, upem, style->metrics_step);
  run->exact_gap = metric_at(m.line_gap, scale, run, upem, style->metrics_step);
  run->ascent = (GFNT_F26Dot6)glayinline_lay_unit(run->exact_ascent);
  run->descent = (GFNT_F26Dot6)glayinline_lay_unit(run->exact_descent);
  run->gap = (GFNT_F26Dot6)glayinline_lay_unit(run->exact_gap);
  {
    /* The one font-size-adjust and a caller's `ex` have: `vertical-align: middle` is half an `ex` in both browsers. */
    double ratio = 0;
    bool found = false;
    GLAYINLINE_Result r;

    if ((r = glayinline_lay_face_height_ratio(allocator, face, glayinline_lay_face_variation(style, run->face_index), true,
             offset, &ratio, &found, error)) != GLAYINLINE_OK) {
      return r;
    }
    run->x_height = glayinline_lay_f64(glayinline_lay_i64(ratio * (double)run->size + 0.5));
  }
  {
    /* css-inline-3 Appendix A.2's stand-ins where the face's BASE table has none. */
    LI_FaceBaselines b;
    glayinline_lay_face_baselines(face, glayinline_lay_face_variation(style, run->face_index), run->script, upem, &b);
    run->alphabetic = b.alphabetic ? (double)gfnt_units_to_pixels(b.alphabetic, scale) : 0;
    run->ideographic = b.have_ideographic ? (double)gfnt_units_to_pixels(b.ideographic, scale) : -run->exact_descent;
    /* Without them the ascent and descent stand for the ideographic baselines (A.2's third rule). */
    run->central = b.have_central ? (double)gfnt_units_to_pixels(b.central, scale)
        : glayinline_lay_metric_below((run->exact_ascent - run->exact_descent) / 2, style->metrics_step);
    run->hanging = b.have_hanging ? (double)gfnt_units_to_pixels(b.hanging, scale) : run->alphabetic + (double)run->size * 3 / 5;
    /* No numeric stand-in is suggested for the math baseline: the axis maths is set on is about halfway to the x-height. */
    run->math = b.have_math ? (double)gfnt_units_to_pixels(b.math, scale) : run->x_height / 2;
  }
  return GLAYINLINE_OK;
}

/* `line-fit-edge`: both edges leading, or an over edge and an under edge of the metrics. */
static bool line_fit_valid(const LI_TextStyle * s) {
  const GLAYINLINE_TextEdge over = s->line_fit_over, under = s->line_fit_under;
  const bool leading = over == GLAYINLINE_TEXT_EDGE_AUTO || over == GLAYINLINE_TEXT_EDGE_LEADING;

  if (leading) return under == GLAYINLINE_TEXT_EDGE_AUTO || under == GLAYINLINE_TEXT_EDGE_LEADING;
  return (unsigned)over <= GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK && over != GLAYINLINE_TEXT_EDGE_ALPHABETIC
      && (under == GLAYINLINE_TEXT_EDGE_TEXT || under == GLAYINLINE_TEXT_EDGE_ALPHABETIC
          || under == GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC || under == GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK);
}

static bool line_fit_leading(const LI_TextStyle * s) {
  return s->line_fit_over == GLAYINLINE_TEXT_EDGE_AUTO || s->line_fit_over == GLAYINLINE_TEXT_EDGE_LEADING;
}

/*
 * css-inline-3 4.1 for an inline box whose `line-fit-edge` is not `leading`: its layout bounds are the edges' metrics,
 * less half of any negative leading on each side (a positive one is not added), plus its margin, border and padding.
 */
static GLAYINLINE_Result fit_run_bounds(const GLAYINLINE_Allocator * allocator, PRun * run, const LI_TextStyle * style,
    double over_extra, double under_extra, GLAYINLINE_Error * error) {
  const GFNT_Variation * variation = glayinline_lay_face_variation(style, run->face_index);
  double over = run->exact_ascent, under = run->exact_descent;
  GFNT_Error font_error;
  GFNT_Result got;
  uint16_t upem = 0;

  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(run->face, &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
  }
  if (style->line_fit_over == GLAYINLINE_TEXT_EDGE_CAP || style->line_fit_over == GLAYINLINE_TEXT_EDGE_EX) {
    double ratio;
    bool found;
    const GLAYINLINE_Result r = glayinline_lay_face_height_ratio(allocator, run->face, variation,
        style->line_fit_over == GLAYINLINE_TEXT_EDGE_EX, 0, &ratio, &found, error);
    if (r != GLAYINLINE_OK) return r;
    over = ratio * (double)run->size;
  }
  if (style->line_fit_under == GLAYINLINE_TEXT_EDGE_ALPHABETIC) under = -run->alphabetic;
  for (int side = 0; side < 2; side++) {
    const GLAYINLINE_TextEdge edge = side ? style->line_fit_under : style->line_fit_over;
    double coordinate;
    if ((edge != GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC && edge != GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK) || !upem
        || !glayinline_lay_ideographic_baseline(run->face, variation, edge, !side, &coordinate)) continue;
    const double at = coordinate * (double)run->size / upem;
    if (side) under = -at;
    else over = at;
  }
  if (style->line_height.kind != GLAYINLINE_LINE_HEIGHT_NORMAL) {
    const double leading = run->line_height - (over + under);
    if (leading < 0) {
      over += leading / 2;
      under += leading / 2;
    }
  }
  const double ascent = over - run->base + over_extra;
  const double descent = under + run->base + under_extra;
  if (!glayinline_lay_held(ascent) || !glayinline_lay_held(descent)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "line-fit-edge bounds exceed the range held");
  }
  run->inline_ascent = ascent;
  run->inline_descent = descent;
  return GLAYINLINE_OK;
}

double glayinline_lay_half_leading(const LI_Paragraph * p, double leading) {
  /* The over half is the whole CSS pixels at or below it, a negative one too (Chromium 156 and 159: 10px text of ascent
   * 10 and descent 2 in an 11.5px line starts 1px above it). */
  const double css_px = p->options.caller_scale > 0 ? p->options.caller_scale : (double)GFNT_F26DOT6_ONE;
  /* The whole pixel is a device pixel (a browser rounds it there: at a ratio of 2 a half CSS pixel is kept), which is
   * css_px over the device pixel ratio engine units. */
  const double step = p->options.device_pixel_ratio > 0 ? css_px / p->options.device_pixel_ratio : css_px;
  /* A line height that is a multiple of a size, the multiple given in single precision, is short of what it stands for by a
   * few parts in ten million: 15 px must not become 14 because it came as 14.99999. Nothing here is on the engine's grid.
   * A browser holds the half in whole 1/64 of a pixel, what is less left out, so a negative half that is 1/128 px past a
   * whole pixel is that pixel (Chromium 159: 20px text of ascent and descent 20 in a line 1/64 px lower is not moved, and
   * in one 2/64 px lower it is, by a pixel). */
  const double half = leading / 2.0;
  const double given = half / step;
  const double pixels = given < 0 && given > -0x1p52 ? -glayinline_lay_metric_below(-given * 64 + 0x1p-8, 1) / 64 : given + 0x1p-14;
  /* Very large text is laid out scaled down, where a pixel can be so small a part of a unit that the count of them passes an
   * int64: there the grid is finer than the units and there is nothing to snap. */
  return pixels > -9.0e18 && pixels < 9.0e18 ? glayinline_lay_metric_below(pixels, 1) * step : half;
}

/* Prepare the per-run inline box. Nothing in it is rounded to an engine unit. */
bool glayinline_lay_set_inline_metrics(const LI_Paragraph * p, PRun * run, const LI_TextStyle * style) {
  const double content = run->exact_ascent + run->exact_descent;
  const double natural = content + run->exact_gap;
  double height = natural;
  double shift = 0;
  double inline_ascent, inline_descent;
  const bool atomic = glayinline_lay_atomic(run);

  run->alignment = style->alignment;
  run->baseline_shift = style->baseline_shift;
  switch (style->line_height.kind) {
    case GLAYINLINE_LINE_HEIGHT_NORMAL:
      break;
    case GLAYINLINE_LINE_HEIGHT_MULTIPLE:
    case GLAYINLINE_LINE_HEIGHT_LENGTH: {
      const GLAYINLINE_LineHeight own = {style->line_height.kind, style->line_height.exact, style->line_height.step};
      height = glayinline_line_height_used(own, style->exact_size);
      break;
    }
    default:
      return false;
  }
  if (style->line_height.at_most && height > content) height = content;
  if (!(height >= 0) || !glayinline_lay_held(height) || !glayinline_lay_held(natural)) return false;
  double half_leading = glayinline_lay_half_leading(p, height - content);
  if (!glayinline_lay_held(half_leading)) return false;
  /* An atomic inline's layout bounds are its margin box (CSS 2 10.8.1, css-inline-3 4.1): its line-height adds no
   * leading, though a percentage shift is still of it. */
  if (atomic) half_leading = 0;
  run->line_height = height;
  inline_ascent = run->exact_ascent + half_leading;
  inline_descent = atomic ? run->exact_descent : height - inline_ascent;
  /* css-inline-3 4.1: the metrics are measured from the dominant baseline (in a column of upright or mixed text under
   * `auto`, the central one, halfway between the ascent and descent, where the column centres its glyphs). `middle`
   * takes the x-middle baseline, or the central one under text-orientation: upright. An inline object's ascent and
   * descent are already measured from the baseline it is aligned by, which is where it is placed. */
  run->middle_central = p->vertical && p->mode != GLAYINLINE_WRITING_SIDEWAYS_RL && p->mode != GLAYINLINE_WRITING_SIDEWAYS_LR
      && (style->text_orientation == GLAYINLINE_SPAN_ORIENT_PARAGRAPH
          ? p->options.text_orientation == GLAYINLINE_ORIENT_UPRIGHT
          : style->text_orientation == GLAYINLINE_SPAN_ORIENT_UPRIGHT);
  run->kind = (uint8_t)(atomic ? GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC : glayinline_lay_style_baseline(p, style));
  const double base = atomic ? 0 : glayinline_lay_baseline_height(p, run, (GLAYINLINE_DominantBaseline)run->kind);
  if (!glayinline_lay_held(base)) return false;
  run->base = base;
  inline_ascent -= base;
  inline_descent += base;
  {
    const double middle = (run->middle_central ? 2 * run->central : run->x_height) - 2 * base;
    if (!glayinline_lay_held(middle)) return false;
    run->middle = middle;
  }
  if (!glayinline_lay_held(inline_ascent) || !glayinline_lay_held(inline_descent)) return false;
  run->inline_ascent = inline_ascent;
  run->inline_descent = inline_descent;
  switch (style->baseline_shift) {
    case GLAYINLINE_BASELINE_SHIFT_NONE:
    case GLAYINLINE_BASELINE_SHIFT_TOP:
    case GLAYINLINE_BASELINE_SHIFT_BOTTOM:
    case GLAYINLINE_BASELINE_SHIFT_CENTER:
      break;
    case GLAYINLINE_BASELINE_SHIFT_SUB:
      shift = -style->exact_size / 5;
      break;
    case GLAYINLINE_BASELINE_SHIFT_SUPER:
      shift = style->exact_size / 3;
      break;
    case GLAYINLINE_BASELINE_SHIFT_LENGTH:
      shift = style->baseline_shift_exact;
      break;
    case GLAYINLINE_BASELINE_SHIFT_PERCENTAGE:
      shift = height * style->baseline_shift_exact;
      break;
    default:
      return false;
  }
  if (!glayinline_lay_held(shift) || !glayinline_lay_held(inline_ascent + shift)
      || !glayinline_lay_held(inline_descent - shift)) return false;
  run->shift = shift;
  return true;
}

/** Whether a run of text takes its layout bounds from another font than its own. */
static bool bounds_of_first_font(const PRun * run, const LI_TextStyle * style) {
  return !run->object && style->line_height.kind != GLAYINLINE_LINE_HEIGHT_NORMAL
      && run->face_index != glayinline_lay_first_face(style);
}

/** @p run as it would be in its style's first available font. */
static GLAYINLINE_Result in_first_font(const LI_Paragraph * p, const PRun * run, const LI_TextStyle * style, PRun * out,
    size_t offset, GLAYINLINE_Error * error) {
  GLAYINLINE_Result r;

  *out = *run;
  out->face_index = (uint32_t)glayinline_lay_first_face(style);
  out->face = style->faces[out->face_index];
  if ((r = glayinline_lay_face_size(p, style, out->face_index, out->face, offset, &out->size, NULL, error)) != GLAYINLINE_OK
      || (r = glayinline_lay_scale_metrics(p->allocator, out->face, style, out, NULL, offset, error)) != GLAYINLINE_OK) {
    return r;
  }
  return glayinline_lay_set_inline_metrics(p, out, style) ? GLAYINLINE_OK
      : glayinline_error_set(error, GLAYINLINE_ERR_INVALID, offset, GFNT_GLYPH_NONE,
          "a span has an invalid line-height or vertical alignment");
}

/*
 * css-inline-3 4.6: an inline box whose `line-height` is not `normal` has its layout bounds from its first available font
 * alone, "ignoring glyphs from other fonts". The run keeps its own face's metrics for all else, its baselines among them.
 */
GLAYINLINE_Result glayinline_lay_take_first_bounds(const LI_Paragraph * p, PRun * run, const LI_TextStyle * style,
    size_t offset, GLAYINLINE_Error * error) {
  PRun first;
  GLAYINLINE_Result r;

  if (!bounds_of_first_font(run, style)) return GLAYINLINE_OK;
  if ((r = in_first_font(p, run, style, &first, offset, error)) != GLAYINLINE_OK) return r;
  run->inline_ascent = first.inline_ascent;
  run->inline_descent = first.inline_descent;
  run->line_height = first.line_height;
  run->shift = first.shift;
  return GLAYINLINE_OK;
}

const GFNT_ShapeFeature * glayinline_lay_face_feature_list(const LI_TextStyle * style, size_t face, size_t * count) {
  if (style->face_features && face < style->face_count) {
    *count = style->face_feature_counts[face];
    return style->face_features[face];
  }
  *count = style->feature_count;
  return style->features;
}

void * glayinline_lay_map_feature_lists(const GLAYINLINE_Allocator * allocator,
    const GFNT_ShapeFeature * const * lists, const size_t * counts, size_t n, FeatureMap map, const void * ctx,
    const GFNT_ShapeFeature * const ** out_lists, const size_t ** out_counts) {
  size_t total = 0;

  for (size_t f = 0; f < n; f++) total += counts[f];
  /* The pointers, then the counts, then the features. */
  const size_t heads = n * (sizeof(GFNT_ShapeFeature *) + sizeof(size_t));
  char * block = allocator->calloc_fn(allocator->ctx, 1, heads + total * sizeof(GFNT_ShapeFeature));
  if (!block) return NULL;
  const GFNT_ShapeFeature ** list = (const GFNT_ShapeFeature **)block;
  size_t * size = (size_t *)(block + n * sizeof *list);
  GFNT_ShapeFeature * next = (GFNT_ShapeFeature *)(block + heads);

  for (size_t f = 0; f < n; f++) {
    list[f] = next;
    for (size_t i = 0; i < counts[f]; i++) {
      GFNT_ShapeFeature feature = lists[f][i];

      if (map(ctx, &feature)) {
        *next++ = feature;
        size[f]++;
      }
    }
  }
  *out_lists = list;
  *out_counts = size;
  return block;
}

/** Where a span's features are cut: a span that starts at `span_start`, the part [from, to). */
typedef struct {
  size_t span_start, from, to;
} FeatureCut;

static bool cut_feature(const void * ctx, GFNT_ShapeFeature * f) {
  const FeatureCut * cut = ctx;
  size_t s = cut->span_start + f->start;
  size_t e = f->end == GFNT_SHAPE_END ? cut->to : cut->span_start + f->end;

  if (s < cut->from) {
    s = cut->from;
  }
  if (e > cut->to) {
    e = cut->to;
  }
  if (s >= e) {
    return false;
  }
  f->start = s - cut->from;
  f->end = e - cut->from;
  return true;
}

GFNT_ShapeFeature * glayinline_lay_cut_features(const GLAYINLINE_Allocator * allocator,
    const GFNT_ShapeFeature * features, size_t feature_count, size_t span_start, size_t from, size_t to,
    size_t * count) {
  const FeatureCut cut = {span_start, from, to};
  GFNT_ShapeFeature * out;
  size_t n = 0;

  *count = 0;
  if (!feature_count) {
    return NULL;
  }
  out = ALLOC(out, feature_count);
  if (!out) {
    return NULL;
  }
  for (size_t i = 0; i < feature_count; i++) {
    GFNT_ShapeFeature f = features[i];

    if (cut_feature(&cut, &f)) out[n++] = f;
  }
  *count = n;
  return out;
}

/** A span's ranges moved from its source text to the transformed one. */
typedef struct {
  const size_t * source_to_layout;
  size_t source_start, source_length, layout_start;
} FeatureMove;

static bool move_feature(const void * ctx, GFNT_ShapeFeature * feature) {
  const FeatureMove * m = ctx;
  const size_t start = feature->start > m->source_length ? m->source_length : feature->start;
  const size_t end = feature->end == GFNT_SHAPE_END || feature->end > m->source_length
      ? m->source_length : feature->end;

  feature->start = m->source_to_layout[m->source_start + start] - m->layout_start;
  if (feature->end != GFNT_SHAPE_END) {
    feature->end = m->source_to_layout[m->source_start + end] - m->layout_start;
  }
  return true;
}

/** Whether two feature lists can be applied to one item: the same features, over the whole of each span. */
static bool features_shared(const GFNT_ShapeFeature * a, size_t a_count, const GFNT_ShapeFeature * b,
    size_t b_count) {
  if (a_count != b_count) {
    return false;
  }
  for (size_t i = 0; i < a_count; i++) {
    if (a[i].tag != b[i].tag || a[i].value != b[i].value || a[i].start != 0 || b[i].start != 0
        || a[i].end != GFNT_SHAPE_END || b[i].end != GFNT_SHAPE_END) {
      return false;
    }
  }
  return true;
}

/** Whether two locations in the design space are the same. */
static bool variation_equal(const GFNT_Variation * a, const GFNT_Variation * b) {
  if (a == b) {
    return true;
  }
  if (!a || !b) {
    return false;
  }
  return a->count == b->count && a->delta_rounding == b->delta_rounding
      && (a->count == 0 || (a->coords && b->coords
          && memcmp(a->coords, b->coords, a->count * sizeof *a->coords) == 0));
}

/** Whether two adjacent spans stand on one baseline: CSS Text 3, 7.3, has a `vertical-align` break shaping. */
static bool baseline_equal(const LI_TextStyle * a, const LI_TextStyle * b) {
  return a->alignment == b->alignment && a->baseline_shift == b->baseline_shift
      && a->baseline_shift_value == b->baseline_shift_value;
}

/**
 * Whether the text of two adjacent spans can be shaped as one item: every input of the shaper is the
 * same, so kerning, ligatures and joining carry across the edge (CSS Text 3, 7.3: the break between
 * boxes does not by itself stop them), and the two stand on one baseline: that section has `vertical-align` break
 * shaping. What else differs may be anything the shaper does not read, such as
 * letter-spacing, word-spacing, line-height and the metrics policy: the shaped runs are
 * split at the span edge afterwards. A feature that covers a span only partly cannot be shared.
 */
static bool shaping_inputs_equal(const LI_TextStyle * a, const LI_TextStyle * b) {
  if (a->inline_object || b->inline_object || a->face_count != b->face_count || a->size != b->size
      || a->language != b->language || a->caps != b->caps || a->position != b->position
      || a->font_variant_emoji != b->font_variant_emoji
      || a->forbid_synthesis != b->forbid_synthesis || a->text_orientation != b->text_orientation
      || a->requested_weight != b->requested_weight || a->requested_width != b->requested_width
      || a->requested_slant != b->requested_slant
      || a->size_adjust.metric != b->size_adjust.metric || a->size_adjust.value != b->size_adjust.value
      || a->size_adjust.from_font != b->size_adjust.from_font
      || !baseline_equal(a, b)
      || !variation_equal(a->variation, b->variation)
      || (a->face_features == NULL) != (b->face_features == NULL)
      || (a->face_variations == NULL) != (b->face_variations == NULL)) {
    return false;
  }
  for (size_t i = 0; i < a->face_count; i++) {
    if (a->faces[i] != b->faces[i]) {
      return false;
    }
    if (a->face_variations && !variation_equal(a->face_variations[i], b->face_variations[i])) {
      return false;
    }
  }
  for (size_t i = 0; a->face_features && i < a->face_count; i++) {
    if (!features_shared(a->face_features[i], a->face_feature_counts[i], b->face_features[i],
            b->face_feature_counts[i])) {
      return false;
    }
  }
  return features_shared(a->features, a->feature_count, b->features, b->feature_count);
}

struct RareBlock {
  RareBlock * next;
  size_t used, capacity;
  UnitRare items[];
};

void glayinline_engine_paragraph_free(LI_Paragraph * p) {
  if (!p) {
    return;
  }
  const GLAYINLINE_Allocator * allocator = p->allocator;

  allocator->free_fn(allocator->ctx, p->part_sums);
  allocator->free_fn(allocator->ctx, p->space_kerns);
  allocator->free_fn(allocator->ctx, p->objects);
  allocator->free_fn(allocator->ctx, p->edge_parts);
  for (size_t i = 0; i < p->annotation_count; i++) {
    glayinline_engine_paragraph_free(p->annotations[i].shaped);
    glayinline_engine_paragraph_free(p->annotations[i].alternate_shaped);
    allocator->free_fn(allocator->ctx, p->annotations[i].text);
    allocator->free_fn(allocator->ctx, p->annotations[i].parts);
    allocator->free_fn(allocator->ctx, p->annotations[i].part_box);
    allocator->free_fn(allocator->ctx, p->annotations[i].merged_children);
    allocator->free_fn(allocator->ctx, p->annotations[i].columns);
    allocator->free_fn(allocator->ctx, p->annotations[i].given_columns);
    allocator->free_fn(allocator->ctx, p->annotations[i].base_sums);
    allocator->free_fn(allocator->ctx, p->annotations[i].text_sums);
    allocator->free_fn(allocator->ctx, p->annotations[i].text_cuts);
    glayinline_lay_annotation_content_release(allocator, &p->annotations[i].descriptor);
  }

  allocator->free_fn(allocator->ctx, p->cp_byte);
  allocator->free_fn(allocator->ctx, p->cps);
  allocator->free_fn(allocator->ctx, p->collapsed);
  allocator->free_fn(allocator->ctx, p->apart);
  allocator->free_fn(allocator->ctx, p->cp_ws);
  allocator->free_fn(allocator->ctx, p->rules);
  allocator->free_fn(allocator->ctx, p->cp_rules);
  allocator->free_fn(allocator->ctx, p->bound_rules);
  if (p->owned_features) {
    for (size_t i = 0; i < p->span_count; i++) {
      allocator->free_fn(allocator->ctx, p->owned_features[i]);
    }
  }
  allocator->free_fn(allocator->ctx, p->owned_features);
  if (p->owned_face_features) {
    for (size_t i = 0; i < p->span_count; i++) {
      allocator->free_fn(allocator->ctx, p->owned_face_features[i]);
    }
  }
  allocator->free_fn(allocator->ctx, p->owned_face_features);
  allocator->free_fn(allocator->ctx, p->styles);
  allocator->free_fn(allocator->ctx, p->span_cp);
  allocator->free_fn(allocator->ctx, p->iso_cp);
  allocator->free_fn(allocator->ctx, p->iso_level);
  allocator->free_fn(allocator->ctx, p->bp_cp);
  allocator->free_fn(allocator->ctx, p->bp_level);
  allocator->free_fn(allocator->ctx, p->bp_rtl);
  allocator->free_fn(allocator->ctx, p->ideographic_advance);
  allocator->free_fn(allocator->ctx, p->runs);
  allocator->free_fn(allocator->ctx, p->glyphs);
  allocator->free_fn(allocator->ctx, p->units);
  for (RareBlock * block = p->rare_blocks; block;) {
    RareBlock * next = block->next;
    allocator->free_fn(allocator->ctx, block);
    block = next;
  }
  allocator->free_fn(allocator->ctx, p->annotations);
  allocator->free_fn(allocator->ctx, p->annotation_order);
  allocator->free_fn(allocator->ctx, p->annotation_ends);
  allocator->free_fn(allocator->ctx, p->hidden_ruby);
  allocator->free_fn(allocator->ctx, p->hyphen_width);
  allocator->free_fn(allocator->ctx, p->hyphen_part);
  allocator->free_fn(allocator->ctx, p->hyphen_cp);
  allocator->free_fn(allocator->ctx, p->hyphen_face);
  allocator->free_fn(allocator->ctx, p->kpoints);
  allocator->free_fn(allocator->ctx, p->boxes);
  allocator->free_fn(allocator->ctx, p->box_frag_at);
  allocator->free_fn(allocator->ctx, p->group_units);
  allocator->free_fn(allocator->ctx, p->group_empties);
  allocator->free_fn(allocator->ctx, p->group_children);
  allocator->free_fn(allocator->ctx, p->span_box);
  allocator->free_fn(allocator->ctx, p->span_origin);
  allocator->free_fn(allocator->ctx, p->mark_metrics);
  allocator->free_fn(allocator->ctx, p->empties);
  allocator->free_fn(allocator->ctx, p->going);
  allocator->free_fn(allocator->ctx, p);
}

const UnitRare glayinline_lay_no_rare;


UnitRare * glayinline_lay_unit_rare(LI_Paragraph * p, Unit * u) {
  /* A unit's own is in a block of this paragraph, which is writable: only the shared zero one is const. */
  if (u->rare != &glayinline_lay_no_rare) return (UnitRare *)u->rare;
  RareBlock * block = p->rare_blocks;
  if (!block || block->used == block->capacity) {
    const size_t capacity = !block ? 4 : block->capacity < 256 ? 2 * block->capacity : block->capacity;
    block = p->allocator->calloc_fn(p->allocator->ctx, 1, sizeof *block + capacity * sizeof block->items[0]);
    if (!block) {
      p->rare_oom = true;
      static _Thread_local UnitRare spare;   /* no unit reads it */
      spare = glayinline_lay_no_rare;
      return &spare;
    }
    block->capacity = capacity;
    block->next = p->rare_blocks;
    p->rare_blocks = block;
  }
  UnitRare * own = &block->items[block->used++];
  u->rare = own;
  return own;
}

bool glayinline_lay_is_word_separator(uint32_t cp) {
  /* CSS Text 3, 4.3 (word-separator characters): the space, the no-break space, the Ethiopic word space and the
   * Aegean and Phoenician word separators. Chromium 154 and Firefox 153.4 give word-spacing to the first two only. */
  return cp == 0x20 || cp == 0xA0 || cp == 0x1361 || cp == 0x10100 || cp == 0x10101 || cp == 0x1039F
      || cp == 0x1091F;
}

LI_Length glayinline_lay_letter_spacing_for(uint32_t cp, LI_Length spacing) {
  const LI_Length none = {0, 0};
  /* Letters that join are not spaced apart: a gap between them breaks the join, and CSS Text 3, 7.2.1, says a user
   * agent that cannot lengthen the joins must not space any pair of a cursive script's letters. A character that
   * connects (a letter, the tatweel, the joiner) or is of a script that joins is left alone; the space, the
   * punctuation and the digits of Latin text in it are not. Chromium and Firefox both add none in Arabic letters or
   * digits; they differ on the tatweel and on punctuation of the common script, which this follows the
   * specification on (the tatweel connects, the punctuation does not). */
  const GUNI_JoiningType joining = guni_joining_type(cp);

  if (joining == GUNI_JT_DUAL_JOINING || joining == GUNI_JT_RIGHT_JOINING || joining == GUNI_JT_LEFT_JOINING
      || joining == GUNI_JT_JOIN_CAUSING) {
    return none;
  }
  switch (guni_script(cp)) {
    case GUNI_SCRIPT_ARABIC:
    case GUNI_SCRIPT_SYRIAC:
    case GUNI_SCRIPT_NKO:
    case GUNI_SCRIPT_MANDAIC:
    case GUNI_SCRIPT_MONGOLIAN:
    case GUNI_SCRIPT_PHAGS_PA:
    case GUNI_SCRIPT_MANICHAEAN:
    case GUNI_SCRIPT_PSALTER_PAHLAVI:
    case GUNI_SCRIPT_HANIFI_ROHINGYA:
    case GUNI_SCRIPT_ADLAM:
    case GUNI_SCRIPT_SOGDIAN:
    case GUNI_SCRIPT_OLD_SOGDIAN:
    case GUNI_SCRIPT_CHORASMIAN:
    case GUNI_SCRIPT_OLD_UYGHUR:
      return none;
    default:
      return spacing;
  }
}

/**
 * Lay the glyphs of a composition out as one upright character (CSS Writing Modes 4, 9.1): an em along the
 * line, in the last glyph's advance, with the glyphs side by side across the column, centred on its axis,
 * and their em box centred along the line. The shaper has fitted them into the em and says by how much it
 * squeezed them; the outlines, which it did not see, are narrowed by the same.
 */
static void compose_glyphs(PGlyph * glyphs, size_t count, const PRun * run) {
  int64_t across = 0, width = 0;
  // The baseline sits (ascent - descent) / 2 below the middle of the em.
  const int64_t down = ((int64_t)run->ascent - run->descent) / 2;

  for (size_t g = 0; g < count; g++) {
    width += glyphs[g].advance;
  }
  for (size_t g = 0; g < count; g++) {
    PGlyph * pg = &glyphs[g];
    const int64_t advance = pg->advance;

    pg->dx = (GFNT_F26Dot6)(across - width / 2 + pg->dx);
    pg->dy = (GFNT_F26Dot6)(pg->dy - run->size / 2 - down);
    if (run->combine_scale) {
      pg->ix0 = (GFNT_F26Dot6)(((int64_t)pg->ix0 * run->combine_scale) >> 14);
      pg->ix1 = (GFNT_F26Dot6)(((int64_t)pg->ix1 * run->combine_scale) >> 14);
    }
    pg->advance = g + 1 == count ? run->size : 0;
    pg->spacing = 0;
    pg->part = g + 1 == count ? (LI_Part)glayinline_lay_unit((run->exact_size - run->size) * (double)LI_PART_ONE) : 0;
    pg->spacing_part = 0;
    across += advance;
  }
}

LI_Length glayinline_lay_unit_spacing(const uint32_t * cps, size_t lo, size_t hi, LI_Length spacing) {
  while (lo < hi && guni_general_category(cps[lo]) == GUNI_GC_CF) lo++;
  return lo < hi ? glayinline_lay_letter_spacing_for(cps[lo], spacing) : (LI_Length){0, 0};
}

bool glayinline_lay_space_glyph(PGlyph * glyph, LI_Length spacing) {
  const int64_t part = (int64_t)glyph->part + spacing.part, carry = glayinline_lay_part_steps(part);
  const int64_t advance = (int64_t)glyph->advance + spacing.steps + carry;

  if (advance < INT32_MIN || advance > INT32_MAX) return false;
  glyph->advance = (GFNT_F26Dot6)advance;
  glyph->part = (LI_Part)(part - carry * LI_PART_ONE);
  glyph->spacing = (GFNT_F26Dot6)((int64_t)glyph->spacing + spacing.steps);
  glyph->spacing_part += spacing.part;
  return true;
}

bool glayinline_lay_space_capitals(PGlyph * glyphs, size_t count, LI_Length spacing) {
  for (size_t g = 0; (spacing.steps || spacing.part) && g < count; g++) {
    if (!(glyphs[g].synthetic & GFNT_SYNTHETIC_SMALL_CAP) || !glyphs[g].advance) continue;
    if (!glayinline_lay_space_glyph(&glyphs[g], spacing)) return false;
  }
  return true;
}

/** Append the units of one face run, in logical order. */
static GLAYINLINE_Result add_units(LI_Paragraph * p, const GFNT_FaceRun * fr,
    size_t item_start, bool rtl, bool stored_reversed, bool combined, size_t run, size_t glyph_base,
    const uint32_t * cps, GLAYINLINE_Error * error) {
  size_t first = item_start + fr->start;
  size_t last = first + fr->length;
  size_t count = fr->run.count;
  size_t unit_first = p->unit_count;

  if (count == 0) {
    Unit * u = &p->units[p->unit_count++];

    memset(u, 0, sizeof *u);
    u->rare = &glayinline_lay_no_rare;
    u->cp_start = first;
    u->cp_end = last;
    u->run = run;
    u->g_lo = u->g_hi = glyph_base;
  }
  if (combined && count) {
    // A composition is one unit, whatever clusters the shaper reports.
    Unit * u = &p->units[p->unit_count++];

    memset(u, 0, sizeof *u);
    u->rare = &glayinline_lay_no_rare;
    u->cp_start = first;
    u->cp_end = last;
    u->run = run;
    u->g_lo = glyph_base;
    u->g_hi = glyph_base + count;
    u->combined = true;
    count = 0;
  }
  for (size_t k = 0; k < count; k++) {
    size_t g = rtl ? count - 1 - k : k;
    // Upright text at an odd level is stored visually, which is the shaper's order reversed.
    size_t cluster = item_start
        + fr->run.glyphs[stored_reversed ? count - 1 - g : g].cluster;
    Unit * prev = p->unit_count > unit_first ? &p->units[p->unit_count - 1] : NULL;

    if (cluster < first) {
      cluster = first;
    }
    if (prev && cluster <= prev->cp_start) {
      // The same cluster again, or one that runs backwards: the same unit.
      if (rtl) {
        prev->g_lo = glyph_base + g;
      }
      else {
        prev->g_hi = glyph_base + g + 1;
      }
      continue;
    }
    if (prev) {
      prev->cp_end = cluster;
    }
    Unit * u = &p->units[p->unit_count++];

    memset(u, 0, sizeof *u);
    u->rare = &glayinline_lay_no_rare;
    u->cp_start = prev ? cluster : first;
    u->run = run;
    u->g_lo = glyph_base + g;
    u->g_hi = glyph_base + g + 1;
  }
  if (p->unit_count > unit_first) {
    p->units[p->unit_count - 1].cp_end = last;
  }
  for (size_t i = unit_first; i < p->unit_count; i++) {
    Unit * u = &p->units[i];
    bool all_space = u->cp_end > u->cp_start;

    LI_TextStyle * style = &p->styles[p->runs[run].span];

    if (u->g_hi > u->g_lo) {
      for (size_t g = u->g_lo; g < u->g_hi; g++) p->glyphs[g].unit = i;
      // No spacing in or after a composition (measured: Chromium 154 and Firefox 153.4 add neither).
      const bool word = !u->combined && u->cp_end == u->cp_start + 1 && glayinline_lay_is_word_separator(cps[u->cp_start]);
      const LI_Length letter = u->combined ? (LI_Length){0, 0}
          : glayinline_lay_unit_spacing(cps, u->cp_start, u->cp_end, style->letter_spacing);
      // On the right of the unit in right-to-left text too (as Chromium), so the marks beside a base stay on it.
      PGlyph * last = &p->glyphs[u->g_hi - 1];

      if (!glayinline_lay_space_glyph(last, letter) || (word && !glayinline_lay_space_glyph(last, style->word_spacing))
          || !glayinline_lay_space_capitals(&p->glyphs[u->g_lo], u->g_hi - 1 - u->g_lo, letter)) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, last->glyph,
            "letter or word spacing overflows a glyph advance");
      }
    }
    if (u->cp_end - u->cp_start == 1 && cps[u->cp_start] == 0x09
        && u->g_hi > u->g_lo) {
      u->tab = true;
      p->glyphs[u->g_lo].tab = true;
      p->tab_width = -1;   // to be resolved once the text is shaped
    }
    u->width = 0;
    u->part = glayinline_lay_spread_parts(&p->glyphs[u->g_lo], u->g_hi - u->g_lo);
    for (size_t g = u->g_lo; g < u->g_hi; g++) {
      u->width += p->glyphs[g].advance;
    }
    u->base_width = u->width;
    for (size_t c = u->cp_start; c < u->cp_end; c++) {
      all_space = all_space && (glayinline_lay_hangs(cps[c]) || cps[c] == 0x09);
    }
    /* A composition of nothing but spaces is a square all the same: the spaces are inside it, as in an inline block. */
    all_space = all_space && !u->combined;
    u->space = all_space;
    /* "As well as any trailing U+1680 OGHAM SPACE MARK" (css-text-3 4.1.2, phase II): where white space collapses it is removed at a
     * line's end as a space is; elsewhere it is a character like another. No gap opens at it, which has a visible stem. */
    if (u->cp_end == u->cp_start + 1 && cps[u->cp_start] == 0x1680
        && glayinline_lay_spaces_collapse(glayinline_lay_unit_collapse(p, u))) {
      u->space = true;
    }
    if (all_space && u->g_hi > u->g_lo) {
      p->glyphs[u->g_lo].expand = true;
    }
  }
  (void)error;
  return GLAYINLINE_OK;
}

/** Everything the stages of glayinline_engine_paragraph_create() share. */
typedef struct {
  const char * text;
  size_t length;
  const LI_TextSpan * spans;
  size_t span_count;
  const LI_ParagraphOptions * options;
  const GLAYINLINE_Allocator * allocator;
  GLAYINLINE_Error * error;
  LI_Paragraph * p;
  uint32_t * cps;
  uint8_t * levels;
  uint8_t * comb;              // text-combine-upright: 1 starts a composition, 2 continues it, 0 is outside one
  uint8_t * ori;               // per code point, in vertical text: ORI_UPRIGHT or ORI_SIDEWAYS
  size_t * span_cp;            // span_count + 1 code point starts
  size_t * source_span_cp;
  size_t * source_to_layout;
  uint32_t * transformed_cps;
  size_t * transformed_bytes;
  size_t * transformed_spans;
  bool * edge;                 // item boundaries
  bool * opp;
  bool * emergency_opp;
  bool * collapsed;            // the paragraph's, which frees it
  bool * removed_break;
  bool emergency_breaks;
  /* Where a line may end with every letter and numeral an ideograph, for the text that is under break-all. */
  bool break_all;
  bool * all_opp;
  size_t * breaks;
  GUNI_ScriptItem * scripts;
  GFNT_Tag * script_of;        // per code point: the OpenType script it is shaped as, or 0
  size_t n;
  bool cps_owned;              // the paragraph holds cps, and frees it
  size_t total_runs;
  uint8_t * span_ws;   ///< Each span's white-space pair: its innermost box's.
  size_t * span_byte;  ///< The byte each span begins at in the text as given, and where the last ends.
  LI_TextSpan * own_spans;  ///< The caller's spans with those of virtual separators among them, or NULL.
  size_t * separator_box;   ///< Per span of those: 0 for the caller's, else 1 + (1 + the box, or 0) its separator is in.
} CreateState;

/** Refuse a style the paragraph cannot be made from. */
static GLAYINLINE_Result validate_style(const LI_TextStyle * s, GLAYINLINE_Error * error) {
  if (!s->faces || !s->face_count || s->size < 0) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a span has no face or no size");
  }
  if (s->feature_count && !s->features) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a span has shaping features without a feature array");
  }
  for (size_t f = 0; s->face_features && f < s->face_count; f++) {
    if (!s->face_feature_counts || (s->face_feature_counts[f] && !s->face_features[f])) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "a span has per-face shaping features without a feature array");
    }
  }
  if ((unsigned)s->line_height.kind > GLAYINLINE_LINE_HEIGHT_LENGTH
      || (s->line_height.kind == GLAYINLINE_LINE_HEIGHT_MULTIPLE && s->line_height.value < 0)
      || (s->line_height.kind == GLAYINLINE_LINE_HEIGHT_LENGTH && s->line_height.value < 0)
      || (unsigned)s->alignment > GLAYINLINE_ALIGNMENT_HANGING
      || (unsigned)s->baseline_shift > GLAYINLINE_BASELINE_SHIFT_CENTER
      || !line_fit_valid(s)
      || (unsigned)s->content_language > GLAYINLINE_CONTENT_LANGUAGE_CHINESE_TRADITIONAL
      || ((unsigned)s->text_transform & ~0x1fu) != 0
      || (((unsigned)s->text_transform & GLAYINLINE_TEXT_TRANSFORM_MATH_AUTO)
          && (unsigned)s->text_transform != GLAYINLINE_TEXT_TRANSFORM_MATH_AUTO)
      || (unsigned)s->case_tailoring > GLAYINLINE_CASE_TAILORING_GREEK
      || !glayinline_lay_word_space_transform_valid(s->word_space_transform)
      || (((unsigned)s->text_transform & GLAYINLINE_TEXT_TRANSFORM_CASE_MASK) == GLAYINLINE_TEXT_TRANSFORM_NONE
          && s->case_tailoring != GLAYINLINE_CASE_TAILORING_NONE)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a span has an invalid line-height, vertical alignment, or text transform");
  }
  if (s->inline_object) {
    const LI_InlineObject * object = s->inline_object;
    if (object->advance < 0 || object->ascent < 0 || object->descent < 0
        || (int64_t)object->ascent + object->descent > INT32_MAX
        || (unsigned)object->alignment > GLAYINLINE_ALIGNMENT_HANGING
        || (unsigned)object->baseline_shift > GLAYINLINE_BASELINE_SHIFT_CENTER
        || (unsigned)object->wrap_before > GLAYINLINE_WRAP_BREAK_FLEX
        || (unsigned)object->wrap_after > GLAYINLINE_WRAP_BREAK_FLEX) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "an inline object has invalid dimensions, alignment or wrap values");
    }
  }
  for (size_t f = 0; f < s->face_count; f++) {
    if (!s->faces[f]) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "a span's face list holds a NULL");
    }
  }
  return GLAYINLINE_OK;
}

/** Whether a span begins or ends at byte @p at: @p bounds is where each begins, and the last one ends. */
static bool span_boundary(const size_t * bounds, size_t span_count, size_t at) {
  size_t lo = 0, hi = span_count + 1;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (bounds[mid] < at) lo = mid + 1;
    else hi = mid;
  }
  return lo <= span_count && bounds[lo] == at;
}

/**
 * For each span, 1 + the innermost box that holds it, or 0: for one no box holds, and for an empty one. The boxes are
 * a valid tree, in document order. A span made for a virtual separator (@p separator_box, or NULL) is in the box it
 * was made for, though it holds no text of the caller's.
 */
static void innermost_boxes(const LI_TextSpan * spans, size_t span_count, const LI_ParagraphOptions * options,
    const size_t * separator_box, size_t * out) {
  const LI_InlineBox * boxes = options->boxes;

  for (size_t s = 0, at = 0, next = 0, open = 0; s < span_count; at += spans[s].length, s++) {
    while (next < options->box_count && boxes[next].start <= at) open = ++next;
    while (open && boxes[open - 1].end <= at) open = boxes[open - 1].parent;
    out[s] = separator_box && separator_box[s] ? separator_box[s] - 1 : spans[s].length ? open : 0;
  }
}

/**
 * The boxes form a tree in document order over whole spans: each begins and ends at a span boundary, lies in its
 * parent, and does not overlap an earlier box beside it. A span in a box takes its alignment and shift from it.
 */
static GLAYINLINE_Result validate_boxes(const LI_TextSpan * spans, size_t span_count,
    const LI_ParagraphOptions * options, size_t length, const size_t * bounds, GLAYINLINE_Error * error) {
  const LI_InlineBox * boxes = options->boxes;

  if (options->box_count && !boxes) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "the boxes are missing");
  }
  for (size_t i = 0; i < options->box_count; i++) {
    const LI_InlineBox * box = &boxes[i];
    const GLAYINLINE_Result valid = validate_style(&box->style, error);
    if (valid != GLAYINLINE_OK) return valid;
    if ((unsigned)box->direction > GFNT_BIDI_AUTO) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, box->start, GFNT_GLYPH_NONE,
          "an inline box has an unknown direction");
    }
    if (box->white_space_trim & ~(unsigned)(GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE
            | GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_AFTER | GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, box->start, GFNT_GLYPH_NONE,
          "an inline box has an unknown white-space-trim value");
    }
    if ((unsigned)box->wrap_before > GLAYINLINE_WRAP_BREAK_FLEX || (unsigned)box->wrap_after > GLAYINLINE_WRAP_BREAK_FLEX
        || (unsigned)box->wrap_inside > GLAYINLINE_WRAP_INSIDE_AVOID) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, box->start, GFNT_GLYPH_NONE,
          "an inline box has an unknown wrap-before, wrap-after or wrap-inside value");
    }
    if (box->has_text_rules && ((unsigned)box->text_rules.line_break > GLAYINLINE_LINE_BREAK_ANYWHERE
            || (unsigned)box->text_rules.word_break > GLAYINLINE_WORD_BREAK_KEEP_HANGUL
            || (unsigned)box->text_rules.overflow_wrap > GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD
            || (unsigned)box->text_rules.hyphens > GLAYINLINE_HYPHENS_MANUAL_PANGO
            || (unsigned)box->text_rules.justify > GLAYINLINE_JUSTIFY_RUBY
            || (box->text_rules.hanging_punctuation & ~15u)
            || ((box->text_rules.hanging_punctuation & GLAYINLINE_HANGING_FORCE_END)
                && (box->text_rules.hanging_punctuation & GLAYINLINE_HANGING_ALLOW_END)))) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "an unknown text rule on a box");
    }
    if (box->has_white_space && (unsigned)box->white_space_collapse > GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, box->start, GFNT_GLYPH_NONE,
          "an inline box has an unknown white-space-collapse value");
    }
    const bool starts = span_boundary(bounds, span_count, box->start);
    const bool ends = span_boundary(bounds, span_count, box->end);
    bool good = !box->style.inline_object && box->parent <= i && box->start <= box->end && box->end <= length
        && starts && ends;
    if (good && box->parent) {
      good = box->start >= boxes[box->parent - 1].start && box->end <= boxes[box->parent - 1].end;
    }
    /* Document order: the box before it is its parent, or ends, as every box beside it does, before it starts. */
    for (size_t b = i; good && b && b != box->parent; b = boxes[b - 1].parent) {
      good = boxes[b - 1].end <= box->start;
    }
    if (good && i && box->parent != i) {
      size_t b = i;
      while (b && b != box->parent) b = boxes[b - 1].parent;
      good = b == box->parent;
    }
    if (!good) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "the inline boxes are not a tree in document order over whole spans");
    }
  }
  /* A span is in a box when one that no box holds covers it; those are side by side, in order. */
  for (size_t s = 0, at = 0, root = 0; options->box_count && s < span_count; at += spans[s].length, s++) {
    const LI_TextStyle * style = &spans[s].style;

    if (style->inline_object || (style->alignment == GLAYINLINE_ALIGNMENT_BASELINE
            && style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_NONE)) continue;
    while (root < options->box_count && (boxes[root].parent || boxes[root].end <= at)) root++;
    if (spans[s].length && root < options->box_count && at >= boxes[root].start) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "a span in an inline box takes its alignment and baseline shift from the box");
    }
  }
  return GLAYINLINE_OK;
}

/** Refuse an option, a style or a span list the paragraph cannot be made from. */
static GLAYINLINE_Result create_validate(const char * text, size_t length, const LI_TextSpan * spans,
    size_t span_count, const LI_ParagraphOptions * options, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_Error * error) {
  (void)text;
  if (!glayinline_lay_index_fits(length) || !glayinline_lay_index_fits(options->box_count)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "the paragraph is too long, or has too many boxes");
  }
  if ((unsigned)options->direction > GFNT_BIDI_AUTO
      || (unsigned)options->unicode_bidi > GLAYINLINE_UNICODE_BIDI_PLAINTEXT
      || (unsigned)options->align > GLAYINLINE_ALIGN_JUSTIFY
      || (unsigned)options->align_last > GLAYINLINE_ALIGN_LAST_JUSTIFY
      || (unsigned)options->text_group_align > GLAYINLINE_TEXT_GROUP_ALIGN_CENTER
      || (unsigned)options->overflow_wrap > GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD
      || (unsigned)options->word_break > GLAYINLINE_WORD_BREAK_KEEP_HANGUL
      || (unsigned)options->white_space_collapse > GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES
      || (options->white_space_trim & ~(unsigned)GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER) != 0
      || !glayinline_lay_word_space_transform_valid(options->word_space_transform)
      || (unsigned)options->line_break > GLAYINLINE_LINE_BREAK_ANYWHERE
      || (unsigned)options->hyphens > GLAYINLINE_HYPHENS_MANUAL_PANGO
      || (unsigned)options->text_wrap_style > GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE
      || (unsigned)options->text_autospace > GLAYINLINE_TEXT_AUTOSPACE_NUMERIC
      || (unsigned)options->trim_start > GLAYINLINE_TRIM_START_SPACE_FIRST
      || (unsigned)options->trim_adjacent > GLAYINLINE_TRIM_ADJACENT_SPACE
      || (unsigned)options->trim_end > GLAYINLINE_TRIM_END_SPACE
      || options->text_autospace_size < 0
      || (unsigned)options->justify > GLAYINLINE_JUSTIFY_RUBY
      || options->space_share < 0 || options->space_share > 0x10000
      || (unsigned)options->writing_mode > GLAYINLINE_WRITING_SIDEWAYS_LR
      || (unsigned)options->text_orientation > GLAYINLINE_ORIENT_MIXED_PANGO
      || (unsigned)options->dominant_baseline > GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM
      || options->hyphenate_limit_zone < 0 || options->hyphenate_limit_zone_fraction < 0
      || (unsigned)options->hyphenate_limit_last > GLAYINLINE_HYPHENATE_LIMIT_LAST_SPREAD) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (options->strut_style) {
    GLAYINLINE_Result valid = validate_style(options->strut_style, error);

    if (valid != GLAYINLINE_OK) {
      return valid;
    }
    if (options->strut_style->inline_object) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "the strut's style cannot be an inline object");
    }
  }
  {
    size_t sum = 0;

    for (size_t i = 0; i < span_count; i++) {
      GLAYINLINE_Result valid = validate_style(&spans[i].style, error);

      if (valid != GLAYINLINE_OK) {
        return valid;
      }
      if (spans[i].length > length - sum) {
        sum = length + 1;
        break;
      }
      sum += spans[i].length;
    }
    if (sum != length) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "the spans do not tile the text");
    }
  }
  if (options->clamp_end && (options->clamp_end > length || options->block_ellipsis_box)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, options->clamp_end, GFNT_GLYPH_NONE,
        "the clamp's end is past the text, or is given with a block ellipsis box");
  }
  if (options->block_ellipsis_box && (options->block_ellipsis_box > options->box_count || !options->boxes
          || options->boxes[options->block_ellipsis_box - 1].start >= options->boxes[options->block_ellipsis_box - 1].end
          || options->block_ellipsis_line_start > options->boxes[options->block_ellipsis_box - 1].start)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, options->block_ellipsis_line_start, GFNT_GLYPH_NONE,
        "the block ellipsis box is not a box with text at or after its line's start");
  }
  if (!options->box_count) return GLAYINLINE_OK;
  size_t * bounds = allocator->calloc_fn(allocator->ctx, span_count + 1, sizeof *bounds);
  if (!bounds) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  for (size_t s = 0; s < span_count; s++) bounds[s + 1] = bounds[s] + spans[s].length;
  const GLAYINLINE_Result valid = validate_boxes(spans, span_count, options, length, bounds, error);
  allocator->free_fn(allocator->ctx, bounds);
  return valid;
}

/** The nearest box that holds both, each 1 + its index or 0 for none: a parent is earlier in the array than its children. */
static size_t common_box(const LI_ParagraphOptions * options, size_t a, size_t b) {
  while (a != b) {
    if (a > b) a = options->boxes[a - 1].parent;
    else b = options->boxes[b - 1].parent;
  }
  return a;
}

/**
 * css-text-4 4.4: a virtual word separator at a boundary of boxes is in the outermost element of that boundary. Where
 * the text after the boundary is deeper than that, an empty span of the box's style is put before it, which the
 * transform gives the separator if it makes one there; it is otherwise nothing.
 */
static GLAYINLINE_Result create_separator_spans(CreateState * cs) {
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  bool any = (options->word_space_transform & GLAYINLINE_WORD_SPACE_TRANSFORM_AUTO_PHRASE) != 0;
  const size_t count = cs->span_count;

  for (size_t b = 0; b < options->box_count && !any; b++) {
    any = (options->boxes[b].style.word_space_transform & GLAYINLINE_WORD_SPACE_TRANSFORM_AUTO_PHRASE) != 0;
  }
  if (!any || !options->box_count || count < 2 || count > SIZE_MAX / 2 / sizeof *cs->own_spans) return GLAYINLINE_OK;
  size_t * innermost = allocator->calloc_fn(allocator->ctx, count, sizeof *innermost);
  cs->own_spans = allocator->calloc_fn(allocator->ctx, 2 * count, sizeof *cs->own_spans);
  cs->separator_box = allocator->calloc_fn(allocator->ctx, 2 * count, sizeof *cs->separator_box);
  if (!innermost || !cs->own_spans || !cs->separator_box) {
    allocator->free_fn(allocator->ctx, innermost);
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  innermost_boxes(cs->spans, count, options, NULL, innermost);
  size_t n = 0;
  for (size_t s = 0, previous = SIZE_MAX; s < count; s++) {
    if (cs->spans[s].length) {
      if (previous != SIZE_MAX) {
        const size_t common = common_box(options, innermost[previous], innermost[s]);
        const unsigned value = common ? options->boxes[common - 1].style.word_space_transform : options->word_space_transform;

        if (common != innermost[s] && (value & GLAYINLINE_WORD_SPACE_TRANSFORM_AUTO_PHRASE)) {
          LI_TextSpan * own = &cs->own_spans[n];

          /* The paragraph's own text is styled by its strut, or else as the text after the boundary. */
          own->style = common ? options->boxes[common - 1].style
              : options->strut_style ? *options->strut_style : cs->spans[s].style;
          own->style.inline_object = NULL;
          cs->separator_box[n++] = common + 1;
        }
      }
      previous = s;
    }
    cs->own_spans[n++] = cs->spans[s];
  }
  allocator->free_fn(allocator->ctx, innermost);
  cs->spans = cs->own_spans;
  cs->span_count = n;
  return GLAYINLINE_OK;
}

/** Allocate the paragraph and its per-code-point and per-span arrays. */
static GLAYINLINE_Result create_allocate(CreateState * cs) {
  cs->span_byte = cs->allocator->calloc_fn(cs->allocator->ctx, cs->span_count + 1, sizeof *cs->span_byte);
  if (!cs->span_byte) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  for (size_t i = 0; i < cs->span_count; i++) cs->span_byte[i + 1] = cs->span_byte[i] + cs->spans[i].length;
  const size_t length = cs->length;
  const size_t span_count = cs->span_count;
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;
  LI_Paragraph * p = cs->p;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  p = cs->p = allocator->calloc_fn(allocator->ctx, 1, sizeof *p);
  cs->cps = ALLOC(cs->cps, length);
  cs->span_cp = ALLOC(cs->span_cp, span_count + 1);
  if (p) {
    p->allocator = allocator;
  }
  if (!p || !cs->cps || !cs->span_cp) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for the paragraph");
    return r;
  }
  p->allocator = allocator;
  p->options = *options;
  if (options->strut_style) {
    p->options.strut_style = NULL;   // the caller's: read while the paragraph is made, never after
  }
  p->mode = options->writing_mode;
  p->vertical = options->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  p->provider = options->font_provider;
  p->presentation_provider = options->presentation_provider;
  if (options->ellipsis) {
    size_t len = strlen(options->ellipsis);

    for (size_t at = 0; at < len && p->ell_count < 8;) {
      uint32_t cp;

      at += guni_utf8_decode(options->ellipsis + at, len - at, &cp, NULL);
      p->ell[p->ell_count++] = cp;
    }
  }
  p->cp_byte = allocator->calloc_fn(allocator->ctx, length + 1, sizeof *p->cp_byte);
  p->styles = allocator->calloc_fn(allocator->ctx, span_count, sizeof *p->styles);
  p->ideographic_advance = allocator->calloc_fn(allocator->ctx, span_count,
      sizeof *p->ideographic_advance);
  p->owned_features = allocator->calloc_fn(allocator->ctx, span_count,
      sizeof *p->owned_features);
  p->owned_face_features = allocator->calloc_fn(allocator->ctx, span_count,
      sizeof *p->owned_face_features);
  if (!p->cp_byte || !p->styles || !p->ideographic_advance || !p->owned_features
      || !p->owned_face_features) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for the paragraph");
    return r;
  }
  return r;
}

/** Decode the UTF-8 text and note the code point at which every span starts. */
static GLAYINLINE_Result create_decode(CreateState * cs) {
  const char * text = cs->text;
  const size_t length = cs->length;
  const LI_TextSpan * spans = cs->spans;
  const size_t span_count = cs->span_count;
  GLAYINLINE_Error * error = cs->error;
  LI_Paragraph * p = cs->p;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  {
    // Decode, noting the code point at which every span starts.
    size_t pos = 0;
    size_t next_span = 0;
    size_t boundary = 0;   // the byte at which span next_span starts

    for (size_t s = 0; s <= span_count; s++) {
      cs->span_cp[s] = (size_t)-1;
    }
    while (pos < length) {
      uint32_t cp;
      size_t used;

      while (next_span < span_count && boundary == pos) {
        cs->span_cp[next_span] = cs->n;
        boundary += spans[next_span].length;
        next_span++;
      }
      if (boundary < pos) {
        r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, pos, GFNT_GLYPH_NONE,
            "a span ends inside a character");
        return r;
      }
      used = guni_utf8_decode(text + pos, length - pos, &cp, NULL);
      p->cp_byte[cs->n] = pos;
      cs->cps[cs->n++] = cp;
      pos += used;
    }
    while (next_span < span_count && boundary == pos) {
      cs->span_cp[next_span] = cs->n;
      boundary += spans[next_span].length;
      next_span++;
    }
    if (next_span < span_count) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, pos, GFNT_GLYPH_NONE,
          "a span ends inside a character");
      return r;
    }
    p->cp_byte[cs->n] = length;
    cs->span_cp[span_count] = cs->n;
  }
  return r;
}

/** Apply text-transform, then check the annotation ranges and the inline-object spans. */
static GLAYINLINE_Result create_transform(CreateState * cs) {
  const size_t length = cs->length;
  const LI_TextSpan * spans = cs->spans;
  const size_t span_count = cs->span_count;
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;
  LI_Paragraph * p = cs->p;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  cs->source_span_cp = ALLOC(cs->source_span_cp, span_count + 1);
  if (!cs->source_span_cp) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for source span boundaries");
    return r;
  }
  memcpy(cs->source_span_cp, cs->span_cp, (span_count + 1) * sizeof *cs->source_span_cp);
  {
    bool needs_transform = false;
    for (size_t s = 0; s < span_count; s++) {
      needs_transform = needs_transform
          || spans[s].style.text_transform != GLAYINLINE_TEXT_TRANSFORM_NONE
          || spans[s].style.word_space_transform != GLAYINLINE_WORD_SPACE_TRANSFORM_NONE;
    }
    for (size_t b = 0; b < options->box_count; b++) {
      needs_transform = needs_transform || options->boxes[b].style.word_space_transform != 0;
    }
    needs_transform = needs_transform || options->word_space_transform != 0;
    unsigned * edge_word_space = NULL;
    if (needs_transform && cs->n) {
      /* The value at each span edge: the nearest box that holds both spans', or the block's. */
      size_t * innermost = allocator->calloc_fn(allocator->ctx, span_count + 1, sizeof *innermost);
      edge_word_space = allocator->calloc_fn(allocator->ctx, span_count + 1, sizeof *edge_word_space);
      if (!innermost || !edge_word_space) {
        allocator->free_fn(allocator->ctx, innermost);
        allocator->free_fn(allocator->ctx, edge_word_space);
        return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
      }
      innermost_boxes(spans, span_count, options, cs->separator_box, innermost);
      for (size_t s = 0; s <= span_count; s++) {
        size_t common = 0;

        if (s > 0 && s < span_count) {
          size_t a = innermost[s - 1], b = innermost[s];
          /* A parent is earlier in the array than its children, so the later of two climbs until they meet. */
          while (a != b) {
            if (a > b) a = options->boxes[a - 1].parent;
            else b = options->boxes[b - 1].parent;
          }
          common = a;
        }
        edge_word_space[s] = common ? options->boxes[common - 1].style.word_space_transform : options->word_space_transform;
      }
      allocator->free_fn(allocator->ctx, innermost);
    }
    if (needs_transform && cs->n) {
      size_t transformed_length = 0;
      r = glayinline_lay_transform_case(cs->cps, cs->n, p->cp_byte, spans, span_count, cs->span_cp, cs->span_ws,
          edge_word_space, cs->separator_box, allocator, &cs->transformed_cps, &cs->transformed_bytes, &transformed_length,
          &cs->transformed_spans, &cs->source_to_layout);
      allocator->free_fn(allocator->ctx, edge_word_space);
      if (r != GLAYINLINE_OK) {
        r = glayinline_error_set(error, r, 0, GFNT_GLYPH_NONE,
            r == GLAYINLINE_ERR_OOM ? "no memory for transformed text" : "text transform failed");
        return r;
      }
      allocator->free_fn(allocator->ctx, cs->cps);
      allocator->free_fn(allocator->ctx, p->cp_byte);
      allocator->free_fn(allocator->ctx, cs->span_cp);
      cs->cps = cs->transformed_cps;
      p->cp_byte = cs->transformed_bytes;
      cs->span_cp = cs->transformed_spans;
      cs->transformed_cps = NULL;
      cs->transformed_bytes = NULL;
      cs->transformed_spans = NULL;
      cs->n = transformed_length;
    }
  }
  if (!glayinline_lay_annotation_tree_valid(options->annotations, options->annotation_count, length, 0, length, 0)) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "annotation ranges or descriptors are invalid");
    return r;
  }
  for (size_t i = 0; i < options->annotation_count; i++) {
    const size_t b = options->annotations[i].base_box;
    if (b && (b > options->box_count || options->boxes[b - 1].start > options->annotations[i].base_start
            || options->boxes[b - 1].end < options->annotations[i].base_end)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, options->annotations[i].base_start, GFNT_GLYPH_NONE,
          "an annotation's base box is not a box over its base");
    }
  }
  p->length = cs->n;
  p->cps = cs->cps;
  cs->cps_owned = true;
  p->span_count = span_count;
  p->span_cp = ALLOC(p->span_cp, span_count + 1);
  if (!p->span_cp) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  memcpy(p->span_cp, cs->span_cp, (span_count + 1) * sizeof *p->span_cp);
  if (cs->own_spans) {
    /* What a line's run says is one of the caller's spans: a separator's is the one whose text it stands before. */
    p->span_origin = ALLOC(p->span_origin, span_count);
    if (!p->span_origin) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
    }
    for (size_t s = 0, given = 0; s < span_count; s++) {
      p->span_origin[s] = given;
      if (!cs->separator_box[s]) given++;
    }
  }
  for (size_t s = 0; s < span_count; s++) {
    if (spans[s].style.inline_object) {
      if (spans[s].length != 3 || cs->span_cp[s + 1] != cs->span_cp[s] + 1
          || cs->span_cp[s] >= cs->n || cs->cps[cs->span_cp[s]] != 0xFFFC) {
        r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
            "an inline object descriptor must cover exactly one U+FFFC");
        return r;
      }
    }
  }
  return r;
}

/** The white-space pair of each box, by 1 + its index (0 for the paragraph): its own, or the nearest one given. */
static void box_white_space(const LI_ParagraphOptions * options, uint8_t * ws) {
  ws[0] = glayinline_lay_ws_pack(options->white_space_collapse, options->no_wrap);
  for (size_t b = 0; b < options->box_count; b++) {
    const LI_InlineBox * box = &options->boxes[b];
    ws[b + 1] = box->has_white_space ? glayinline_lay_ws_pack(box->white_space_collapse, box->no_wrap) : ws[box->parent];
  }
}

/** Give each span the white-space pair of the innermost box that holds it. */
static GLAYINLINE_Result create_span_white_space(CreateState * cs) {
  const LI_ParagraphOptions * options = cs->options;

  cs->span_ws = cs->allocator->calloc_fn(cs->allocator->ctx, cs->span_count + 1, sizeof *cs->span_ws);
  size_t * innermost = cs->allocator->calloc_fn(cs->allocator->ctx, cs->span_count + 1, sizeof *innermost);
  uint8_t * ws = cs->allocator->calloc_fn(cs->allocator->ctx, options->box_count + 1, sizeof *ws);
  if (!cs->span_ws || !innermost || !ws) {
    cs->allocator->free_fn(cs->allocator->ctx, innermost);
    cs->allocator->free_fn(cs->allocator->ctx, ws);
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  box_white_space(options, ws);
  innermost_boxes(cs->spans, cs->span_count, options, cs->separator_box, innermost);
  for (size_t s = 0; s < cs->span_count; s++) cs->span_ws[s] = ws[innermost[s]];
  cs->allocator->free_fn(cs->allocator->ctx, innermost);
  cs->allocator->free_fn(cs->allocator->ctx, ws);
  return GLAYINLINE_OK;
}

/** Give each character its span's pair, once the text is the text that is laid out. */
static GLAYINLINE_Result create_cp_white_space(CreateState * cs) {
  LI_Paragraph * p = cs->p;

  p->cp_ws = cs->allocator->calloc_fn(cs->allocator->ctx, cs->n + 1, sizeof *p->cp_ws);
  if (!p->cp_ws) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  for (size_t s = 0; s < cs->span_count; s++) {
    for (size_t i = cs->span_cp[s]; i < cs->span_cp[s + 1] && i < cs->n; i++) p->cp_ws[i] = cs->span_ws[s];
  }
  return GLAYINLINE_OK;
}

/** Whether a box with content begins at @p byte: boxes are in the order of where they begin. */
static bool content_box_at(const LI_ParagraphOptions * options, size_t byte) {
  size_t lo = 0, hi = options->box_count;

  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (options->boxes[mid].start < byte) lo = mid + 1;
    else hi = mid;
  }
  for (; lo < options->box_count && options->boxes[lo].start == byte; lo++) {
    if (options->boxes[lo].end > byte) return true;
  }
  return false;
}

/** The first of the @p n spans that begins at or after byte @p byte, or @p n. */
static size_t first_at(const size_t * span_byte, size_t n, size_t byte) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (span_byte[mid] < byte) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

static bool collapses_here(const CreateState * cs, size_t i);
static GLAYINLINE_ContentLanguage break_language(const CreateState * cs, size_t cp);
static size_t cp_at_span_edge(const CreateState * cs, size_t byte);
static size_t cp_at_box_start(const CreateState * cs, size_t byte);

/** The first place from @p i on that @p next has not passed over. */
static size_t unfilled(size_t * next, size_t i) {
  while (next[i] != i) {
    next[i] = next[next[i]];
    i = next[i];
  }
  return i;
}

/** The language of what is in no box, at character @p at: the root's own style's, or without one the character's span's. */
static GLAYINLINE_ContentLanguage root_language(const CreateState * cs, size_t at) {
  return cs->options->strut_style ? cs->options->strut_style->content_language : break_language(cs, at);
}

/* The text properties of each box, and which each character and boundary takes. */
static GLAYINLINE_Result create_text_rules(CreateState * cs) {
  const LI_ParagraphOptions * options = cs->options;
  LI_Paragraph * p = cs->p;
  bool own = false;

  /* (A box in a language of its own has the breaks its writing system allows: break_ways().) */
  for (size_t b = 0; b < options->box_count; b++) {
    own = own || options->boxes[b].has_text_rules || options->boxes[b].style.content_language != root_language(cs, 0);
  }
  p->rules = cs->allocator->calloc_fn(cs->allocator->ctx, (own ? options->box_count : 0) + 1, sizeof *p->rules);
  if (!p->rules) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  p->rules[0] = (GLAYINLINE_TextRules){options->line_break, options->word_break, options->overflow_wrap,
      options->hyphens, options->hyphenate_limit_word, options->hyphenate_limit_before,
      options->hyphenate_limit_after, (double)options->tab_width, options->hanging_punctuation, options->justify};
  p->any_phrase = options->word_break == GLAYINLINE_WORD_BREAK_AUTO_PHRASE;
  p->any_hanging = options->hanging_punctuation;
  p->any_justify = 1u << options->justify;
  if (!own) return GLAYINLINE_OK;
  for (size_t b = 0; b < options->box_count; b++) {
    const LI_InlineBox * box = &options->boxes[b];
    p->rules[b + 1] = box->has_text_rules ? box->text_rules : p->rules[box->parent <= b ? box->parent : 0];
    p->any_phrase = p->any_phrase || p->rules[b + 1].word_break == GLAYINLINE_WORD_BREAK_AUTO_PHRASE;
    p->any_hanging |= p->rules[b + 1].hanging_punctuation;
    p->any_justify |= 1u << p->rules[b + 1].justify;
  }
  p->cp_rules = cs->allocator->calloc_fn(cs->allocator->ctx, cs->n + 1, sizeof *p->cp_rules);
  p->bound_rules = cs->allocator->calloc_fn(cs->allocator->ctx, cs->n + 1, sizeof *p->bound_rules);
  if (!p->cp_rules || !p->bound_rules) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  /* Boxes are given outside in, so a later one holding a character is the inner: filled from the last, each
   * character and boundary takes the first that reaches it, and what is filled is passed over. */
  size_t * next = cs->allocator->calloc_fn(cs->allocator->ctx, 2 * (cs->n + 2), sizeof *next);
  if (!next) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  size_t * next_boundary = next + cs->n + 2;
  for (size_t i = 0; i < cs->n + 2; i++) next[i] = next_boundary[i] = i;
  for (size_t b = options->box_count; b--;) {
    const size_t start = cp_at_box_start(cs, options->boxes[b].start), end = cp_at_span_edge(cs, options->boxes[b].end);
    for (size_t i = unfilled(next, start); i < end; i = unfilled(next, i + 1)) {
      p->cp_rules[i] = (uint32_t)(b + 1);
      next[i] = i + 1;
    }
    for (size_t i = unfilled(next_boundary, start + 1); i < end; i = unfilled(next_boundary, i + 1)) {
      p->bound_rules[i] = (uint32_t)(b + 1);
      next_boundary[i] = i + 1;
    }
  }
  cs->allocator->free_fn(cs->allocator->ctx, next);
  return GLAYINLINE_OK;
}

/* The rules of the boundary before character @p at. */
static const GLAYINLINE_TextRules * boundary_rules(const LI_Paragraph * p, size_t at) {
  return &p->rules[p->bound_rules ? p->bound_rules[at] : 0];
}

/* Whether span `s` is an object the text breaks around as around a no-break space (GLAYINLINE_InlineObject::break_glue). */
static bool span_glue(const CreateState * cs, size_t s) {
  const LI_InlineObject * o = cs->spans[s].style.inline_object;
  return o && o->break_glue && !o->break_transparent && cs->span_cp[s] < cs->n && cs->span_cp[s + 1] == cs->span_cp[s] + 1;
}

static GUNI_LineBreakTailoring rules_tailoring(const GLAYINLINE_TextRules * r) {
  return r->line_break == GLAYINLINE_LINE_BREAK_STRICT ? GUNI_LINE_BREAK_STRICT
      : r->line_break == GLAYINLINE_LINE_BREAK_LOOSE ? GUNI_LINE_BREAK_LOOSE
      : r->line_break == GLAYINLINE_LINE_BREAK_ANYWHERE ? GUNI_LINE_BREAK_ANYWHERE : GUNI_LINE_BREAK_NORMAL;
}

/**
 * How the boundary before character @p at is broken, below BREAK_WAYS: the `line-break` value, whether a word list is
 * asked (`word-break: manual` does no lexical breaking: SA is broken as AL), whether Hangul is broken as AL
 * (`keep-hangul`), and the writing system, for Chinese and
 * Japanese have breaks of their own (css-text-3 5.3). All three are the innermost box's that holds both its
 * characters; after a space, the box's that holds the space.
 */
enum { BREAK_LEXICAL, BREAK_MANUAL, BREAK_KEEP_HANGUL, BREAK_LETTERS };
#define BREAK_WAYS ((unsigned)BREAK_LETTERS * GUNI_LINE_BREAK_TAILORING_COUNT * GUNI_WRITING_SYSTEM_COUNT)
static unsigned break_way(const CreateState * cs, size_t at) {
  const LI_Paragraph * p = cs->p;
  const bool space = p->cp_rules && at > 0 && cs->cps[at - 1] == 0x20;
  const size_t box = !p->bound_rules ? 0 : space ? p->cp_rules[at - 1] : p->bound_rules[at];
  const GLAYINLINE_TextRules * rules = &p->rules[box];
  const GLAYINLINE_ContentLanguage language = box ? cs->options->boxes[box - 1].style.content_language
                                                  : root_language(cs, at ? at - 1 : 0);
  const unsigned system = language == GLAYINLINE_CONTENT_LANGUAGE_JAPANESE ? GUNI_WRITING_SYSTEM_JAPANESE
      : language == GLAYINLINE_CONTENT_LANGUAGE_CHINESE_SIMPLIFIED || language == GLAYINLINE_CONTENT_LANGUAGE_CHINESE_TRADITIONAL
      ? GUNI_WRITING_SYSTEM_CHINESE : GUNI_WRITING_SYSTEM_NEUTRAL;

  return (system * GUNI_LINE_BREAK_TAILORING_COUNT + rules_tailoring(rules)) * BREAK_LETTERS
      + (rules->word_break == GLAYINLINE_WORD_BREAK_MANUAL ? BREAK_MANUAL
          : rules->word_break == GLAYINLINE_WORD_BREAK_KEEP_HANGUL ? BREAK_KEEP_HANGUL : BREAK_LEXICAL);
}

enum { WRAP_EDGE_FORCED = 1, WRAP_EDGE_AVOID = 2 };

static void mark_wrap_edge(uint8_t * edge, size_t at, GLAYINLINE_WrapBreak value) {
  if (value == GLAYINLINE_WRAP_BREAK_LINE) edge[at] |= WRAP_EDGE_FORCED;
  else if (value == GLAYINLINE_WRAP_BREAK_AVOID || value == GLAYINLINE_WRAP_BREAK_AVOID_LINE) edge[at] |= WRAP_EDGE_AVOID;
}

/**
 * `wrap-before`, `wrap-after` and `wrap-inside` onto the units: a forced break after the unit an edge with `line` is
 * at (past the collapsible spaces that follow it, which end the line rather than start the next), and each other
 * unit's avoid rank, from the `avoid` boxes the boundary after it is inside and an `avoid` edge there.
 */
static GLAYINLINE_Result create_wrap_controls(CreateState * cs) {
  const LI_ParagraphOptions * options = cs->options;
  LI_Paragraph * p = cs->p;
  const size_t n = cs->n;
  bool any = false;

  for (size_t b = 0; b < options->box_count; b++) {
    any = any || options->boxes[b].wrap_before || options->boxes[b].wrap_after || options->boxes[b].wrap_inside;
  }
  for (size_t s = 0; s < cs->span_count; s++) {
    const LI_InlineObject * object = cs->spans[s].style.inline_object;
    any = any || (object && (object->wrap_before || object->wrap_after));
  }
  if (!any || p->unit_count < 2) return GLAYINLINE_OK;
  uint8_t * edge = cs->allocator->calloc_fn(cs->allocator->ctx, n + 1, sizeof *edge);
  uint32_t * depth = cs->allocator->calloc_fn(cs->allocator->ctx, n + 1, sizeof *depth);
  if (!edge || !depth) {
    cs->allocator->free_fn(cs->allocator->ctx, edge);
    cs->allocator->free_fn(cs->allocator->ctx, depth);
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  for (size_t b = 0; b < options->box_count; b++) {
    const LI_InlineBox * box = &options->boxes[b];
    const size_t start = cp_at_box_start(cs, box->start), end = cp_at_span_edge(cs, box->end);

    mark_wrap_edge(edge, start, box->wrap_before);
    mark_wrap_edge(edge, end, box->wrap_after);
    if (box->wrap_inside == GLAYINLINE_WRAP_INSIDE_AVOID && start + 1 < end) {
      depth[start + 1]++;   // as changes from the place before, summed below
      depth[end]--;
    }
  }
  for (size_t k = 1; k <= n; k++) depth[k] += depth[k - 1];
  for (size_t s = 0; s < cs->span_count; s++) {
    const LI_InlineObject * object = cs->spans[s].style.inline_object;
    if (!object) continue;
    mark_wrap_edge(edge, cs->span_cp[s], object->wrap_before);
    mark_wrap_edge(edge, cs->span_cp[s + 1] < n ? cs->span_cp[s + 1] : n, object->wrap_after);
  }
  for (size_t i = 0; i + 1 < p->unit_count; i++) {
    const size_t k = p->units[i].cp_end;
    if (k > 0 && k < n) p->units[i].avoid = depth[k];
  }
  /* An edge's break is after the collapsible spaces that follow it: they end the line, as at any break. */
  size_t edge_avoided = SIZE_MAX;
  for (size_t i = 0; i + 1 < p->unit_count; i++) {
    const size_t k = p->units[i].cp_end;
    size_t j = i;

    if (k == 0 || k >= n || !edge[k]) continue;
    while (j + 1 < p->unit_count && p->units[j + 1].space && !p->units[j + 1].hard
        && glayinline_lay_spaces_collapse(glayinline_lay_unit_collapse(p, &p->units[j + 1]))) j++;
    if (j + 1 >= p->unit_count) continue;   /* the paragraph's end */
    if (edge[k] & WRAP_EDGE_FORCED) {
      p->units[j].forced = true;
      p->units[j].opportunity = true;
      p->units[j].avoid = 0;
    }
    else if (!p->units[j].forced && edge_avoided != j) {
      p->units[j].avoid++;
      edge_avoided = j;
    }
  }
  cs->allocator->free_fn(cs->allocator->ctx, edge);
  cs->allocator->free_fn(cs->allocator->ctx, depth);
  return GLAYINLINE_OK;
}

/** The code point a box edge at byte @p byte is at: box edges are span edges. */
static size_t cp_at_span_edge(const CreateState * cs, size_t byte) {
  const size_t s = first_at(cs->span_byte, cs->span_count, byte);

  return s < cs->span_count && cs->span_byte[s] == byte ? cs->span_cp[s] : cs->n;
}

/** As cp_at_span_edge() for a box's start, which is after the virtual separator of an outer box at the same byte. */
static size_t cp_at_box_start(const CreateState * cs, size_t byte) {
  size_t s = first_at(cs->span_byte, cs->span_count, byte);

  while (cs->separator_box && s < cs->span_count && cs->separator_box[s]) s++;
  return s < cs->span_count && cs->span_byte[s] == byte ? cs->span_cp[s] : cs->n;
}

/**
 * `white-space-trim`: the white space each box's and the block's trim takes is made `discard`, which the collapse
 * that follows removes. What counts as collapsible is read before any of it is changed.
 */
static GLAYINLINE_Result create_trim(CreateState * cs) {
  const LI_ParagraphOptions * options = cs->options;
  LI_Paragraph * p = cs->p;
  bool any = options->white_space_trim != 0;
  bool * take;

  for (size_t i = 0; i < options->box_count && !any; i++) any = options->boxes[i].white_space_trim != 0;
  if (!any || !cs->n) return GLAYINLINE_OK;
  take = cs->allocator->calloc_fn(cs->allocator->ctx, cs->n, sizeof *take);
  if (!take) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  for (size_t b = 0; b < options->box_count; b++) {
    const unsigned trim = options->boxes[b].white_space_trim;
    const size_t start = cp_at_box_start(cs, options->boxes[b].start);
    const size_t end = cp_at_span_edge(cs, options->boxes[b].end);

    if (trim & GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE) {
      for (size_t i = start; i > 0 && collapses_here(cs, i - 1); i--) take[i - 1] = true;
    }
    if (trim & GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_AFTER) {
      for (size_t i = end; i < cs->n && collapses_here(cs, i); i++) take[i] = true;
    }
    if (trim & GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_START) {
      for (size_t i = start; i < end && glayinline_lay_css_collapsible_space(cs->cps[i]); i++) take[i] = true;
    }
    if (trim & GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_END) {
      for (size_t i = end; i > start && glayinline_lay_css_collapsible_space(cs->cps[i - 1]); i--) take[i - 1] = true;
    }
  }
  if (options->white_space_trim & GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_START) {
    size_t first = 0, cut = 0;

    while (first < cs->n && glayinline_lay_css_collapsible_space(cs->cps[first])) first++;
    for (size_t i = 0; i < first; i++) {
      if (glayinline_lay_css_segment_break(cs->cps[i])) cut = i + 1;
    }
    for (size_t i = 0; i < cut; i++) take[i] = true;
  }
  if (options->white_space_trim & GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_END) {
    size_t last = cs->n, cut = cs->n;

    while (last > 0 && glayinline_lay_css_collapsible_space(cs->cps[last - 1])) last--;
    for (size_t i = cs->n; i > last; i--) {
      if (glayinline_lay_css_segment_break(cs->cps[i - 1])) cut = i - 1;
    }
    for (size_t i = cut; i < cs->n; i++) take[i] = true;
  }
  for (size_t i = 0; i < cs->n; i++) {
    if (take[i]) {
      p->cp_ws[i] = glayinline_lay_ws_pack(GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD, (p->cp_ws[i] & GLAYINLINE_WS_NO_WRAP) != 0);
    }
  }
  cs->allocator->free_fn(cs->allocator->ctx, take);
  return GLAYINLINE_OK;
}

/**
 * Take away the places a line may break at where the text does not wrap: after a space, as the box that holds the space
 * says, and elsewhere as the nearest common ancestor of the two characters' boxes says (CSS Text 3 section 5.1).
 */
/** The unit that starts at @p byte, or the unit count at the text's end; SIZE_MAX when @p byte is inside a unit. */
static size_t unit_at_byte(const LI_Paragraph * p, size_t byte) {
  size_t u = 0;

  while (u < p->unit_count && p->cp_byte[p->units[u].cp_start] < byte) u++;
  if (u < p->unit_count) return p->cp_byte[p->units[u].cp_start] == byte ? u : SIZE_MAX;
  return byte == p->cp_byte[p->length] ? u : SIZE_MAX;
}

/** A face's glyph that draws nothing, kept from one unit to the next. */
typedef struct {
  const GFNT_Face * face;
  const GFNT_Variation * variation;
  uint32_t glyph;
} BlankGlyph;

/**
 * Give @p u glyphs that draw nothing: its face's space, or no glyph where it has none or has one with an outline, as a
 * handwriting face that rules its lines does. A kept tab is an advance, a kept break the end of a line, and a removed
 * character is not there (CSS Text 4.1): the shaper has no rule for them, and gives the glyph for a character the face
 * lacks, a box in most. The clusters and the places stay.
 */
static GLAYINLINE_Result blank_unit(LI_Paragraph * p, const Unit * u, BlankGlyph * blank) {
  const PRun * run = &p->runs[u->run];
  const GFNT_Variation * variation = glayinline_lay_face_variation(&p->styles[run->span], run->face_index);

  if (!blank->glyph || blank->face != run->face || blank->variation != variation) {
    PGlyph space;

    memset(&space, 0, sizeof space);
    if (run->face && gfnt_face_glyph_for_codepoint(run->face, 0x20, &space.glyph, NULL) == GFNT_OK && space.glyph) {
      GLAYINLINE_Result r = glayinline_lay_glyph_ink(&space, run->face, variation, 65536, p->allocator);
      if (r != GLAYINLINE_OK) return r;
    }
    blank->face = run->face;
    blank->variation = variation;
    blank->glyph = space.glyph && !space.has_ink ? space.glyph : GFNT_GLYPH_NONE;
  }
  for (size_t g = u->g_lo; g < u->g_hi; g++) {
    p->glyphs[g].glyph = blank->glyph;
    p->glyphs[g].has_ink = false;
  }
  return GLAYINLINE_OK;
}

/** Leave a glyph of white space that is not there no room, its spacing's neither. */
static void no_advance(PGlyph * glyph) {
  glyph->advance = glyph->spacing = 0;
  glyph->part = glyph->spacing_part = 0;
}

/** Remove a unit of white space: it stays in the text, and takes no room. */
static void take_away(LI_Paragraph * p, Unit * u) {
  u->collapsed_away = true;
  u->width = 0;
  u->base_width = 0;
  u->part = 0;
  u->tab = false;
  for (size_t g = u->g_lo; g < u->g_hi; g++) {
    no_advance(&p->glyphs[g]);
    p->glyphs[g].tab = false;
  }
}

/** Find the block ellipsis box's units and its line's (ParagraphOptions.block_ellipsis_box); lines are then stable. */
static GLAYINLINE_Result create_block_ellipsis(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  const LI_ParagraphOptions * o = cs->options;

  if (o->clamp_end) {
    const size_t at = unit_at_byte(p, o->clamp_end);
    if (at == SIZE_MAX || at == 0) {
      return glayinline_error_set(cs->error, GLAYINLINE_ERR_INVALID, o->clamp_end, GFNT_GLYPH_NONE,
          "the clamp's end is not between two shaped units");
    }
    p->clamp_unit = at;
    /* css-overflow-4: under a clamp the lines are first laid out as stable; balance is applied after the cut. */
    p->ell_balance = p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE;
    if (p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_AUTO) p->options.text_wrap_style = GLAYINLINE_TEXT_WRAP_STABLE;
    return GLAYINLINE_OK;
  }
  if (!o->block_ellipsis_box) return GLAYINLINE_OK;
  const LI_InlineBox * box = &o->boxes[o->block_ellipsis_box - 1];
  const size_t lo = unit_at_byte(p, box->start), hi = unit_at_byte(p, box->end);
  const size_t line = unit_at_byte(p, o->block_ellipsis_line_start);
  if (lo == SIZE_MAX || hi == SIZE_MAX || line == SIZE_MAX || hi <= lo || line > lo) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_INVALID, box->start, GFNT_GLYPH_NONE,
        "the block ellipsis box or its line's start is not at a character boundary, or holds nothing shaped");
  }
  p->ell_box_lo = lo;
  p->ell_box_hi = hi;
  p->ell_line_unit = line;
  /* "Sequences of white space, other space separators and/or preserved tabs" that would hang before the mark "get removed" (its 4.2):
   * the cut has them after it. */
  BlankGlyph blank = {0};
  for (size_t u = hi, end = glayinline_lay_past_ellipsis_spaces(p, hi); u < end; u++) {
    take_away(p, &p->units[u]);
    const GLAYINLINE_Result r = blank_unit(p, &p->units[u], &blank);
    if (r != GLAYINLINE_OK) return glayinline_error_set(cs->error, r, 0, GFNT_GLYPH_NONE, "no memory for the space's outline");
  }
  /* css-overflow-4: under a clamp the lines are first laid out as stable; balance is applied after the cut. */
  p->ell_balance = p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE;
  if (p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_AUTO) p->options.text_wrap_style = GLAYINLINE_TEXT_WRAP_STABLE;
  return GLAYINLINE_OK;
}

static void create_wrapping(CreateState * cs) {
  LI_Paragraph * p = cs->p;

  for (size_t i = 0; i < p->unit_count; i++) {
    Unit * u = &p->units[i];
    uint8_t ws = p->cp_ws[u->cp_start];

    if (!u->space && i + 1 < p->unit_count) {
      size_t a = p->runs[u->run].box, b = p->runs[p->units[i + 1].run].box;
      /* A parent is earlier in the array than its children, so the later of two climbs until they meet. */
      while (a != b) {
        if (a > b) a = p->boxes[a - 1].parent;
        else b = p->boxes[b - 1].parent;
      }
      ws = a ? p->boxes[a - 1].ws : glayinline_lay_ws_pack(p->options.white_space_collapse, p->options.no_wrap);
    }
    /* White space that collapsed away after it "retains its soft wrap opportunity" (CSS Text 3, 4.1.1): one that may wrap lets the
     * line end here though this space may not. */
    for (size_t k = i + 1; u->space && (ws & GLAYINLINE_WS_NO_WRAP) && k < p->unit_count && p->units[k].collapsed_away; k++) {
      ws = p->cp_ws[p->units[k].cp_start];
    }
    if (ws & GLAYINLINE_WS_NO_WRAP) u->opportunity = u->emergency = u->hyphen = false;
  }
}

/** Whether the character at @p i is white space that collapses: not a segment break that its box keeps, but in a composition, where
 * it breaks nothing (CSS Writing Modes 4, 9.1.2) and is a space like another. */
static bool collapses_here(const CreateState * cs, size_t i) {
  const GLAYINLINE_WhiteSpaceCollapse mode = glayinline_lay_ws_collapse(cs->p->cp_ws[i]);

  return glayinline_lay_spaces_collapse(mode) && glayinline_lay_css_collapsible_space(cs->cps[i])
      && !(mode == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS && !(cs->comb && cs->comb[i]) && glayinline_lay_css_segment_break(cs->cps[i]));
}

/** Mark the whitespace that white-space collapsing removes. */
/** The span a code point is in, at or after @p from: the last that begins at or before it. */
static size_t span_of(const CreateState * cs, size_t from, size_t cp) {
  size_t lo = from + 1, hi = cs->span_count;

  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (cs->span_cp[mid] <= cp) lo = mid + 1;
    else hi = mid;
  }
  return lo - 1;
}

/** The content language of the span that code point @p cp is in. */
static GLAYINLINE_ContentLanguage break_language(const CreateState * cs, size_t cp) {
  return cs->span_count ? cs->spans[span_of(cs, 0, cp)].style.content_language
                        : GLAYINLINE_CONTENT_LANGUAGE_UNSPECIFIED;
}

/** Whether the character at @p i of annotation text would force a break, which css-ruby-1 has it not do. */
static bool forced_break_in_annotation(const LI_Paragraph * p, const CreateState * cs, size_t i) {
  return glayinline_lay_is_newline(cs->cps[i]) && (!glayinline_lay_css_segment_break(cs->cps[i])
      || !glayinline_lay_spaces_collapse(glayinline_lay_ws_collapse(p->cp_ws[i])));
}

/** Whether @p cp has the Bidi_Control property (UAX #9): white space is processed "ignoring bidi formatting characters [...] as if they
 *  were not there" (CSS Text 4, 4.3.1). */
static bool bidi_control(uint32_t cp) {
  return cp == 0x061C || cp == 0x200E || cp == 0x200F || (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069);
}

/** The first character at or after @p i that is no bidi formatting character, or the end of the text. */
static size_t past_controls(const CreateState * cs, size_t i) {
  while (i < cs->n && bidi_control(cs->cps[i])) i++;
  return i;
}

/** The end of the text before @p i without the bidi formatting characters it ends in. */
static size_t before_controls(const CreateState * cs, size_t i) {
  while (i > 0 && bidi_control(cs->cps[i - 1])) i--;
  return i;
}

/** Whether the character at @p i is one that white space collapses across as if it were not there: a bidi formatting character, or the
 *  object of an empty inline box. */
static bool collapses_across(const CreateState * cs, size_t i) {
  if (bidi_control(cs->cps[i])) return true;
  const LI_InlineObject * o = cs->cps[i] == 0xFFFC ? cs->spans[span_of(cs, 0, i)].style.inline_object : NULL;

  return o && o->break_transparent && !o->as_text;
}

/** Whether a composition of `text-combine-upright` begins or ends before the character at @p i, which is not the first. */
static bool composition_edge(const CreateState * cs, size_t i) {
  return cs->comb && (cs->comb[i] == 1 || (!cs->comb[i] && cs->comb[i - 1]));
}

/** The character at @p i as white space beside it takes it: what is in a composition is in it, which is one object (CSS Writing Modes 4,
 *  9.1.2: "treated as a single glyph representing the Object Replacement Character"). */
static uint32_t beside_space(const CreateState * cs, size_t i, bool inside) {
  return cs->comb && cs->comb[i] && !inside ? 0xFFFC : cs->cps[i];
}

/** The character a segment break transformation looks at, from the one at @p i on: a default ignorable one (a variation selector, a soft hyphen,
 *  a direction mark) is passed over, going back where @p step is -1 and on where it is 1. U+200B is one that the rule itself asks about. */
static uint32_t beside_break(const CreateState * cs, size_t i, int step, bool inside) {
  while (cs->cps[i] != 0x200B && guni_has_property(cs->cps[i], GUNI_PROP_DEFAULT_IGNORABLE_CODE_POINT) && (step < 0 ? i > 0 : i + 1 < cs->n)) {
    i += (size_t)(ptrdiff_t)step;
  }
  return beside_space(cs, i, inside);
}

/**
 * Collapse white space. "Any document white space included at the start/end of the combined text is processed as at the start/end of
 * such an inline block" (CSS Writing Modes 4, 9.1.2): a composition's own collapses by itself, and is removed at its two ends; one
 * that has nothing else keeps a space, and is as large as any.
 */
static GLAYINLINE_Result create_collapse(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  bool collapsing = false, pair = false;

  /* With `preserve-spaces` each tab and segment break becomes a space, and a CR LF pair one: its CR is dropped. */
  for (size_t i = 0; i < cs->n; i++) {
    const GLAYINLINE_WhiteSpaceCollapse mode = glayinline_lay_ws_collapse(p->cp_ws[i]);

    collapsing = collapsing || glayinline_lay_spaces_collapse(mode);
    pair = pair || (mode == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES && cs->cps[i] == 0x0D && i + 1 < cs->n
        && cs->cps[i + 1] == 0x0A);
  }
  /* Annotation text: a forced break, a segment break its white-space keeps or a BK or NL character, is made one that
   * collapses, alone (the white space
   * around it is kept as its white-space says): a second straight after one is removed, and the first is removed or
   * made a space by the segment break rule (css-ruby-1 "Suppress line breaks"). */
  bool suppress = false;
  for (size_t i = 0; options->annotation_text && i < cs->n; i++) {
    suppress = suppress || forced_break_in_annotation(p, cs, i);
  }
  if (collapsing || pair || suppress) {
    p->collapsed = cs->collapsed = ALLOC(cs->collapsed, cs->n);
    cs->removed_break = ALLOC(cs->removed_break, cs->n);
    if (!cs->collapsed || !cs->removed_break) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
          "no memory for cs->collapsed whitespace flags");
    }
  }
  for (size_t i = 0; suppress && i < cs->n; i++) {
    if (!forced_break_in_annotation(p, cs, i)) continue;
    size_t end = i;
    while (end < cs->n && glayinline_lay_is_newline(cs->cps[end])) end++;
    const bool removed = i > 0 && end < cs->n
        && glayinline_segment_break_removed(cs->cps[i - 1], cs->cps[end], break_language(cs, i));
    for (size_t c = i; c < end; c++) {
      cs->cps[c] = 0x20;
      cs->collapsed[c] = removed || c != i;
    }
    i = end - 1;
  }
  for (size_t i = 0; i < cs->n; i++) {
    if (glayinline_lay_ws_collapse(p->cp_ws[i]) != GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES) continue;
    if (pair && cs->cps[i] == 0x0D && i + 1 < cs->n && cs->cps[i + 1] == 0x0A) cs->collapsed[i] = true;
    if (glayinline_lay_css_collapsible_space(cs->cps[i])) cs->cps[i] = 0x20;
  }
  for (size_t i = 0; collapsing && i < cs->n;) {
    size_t end, kept = SIZE_MAX;
    bool has_segment_break = false;
    bool discard = false;

    if (!collapses_here(cs, i)) {
      i++;
      continue;
    }
    /* A run of collapsible white space, across whatever boxes it is in. */
    const bool inside = cs->comb && cs->comb[i];
    for (end = i; end < cs->n && (end == i || !composition_edge(cs, end)); end++) {
      if (!collapses_here(cs, end)) {
        const size_t next = past_controls(cs, end);
        if (next == end || next == cs->n || !collapses_here(cs, next)) break;
        size_t c = end + 1;
        while (c <= next && !composition_edge(cs, c)) c++;
        if (c <= next) break;
        end = next;
      }
      if (glayinline_lay_ws_collapse(p->cp_ws[end]) == GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD) continue;
      has_segment_break = has_segment_break || glayinline_lay_css_segment_break(cs->cps[end]);
      if (kept == SIZE_MAX) kept = end;
    }
    /* Nothing collapsible starts a line: not the text's, and not one after a break that is kept, whatever kept it. */
    size_t before = i;
    const bool begins = inside && cs->comb[i] == 1, ends = inside && (end == cs->n || composition_edge(cs, end));
    if (inside) {
      discard = begins != ends;
    }
    else {
      while (before > 0 && collapses_across(cs, before - 1)) before--;
      discard = before == 0 || (!(cs->comb && cs->comb[before - 1])
          && (glayinline_lay_hard_break(glayinline_lay_ws_collapse(p->cp_ws[before - 1]), cs->cps[before - 1])
              || (before < i && collapses_here(cs, before - 1))));
    }
    const size_t left = before_controls(cs, i), right = past_controls(cs, end);
    if (kept != SIZE_MAX && has_segment_break && !begins && !ends && left > 0 && right < cs->n
        && glayinline_segment_break_removed(beside_break(cs, left - 1, -1, inside), beside_break(cs, right, 1, inside), break_language(cs, kept))) {
      discard = true;
      const GLAYINLINE_TextRules * rules = boundary_rules(p, i);
      cs->removed_break[i - 1] = rules->line_break == GLAYINLINE_LINE_BREAK_ANYWHERE
          || rules->word_break != GLAYINLINE_WORD_BREAK_KEEP_ALL
          || !glayinline_lay_keep_all_pair(cs->cps[left - 1], cs->cps[right],
              rules->line_break == GLAYINLINE_LINE_BREAK_STRICT
                  ? GUNI_LINE_BREAK_STRICT : GUNI_LINE_BREAK_NORMAL);
    }
    for (size_t c = i; c < end; c++) {
      if (bidi_control(cs->cps[c])) continue;
      cs->cps[c] = 0x20;
      cs->collapsed[c] = discard || c != kept;
    }
    i = end;
  }
  return r;
}

/** Copy the span styles, mapping shaping-feature ranges across a text transform. */
/** The paragraph's spacing properties with the ones a span gives put over them. */
static LI_Spacing spacing_over(const LI_Spacing * paragraph, const LI_SpacingGiven * given) {
  LI_Spacing s = *paragraph;

  if (given->autospace_set) {
    s.autospace = given->autospace;
    s.replace = given->replace;
  }
  if (given->size_set) s.size = given->size;
  if (given->trim_set) {
    s.trim_start = given->trim_start;
    s.trim_adjacent = given->trim_adjacent;
    s.trim_end = given->trim_end;
    s.trim_all = given->trim_all;
  }
  return s;
}

static GLAYINLINE_Result create_styles(CreateState * cs) {
  const LI_TextSpan * spans = cs->spans;
  const size_t span_count = cs->span_count;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;
  LI_Paragraph * p = cs->p;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  for (size_t i = 0; i < span_count; i++) {
    p->styles[i] = spans[i].style;
    {
      const LI_Spacing base = {p->options.text_autospace, p->options.text_autospace_replace,
          p->options.text_autospace_size, p->options.trim_start, p->options.trim_adjacent, p->options.trim_end,
          p->options.trim_all};

      p->styles[i].own = spacing_over(&base, &spans[i].style.spacing);
      p->styles[i].edge = spacing_over(&base, &spans[i].style.start_boundary);
    }
    if (cs->source_to_layout) {
      const LI_TextStyle * style = &spans[i].style;
      const FeatureMove move = {cs->source_to_layout, cs->source_span_cp[i],
          cs->source_span_cp[i + 1] - cs->source_span_cp[i], cs->span_cp[i]};

      if (style->feature_count) {
        p->owned_features[i] = ALLOC(p->owned_features[i], style->feature_count);
        if (!p->owned_features[i]) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
              "no memory for transformed shaping features");
          return r;
        }
        memcpy(p->owned_features[i], style->features, style->feature_count * sizeof *p->owned_features[i]);
        for (size_t f = 0; f < style->feature_count; f++) {
          move_feature(&move, &p->owned_features[i][f]);
        }
        p->styles[i].features = p->owned_features[i];
      }
      if (style->face_features) {
        p->owned_face_features[i] = glayinline_lay_map_feature_lists(allocator, style->face_features,
            style->face_feature_counts, style->face_count, move_feature, &move, &p->styles[i].face_features,
            &p->styles[i].face_feature_counts);
        if (!p->owned_face_features[i]) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
              "no memory for transformed shaping features");
          return r;
        }
      }
    }
  }
  return r;
}

/**
 * UAX #9 P2 over one paragraph: 1 when its first strong character outside an isolate is left to right, 2 when it is
 * right to left, 0 when it has none.
 */
static int first_strong(const uint32_t * text, size_t n) {
  size_t depth = 0;
  for (size_t i = 0; i < n; i++) {
    const GUNI_BidiClass c = guni_bidi_class(text[i]);
    if (c == GUNI_BIDI_PARAGRAPH_SEPARATOR) break;
    if (c == GUNI_BIDI_LRI || c == GUNI_BIDI_RLI || c == GUNI_BIDI_FSI) depth++;
    else if (c == GUNI_BIDI_PDI) depth -= depth ? 1 : 0;
    else if (!depth && c == GUNI_BIDI_L) return 1;
    else if (!depth && (c == GUNI_BIDI_R || c == GUNI_BIDI_AL)) return 2;
  }
  return 0;
}

/**
 * UAX #9 over text that may hold forced breaks: rule P1 ends a paragraph after each paragraph separator, so
 * neutrals before a preserved newline resolve against the end of their own line and not against the next one's
 * text. Every paragraph takes the first one's embedding level, CSS's direction being the element's, except under a
 * block's `plaintext`, where each takes its own (P2 and P3, without HL1): then @p part_level and @p part_strong get,
 * for each paragraph (one per separator and one after the last), its level and whether it has a strong character.
 * The CSS wrapping characters marked in @p wrapper that are still open at a break are opened again after it.
 */
static GUNI_Result paragraph_levels(const GLAYINLINE_Allocator * allocator, const uint32_t * text,
    const bool * wrapper, size_t n, GUNI_BidiDirection dir, bool plaintext, uint8_t * levels, uint8_t * para_level,
    uint8_t * part_level, bool * part_strong) {
  GUNI_Result r = guni_bidi_levels_with_allocator(text, n, dir, NULL, levels, n, para_level, NULL);
  size_t first = 0, k = 0;

  while (first < n && guni_bidi_class(text[first]) != GUNI_BIDI_PARAGRAPH_SEPARATOR) first++;
  if (r != GUNI_OK || (!plaintext && first + 1 >= n)) return r;

  uint32_t * part = allocator->calloc_fn(allocator->ctx, n, sizeof *part);
  uint32_t * open = allocator->calloc_fn(allocator->ctx, n, sizeof *open);
  uint8_t * out = allocator->calloc_fn(allocator->ctx, n, 1);
  const GUNI_BidiDirection base = (*para_level & 1) ? GUNI_BIDI_RTL : GUNI_BIDI_LTR;
  size_t depth = 0;

  if (!part || !open || !out) r = GUNI_ERR_OOM;
  for (size_t start = 0; r == GUNI_OK && start < n;) {
    size_t end = start, count = depth;
    uint8_t level;

    if (depth) memcpy(part, open, depth * sizeof *part);
    while (end < n) {
      const uint32_t cp = text[end];

      part[count++] = cp;
      if (wrapper && wrapper[end]) {
        if (cp == 0x202C || cp == 0x2069) depth -= depth ? 1 : 0;
        else open[depth++] = cp;
      }
      if (guni_bidi_class(text[end++]) == GUNI_BIDI_PARAGRAPH_SEPARATOR) break;
    }
    GUNI_BidiDirection own = base;
    if (plaintext) {
      const int strong = first_strong(part, count);
      own = strong == 2 ? GUNI_BIDI_RTL : GUNI_BIDI_LTR;
      part_strong[k] = strong != 0;
    }
    r = guni_bidi_levels_with_allocator(part, count, own, NULL, out, count, &level, NULL);
    if (r == GUNI_OK) memcpy(levels + start, out + count - (end - start), end - start);
    if (plaintext) part_level[k] = level;
    k++;
    start = end;
  }
  if (plaintext && r == GUNI_OK && (n == 0 || guni_bidi_class(text[n - 1]) == GUNI_BIDI_PARAGRAPH_SEPARATOR)) {
    part_level[k] = 0;   // the empty paragraph after a final separator
    part_strong[k] = false;
  }
  allocator->free_fn(allocator->ctx, part);
  allocator->free_fn(allocator->ctx, open);
  allocator->free_fn(allocator->ctx, out);
  return r;
}

/** One wrapping character a span or box stands for, at the code point it goes before. */
typedef struct BidiWrap {
  size_t cp;       ///< The text's code point it goes before (the text's length for after the end).
  unsigned rank;   ///< At one place: closers before openers; inner closers first, outer openers first.
  size_t extent;   ///< For boxes and ruby (ranks 1 and 2): how many code points it wraps; the wider is outside.
  size_t key;      ///< Order within a rank and extent.
  uint32_t code;
} BidiWrap;

static int bidi_wrap_order(const void * a, const void * b) {
  const BidiWrap * x = a, * y = b;
  if (x->cp != y->cp) return x->cp < y->cp ? -1 : 1;
  if (x->rank != y->rank) return x->rank < y->rank ? -1 : 1;
  /* Openers wider first, closers narrower first: a range inside another opens after it and closes before it. */
  if (x->extent != y->extent) return (x->rank == 2) == (x->extent > y->extent) ? -1 : 1;
  return x->key < y->key ? -1 : x->key > y->key ? 1 : 0;
}

/** The first code point at or after byte @p byte of the text. */
static size_t bidi_byte_cp(const LI_Paragraph * p, size_t n, size_t byte) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (p->cp_byte[mid] < byte) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

/** css-ruby-1 3.5: bidi isolation is forced on the ruby container and its internal boxes. */
static GLAYINLINE_UnicodeBidi ruby_isolated(GLAYINLINE_UnicodeBidi ub) {
  switch (ub) {
    case GLAYINLINE_UNICODE_BIDI_NORMAL:
    case GLAYINLINE_UNICODE_BIDI_EMBED: return GLAYINLINE_UNICODE_BIDI_ISOLATE;
    case GLAYINLINE_UNICODE_BIDI_OVERRIDE: return GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE;
    default: return ub;
  }
}

/** Whether ruby annotation @p i is isolated by a range of its own: it has no base box, and none just before it (the
 *  other levels over a base are given beside it) is over the same base. A second isolate round the same range would
 *  change nothing but the depth. */
static bool ruby_range_isolated(const LI_ParagraphOptions * options, size_t i) {
  const LI_Annotation * a = &options->annotations[i];
  if (a->kind != GLAYINLINE_ANNOTATION_RUBY || a->base_box || a->hidden || a->base_end <= a->base_start) return false;
  for (size_t j = i > 8 ? i - 8 : 0; j < i; j++) {
    const LI_Annotation * b = &options->annotations[j];
    if (b->kind == GLAYINLINE_ANNOTATION_RUBY && !b->base_box && !b->hidden && b->base_start == a->base_start
        && b->base_end == a->base_end) return false;
  }
  return true;
}

/** The characters CSS Writing Modes 3 (2.2) says `unicode-bidi` stands for: up to two before the text, two after. */
static size_t bidi_wrap_codes(GLAYINLINE_UnicodeBidi ub, GLAYINLINE_SpanDirection direction, bool para_rtl,
    uint32_t open[2], uint32_t close[2]) {
  const bool rtl = direction == GLAYINLINE_SPAN_DIRECTION_PARAGRAPH ? para_rtl : direction == GLAYINLINE_SPAN_DIRECTION_RTL;
  switch (ub) {
    case GLAYINLINE_UNICODE_BIDI_EMBED: open[0] = rtl ? 0x202B : 0x202A; close[0] = 0x202C; return 1;
    case GLAYINLINE_UNICODE_BIDI_OVERRIDE: open[0] = rtl ? 0x202E : 0x202D; close[0] = 0x202C; return 1;
    case GLAYINLINE_UNICODE_BIDI_ISOLATE: open[0] = rtl ? 0x2067 : 0x2066; close[0] = 0x2069; return 1;
    case GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE:
      open[0] = rtl ? 0x2067 : 0x2066;
      open[1] = rtl ? 0x202E : 0x202D;
      close[0] = 0x202C;   // the override closes first, inside the isolate
      close[1] = 0x2069;
      return 2;
    case GLAYINLINE_UNICODE_BIDI_PLAINTEXT: open[0] = 0x2068; close[0] = 0x2069; return 1;
    default: return 0;
  }
}

static bool bidi_isolate_code(uint32_t cp) {
  return cp == 0x2066 || cp == 0x2067 || cp == 0x2068 || cp == 0x2069;
}

/**
 * CSS Overflow 4: the block overflow ellipsis is isolated "with the same embedding level as the bidi paragraph", which
 * an isolate between two words of the other direction, or inside an embedding, does not have by itself. The initiator
 * and the PDI outermost round the mark are put at that level, and so stand it at the end of the line's text in the
 * paragraph's direction; what the mark holds is deeper already.
 * @param wraps The wrapping characters in order; LI_Paragraph.iso_level holds the levels of the isolates among them.
 * @param part_level Each bidi paragraph's level under `plaintext`, otherwise NULL.
 */
static void block_ellipsis_level(CreateState * cs, const uint32_t * text, const BidiWrap * wraps, size_t count,
    const uint8_t * part_level) {
  LI_Paragraph * p = cs->p;
  const size_t mark = cs->options->block_ellipsis_box - 1;
  const LI_InlineBox * box = &cs->options->boxes[mark];
  const size_t lo = bidi_byte_cp(p, cs->n, box->start), hi = bidi_byte_cp(p, cs->n, box->end);
  uint8_t level = p->para_level;
  size_t open = SIZE_MAX, close = SIZE_MAX;

  if (part_level) {
    size_t part = 0;
    for (size_t i = 0; i < lo; i++) part += guni_bidi_class(text[i]) == GUNI_BIDI_PARAGRAPH_SEPARATOR;
    level = part_level[part];
  }
  for (size_t w = 0, iso = 0; w < count; w++) {
    if (!bidi_isolate_code(wraps[w].code)) continue;
    /* The mark's box is outside its span, so its opener is the first there and its closer the last. */
    if (wraps[w].cp == lo && open == SIZE_MAX && (wraps[w].rank == 3 || (wraps[w].rank == 2 && wraps[w].key / 2 == mark))) {
      open = iso;
    }
    if (wraps[w].cp == hi
        && (wraps[w].rank == 0 || (wraps[w].rank == 1 && wraps[w].key / 2 == cs->options->box_count - mark))) close = iso;
    iso++;
  }
  if (open != SIZE_MAX && close != SIZE_MAX) p->iso_level[open] = p->iso_level[close] = level;
}

/**
 * Resolve the bidi levels, with each span's and each inline box's `unicode-bidi` given to the algorithm in the
 * formatting characters CSS Writing Modes 3 (2.2) says it stands for: a box's round all its content, nested boxes and
 * spans inside it. The levels of the wrapping characters are dropped, so the levels returned are those of the text;
 * an isolate's initiator and PDI are kept with their place and level (LI_Paragraph.iso_cp) for reordering lines.
 */
static GUNI_Result bidi_levels_wrapped(CreateState * cs, const uint32_t * text, GUNI_BidiDirection dir,
    bool block_override, bool plaintext, bool para_rtl, size_t cap, uint8_t * part_level, bool * part_strong);

static GUNI_Result bidi_levels(CreateState * cs, const uint32_t * text, GUNI_BidiDirection dir) {
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  LI_Paragraph * p = cs->p;
  const size_t cap = 4 * (cs->span_count + options->box_count) + 2 * options->annotation_count + 2;
  const bool para_rtl = dir == GUNI_BIDI_RTL;
  GUNI_Result r;
  /* On a block, `bidi-override` and `isolate-override` override its every bidi paragraph; `plaintext` gives each its
   * own direction; the rest do nothing (CSS Writing Modes 4, 2.2). */
  const bool block_override = options->unicode_bidi == GLAYINLINE_UNICODE_BIDI_OVERRIDE
      || options->unicode_bidi == GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE;
  const bool plaintext = options->unicode_bidi == GLAYINLINE_UNICODE_BIDI_PLAINTEXT;
  size_t parts = 1;
  uint8_t * part_level = NULL;
  bool * part_strong = NULL;

  allocator->free_fn(allocator->ctx, p->iso_cp);
  allocator->free_fn(allocator->ctx, p->iso_level);
  p->iso_cp = NULL;
  p->iso_level = NULL;
  p->iso_count = 0;
  allocator->free_fn(allocator->ctx, p->bp_cp);
  allocator->free_fn(allocator->ctx, p->bp_level);
  allocator->free_fn(allocator->ctx, p->bp_rtl);
  p->bp_cp = NULL;
  p->bp_level = NULL;
  p->bp_rtl = NULL;
  p->bp_count = 0;
  if (plaintext) {
    for (size_t i = 0; i < cs->n; i++) parts += guni_bidi_class(text[i]) == GUNI_BIDI_PARAGRAPH_SEPARATOR;
    part_level = allocator->calloc_fn(allocator->ctx, parts, 1);
    part_strong = allocator->calloc_fn(allocator->ctx, parts, sizeof *part_strong);
    p->bp_cp = allocator->calloc_fn(allocator->ctx, parts, sizeof *p->bp_cp);
    p->bp_level = allocator->calloc_fn(allocator->ctx, parts, 1);
    p->bp_rtl = allocator->calloc_fn(allocator->ctx, parts, sizeof *p->bp_rtl);
    if (!part_level || !part_strong || !p->bp_cp || !p->bp_level || !p->bp_rtl) {
      allocator->free_fn(allocator->ctx, part_level);
      allocator->free_fn(allocator->ctx, part_strong);
      return GUNI_ERR_OOM;
    }
  }
  r = bidi_levels_wrapped(cs, text, dir, block_override, plaintext, para_rtl, cap, part_level, part_strong);
  if (r == GUNI_OK && plaintext) {
    /* A line's direction is its bidi paragraph's, or the line before's where that has no strong character (CSS
     * Text 3, 7.3); the first line's, the block's `direction`. */
    for (size_t i = 0, k = 0; k < parts; k++) {
      p->bp_cp[k] = i;
      p->bp_level[k] = part_level[k];
      p->bp_rtl[k] = part_strong[k] ? (part_level[k] & 1) != 0 : k ? p->bp_rtl[k - 1] : (p->para_level & 1) != 0;
      while (i < cs->n && guni_bidi_class(text[i]) != GUNI_BIDI_PARAGRAPH_SEPARATOR) i++;
      i++;
    }
    p->bp_count = parts;
  }
  allocator->free_fn(allocator->ctx, part_level);
  allocator->free_fn(allocator->ctx, part_strong);
  return r;
}

/** bidi_levels, once the block's own `unicode-bidi` is known. */
static GUNI_Result bidi_levels_wrapped(CreateState * cs, const uint32_t * text, GUNI_BidiDirection dir,
    bool block_override, bool plaintext, bool para_rtl, size_t cap, uint8_t * part_level, bool * part_strong) {
  const LI_TextSpan * spans = cs->spans;
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  LI_Paragraph * p = cs->p;
  size_t count = 0;
  GUNI_Result r = GUNI_OK;
  bool any = block_override;
  for (size_t sp = 0; sp < cs->span_count; sp++) {
    any = any || (spans[sp].style.unicode_bidi != GLAYINLINE_UNICODE_BIDI_NORMAL && cs->span_cp[sp + 1] > cs->span_cp[sp]);
  }
  /* css-ruby-1 3.5: a ruby's base boxes and its ruby box (their parent) are isolated whatever their unicode-bidi; a ruby
   * with no base box is isolated over its base's range. */
  bool * ruby_box = options->box_count ? allocator->calloc_fn(allocator->ctx, options->box_count, sizeof *ruby_box)
                                       : NULL;
  if (options->box_count && !ruby_box) return GUNI_ERR_OOM;
  for (size_t i = 0; i < options->annotation_count; i++) {
    const LI_Annotation * a = &options->annotations[i];
    if (a->kind != GLAYINLINE_ANNOTATION_RUBY || !a->base_box || a->base_box > options->box_count) continue;
    ruby_box[a->base_box - 1] = true;
    const size_t parent = options->boxes[a->base_box - 1].parent;
    if (parent && parent <= options->box_count) ruby_box[parent - 1] = true;
  }
  for (size_t b = 0; b < options->box_count; b++) {
    any = any || (options->boxes[b].style.unicode_bidi != GLAYINLINE_UNICODE_BIDI_NORMAL
        && options->boxes[b].end > options->boxes[b].start);
  }
  bool ruby = false;   // isolation that only ruby asks for
  GLAYINLINE_SpanDirection ruby_ltr = GLAYINLINE_SPAN_DIRECTION_PARAGRAPH, ruby_rtl = GLAYINLINE_SPAN_DIRECTION_PARAGRAPH;
  for (size_t b = 0; b < options->box_count; b++) {
    if (!ruby_box[b] || options->boxes[b].end <= options->boxes[b].start) continue;
    ruby = true;
    if (options->boxes[b].style.direction == GLAYINLINE_SPAN_DIRECTION_LTR) ruby_ltr = GLAYINLINE_SPAN_DIRECTION_LTR;
    if (options->boxes[b].style.direction == GLAYINLINE_SPAN_DIRECTION_RTL) ruby_rtl = GLAYINLINE_SPAN_DIRECTION_RTL;
  }
  for (size_t i = 0; i < options->annotation_count; i++) ruby = ruby || ruby_range_isolated(options, i);
  if (ruby) {
    /* Where the text is all at one level, and no box or span with a unicode-bidi of its own nor any ruby isolate is in
     * the other direction, isolating ruby changes no order: none is made, and runs are not cut at bases for nothing.
     * A ruby with no base box is isolated in the direction of a box round it, which is one of the boxes'. */
    for (size_t b = 0; b < options->box_count; b++) {
      if (options->boxes[b].style.direction == GLAYINLINE_SPAN_DIRECTION_LTR) ruby_ltr = GLAYINLINE_SPAN_DIRECTION_LTR;
      if (options->boxes[b].style.direction == GLAYINLINE_SPAN_DIRECTION_RTL) ruby_rtl = GLAYINLINE_SPAN_DIRECTION_RTL;
    }
    for (size_t sp = 0; sp < cs->span_count; sp++) {
      if (spans[sp].style.unicode_bidi == GLAYINLINE_UNICODE_BIDI_NORMAL) continue;
      if (spans[sp].style.direction == GLAYINLINE_SPAN_DIRECTION_LTR) ruby_ltr = GLAYINLINE_SPAN_DIRECTION_LTR;
      if (spans[sp].style.direction == GLAYINLINE_SPAN_DIRECTION_RTL) ruby_rtl = GLAYINLINE_SPAN_DIRECTION_RTL;
    }
    uint8_t * plain = allocator->calloc_fn(allocator->ctx, cs->n ? cs->n : 1, 1);
    uint8_t level = 0;
    if (!plain) {
      allocator->free_fn(allocator->ctx, ruby_box);
      return GUNI_ERR_OOM;
    }
    r = guni_bidi_levels_with_allocator(text, cs->n, dir, NULL, plain, cs->n, &level, NULL);
    bool uniform = r == GUNI_OK && ((level & 1) ? ruby_ltr : ruby_rtl) == GLAYINLINE_SPAN_DIRECTION_PARAGRAPH;
    for (size_t i = 0; uniform && i < cs->n; i++) uniform = plain[i] == level;
    allocator->free_fn(allocator->ctx, plain);
    if (r != GUNI_OK) {
      allocator->free_fn(allocator->ctx, ruby_box);
      return r;
    }
    if (uniform) {
      ruby = false;
      for (size_t b = 0; b < options->box_count; b++) ruby_box[b] = false;
    }
    any = any || ruby;
  }
  if (!any) {
    allocator->free_fn(allocator->ctx, ruby_box);
    return paragraph_levels(allocator, text, NULL, cs->n, dir, plaintext, cs->levels, &p->para_level, part_level,
        part_strong);
  }
  if (dir == GUNI_BIDI_AUTO) {
    // The direction of a span that follows the paragraph's is the one the text alone has.
    uint8_t first;
    uint8_t * scratch = allocator->calloc_fn(allocator->ctx, cs->n ? cs->n : 1, 1);

    if (!scratch) {
      allocator->free_fn(allocator->ctx, ruby_box);
      return GUNI_ERR_OOM;
    }
    r = guni_bidi_levels_with_allocator(text, cs->n, dir, NULL, scratch, cs->n, &first, NULL);
    allocator->free_fn(allocator->ctx, scratch);
    if (r != GUNI_OK) {
      allocator->free_fn(allocator->ctx, ruby_box);
      return r;
    }
    para_rtl = (first & 1) != 0;
  }
  BidiWrap * wraps = allocator->calloc_fn(allocator->ctx, cap, sizeof *wraps);
  if (!wraps) {
    allocator->free_fn(allocator->ctx, ruby_box);
    return GUNI_ERR_OOM;
  }
  /* The block ellipsis "inherits 'direction' from the bidi paragraph", whatever the styles of its box and text say. */
  const LI_InlineBox * const ellipsis = options->block_ellipsis_box ? &options->boxes[options->block_ellipsis_box - 1] : NULL;
  for (size_t sp = 0; sp < cs->span_count; sp++) {
    const LI_TextStyle * st = &spans[sp].style;
    uint32_t open[2], close[2];
    const GLAYINLINE_SpanDirection direction = ellipsis && cs->span_byte[sp] >= ellipsis->start && cs->span_byte[sp] < ellipsis->end
        ? GLAYINLINE_SPAN_DIRECTION_PARAGRAPH : st->direction;
    const size_t n = cs->span_cp[sp + 1] > cs->span_cp[sp]
        ? bidi_wrap_codes(st->unicode_bidi, direction, para_rtl, open, close) : 0;
    for (size_t k = 0; k < n; k++) {
      wraps[count++] = (BidiWrap){cs->span_cp[sp], 3, 0, k, open[k]};
      wraps[count++] = (BidiWrap){cs->span_cp[sp + 1], 0, 0, k, close[k]};
    }
  }
  if (options->box_count) {
    /* A box's bytes are span boundaries: its code points are those of the spans it starts and ends at. */
    for (size_t b = 0; b < options->box_count; b++) {
      const LI_InlineBox * box = &options->boxes[b];
      uint32_t open[2], close[2];
      const GLAYINLINE_UnicodeBidi ub = ruby_box[b] ? ruby_isolated(box->style.unicode_bidi) : box->style.unicode_bidi;
      /* The block ellipsis's box "inherits 'direction' from the bidi paragraph", whatever its style says. */
      const GLAYINLINE_SpanDirection direction = b + 1 == options->block_ellipsis_box ? GLAYINLINE_SPAN_DIRECTION_PARAGRAPH
          : box->style.direction;
      const size_t n = box->end > box->start ? bidi_wrap_codes(ub, direction, para_rtl, open, close) : 0;
      if (!n) continue;
      size_t lo = first_at(cs->span_byte, cs->span_count, box->start);
      while (cs->separator_box && lo < cs->span_count && cs->separator_box[lo]) lo++;
      const size_t hi = first_at(cs->span_byte, cs->span_count, box->end);
      const size_t extent = cs->span_cp[hi] - cs->span_cp[lo];
      for (size_t k = 0; k < n; k++) {
        wraps[count++] = (BidiWrap){cs->span_cp[lo], 2, extent, 2 * b + k + 1, open[k]};
        wraps[count++] = (BidiWrap){cs->span_cp[hi], 1, extent, 2 * (options->box_count - b) + k, close[k]};
      }
    }
  }
  allocator->free_fn(allocator->ctx, ruby_box);
  for (size_t i = 0; i < options->annotation_count; i++) {
    /* A ruby with no base box: its base is isolated in the direction of the innermost box round it that has one. */
    if (!ruby || !ruby_range_isolated(options, i)) continue;
    const LI_Annotation * a = &options->annotations[i];
    GLAYINLINE_SpanDirection direction = GLAYINLINE_SPAN_DIRECTION_PARAGRAPH;
    size_t narrowest = SIZE_MAX;
    for (size_t b = 0; b < options->box_count; b++) {
      const LI_InlineBox * box = &options->boxes[b];
      if (box->start > a->base_start || box->end < a->base_end || box->end - box->start >= narrowest
          || box->style.direction == GLAYINLINE_SPAN_DIRECTION_PARAGRAPH) continue;
      narrowest = box->end - box->start;
      direction = box->style.direction;
    }
    uint32_t open[2], close[2];
    bidi_wrap_codes(GLAYINLINE_UNICODE_BIDI_ISOLATE, direction, para_rtl, open, close);
    const size_t lo = bidi_byte_cp(p, cs->n, a->base_start), hi = bidi_byte_cp(p, cs->n, a->base_end);
    if (hi <= lo) continue;
    /* Inside a box of the same range: the box is the element the ruby is in. */
    wraps[count++] = (BidiWrap){lo, 2, hi - lo, SIZE_MAX, open[0]};
    wraps[count++] = (BidiWrap){hi, 1, hi - lo, 0, close[0]};
  }
  if (block_override) {
    /* Outside every box and span: the first opener, the last closer. */
    uint32_t open[2], close[2];
    bidi_wrap_codes(GLAYINLINE_UNICODE_BIDI_OVERRIDE, GLAYINLINE_SPAN_DIRECTION_PARAGRAPH, para_rtl, open, close);
    wraps[count++] = (BidiWrap){0, 2, SIZE_MAX, 0, open[0]};
    wraps[count++] = (BidiWrap){cs->n, 1, SIZE_MAX, SIZE_MAX, close[0]};
  }
  if (count > 1) {
    qsort(wraps, count, sizeof *wraps, bidi_wrap_order);
  }

  const size_t total = cs->n + count;
  uint32_t * wrapped = allocator->calloc_fn(allocator->ctx, total, sizeof *wrapped);
  uint8_t * wlevels = allocator->calloc_fn(allocator->ctx, total, 1);
  bool * wrapper = allocator->calloc_fn(allocator->ctx, total, sizeof *wrapper);
  size_t * home = allocator->calloc_fn(allocator->ctx, cs->n + 1, sizeof *home);   // each code point's place
  size_t * wrap_at = allocator->calloc_fn(allocator->ctx, count + 1, sizeof *wrap_at);   // each wrapper's place
  size_t isolates = 0;

  if (!wrapped || !wlevels || !wrapper || !home || !wrap_at) r = GUNI_ERR_OOM;
  for (size_t i = 0, w = 0, at = 0; r == GUNI_OK && i <= cs->n; i++) {
    while (w < count && wraps[w].cp == i) {
      wrapper[at] = true;
      wrap_at[w] = at;
      isolates += bidi_isolate_code(wraps[w].code);
      wrapped[at++] = wraps[w++].code;
    }
    if (i < cs->n) {
      home[i] = at;
      wrapped[at++] = text[i];
    }
  }
  if (r == GUNI_OK) {
    r = paragraph_levels(allocator, wrapped, wrapper, total, dir, plaintext, wlevels, &p->para_level, part_level,
        part_strong);
  }
  if (r == GUNI_OK && plaintext && ellipsis) {
    /* Under `plaintext` the mark's bidi paragraph has a direction of its own, known only now: where it is not the one the
     * mark was isolated in, resolve again with that. (The mark's isolate takes no part in finding it.) */
    const size_t lo = bidi_byte_cp(p, cs->n, ellipsis->start);
    size_t part = 0;
    for (size_t i = 0; i < lo; i++) part += guni_bidi_class(text[i]) == GUNI_BIDI_PARAGRAPH_SEPARATOR;
    const uint32_t wanted = (part_level[part] & 1) != 0 ? 0x2067 : 0x2066;
    bool changed = false;
    for (size_t w = 0; w < count; w++) {
      /* The initiators of the mark's box and of its span, which are the first of theirs there. */
      const bool mine = wraps[w].rank == 3
          || (wraps[w].rank == 2 && wraps[w].key && (wraps[w].key - 1) / 2 == options->block_ellipsis_box - 1);
      if (!mine || wraps[w].cp != lo || (wraps[w].code != 0x2066 && wraps[w].code != 0x2067) || wraps[w].code == wanted) continue;
      wraps[w].code = wanted;
      wrapped[wrap_at[w]] = wanted;
      changed = true;
    }
    if (changed) {
      r = paragraph_levels(allocator, wrapped, wrapper, total, dir, plaintext, wlevels, &p->para_level, part_level,
          part_strong);
    }
  }
  if (r == GUNI_OK) {
    for (size_t i = 0; i < cs->n; i++) cs->levels[i] = wlevels[home[i]];
    if (isolates) {
      p->iso_cp = allocator->calloc_fn(allocator->ctx, isolates, sizeof *p->iso_cp);
      p->iso_level = allocator->calloc_fn(allocator->ctx, isolates, 1);
      if (!p->iso_cp || !p->iso_level) r = GUNI_ERR_OOM;
      for (size_t w = 0; r == GUNI_OK && w < count; w++) {
        if (!bidi_isolate_code(wraps[w].code)) continue;
        p->iso_cp[p->iso_count] = wraps[w].cp;
        p->iso_level[p->iso_count++] = wlevels[wrap_at[w]];
      }
      if (r == GUNI_OK && options->block_ellipsis_box) {
        block_ellipsis_level(cs, text, wraps, count, part_level);
      }
    }
  }
  allocator->free_fn(allocator->ctx, wrap_at);
  allocator->free_fn(allocator->ctx, home);
  allocator->free_fn(allocator->ctx, wrapper);
  allocator->free_fn(allocator->ctx, wrapped);
  allocator->free_fn(allocator->ctx, wlevels);
  allocator->free_fn(allocator->ctx, wraps);
  return r;
}

/** A character as a composition sets it: a segment break or a tab as a space. */
static uint32_t composed(uint32_t cp) {
  return glayinline_lay_css_segment_break(cp) || cp == 0x09 ? 0x20 : cp;
}

/** Whether one face has a glyph for every character of [lo, hi). */
static bool face_maps_all(const GFNT_Face * face, const uint32_t * cps, size_t lo, size_t hi) {
  for (size_t i = lo; i < hi; i++) {
    if (!glayinline_lay_face_maps(face, composed(cps[i]))) {
      return false;
    }
  }
  return true;
}

/** The first of @p count faces that has a glyph for every character of [lo, hi), or @p count. */
static size_t face_for_all(const GFNT_Face * const * faces, size_t count, const uint32_t * cps, size_t lo, size_t hi) {
  size_t k = 0;

  while (k < count && !face_maps_all(faces[k], cps, lo, hi)) k++;
  return k;
}

/** Whether one face can set all of [lo, hi) of a span: one of its own, or the one the provider gives for the first character. */
static bool one_face_sets(const CreateState * cs, const LI_TextStyle * st, size_t lo, size_t hi) {
  const LI_Paragraph * p = cs->p;
  const uint32_t first = composed(cs->cps[lo]);

  if (face_for_all(st->faces, st->face_count, cs->cps, lo, hi) < st->face_count) return true;
  if (!p->provider.font_for || provider_skips(first)) return false;
  for (size_t k = 0; k < st->face_count; k++) {
    if (glayinline_lay_face_maps(st->faces[k], first)) return false;
  }
  const GFNT_Face * f = p->provider.font_for(p->provider.ctx, first, gfnt_shape_script_of(cs->cps + lo, hi - lo),
      st->language, st->faces[glayinline_lay_first_face(st)]);
  return f && face_maps_all(f, cs->cps, lo, hi);
}

/**
 * Where `text-combine-upright` composes text (CSS Writing Modes 4, 9.1), in vertical text with upright
 * characters (not the sideways modes). `all` composes the whole span, as both pinned browsers do, each span on
 * its own. `digits n` composes each maximal run of ASCII digits of at most n that lies wholly in the span: a
 * run that goes on past the box's edge is not "part of an otherwise-combinable sequence that begins or ends
 * outside the box" (neither pinned browser applies `digits` at all). A composition is one face run, so one
 * face must have every character (one_face_sets()), and it holds no line or paragraph separator. The forced
 * breaks of a line feed are ignored in it (9.1.2): each is a space, as in both pinned browsers, and so is a preserved tab
 * (compose_characters(), once white space has collapsed).
 */
static GLAYINLINE_Result mark_combinations(CreateState * cs) {
  const LI_Paragraph * p = cs->p;

  cs->comb = NULL;
  if (!p->vertical || p->mode == GLAYINLINE_WRITING_SIDEWAYS_RL || p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR
      || cs->n == 0) {
    return GLAYINLINE_OK;
  }
  for (size_t sp = 0; sp < cs->span_count; sp++) {
    const LI_TextStyle * st = &cs->spans[sp].style;
    const size_t lo = cs->span_cp[sp], hi = cs->span_cp[sp + 1];

    if (st->text_combine_upright == GLAYINLINE_TEXT_COMBINE_NONE || st->inline_object || hi <= lo
        || st->face_count == 0) {
      continue;
    }
    for (size_t i = lo; i < hi;) {
      size_t a = i, b = hi;

      if (st->text_combine_upright == GLAYINLINE_TEXT_COMBINE_DIGITS) {
        size_t run_lo, run_hi;

        if (cs->cps[i] < '0' || cs->cps[i] > '9') {
          i++;
          continue;
        }
        for (run_lo = i; run_lo > 0 && cs->cps[run_lo - 1] >= '0' && cs->cps[run_lo - 1] <= '9'; run_lo--) {
        }
        for (run_hi = i; run_hi < cs->n && cs->cps[run_hi] >= '0' && cs->cps[run_hi] <= '9'; run_hi++) {
        }
        a = i;
        b = run_hi < hi ? run_hi : hi;
        i = b;
        if (run_lo < lo || run_hi > hi || run_hi - run_lo > st->combine_digits) {
          continue;
        }
      }
      else {
        i = hi;
      }
      for (size_t c = a; c < b; c++) {
        if (composed(cs->cps[c]) == cs->cps[c] && glayinline_lay_is_newline(cs->cps[c])) {
          b = a;
          break;
        }
      }
      if (b <= a || !one_face_sets(cs, st, a, b)) {
        continue;
      }
      if (!cs->comb) {
        cs->comb = cs->allocator->calloc_fn(cs->allocator->ctx, cs->n, 1);
        if (!cs->comb) {
          return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
              "no memory for the paragraph");
        }
      }
      cs->comb[a] = 1;
      for (size_t c = a + 1; c < b; c++) {
        cs->comb[c] = 2;
      }
    }
  }
  return GLAYINLINE_OK;
}

/** Set the characters of the compositions as composed() has them. */
static void compose_characters(CreateState * cs) {
  for (size_t c = 0; cs->comb && c < cs->n; c++) {
    if (cs->comb[c]) cs->cps[c] = composed(cs->cps[c]);
  }
}

/**
 * The bidirectional levels inside the composition [@p lo, @p hi) of span @p sp, whose text is isolated and composed as an
 * inline block's is (CSS Writing Modes 4, 9.1.2): in the direction of the innermost box round it, or the paragraph's
 * where there is none, and as the innermost `unicode-bidi` has it.
 */
static GUNI_Result composition_levels(const CreateState * cs, size_t sp, size_t lo, size_t hi, uint8_t * levels) {
  const LI_ParagraphOptions * options = cs->options;
  const LI_TextStyle * style = &cs->spans[sp].style;
  const bool para_rtl = (cs->p->para_level & 1) != 0;
  GFNT_BidiDirection own = GFNT_BIDI_AUTO;   // the box's
  bool found = false;

  for (size_t b = options->box_count; style->unicode_bidi == GLAYINLINE_UNICODE_BIDI_NORMAL && b-- > 0;) {
    const LI_InlineBox * box = &options->boxes[b];   // a box comes after the one that holds it
    if (cp_at_box_start(cs, box->start) > lo || cp_at_span_edge(cs, box->end) < hi) continue;
    if (!found) own = box->direction;
    found = true;
    if (box->style.unicode_bidi != GLAYINLINE_UNICODE_BIDI_NORMAL) style = &box->style;
  }
  const GLAYINLINE_UnicodeBidi bidi = style->unicode_bidi;
  const bool stated = style->direction == GLAYINLINE_SPAN_DIRECTION_PARAGRAPH ? para_rtl
                                                                              : style->direction == GLAYINLINE_SPAN_DIRECTION_RTL;
  if (bidi == GLAYINLINE_UNICODE_BIDI_OVERRIDE || bidi == GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE) {
    memset(levels, stated, hi - lo);
    return GUNI_OK;
  }
  const bool rtl = own != GFNT_BIDI_AUTO ? own == GFNT_BIDI_RTL : bidi != GLAYINLINE_UNICODE_BIDI_NORMAL ? stated : para_rtl;
  uint8_t base;
  return guni_bidi_levels_with_allocator(cs->cps + lo, hi - lo, bidi == GLAYINLINE_UNICODE_BIDI_PLAINTEXT
      ? GUNI_BIDI_AUTO : rtl ? GUNI_BIDI_RTL : GUNI_BIDI_LTR, NULL, levels, hi - lo, &base, NULL);
}

/**
 * Put the glyphs of a composition of both directions, shaped right to left, in the visual order of @p levels. A character's
 * own glyphs keep their order: a mark stays beside its base, whose advance it is placed from.
 */
static GLAYINLINE_Result order_composition(const GLAYINLINE_Allocator * allocator, GFNT_ShapedRun * run, const uint8_t * levels,
    size_t count, GLAYINLINE_Error * error) {
  const size_t n = run->count;
  uint8_t * of = allocator->calloc_fn(allocator->ctx, n ? n : 1, 1);
  size_t * order = allocator->calloc_fn(allocator->ctx, n ? n : 1, sizeof *order);
  GFNT_ShapedGlyph * was = allocator->calloc_fn(allocator->ctx, n ? n : 1, sizeof *was);
  const bool room = of && order && was;

  if (room && n) {
    for (size_t g = n, at = 0; g > 0;) {   // the characters in the text's order
      size_t from = g - 1;

      while (from > 0 && run->glyphs[from - 1].cluster == run->glyphs[g - 1].cluster) from--;
      for (size_t k = from; k < g; k++) was[at++] = run->glyphs[k];
      g = from;
    }
    for (size_t g = 0; g < n; g++) {
      of[g] = levels[was[g].cluster < count ? was[g].cluster : count - 1];
    }
    if (guni_bidi_reorder(of, n, order, n) == GUNI_OK) {
      for (size_t g = 0; g < n;) {
        size_t h = g + 1;

        while (h < n && was[order[h]].cluster == was[order[g]].cluster) h++;
        for (size_t k = g; k < h; k++) run->glyphs[k] = was[order[g] < order[h - 1] ? order[k] : order[g + h - 1 - k]];
        g = h;
      }
    }
  }
  allocator->free_fn(allocator->ctx, of);
  allocator->free_fn(allocator->ctx, order);
  allocator->free_fn(allocator->ctx, was);
  return room ? GLAYINLINE_OK : glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for a composition");
}

/**
 * The script of marks that stand on a character of none: the marks' own, where Script_Extensions names one (UAX #24,
 * 5.2). @p around and @p next are the scripts of the run the characters fell into and of the one after it, which are
 * taken where the marks belong to them.
 */
static GUNI_Script marks_script(const uint32_t * mark, size_t count, GUNI_Script around, GUNI_Script next) {
  for (size_t i = 0; i < count; i++) {
    GUNI_Script own[64];
    size_t n = 0;

    if (guni_script_extensions(mark[i], own, sizeof own / sizeof own[0], &n) != GUNI_OK || !n
        || own[0] == GUNI_SCRIPT_COMMON || own[0] == GUNI_SCRIPT_INHERITED) {
      continue;
    }
    if (guni_script_extensions_contains(mark[i], around)) return around;
    if (guni_script_extensions_contains(mark[i], next)) return next;
    return guni_script_extensions_contains(mark[i], GUNI_SCRIPT_LATIN) ? GUNI_SCRIPT_LATIN : own[0];
  }
  return around;
}

/** The OpenType tag of @p script, which font gives for a character: the script's first. */
static GFNT_Tag script_tag(GUNI_Script script) {
  GUNI_Range range;
  size_t n = 0;

  (void)guni_set_ranges(GUNI_PROPERTY_SCRIPT, (uint32_t)script, &range, 1, &n);
  return n ? gfnt_shape_script_of(&range.first, 1) : 0;
}

/**
 * The OpenType script of every character, and an item's edge where it changes. Two scripts of Unicode's that are one of
 * OpenType's are shaped together: Hiragana and Katakana, both `kana`, kern with each other.
 */
static GLAYINLINE_Result create_scripts(CreateState * cs) {
  size_t count = 0;

  // A call with no room reports the count it needs, with a limit error.
  (void)guni_script_items(cs->cps, cs->n, NULL, 0, &count);
  const GLAYINLINE_Allocator * allocator = cs->allocator;

  cs->scripts = ALLOC(cs->scripts, count);
  cs->script_of = cs->allocator->calloc_fn(cs->allocator->ctx, cs->n, sizeof *cs->script_of);
  if (!cs->scripts || !cs->script_of) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  if (guni_script_items(cs->cps, cs->n, cs->scripts, count, &count) != GUNI_OK) return GLAYINLINE_OK;
  for (size_t i = 0; i < count; i++) {
    const GUNI_ScriptItem * item = &cs->scripts[i];
    const size_t end = item->start + item->length;
    const GFNT_Tag tag = gfnt_shape_script_of(cs->cps + item->start, item->length);

    for (size_t c = item->start; c < end; c++) cs->script_of[c] = tag;
    for (size_t c = item->start; c < end;) {
      const size_t base = c++;
      while (c < end && guni_script(cs->cps[c]) == GUNI_SCRIPT_INHERITED) c++;
      if (c == base + 1 || guni_script(cs->cps[base]) != GUNI_SCRIPT_COMMON) continue;
      const GUNI_Script own = marks_script(cs->cps + base + 1, c - base - 1, item->script,
          i + 1 < count ? cs->scripts[i + 1].script : item->script);
      if (own == item->script) continue;
      for (size_t k = base; k < c; k++) cs->script_of[k] = script_tag(own);
    }
  }
  for (size_t c = 1; c < cs->n; c++) {
    if (cs->script_of[c] != cs->script_of[c - 1]) cs->edge[c] = true;
  }
  return GLAYINLINE_OK;
}

/** Bidirectional levels, vertical orientation, item edges and break opportunities. */
static GLAYINLINE_Result cut_emoji_presentation(CreateState * cs);

static GLAYINLINE_Result create_analyse(CreateState * cs) {
  const LI_TextSpan * spans = cs->spans;
  const size_t span_count = cs->span_count;
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;
  LI_Paragraph * p = cs->p;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  cs->levels = ALLOC(cs->levels, cs->n);
  cs->ori = ALLOC(cs->ori, cs->n);
  cs->edge = ALLOC(cs->edge, cs->n + 1);
  cs->opp = ALLOC(cs->opp, cs->n + 1);
  if (cs->emergency_breaks) {
    cs->emergency_opp = ALLOC(cs->emergency_opp, cs->n + 1);
  }
  if (cs->break_all) {
    cs->all_opp = ALLOC(cs->all_opp, cs->n + 1);
  }
  if (!cs->levels || !cs->ori || !cs->edge || !cs->opp
      || (cs->emergency_breaks && !cs->emergency_opp)
      || (cs->break_all && !cs->all_opp)) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for the paragraph");
    return r;
  }
  compose_characters(cs);
  if (!cs->n) {
    /* No characters, so nothing but the direction given says which way the one line reads. */
    p->para_level = options->direction == GFNT_BIDI_RTL
        && !(p->vertical && options->text_orientation == GLAYINLINE_ORIENT_UPRIGHT);
  }
  else {
    GUNI_BidiDirection dir = options->direction == GFNT_BIDI_RTL ? GUNI_BIDI_RTL
        : options->direction == GFNT_BIDI_AUTO ? GUNI_BIDI_AUTO : GUNI_BIDI_LTR;
    GUNI_BreakOptions bo;
    size_t break_count = 0;
    uint32_t * strong = NULL;
    GUNI_Result levelled;

    /* An upright span's characters count as strong left to right in the bidirectional algorithm (CSS
     * Writing Modes 4, 5.1): the algorithm is given "A", a strong left-to-right character, in their place. */
    if (p->vertical && p->mode != GLAYINLINE_WRITING_SIDEWAYS_RL && p->mode != GLAYINLINE_WRITING_SIDEWAYS_LR) {
      size_t sp = 0;

      for (size_t i = 0; i < cs->n; i++) {
        while (sp + 1 < span_count && cs->span_cp[sp + 1] <= i) {
          sp++;
        }
        if (!(cs->comb && cs->comb[i])
            && glayinline_lay_orientation_of(p, &spans[sp].style) != GLAYINLINE_ORIENT_UPRIGHT) {
          continue;
        }
        if (!strong) {
          strong = allocator->calloc_fn(allocator->ctx, cs->n, sizeof *strong);
          if (!strong) {
            return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
                "no memory for the bidirectional text");
          }
          memcpy(strong, cs->cps, cs->n * sizeof *strong);
        }
        strong[i] = 0x41;
      }
    }
    levelled = bidi_levels(cs, strong ? strong : cs->cps, dir);
    allocator->free_fn(allocator->ctx, strong);
    if (levelled == GUNI_ERR_OOM) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
          "no memory for the bidirectional text");
    }
    if (levelled != GUNI_OK) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE,
          "the text is too long for the bidirectional algorithm");
      return r;
    }
    if (p->vertical && options->text_orientation == GLAYINLINE_ORIENT_UPRIGHT
        && p->mode != GLAYINLINE_WRITING_SIDEWAYS_RL && p->mode != GLAYINLINE_WRITING_SIDEWAYS_LR) {
      // Upright text reads as left to right whatever its characters are (CSS Writing Modes).
      memset(cs->levels, 0, cs->n);
      p->para_level = 0;
    }
    if (p->vertical) {
      size_t sp = 0;

      for (size_t i = 0; i < cs->n; i++) {
        while (sp + 1 < span_count && cs->span_cp[sp + 1] <= i) {
          sp++;
        }
        if (i > 0 && (glayinline_lay_inherits_orientation(cs->cps[i]) || (cs->collapsed && cs->collapsed[i]))) {
          /* (A character that collapsing removed does not come between the two beside it.) */
          cs->ori[i] = cs->ori[i - 1];
        }
        else if (i > 0 && cs->cps[i] == 0x20 && cs->ori[i - 1] == ORI_SIDEWAYS && glayinline_lay_turned_script(cs->cps[i - 1])
            && glayinline_lay_orientation_of(p, &spans[sp].style) == GLAYINLINE_ORIENT_UPRIGHT) {
          cs->ori[i] = ORI_SIDEWAYS; /* a space is of the script of the word it follows, which lies on its side in upright text too */
        }
        else if (glayinline_lay_orientation_of(p, &spans[sp].style) == GLAYINLINE_ORIENT_MIXED_PANGO
            && (cs->cps[i] == 0x261D || (cs->cps[i] >= 0x2795 && cs->cps[i] <= 0x2797) || cs->cps[i] == 0x27B0
                || cs->cps[i] == 0x27BF)) {
          // Pango sets these emoji-like symbols with the text they follow.
          cs->ori[i] = i > 0 ? cs->ori[i - 1] : ORI_SIDEWAYS;
        }
        else if ((r = glayinline_lay_char_orientation(p, &spans[sp].style, cs->cps[i], p->cp_byte[i],
                      &cs->ori[i], error)) != GLAYINLINE_OK) {
          return r;
        }
        if (cs->comb && cs->comb[i]) {
          cs->ori[i] = ORI_UPRIGHT;   // a composition is one upright character
        }
      }
    }
    if ((r = create_scripts(cs)) != GLAYINLINE_OK) return r;
    for (size_t s = 0, before = 0; s < span_count; s++) {
      if (cs->span_cp[s] >= cs->n || cs->span_cp[s + 1] == cs->span_cp[s]) {
        continue;   // past the text, or empty: its edge is its successor's
      }
      // An item is cut at a span edge only where a shaping input changes.
      if (cs->span_cp[s] > 0 && shaping_inputs_equal(&spans[before].style, &spans[s].style)) {
        before = s;
        continue;
      }
      cs->edge[cs->span_cp[s]] = true;
      if (!baseline_equal(&spans[before].style, &spans[s].style)
          && (r = set_apart(p, cs->n, cs->span_cp[s], error)) != GLAYINLINE_OK) {
        return r;
      }
      before = s;
    }
    /* css-text-3 #boundary-shaping: shaping is broken at an inline box's edge where a margin, a border or padding is not zero, and at
     * both where its `vertical-align` is not the initial value. (An isolate's edges are below.) */
    for (size_t b = 0; b < options->box_count; b++) {
      const LI_InlineBox * box = &options->boxes[b];
      const bool moved = box->style.alignment != GLAYINLINE_ALIGNMENT_BASELINE
          || box->style.baseline_shift != GLAYINLINE_BASELINE_SHIFT_NONE;
      const size_t at[2] = {cp_at_box_start(cs, box->start), cp_at_span_edge(cs, box->end)};
      const bool broken[2] = {moved || box->edge_start || box->start_part || box->edge_start_cancels,
          moved || box->edge_end || box->end_part || box->edge_end_cancels};
      for (int side = 0; side < 2; side++) {
        if (!broken[side]) continue;
        cs->edge[at[side]] = true;
        if ((r = set_apart(p, cs->n, at[side], error)) != GLAYINLINE_OK) return r;
      }
    }
    for (size_t i = 1; i < cs->n; i++) {
      if (cs->levels[i] != cs->levels[i - 1] || (p->vertical && cs->ori[i] != cs->ori[i - 1])) {
        cs->edge[i] = true;
        /* Upright letters are apart from those that lie on their side. */
        if (p->vertical && cs->ori[i] != cs->ori[i - 1] && (r = set_apart(p, cs->n, i, error)) != GLAYINLINE_OK) return r;
      }
    }
    /* An isolate's edge, even between text at one level: its initiator or PDI goes back between the two runs when a
     * line is reordered, which keeps the isolate's content apart from what is beside it (UAX #9 BD13). */
    for (size_t k = 0; k < p->iso_count; k++) {
      if (p->iso_cp[k] > 0 && p->iso_cp[k] < cs->n) cs->edge[p->iso_cp[k]] = true;
      if ((r = set_apart(p, cs->n, p->iso_cp[k], error)) != GLAYINLINE_OK) return r;
    }
    for (size_t i = 0; cs->comb && i < cs->n; i++) {
      // A composition is one item, and the text on either side of it is another.
      if (cs->comb[i] == 1) {
        cs->edge[i] = true;
        if ((r = set_apart(p, cs->n, i, error)) != GLAYINLINE_OK) return r;
      }
      else if (cs->comb[i] == 2) {
        cs->edge[i] = false;
      }
      if (cs->comb[i] && (i + 1 == cs->n || cs->comb[i + 1] != 2)) {
        cs->edge[i + 1] = true;
        if ((r = set_apart(p, cs->n, i + 1, error)) != GLAYINLINE_OK) return r;
      }
    }
    if ((r = cut_emoji_presentation(cs)) != GLAYINLINE_OK) {
      return r;
    }
    cs->edge[0] = true;
    cs->edge[cs->n] = true;

    memset(&bo, 0, sizeof bo);
    bo.kind = GUNI_BREAK_LINE;
    /* Objects that take no part in breaking are left out of the text the breaks are found in, and each break found is
     * put back at the boundary before the objects that sat at it. */
    const uint32_t * bcps = cs->cps;
    size_t bn = cs->n;
    uint32_t * reduced = NULL;
    size_t * to_full = NULL;
    {
      size_t skipped = 0;
      bool * skip = NULL;
      bool glue = false;

      for (size_t s = 0; s < span_count; s++) {
        if (spans[s].style.inline_object && spans[s].style.inline_object->break_transparent
            && cs->span_cp[s] < cs->n && cs->span_cp[s + 1] == cs->span_cp[s] + 1) {
          if (!skip) skip = allocator->calloc_fn(allocator->ctx, cs->n, sizeof *skip);
          if (!skip) {
            return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
          }
          skip[cs->span_cp[s]] = true;
          skipped++;
        }
        else if (span_glue(cs, s)) {
          glue = true;
        }
      }
      if (cs->collapsed) {
        for (size_t i = 0; i < cs->n; i++) {
          if (!cs->collapsed[i] || (skip && skip[i])
              || glayinline_lay_ws_collapse(cs->p->cp_ws[i]) != GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD) continue;
          if (!skip) skip = allocator->calloc_fn(allocator->ctx, cs->n, sizeof *skip);
          if (!skip) {
            return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
          }
          skip[i] = true;
          skipped++;
        }
      }
      if (skipped || glue) {
        reduced = allocator->malloc_fn(allocator->ctx, (cs->n - skipped + 1) * sizeof *reduced);
        to_full = allocator->malloc_fn(allocator->ctx, (cs->n - skipped + 1) * sizeof *to_full);
        if (!reduced || !to_full) {
          allocator->free_fn(allocator->ctx, reduced);
          allocator->free_fn(allocator->ctx, to_full);
          allocator->free_fn(allocator->ctx, skip);
          return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
        }
        bn = 0;
        for (size_t i = 0; i <= cs->n; i++) {
          if (i == cs->n || !skip || !skip[i]) {
            to_full[bn] = i;   /* the boundary before this code point, before any object that precedes it */
            if (i < cs->n) reduced[bn] = cs->cps[i];
            if (i < cs->n) bn++;
          }
        }
        {
          size_t last = cs->n;
          while (skip && last > 0 && skip[last - 1]) last--;
          to_full[bn] = last;
        }
        for (size_t s = 0, b = 0; glue && s < span_count; s++) {
          if (span_glue(cs, s)) {
            while (b < bn && to_full[b] != cs->span_cp[s]) b++;
            if (b < bn) reduced[b] = 0xA0;
          }
        }
        /* The boundary before the objects that sit before reduced code point b is the one after the code point
         * before it: to_full[b] above is the boundary of b itself, so walk back over the skipped ones. */
        for (size_t b = 0; b < bn; b++) {
          size_t full = to_full[b];
          while (skip && full > 0 && skip[full - 1]) full--;
          to_full[b] = full;
        }
        bcps = reduced;
      }
      allocator->free_fn(allocator->ctx, skip);
    }
    /* break-all has the letters, numerals and dictionary-broken characters as ideographs (CSS Text 3, 5.2); the
     * stand-in is a mahjong tile, an ideograph that is not East Asian wide, so no rule for wide text joins in. */
    uint32_t * ideographs = NULL;
    if (cs->all_opp && bn) {
      ideographs = ALLOC(ideographs, bn);
      if (!ideographs) {
        allocator->free_fn(allocator->ctx, reduced);
        allocator->free_fn(allocator->ctx, to_full);
        return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
      }
      for (size_t i = 0; i < bn; i++) {
        const GUNI_LineBreak c = guni_line_break_resolve(guni_line_break(bcps[i]), guni_general_category(bcps[i]),
            GUNI_LINE_BREAK_NORMAL);

        ideographs[i] = c == GUNI_LB_ALPHABETIC || c == GUNI_LB_NUMERIC || c == GUNI_LB_COMPLEX_CONTEXT
            ? 0x1F000u : bcps[i];
      }
    }
    /* One pass for each way of breaking the boundaries are under. */
    bool used[BREAK_WAYS] = {false};
    for (size_t at = 0; at <= cs->n; at++) used[break_way(cs, at)] = true;
    /* `keep-hangul` has the Hangul script as AL (CSS Text 4, 6.1): the stand-in is a Latin letter. */
    uint32_t * letters = NULL;
    for (unsigned way = BREAK_KEEP_HANGUL; bn && !letters && way < BREAK_WAYS; way += BREAK_LETTERS) {
      if (!used[way]) continue;
      letters = ALLOC(letters, bn);
      if (!letters) {
        allocator->free_fn(allocator->ctx, ideographs);
        allocator->free_fn(allocator->ctx, reduced);
        allocator->free_fn(allocator->ctx, to_full);
        return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
      }
      for (size_t i = 0; i < bn; i++) letters[i] = guni_script(bcps[i]) == GUNI_SCRIPT_HANGUL ? 'a' : bcps[i];
    }
    for (unsigned way = 0; way < BREAK_WAYS; way++) {
      if (!used[way]) continue;
      const uint32_t * way_cps = way % BREAK_LETTERS == BREAK_KEEP_HANGUL && letters ? letters : bcps;
      bo.tailoring = (GUNI_LineBreakTailoring)(way / BREAK_LETTERS % GUNI_LINE_BREAK_TAILORING_COUNT);
      bo.writing_system = (GUNI_WritingSystem)(way / BREAK_LETTERS / GUNI_LINE_BREAK_TAILORING_COUNT);
      memset(&bo.provider, 0, sizeof bo.provider);
      if (options->sa_break_provider.sa_break_at && way % BREAK_LETTERS != BREAK_MANUAL) bo.provider = &options->sa_break_provider;
      (void)guni_break_all_codepoints(&bo, way_cps, bn, NULL, 0, &break_count);
      if (!break_count) continue;
      cs->allocator->free_fn(cs->allocator->ctx, cs->breaks);
      cs->breaks = ALLOC(cs->breaks, break_count);
      if (!cs->breaks) {
        allocator->free_fn(allocator->ctx, letters);
        allocator->free_fn(allocator->ctx, ideographs);
        allocator->free_fn(allocator->ctx, reduced);
        allocator->free_fn(allocator->ctx, to_full);
        r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
            "no memory for the paragraph");
        return r;
      }
      if (guni_break_all_codepoints(&bo, way_cps, bn, cs->breaks, break_count,
              &break_count) == GUNI_OK) {
        for (size_t i = 0; i < break_count; i++) {
          const size_t at = to_full && cs->breaks[i] <= bn ? to_full[cs->breaks[i]] : cs->breaks[i];

          if (at > cs->n || (at > 0 && at < cs->n && p->cp_byte[at] == p->cp_byte[at - 1])) continue;
          if (break_way(cs, at) == way) cs->opp[at] = true;
        }
      }
      if (ideographs) {
        size_t count = 0;

        (void)guni_break_all_codepoints(&bo, ideographs, bn, NULL, 0, &count);
        size_t * all = count ? ALLOC(all, count) : NULL;
        if (count && !all) {
          allocator->free_fn(allocator->ctx, letters);
          allocator->free_fn(allocator->ctx, ideographs);
          allocator->free_fn(allocator->ctx, reduced);
          allocator->free_fn(allocator->ctx, to_full);
          return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
        }
        if (count && guni_break_all_codepoints(&bo, ideographs, bn, all, count, &count) == GUNI_OK) {
          for (size_t i = 0; i < count; i++) {
            const size_t at = to_full && all[i] <= bn ? to_full[all[i]] : all[i];

            if (at <= cs->n && break_way(cs, at) == way) cs->all_opp[at] = true;
          }
        }
        allocator->free_fn(allocator->ctx, all);
      }
    }
    allocator->free_fn(allocator->ctx, letters);
    allocator->free_fn(allocator->ctx, ideographs);
    allocator->free_fn(allocator->ctx, reduced);
    allocator->free_fn(allocator->ctx, to_full);
    /* A line may end after a hyphen-minus that begins a word, before a letter. UAX #14 keeps them together (LB20a); CSS
     * Text leaves a character's line breaking class to the user agent, and both pinned browsers break here. They differ
     * about U+2010, which stays with its word. */
    for (size_t i = 1; i < cs->n; i++) {
      if (cs->cps[i - 1] != '-') continue;
      const uint32_t before = i > 1 ? cs->cps[i - 2] : 0x20;
      if (before != 0x20 && before != 0x09 && before != 0x0A && before != 0x2028 && before != 0x200B && before != 0xFFFC) continue;
      const GUNI_LineBreak c = guni_line_break_resolve(guni_line_break(cs->cps[i]), guni_general_category(cs->cps[i]),
          GUNI_LINE_BREAK_NORMAL);
      if (c == GUNI_LB_ALPHABETIC || c == GUNI_LB_HEBREW_LETTER) cs->opp[i] = true;
    }
    /* A join control after a space is in the space's grapheme cluster and shapes only what is beside it: a line still ends after the
     * space (UAX #14 LB18), and the control begins what is after it. */
    for (size_t i = 1; i < cs->n; i++) {
      if (cs->opp[i] && cs->cps[i - 1] == 0x20 && (cs->cps[i] == 0x200C || cs->cps[i] == 0x200D)) cs->edge[i] = true;
    }
    if (cs->emergency_breaks) {
      bo.kind = GUNI_BREAK_GRAPHEME;
      (void)guni_break_all_codepoints(&bo, cs->cps, cs->n, NULL, 0, &break_count);
      allocator->free_fn(allocator->ctx, cs->breaks);
      cs->breaks = NULL;
      if (break_count) {
        cs->breaks = ALLOC(cs->breaks, break_count);
        if (!cs->breaks) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
              "no memory for the paragraph");
          return r;
        }
        if (guni_break_all_codepoints(&bo, cs->cps, cs->n, cs->breaks, break_count,
                &break_count) == GUNI_OK) {
          for (size_t i = 0; i < break_count; i++) {
            if (cs->breaks[i] > 0 && cs->breaks[i] < cs->n
                && p->cp_byte[cs->breaks[i]] != p->cp_byte[cs->breaks[i] - 1]) {
              cs->emergency_opp[cs->breaks[i]] = true;
            }
          }
        }
      }
    }
  }
  return r;
}

/** Shape one U+FFFC that carries an inline-object descriptor: one run, one glyph, one unit. */
static GLAYINLINE_Result create_shape_object(CreateState * cs, size_t start, size_t end, size_t span,
    size_t * glyph_cap) {
  LI_Paragraph * p = cs->p;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;
  const LI_TextStyle * style = &cs->spans[span].style;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  const LI_InlineObject * object = style->inline_object;
  LI_TextStyle object_style = *style;
  PRun * run = &p->runs[p->run_count];
  PGlyph * glyph;
  Unit * unit;

  if (!glayinline_lay_glyphs_fit(p->glyph_count, 1)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, p->cp_byte[start], GFNT_GLYPH_NONE, "too many glyphs");
  }
  if (p->glyph_count == *glyph_cap) {
    size_t cap = *glyph_cap ? *glyph_cap * 2 : 64;
    PGlyph * bigger;
    while (cap <= p->glyph_count) cap *= 2;
    bigger = allocator->realloc_fn(allocator->ctx, p->glyphs, cap * sizeof *bigger);
    if (!bigger) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
          "no memory for the inline object glyph");
      return r;
    }
    p->glyphs = bigger;
    *glyph_cap = cap;
  }
  memset(run, 0, sizeof *run);
  run->span = span;
  run->level = cs->levels[start];
  run->orient = p->vertical ? GLAYINLINE_ORIENT_RUN_UPRIGHT : GLAYINLINE_ORIENT_RUN_HORIZONTAL;
  run->ascent = object->ascent;
  run->descent = object->descent;
  run->inline_ascent = run->exact_ascent = object->exact_ascent;
  run->inline_descent = run->exact_descent = object->exact_descent;
  run->line_height = object->exact_ascent + object->exact_descent;
  run->object = object;
  run->size = style->size;   /* an object has no face; the span's size, for anything relative to it */
  object_style.alignment = object->alignment;
  object_style.baseline_shift = object->baseline_shift;
  object_style.baseline_shift_value = object->baseline_shift_value;
  object_style.baseline_shift_exact = object->baseline_shift_exact;
  if (object->as_text) {
    const size_t first = glayinline_lay_first_face(style);

    run->face_index = (uint32_t)first;
    if ((r = glayinline_lay_face_size(p, style, first, style->faces[first], p->cp_byte[start], &run->size, &run->exact_size, error)) != GLAYINLINE_OK
        || (r = glayinline_lay_scale_metrics(p->allocator, style->faces[first], style, run, NULL, p->cp_byte[start], error)) != GLAYINLINE_OK) {
      return r;
    }
  }
  if (!glayinline_lay_set_inline_metrics(p, run, &object_style)) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, p->cp_byte[start], GFNT_GLYPH_NONE,
        "an inline object has invalid computed line metrics");
    return r;
  }
  glyph = &p->glyphs[p->glyph_count];
  memset(glyph, 0, sizeof *glyph);
  glyph->glyph = GFNT_GLYPH_NONE;
  glyph->cluster = (uint32_t)p->cp_byte[start];
  glyph->unit = p->unit_count;
  glyph->advance = object->advance;
  glyph->has_ink = false;
  unit = &p->units[p->unit_count++];
  memset(unit, 0, sizeof *unit);
  unit->rare = &glayinline_lay_no_rare;
  unit->cp_start = start;
  unit->cp_end = end;
  unit->run = p->run_count;
  unit->g_lo = p->glyph_count;
  unit->g_hi = p->glyph_count + 1;
  unit->object = true;
  unit->leader = glyph->leader = object->leader;
  if ((int64_t)object->advance + style->letter_spacing.steps < INT32_MIN
      || (int64_t)object->advance + style->letter_spacing.steps > INT32_MAX) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, p->cp_byte[start], GFNT_GLYPH_NONE,
        "an inline object advance exceeds the supported layout range");
    return r;
  }
  unit->width = (GFNT_F26Dot6)((int64_t)object->advance + style->letter_spacing.steps);
  unit->base_width = unit->width;
  unit->part = p->glyphs[p->glyph_count].part = object->advance_part;
  p->glyphs[p->glyph_count].advance = unit->width;
  p->glyphs[p->glyph_count].spacing = style->letter_spacing.steps;
  p->glyphs[p->glyph_count].spacing_part = object->leader ? 0 : style->letter_spacing.part;
  p->glyph_count++;
  p->run_count++;
  return r;
}

/** One span's share of a shaped run: its glyphs [lo, hi) as the shaper returned them, and its code points. */
typedef struct {
  size_t lo, hi;      // the shaper's glyph indices
  size_t span;
  size_t cp_lo, cp_hi; // the code points, in the whole text
} SpanPart;

/**
 * Cut a shaped run at the edges of the spans its glyphs start in, and put the parts in logical order
 * with the code points divided between them. A glyph that covers characters of the next span (a
 * ligature) stays with the span it starts in. Returns how many parts there are.
 */
static size_t split_by_span(const CreateState * cs, const GFNT_FaceRun * f, size_t item_start,
    size_t first_span, size_t run_lo, size_t run_hi, SpanPart * parts) {
  size_t n = 0;

  for (size_t g = 0; g < f->run.count; g++) {
    size_t cp = item_start + f->run.glyphs[g].cluster;
    size_t sp;

    if (cp < run_lo) cp = run_lo;
    sp = span_of(cs, first_span, cp);
    if (n && parts[n - 1].span == sp) {
      parts[n - 1].hi = g + 1;
      if (cp < parts[n - 1].cp_lo) parts[n - 1].cp_lo = cp;
      continue;
    }
    parts[n].lo = g;
    parts[n].hi = g + 1;
    parts[n].span = sp;
    parts[n].cp_lo = cp;
    n++;
  }
  // Logical order is by the code point each part starts at.
  for (size_t i = 1; i < n; i++) {
    SpanPart x = parts[i];
    size_t j = i;

    while (j > 0 && parts[j - 1].cp_lo > x.cp_lo) {
      parts[j] = parts[j - 1];
      j--;
    }
    parts[j] = x;
  }
  for (size_t i = 0; i < n; i++) {
    if (i == 0) parts[i].cp_lo = run_lo;
    parts[i].cp_hi = i + 1 < n ? parts[i + 1].cp_lo : run_hi;
  }
  return n;
}

/**
 * `font-variant-emoji`: where a span's faces draw in both presentations, a grapheme cluster that asks for one
 * (by the value, or by a selector of its own) is shaped apart from one that asks for the other or for none, so
 * each takes the faces in the order its presentation wants. A cluster asks by its first code point.
 */
static GLAYINLINE_Result cut_emoji_presentation(CreateState * cs) {
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  bool any = false;

  for (size_t s = 0; s < cs->span_count && !any; s++) {
    const LI_TextStyle * style = &cs->spans[s].style;

    if (style->inline_object || cs->span_cp[s] >= cs->span_cp[s + 1]
        || !(cs->options->presentation_provider.face_for || glayinline_lay_faces_mixed(style->faces, style->face_count))) {
      continue;
    }
    for (size_t i = cs->span_cp[s]; i < cs->span_cp[s + 1] && !any; i++) {
      bool in_text;

      any = glayinline_lay_emoji_selector(cs->cps, cs->n, i, style->font_variant_emoji, &in_text) != 0;
    }
  }
  if (!any) return GLAYINLINE_OK;

  GUNI_BreakOptions bo;
  size_t count = 0;
  size_t * breaks;

  memset(&bo, 0, sizeof bo);
  bo.kind = GUNI_BREAK_GRAPHEME;
  (void)guni_break_all_codepoints(&bo, cs->cps, cs->n, NULL, 0, &count);
  breaks = count ? allocator->malloc_fn(allocator->ctx, count * sizeof *breaks) : NULL;
  if (count && !breaks) {
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
  }
  if (count && guni_break_all_codepoints(&bo, cs->cps, cs->n, breaks, count, &count) == GUNI_OK) {
    uint32_t last = 0;
    size_t span = 0;

    for (size_t b = 0; b < count; b++) {
      const size_t at = breaks[b];
      uint32_t wanted = 0;

      if (at >= cs->n) break;
      while (span + 1 < cs->span_count && cs->span_cp[span + 1] <= at) span++;
      {
        const LI_TextStyle * style = &cs->spans[span].style;
        bool in_text;

        if (!style->inline_object && (cs->options->presentation_provider.face_for
                || glayinline_lay_faces_mixed(style->faces, style->face_count))) {
          wanted = glayinline_lay_emoji_selector(cs->cps, cs->n, at, style->font_variant_emoji, &in_text);
        }
      }
      if (at > 0 && wanted != last && !(cs->comb && cs->comb[at] == 2)) cs->edge[at] = true;   // not inside a composition
      last = wanted;
    }
  }
  allocator->free_fn(allocator->ctx, breaks);
  return GLAYINLINE_OK;
}

/** Shape every item into runs, glyphs and units. */
/** The most characters after a block ellipsis mark that the text before it is shaped with. */
#define MARK_CONTEXT_MAX 32

/**
 * The characters a block ellipsis mark displaced that the item [@p start, @p end), which stops at the mark, was shaped with
 * before the mark went in, to its word's end or MARK_CONTEXT_MAX: "shaping characters are still shaped as if the word
 * were not broken" (css-overflow-4, `block-ellipsis`), which is also what ::glayinline_layout_block_ellipsis_cut()
 * measured. 0 where the mark is not inside a word, or what follows it was another item. @p at receives where they begin.
 */
static size_t past_mark(const CreateState * cs, size_t span, size_t start, size_t end, size_t * at) {
  const LI_Paragraph * p = cs->p;
  const LI_ParagraphOptions * o = cs->options;
  size_t from = end, to;

  if (!o->block_ellipsis_box || end >= cs->n || p->cp_byte[end] != o->boxes[o->block_ellipsis_box - 1].start) return 0;
  while (from < cs->n && p->cp_byte[from] < o->boxes[o->block_ellipsis_box - 1].end) from++;
  if (from >= cs->n || cs->levels[from] != cs->levels[start] || (p->vertical && cs->ori[from] != cs->ori[start])) return 0;
  while (span + 1 < cs->span_count && cs->span_cp[span + 1] < end) span++;
  size_t after = span;
  while (after + 1 < cs->span_count && cs->span_cp[after + 1] <= from) after++;
  if (!shaping_inputs_equal(&cs->spans[span].style, &cs->spans[after].style)) return 0;
  const GFNT_Tag kept = gfnt_shape_script_of(cs->cps + start, end - start);
  for (to = from; to < cs->n && to - from < MARK_CONTEXT_MAX && (to == from || !cs->edge[to]); to++) {
    if (cs->cps[to] == 0x20 || (cs->cps[to] >= 0x09 && cs->cps[to] <= 0x0D)) break;
  }
  if (to == from || gfnt_shape_script_of(cs->cps + from, to - from) != kept) return 0;
  *at = from;
  return to - from;
}

/**
 * glayinline_lay_shape_collapsed() of @p n characters with @p more after them, which have no glyph in @p out. False
 * where the font joined some of the two in one cluster: then @p out is empty.
 */
static bool shape_before(const GFNT_Face * const * faces, size_t face_count, const uint32_t * cps, const bool * removed,
    size_t n, const uint32_t * after, const bool * after_removed, size_t more, const GFNT_ShapeOptions * so, GLAYINLINE_FontVariantEmoji value,
    uint32_t prefer, const GLAYINLINE_Allocator * allocator, GFNT_FaceRuns * out, GFNT_Result * result, GFNT_Error * error) {
  uint32_t * text = allocator->malloc_fn(allocator->ctx, (n + more) * sizeof *text);
  bool * gone = removed ? allocator->malloc_fn(allocator->ctx, (n + more) * sizeof *gone) : NULL;
  bool parted = false;

  if (!text || (removed && !gone)) {
    *result = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE, "no memory for the text round a mark");
  }
  else {
    memcpy(text, cps, n * sizeof *text);
    memcpy(text + n, after, more * sizeof *text);
    if (gone) {
      memcpy(gone, removed, n * sizeof *gone);
      memcpy(gone + n, after_removed, more * sizeof *gone);
    }
    *result = glayinline_lay_shape_collapsed(faces, face_count, text, gone, n + more, so, value, prefer, allocator, out, error);
  }
  allocator->free_fn(allocator->ctx, text);
  allocator->free_fn(allocator->ctx, gone);
  if (*result != GFNT_OK) return true;
  for (size_t k = 0; k < out->count && !parted; k++) {
    parted = out->runs[k].start == n;
    for (size_t g = 0; g < out->runs[k].run.count && !parted; g++) parted = out->runs[k].run.glyphs[g].cluster == n;
  }
  if (!parted) {
    gfnt_face_runs_free(out);
    memset(out, 0, sizeof *out);
    return false;
  }
  size_t runs = 0;
  for (size_t k = 0; k < out->count; k++) {
    GFNT_FaceRun f = out->runs[k];
    size_t kept = 0;
    if (f.start >= n) {
      gfnt_shaped_run_free(&f.run);
      continue;
    }
    for (size_t g = 0; g < f.run.count; g++) {
      if (f.run.glyphs[g].cluster < n) f.run.glyphs[kept++] = f.run.glyphs[g];
    }
    f.run.count = kept;
    if (f.length > n - f.start) f.length = n - f.start;
    out->runs[runs++] = f;
  }
  out->count = runs;
  return true;
}

static GLAYINLINE_Result create_shape(CreateState * cs) {
  const LI_TextSpan * spans = cs->spans;
  const size_t span_count = cs->span_count;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;
  LI_Paragraph * p = cs->p;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  if (cs->n) {
    // Count the face runs the items will give, so the arrays can be sized: an
    // item shapes into at most one run per code point.
    cs->total_runs = cs->n;
    p->runs = ALLOC(p->runs, cs->total_runs);
    p->units = ALLOC(p->units, cs->n + 1);
    if (!p->runs || !p->units) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
          "no memory for the paragraph");
      return r;
    }
  }
  {
    // The glyph array grows as items are shaped.
    size_t glyph_cap = 0;
    size_t span = 0;
    size_t shape_ids = 0;

    for (size_t start = 0; start < cs->n;) {
      size_t end = start + 1;
      GFNT_FaceRuns fr;
      GFNT_ShapeOptions so;
      GFNT_ShapeFeature * features;
      size_t feature_count;
      const LI_TextStyle * style;
      bool rtl;
      bool upright;
      bool rev;
      bool combined;
      GFNT_Tag item_script;
      uint16_t upem;
      const GFNT_Face * const * flist;
      size_t fcount;
      const GFNT_Face ** owned = NULL;

      while (end < cs->n && !cs->edge[end]) {
        end++;
      }
      while (span + 1 < span_count && cs->span_cp[span + 1] <= start) {
        span++;
      }
      style = &spans[span].style;
      if (end == start + 1 && cs->cps[start] == 0xFFFC && style->inline_object) {
        r = create_shape_object(cs, start, end, span, &glyph_cap);
        if (r != GLAYINLINE_OK) {
          return r;
        }
        start = end;
        continue;
      }
      flist = style->faces;
      fcount = style->face_count;
      upright = p->vertical && cs->ori[start] == ORI_UPRIGHT;
      combined = cs->comb && cs->comb[start] == 1;
      rtl = !upright && (cs->levels[start] & 1) != 0;
      rev = upright && !combined && (cs->levels[start] & 1) != 0;
      memset(&so, 0, sizeof so);
      glayinline_lay_shape_options(p, style, &so);
      so.direction = upright && !combined ? GFNT_DIRECTION_TTB
                             : rtl ? GFNT_DIRECTION_RTL : GFNT_DIRECTION_LTR;
      // A composition is one horizontal run that font fits into an em.
      so.combine_upright = combined;
      /* The paragraph's copy of the style has the ranges moved to the transformed text. */
      const LI_TextStyle * moved = &p->styles[span];
      features = glayinline_lay_cut_features(allocator, moved->features, moved->feature_count, cs->span_cp[span],
          start, end, &feature_count);
      if (moved->feature_count && !features) {
        r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
            "no memory for the features");
        return r;
      }
      so.features = features;
      so.feature_count = feature_count;
      glayinline_lay_shape_beside(cs->cps, cs->collapsed, p->apart, cs->n, start, end, &so);
      memset(&fr, 0, sizeof fr);
      item_script = so.script = cs->script_of[start];
      if (p->provider.font_for || p->presentation_provider.face_for) {
        owned = allocator->calloc_fn(allocator->ctx,
            style->face_count + PROVIDER_MAX, sizeof *owned);
        if (!owned) {
          allocator->free_fn(allocator->ctx, features);
          r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
              "no memory for the face list");
          return r;
        }
        memcpy(owned, style->faces, style->face_count * sizeof *owned);
        flist = owned;
        fcount = style->face_count;
        for (size_t c = start; c < end; c++) {
          bool mapped = false;
          const GFNT_Face * f;

          if (provider_skips(cs->cps[c])) {
            continue;
          }
          if (p->presentation_provider.face_for) {
            bool in_text;
            const uint32_t wanted = glayinline_lay_emoji_selector(cs->cps, cs->n, c, style->font_variant_emoji,
                &in_text);
            bool drawn = false;

            for (size_t k = 0; wanted && k < fcount && !drawn; k++) {
              drawn = glayinline_lay_face_maps(owned[k], cs->cps[c])
                  && glayinline_lay_face_is_color(owned[k]) == (wanted == 0xFE0F);
            }
            if (wanted && !drawn) {
              f = p->presentation_provider.face_for(p->presentation_provider.ctx, cs->cps[c], item_script,
                  style->language, style->face_count > 0 ? style->faces[glayinline_lay_first_face(style)] : NULL,
                  wanted == 0xFE0F ? GLAYINLINE_PRESENTATION_EMOJI : GLAYINLINE_PRESENTATION_TEXT);
              for (size_t k = 0; k < fcount && f; k++) {
                if (owned[k] == f) f = NULL;
              }
              if (f && fcount < style->face_count + PROVIDER_MAX) owned[fcount++] = f;
            }
          }
          for (size_t k = 0; k < fcount && !mapped; k++) {
            mapped = glayinline_lay_face_maps(owned[k], cs->cps[c]);
          }
          if (mapped || !p->provider.font_for) {
            continue;
          }
          f = p->provider.font_for(p->provider.ctx, cs->cps[c], item_script,
              style->language, style->face_count > 0 ? style->faces[glayinline_lay_first_face(style)] : NULL);
          if (!f) {
            continue;
          }
          for (size_t k = 0; k < fcount && f; k++) {
            if (owned[k] == f) {
              f = NULL;
            }
          }
          if (f && fcount < style->face_count + PROVIDER_MAX) {
            owned[fcount++] = f;
          }
        }
      }
      {
        GFNT_Error font_error;
        GFNT_Result shaped = GFNT_OK;
        const GFNT_Variation ** located = NULL;
        void * by_face = NULL;

        /* Faces the provider added have no entry in the style's per-face locations: they are at the
         * span's location, and font is given a list as long as the faces. */
        if (style->face_variations && fcount > style->face_count) {
          located = allocator->calloc_fn(allocator->ctx, fcount, sizeof *located);
          if (!located) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
                "no memory for the faces' locations");
          }
          else {
            for (size_t k = 0; k < fcount; k++) {
              located[k] = glayinline_lay_face_variation(style, k);
            }
            so.face_variations = located;
          }
        }
        if (r == GLAYINLINE_OK && moved->face_features) {
          /* A list per face of the list being shaped: the style's own, and the span's for a face added. */
          const GFNT_ShapeFeature ** lists = allocator->calloc_fn(allocator->ctx, fcount, sizeof *lists);
          size_t * counts = allocator->calloc_fn(allocator->ctx, fcount, sizeof *counts);
          const FeatureCut cut = {cs->span_cp[span], start, end};

          for (size_t k = 0; lists && counts && k < fcount; k++) {
            lists[k] = glayinline_lay_face_feature_list(moved, k, &counts[k]);
          }
          if (lists && counts) {
            by_face = glayinline_lay_map_feature_lists(allocator, lists, counts, fcount, cut_feature, &cut,
                &so.face_features, &so.face_feature_counts);
          }
          if (!by_face) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
                "no memory for the faces' features");
          }
          allocator->free_fn(allocator->ctx, lists);
          allocator->free_fn(allocator->ctx, counts);
        }
        if (r == GLAYINLINE_OK) {
          gfnt_error_clear(&font_error);
          bool in_text;
          const uint32_t prefer = glayinline_lay_emoji_selector(cs->cps, cs->n, start, style->font_variant_emoji,
              &in_text);

          const bool * removed = cs->collapsed ? cs->collapsed + start : NULL;
          size_t past = 0;
          // A composition is set in one face, the first that has all of it, whatever an earlier one has of it.
          const size_t of_all = combined ? face_for_all(flist, fcount, cs->cps, start, end) : 0;
          const size_t from = of_all < fcount ? of_all : 0;

          if (from && so.face_variations) so.face_variations += from;
          if (from && so.face_features) {
            so.face_features += from;
            so.face_feature_counts += from;
          }
          const size_t more = upright || combined ? 0 : past_mark(cs, span, start, end, &past);
          const uint32_t * text = cs->cps + start;
          uint8_t * inner = combined ? allocator->calloc_fn(allocator->ctx, end - start, 1) : NULL;
          uint32_t * mirrored = NULL;
          bool mixed = false;

          if (combined) {
            const GUNI_Result levelled = inner ? composition_levels(cs, span, start, end, inner) : GUNI_ERR_OOM;

            for (size_t c = 1; levelled == GUNI_OK && c < end - start; c++) mixed = mixed || ((inner[c] ^ inner[0]) & 1);
            /* Text of both directions is shaped right to left, as Arabic letters join, and put in order afterwards. */
            if (levelled == GUNI_OK) so.direction = mixed || (inner[0] & 1) ? GFNT_DIRECTION_RTL : GFNT_DIRECTION_LTR;
            if (mixed) mirrored = allocator->calloc_fn(allocator->ctx, end - start, sizeof *mirrored);
            for (size_t c = 0; mirrored && c < end - start; c++) mirrored[c] = inner[c] & 1 ? text[c] : guni_bidi_mirror(text[c]);
            if (mirrored) text = mirrored;
            if (levelled != GUNI_OK || (mixed && !mirrored)) {
              r = levelled == GUNI_OK || levelled == GUNI_ERR_OOM
                  ? glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for a composition")
                  : glayinline_error_set(error, GLAYINLINE_ERR_INTERNAL, 0, GFNT_GLYPH_NONE, "could not order a composition");
            }
          }
          if (r == GLAYINLINE_OK && (!more || !shape_before(flist, fcount, cs->cps + start, removed, end - start, cs->cps + past,
                           cs->collapsed ? cs->collapsed + past : NULL, more, &so, style->font_variant_emoji, prefer, allocator, &fr,
                           &shaped, &font_error))) {
            shaped = glayinline_lay_shape_collapsed(flist + from, fcount - from, text, removed, end - start, &so,
                style->font_variant_emoji, prefer, allocator, &fr, &font_error);
          }
          for (size_t k = 0; from && shaped == GFNT_OK && k < fr.count; k++) fr.runs[k].face += from;
          if (r == GLAYINLINE_OK) {
            r = shaped == GFNT_OK ? GLAYINLINE_OK
                                  : glayinline_lay_error_font(error, shaped, &font_error,
                                        p->cp_byte ? p->cp_byte[start] : 0, "could not shape an item of the text");
          }
          if (r == GLAYINLINE_OK && mixed && fr.count == 1
              && (r = order_composition(allocator, &fr.runs[0].run, inner, end - start, error)) != GLAYINLINE_OK) {
            gfnt_face_runs_free(&fr);
          }
          allocator->free_fn(allocator->ctx, mirrored);
          allocator->free_fn(allocator->ctx, inner);
        }
        allocator->free_fn(allocator->ctx, located);
        allocator->free_fn(allocator->ctx, by_face);
      }
      allocator->free_fn(allocator->ctx, features);
      if (r != GLAYINLINE_OK) {
        allocator->free_fn(allocator->ctx, owned);
        owned = NULL;
        return r;
      }
      if (combined && fr.count != 1) {
        gfnt_face_runs_free(&fr);
        allocator->free_fn(allocator->ctx, owned);
        return glayinline_error_set(error, GLAYINLINE_ERR_INTERNAL, 0, GFNT_GLYPH_NONE,
            "a composition was shaped as more than one face run");
      }
      // The face runs come back in visual order; take them in logical order.
      for (size_t k = 0; k < fr.count && r == GLAYINLINE_OK; k++) {
        const GFNT_FaceRun * f = &fr.runs[rtl ? fr.count - 1 - k : k];
        const size_t count = f->run.count;
        const size_t run_cp = start + f->start;
        // The item may cover several spans (their shaping inputs are the same): the run is cut at
        // each, so each span's glyphs have the span's own metrics and spacing.
        SpanPart one = {0, count, span, run_cp, run_cp + f->length};
        SpanPart * parts = &one;
        size_t part_count = 1;
        SpanPart * grown_parts = NULL;

        if (!glayinline_lay_glyphs_fit(p->glyph_count, count)) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "too many glyphs");
          break;
        }
        if (p->glyph_count + count > glyph_cap) {
          size_t cap = glyph_cap ? glyph_cap * 2 : 64;
          PGlyph * bigger;

          while (cap < p->glyph_count + count) {
            cap *= 2;
          }
          bigger = allocator->realloc_fn(allocator->ctx, p->glyphs,
              cap * sizeof *bigger);
          if (!bigger) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
                "no memory for the glyphs");
            break;
          }
          p->glyphs = bigger;
          glyph_cap = cap;
        }
        if (span + 1 < span_count && cs->span_cp[span + 1] < end && count > 0) {
          grown_parts = allocator->calloc_fn(allocator->ctx, count, sizeof *grown_parts);
          if (!grown_parts) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
                "no memory for the glyphs");
            break;
          }
          part_count = split_by_span(cs, f, start, span, run_cp, run_cp + f->length, grown_parts);
          parts = grown_parts;
        }
        shape_ids++;
        for (size_t q = 0; q < part_count && r == GLAYINLINE_OK; q++) {
          const SpanPart * part = &parts[q];
          const LI_TextStyle * pstyle = &spans[part->span].style;
          GFNT_FaceRun sub = *f;
          GFNT_F16Dot16 scale;
          PRun * pr;

          if (p->run_count >= cs->total_runs) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_INTERNAL, 0, GFNT_GLYPH_NONE,
                "more face runs than characters");
            break;
          }
          // The part's glyphs are [lo, hi) of the shaped run; as stored they are [pl, pl + n).
          const size_t n = part->hi - part->lo;
          const size_t pl = rev ? count - part->hi : part->lo;

          sub.run.glyphs = f->run.glyphs + part->lo;
          sub.run.count = n;
          sub.start = part->cp_lo - start;
          sub.length = part->cp_hi - part->cp_lo;
          pr = &p->runs[p->run_count];
          memset(pr, 0, sizeof *pr);
          pr->face = flist[f->face];
          pr->span = part->span;
          pr->face_index = f->face;
          pr->level = cs->levels[start];
          pr->orient = p->vertical ? (upright ? GLAYINLINE_ORIENT_RUN_UPRIGHT : GLAYINLINE_ORIENT_RUN_CW)
                                   : GLAYINLINE_ORIENT_RUN_HORIZONTAL;
          pr->small_caps_scale = f->run.small_caps_scale;
          pr->position_scale = f->run.position_scale;
          pr->combined = combined;
          pr->script = item_script;
          pr->shape_id = shape_ids;
          pr->combine_scale = combined ? f->run.combine_scale : 0;
          upem = 0;
          if ((r = glayinline_lay_face_size(p, pstyle, f->face, pr->face, p->cp_byte[start], &pr->size, &pr->exact_size, error))
                  != GLAYINLINE_OK
              || (r = glayinline_lay_scale_metrics(p->allocator, pr->face, pstyle, pr, &upem, p->cp_byte[start], error))
              != GLAYINLINE_OK) {
            break;
          }
          if (!glayinline_lay_set_inline_metrics(p, pr, pstyle)) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
                "a span has an invalid line-height or vertical alignment");
            break;
          }
          if ((r = glayinline_lay_take_first_bounds(p, pr, pstyle, p->cp_byte[start], error)) != GLAYINLINE_OK) break;
          scale = (GFNT_F16Dot16)(((int64_t)pr->size * 1024 + upem / 2) / upem);
          for (size_t g = 0; g < n; g++) {
            // Upright text at an odd level is stored the way a right-to-left run is: visually.
            const GFNT_ShapedGlyph * sg = &f->run.glyphs[rev ? count - 1 - (pl + g) : pl + g];
            PGlyph * pg = &p->glyphs[p->glyph_count + pl + g];
            size_t cp = start + sg->cluster;

            if (r == GLAYINLINE_OK) {
              r = glayinline_lay_take_glyph(pg, sg, pr, pstyle, upem, scale, upright && !combined, allocator);
              if (r != GLAYINLINE_OK) {
                r = glayinline_error_set(error, r, 0, GFNT_GLYPH_NONE,
                    "no memory for a glyph's outline");
              }
            }
            else {
              memset(pg, 0, sizeof *pg);
              pg->glyph = sg->glyph;
            }
            pg->cluster = (uint32_t)p->cp_byte[cp < cs->n ? cp : cs->n];
          }
          if (combined && r == GLAYINLINE_OK) {
            compose_glyphs(&p->glyphs[p->glyph_count + pl], n, pr);
          }
          {
            // Not `r = `: an out-of-memory in a glyph's outline above would be lost,
            // and the glyphs after it would be left without their ink flag.
            GLAYINLINE_Result units = add_units(p, &sub, start, rtl || rev, rev, combined, p->run_count,
                p->glyph_count + pl, cs->cps, error);

            if (r == GLAYINLINE_OK) {
              r = units;
            }
          }
          p->run_count++;
        }
        allocator->free_fn(allocator->ctx, grown_parts);
        p->glyph_count += count;
      }
      gfnt_face_runs_free(&fr);
      allocator->free_fn(allocator->ctx, owned);
      if (r != GLAYINLINE_OK) {
        return r;
      }
      start = end;
    }
  }
  /* The runs were given room for one a code point and the glyphs grew by doubling; the paragraph is held, so give back the rest. */
  if (r == GLAYINLINE_OK && cs->n) {
    PRun * runs = allocator->realloc_fn(allocator->ctx, p->runs, (p->run_count ? p->run_count : 1) * sizeof *runs);
    PGlyph * glyphs = NULL;

    if (runs) {
      p->runs = runs;
      glyphs = p->glyph_count ? allocator->realloc_fn(allocator->ctx, p->glyphs, p->glyph_count * sizeof *glyphs) : p->glyphs;
    }
    if (glyphs) {
      p->glyphs = glyphs;
    }
    if (!runs || (p->glyph_count && !glyphs)) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
    }
  }
  return r;
}

/**
 * The ideographic advance of every span (CSS Values 4 6.1.1, the ic unit): the advance of U+6C34 in the first
 * face of the span's list that maps it, upright in a vertical paragraph, or the span's size if none does.
 */
static GLAYINLINE_Result measure_ic(LI_Paragraph * p, GLAYINLINE_Error * error) {
  for (size_t i = 0; i < p->span_count; i++) {
    const uint32_t water = 0x6C34;
    p->ideographic_advance[i] = 0;
    for (size_t k = 0; k < p->styles[i].face_count; k++) {
      PGlyph g[ELL_GLYPHS];
      size_t count = 0;
      GFNT_F26Dot6 width = 0;
      PRun run;
      GLAYINLINE_Result r;

      if (!glayinline_lay_face_maps(p->styles[i].faces[k], water)) {
        continue;
      }
      r = glayinline_lay_shape_string_face(p, i, k, 0, &water, 1, g, &count, &width, &run,
          p->vertical ? GLAYINLINE_ORIENT_RUN_UPRIGHT : GLAYINLINE_ORIENT_RUN_HORIZONTAL, -1, ELL_GLYPHS, error);
      if (r != GLAYINLINE_OK) {
        return r;
      }
      if (width > 0) {
        p->ideographic_advance[i] = width;
      }
      break;
    }
  }
  return GLAYINLINE_OK;
}

/**
 * What each full-width mark gives up where `text-spacing-trim` sets it half-width, and how far its ink moves back along
 * the line for it: the difference its face's `halt` makes, or `vhal` where the mark is upright in vertical text. A mark
 * the face has no half-width form of gives up nothing.
 */
static GLAYINLINE_Result measure_halves(LI_Paragraph * p, GLAYINLINE_Error * error) {
  struct {
    bool set;
    uint32_t cp;
    size_t span, face;
    uint8_t orient;
    GFNT_F26Dot6 trim, shift;
  } seen[16] = {0};

  for (size_t i = 0; i < p->unit_count; i++) {
    Unit * u = &p->units[i];
    if (!glayinline_lay_text_spacing_fullwidth(p, u)) continue;
    const PRun * run = &p->runs[u->run];
    const uint32_t cp = glayinline_lay_text_spacing_cp(p, u);
    const size_t at = (cp ^ run->span ^ run->face_index) % (sizeof seen / sizeof seen[0]);

    if (!seen[at].set || seen[at].cp != cp || seen[at].span != run->span || seen[at].face != run->face_index
        || seen[at].orient != run->orient) {
      const bool upright = run->orient == GLAYINLINE_ORIENT_RUN_UPRIGHT;
      PGlyph g[2] = {{0}, {0}};
      GFNT_F26Dot6 width[2] = {0, 0};
      size_t count[2] = {0, 0};

      for (size_t k = 0; k < 2; k++) {
        const GFNT_Tag half = upright ? GFNT_TAG('v', 'h', 'a', 'l') : GFNT_TAG('h', 'a', 'l', 't');
        PRun scratch;
        const GLAYINLINE_Result r = glayinline_lay_shape_string_face(p, run->span, run->face_index,
            k ? half : GFNT_TAG('k', 'e', 'r', 'n'), &cp, 1, &g[k], &count[k], &width[k], &scratch, run->orient, 0, 1, error);
        if (r != GLAYINLINE_OK) return r;
      }
      seen[at].set = true;
      seen[at].cp = cp;
      seen[at].span = run->span;
      seen[at].face = run->face_index;
      seen[at].orient = run->orient;
      seen[at].trim = seen[at].shift = 0;
      if (count[0] == 1 && count[1] == 1 && width[1] < width[0] && width[1] >= 0) {
        seen[at].trim = width[0] - width[1];
        seen[at].shift = upright ? g[1].dy - g[0].dy : g[0].dx - g[1].dx;
      }
    }
    LI_SET_RARE(p, u, half_trim, seen[at].trim);
    LI_SET_RARE(p, u, half_shift, seen[at].shift);
  }
  return GLAYINLINE_OK;
}

/** Whether @p cp is a character an atomic inline is not parted from (InlineObject::break_keeps_glue). */
static bool holds_atomic(uint32_t cp) {
  const GUNI_LineBreak c = guni_line_break(cp);
  return c == GUNI_LB_WORD_JOINER || c == GUNI_LB_ZWJ || (c == GUNI_LB_GLUE && cp != 0x00A0);
}

/** Whether the text before @p i ends in such a character, past the combining marks it has (UAX #14, LB9). */
static bool holds_atomic_before(const CreateState * cs, size_t i) {
  while (i > 0 && guni_line_break(cs->cps[i - 1]) == GUNI_LB_COMBINING_MARK) i--;
  return i > 0 && holds_atomic(cs->cps[i - 1]);
}

/** Put the break opportunities, collapsed spaces and hard breaks onto the units. */
static GLAYINLINE_Result create_units(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  BlankGlyph blank = {0};
  size_t kept = SIZE_MAX;   // the last unit so far that did not collapse away
  GLAYINLINE_Result r = measure_ic(p, cs->error);

  if (r == GLAYINLINE_OK) r = measure_halves(p, cs->error);

  if (r != GLAYINLINE_OK) {
    return r;
  }
  for (size_t i = 1; i < p->unit_count; i++) {
    // Where the font says a cut would change the shaping, between two units it shaped together.
    Unit * u = &p->units[i];
    const PRun * here = &p->runs[u->run], * before = &p->runs[p->units[i - 1].run];

    if (here->shape_id && here->shape_id == before->shape_id && !u->object && !u->tab) {
      for (size_t g = u->g_lo; g < u->g_hi && !u->unsafe_before; g++) {
        u->unsafe_before = p->glyphs[g].unsafe;
      }
    }
  }

  {
    // Where a line may and must break, onto the units.
    /* Discarded white space at the end of the text stays on the last line: the break the text ends with is after it,
     * not after the last character kept. */
    size_t kept_end = cs->n;
    while (cs->collapsed && kept_end > 0 && cs->collapsed[kept_end - 1]
        && glayinline_lay_ws_collapse(p->cp_ws[kept_end - 1]) == GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD) kept_end--;
    for (size_t i = 0; i < p->unit_count; i++) {
      Unit * u = &p->units[i];
      /* A joiner or another default ignorable shapes into the cluster before it, a forced break's too; the break is what
       * that cluster ends in. */
      size_t end = u->cp_end;
      while (end - 1 > u->cp_start && guni_has_property(cs->cps[end - 1], GUNI_PROP_DEFAULT_IGNORABLE_CODE_POINT)) end--;
      uint32_t last = cs->cps[end - 1];
      const bool in_tail = kept_end < cs->n && u->cp_end >= kept_end && u->cp_end < cs->n;

      u->opportunity = !in_tail && cs->opp[u->cp_end];
      u->emergency = !in_tail && cs->emergency_opp && cs->emergency_opp[u->cp_end];
      if (cs->collapsed && u->cp_start < cs->n && cs->collapsed[u->cp_start]) {
        bool all_collapsed = !u->combined;

        for (size_t c = u->cp_start; c < u->cp_end; c++) {
          all_collapsed = all_collapsed && cs->collapsed[c];
        }
        if (all_collapsed) {
          take_away(p, u);
          /* White space that collapses into what is before it "retains its soft wrap opportunity" (CSS Text 4, 4.3.1),
           * and a box that begins with it begins before the break. Both browsers do so where a box that holds a
           * positioned one has white space removed at a segment break; for a collapsed space alone Firefox does and
           * Chromium only where a positioned box comes first, so the text decides. */
          u->opportunity = kept != SIZE_MAX && p->units[kept].space && p->units[kept].opportunity
              && content_box_at(cs->options, p->cp_byte[u->cp_start]);
          u->emergency = false;
        }
      }
      if (cs->collapsed && u->space && u->cp_start < cs->n && !cs->collapsed[u->cp_start]
          && glayinline_lay_spaces_collapse(glayinline_lay_unit_collapse(p, u))) {
        u->opportunity = true;
      }
      if (cs->removed_break && u->cp_end && cs->removed_break[u->cp_end - 1]) {
        u->opportunity = true;
      }
      if (glayinline_lay_unit_collapse(p, u) == GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES && u->space) {
        u->opportunity = true;
      }
      const GLAYINLINE_TextRules * rules = glayinline_lay_unit_rules(p, u);
      const GUNI_LineBreakTailoring letters = rules->line_break == GLAYINLINE_LINE_BREAK_STRICT
          ? GUNI_LINE_BREAK_STRICT : GUNI_LINE_BREAK_NORMAL;

      const GLAYINLINE_TextRules * cut = glayinline_lay_cut_rules(p, u);

      u->emergency = u->emergency && glayinline_lay_rules_emergency(cut);
      if (cut->word_break == GLAYINLINE_WORD_BREAK_BREAK_ALL && u->emergency
          && u->cp_end < cs->n
          && ((glayinline_lay_word_break_letter(cs->cps[u->cp_start], letters) // the cluster's base, not a mark after it
                  && glayinline_lay_word_break_letter(cs->cps[u->cp_end], letters))
              || (cs->all_opp && cs->all_opp[u->cp_end]))) {
        u->opportunity = true;
      }
      /* break-all has its opportunities now: it breaks nowhere else to stop an overflow, which only `overflow-wrap`
       * (and `word-break: break-word`) may (CSS Text 3, 5.2 and 5.5). */
      if (cut->overflow_wrap == GLAYINLINE_OVERFLOW_WRAP_NORMAL && cut->word_break != GLAYINLINE_WORD_BREAK_BREAK_WORD) {
        u->emergency = false;
      }
      if (rules->word_break == GLAYINLINE_WORD_BREAK_KEEP_ALL
          && rules->line_break != GLAYINLINE_LINE_BREAK_ANYWHERE && u->cp_end < cs->n
          && glayinline_lay_keep_all_pair(cs->cps[u->cp_end - 1], cs->cps[u->cp_end], letters)) {
        u->opportunity = false;
      }
      /* A leader is broken before, never after (css-content-3 5): the content after it goes where it does. */
      if (u->leader) u->opportunity = false;
      else if (u->cp_end < cs->n) {
        const LI_InlineObject * next = NULL;
        for (size_t s = span_of(cs, 0, u->cp_end) + 1; s-- && cs->span_cp[s] == u->cp_end;) {
          if (cs->spans[s].length) {
            next = cs->spans[s].style.inline_object;
            break;
          }
        }
        if (next && next->leader && !(p->cp_ws[u->cp_end] & GLAYINLINE_WS_NO_WRAP)) u->opportunity = true;
      }
      u->hard = glayinline_lay_hard_break(glayinline_lay_ws_collapse(p->cp_ws[end - 1]), last)
          && !(last == 0x0D && u->cp_end < cs->n && glayinline_lay_css_segment_break(cs->cps[u->cp_end]));
      if (u->hard) {
        p->any_hard = true;
        /* A kept segment break ends the line and is nothing else: no advance, whatever the font has for it. */
        u->width = u->base_width = 0;
        u->part = 0;
        for (size_t g = u->g_lo; g < u->g_hi; g++) no_advance(&p->glyphs[g]);
      }
      /* The first half of a CR LF is no break of its own, and no more to be seen than the second. */
      /* A vertical tab, a form feed and a next line break the line too and keep their glyph: of the control characters,
         CSS Text 4.1 has only the tab, the line feed, the carriage return and what forms a segment break invisible. */
      if (u->tab || (u->hard && last != 0x0B && last != 0x0C && last != 0x85) || u->collapsed_away
          || (last == 0x0D && glayinline_lay_hard_break(glayinline_lay_ws_collapse(p->cp_ws[end - 1]), last))) {
        if ((r = blank_unit(p, u, &blank)) != GLAYINLINE_OK) {
          return glayinline_error_set(cs->error, r, 0, GFNT_GLYPH_NONE, "no memory for the space's outline");
        }
      }
      if (u->object) {
        const LI_InlineObject * object = p->runs[u->run].object;
        u->opportunity = u->opportunity || (object->break_after
            && !(object->break_keeps_glue && u->cp_end < cs->n && holds_atomic(cs->cps[u->cp_end])));
        if (object->break_glue) {
          u->emergency = false;
          if (i > 0) p->units[i - 1].emergency = false;
        }
        if (u->cp_start && i > 0) {
          const LI_InlineObject * before = p->units[i - 1].object ? p->runs[p->units[i - 1].run].object : NULL;
          p->units[i - 1].opportunity = p->units[i - 1].opportunity || (object->break_before && !(before && before->break_glue)
              && !(object->break_keeps_glue && holds_atomic_before(cs, u->cp_start)));
        }
      }
      if (!u->collapsed_away) kept = i;
    }
    /* A line does not end between an object and white space that it may end after, as between text and
       such a space (UAX 14, LB7): it hangs on the object's line, and would be a line of its own that shows nothing. */
    for (size_t i = 1; i < p->unit_count; i++) {
      const Unit * space = &p->units[i];

      if (p->units[i - 1].object && space->space && !space->hard && (space->opportunity || i + 1 == p->unit_count)) {
        p->units[i - 1].opportunity = false;
      }
    }
    for (size_t i = 1; i < p->unit_count; i++) {
      /* White space that was collapsed away is not between the two: it has the gap, which a line has that has both. */
      const size_t before = p->units[i].collapsed_away ? SIZE_MAX : glayinline_lay_adjoins(p, i);

      p->units[i - 1].autospace_after = before == SIZE_MAX ? 0 : glayinline_lay_autospace_boundary(p, &p->units[before], &p->units[i]);
    }
    // text-autospace: replace. The space is the gap, so its advance is the gap and nothing else (not the
    // space's own advance or word spacing: it is not there).
    for (size_t i = 2; i < p->unit_count; i++) {
      Unit * space = &p->units[i - 1];
      const GFNT_F26Dot6 gap = glayinline_lay_autospace_replace(p, &p->units[i - 2], space, &p->units[i]);

      if (gap > 0 && space->g_hi > space->g_lo) {
        for (size_t g = space->g_lo; g < space->g_hi; g++) no_advance(&p->glyphs[g]);
        p->glyphs[space->g_lo].advance = gap;
        space->width = space->base_width = gap;
        space->part = 0;
        space->replaced = true;
      }
    }
  }
  return r;
}

static GFNT_F26Dot6 saturate26(int64_t v) {
  return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)v;
}

static bool box_holds_unit(const PBox * box, size_t unit) {
  return box->first && unit + 1 >= box->first && unit + 1 <= box->last;
}

/**
 * Whether a box around an empty one starts its text at unit @p unit, which is after the first one: @p path is those
 * boxes, outermost first. The innermost that holds the unit decides, as one that holds the unit before too is inside
 * boxes that all do.
 */
static bool opens_around(const LI_Paragraph * p, const size_t * path, size_t depth, size_t unit) {
  size_t lo = 0, hi = depth;   // the boxes that reach the unit come first
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (p->boxes[path[mid] - 1].last > unit) lo = mid + 1;
    else hi = mid;
  }
  if (!lo) return false;
  const PBox * box = &p->boxes[path[lo - 1] - 1];
  return box_holds_unit(box, unit) && !box_holds_unit(box, unit - 1);
}

/** What the boxes that go on to a next line take there and leave on the line before, once each empty box has its place. */
static void set_going(LI_Paragraph * p) {
  for (size_t g = 0; g < p->going_count; g++) {
    BoxGoing * going = &p->going[g];
    Unit * unit = &p->units[going->unit];
    int64_t left = 0, left_part = 0;   // of what stands after the unit, that a line that ends at it is without

    going->empty_hi = going->unit + 1 < p->unit_count ? p->units[going->unit + 1].rare->empty_lo : p->trail_empty_lo;
    going->empty_lo = going->empty_hi;
    while (going->empty_lo > unit->rare->empty_lo && p->empties[going->empty_lo - 1].after
        && p->boxes[p->empties[going->empty_lo - 1].box].goes_on) going->empty_lo--;
    for (size_t e = going->empty_lo; e < going->empty_hi; e++) {
      const PBox * box = &p->boxes[p->empties[e].box];
      going->empty_width += (int64_t)box->edge_start + box->edge_end;
      going->empty_part += (int64_t)box->start_part + box->end_part;
    }
    going->width = left = going->empty_width;
    going->part = left_part = going->empty_part;
    unit->box_edge = false;
    for (size_t b = going->inner; b; b = b == going->outer ? 0 : p->boxes[b - 1].parent) {
      PBox * box = &p->boxes[b - 1];
      box->continues = true;
      going->width += (int64_t)box->edge_end + (box->clone ? box->edge_start : 0);
      going->part += (int64_t)box->end_part + (box->clone ? box->start_part : 0);
      if (box->clone) continue;
      left += box->edge_end;
      left_part += box->end_part;
    }
    /* A line may start at white space that collapsed away before the text, whatever box that is in: at its lead, not its own. */
    size_t text = going->unit + 1;
    while (text + 1 < p->unit_count && p->units[text + 1].rare->going == g + 1) text++;
    const int64_t lead = p->units[text].rare->line_lead + going->width;
    const int64_t lead_part = p->edge_parts ? p->edge_parts[text].lead + going->part : 0;
    for (size_t u = going->unit + 1; u <= text; u++) {
      LI_SET_RARE(p, &p->units[u], line_lead, saturate26(lead));
      if (p->edge_parts) p->edge_parts[u].lead = lead_part;
    }
    /* Edges after a space that hangs are not in a line's trail: glayinline_lay_going_after() has them. */
    if (unit->space && glayinline_lay_spaces_hang(p, unit)) continue;
    LI_SET_RARE(p, unit, line_trail, saturate26(unit->rare->line_trail - left));
    if (p->edge_parts) p->edge_parts[going->unit].trail -= left_part;
  }
  for (size_t b = 0; p->going_count && b < p->box_count; b++) {
    const PBox * box = &p->boxes[b];
    if (!box->first) continue;
    if (box->start_edged) p->units[box->first - 1].box_edge = true;
    if (box->end_edged && (!box->continues || box->clone)) p->units[box->last - 1].box_edge = true;
  }
}

int64_t glayinline_lay_going_after(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, int64_t * part) {
  const BoxGoing * going = glayinline_lay_going(p, end);
  int64_t width;

  *part = 0;
  if (!going || end <= start || going->unit < hang_from) return 0;
  width = going->empty_width;
  *part = going->empty_part;
  for (size_t b = going->inner; b; b = b == going->outer ? 0 : p->boxes[b - 1].parent) {
    const PBox * box = &p->boxes[b - 1];
    /* A cloned box's is on the line too, once: in the trail of its text, where it has any that does not hang. */
    if (box->clone && !(hang_from > start && box->first <= hang_from)) continue;
    width += box->edge_end;
    *part += box->end_part;
  }
  return width;
}

int64_t glayinline_lay_hung_edges(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, int64_t * part) {
  int64_t width = 0;

  *part = 0;
  if (hang_from >= end) return 0;
  for (size_t j = hang_from; j < end; j++) {
    width += (int64_t)p->units[j].rare->edge_before + p->units[j].rare->edge_after;
    /* The end of a cloned box with text before what hangs is in that text's line_trail. */
    for (size_t b = p->runs[p->units[j].run].box; b && hang_from > start && p->boxes[b - 1].last == j + 1; b = p->boxes[b - 1].parent) {
      const PBox * box = &p->boxes[b - 1];
      if (!box->clone || box->first > hang_from) continue;
      width -= box->edge_end;
      *part -= box->end_part;
    }
  }
  int64_t going_part;
  width -= glayinline_lay_going_after(p, start, hang_from, end, &going_part);
  if (p->edge_parts) *part += p->objects[end].edges - p->objects[hang_from].edges - going_part;
  return width;
}

/**
 * Say which unit each box without units of its own stays beside: the one that follows it, unless a box that
 * holds the one before it, and not that one, holds it too, so that it stays inside that box; or unless a line may
 * wrap between the two, when it stays on the line before, as browsers set it, but for one a box starting at the
 * following unit holds, and for one that holds a positioned box and those after it there, which browsers set with the text
 * after them (CSS Text says nothing of either), a box that ends between the two going on to that line with them (BoxGoing). At the end of the text it follows the last unit, or after a forced break it is alone on the
 * last line.
 */
static GLAYINLINE_Result place_empty_boxes(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  const LI_ParagraphOptions * options = cs->options;
  const size_t n = p->unit_count;
  size_t count = 0;

  for (size_t i = 0; i < p->box_count; i++) count += !p->boxes[i].first;
  if (!count) return GLAYINLINE_OK;
  p->empties = cs->allocator->calloc_fn(cs->allocator->ctx, count, sizeof *p->empties);
  PEmpty * found = cs->allocator->calloc_fn(cs->allocator->ctx, count, sizeof *found);
  size_t * at = cs->allocator->calloc_fn(cs->allocator->ctx, n + 2, sizeof *at);
  /* The boxes with units around the one at hand, outermost first: the further in, the earlier each ends. */
  size_t * path = cs->allocator->calloc_fn(cs->allocator->ctx, p->box_count, sizeof *path);
  for (size_t i = 0; i < p->box_count; i++) p->going_count += p->boxes[i].holds_positioned && !p->boxes[i].first;
  if (p->going_count) p->going = cs->allocator->calloc_fn(cs->allocator->ctx, p->going_count, sizeof *p->going);
  const bool going_fits = !p->going_count || p->going;
  p->going_count = 0;
  if (!p->empties || !found || !at || !path || !going_fits) {
    cs->allocator->free_fn(cs->allocator->ctx, path);
    cs->allocator->free_fn(cs->allocator->ctx, found);
    cs->allocator->free_fn(cs->allocator->ctx, at);
    return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the inline boxes");
  }
  p->empty_count = count;
  /* What an empty box holds is held by the empty boxes around it. The outermost goes on first, and all in it after it. */
  for (size_t b = p->box_count; b; b--) {
    PBox * box = &p->boxes[b - 1];
    box->holds_positioned = box->holds_positioned && !box->first;
    if (box->holds_positioned && box->parent && !p->boxes[box->parent - 1].first) p->boxes[box->parent - 1].holds_positioned = true;
  }
  size_t on = SIZE_MAX;   // the unit that an empty box already went on to
  /* Boxes and spans are both in document order, so one walk over the spans finds each box's. */
  for (size_t i = 0, e = 0, span = 0, byte = 0, depth = 0; i < p->box_count; i++) {
    const size_t holder = p->boxes[i].holder;
    while (depth && path[depth - 1] != holder) depth--;
    if (p->boxes[i].first) {
      path[depth++] = i + 1;
      continue;
    }
    const size_t start = options->boxes[i].start;
    while (span < cs->span_count && byte < start) byte += cs->spans[span++].length;
    size_t lo = 0, hi = n;   // the first unit at or after the box
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      if (p->runs[p->units[mid].run].span < span) lo = mid + 1;
      else hi = mid;
    }
    const PBox * around = holder ? &p->boxes[holder - 1] : NULL;
    PEmpty * empty = &found[e++];
    empty->box = i;
    empty->unit = lo;
    /* The units on lines before and after it, past what collapsed away. */
    size_t prev = lo, next = lo;
    while (prev && p->units[prev - 1].collapsed_away) prev--;
    while (next < n && p->units[next].collapsed_away) next++;
    const Unit * before = prev ? &p->units[prev - 1] : NULL;
    bool wraps = false;
    for (size_t u = prev; prev && u <= next; u++) {
      wraps = wraps || p->units[u - 1].opportunity || p->units[u - 1].emergency;
    }
    const bool inside = around && before && box_holds_unit(around, prev - 1) && !box_holds_unit(around, next);
    PBox * box = &p->boxes[i];
    if (inside && next < n && wraps && !before->hard && (box->holds_positioned || on == next)) {
      empty->unit = prev - 1;
      empty->after = true;
      box->goes_on = next + 1;
      p->any_goes_on = true;
      if (on != next) {
        size_t outer = holder;
        while (p->boxes[outer - 1].parent && !box_holds_unit(&p->boxes[p->boxes[outer - 1].parent - 1], next)) {
          outer = p->boxes[outer - 1].parent;
        }
        p->going[p->going_count++] = (BoxGoing){.unit = prev - 1, .inner = holder, .outer = outer};
        for (size_t u = prev; u <= next; u++) LI_SET_RARE(p, &p->units[u], going, p->going_count);
      }
      on = next;
    }
    else if (before && !inside && next < n && (box->holds_positioned || on == next)) {
      empty->unit = on = next;
      box->goes_on = next + 1;
      p->any_goes_on = true;
    }
    else if (before && (inside || (next == n && !before->hard)
            || (next < n && wraps && !before->hard && !before->forced && !opens_around(p, path, depth, next)))) {
      empty->unit = prev - 1;
      empty->after = true;
    }
    at[empty->unit + 1]++;
  }
  for (size_t k = 1; k <= n + 1; k++) at[k] += at[k - 1];
  for (size_t k = 0; k < n; k++) LI_SET_RARE(p, &p->units[k], empty_lo, at[k]);
  p->trail_empty_lo = at[n];
  for (size_t e = 0; e < count; e++) p->empties[at[found[e].unit]++] = found[e];
  cs->allocator->free_fn(cs->allocator->ctx, found);
  cs->allocator->free_fn(cs->allocator->ctx, at);
  cs->allocator->free_fn(cs->allocator->ctx, path);

  int64_t trail = 0;
  for (size_t e = 0; e < count; e++) {
    const PEmpty * empty = &p->empties[e];
    const PBox * box = &p->boxes[empty->box];
    const GFNT_F26Dot6 width = saturate26((int64_t)box->edge_start + box->edge_end);

    const int64_t part = (int64_t)box->start_part + box->end_part;
    if (empty->unit == n) {
      trail += width;
      p->trail_empty_part += part;
      continue;
    }
    if (part) {
      EdgeParts * parts = &p->edge_parts[empty->unit];
      *(empty->after ? &parts->after : &parts->before) += part;
      *(empty->after ? &parts->empty_after : &parts->empty_before) += part;
    }
    Unit * unit = &p->units[empty->unit];
    UnitRare * rare = glayinline_lay_unit_rare(p, unit);
    GFNT_F26Dot6 * side = empty->after ? &rare->empty_after : &rare->empty_before;
    GFNT_F26Dot6 * edge = empty->after ? &rare->edge_after : &rare->edge_before;
    GFNT_F26Dot6 * seen = empty->after != (bool)(p->runs[unit->run].level & 1) ? &rare->edge_right : &rare->edge_left;
    *side = saturate26((int64_t)*side + width);
    *edge = saturate26((int64_t)*edge + width);
    *seen = saturate26((int64_t)*seen + width);
    p->negative_edges = p->negative_edges || *edge < 0;
  }
  p->trail_empty_width = saturate26(trail);
  set_going(p);
  return GLAYINLINE_OK;
}

/** The units in visual order, with the least and greatest unit of any stretch of places in it. */
typedef struct {
  size_t n;
  size_t * least, * most;   // a binary tree over the places: leaves at n..2n-1
} VisualOrder;

static void visual_order_build(VisualOrder * v) {
  for (size_t i = v->n; i-- > 1;) {
    v->least[i] = v->least[2 * i] < v->least[2 * i + 1] ? v->least[2 * i] : v->least[2 * i + 1];
    v->most[i] = v->most[2 * i] > v->most[2 * i + 1] ? v->most[2 * i] : v->most[2 * i + 1];
  }
}

/** The least and greatest unit at places [from, to), which is not empty. */
static void visual_order_range(const VisualOrder * v, size_t from, size_t to, size_t * lo, size_t * hi) {
  *lo = SIZE_MAX;
  *hi = 0;
  for (from += v->n, to += v->n; from < to; from >>= 1, to >>= 1) {
    if (from & 1) {
      if (v->least[from] < *lo) *lo = v->least[from];
      if (v->most[from] > *hi) *hi = v->most[from];
      from++;
    }
    if (to & 1) {
      --to;
      if (v->least[to] < *lo) *lo = v->least[to];
      if (v->most[to] > *hi) *hi = v->most[to];
    }
  }
}

/** A box, 0-based, that reordering divides before a unit. */
typedef struct {
  size_t box, unit;
} Division;

/**
 * Where bidi reordering would divide each box on an infinitely long line (CSS Writing Modes 4, 2.4.4). The units of
 * each bidi paragraph are put in the order rule L2 of UAX #9 gives them, with the isolate controls at their own levels
 * (as a line is reordered) and the white space that ends the paragraph at its level (L1); a box's content falls into
 * one fragment for each run of its units that nothing outside it comes between. A forced break between two of its
 * units ends a line, not a fragment. Returns false when memory runs out.
 */
static bool set_box_fragments(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  const size_t n = p->unit_count;
  bool mixed = false;

  for (size_t k = 0; k < p->box_count; k++) p->boxes[k].frag_lo = p->boxes[k].frag_hi = 0;
  if (!p->box_count || !n) return true;
  for (size_t k = 1; k < n && !mixed; k++) mixed = p->runs[p->units[k].run].level != p->runs[p->units[0].run].level;
  if (!mixed) return true;   // one level: the text is in one piece, whichever way it reads

  const size_t cap = n + p->iso_count;
  size_t * item = allocator->calloc_fn(allocator->ctx, cap, sizeof *item);   // a unit, or SIZE_MAX for a control
  uint8_t * level = allocator->calloc_fn(allocator->ctx, cap, 1);
  size_t * vpos = allocator->calloc_fn(allocator->ctx, n, sizeof *vpos);
  size_t * para = allocator->calloc_fn(allocator->ctx, n, sizeof *para);
  VisualOrder order = {n, allocator->calloc_fn(allocator->ctx, n, 2 * sizeof(size_t)),
      allocator->calloc_fn(allocator->ctx, n, 2 * sizeof(size_t))};
  Division * found = NULL;
  size_t found_count = 0, found_capacity = 0;
  bool ok = item && level && vpos && para && order.least && order.most;

  /* Each bidi paragraph's units in visual order: vpos counts units only, across the paragraphs. */
  for (size_t a = 0, iso = 0, seen = 0, para_index = 0; ok && a < n; para_index++) {
    size_t b = a, m = 0;
    while (b < n && guni_bidi_class(p->cps[p->units[b].cp_start]) != GUNI_BIDI_PARAGRAPH_SEPARATOR) b++;
    if (b < n) b++;   // the separator ends its paragraph
    const uint8_t base = glayinline_lay_level_at(p, p->units[a].cp_start);
    size_t trailing = b;   // L1: the white space before the separator, or the end, is at the paragraph's level
    while (trailing > a && (p->units[trailing - 1].space || p->units[trailing - 1].hard)) trailing--;
    uint8_t top = 0, low_odd = UINT8_MAX;
    for (size_t k = a; k < b; k++) {
      while (iso < p->iso_count && p->iso_cp[iso] <= p->units[k].cp_start) {
        if (p->iso_cp[iso] >= p->units[a].cp_start) {
          item[m] = SIZE_MAX;
          level[m++] = k >= trailing ? base : p->iso_level[iso];
        }
        iso++;
      }
      item[m] = k;
      level[m++] = k >= trailing ? base : p->runs[p->units[k].run].level;
      para[k] = para_index;
    }
    for (size_t i = 0; i < m; i++) {
      if (level[i] > top) top = level[i];
      if ((level[i] & 1) && level[i] < low_odd) low_odd = level[i];
    }
    for (uint8_t at = top; low_odd != UINT8_MAX && at >= low_odd; at--) {
      for (size_t i = 0; i < m;) {
        if (level[i] < at) {
          i++;
          continue;
        }
        size_t j = i;
        while (j < m && level[j] >= at) j++;
        for (size_t x = i, y = j - 1; x < y; x++, y--) {
          const size_t t = item[x];
          const uint8_t l = level[x];
          item[x] = item[y];
          level[x] = level[y];
          item[y] = t;
          level[y] = l;
        }
        i = j;
      }
    }
    for (size_t i = 0; i < m; i++) {
      if (item[i] != SIZE_MAX) vpos[item[i]] = seen++;
    }
    a = b;
  }
  if (ok) {
    for (size_t k = 0; k < n; k++) order.least[n + vpos[k]] = order.most[n + vpos[k]] = k;
    visual_order_build(&order);
  }
  /* A box is divided between two units of it that stand apart where something between them is not in it: so a
   * box's divisions are found from the pairs that stand apart, from the innermost box holding both outwards, until
   * one holds everything between them (as every box around that one then does). */
  for (size_t u = 1; ok && u < n; u++) {
    const size_t a = vpos[u - 1], b = vpos[u];
    size_t lo, hi;

    if (para[u] != para[u - 1] || a + 1 == b || b + 1 == a) continue;
    visual_order_range(&order, (a < b ? a : b) + 1, a < b ? b : a, &lo, &hi);
    size_t box = p->runs[p->units[u - 1].run].box;
    while (box && !(box_holds_unit(&p->boxes[box - 1], u - 1) && box_holds_unit(&p->boxes[box - 1], u))) {
      box = p->boxes[box - 1].parent;
    }
    for (; box; box = p->boxes[box - 1].parent) {
      const PBox * around = &p->boxes[box - 1];
      if (box_holds_unit(around, lo) && box_holds_unit(around, hi)) break;
      if (found_count == found_capacity) {
        const size_t capacity = found_capacity ? found_capacity * 2 : 16;
        Division * grown = capacity <= SIZE_MAX / sizeof *grown
            ? allocator->realloc_fn(allocator->ctx, found, capacity * sizeof *grown) : NULL;
        if (!grown) {
          ok = false;
          break;
        }
        found = grown;
        found_capacity = capacity;
      }
      found[found_count++] = (Division){box - 1, u};
      p->boxes[box - 1].frag_hi++;   // for now, how many it has
    }
  }
  if (ok && found_count) {
    p->box_frag_at = allocator->calloc_fn(allocator->ctx, found_count, sizeof *p->box_frag_at);
    if (!p->box_frag_at) ok = false;
  }
  if (ok && found_count) {
    /* Gathered by box; each box's stay in the order of their units. */
    for (size_t k = 0, at = 0; k < p->box_count; k++) {
      p->boxes[k].frag_lo = at;
      at += p->boxes[k].frag_hi;
      p->boxes[k].frag_hi = p->boxes[k].frag_lo;
    }
    for (size_t i = 0; i < found_count; i++) p->box_frag_at[p->boxes[found[i].box].frag_hi++] = found[i].unit;
    p->box_frag_count = found_count;
  }
  else {
    for (size_t k = 0; k < p->box_count; k++) p->boxes[k].frag_lo = p->boxes[k].frag_hi = 0;
  }
  allocator->free_fn(allocator->ctx, item);
  allocator->free_fn(allocator->ctx, level);
  allocator->free_fn(allocator->ctx, vpos);
  allocator->free_fn(allocator->ctx, para);
  allocator->free_fn(allocator->ctx, order.least);
  allocator->free_fn(allocator->ctx, order.most);
  allocator->free_fn(allocator->ctx, found);
  return ok;
}

size_t glayinline_lay_box_fragment(const LI_Paragraph * p, size_t box, size_t unit) {
  const PBox * b = &p->boxes[box];
  size_t lo = b->frag_lo, hi = b->frag_hi;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (p->box_frag_at[mid] <= unit) lo = mid + 1;
    else hi = mid;
  }
  return lo - b->frag_lo;
}

/** What a unit's own edges and its lead and trail take from the boxes that begin or end at it. */
typedef struct {
  int64_t before, after, left, right, lead, trail;
  EdgeParts parts;
} UnitEdges;

static void begin_box(UnitEdges * at, const PBox * box) {
  at->before += box->edge_start;
  *(box->rtl ? &at->right : &at->left) += box->edge_start;
  at->parts.before += box->start_part;
  if (box->clone) {
    at->lead += box->edge_start;
    at->parts.lead += box->start_part;
  }
}

static void end_box(UnitEdges * at, const PBox * box) {
  at->after += box->edge_end;
  *(box->rtl ? &at->left : &at->right) += box->edge_end;
  at->parts.after += box->end_part;
  if (box->clone) {
    at->trail += box->edge_end;
    at->parts.trail += box->end_part;
  }
}

/**
 * Give the first unit of each box's content its start edge and the last its end edge, and to the other units of
 * a cloned box what a line that starts or ends at them repeats. Boxes with no unit are placed after.
 */
static GLAYINLINE_Result set_box_edges(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  const size_t count = p->box_count;
  UnitEdges * at = cs->allocator->calloc_fn(cs->allocator->ctx, p->unit_count + 1, sizeof *at);
  /* For each box, the edges its cloned boxes, itself and those around it, repeat. */
  int64_t * repeated = cs->allocator->calloc_fn(cs->allocator->ctx, count + 1, 4 * sizeof *repeated);
  uint8_t * collapsed = cs->allocator->calloc_fn(cs->allocator->ctx, count + 1, sizeof *collapsed);

  if (!at || !repeated || !collapsed) goto oom;
  for (size_t b = 0; !p->edge_parts && b < count; b++) {
    if (!p->boxes[b].start_part && !p->boxes[b].end_part) continue;
    p->edge_parts = cs->allocator->calloc_fn(cs->allocator->ctx, p->unit_count + 1, sizeof *p->edge_parts);
    if (!p->edge_parts) goto oom;
  }
  /* White space that collapsed away is on no line, so a box holding only that is one with nothing in it. A box
   * comes before those inside it, so taking them from the last gathers each one's content into its parent. */
  for (size_t k = 0; k < p->unit_count; k++) {
    const size_t b = p->runs[p->units[k].run].box;
    if (!b) continue;
    PBox * box = &p->boxes[b - 1];
    if (p->units[k].collapsed_away) {
      collapsed[b] = 1;
      continue;
    }
    if (!box->first || box->first > k + 1) box->first = k + 1;
    if (box->last < k + 1) box->last = k + 1;
  }
  for (size_t b = count; b; b--) {
    const PBox * box = &p->boxes[b - 1];
    if (!box->parent) continue;
    PBox * around = &p->boxes[box->parent - 1];
    collapsed[box->parent] |= collapsed[b];
    if (box->first && (!around->first || around->first > box->first)) around->first = box->first;
    if (around->last < box->last) around->last = box->last;
  }
  /* Under the quirk a removed space adds no height, so a box it alone was in, without edges, gives none either. */
  for (size_t b = 0; cs->options->removed_space_no_height && b < count; b++) {
    PBox * box = &p->boxes[b];
    if (collapsed[b + 1] && !box->first && !box->start_edged && !box->end_edged) box->no_strut = true;
  }
  for (size_t b = 0; b < count; b++) {
    PBox * box = &p->boxes[b];
    const PBox * parent = box->parent ? &p->boxes[box->parent - 1] : NULL;
    box->holder = !parent ? 0 : parent->first ? box->parent : parent->holder;
  }
  if (!set_box_fragments(cs)) goto oom;
  for (size_t b = 0; b < count; b++) {
    const PBox * box = &p->boxes[b];
    const int64_t own[4] = {box->edge_start, box->edge_end, box->start_part, box->end_part};
    for (size_t k = 0; k < 4; k++) repeated[4 * (b + 1) + k] = repeated[4 * box->parent + k] + (box->clone ? own[k] : 0);
    if (!box->first) continue;
    begin_box(&at[box->first - 1], box);
    end_box(&at[box->last - 1], box);
    if (box->start_edged) p->units[box->first - 1].box_edge = true;
    if (box->end_edged) p->units[box->last - 1].box_edge = true;
    /* A cloned box has both edges on each of its reordering fragments (CSS Break 3, `box-decoration-break`). */
    for (size_t f = box->frag_lo; box->clone && f < box->frag_hi; f++) {
      begin_box(&at[p->box_frag_at[f]], box);
      end_box(&at[p->box_frag_at[f] - 1], box);
    }
  }
  for (size_t k = 0; k < p->unit_count; k++) {
    const size_t b = p->runs[p->units[k].run].box;
    const UnitEdges * u = &at[k];
    Unit * unit = &p->units[k];
    LI_SET_RARE(p, unit, edge_before, saturate26(u->before));
    LI_SET_RARE(p, unit, edge_after, saturate26(u->after));
    p->negative_edges = p->negative_edges || u->before < 0 || u->after < 0;
    /* line-padding: inside the innermost box, between its content edge and the content a line starts or ends with. */
    const GFNT_F26Dot6 pad = p->styles[p->runs[unit->run].span].line_padding;
    LI_SET_RARE(p, unit, line_pad, pad);
    LI_SET_RARE(p, unit, line_lead, saturate26(repeated[4 * b] - u->lead + pad));
    LI_SET_RARE(p, unit, line_trail, saturate26(repeated[4 * b + 1] - u->trail + pad));
    LI_SET_RARE(p, unit, edge_left, saturate26(u->left));
    LI_SET_RARE(p, unit, edge_right, saturate26(u->right));
    if (p->edge_parts) {
      p->edge_parts[k] = u->parts;
      p->edge_parts[k].lead = repeated[4 * b + 2] - u->parts.lead;
      p->edge_parts[k].trail = repeated[4 * b + 3] - u->parts.trail;
    }
  }
  cs->allocator->free_fn(cs->allocator->ctx, at);
  cs->allocator->free_fn(cs->allocator->ctx, repeated);
  cs->allocator->free_fn(cs->allocator->ctx, collapsed);
  return place_empty_boxes(cs);

oom:
  cs->allocator->free_fn(cs->allocator->ctx, at);
  cs->allocator->free_fn(cs->allocator->ctx, repeated);
  cs->allocator->free_fn(cs->allocator->ctx, collapsed);
  return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the inline boxes");
}

/**
 * Half the `ch` of the text of @p span: half the advance of the zero of its first face that has one, and where none has,
 * of 0.5em, or 1em for upright text (CSS Values 4, 6.1.1).
 */
static GLAYINLINE_Result half_ch(const LI_Paragraph * p, size_t span, GFNT_F26Dot6 * out, GLAYINLINE_Error * error) {
  const LI_TextStyle * style = &p->styles[span];
  uint32_t zero = 0x30;
  uint8_t orient = GLAYINLINE_ORIENT_RUN_HORIZONTAL;

  for (size_t f = 0; f < style->face_count; f++) {
    PGlyph g[ELL_GLYPHS];
    size_t count = 0;
    GFNT_F26Dot6 w = 0;
    PRun run;
    GLAYINLINE_Result r = glayinline_lay_shape_string_face(p, span, f, 0, &zero, 1, g, &count, &w, &run, -1, -1,
        ELL_GLYPHS, error);

    if (r != GLAYINLINE_OK) {
      return r;
    }
    orient = run.orient;
    if (count == 1 && g[0].glyph != 0) {
      *out = (GFNT_F26Dot6)((g[0].advance - g[0].spacing + 1) / 2);
      return GLAYINLINE_OK;
    }
  }
  *out = orient == GLAYINLINE_ORIENT_RUN_UPRIGHT ? style->size / 2 : style->size / 4;
  return GLAYINLINE_OK;
}

/** Hyphenation points, annotations, kashida, the tab width and the fallback metrics. */
static GLAYINLINE_Result create_finish(CreateState * cs) {
  const char * text = cs->text;
  const LI_TextSpan * spans = cs->spans;
  const LI_ParagraphOptions * options = cs->options;
  GLAYINLINE_Error * error = cs->error;
  LI_Paragraph * p = cs->p;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  r = glayinline_lay_mark_hyphens(p, text, cs->span_cp, error);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  /* "Do not break before hard line breaks" (UAX #14, LB6), whatever made the opportunity: an object, a preserved space of
   * `break-spaces` or a soft hyphen that does not fit has the forced break after it on its own line, not alone on the next. */
  for (size_t i = 0; i + 1 < p->unit_count; i++) {
    Unit * u = &p->units[i];
    if (p->units[i + 1].hard && !u->hard && !u->forced) u->opportunity = u->emergency = u->hyphen = false;
  }
  /* A soft hyphen that only removed white space follows, to a forced break or the end of the text, is at no break: the line
   * ends there anyway, so no hyphen is shown. */
  bool gone = true;
  for (size_t i = p->unit_count; i-- > 0;) {
    Unit * u = &p->units[i];
    if (u->hard) {
      gone = true;
      continue;
    }
    if (gone && u->hyphen) u->opportunity = u->hyphen = false;
    gone = gone && (u->collapsed_away || glayinline_lay_space_goes(p, u));
  }
  r = glayinline_lay_create_annotations(p, text, options->annotations, options->annotation_count, error);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  p->options.annotations = NULL;
  p->options.annotation_count = 0;
  r = glayinline_lay_find_kashida(p, error);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if (p->tab_width < 0) {
    if (options->tab_width > 0) {
      p->tab_width = options->tab_width;
    }
    else {
      uint32_t space = 0x20;
      PGlyph g[ELL_GLYPHS];
      size_t gn = 0;
      GFNT_F26Dot6 w = 0;
      PRun tr;

      r = glayinline_lay_shape_string(p, 0, &space, 1, g, &gn, &w, &tr, -1, error);
      if (r != GLAYINLINE_OK) {
        return r;
      }
      p->tab_width = w > 0 ? 8 * w : 2 * spans[0].style.size;
    }
    size_t measured = SIZE_MAX;
    GFNT_F26Dot6 least = 0;
    for (size_t j = 0; j < p->unit_count; j++) {
      if (!p->units[j].tab) continue;
      if (p->runs[p->units[j].run].span != measured) {
        measured = p->runs[p->units[j].run].span;
        if ((r = half_ch(p, measured, &least, error)) != GLAYINLINE_OK) return r;
      }
      LI_SET_RARE(p, &p->units[j], tab_least, least);
    }
  }
  {
    /* The root inline box is aligned by the block's dominant baseline, whatever style gives its metrics. */
    LI_TextStyle root_style = cs->options->strut_style ? *cs->options->strut_style : spans[0].style;
    const LI_TextStyle * root = &root_style;
    const GLAYINLINE_DominantBaseline usual = glayinline_lay_resolve_baseline(p, GLAYINLINE_DOMINANT_BASELINE_AUTO);

    root_style.dominant_baseline = p->options.dominant_baseline;
    root_style.text_orientation = GLAYINLINE_SPAN_ORIENT_PARAGRAPH;
    p->mixed_baselines = glayinline_lay_resolve_baseline(p, p->options.dominant_baseline) != usual;
    for (size_t s = 0; s < p->span_count; s++) {
      if (glayinline_lay_style_baseline(p, &p->styles[s]) != usual) p->mixed_baselines = true;
    }

    p->metrics_step = root->metrics_step;
    p->fallback_metrics.face_index = (uint32_t)glayinline_lay_first_face(root);
    p->fallback_metrics.face = root->faces[p->fallback_metrics.face_index];
    if ((r = glayinline_lay_face_size(p, root, p->fallback_metrics.face_index, p->fallback_metrics.face, 0, &p->fallback_metrics.size, NULL,
             error)) != GLAYINLINE_OK) {
      return r;
    }
    if ((r = glayinline_lay_scale_metrics(p->allocator, p->fallback_metrics.face, root, &p->fallback_metrics,
             NULL, 0, error)) != GLAYINLINE_OK) {
      return r;
    }
    if (!glayinline_lay_set_inline_metrics(p, &p->fallback_metrics, root)) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "the root span has an invalid line-height or vertical alignment");
      return r;
    }
    p->root_offset = 0;
    if (p->options.root_shift != GLAYINLINE_BASELINE_SHIFT_NONE) {
      PRun raised = p->fallback_metrics;
      root_style.baseline_shift = p->options.root_shift;
      root_style.baseline_shift_value = p->options.root_shift_value;
      root_style.baseline_shift_exact = p->options.root_shift_exact;
      if (!glayinline_lay_set_inline_metrics(p, &raised, &root_style)) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
            "an annotation has an invalid vertical alignment");
      }
      p->root_offset = raised.shift;
    }
  }
  return r;
}

/** Each box's strut and baseline, and the box each span and run is in. */
/* `line-fit-edge` on the boxes' struts and on the text in them, with negative block margins reaching inside. */
static GLAYINLINE_Result take_line_fit(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  const LI_ParagraphOptions * options = cs->options;
  GLAYINLINE_Result r;

  for (size_t i = 0; i < p->box_count; i++) {
    const LI_InlineBox * in = &options->boxes[i];
    PBox * box = &p->boxes[i];
    const PBox * parent = box->parent ? &p->boxes[box->parent - 1] : NULL;
    const bool fit = !line_fit_leading(&in->style);

    box->margins_over = (parent ? parent->margins_over : 0) + (fit && in->margin_over < 0 ? in->margin_over : 0);
    box->margins_under = (parent ? parent->margins_under : 0) + (fit && in->margin_under < 0 ? in->margin_under : 0);
    if (fit) {
      /* Its own margins are in edge_over and edge_under: only its holders' are added. */
      r = fit_run_bounds(p->allocator, &box->metrics, &in->style,
          in->edge_over + (parent ? parent->margins_over : 0),
          in->edge_under + (parent ? parent->margins_under : 0), cs->error);
      if (r != GLAYINLINE_OK) return r;
    }
    else if (box->margins_over || box->margins_under) {
      box->metrics.inline_ascent += box->margins_over;
      box->metrics.inline_descent += box->margins_under;
    }
  }
  for (size_t i = 0; i < p->run_count; i++) {
    PRun * run = &p->runs[i];
    if (run->object || !run->box) continue;
    const PBox * box = &p->boxes[run->box - 1];
    const LI_TextStyle * style = &p->styles[run->span];
    if (!line_fit_leading(style)) {
      PRun first = *run;
      if (bounds_of_first_font(run, style)
          && (r = in_first_font(p, run, style, &first, 0, cs->error)) != GLAYINLINE_OK) return r;
      if ((r = fit_run_bounds(p->allocator, &first, style, box->margins_over, box->margins_under, cs->error)) != GLAYINLINE_OK) {
        return r;
      }
      run->inline_ascent = first.inline_ascent;
      run->inline_descent = first.inline_descent;
    }
    else {
      run->inline_ascent += box->margins_over;
      run->inline_descent += box->margins_under;
    }
  }
  return GLAYINLINE_OK;
}

/* A `box_bounds` span's runs take the layout bounds of the box they are in, or of the root's strut. */
static void take_box_bounds(CreateState * cs) {
  LI_Paragraph * p = cs->p;

  for (size_t i = 0; i < p->run_count; i++) {
    PRun * run = &p->runs[i];
    if (run->object || !p->styles[run->span].box_bounds || (!run->box && !cs->options->strut)) continue;
    const PRun * of = run->box ? &p->boxes[run->box - 1].metrics : &p->fallback_metrics;
    run->inline_ascent = of->inline_ascent;
    run->inline_descent = of->inline_descent;
  }
}

static GLAYINLINE_Result create_boxes(CreateState * cs) {
  LI_Paragraph * p = cs->p;
  const LI_ParagraphOptions * options = cs->options;
  const GLAYINLINE_Allocator * allocator = cs->allocator;
  GLAYINLINE_Error * error = cs->error;

  if (!options->box_count) {
    take_box_bounds(cs);
    /* No box edges: only line-padding, the block's or a span's, is room a line's ends take. */
    for (size_t k = 0; k < p->unit_count; k++) {
      const GFNT_F26Dot6 pad = p->styles[p->runs[p->units[k].run].span].line_padding;
      LI_SET_RARE(p, &p->units[k], line_pad, pad);
      LI_SET_RARE(p, &p->units[k], line_lead, pad);
      LI_SET_RARE(p, &p->units[k], line_trail, pad);
    }
    return GLAYINLINE_OK;
  }
  p->boxes = allocator->calloc_fn(allocator->ctx, options->box_count, sizeof *p->boxes);
  p->span_box = allocator->calloc_fn(allocator->ctx, cs->span_count, sizeof *p->span_box);
  if (!p->boxes || !p->span_box) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the inline boxes");
  }
  p->box_count = options->box_count;
  for (size_t i = 0; i < p->box_count; i++) {
    const LI_InlineBox * in = &options->boxes[i];
    const LI_TextStyle * style = &in->style;
    PBox * box = &p->boxes[i];
    GLAYINLINE_Result r;

    box->metrics.face_index = (uint32_t)glayinline_lay_first_face(style);
    box->metrics.face = style->faces[box->metrics.face_index];
    box->parent = in->parent;
    box->start_byte = in->start;
    box->end_byte = in->end;
    box->edge_start = in->edge_start;
    box->edge_end = in->edge_end;
    box->start_part = in->start_part;
    box->end_part = in->end_part;
    box->start_edged = in->edge_start || in->start_part || in->edge_start_cancels;
    box->end_edged = in->edge_end || in->end_part || in->edge_end_cancels;
    box->clone = in->clone;
    box->no_strut = in->no_strut;
    box->holds_positioned = in->holds_positioned;
    box->edge_over = in->edge_over;
    box->edge_under = in->edge_under;
    box->ws = in->has_white_space ? glayinline_lay_ws_pack(in->white_space_collapse, in->no_wrap)
        : box->parent ? p->boxes[box->parent - 1].ws
                      : glayinline_lay_ws_pack(options->white_space_collapse, options->no_wrap);
    box->depth = box->parent ? p->boxes[box->parent - 1].depth + 1 : 0;
    box->rtl = in->direction == GFNT_BIDI_AUTO ? (p->para_level & 1) : in->direction == GFNT_BIDI_RTL;
    if ((r = glayinline_lay_face_size(p, style, box->metrics.face_index, box->metrics.face, 0, &box->metrics.size, NULL, error)) != GLAYINLINE_OK
        || (r = glayinline_lay_scale_metrics(p->allocator, box->metrics.face, style, &box->metrics, NULL, 0, error))
            != GLAYINLINE_OK) {
      return r;
    }
    if (glayinline_lay_style_baseline(p, style) != glayinline_lay_resolve_baseline(p, GLAYINLINE_DOMINANT_BASELINE_AUTO)) {
      p->mixed_baselines = true;
    }
    if (!glayinline_lay_set_inline_metrics(p, &box->metrics, style)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "an inline box has an invalid line-height or vertical alignment");
    }
    {
      const GLAYINLINE_TextEdge over = in->content_over, under = in->content_under;
      if ((unsigned)over > GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK || (unsigned)under > GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK
          || over == GLAYINLINE_TEXT_EDGE_ALPHABETIC || under == GLAYINLINE_TEXT_EDGE_CAP
          || under == GLAYINLINE_TEXT_EDGE_EX) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
            "an inline box's content edge is not one that side can have");
      }
      uint16_t upem = 0;
      GFNT_Error font_error;
      GFNT_Result got;
      gfnt_error_clear(&font_error);
      if ((got = gfnt_face_units_per_em(box->metrics.face, &upem, &font_error)) != GFNT_OK) {
        return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
      }
      if (!upem) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a face has no units per em");
      }
      const GFNT_Variation * variation = glayinline_lay_face_variation(style, 0);
      double top = box->metrics.exact_ascent, bottom = box->metrics.exact_descent;
      if ((r = glayinline_lay_text_edge(box->metrics.face, variation, over, true, box->metrics.size, upem, &top, error))
              != GLAYINLINE_OK
          || (r = glayinline_lay_text_edge(box->metrics.face, variation, under, false, box->metrics.size, upem, &bottom,
                  error)) != GLAYINLINE_OK) {
        return r;
      }
      if (!(top >= -INT32_MAX && top <= INT32_MAX) || !(bottom >= -INT32_MAX && bottom <= INT32_MAX)) {
        return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE,
            "an inline box's content edge is past the range held");
      }
      box->content_over = top;
      box->content_under = bottom;
    }
    if (style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_TOP
        || style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_BOTTOM
        || style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_CENTER) {
      box->anchor = i + 1;
    }
    else {
      const PBox * parent = box->parent ? &p->boxes[box->parent - 1] : NULL;
      box->anchor = parent ? parent->anchor : 0;
      box->offset = (parent ? parent->offset : p->root_offset)
          + glayinline_lay_own_shift(&box->metrics, parent ? &parent->metrics : &p->fallback_metrics);
      if (!glayinline_lay_held(box->offset)) {
        return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE,
            "the inline boxes' baseline shifts add up to more than the range held");
      }
    }
  }
  /* Box boundaries are span boundaries of the text as given. */
  innermost_boxes(cs->spans, cs->span_count, options, cs->separator_box, p->span_box);
  for (size_t i = 0; i < p->run_count; i++) {
    p->runs[i].box = p->span_box[p->runs[i].span];
  }
  GLAYINLINE_Result edges = take_line_fit(cs);
  if (edges == GLAYINLINE_OK) {
    take_box_bounds(cs);
    edges = set_box_edges(cs);
  }
  if (edges == GLAYINLINE_OK && !glayinline_lay_index_boxes(p)) {
    edges = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the inline boxes");
  }
  // The paragraph holds what it needs of them, and a paragraph made from these options later has none.
  p->options.boxes = NULL;
  p->options.box_count = 0;
  return edges;
}

/**
 * The first face's metrics of each span with text in another face, in a paragraph with annotations: what an annotation stands by, and
 * what the text beside it is measured by (content_edge()).
 */
static GLAYINLINE_Result create_mark_metrics(CreateState * cs) {
  LI_Paragraph * p = cs->p;

  if (!p->annotation_count) return GLAYINLINE_OK;
  for (size_t i = 0; i < p->run_count; i++) {
    const PRun * run = &p->runs[i];
    const LI_TextStyle * style = &p->styles[run->span];
    GLAYINLINE_Result r;
    if (run->object || !run->face) continue;
    const size_t first = glayinline_lay_first_face(style);
    if (run->face_index == first || (p->mark_metrics && p->mark_metrics[run->span].face)) continue;
    if (!p->mark_metrics
        && !(p->mark_metrics = cs->allocator->calloc_fn(cs->allocator->ctx, cs->span_count, sizeof *p->mark_metrics))) {
      return glayinline_error_set(cs->error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the annotations");
    }
    PRun * m = &p->mark_metrics[run->span];
    m->face_index = (uint32_t)first;
    if ((r = glayinline_lay_face_size(p, style, first, style->faces[first], 0, &m->size, NULL, cs->error)) != GLAYINLINE_OK
        || (r = glayinline_lay_scale_metrics(cs->allocator, style->faces[first], style, m, NULL, 0, cs->error))
            != GLAYINLINE_OK) {
      return r;
    }
    if (!glayinline_lay_set_inline_metrics(p, m, style)) {
      return glayinline_error_set(cs->error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "a span has an invalid line-height or vertical alignment");
    }
    m->face = style->faces[first];
  }
  return GLAYINLINE_OK;
}

/** Release what the stages made and the paragraph did not take. */
static void create_state_free(CreateState * cs) {
  cs->allocator->free_fn(cs->allocator->ctx, cs->source_span_cp);
  cs->allocator->free_fn(cs->allocator->ctx, cs->source_to_layout);
  cs->allocator->free_fn(cs->allocator->ctx, cs->transformed_cps);
  cs->allocator->free_fn(cs->allocator->ctx, cs->transformed_bytes);
  cs->allocator->free_fn(cs->allocator->ctx, cs->transformed_spans);
  if (!cs->cps_owned) {
    cs->allocator->free_fn(cs->allocator->ctx, cs->cps);
  }
  cs->allocator->free_fn(cs->allocator->ctx, cs->levels);
  cs->allocator->free_fn(cs->allocator->ctx, cs->comb);
  cs->allocator->free_fn(cs->allocator->ctx, cs->ori);
  cs->allocator->free_fn(cs->allocator->ctx, cs->span_ws);
  cs->allocator->free_fn(cs->allocator->ctx, cs->span_byte);
  cs->allocator->free_fn(cs->allocator->ctx, cs->own_spans);
  cs->allocator->free_fn(cs->allocator->ctx, cs->separator_box);
  cs->allocator->free_fn(cs->allocator->ctx, cs->removed_break);
  cs->allocator->free_fn(cs->allocator->ctx, cs->span_cp);
  cs->allocator->free_fn(cs->allocator->ctx, cs->edge);
  cs->allocator->free_fn(cs->allocator->ctx, cs->opp);
  cs->allocator->free_fn(cs->allocator->ctx, cs->emergency_opp);
  cs->allocator->free_fn(cs->allocator->ctx, cs->all_opp);
  cs->allocator->free_fn(cs->allocator->ctx, cs->breaks);
  cs->allocator->free_fn(cs->allocator->ctx, cs->scripts);
  cs->allocator->free_fn(cs->allocator->ctx, cs->script_of);
  glayinline_engine_paragraph_free(cs->p);
}

GLAYINLINE_Result glayinline_engine_paragraph_create(const char * text, size_t length,
    const LI_TextSpan * spans, size_t span_count,
    const LI_ParagraphOptions * options, const GLAYINLINE_Allocator * allocator,
    LI_Paragraph ** out, GLAYINLINE_Error * error) {
  static const LI_ParagraphOptions zero;
  CreateState state;
  CreateState * cs = &state;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if ((!text && length) || !spans || !span_count || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (!options) {
    options = &zero;
  }
  if (!allocator) {
    allocator = glayinline_allocator_default();
  }
  r = create_validate(text, length, spans, span_count, options, allocator, error);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  memset(&state, 0, sizeof state);
  state.text = text;
  state.length = length;
  state.spans = spans;
  state.span_count = span_count;
  state.options = options;
  state.allocator = allocator;
  state.error = error;
  state.emergency_breaks = options->overflow_wrap != GLAYINLINE_OVERFLOW_WRAP_NORMAL
      || options->word_break == GLAYINLINE_WORD_BREAK_BREAK_ALL
      || options->word_break == GLAYINLINE_WORD_BREAK_BREAK_WORD;
  state.break_all = options->word_break == GLAYINLINE_WORD_BREAK_BREAK_ALL;
  for (size_t b = 0; b < options->box_count; b++) {
    state.break_all = state.break_all
        || (options->boxes[b].has_text_rules
            && options->boxes[b].text_rules.word_break == GLAYINLINE_WORD_BREAK_BREAK_ALL);
    state.emergency_breaks = state.emergency_breaks
        || (options->boxes[b].has_text_rules && glayinline_lay_rules_emergency(&options->boxes[b].text_rules));
  }
  r = create_separator_spans(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = create_allocate(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = create_decode(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = create_span_white_space(cs);
  if (r != GLAYINLINE_OK) goto done;
  r = create_transform(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  /* A transform may make more of the text than the caller gave. */
  if (!glayinline_lay_index_fits(cs->p->length) || !glayinline_lay_index_fits(cs->p->cp_byte[cs->p->length])) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "the transformed text is too long");
    goto done;
  }
  r = create_cp_white_space(cs);
  if (r != GLAYINLINE_OK) goto done;
  r = create_text_rules(cs);
  if (r != GLAYINLINE_OK) goto done;
  r = create_trim(cs);
  if (r != GLAYINLINE_OK) goto done;
  if ((r = mark_combinations(cs)) != GLAYINLINE_OK) goto done;
  r = create_collapse(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = create_styles(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = create_analyse(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = create_shape(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = create_units(cs);
  if (r == GLAYINLINE_OK) r = create_wrap_controls(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  /* Before the annotations, which leave a block ellipsis mark inside a base out of it. */
  r = create_block_ellipsis(cs);
  if (r != GLAYINLINE_OK) goto done;
  r = create_finish(cs);
  if (r == GLAYINLINE_OK) r = create_boxes(cs);
  if (r == GLAYINLINE_OK) r = create_mark_metrics(cs);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  r = glayinline_lay_measure_without_spaces(cs->p, error);
  if (r != GLAYINLINE_OK) goto done;
  if (!glayinline_lay_index_objects(cs->p)) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the inline objects");
    goto done;
  }
  if (cs->p->rare_oom) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the paragraph");
    goto done;
  }
  create_wrapping(cs);
  cs->p->hang_mixed = glayinline_lay_hang_is_mixed(cs->p);
  *out = cs->p;
  cs->p = NULL;
done:
  create_state_free(cs);
  return r;
}

static size_t bidi_paragraph_at(const LI_Paragraph * p, size_t cp) {
  size_t lo = 0, hi = p->bp_count;
  while (hi - lo > 1) {
    const size_t mid = lo + (hi - lo) / 2;
    if (p->bp_cp[mid] <= cp) lo = mid;
    else hi = mid;
  }
  return lo;
}

uint8_t glayinline_lay_level_at(const LI_Paragraph * p, size_t cp) {
  return p->bp_count ? p->bp_level[bidi_paragraph_at(p, cp)] : p->para_level;
}

bool glayinline_lay_rtl_at(const LI_Paragraph * p, size_t cp) {
  return p->bp_count ? p->bp_rtl[bidi_paragraph_at(p, cp)] : (p->para_level & 1) != 0;
}

bool glayinline_lay_unit_rtl(const LI_Paragraph * p, size_t unit) {
  return glayinline_lay_rtl_at(p, unit < p->unit_count ? p->units[unit].cp_start : p->length);
}
