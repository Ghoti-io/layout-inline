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
 * The cross-section of a shape that text flows into (CSS Shapes 2 `shape-inside`, `shape-subtract`, `shape-padding` and
 * `shape-margin`): asked for a line box between two block positions, where along the line the box can lie. The
 * polygons are in the layout's frame and the arithmetic is exact integers on a power-of-two grid, with no libm.
 *
 * What is measured is the cross-section at the heights between each two vertices (where the edges are straight, so the
 * narrowest and the widest section of a range are at its ends) and, in the rounded part of a padded or margined box,
 * at the heights of a regular sampling that rounds the way that removes a stretch, never adds one.
 */

#include "engine.h"
#include "layout_internal.h"
#include <stdlib.h>
#include <string.h>

#define SHAPE_POINTS_MAX ((size_t)1 << 16)   ///< The vertices of all the regions together.
#define SHAPE_ZONE_STEPS 8                   ///< The steps of the rounded part of a padded box on each side.
#define SHAPE_RANGE ((int64_t)1 << 29)       ///< The most a coordinate on the grid may be.

/** |v|, with no library call. */
static double absd(double v) {
  return v < 0 ? -v : v;
}

/** @p v to the nearest integer, ties away from zero; the caller keeps |v| well inside the range of an int64. */
static int64_t round_i64(double v) {
  return glayinline_lay_i64(v < 0 ? v - 0.5 : v + 0.5);
}

typedef struct { int64_t from, to; } Span;
typedef struct { int64_t x; int dir; } Cross;

typedef struct {
  int32_t * pts;         ///< x, y pairs on the grid.
  size_t * ends;         ///< The end (in points) of each contour.
  size_t contours;
  bool even_odd;
} Region;

struct GLAYINLINE_Shape {
  const GLAYINLINE_Allocator * a;
  double scale;           ///< Grid steps to a caller's unit: a power of two.
  Region * regions;       ///< The inside, then each subtracted shape.
  size_t region_count;
  int64_t padding, margin;
  int64_t top, bottom;    ///< The extent of the inside on the grid.
  int64_t * ys;           ///< All the vertex heights, sorted.
  size_t y_count;
  Cross * crossings;
  size_t crossing_cap;
  Span * s[6];            ///< Scratch for the stretches of a section.
  size_t span_cap;
  int64_t * sample_y, * sample_w;
  size_t sample_cap;
};

static int compare_i64(const void * a, const void * b) {
  const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
  return x < y ? -1 : x > y ? 1 : 0;
}

static int compare_cross(const void * a, const void * b) {
  const int64_t x = ((const Cross *)a)->x, y = ((const Cross *)b)->x;
  return x < y ? -1 : x > y ? 1 : 0;
}

/** @p num / @p den (den > 0) to the nearest integer. */
static int64_t div_round(int64_t num, int64_t den) {
  const int64_t twice = 2 * num + den;
  int64_t q = twice / (2 * den);

  if (twice % (2 * den) < 0) {
    q--;
  }
  return q;
}

/** The integer square root, rounded up: the disc's half-width, never too small. */
static int64_t isqrt_ceil(int64_t v) {
  int64_t lo = 0, hi = (int64_t)1 << 31;

  if (v <= 0) {
    return 0;
  }
  while (lo < hi) {
    const int64_t mid = lo + (hi - lo) / 2;

    if (mid * mid >= v) {
      hi = mid;
    }
    else {
      lo = mid + 1;
    }
  }
  return lo;
}

/**
 * The stretches of the line at height @p y that are inside @p region; @p above takes the edges that begin at or above
 * it and end below it (the section just under the line), else the ones that begin above it and end at or below it (the
 * section just over it). The count.
 */
