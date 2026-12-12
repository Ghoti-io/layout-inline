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
 * The room an initial letter takes beside a band of the text, by `initial-letter-wrap`.
 */

#include "engine.h"
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/outline.h>
#include <math.h>
#include "layout_internal.h"

/** Samples along one flattened segment, and steps in a curve. */
#define SEGMENT_SAMPLES 16
#define CURVE_STEPS 16

/**
 * How far along the letter's line an outline reaches into a band, as the walk of its path finds it. The outline's points
 * are put in layout space by an affine map of the font's units, and the band is measured across the line, in the body's
 * block direction, so the same walk serves a row and a column.
 */
typedef struct {
  double lo, hi;     /* the band, across the line, in increasing order */
  double margin;     /* the shape-margin, which expands the outline by a disc of this radius */
  double reach;      /* the greatest position along the line of the expanded outline inside the band; -INFINITY for none */
  double x0, y0;     /* the current point: along, across */
  double sx, sy;     /* where the contour began */
  double aa[3];      /* along = aa[0] * font x + aa[1] * font y + aa[2] */
  double ca[3];      /* across = ca[0] * font x + ca[1] * font y + ca[2] */
} Reach;

/** One point of the outline: its position along pushed out by the disc's chord at its distance from the band, if within the margin. */
static void reach_point(Reach * r, double along, double across) {
  const double dy = across > r->hi ? across - r->hi : (across < r->lo ? r->lo - across : 0);
  double v;

  if (dy > r->margin) return;
  v = along + sqrt(r->margin * r->margin - dy * dy);
  if (v > r->reach) r->reach = v;
}

/** A straight piece of outline, sampled between where it enters and leaves the band widened by the margin. */
static void reach_segment(Reach * r, double xa, double ya, double xb, double yb) {
  double lo = 0, hi = 1;
  const double top = r->hi + r->margin, bottom = r->lo - r->margin;

  if (ya == yb) {
    if (ya > top || ya < bottom) return;
  }
  else {
    /* The parameters at which the position across is at the widened band's edges. */
    double t1 = (bottom - ya) / (yb - ya), t2 = (top - ya) / (yb - ya);

    if (t1 > t2) {
      const double t = t1;

      t1 = t2;
      t2 = t;
    }
    if (t1 > lo) lo = t1;
    if (t2 < hi) hi = t2;
    if (lo > hi) return;
  }
  for (int i = 0; i <= SEGMENT_SAMPLES; i++) {
    const double t = lo + (hi - lo) * i / SEGMENT_SAMPLES;

    reach_point(r, xa + (xb - xa) * t, ya + (yb - ya) * t);
  }
}

/** A point of the outline, in 26.6 font units, in layout space. */
static void place(const Reach * r, GFNT_Point p, double * along, double * across) {
  const double fx = (double)p.x / 64.0, fy = (double)p.y / 64.0;

  *along = r->aa[0] * fx + r->aa[1] * fy + r->aa[2];
  *across = r->ca[0] * fx + r->ca[1] * fy + r->ca[2];
}

static GFNT_Result sink_move(void * user, GFNT_Point to) {
  Reach * r = user;

  place(r, to, &r->x0, &r->y0);
  r->sx = r->x0;
  r->sy = r->y0;
  return GFNT_OK;
}

static GFNT_Result sink_line(void * user, GFNT_Point to) {
  Reach * r = user;
  double x, y;

  place(r, to, &x, &y);
  reach_segment(r, r->x0, r->y0, x, y);
  r->x0 = x;
  r->y0 = y;
  return GFNT_OK;
}

static GFNT_Result sink_quad(void * user, GFNT_Point control, GFNT_Point to) {
  Reach * r = user;
  double cx, cy, x, y, px = r->x0, py = r->y0;

  place(r, control, &cx, &cy);
  place(r, to, &x, &y);
  for (int i = 1; i <= CURVE_STEPS; i++) {
    const double t = (double)i / CURVE_STEPS, u = 1 - t;
    const double nx = u * u * r->x0 + 2 * u * t * cx + t * t * x, ny = u * u * r->y0 + 2 * u * t * cy + t * t * y;

    reach_segment(r, px, py, nx, ny);
    px = nx;
    py = ny;
  }
  r->x0 = x;
  r->y0 = y;
  return GFNT_OK;
}