static size_t section(const GLAYINLINE_Shape * shape, const Region * region, int64_t y, bool above, Span * out) {
  size_t count = 0, n = 0;
  Cross * c = shape->crossings;
  size_t first = 0;

  for (size_t k = 0; k < region->contours; k++) {
    const size_t end = region->ends[k];

    for (size_t i = first; i < end; i++) {
      const size_t next = i + 1 == end ? first : i + 1;
      const int64_t x0 = region->pts[2 * i], y0 = region->pts[2 * i + 1];
      const int64_t x1 = region->pts[2 * next], y1 = region->pts[2 * next + 1];
      const int64_t lo = y0 < y1 ? y0 : y1, hi = y0 < y1 ? y1 : y0;

      if (lo == hi || !(above ? (lo <= y && y < hi) : (lo < y && y <= hi))) {
        continue;
      }
      if (count < shape->crossing_cap) {
        const int64_t dy = y1 - y0;

        c[count].x = x0 + (dy > 0 ? div_round((y - y0) * (x1 - x0), dy) : div_round((y0 - y) * (x1 - x0), -dy));
        c[count].dir = y1 > y0 ? 1 : -1;
        count++;
      }
    }
    first = end;
  }
  if (count > 1) {
    qsort(c, count, sizeof *c, compare_cross);
  }
  {
    int winding = 0;

    for (size_t i = 0; i < count; i++) {
      const bool was = region->even_odd ? (winding & 1) != 0 : winding != 0;
      bool now;

      // Even-odd counts the parity of the crossings, and the sum of directions has the parity of their number.
      winding += c[i].dir;
      now = region->even_odd ? (winding & 1) != 0 : winding != 0;
      if (!was && now) {
        out[n].from = c[i].x;
        out[n].to = c[i].x;
        n++;
      }
      else if (was && !now && n > 0) {
        out[n - 1].to = c[i].x;
      }
    }
  }
  return n;
}

/** The stretches that @p a and @p b have in common. */
static size_t intersect(const Span * a, size_t an, const Span * b, size_t bn, Span * out) {
  size_t i = 0, j = 0, n = 0;

  while (i < an && j < bn) {
    const int64_t from = a[i].from > b[j].from ? a[i].from : b[j].from;
    const int64_t to = a[i].to < b[j].to ? a[i].to : b[j].to;

    if (from < to) {
      out[n].from = from;
      out[n].to = to;
      n++;
    }
    if (a[i].to < b[j].to) {
      i++;
    }
    else {
      j++;
    }
  }
  return n;
}

/** The stretches narrowed by @p w at each end; those with nothing left are gone. */
static size_t narrow(Span * a, size_t n, int64_t w) {
  size_t k = 0;

  for (size_t i = 0; i < n; i++) {
    const int64_t from = a[i].from + w, to = a[i].to - w;

    if (from < to) {
      a[k].from = from;
      a[k].to = to;
      k++;
    }
  }
  return k;
}

/** @p a and @p b as one set of stretches: the union, sorted and merged, in @p tmp (which holds an + bn). */
static size_t unite(Span * a, size_t an, const Span * b, size_t bn, Span * tmp) {
  size_t all = 0, n = 0;

  for (size_t i = 0; i < an; i++) tmp[all++] = a[i];
  for (size_t i = 0; i < bn; i++) tmp[all++] = b[i];
  for (size_t i = 1; i < all; i++) {   // insertion sort: the lists are short
    const Span key = tmp[i];
    size_t j = i;

    while (j > 0 && tmp[j - 1].from > key.from) {
      tmp[j] = tmp[j - 1];
      j--;
    }
    tmp[j] = key;
  }
  for (size_t i = 0; i < all; i++) {
    if (n > 0 && tmp[i].from <= a[n - 1].to) {
      if (tmp[i].to > a[n - 1].to) {
        a[n - 1].to = tmp[i].to;
      }
    }
    else {
      a[n++] = tmp[i];
    }
  }
  return n;
}

/** What is left of @p a once @p b is taken out of it. */
static size_t subtract_spans(const Span * a, size_t an, const Span * b, size_t bn, Span * out) {
  size_t n = 0;

  for (size_t i = 0; i < an; i++) {
    int64_t from = a[i].from;
    const int64_t to = a[i].to;

    for (size_t j = 0; j < bn && from < to; j++) {
      if (b[j].to <= from || b[j].from >= to) {
        continue;
      }
      if (b[j].from > from) {
        out[n].from = from;
        out[n].to = b[j].from;
        n++;
      }
      from = b[j].to > from ? b[j].to : from;
    }
    if (from < to) {
      out[n].from = from;
      out[n].to = to;
      n++;
    }
  }
  return n;
}

/**
 * The heights a region of @p reach is sampled at for a box from @p top to @p bottom: the ends of the box, the vertices
 * between them, and the rounded part above and below (the box moved by a disc of that radius), each with the distance the
 * disc leaves at it. The disc's heights round toward the box and its widths up, so a stretch is left out and never added.
 */
static size_t sample_heights(const GLAYINLINE_Shape * shape, int64_t top, int64_t bottom, int64_t reach) {
  int64_t * ys = shape->sample_y, * w = shape->sample_w;
  size_t n = 0;
  size_t lo = 0, hi = shape->y_count;

#define PUSH(Y, W) \
  do { \
    if (n < shape->sample_cap) { \
      ys[n] = (Y); \
      w[n] = (W); \
      n++; \
    } \
  } while (0)
  if (reach > 0) {
    for (int k = 0; k < SHAPE_ZONE_STEPS; k++) {
      const int64_t d = reach * (SHAPE_ZONE_STEPS - k) / SHAPE_ZONE_STEPS;   // how far above the box

      PUSH(top - d, isqrt_ceil(reach * reach - d * d));
    }
  }
  PUSH(top, reach);
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;

    if (shape->ys[mid] <= top) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  for (size_t i = lo; i < shape->y_count && shape->ys[i] < bottom; i++) {
    if (n == 0 || shape->ys[i] > ys[n - 1]) {
      PUSH(shape->ys[i], reach);
    }
  }
  if (bottom > top) {
    PUSH(bottom, reach);
  }
  if (reach > 0) {
    for (int k = 1; k <= SHAPE_ZONE_STEPS; k++) {
      const int64_t d = reach * k / SHAPE_ZONE_STEPS;

      PUSH(bottom + d, isqrt_ceil(reach * reach - d * d));
    }
  }
#undef PUSH
  return n;
}

/**
 * Where along the lines from @p top to @p bottom a box of that height can go, for a region: @p inside takes the
 * stretches in the region at every height of the box, narrowed by @p reach (and the rounding of the box); otherwise the
 * ones the region, grown by @p reach, takes at any height. Into @p out (scratch: s[1], s[2], s[3], s[4]); the count.
 */
static size_t region_band(const GLAYINLINE_Shape * shape, const Region * region, bool inside, int64_t top, int64_t bottom,
    int64_t reach, Span * out) {
  const size_t n = sample_heights(shape, top, bottom, reach);
  const size_t pairs = n > 1 ? n - 1 : n;
  size_t count = 0;
  bool first = true;
  Span * a = shape->s[1], * b = shape->s[2], * c = shape->s[3], * m = shape->s[4];

  for (size_t i = 0; i < pairs; i++) {
    const bool single = n == 1;
    const int64_t ya = shape->sample_y[i], yb = single ? ya : shape->sample_y[i + 1];
    int64_t here;
    size_t an, bn;

    if (!single && !(ya < yb)) {
      continue;
    }
    here = single ? shape->sample_w[i]
                  : (shape->sample_w[i] > shape->sample_w[i + 1] ? shape->sample_w[i] : shape->sample_w[i + 1]);
    an = section(shape, region, ya, true, a);
    // A box of no height is the line at one height: the stretches just under it and just over it both count, so that
    // the edge of a region belongs to the region (inside) and the edge of a subtracted one is clear of it.
    bn = section(shape, region, single ? ya : yb, false, b);
    if (single && inside) {
      const size_t cn = unite(a, an, b, bn, m);   // merged and sorted, in a

      memcpy(out, a, cn * sizeof *a);
      count = cn;
      first = false;
      continue;
    }
    if (inside) {
      size_t cn = intersect(a, an, b, bn, c);

      cn = narrow(c, cn, here);
      if (first) {
        memcpy(out, c, cn * sizeof *c);
        count = cn;
        first = false;
      }
      else {
        const size_t mn = intersect(out, count, c, cn, m);

        memcpy(out, m, mn * sizeof *m);
        count = mn;
      }
    }
    else {
      // The stretch the region takes over the range is the hull of its ends where they match, else both of them.
      size_t hn = 0;

      if (single) {
        hn = intersect(a, an, b, bn, c);   // only the inside of the region, which the edge is not
        memcpy(out, c, hn * sizeof *c);
        count = hn;
        first = false;
        continue;
      }
      if (an == bn) {
        for (size_t k = 0; k < an; k++) {
          c[hn].from = (a[k].from < b[k].from ? a[k].from : b[k].from) - here;
          c[hn].to = (a[k].to > b[k].to ? a[k].to : b[k].to) + here;
          hn++;
        }
      }
      else {
        memcpy(c, a, an * sizeof *a);
        hn = unite(c, an, b, bn, m);
        for (size_t k = 0; k < hn; k++) {
          c[k].from -= here;
          c[k].to += here;
        }
      }
      if (first) {
        memcpy(out, c, hn * sizeof *c);
        count = hn;
        first = false;
      }
      else {
        count = unite(out, count, c, hn, m);
      }
    }
  }
  return count;
}