static GFNT_Result sink_cubic(void * user, GFNT_Point c1, GFNT_Point c2, GFNT_Point to) {
  Reach * r = user;
  double ax, ay, bx, by, x, y, px = r->x0, py = r->y0;

  place(r, c1, &ax, &ay);
  place(r, c2, &bx, &by);
  place(r, to, &x, &y);
  for (int i = 1; i <= CURVE_STEPS; i++) {
    const double t = (double)i / CURVE_STEPS, u = 1 - t;
    const double nx = u * u * u * r->x0 + 3 * u * u * t * ax + 3 * u * t * t * bx + t * t * t * x;
    const double ny = u * u * u * r->y0 + 3 * u * u * t * ay + 3 * u * t * t * by + t * t * t * y;

    reach_segment(r, px, py, nx, ny);
    px = nx;
    py = ny;
  }
  r->x0 = x;
  r->y0 = y;
  return GFNT_OK;
}

static GFNT_Result sink_close(void * user) {
  Reach * r = user;

  reach_segment(r, r->x0, r->y0, r->sx, r->sy);
  r->x0 = r->sx;
  r->y0 = r->sy;
  return GFNT_OK;
}

/**
 * The greatest position along the letter's line, from its start, that the letter's outlines (expanded by the margin) reach
 * inside the band [top, top + height) of the body; -INFINITY if they reach none of it.
 */