void glayinline_shape_free(GLAYINLINE_Shape * shape) {
  const GLAYINLINE_Allocator * a;

  if (!shape) {
    return;
  }
  a = shape->a;
  for (size_t i = 0; i < shape->region_count; i++) {
    a->free_fn(a->ctx, shape->regions[i].pts);
    a->free_fn(a->ctx, shape->regions[i].ends);
  }
  a->free_fn(a->ctx, shape->regions);
  a->free_fn(a->ctx, shape->ys);
  a->free_fn(a->ctx, shape->crossings);
  a->free_fn(a->ctx, shape->s[0]);
  a->free_fn(a->ctx, shape->sample_y);
  a->free_fn(a->ctx, shape->sample_w);
  a->free_fn(a->ctx, shape);
}

/** A region's polygons on the grid: contours of fewer than three points have no inside and are dropped. */
static GLAYINLINE_Result region_in(GLAYINLINE_Shape * shape, const GLAYINLINE_ShapeRegion * in, Region * out,
    size_t * points, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * a = shape->a;
  size_t kept = 0, contours = 0, start = 0;

  memset(out, 0, sizeof *out);
  out->even_odd = in->even_odd;
  if ((in->point_count && !in->points) || (in->contour_count && !in->contour_ends)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a shape region has points but no contours");
  }
  for (size_t k = 0; k < in->contour_count; k++) {
    const size_t end = in->contour_ends[k];

    if (end < start || end > in->point_count) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "the contours of a shape region are not in order");
    }
    if (end - start >= 3) {
      kept += end - start;
      contours++;
    }
    start = end;
  }
  if (*points + kept > SHAPE_POINTS_MAX) {
    return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE,
        "the shapes have more points than the layout keeps");
  }
  *points += kept;
  out->pts = a->calloc_fn(a->ctx, kept ? 2 * kept : 1, sizeof *out->pts);
  out->ends = a->calloc_fn(a->ctx, contours ? contours : 1, sizeof *out->ends);
  if (!out->pts || !out->ends) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the shape");
  }
  {
    size_t at = 0;

    start = 0;
    for (size_t k = 0; k < in->contour_count; k++) {
      const size_t end = in->contour_ends[k];

      if (end - start >= 3) {
        for (size_t i = start; i < end; i++, at++) {
          const double x = in->points[2 * i] * shape->scale, y = in->points[2 * i + 1] * shape->scale;

          out->pts[2 * at] = (int32_t)round_i64(x);
          out->pts[2 * at + 1] = (int32_t)round_i64(y);
        }
        out->ends[out->contours++] = at;
      }
      start = end;
    }
  }
  return GLAYINLINE_OK;
}

static bool region_finite(const GLAYINLINE_ShapeRegion * r, double * biggest) {
  for (size_t i = 0; i < 2 * r->point_count && r->points; i++) {
    const double v = absd(r->points[i]);

    if (!(v < 1e300)) {
      return false;
    }
    if (v > *biggest) {
      *biggest = v;
    }
  }
  return true;
}

static GLAYINLINE_Result shape_create_inner(const GLAYINLINE_ShapeOptions * options, GLAYINLINE_Shape ** out,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * a;
  GLAYINLINE_Shape * shape;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  double biggest = 0;
  size_t points = 0, edges = 0;
  bool any = false;

  glayinline_error_clear(error);
  if (!options || !out || !options->inside || (options->subtract_count && !options->subtract)
      || !(options->padding >= 0) || !(options->margin >= 0) || !(options->padding < 1e300)
      || !(options->margin < 1e300)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a shape needs an inside, and a padding and a margin that are not negative");
  }
  *out = NULL;
  a = options->allocator ? options->allocator : glayinline_allocator_default();
  if (!region_finite(options->inside, &biggest)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a shape has a point that is not a finite number");
  }
  for (size_t i = 0; i < options->subtract_count; i++) {
    if (!region_finite(&options->subtract[i], &biggest)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a shape has a point that is not a finite number");
    }
  }
  shape = a->calloc_fn(a->ctx, 1, sizeof *shape);
  if (!shape) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the shape");
  }
  shape->a = a;
  // The finest power-of-two grid, at most 1/64, that holds the shapes and the distances.
  {
    const double extent = biggest + options->padding + options->margin;

    shape->scale = 64;
    while (extent * shape->scale >= (double)SHAPE_RANGE && shape->scale > 1.0 / 1048576) {
      shape->scale /= 2;
    }
    if (extent * shape->scale >= (double)SHAPE_RANGE) {
      glayinline_shape_free(shape);
      return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "a shape is larger than the layout can hold");
    }
  }
  shape->padding = round_i64(options->padding * shape->scale);
  shape->margin = round_i64(options->margin * shape->scale);
  shape->regions = a->calloc_fn(a->ctx, 1 + options->subtract_count, sizeof *shape->regions);
  if (!shape->regions) {
    glayinline_shape_free(shape);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the shape");
  }
  // Only now: free walks this many regions.
  shape->region_count = 1 + options->subtract_count;
  for (size_t i = 0; i < shape->region_count && r == GLAYINLINE_OK; i++) {
    r = region_in(shape, i ? &options->subtract[i - 1] : options->inside, &shape->regions[i], &points, error);
    if (r != GLAYINLINE_OK) {
      // region_in left the arrays it made on the region; count it so that free reaches them.
      shape->region_count = i + 1;
    }
  }
  if (r != GLAYINLINE_OK) {
    glayinline_shape_free(shape);
    return r;
  }
  for (size_t i = 0; i < shape->region_count; i++) {
    for (size_t k = 0; k < shape->regions[i].contours; k++) {
      const size_t start = k ? shape->regions[i].ends[k - 1] : 0, end = shape->regions[i].ends[k];

      edges += end - start;
      if (i == 0) {
        for (size_t p = start; p < end; p++) {
          const int64_t y = shape->regions[0].pts[2 * p + 1];

          if (!any || y < shape->top) shape->top = y;
          if (!any || y > shape->bottom) shape->bottom = y;
          any = true;
        }
      }
    }
  }
  shape->y_count = 0;
  shape->ys = a->calloc_fn(a->ctx, points + 1, sizeof *shape->ys);
  shape->crossing_cap = edges + 1;
  shape->crossings = a->calloc_fn(a->ctx, shape->crossing_cap, sizeof *shape->crossings);
  shape->span_cap = 2 * edges + 8;
  shape->s[0] = a->calloc_fn(a->ctx, 6 * shape->span_cap, sizeof(Span));
  shape->sample_cap = points + 2 * SHAPE_ZONE_STEPS + 4;
  shape->sample_y = a->calloc_fn(a->ctx, shape->sample_cap, sizeof *shape->sample_y);
  shape->sample_w = a->calloc_fn(a->ctx, shape->sample_cap, sizeof *shape->sample_w);
  if (!shape->ys || !shape->crossings || !shape->s[0] || !shape->sample_y || !shape->sample_w) {
    glayinline_shape_free(shape);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the shape");
  }
  for (size_t i = 1; i < 6; i++) {
    shape->s[i] = shape->s[0] + i * shape->span_cap;
  }
  for (size_t i = 0; i < shape->region_count; i++) {
    for (size_t p = 0; p < (shape->regions[i].contours ? shape->regions[i].ends[shape->regions[i].contours - 1] : 0); p++) {
      shape->ys[shape->y_count++] = shape->regions[i].pts[2 * p + 1];
    }
  }
  if (shape->y_count > 1) {
    qsort(shape->ys, shape->y_count, sizeof *shape->ys, compare_i64);
  }
  *out = shape;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_shape_create(const GLAYINLINE_ShapeOptions * options, GLAYINLINE_Shape ** out,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, shape_create_inner(options, out, &found), &found);
}