static GLAYINLINE_Result contour_reach(const GLAYINLINE_Layout * layout, const GLAYINLINE_InitialLetterWrapOptions * o,
    double top, double height, double * out, GLAYINLINE_Error * error) {
  static const GFNT_OutlineSink sink = {sink_move, sink_line, sink_quad, sink_cubic, sink_close};
  const GLAYINLINE_Line * line = &layout->lines[0];
  const bool vertical = layout->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  /* Across a column the body's block direction is leftward for the right-to-left modes and rightward for the others. */
  const double block = layout->writing_mode == GLAYINLINE_WRITING_VERTICAL_RL
      || layout->writing_mode == GLAYINLINE_WRITING_SIDEWAYS_RL ? -1 : 1;
  double best = -INFINITY;

  for (size_t ri = 0; ri < line->run_count; ri++) {
    const GLAYINLINE_LineRun * run = &line->runs[ri];
    uint16_t upem = 0;
    GFNT_Error font_error;
    GFNT_Result got;

    if (run->object || !run->glyph_count) continue;
    gfnt_error_clear(&font_error);
    if ((got = gfnt_face_units_per_em(run->face, &upem, &font_error)) != GFNT_OK) {
      return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
    }
    if (!upem || !(run->size > 0)) continue;
    for (size_t g = 0; g < run->glyph_count; g++) {
      const GLAYINLINE_PlacedGlyph * pg = &run->glyphs[g];
      GFNT_Outline * outline = NULL;
      Reach reach;
      double s = run->size / upem;   /* pixels per font unit, for this glyph: a synthetic form is drawn smaller */
      double sx;
      double ox, oy;   /* the glyph's origin across the body and along the line, as the orientation reads it */

      if ((pg->synthetic & GFNT_SYNTHETIC_SMALL_CAP) && run->small_caps_scale > 0) s *= run->small_caps_scale;
      if ((pg->synthetic & GFNT_SYNTHETIC_POSITION) && run->position_scale > 0) s *= run->position_scale;
      sx = run->combined && run->combine_scale > 0 ? s * run->combine_scale : s;   /* a composition is narrowed across the column */
      got = gfnt_face_glyph_outline(run->face, pg->glyph, run->variation, NULL, &outline, &font_error);
      if (got == GFNT_ERR_OOM) {
        return GLAYINLINE_ERR_OOM;
      }
      if (got != GFNT_OK) continue;   /* a glyph with no outline draws nothing */
      reach.lo = top;
      reach.hi = top + height;
      reach.margin = o->shape_margin;
      reach.reach = -INFINITY;
      reach.x0 = reach.y0 = reach.sx = reach.sy = 0;
      /* A glyph's outline is drawn as the glyph's ink is placed: as it is (font x along the line in a row, font y up),
       * or in a column turned a quarter, which sends font x down the column and font y across it. */
      if (run->orientation == GLAYINLINE_ORIENT_RUN_HORIZONTAL || run->orientation == GLAYINLINE_ORIENT_RUN_UPRIGHT) {
        const double along_x = pg->x, across_y = pg->y;

        if (!vertical) {
          reach.aa[0] = sx; reach.aa[1] = 0; reach.aa[2] = along_x;
          reach.ca[0] = 0; reach.ca[1] = -s; reach.ca[2] = o->letter_baseline + (across_y - line->baseline);
        }
        else {
          /* Upright in a column: font x across it, font y up it, so a point is at y - font y down the column. */
          reach.aa[0] = 0; reach.aa[1] = -s; reach.aa[2] = across_y;
          reach.ca[0] = block * sx; reach.ca[1] = 0; reach.ca[2] = o->letter_baseline + block * (along_x - line->baseline);
        }
      }
      else {
        const double turn = run->orientation == GLAYINLINE_ORIENT_RUN_CW ? 1 : -1;   /* a quarter either way */

        ox = pg->x;
        oy = pg->y;
        /* Turned clockwise, font x goes down the column and font y to the right across it; counterclockwise, the reverse. */
        reach.aa[0] = turn * s; reach.aa[1] = 0; reach.aa[2] = oy;
        reach.ca[0] = 0; reach.ca[1] = block * turn * s; reach.ca[2] = o->letter_baseline + block * (ox - line->baseline);
      }
      if (gfnt_outline_decompose(outline, &sink, &reach, &font_error) == GFNT_OK && reach.reach > best) {
        best = reach.reach;
      }
      gfnt_outline_destroy(outline);
    }
  }
  *out = best;
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result initial_letter_exclusion_inner(const GLAYINLINE_Layout * layout,
    const GLAYINLINE_InitialLetterWrapOptions * options, double top, double height, bool first_line, double * width,
    GLAYINLINE_Error * error) {
  double full, reach = -INFINITY;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!layout || !options || !width || !layout->lines || !layout->line_count) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((unsigned)options->wrap > GLAYINLINE_INITIAL_LETTER_WRAP_LENGTH || !__builtin_isfinite(top) || !__builtin_isfinite(height) || !(height > 0)
      || !__builtin_isfinite(options->letter_baseline) || !__builtin_isfinite(options->margin_start) || !__builtin_isfinite(options->margin_end)
      || !__builtin_isfinite(options->shape_margin) || options->shape_margin < 0 || !__builtin_isfinite(options->grid) || options->grid < 0
      || !__builtin_isfinite(options->adjust)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial-letter-wrap option is not finite, or a band is empty, or a margin or grid is negative");
  }
  full = options->margin_start + layout->lines[0].extent + options->margin_end;
  switch (options->wrap) {
    case GLAYINLINE_INITIAL_LETTER_WRAP_NONE:
      *width = full;
      return GLAYINLINE_OK;
    case GLAYINLINE_INITIAL_LETTER_WRAP_GRID:
      if (!(options->grid > 0)) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
            "initial-letter-wrap: grid needs the grid's unit (1ic and the letter-spacing), more than zero");
      }
      /* The end edge lands on the character grid: the exclusion is the next whole multiple of the unit. */
      {
        const double cells = full / options->grid;
        double whole;

        if (!(cells < 9e15)) {
          return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "the grid's unit is too small for the letter's width");
        }
        whole = glayinline_lay_f64(glayinline_lay_i64(cells));
        if (whole < cells - 1e-9) whole += 1;   /* a rounding error of a part in a billion is not a further cell */
        *width = whole * options->grid;
      }
      return GLAYINLINE_OK;
    case GLAYINLINE_INITIAL_LETTER_WRAP_LENGTH:
      /* css-inline-3: a length "behaves the same as first", so a space after the letter makes it none. */
      *width = first_line && !options->followed_by_space ? (full + options->adjust > 0 ? full + options->adjust : 0) : full;
      return GLAYINLINE_OK;
    case GLAYINLINE_INITIAL_LETTER_WRAP_FIRST:
      if (!first_line || options->followed_by_space) {
        *width = full;
        return GLAYINLINE_OK;
      }
      break;
    case GLAYINLINE_INITIAL_LETTER_WRAP_ALL:
      break;
  }
  /* The contour: the start-most point that does not overlap the letter's outline, within the margin box. */
  if ((r = contour_reach(layout, options, top, height, &reach, error)) != GLAYINLINE_OK) {
    return r;
  }
  if (reach == -INFINITY) {
    *width = 0;   /* the band is clear of the letter */
    return GLAYINLINE_OK;
  }
  reach += options->margin_start;
  *width = reach < full ? (reach > 0 ? reach : 0) : full;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_initial_letter_exclusion(const GLAYINLINE_Layout * layout,
    const GLAYINLINE_InitialLetterWrapOptions * options, double top, double height, bool first_line, double * width,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, initial_letter_exclusion_inner(layout, options, top, height, first_line, width, &found), &found);
}