double glayinline_shape_grid(const GLAYINLINE_Shape * shape) {
  return shape ? 1.0 / shape->scale : 0;
}

GLAYINLINE_Result glayinline_shape_extent(const GLAYINLINE_Shape * shape, double * top, double * bottom) {
  if (!shape || !top || !bottom) {
    return GLAYINLINE_ERR_INVALID;
  }
  *top = glayinline_lay_f64(shape->top + shape->padding) / shape->scale;
  *bottom = glayinline_lay_f64(shape->bottom - shape->padding) / shape->scale;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_shape_boxes(void * ctx, double top, double height, GLAYINLINE_Segment * segments,
    size_t capacity, size_t * count, double * next_top) {
  GLAYINLINE_Shape * shape = ctx;
  int64_t t, b;
  size_t n;
  Span * allowed;

  if (!shape || !segments || !count || !next_top || !(height >= 0) || !(absd(top) < 1e300) || !(height < 1e300)) {
    return GLAYINLINE_ERR_INVALID;
  }
  *count = 0;
  *next_top = top;
  // A box beyond the grid's range lies outside every shape on it.
  if (absd(top) * shape->scale >= (double)SHAPE_RANGE || (top + height) * shape->scale >= (double)SHAPE_RANGE) {
    return GLAYINLINE_OK;
  }
  t = round_i64(top * shape->scale);
  b = round_i64((top + height) * shape->scale);
  if (b < t) {
    b = t;
  }
  // The shape's top edge is in the shape: a box of no height on it is not above it.
  if (b + shape->padding < shape->top || (b + shape->padding == shape->top && !(b == t && shape->padding == 0))) {
    // Above the shape: nothing until the box (and the disc round it) reaches it.
    const double reach = glayinline_lay_f64(shape->top - shape->padding - (b - t)) / shape->scale;

    if (reach > top) {
      *next_top = reach;
    }
    return GLAYINLINE_OK;
  }
  allowed = shape->s[0];
  n = region_band(shape, &shape->regions[0], true, t, b, shape->padding, allowed);
  for (size_t s = 1; s < shape->region_count && n > 0; s++) {
    const size_t fn = region_band(shape, &shape->regions[s], false, t, b, shape->margin, shape->s[5]);
    // The forbidden stretches are in s[5]; what is left goes to s[1] (free after the band's work) and back.
    const size_t left = subtract_spans(allowed, n, shape->s[5], fn, shape->s[1]);

    memcpy(allowed, shape->s[1], left * sizeof *allowed);
    n = left;
  }
  {
    size_t out = 0;

    for (size_t i = 0; i < n; i++) {
      if (allowed[i].to > allowed[i].from) {
        if (out == capacity) {
          return GLAYINLINE_ERR_LIMIT;
        }
        segments[out].start = glayinline_lay_f64(allowed[i].from) / shape->scale;
        segments[out].width = glayinline_lay_f64(allowed[i].to - allowed[i].from) / shape->scale;
        out++;
      }
    }
    *count = out;
  }
  return GLAYINLINE_OK;
}
