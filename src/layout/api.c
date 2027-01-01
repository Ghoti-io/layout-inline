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
 * The public API: the caller's lengths, as doubles, converted to the engine's 26.6 at one scale per
 * paragraph and back (documentation/design.md section 3).
 *
 * The scale. The engine works in 26.6 fixed point; a paragraph is laid out at a scale s, in 26.6 units per
 * caller unit, chosen so that the first span's em is a whole power-of-two multiple of its face's units per
 * em: s = upem * 2^j / size. Every advance of that face, a whole number of font units, is then a whole
 * number of 26.6 units, so nothing that sums them rounds: the result in the caller's units is the same at
 * any scale of the same form, and a line that fits exactly fits. j is the smallest power that puts the
 * smallest em in the paragraph (spans and annotations) at 16 px or more, bounded above so that the largest
 * em stays at most 256 px, which keeps at least 131,072 of the largest ems inside 26.6's range; a span
 * small enough that both cannot hold rounds instead. Below j = 0 the first face is no longer exact; only a
 * paragraph whose em is more than 256 px at j = 0 (units per em above 16,384) goes there.
 *
 * Conversion. A length goes in as round_half_away(v * s) and comes out as v = n / s. For an integer n under 2^52 the
 * round trip round_half_away((n / s) * s) is n, so a width this library returns, passed back as an inline size,
 * is the same 26.6 width and breaks the same way. Every input is checked: NaN is refused, an infinity is
 * refused except GLAYINLINE_UNBOUNDED where a width may be unbounded, a negative value where none is
 * meaningful is refused. A length of a paragraph outside 26.6's range at the scale is made shorter (held() and what
 * follows it); any other value outside it is GLAYINLINE_ERR_LIMIT.
 */

#include "engine.h"
#include "layout_internal.h"

#include <ghoti.io/font/face.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

/** The smallest em the scale aims for, and the largest it allows, in 26.6 (16 px and 256 px). */
#define API_MIN_EM (16.0 * 64.0)
#define API_MAX_EM (256.0 * 64.0)
/** The largest magnitude a converted length may have: inside int32, with room for the engine's sums. */
#define API_LIMIT ((double)(INT32_MAX / 2))
/* A length longer than this is a large one, and what the large ones of a paragraph may take in all, each as often as a line has it: along the line, where their sum and the text's stay in the range a width has (layout_beyond_range()), and across it,
 * where the lines' sum stays in 31 bits. */
#define API_LARGE (API_LIMIT / 1024)
#define API_ALONG (API_LIMIT * 0.75)
/* An indent longer than this is held to it: half the range, which leaves the rest of the line the other half. */
#define API_INDENT 536870912.0
#define API_ACROSS (API_LIMIT * 1.75)

/* ------------------------------------------------------------------- exact arithmetic, without libm */
/* Nothing here is approximate, so nothing here needs libm, whose implementations differ by platform:
   halving and doubling are exact in binary, and so is the fractional part of a double under 2^52. */

/** Not a number, or an infinity. */
static bool not_finite(double v) {
  return !(v - v == 0.0);
}

static double magnitude(double v) {
  return v < 0 ? -v : v;
}

/** @p v times 2^@p e. */
static double times_pow2(double v, int e) {
  for (; e > 0; e--) {
    v *= 2.0;
  }
  for (; e < 0; e++) {
    v *= 0.5;
  }
  return v;
}

/** @p v rounded to the nearest integer, halves away from zero; |v| under 2^52. */
static int64_t round_half_away(double v) {
  int64_t t = glayinline_lay_i64(v);   /* toward zero */
  double frac = v - glayinline_lay_f64(t); /* exact */

  if (frac >= 0.5) {
    t++;
  }
  else if (frac <= -0.5) {
    t--;
  }
  return t;
}

struct GLAYINLINE_Paragraph {
  LI_Paragraph * engine;
  double scale;                   ///< 26.6 units per caller unit.
  const GLAYINLINE_Allocator * allocator;
  LI_InlineObject * objects;      ///< The inline-object descriptors the engine keeps pointers to.
  bool clamped;                   ///< One of them, or the indent, is shorter than it was given.
  double text_indent;             ///< The option, as much of it as is used.
};

/* ------------------------------------------------------------------------------------------ the scale */

static void sizes_of_annotations(const GLAYINLINE_Annotation * a, size_t count, double * lo, double * hi) {
  for (size_t i = 0; a && i < count; i++) {
    if (a[i].style.size > 0) {
      *lo = a[i].style.size < *lo ? a[i].style.size : *lo;
      *hi = a[i].style.size > *hi ? a[i].style.size : *hi;
    }
    for (size_t k = 0; a[i].spans && k < a[i].span_count; k++) {
      const double s = a[i].spans[k].style.size;
      if (s > 0 && !not_finite(s)) {
        *lo = s < *lo ? s : *lo;
        *hi = s > *hi ? s : *hi;
      }
    }
    for (size_t k = 0; a[i].boxes && k < a[i].box_count; k++) {
      const double s = a[i].boxes[k].style.size;
      if (s > 0 && !not_finite(s)) {
        *lo = s < *lo ? s : *lo;
        *hi = s > *hi ? s : *hi;
      }
    }
    sizes_of_annotations(a[i].children, a[i].child_count, lo, hi);
  }
}

/**
 * The scale, in 26.6 units per caller unit, for a paragraph whose first span has @p size and its face @p upem
 * units per em, and whose ems run from @p lo to @p hi (all positive and finite): s = upem * 2^j * 64 / size /
 * 64, with j = min(max(j0, 0), jcap), where j0 is the smallest power that puts the smallest em at API_MIN_EM
 * or more and jcap the largest that keeps the largest em at API_MAX_EM or less. j is not negative unless
 * jcap is, which keeps the first face exact.
 */
static double choose_scale(double size, double upem, double lo, double hi) {
  int j0 = -64;
  int jcap = 64;
  int j;

  while (j0 < 64 && lo * times_pow2(upem, j0) / size < API_MIN_EM) {
    j0++;
  }
  while (jcap > -1100 && hi * times_pow2(upem, jcap) / size > API_MAX_EM) {
    jcap--;
  }
  j = j0 > 0 ? j0 : 0;
  if (j > jcap) {
    j = jcap;
  }
  /* A power of two makes every advance whole, but a length of whole caller units is then whole only when size
   * divides upem * 2^j (a 30 px em on 1000 units is 66.67 per pixel, so 2 px is 133 and the sum of five is 0.025 px
   * short). Any whole k does as well for the advances, so take the first k from 2^j up, while the largest em is at
   * most four times the usual cap, that makes the scale a whole number of units per caller unit; none, keep the
   * power of two. */
  const double base = times_pow2(upem, j) / size;
  /* A size next to nothing has a scale past what an int64 holds: it is left as it is, as every number that large is whole. The
   * bound leaves room for the k below. */
  if (base < 1e15 && base != glayinline_lay_f64(glayinline_lay_i64(base)) && jcap >= 0 && j >= 0 && j < 30) {
    const double k0 = times_pow2(1.0, j);
    for (double k = k0 + 1.0; k <= k0 + 4096.0 && hi * upem * k / size <= 4.0 * API_MAX_EM; k += 1.0) {
      const double scale = upem * k / size;

      if (scale == glayinline_lay_f64(glayinline_lay_i64(scale))) {
        return scale;
      }
    }
  }
  return base;
}

/* -------------------------------------------------------------------------------------- conversions */

/** A length in: finite, nonnegative unless @p sign, inside range. */
static GLAYINLINE_Result to26(double v, double scale, bool sign, GFNT_F26Dot6 * out) {
  double w;

  if (not_finite(v) || (!sign && v < 0)) {
    return GLAYINLINE_ERR_INVALID;
  }
  w = v * scale;
  if (magnitude(w) > API_LIMIT) {
    return GLAYINLINE_ERR_LIMIT;
  }
  *out = (GFNT_F26Dot6)round_half_away(w);
  return GLAYINLINE_OK;
}

/** The distance between tab stops in: 0 asks for the paragraph's or the default, so a length that rounds to 0 is one unit. */
static GLAYINLINE_Result tab_in(double v, double scale, GFNT_F26Dot6 * out) {
  const GLAYINLINE_Result r = to26(v, scale, false, out);

  if (r == GLAYINLINE_OK && *out == 0 && v > 0) *out = 1;
  return r;
}

/** A length across the line in, in engine units and not rounded to one. */
static GLAYINLINE_Result exact_in(double v, double scale, bool sign, double * out) {
  GFNT_F26Dot6 n = 0;
  const GLAYINLINE_Result r = to26(v, scale, sign, &n);

  /* What the product of two doubles is off by is not a part of a step. */
  *out = r != GLAYINLINE_OK ? 0 : magnitude(v * scale - (double)n) < 1.0 / 1048576 ? (double)n : v * scale;
  return r;
}

/** A length along the line in, and what the nearest step leaves out of it (object_parts.c). */
static GLAYINLINE_Result along_in(double v, double scale, bool sign, GFNT_F26Dot6 * out, LI_Part * part) {
  const GLAYINLINE_Result r = to26(v, scale, sign, out);
  double rest = r == GLAYINLINE_OK ? v * scale - (double)*out : 0;

  /* What the product of two doubles is off by is not a part of a step. */
  if (magnitude(rest) < 1.0 / 1048576) rest = 0;
  *part = (LI_Part)round_half_away(rest * (double)LI_PART_ONE);
  return r;
}

/** @p v at the end of the range of @p scale where it is past it, and *@p clamped set; NaN and the infinities as they are. */
static double held_place(double v, double scale, bool * clamped) {
  if (not_finite(v) || !(magnitude(v * scale) > API_LIMIT)) {
    return v;
  }
  *clamped = true;
  return (v < 0 ? -(API_LIMIT - 1) : API_LIMIT - 1) / scale;
}

/** A ratio in (a multiple, a fraction): finite, nonnegative unless @p sign, as 16.16. */
static GLAYINLINE_Result to16(double v, bool sign, int32_t * out) {
  if (not_finite(v) || (!sign && v < 0)) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (magnitude(v) >= 32767.0) {
    return GLAYINLINE_ERR_LIMIT;
  }
  *out = (int32_t)round_half_away(v * 65536.0);
  return GLAYINLINE_OK;
}

/** A length along the line out, with what the grid leaves out of it. */
static double along_out(GFNT_F26Dot6 v, LI_Part part, double scale) {
  return ((double)v + (double)part / (double)LI_PART_ONE) / scale;
}

static double from26(GFNT_F26Dot6 v, double scale) {
  return (double)v / scale;
}

static GLAYINLINE_Rect rect_out(LI_Rect r, double scale) {
  GLAYINLINE_Rect o = {from26(r.x, scale), from26(r.y, scale), from26(r.width, scale), from26(r.height, scale)};

  return o;
}

static GLAYINLINE_Result rect_in(GLAYINLINE_Rect r, double scale, bool sized, LI_Rect * out) {
  GLAYINLINE_Result res;

  if ((res = to26(r.x, scale, true, &out->x)) != GLAYINLINE_OK || (res = to26(r.y, scale, true, &out->y)) != GLAYINLINE_OK
      || (res = to26(r.width, scale, !sized, &out->width)) != GLAYINLINE_OK
      || (res = to26(r.height, scale, !sized, &out->height)) != GLAYINLINE_OK) {
    return res;
  }
  return GLAYINLINE_OK;
}

/** A baseline-shift value of a style or an inline object: a length, a percentage (a fraction), or nothing. */
static GLAYINLINE_Result align_in(GLAYINLINE_BaselineShift kind, double v, double scale, int32_t * out,
    double * exact) {
  *out = 0;
  *exact = 0;
  if (kind == GLAYINLINE_BASELINE_SHIFT_LENGTH) {
    GFNT_F26Dot6 n = 0;
    GLAYINLINE_Result r = to26(v, scale, true, &n);

    *out = n;
    return r == GLAYINLINE_OK ? exact_in(v, scale, true, exact) : r;
  }
  if (kind == GLAYINLINE_BASELINE_SHIFT_PERCENTAGE) {
    *exact = v;
    return to16(v, true, out);
  }
  return not_finite(v) ? GLAYINLINE_ERR_INVALID : GLAYINLINE_OK;
}

typedef struct {
  const GLAYINLINE_Allocator * allocator;
  double scale;
  LI_InlineObject * objects;
  size_t object_count;
  size_t object_cap;
  double along, across;   ///< The steps the large lengths have taken of API_ALONG and API_ACROSS.
  double line_height, line_step, tab, line_padding;   ///< The longest large ones so far, in steps, where only the longest counts.
  double tabs;            ///< The tabs in the text.
  double spacing;         ///< The longest a letter or word spacing of the text at hand may be, in steps (hold_spacing()).
  bool no_wrap;           ///< The text is on one line, or on those its forced breaks make.
  bool breaks;            ///< A line feed in the text is a forced break.
  bool clamped;
  bool ruby_em_leading;   // GLAYINLINE_ParagraphOptions::ruby_em_leading, for the annotations
} Convert;

static double least_of(double a, double b) {
  return a < b ? a : b;
}

static double most_of(double a, double b) {
  return a > b ? a : b;
}

/** @p v with the magnitude @p steps, which is less than its own; the paragraph is then a clamped one. */
static double shortened(Convert * c, double v, double steps) {
  /* A step under the limit, which the quotient times the scale may be a little over. */
  steps = glayinline_lay_f64(glayinline_lay_i64(least_of(steps, API_LIMIT - 1))) / c->scale;
  c->clamped = true;
  return v < 0 ? -steps : steps;
}

/**
 * A length no longer than one may be and than the large ones have left of @p all, of which it is taken. None is made shorter
 * than @p floor.
 */
static double held(Convert * c, double v, double floor, double all, double * taken) {
  const double steps = magnitude(v) * c->scale;
  const double room = most_of(least_of(all - *taken, API_LIMIT), floor);

  if (not_finite(v) || !(steps > API_LARGE)) {
    return v;
  }
  *taken += least_of(steps, room);
  return steps > room ? shortened(c, v, room) : v;
}

/** A length of an inline object. */
static double held_object(Convert * c, double v, double all, double * taken) {
  return held(c, v, 0, all, taken);
}

/** As held(), of a length of which a line has the longest and not the sum: @p longest is that, in steps. */
static double held_longest(Convert * c, double v, double uses, double all, double * taken, double * longest) {
  const double steps = magnitude(v) * c->scale;

  if (not_finite(v) || !(steps > API_LARGE)) {
    return v;
  }
  if (steps > *longest) {
    const double room = most_of(least_of(*longest + most_of(all - *taken, 0) / most_of(uses, 1), API_LIMIT), API_LARGE);
    const double most = least_of(steps, room);

    *taken += most_of(most - *longest, 0) * uses;
    *longest = most_of(most, *longest);
  }
  return steps > *longest ? shortened(c, v, *longest) : v;
}

/** An edge of a box along the line. */
static double held_edge(Convert * c, double v) {
  return held(c, v, API_LARGE, API_ALONG, &c->along);
}

/** A length across the line. The lines themselves are held where they are stacked (LI_BLOCK_END). */
static double held_across(Convert * c, double v) {
  return held(c, v, API_LARGE, API_ACROSS, &c->across);
}

/** The most steps a line of a text has of spacing, where none is longer than @p most: a line ends only at a forced break. */
static double spacing_of_line(const Convert * c, const char * text, size_t length, const GLAYINLINE_TextSpan * spans,
    size_t span_count, const GLAYINLINE_TextStyle * style, double most) {
  double line = 0, longest = 0;
  size_t at = 0;

  for (size_t i = 0; i < (spans ? span_count : 1) && at < length; i++) {
    const GLAYINLINE_TextStyle * own = spans ? &spans[i].style : style;
    const size_t end = spans && spans[i].length < length - at ? at + spans[i].length : length;
    const double words = least_of(magnitude(own->word_spacing) * c->scale, most);
    /* A case mapping gives at most three letters for one, and so do small capitals, of a character or of what a mapping made of it. */
    const double letters = least_of(magnitude(own->letter_spacing) * c->scale, most) * (own->text_transform || own->caps ? 3 : 1);

    while (at < end) {
      uint32_t cp = 0;
      bool valid = false;
      const size_t bytes = guni_utf8_decode(text + at, end - at, &cp, &valid);

      at += bytes ? bytes : 1;
      if (cp == '\n' && c->breaks) {
        line = 0;
        continue;
      }
      line += letters + (glayinline_lay_is_word_separator(cp) ? words : 0);
      longest = most_of(longest, line);
    }
  }
  return longest;
}

/**
 * Find Convert::spacing for a text, of the style of each of its spans or, with none, of @p style: a letter and a word spacing are
 * used as often as the text has letters and spaces, so the longest of them are held to the greatest length with which its longest
 * line is in the range. That is the whole range a paragraph's content has where the text wraps, whose lines are shorter, and as
 * much of API_ALONG as is left where it does not or one alone is a large length. What it takes counts for the edges.
 */
static void hold_spacing(Convert * c, const char * text, size_t length, const GLAYINLINE_TextSpan * spans, size_t span_count,
    const GLAYINLINE_TextStyle * style) {
  const double left = most_of(API_ALONG - c->along, API_LARGE);
  double greatest = 0, sum;

  c->spacing = API_LIMIT;
  for (size_t i = 0; i < (spans ? span_count : 1); i++) {
    const GLAYINLINE_TextStyle * own = spans ? &spans[i].style : style;

    if (not_finite(own->letter_spacing) || not_finite(own->word_spacing)) {
      return;   /* refused where it is read */
    }
    greatest = most_of(greatest, most_of(magnitude(own->letter_spacing), magnitude(own->word_spacing)) * c->scale);
  }
  if (!text || greatest * 4 * (double)length <= API_LARGE) {
    return;   /* of no letter, or too short to count */
  }
  const double all = c->no_wrap || greatest > API_LARGE ? left : 2 * left;

  sum = spacing_of_line(c, text, length, spans, span_count, style, API_LIMIT);
  if (sum > all) {
    int64_t low = 0, high = glayinline_lay_i64(API_LIMIT);

    while (low < high) {
      const int64_t middle = low + (high - low + 1) / 2;

      if (spacing_of_line(c, text, length, spans, span_count, style, glayinline_lay_f64(middle)) <= all) {
        low = middle;
      }
      else {
        high = middle - 1;
      }
    }
    c->spacing = glayinline_lay_f64(low);
    sum = spacing_of_line(c, text, length, spans, span_count, style, c->spacing);
  }
  if (sum > API_LARGE) {
    c->along += sum;
  }
}

/** A spacing of the text hold_spacing() was given. */
static double held_spacing(Convert * c, double v) {
  return !not_finite(v) && magnitude(v) * c->scale > c->spacing ? shortened(c, v, c->spacing) : v;
}

/**
 * The first-line indent, no longer than API_INDENT: a style sheet hides text with one of any length (`text-indent:
 * -1000000em`), and past that every one puts the line in the same place, far outside its box.
 */
static double held_indent(Convert * c, double v) {
  const double steps = magnitude(v) * c->scale;

  if (not_finite(v) || !(steps > API_LARGE)) {
    return v;
  }
  c->along += least_of(steps, API_INDENT);
  return steps > API_INDENT ? shortened(c, v, API_INDENT) : v;
}

/** A length that is compared with the room of a line and never added to it. */
static double held_room(Convert * c, double v) {
  return not_finite(v) || !(magnitude(v) * c->scale > API_LIMIT) ? v : shortened(c, v, API_LIMIT);
}

/** A baseline shift's value, held where it is a length. */
static double shift_of(Convert * c, GLAYINLINE_BaselineShift kind, double v) {
  return kind == GLAYINLINE_BASELINE_SHIFT_LENGTH ? held_across(c, v) : v;
}

static GLAYINLINE_Result object_in(Convert * c, const GLAYINLINE_InlineObject * o, const LI_InlineObject ** out) {
  LI_InlineObject * n;
  GLAYINLINE_Result r;

  if (c->object_count == c->object_cap) {
    size_t cap = c->object_cap ? 2 * c->object_cap : 8;
    LI_InlineObject * grown = c->allocator->realloc_fn(c->allocator->ctx, c->objects, cap * sizeof *grown);

    if (!grown) {
      return GLAYINLINE_ERR_OOM;
    }
    c->objects = grown;
    c->object_cap = cap;
  }
  n = &c->objects[c->object_count];
  memset(n, 0, sizeof *n);
  if ((r = along_in(held_object(c, o->advance, API_ALONG, &c->along), c->scale, false, &n->advance,
               &n->advance_part)) != GLAYINLINE_OK
      || (r = exact_in(held_object(c, o->ascent, API_ACROSS, &c->across), c->scale, true, &n->exact_ascent)) != GLAYINLINE_OK
      || (r = exact_in(held_object(c, o->descent, API_ACROSS, &c->across), c->scale, true, &n->exact_descent)) != GLAYINLINE_OK
      || (r = align_in(o->baseline_shift, shift_of(c, o->baseline_shift, o->baseline_shift_value), c->scale, &n->baseline_shift_value,
              &n->baseline_shift_exact)) != GLAYINLINE_OK) {
    return r;
  }
  n->ascent = (GFNT_F26Dot6)glayinline_lay_unit(n->exact_ascent);
  n->descent = (GFNT_F26Dot6)glayinline_lay_unit(n->exact_descent);
  n->alignment = o->alignment;
  n->baseline_shift = o->baseline_shift;
  n->break_transparent = o->break_transparent;
  n->break_glue = o->break_glue;
  n->break_keeps_glue = o->break_keeps_glue;
  n->leader = o->leader;
  n->as_text = o->as_text;
  n->no_line_height = o->no_line_height;
  n->wrap_before = o->wrap_before;
  n->wrap_after = o->wrap_after;
  n->break_before = o->break_before;
  n->break_after = o->break_after;
  n->user = o->user;
  /* The index, not the address: the array may still move. Fixed up once it is complete. */
  *out = (const LI_InlineObject *)(uintptr_t)(c->object_count + 1);
  c->object_count++;
  return GLAYINLINE_OK;
}

/** A `text-spacing-trim` value as the three positions (or trim-all); INVALID for one that is not a value. */
static GLAYINLINE_Result trim_in(GLAYINLINE_TextSpacingTrim trim, GLAYINLINE_TrimStart start, GLAYINLINE_TrimAdjacent adjacent,
    GLAYINLINE_TrimEnd end, GLAYINLINE_TrimStart * o_start, GLAYINLINE_TrimAdjacent * o_adjacent,
    GLAYINLINE_TrimEnd * o_end, bool * o_all) {
  *o_start = GLAYINLINE_TRIM_START_SPACE;
  *o_adjacent = GLAYINLINE_TRIM_ADJACENT_TRIM;
  *o_end = GLAYINLINE_TRIM_END_ALLOW;
  *o_all = false;
  switch (trim) {
    case GLAYINLINE_TEXT_SPACING_TRIM_NORMAL:
      break;
    case GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL:
      *o_start = GLAYINLINE_TRIM_START_SPACE;
      *o_adjacent = GLAYINLINE_TRIM_ADJACENT_SPACE;
      *o_end = GLAYINLINE_TRIM_END_SPACE;
      break;
    case GLAYINLINE_TEXT_SPACING_TRIM_SPACE_FIRST:
      *o_start = GLAYINLINE_TRIM_START_SPACE_FIRST;
      break;
    case GLAYINLINE_TEXT_SPACING_TRIM_TRIM_START:
      *o_start = GLAYINLINE_TRIM_START_TRIM;
      break;
    case GLAYINLINE_TEXT_SPACING_TRIM_TRIM_BOTH:
      *o_start = GLAYINLINE_TRIM_START_TRIM;
      *o_end = GLAYINLINE_TRIM_END_TRIM;
      break;
    case GLAYINLINE_TEXT_SPACING_TRIM_TRIM_ALL:
      *o_all = true;
      break;
    case GLAYINLINE_TEXT_SPACING_TRIM_POSITIONS:
      if ((unsigned)start > GLAYINLINE_TRIM_START_SPACE_FIRST || (unsigned)adjacent > GLAYINLINE_TRIM_ADJACENT_SPACE
          || (unsigned)end > GLAYINLINE_TRIM_END_SPACE) {
        return GLAYINLINE_ERR_INVALID;
      }
      *o_start = start;
      *o_adjacent = adjacent;
      *o_end = end;
      break;
    default:
      return GLAYINLINE_ERR_INVALID;
  }
  return GLAYINLINE_OK;
}

/** A span's given spacing properties (or the ones for its start boundary). */
static GLAYINLINE_Result spacing_in(const GLAYINLINE_TextSpacingValues * s, LI_SpacingGiven * o) {
  GLAYINLINE_Result r;

  memset(o, 0, sizeof *o);
  if (s->text_autospace_set) {
    if ((unsigned)s->text_autospace > GLAYINLINE_TEXT_AUTOSPACE_NUMERIC) return GLAYINLINE_ERR_INVALID;
    o->autospace_set = true;
    o->autospace = s->text_autospace;
    o->replace = s->text_autospace_replace;
  }
  if (s->text_autospace_size_set) {
    if (not_finite(s->text_autospace_size) || !(s->text_autospace_size >= 0)) return GLAYINLINE_ERR_INVALID;
    if ((r = to16(s->text_autospace_size, false, &o->size)) != GLAYINLINE_OK) return GLAYINLINE_ERR_INVALID;
    o->size_set = true;
  }
  if (s->text_spacing_trim_set) {
    if (trim_in(s->text_spacing_trim, s->text_spacing_trim_start, s->text_spacing_trim_adjacent,
            s->text_spacing_trim_end, &o->trim_start, &o->trim_adjacent, &o->trim_end, &o->trim_all) != GLAYINLINE_OK) {
      return GLAYINLINE_ERR_INVALID;
    }
    o->trim_set = true;
  }
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result style_in(Convert * c, const GLAYINLINE_TextStyle * s, LI_TextStyle * o) {
  const double letter_spacing = held_spacing(c, s->letter_spacing);
  GLAYINLINE_Result r;

  memset(o, 0, sizeof *o);
  o->faces = s->faces;
  o->face_count = s->face_count;
  o->language = s->language;
  o->content_language = s->content_language;
  o->hyphenation_key = s->hyphenation_key;
  o->box_bounds = s->box_bounds;
  o->line_fit_over = s->line_fit_over;
  o->line_fit_under = s->line_fit_under;
  o->features = s->features;
  o->feature_count = s->feature_count;
  o->face_features = s->face_features;
  o->face_feature_counts = s->face_feature_counts;
  o->variation = s->variation;
  o->face_variations = s->face_variations;
  o->line_metrics = s->line_metrics;
  o->alignment = s->alignment;
  o->baseline_shift = s->baseline_shift;
  o->text_transform = s->text_transform;
  o->case_tailoring = s->case_tailoring;
  o->line_height.kind = s->line_height.kind;
  if ((unsigned)s->caps > GFNT_CAPS_TITLING || (unsigned)s->position > GFNT_POSITION_SUPER
      || (unsigned)s->font_variant_emoji > GLAYINLINE_FONT_VARIANT_EMOJI_UNICODE
      || (s->forbid_synthesis & ~(GFNT_SYNTHESIS_NO_SMALL_CAPS | GFNT_SYNTHESIS_NO_POSITION)) != 0) {
    return GLAYINLINE_ERR_INVALID;
  }
  o->caps = s->caps;
  o->font_variant_emoji = s->font_variant_emoji;
  o->word_space_transform = s->word_space_transform;
  if ((unsigned)s->text_orientation > GLAYINLINE_SPAN_ORIENT_SIDEWAYS) {
    return GLAYINLINE_ERR_INVALID;
  }
  o->text_orientation = s->text_orientation;
  if ((unsigned)s->dominant_baseline > GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM) return GLAYINLINE_ERR_INVALID;
  o->dominant_baseline = s->dominant_baseline;
  if ((unsigned)s->unicode_bidi > GLAYINLINE_UNICODE_BIDI_PLAINTEXT
      || (unsigned)s->direction > GLAYINLINE_SPAN_DIRECTION_RTL) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((unsigned)s->text_combine_upright > GLAYINLINE_TEXT_COMBINE_DIGITS
      || (s->combine_digits != 0 && (s->combine_digits < 2 || s->combine_digits > 4))) {
    return GLAYINLINE_ERR_INVALID;
  }
  o->text_combine_upright = s->text_combine_upright;
  o->combine_digits = s->combine_digits ? s->combine_digits : 2;
  if (s->hyphenate_character) {
    const size_t length = strlen(s->hyphenate_character);
    o->hyphenate_character_given = true;
    for (size_t at = 0; at < length;) {
      uint32_t cp;
      bool valid = false;
      if (o->hyphenate_character_count == 8) return GLAYINLINE_ERR_INVALID;
      at += guni_utf8_decode(s->hyphenate_character + at, length - at, &cp, &valid);
      if (!valid) return GLAYINLINE_ERR_INVALID;
      o->hyphenate_character[o->hyphenate_character_count++] = cp;
    }
  }
  o->unicode_bidi = s->unicode_bidi;
  o->direction = s->direction;
  if ((unsigned)s->size_adjust.metric > GLAYINLINE_SIZE_ADJUST_IC_HEIGHT) {
    return GLAYINLINE_ERR_INVALID;
  }
  o->size_adjust.metric = s->size_adjust.metric;
  o->size_adjust.from_font = s->size_adjust.from_font;
  if (s->size_adjust.metric != GLAYINLINE_SIZE_ADJUST_NONE && !s->size_adjust.from_font) {
    /* An aspect of 0 sets the text at size 0 (CSS Fonts 5), as a size of 0 does. */
    if (not_finite(s->size_adjust.value) || !(s->size_adjust.value >= 0)) {
      return GLAYINLINE_ERR_INVALID;
    }
    int32_t held = 0;
    if ((r = to16(s->size_adjust.value, false, &held)) != GLAYINLINE_OK) {
      return r;
    }
    if (s->size_adjust.value > 0 && held <= 0) {
      return GLAYINLINE_ERR_LIMIT;   /* under 1/65536 */
    }
    o->size_adjust.value = s->size_adjust.value;
  }
  o->position = s->position;
  o->forbid_synthesis = s->forbid_synthesis;
  if (not_finite(s->requested_weight) || not_finite(s->requested_width) || not_finite(s->requested_slant)) {
    return GLAYINLINE_ERR_INVALID;
  }
  o->requested_weight = s->requested_weight;
  o->requested_width = s->requested_width;
  o->requested_slant = s->requested_slant;
  if (not_finite(s->size) || !(s->size >= 0) || not_finite(s->metrics_step) || !(s->metrics_step >= 0)) {
    return GLAYINLINE_ERR_INVALID;
  }
  o->metrics_step = s->metrics_step * c->scale;
  o->letter_spacing_scales = s->letter_spacing_scales;
  o->word_spacing_scales = s->word_spacing_scales;
  if ((r = to26(s->size, c->scale, false, &o->size)) != GLAYINLINE_OK
      || (r = exact_in(s->size, c->scale, false, &o->exact_size)) != GLAYINLINE_OK
      || (r = along_in(letter_spacing, c->scale, true, &o->letter_spacing.steps, &o->letter_spacing.part)) != GLAYINLINE_OK
      || (r = along_in(held_spacing(c, s->word_spacing), c->scale, true, &o->word_spacing.steps, &o->word_spacing.part)) != GLAYINLINE_OK
      || (r = to26(held_longest(c, s->line_padding, 2, API_ALONG, &c->along, &c->line_padding), c->scale, true,
              &o->line_padding)) != GLAYINLINE_OK
      || (r = align_in(s->baseline_shift, shift_of(c, s->baseline_shift, s->baseline_shift_value), c->scale, &o->baseline_shift_value,
              &o->baseline_shift_exact)) != GLAYINLINE_OK) {
    return r;
  }
  if (s->size > 0 && o->size <= 0) {
    /* Too small to be told from nothing beside the paragraph's largest: it is text at size 0. */
    o->exact_size = 0;
    c->clamped = true;
  }
  if (not_finite(s->line_height.step) || !(s->line_height.step >= 0)) {
    return GLAYINLINE_ERR_INVALID;
  }
  o->line_height.step = s->line_height.step * c->scale;
  if (s->line_height.kind == GLAYINLINE_LINE_HEIGHT_MULTIPLE) {
    r = to16(s->line_height.value, false, &o->line_height.value);
    o->line_height.exact = s->line_height.value;
  }
  else if (s->line_height.kind == GLAYINLINE_LINE_HEIGHT_LENGTH) {
    const double height = held_longest(c, s->line_height.value, 1, API_ACROSS, &c->across, &c->line_height);
    GFNT_F26Dot6 n = 0;

    r = to26(height, c->scale, false, &n);
    o->line_height.value = n;
    if (r == GLAYINLINE_OK) r = exact_in(height, c->scale, false, &o->line_height.exact);
  }
  else {
    r = not_finite(s->line_height.value) ? GLAYINLINE_ERR_INVALID : GLAYINLINE_OK;
  }
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if ((r = spacing_in(&s->spacing, &o->spacing)) != GLAYINLINE_OK
      || (r = spacing_in(&s->start_boundary, &o->start_boundary)) != GLAYINLINE_OK) {
    return r;
  }
  if (s->inline_object) {
    if ((r = object_in(c, s->inline_object, &o->inline_object)) == GLAYINLINE_OK) {
      LI_InlineObject * object = &c->objects[c->object_count - 1];
      GFNT_F26Dot6 spacing;
      LI_Part part;

      /* The spacing of the object's span is on the grid with its advance. A leader is copies of a glyph's length. */
      r = along_in(letter_spacing, c->scale, true, &spacing, &part);
      object->advance_part = object->leader ? 0 : object->advance_part + part;
    }
    return r;
  }
  return GLAYINLINE_OK;
}

/** The distance of the tab stops, of which each tab goes at most one along. */
static double held_tab(Convert * c, double v) {
  return held_longest(c, v, c->tabs, API_ALONG, &c->along, &c->tab);
}

static GLAYINLINE_Result box_in(Convert * c, const GLAYINLINE_InlineBox * in, LI_InlineBox * out) {
  GLAYINLINE_Result r;

  out->parent = in->parent;
  out->start = in->start;
  out->end = in->end;
  out->clone = in->clone;
  out->no_strut = in->no_strut;
  out->holds_positioned = in->holds_positioned;
  out->content_over = in->content_over;
  out->content_under = in->content_under;
  out->white_space_trim = in->white_space_trim;
  out->has_text_rules = in->text_rules != NULL;
  if (in->text_rules) {
    GFNT_F26Dot6 tab = 0;
    out->text_rules = *in->text_rules;
    if ((r = tab_in(held_tab(c, in->text_rules->tab_width), c->scale, &tab)) != GLAYINLINE_OK) return r;
    out->text_rules.tab_width = tab;   /* 26.6 from here on */
  }
  out->wrap_before = in->wrap_before;
  out->wrap_after = in->wrap_after;
  out->wrap_inside = in->wrap_inside;
  out->has_white_space = in->has_white_space;
  out->white_space_collapse = in->white_space_collapse;
  out->no_wrap = in->no_wrap;
  out->direction = in->direction;
  out->edge_start_cancels = in->edge_start_cancels;
  out->edge_end_cancels = in->edge_end_cancels;
  if ((r = style_in(c, &in->style, &out->style)) == GLAYINLINE_OK
      && (r = along_in(held_edge(c, in->edge_start), c->scale, true, &out->edge_start, &out->start_part)) == GLAYINLINE_OK
      && (r = along_in(held_edge(c, in->edge_end), c->scale, true, &out->edge_end, &out->end_part)) == GLAYINLINE_OK
      && (r = exact_in(held_across(c, in->edge_over), c->scale, true, &out->edge_over)) == GLAYINLINE_OK
      && (r = exact_in(held_across(c, in->edge_under), c->scale, true, &out->edge_under)) == GLAYINLINE_OK
      && (r = exact_in(held_across(c, in->margin_over), c->scale, true, &out->margin_over)) == GLAYINLINE_OK) {
    r = exact_in(held_across(c, in->margin_under), c->scale, true, &out->margin_under);
  }
  return r;
}

/**
 * Set the line height of an annotation's text under ruby_em_leading: its content area, at most the em box. css-ruby-1,
 * "Styling Ruby Boxes": `line-height` "does not apply" to an annotation. @p white_space, inter-annotation white space, is
 * not one, and keeps its own as the most it is, which leaves it alike in style to the annotations it may be merged with.
 */
static void annotation_height(LI_TextStyle * style, bool white_space) {
  if (!white_space) {
    style->line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
    style->line_height.value = style->size;
    style->line_height.exact = style->exact_size;
  }
  else if (style->line_height.kind == GLAYINLINE_LINE_HEIGHT_LENGTH) {
    const GLAYINLINE_LineHeight own = {style->line_height.kind, style->line_height.exact, style->line_height.step};
    style->line_height.exact = glayinline_line_height_used(own, style->exact_size);
  }
  style->line_height.step = 0; /* the height is what is used */
  style->line_height.at_most = true;
}

/** An annotation's own spans and boxes, into @p out; what is made is freed with it even on failure. */
static GLAYINLINE_Result annotation_content_in(Convert * c, const GLAYINLINE_Annotation * in, LI_Annotation * out) {
  GLAYINLINE_Result r = GLAYINLINE_OK;

  if ((in->span_count && !in->spans) || (in->box_count && !in->boxes)) return GLAYINLINE_ERR_INVALID;
  if (in->span_count) {
    LI_TextSpan * spans = in->span_count <= SIZE_MAX / sizeof *spans
        ? c->allocator->calloc_fn(c->allocator->ctx, in->span_count, sizeof *spans) : NULL;
    if (!spans) return GLAYINLINE_ERR_OOM;
    out->spans = spans;
    out->span_count = in->span_count;
    for (size_t k = 0; r == GLAYINLINE_OK && k < in->span_count; k++) {
      spans[k].length = in->spans[k].length;
      r = style_in(c, &in->spans[k].style, &spans[k].style);
      if (r == GLAYINLINE_OK && c->ruby_em_leading) annotation_height(&spans[k].style, in->white_space);
    }
  }
  if (r == GLAYINLINE_OK && in->box_count) {
    LI_InlineBox * boxes = in->box_count <= SIZE_MAX / sizeof *boxes
        ? c->allocator->calloc_fn(c->allocator->ctx, in->box_count, sizeof *boxes) : NULL;
    if (!boxes) return GLAYINLINE_ERR_OOM;
    out->boxes = boxes;
    out->box_count = in->box_count;
    for (size_t k = 0; r == GLAYINLINE_OK && k < in->box_count; k++) {
      r = box_in(c, &in->boxes[k], &boxes[k]);
      if (r == GLAYINLINE_OK && c->ruby_em_leading) {
        /* A box of the annotation (the `rt` itself, where the caller gives it as one) is as high. */
        annotation_height(&boxes[k].style, in->white_space);
      }
    }
  }
  return r;
}

static void annotations_free(const GLAYINLINE_Allocator * a, LI_Annotation * items, size_t count) {
  for (size_t i = 0; items && i < count; i++) {
    annotations_free(a, (LI_Annotation *)items[i].children, items[i].child_count);
    a->free_fn(a->ctx, (void *)items[i].spans);
    a->free_fn(a->ctx, (void *)items[i].boxes);
  }
  if (items) {
    a->free_fn(a->ctx, items);
  }
}

/**
 * @p vertical: the annotations are of text set in columns: a vertical paragraph's, or an inter-character annotation's,
 * which is set `vertical-rl`. There `inter-character` has the effect of `over` (css-ruby-1), and is made `over` here.
 */
static GLAYINLINE_Result annotations_in(Convert * c, const GLAYINLINE_Annotation * in, size_t count, bool vertical,
    LI_Annotation ** out) {
  LI_Annotation * items;

  *out = NULL;
  if (!count) {
    return GLAYINLINE_OK;
  }
  if (!in) {
    return GLAYINLINE_ERR_INVALID;
  }
  items = c->allocator->malloc_fn(c->allocator->ctx, count * sizeof *items);
  if (!items) {
    return GLAYINLINE_ERR_OOM;
  }
  memset(items, 0, count * sizeof *items);
  for (size_t i = 0; i < count; i++) {
    GLAYINLINE_Result r;
    LI_Annotation * children = NULL;

    items[i].index = i;
    items[i].base_start = in[i].base_start;
    items[i].base_end = in[i].base_end;
    items[i].kind = in[i].kind;
    items[i].position = in[i].position;
    items[i].text = in[i].text;
    items[i].text_length = in[i].text_length;
    items[i].align = in[i].align;
    items[i].has_merged_align = in[i].has_merged_align;
    items[i].merged_align = in[i].merged_align;
    items[i].has_merged_text_justify = in[i].has_merged_text_justify;
    items[i].merged_text_justify = in[i].merged_text_justify;
    items[i].base_align = in[i].base_align;
    items[i].base_align_set = in[i].base_align_set;
    items[i].columns = in[i].columns;
    items[i].column_count = in[i].column_count;
    items[i].has_text_justify = in[i].has_text_justify;
    items[i].text_justify = in[i].text_justify;
    items[i].has_white_space = in[i].has_white_space;
    items[i].white_space_collapse = in[i].white_space_collapse;
    items[i].no_wrap = in[i].no_wrap;
    items[i].merge = in[i].merge;
    items[i].merge_auto = in[i].merge_auto;
    items[i].group_break = in[i].group_break;
    items[i].overhang = in[i].overhang;
    items[i].mark_kind = in[i].mark_kind;
    items[i].emphasis_skip = in[i].emphasis_skip;
    items[i].filled = in[i].filled;
    items[i].hidden = in[i].hidden;
    items[i].own_text = in[i].own_text;
    items[i].base_box = in[i].base_box;
    if ((r = exact_in(held_across(c, in[i].edge_over), c->scale, true, &items[i].edge_over)) != GLAYINLINE_OK
        || (r = exact_in(held_across(c, in[i].edge_under), c->scale, true, &items[i].edge_under)) != GLAYINLINE_OK) {
      annotations_free(c->allocator, items, i);
      return r;
    }
    items[i].white_space = in[i].white_space;
    items[i].child_count = in[i].child_count;
    hold_spacing(c, in[i].text, in[i].text_length, in[i].span_count ? in[i].spans : NULL, in[i].span_count, &in[i].style);
    if ((r = style_in(c, &in[i].style, &items[i].style)) != GLAYINLINE_OK
        || (r = annotation_content_in(c, &in[i], &items[i])) != GLAYINLINE_OK
        || (r = annotations_in(c, in[i].children, in[i].child_count,
                vertical || in[i].position == GLAYINLINE_ANNOTATION_INTER_CHARACTER, &children)) != GLAYINLINE_OK) {
      items[i].children = children;
      annotations_free(c->allocator, items, i + 1);
      return r;
    }
    items[i].children = children;
    if (c->ruby_em_leading) {
      /* An emphasis mark is set as ruby text is (css-text-decor-4: "as if they were ruby"). */
      annotation_height(&items[i].style, in[i].white_space);
    }
    if (vertical && items[i].kind == GLAYINLINE_ANNOTATION_RUBY
        && items[i].position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) {
      items[i].position = GLAYINLINE_ANNOTATION_OVER;
    }
    /* An annotation's text is not an element's content: it has no box edges. */
  }
  /* `ruby-position: alternate` (CSS Ruby 1): a level of ruby on one base (a sibling with the same range) is on the
   * side opposite to the previous interlinear level; the first one is over, or under for `alternate under`.
   * Resolved here, so everything after sees over or under. */
  for (size_t i = 0; i < count; i++) {
    const bool under_first = items[i].position == GLAYINLINE_ANNOTATION_ALTERNATE_UNDER;
    bool have_previous = false, previous_under = false;

    if (items[i].kind != GLAYINLINE_ANNOTATION_RUBY
        || (items[i].position != GLAYINLINE_ANNOTATION_ALTERNATE && !under_first)) continue;
    for (size_t j = i; j-- > 0;) {
      /* Only the same range is the same base: a base that contains this one may end where it does. */
      if (items[j].kind == GLAYINLINE_ANNOTATION_RUBY && items[j].base_start == items[i].base_start
          && items[j].base_end == items[i].base_end && items[j].position != GLAYINLINE_ANNOTATION_INTER_CHARACTER) {
        have_previous = true;
        previous_under = items[j].position == GLAYINLINE_ANNOTATION_UNDER;
        break;
      }
    }
    items[i].position = (have_previous ? !previous_under : under_first) ? GLAYINLINE_ANNOTATION_UNDER
                                                                          : GLAYINLINE_ANNOTATION_OVER;
  }
  *out = items;
  return GLAYINLINE_OK;
}

/** Turn the index placeholders object_in left into addresses, once the array no longer moves. */
static void fix_objects(Convert * c, LI_TextStyle * s) {
  if (s->inline_object) {
    s->inline_object = &c->objects[(uintptr_t)s->inline_object - 1];
  }
}

static void fix_annotation_objects(Convert * c, LI_Annotation * a, size_t count) {
  for (size_t i = 0; a && i < count; i++) {
    fix_objects(c, &a[i].style);
    for (size_t k = 0; k < a[i].span_count; k++) fix_objects(c, &((LI_TextSpan *)a[i].spans)[k].style);
    for (size_t k = 0; k < a[i].box_count; k++) fix_objects(c, &((LI_InlineBox *)a[i].boxes)[k].style);
    fix_annotation_objects(c, (LI_Annotation *)a[i].children, a[i].child_count);
  }
}

/* ------------------------------------------------------------------------------------- the paragraph */

static GLAYINLINE_Result paragraph_create_inner(const char * text, size_t length, const GLAYINLINE_TextSpan * spans,
    size_t span_count, const GLAYINLINE_ParagraphOptions * options, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_Paragraph ** out, GLAYINLINE_Error * error) {
  GLAYINLINE_ParagraphOptions zero;
  LI_ParagraphOptions o;
  LI_TextSpan * li_spans = NULL;
  LI_Annotation * annotations = NULL;
  LI_InlineBox * li_boxes = NULL;
  GLAYINLINE_Paragraph * p = NULL;
  Convert c;
  GLAYINLINE_Result r;
  uint16_t upem = 0;
  double lo, hi, reference;
  LI_TextStyle li_strut;

  if (!allocator) {
    allocator = glayinline_allocator_default();
  }
  if (!out || !spans || !span_count || (!text && length)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a paragraph needs an output, at least one span, and its text");
  }
  /* Before any of the text is read. */
  if (!glayinline_lay_index_fits(length)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "the paragraph is too long");
  }
  if (!options) {
    memset(&zero, 0, sizeof zero);
    options = &zero;
  }
  /* The scale, from the first span's face and every em in the paragraph. */
  lo = INFINITY;
  hi = 0;
  reference = 0;
  for (size_t i = 0; i < span_count; i++) {
    double s = spans[i].style.size;

    if (not_finite(s) || !(s >= 0)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "a span's size must be finite and not negative");
    }
    if (s == 0) {
      continue;   /* text at size 0 has no em to scale for */
    }
    if (reference == 0) {
      reference = s;
    }
    lo = s < lo ? s : lo;
    hi = s > hi ? s : hi;
  }
  if (reference == 0) {   /* every span is at size 0: nothing has a size, so any scale will do */
    reference = lo = hi = 1;
  }
  if (options->strut_style) {
    const double s = options->strut_style->size;

    if (not_finite(s) || !(s >= 0)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "the strut's size must be finite and not negative");
    }
    if (s > 0) {
      if (reference == 0) {
        reference = s;
      }
      lo = s < lo ? s : lo;
      hi = s > hi ? s : hi;
    }
  }
  for (size_t i = 0; options->boxes && i < options->box_count; i++) {
    const double s = options->boxes[i].style.size;

    if (not_finite(s) || !(s >= 0)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "a box's size must be finite and not negative");
    }
    if (s > 0) {
      lo = s < lo ? s : lo;
      hi = s > hi ? s : hi;
    }
  }
  sizes_of_annotations(options->annotations, options->annotation_count, &lo, &hi);
  if (!spans[0].style.faces || !spans[0].style.face_count || !spans[0].style.faces[0]
      || gfnt_face_units_per_em(spans[0].style.faces[0], &upem, NULL) != GFNT_OK || !upem) {
    upem = 1000; /* the engine refuses a style with no face; the scale is then only used to say so */
  }
  memset(&c, 0, sizeof c);
  c.allocator = allocator;
  c.scale = options->unit_of && hi * options->unit_of->scale <= 4.0 * API_MAX_EM ? options->unit_of->scale : choose_scale(reference, upem, lo, hi);
  c.no_wrap = options->no_wrap;
  c.breaks = options->white_space_collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE
      || options->white_space_collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS
      || options->white_space_collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES;
  for (size_t i = 0; options->boxes && i < options->box_count; i++) {
    c.breaks = c.breaks && !options->boxes[i].has_white_space;
    c.no_wrap = c.no_wrap || (options->boxes[i].has_white_space && options->boxes[i].no_wrap);
  }
  for (size_t i = 0; i < length; i++) {
    c.tabs += text[i] == '\t';
  }
  const double indent = held_indent(&c, options->text_indent);

  hold_spacing(&c, text, length, spans, span_count, NULL);

  li_spans = allocator->malloc_fn(allocator->ctx, span_count * sizeof *li_spans);
  if (!li_spans) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
  }
  memset(li_spans, 0, span_count * sizeof *li_spans);
  r = GLAYINLINE_OK;
  for (size_t i = 0; i < span_count && r == GLAYINLINE_OK; i++) {
    li_spans[i].length = spans[i].length;
    r = style_in(&c, &spans[i].style, &li_spans[i].style);
  }
  memset(&o, 0, sizeof o);
  if (r == GLAYINLINE_OK) {
    o.direction = options->direction;
    o.align = options->align;
    o.line_break = options->line_break;
    o.max_lines = options->max_lines;
    o.ellipsis = options->ellipsis;
    o.overflow_ellipsis = options->overflow_ellipsis;
    o.font_provider = options->font_provider;
    o.presentation_provider = options->presentation_provider;
    o.sa_break_provider = options->sa_break_provider;
    o.hyphens = options->hyphens;
    o.hyphenator = options->hyphenator;
    o.hyphenate_limit_word = options->hyphenate_limit_word;
    o.hyphenate_limit_before = options->hyphenate_limit_before;
    o.hyphenate_limit_after = options->hyphenate_limit_after;
    o.justify = options->justify;
    o.justify_last = options->justify_last;
    o.writing_mode = options->writing_mode;
    o.text_orientation = options->text_orientation;
    o.dominant_baseline = options->dominant_baseline;
    o.strut = options->strut;
    o.removed_space_no_height = options->removed_space_no_height;
    o.lone_break_height = options->lone_break_height;
    if (options->strut_style) {
      r = style_in(&c, options->strut_style, &li_strut);
      o.strut_style = &li_strut;
    }
    o.box_count = options->box_count;
    o.block_ellipsis_box = options->block_ellipsis_box;
    o.block_ellipsis_line_start = options->block_ellipsis_line_start;
    o.clamp_end = options->clamp_end;
    o.unicode_bidi = options->unicode_bidi;
    o.hyphenate_limit_lines = options->hyphenate_limit_lines;
    o.hyphenate_limit_lines_given = options->hyphenate_limit_lines_given;
    o.hyphenate_limit_last = options->hyphenate_limit_last;
    if (r == GLAYINLINE_OK && options->box_count && options->boxes) {
      li_boxes = options->box_count <= SIZE_MAX / sizeof *li_boxes
          ? allocator->calloc_fn(allocator->ctx, options->box_count, sizeof *li_boxes) : NULL;
      if (!li_boxes) {
        r = GLAYINLINE_ERR_OOM;
      }
      for (size_t i = 0; r == GLAYINLINE_OK && i < options->box_count; i++) {
        r = box_in(&c, &options->boxes[i], &li_boxes[i]);
      }
      o.boxes = li_boxes;
    }
    o.hanging_indent = options->hanging_indent;
    o.indent_each_line = options->indent_each_line;
    o.first_line_is_later = options->first_line_is_later;
    o.last_line_is_earlier = options->last_line_is_earlier;
    o.hanging_punctuation = options->hanging_punctuation;
    if ((options->hanging_punctuation & ~15u)
        || ((options->hanging_punctuation & GLAYINLINE_HANGING_FORCE_END)
            && (options->hanging_punctuation & GLAYINLINE_HANGING_ALLOW_END))) {
      r = GLAYINLINE_ERR_INVALID;
    }
    o.tabs_from_container = options->tabs_from_container;
    /* (Past the longest line there is no more to allow.) */
    if (not_finite(options->fit_tolerance) || !(options->fit_tolerance >= 0)) r = GLAYINLINE_ERR_INVALID;
    else {
      const double tolerance = options->fit_tolerance * c.scale;
      o.fit_tolerance = (int64_t)((tolerance < INT32_MAX ? tolerance : INT32_MAX) * (double)LI_PART_ONE);
    }
    o.annotation_count = options->annotation_count;
    o.align_last = options->align_last;
    o.text_group_align = options->text_group_align;
    o.overflow_wrap = options->overflow_wrap;
    o.word_break = options->word_break;
    o.white_space_collapse = options->white_space_collapse;
    o.no_wrap = options->no_wrap;
    o.white_space_trim = options->white_space_trim;
    o.word_space_transform = options->word_space_transform;
    o.text_wrap_style = options->text_wrap_style;
    o.text_autospace = options->text_autospace;
    o.text_autospace_replace = options->text_autospace_replace;
    if (trim_in(options->text_spacing_trim, options->text_spacing_trim_start, options->text_spacing_trim_adjacent,
            options->text_spacing_trim_end, &o.trim_start, &o.trim_adjacent, &o.trim_end, &o.trim_all) != GLAYINLINE_OK) {
      r = GLAYINLINE_ERR_INVALID;
    }
    o.text_autospace_size = 0x2000;   /* the initial value, 0.125 */
    if (r == GLAYINLINE_OK && options->text_autospace_size_set
        && (r = to16(options->text_autospace_size, false, &o.text_autospace_size)) != GLAYINLINE_OK) {
      r = GLAYINLINE_ERR_INVALID;
    }
    o.caller_scale = c.scale;
    o.units_per_caller = c.scale;
    o.hyphenate_limit_zone_of = options->hyphenate_limit_zone_of;
    o.hyphenate_limit_zone_ctx = options->hyphenate_limit_zone_ctx;
    if (options->css_px_per_unit != 0) {
      if (not_finite(options->css_px_per_unit) || !(options->css_px_per_unit > 0)) {
        r = GLAYINLINE_ERR_INVALID;
      }
      else {
        o.caller_scale = c.scale / options->css_px_per_unit; /* 26.6 units per CSS pixel */
      }
    }
    c.ruby_em_leading = options->ruby_em_leading;
    o.ruby_em_leading = options->ruby_em_leading;
    o.device_pixel_ratio = 1.0;
    if (options->device_pixel_ratio != 0) {
      if (not_finite(options->device_pixel_ratio) || !(options->device_pixel_ratio > 0)) {
        r = GLAYINLINE_ERR_INVALID;
      }
      else {
        o.device_pixel_ratio = options->device_pixel_ratio;
      }
    }
    if (r == GLAYINLINE_OK && (r = tab_in(held_tab(&c, options->tab_width), c.scale, &o.tab_width)) == GLAYINLINE_OK
        && (r = exact_in(held_longest(&c, options->line_height_step, 1, API_ACROSS, &c.across, &c.line_step),
                c.scale, false, &o.line_height_step)) == GLAYINLINE_OK
        && (r = along_in(indent, c.scale, true, &o.text_indent, &o.text_indent_part)) == GLAYINLINE_OK
        && (r = to26(held_room(&c, options->text_group_space), c.scale, false, &o.text_group_space)) == GLAYINLINE_OK
        && (r = to26(held_room(&c, options->hyphenate_limit_zone), c.scale, false, &o.hyphenate_limit_zone)) == GLAYINLINE_OK
        && (r = to16(options->hyphenate_limit_zone_fraction, false, &o.hyphenate_limit_zone_fraction))
            == GLAYINLINE_OK
        && (r = to16(options->space_share, false, &o.space_share)) == GLAYINLINE_OK) {
      if (o.space_share > 0x10000) {
        r = GLAYINLINE_ERR_INVALID;
      }
      else {
        r = annotations_in(&c, options->annotations, options->annotation_count,
            options->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB, &annotations);
        o.annotations = annotations;
      }
    }
  }
  if (r != GLAYINLINE_OK) {
    annotations_free(allocator, annotations, options->annotation_count);
    allocator->free_fn(allocator->ctx, li_spans);
    allocator->free_fn(allocator->ctx, li_boxes);
    allocator->free_fn(allocator->ctx, c.objects);
    return glayinline_error_set(error, r, 0, GFNT_GLYPH_NONE,
        r == GLAYINLINE_ERR_LIMIT ? "a length is outside the range this paragraph's scale holds"
        : r == GLAYINLINE_ERR_OOM ? "out of memory"
                                  : "a length is not a number, is infinite, or is negative where it may not be");
  }
  for (size_t i = 0; i < span_count; i++) {
    fix_objects(&c, &li_spans[i].style);
  }
  fix_annotation_objects(&c, annotations, options->annotation_count);

  p = allocator->malloc_fn(allocator->ctx, sizeof *p);
  if (!p) {
    r = GLAYINLINE_ERR_OOM;
  }
  else {
    memset(p, 0, sizeof *p);
    r = glayinline_engine_paragraph_create(text, length, li_spans, span_count, &o, allocator, &p->engine, error);
  }
  annotations_free(allocator, annotations, options->annotation_count);
  allocator->free_fn(allocator->ctx, li_spans);
  allocator->free_fn(allocator->ctx, li_boxes);
  if (r != GLAYINLINE_OK) {
    if (p) {
      allocator->free_fn(allocator->ctx, p);
    }
    allocator->free_fn(allocator->ctx, c.objects);
    return r == GLAYINLINE_ERR_OOM && !p ? glayinline_error_set(error, r, 0, GFNT_GLYPH_NONE, "out of memory") : r;
  }
  p->scale = c.scale;
  p->allocator = allocator;
  p->objects = c.objects;
  p->clamped = c.clamped;
  p->text_indent = indent;
  *out = p;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_paragraph_create(const char * text, size_t length, const GLAYINLINE_TextSpan * spans,
    size_t span_count, const GLAYINLINE_ParagraphOptions * options, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_Paragraph ** out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, paragraph_create_inner(text, length, spans, span_count, options, allocator, out, &found), &found);
}

void glayinline_paragraph_free(GLAYINLINE_Paragraph * paragraph) {
  if (!paragraph) {
    return;
  }
  glayinline_engine_paragraph_free(paragraph->engine);
  paragraph->allocator->free_fn(paragraph->allocator->ctx, paragraph->objects);
  paragraph->allocator->free_fn(paragraph->allocator->ctx, paragraph);
}

const LI_Paragraph * glayinline_engine_of(const GLAYINLINE_Paragraph * paragraph, double * scale) {
  if (scale) {
    *scale = paragraph ? paragraph->scale : 0;
  }
  return paragraph ? paragraph->engine : NULL;
}

double glayinline_paragraph_resolution(const GLAYINLINE_Paragraph * paragraph) {
  return paragraph ? 1.0 / paragraph->scale : 0.0;
}

bool glayinline_paragraph_clamped(const GLAYINLINE_Paragraph * paragraph) {
  return paragraph && paragraph->clamped;
}

double glayinline_paragraph_text_indent(const GLAYINLINE_Paragraph * paragraph) {
  return paragraph ? paragraph->text_indent : 0;
}

bool glayinline_emphasis_marks_unit(const uint32_t * codepoints, size_t count) {
  return glayinline_engine_emphasis_marks_unit(codepoints, count, 0);
}

bool glayinline_emphasis_marks_unit_skipping(const uint32_t * codepoints, size_t count, unsigned skip) {
  return skip <= 15 && glayinline_engine_emphasis_marks_unit(codepoints, count, skip);
}

/* ------------------------------------------------------------------------------------------ layouts */

/** What a public layout keeps: the engine's own layout (hit tests and carets read it) and the converted
 *  arrays, in one block. The engine's has no glyphs of its own where the converted ones give them back (kept_glyphs.c). */
typedef struct {
  LI_Layout engine;
  void * arena;
} LayoutStorage;

typedef struct {
  size_t runs;
  size_t glyphs;
  size_t annotations;
  size_t boxes;
  size_t parts;
} Counts;

static void count_runs(const LI_LineRun * runs, size_t n, Counts * k) {
  k->runs += n;
  for (size_t i = 0; i < n; i++) {
    k->glyphs += runs[i].glyph_count;
  }
}

static void count_annotations(const LI_LineAnnotation * a, size_t n, Counts * k) {
  k->annotations += n;
  for (size_t i = 0; i < n; i++) {
    k->parts += a[i].part_count;
    k->boxes += a[i].box_count;
    count_runs(a[i].runs, a[i].run_count, k);
    count_annotations(a[i].children, a[i].child_count, k);
  }
}

/** @p v on the grid of @p grain, a power of two: a sum of the caller's own lengths comes out as that sum. */
static double on_grain(double v, double grain) {
  return glayinline_lay_f64(round_half_away(v / grain)) * grain;
}

/**
 * The grain of what comes out across the lines: a power of two at most 2^-28 of a step. It gives a caller two things. The
 * engine's steps are not the caller's, so lengths that went in as whole 1/64 px come back off by the last bits of a double,
 * and a baseline on half a device pixel must not fall under the half by those: on the grain they come out as their sum. And
 * the difference of two places is exact, for both are on one binary grid, wherever the line's origin is.
 *
 * A length that is on no such grid (95.168) comes out up to half a grain off, so the grain is far below any use of a place.
 * It is no finer because it has to stay above what a sum in doubles loses at the far end of the engine's range: at 2^-32 the
 * places of objects clamped to that range no longer come out as they went in.
 */
static double block_grain(double scale) {
  double grain = 1;
  while (grain * scale * 268435456.0 > 1) grain /= 2;
  while (grain * scale * 536870912.0 <= 1) grain *= 2;
  return grain;
}

typedef struct {
  GLAYINLINE_LineRun * runs;
  GLAYINLINE_PlacedGlyph * glyphs;
  GLAYINLINE_LineAnnotation * annotations;
  GLAYINLINE_BoxPiece * boxes;
  GLAYINLINE_AnnotationPart * parts;
  double scale;
  double grain;   ///< block_grain() of it.
  const size_t * span_origin;   ///< The paragraph's, or NULL: the caller's span for each of its own.
} Cursor;

static const GLAYINLINE_LineRun * runs_out(Cursor * c, const LI_LineRun * in, size_t n) {
  GLAYINLINE_LineRun * first = c->runs;

  for (size_t i = 0; i < n; i++) {
    GLAYINLINE_LineRun * r = c->runs++;
    GLAYINLINE_PlacedGlyph * g = c->glyphs;

    r->face = in[i].face;
    r->span = c->span_origin ? c->span_origin[in[i].span] : in[i].span;
    r->face_index = in[i].face_index;
    r->fallback = in[i].fallback;
    r->ellipsis = in[i].ellipsis;
    r->hyphen = in[i].hyphen;
    r->hanging = in[i].hanging;
    r->level = in[i].level;
    r->orientation = in[i].orientation;
    r->start = in[i].start;
    r->end = in[i].end;
    r->glyph_count = in[i].glyph_count;
    r->pos = from26(in[i].pos, c->scale);
    r->advance = from26(in[i].advance, c->scale);
    r->edge_before = ((double)in[i].edge_before + (double)in[i].before_part / (double)LI_PART_ONE) / c->scale;
    r->edge_after = ((double)in[i].edge_after + (double)in[i].after_part / (double)LI_PART_ONE) / c->scale;
    r->object = in[i].object;
    r->leader_count = in[i].leader_count;
    r->leader_pos = from26(in[i].leader_pos, c->scale);
    r->small_caps_scale = (double)in[i].small_caps_scale / 16384.0;   /* 2.14 to a ratio: exact */
    r->position_scale = (double)in[i].position_scale / 16384.0;
    r->variation = in[i].variation;
    r->size = from26(in[i].size, c->scale);
    r->ascent = on_grain(in[i].exact_ascent / c->scale, c->grain);
    r->descent = on_grain(in[i].exact_descent / c->scale, c->grain);
    r->combined = in[i].combined;
    r->combine_scale = (double)in[i].combine_scale / 16384.0;
    for (size_t k = 0; k < in[i].glyph_count; k++) {
      const LI_PlacedGlyph * s = &in[i].glyphs[k];

      g[k].glyph = s->glyph;
      g[k].cluster = s->cluster;
      g[k].pen_x = from26(s->pen_x, c->scale);
      g[k].pen_y = from26(s->pen_y, c->scale);
      g[k].x = from26(s->x, c->scale);
      g[k].y = from26(s->y, c->scale);
      g[k].advance = from26(s->advance, c->scale);
      g[k].synthetic = s->synthetic;
      g[k].natural_advance = from26(s->natural_advance, c->scale);
      g[k].space_before = from26(s->space_before, c->scale);
      g[k].space_after = from26(s->space_after, c->scale);
    }
    r->glyphs = in[i].glyph_count ? g : NULL;
    c->glyphs += in[i].glyph_count;
  }
  return n ? first : NULL;
}

static void piece_out(Cursor * c, const LI_BoxPiece * in) {
  c->boxes->box = in->box;
  c->boxes->pos = from26(in->pos, c->scale);
  c->boxes->size = from26(in->size, c->scale);
  c->boxes->start_edge = in->start_edge;
  c->boxes->end_edge = in->end_edge;
  c->boxes->hung_low = from26(in->hung_low, c->scale);
  c->boxes->hung_high = from26(in->hung_high, c->scale);
  c->boxes->baseline = from26(in->baseline, c->scale);
  c->boxes->ascent = on_grain(in->ascent / c->scale, c->grain);
  c->boxes->descent = on_grain(in->descent / c->scale, c->grain);
  c->boxes++;
}

static const GLAYINLINE_LineAnnotation * annotations_out(Cursor * c, const LI_LineAnnotation * in, size_t n) {
  GLAYINLINE_LineAnnotation * first = c->annotations;

  c->annotations += n;
  for (size_t i = 0; i < n; i++) {
    GLAYINLINE_LineAnnotation * a = &first[i];

    a->base_start = in[i].base_start;
    a->base_end = in[i].base_end;
    a->box = rect_out(in[i].box, c->scale);
    a->run_count = in[i].run_count;
    a->kind = in[i].kind;
    a->position = in[i].position;
    a->annotation_index = in[i].annotation_index;
    a->vertical = in[i].vertical;
    a->room_before = from26(in[i].lead, c->scale);
    a->room_after = from26(in[i].trail, c->scale);
    a->child_count = in[i].child_count;
    a->part_count = in[i].part_count;
    if (in[i].part_count) {
      GLAYINLINE_AnnotationPart * parts = c->parts;
      c->parts += in[i].part_count;
      for (size_t k = 0; k < in[i].part_count; k++) {
        parts[k].annotation_index = in[i].parts[k].annotation_index;
        parts[k].base_start = in[i].parts[k].base_start;
        parts[k].base_end = in[i].parts[k].base_end;
        parts[k].box = rect_out(in[i].parts[k].box, c->scale);
        parts[k].box_first = in[i].parts[k].box_first;
        parts[k].box_count = in[i].parts[k].box_count;
      }
      a->parts = parts;
    }
    a->box_count = in[i].box_count;
    a->boxes = in[i].box_count ? c->boxes : NULL;
    for (size_t b = 0; b < in[i].box_count; b++) piece_out(c, &in[i].boxes[b]);
    a->runs = runs_out(c, in[i].runs, in[i].run_count);
    a->children = annotations_out(c, in[i].children, in[i].child_count);
  }
  return n ? first : NULL;
}

/** How a line's block axis lies: its extent there, and which way its line-over side is. */
typedef struct {
  bool vertical;
  bool over_far;   ///< The line-over side is the one with the greater coordinate: a column's right.
  bool far_start;  ///< The block-start side is.
} BlockAxis;

/** Move the place @p at by @p d, onto the grain. */
static void move_place(double * at, double d, double grain) {
  *at = on_grain(*at + d, grain);
}

/** Move @p run by @p d across its line. */
static void move_block(GLAYINLINE_LineRun * run, double d, bool vertical, double grain) {
  GLAYINLINE_PlacedGlyph * g = (GLAYINLINE_PlacedGlyph *)run->glyphs;

  for (size_t k = 0; k < run->glyph_count; k++) {
    move_place(vertical ? &g[k].pen_x : &g[k].pen_y, d, grain);
    move_place(vertical ? &g[k].x : &g[k].y, d, grain);
  }
}

/**
 * Move the annotations @p items by @p d across the line, and put back what the grid left out of each (@p in). A column
 * beside a row's base (inter-character) runs down across the row: what is left out of the places of its own
 * baselines is along the row, where text is on the grid.
 */
static void move_annotations(const LI_LineAnnotation * in, GLAYINLINE_LineAnnotation * items, size_t count, double d,
    BlockAxis axis, double scale, double grain) {
  for (size_t i = 0; i < count; i++) {
    const bool along = in[i].vertical == axis.vertical;
    const double text = d + in[i].text_rest / scale, box = d + in[i].box_rest / scale;

    move_place(axis.vertical ? &items[i].box.x : &items[i].box.y, box, grain);
    move_place(axis.vertical ? &items[i].box.width : &items[i].box.height, in[i].thickness_rest / scale, grain);
    for (size_t k = 0; k < items[i].part_count; k++) {
      GLAYINLINE_AnnotationPart * part = (GLAYINLINE_AnnotationPart *)&items[i].parts[k];
      if (!along) continue;   /* the part's extent down its base is its glyphs' */
      move_place(axis.vertical ? &part->box.x : &part->box.y, box, grain);
      move_place(axis.vertical ? &part->box.width : &part->box.height, in[i].thickness_rest / scale, grain);
    }
    for (size_t b = 0; b < items[i].box_count && along; b++) {
      const double up = in[i].boxes[b].raised_rest / scale;
      move_place(&((GLAYINLINE_BoxPiece *)items[i].boxes)[b].baseline, text + (axis.over_far ? up : -up), grain);
    }
    for (size_t k = 0; k < items[i].run_count; k++) {
      const double up = along ? in[i].runs[k].raised_rest / scale : 0;
      move_block((GLAYINLINE_LineRun *)&items[i].runs[k], text + (axis.over_far ? up : -up), axis.vertical, grain);
    }
    if (along) {
      move_annotations(in[i].children, (GLAYINLINE_LineAnnotation *)items[i].children, items[i].child_count, text, axis,
          scale, grain);
    }
  }
}

/**
 * Put back what the grid left out across line @p s, on @p l: the places of its baselines and the edges of its box.
 *
 * The engine places a line in whole steps, which seldom make a device pixel, and has beside each place what that leaves
 * out, so a baseline is the exact sum of what is over it and is rounded once, by whoever draws it. The line box
 * keeps its block-start edge: what is on the baseline goes from it by what the side between them grew by.
 */
static void block_exact(const LI_Line * s, GLAYINLINE_Line * l, BlockAxis axis, double scale, double grain) {
  /* Of the sides, the one toward the glyphs' tops: sideways-lr has a line's ascent on the side of their feet. */
  const bool feet_over = axis.vertical && !axis.over_far;
  const double over = (feet_over ? s->under_rest : s->over_rest) / scale;
  const double under = (feet_over ? s->over_rest : s->under_rest) / scale;
  const double all = over + under;
  const double toward = axis.over_far == axis.far_start ? over : under;
  const double down = s->top_rest / scale, start = axis.far_start ? -down : down;   /* the box itself */
  const double d = start + (axis.far_start ? -toward : toward);

  for (size_t k = 0; k < s->run_count; k++) {
    const double up = s->runs[k].raised_rest / scale;
    move_block((GLAYINLINE_LineRun *)&l->runs[k], d + (axis.over_far ? up : -up), axis.vertical, grain);
  }
  for (size_t b = 0; b < l->box_count; b++) {
    const double up = s->boxes[b].raised_rest / scale;
    move_place(&((GLAYINLINE_BoxPiece *)l->boxes)[b].baseline, d + (axis.over_far ? up : -up), grain);
  }
  move_place(&l->ascent, s->ascent_rest / scale, grain);
  move_place(&l->descent, s->descent_rest / scale, grain);
  move_place(&l->baseline, d, grain);
  if (axis.vertical) {
    move_place(&l->box.width, all, grain);
    move_place(&l->box.x, start - (axis.far_start ? all : 0), grain);
    l->ink.x += l->ink.width > 0 ? d : 0;
  }
  else {
    move_place(&l->box.height, all, grain);
    move_place(&l->box.y, start, grain);
    l->ink.y += l->ink.width > 0 ? d : 0;
  }
  move_annotations(s->annotations, (GLAYINLINE_LineAnnotation *)l->annotations, l->annotation_count, d, axis, scale, grain);
}

/** Fill @p out from the engine's @p engine (which it takes over), at @p scale. */
static GLAYINLINE_Result layout_out(const GLAYINLINE_Paragraph * p, LI_Layout * engine, GLAYINLINE_Layout * out,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * a = p->allocator;
  LayoutStorage * st;
  Counts k = {0, 0, 0, 0, 0};
  size_t bytes;
  Cursor c;
  char * arena;

  for (size_t i = 0; i < engine->line_count; i++) {
    count_runs(engine->lines[i].runs, engine->lines[i].run_count, &k);
    count_annotations(engine->lines[i].annotations, engine->lines[i].annotation_count, &k);
    k.boxes += engine->lines[i].box_count;
  }
  bytes = engine->line_count * sizeof(GLAYINLINE_Line) + k.runs * sizeof(GLAYINLINE_LineRun)
      + k.annotations * sizeof(GLAYINLINE_LineAnnotation) + k.boxes * sizeof(GLAYINLINE_BoxPiece)
      + k.parts * sizeof(GLAYINLINE_AnnotationPart) + k.glyphs * sizeof(GLAYINLINE_PlacedGlyph);
  st = a->malloc_fn(a->ctx, sizeof *st);
  arena = st ? a->malloc_fn(a->ctx, bytes ? bytes : 1) : NULL;
  if (!st || !arena) {
    if (st) {
      a->free_fn(a->ctx, st);
    }
    glayinline_engine_layout_free(engine);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
  }
  memset(arena, 0, bytes ? bytes : 1);
  st->engine = *engine;
  st->arena = arena;
  /* Lines, runs, annotations, box pieces, merged parts and glyphs, in that order and alignment: every type is a
     struct of pointer-aligned members except the glyphs, which come last. */
  memset(out, 0, sizeof *out);
  out->lines = (GLAYINLINE_Line *)arena;
  c.runs = (GLAYINLINE_LineRun *)(arena + engine->line_count * sizeof(GLAYINLINE_Line));
  c.annotations = (GLAYINLINE_LineAnnotation *)((char *)c.runs + k.runs * sizeof(GLAYINLINE_LineRun));
  c.boxes = (GLAYINLINE_BoxPiece *)((char *)c.annotations + k.annotations * sizeof(GLAYINLINE_LineAnnotation));
  c.parts = (GLAYINLINE_AnnotationPart *)((char *)c.boxes + k.boxes * sizeof(GLAYINLINE_BoxPiece));
  c.glyphs = (GLAYINLINE_PlacedGlyph *)((char *)c.parts + k.parts * sizeof(GLAYINLINE_AnnotationPart));
  c.scale = p->scale;
  c.grain = block_grain(p->scale);
  c.span_origin = p->engine->span_origin;
  for (size_t i = 0; i < engine->line_count; i++) {
    const LI_Line * s = &engine->lines[i];
    GLAYINLINE_Line * l = &out->lines[i];

    l->start = s->start;
    l->end = s->end;
    l->run_count = s->run_count;
    l->offset = from26(s->offset, p->scale);
    l->extent = from26(s->extent, p->scale);
    l->box = rect_out(s->box, p->scale);
    l->baseline = from26(s->baseline, p->scale);
    l->ascent = from26(s->ascent, p->scale);
    l->descent = from26(s->descent, p->scale);
    l->annotation_over = on_grain(s->annotation_over / p->scale, c.grain);
    l->annotation_under = on_grain(s->annotation_under / p->scale, c.grain);
    l->truncated = s->truncated;
    l->justified = s->justified;
    l->box_index = s->box_index;
    l->segment = s->segment;
    l->last = s->last;
    l->remaining = from26(s->remaining, p->scale);
    l->rtl = s->rtl;
    l->ink = rect_out(s->ink, p->scale);
    l->annotation_count = s->annotation_count;
    l->runs = runs_out(&c, s->runs, s->run_count);
    l->annotations = annotations_out(&c, s->annotations, s->annotation_count);
    l->box_count = s->box_count;
    l->boxes = s->box_count ? c.boxes : NULL;
    for (size_t b = 0; b < s->box_count; b++) piece_out(&c, &s->boxes[b]);
  }
  out->line_count = engine->line_count;
  out->writing_mode = engine->writing_mode;
  out->text_orientation = engine->text_orientation;
  out->dominant_baseline = engine->dominant_baseline;
  out->dominant_baseline_height = on_grain(engine->dominant_baseline_height / p->scale, c.grain);
  out->width = from26(engine->width, p->scale);
  out->height = from26(engine->height, p->scale);
  out->truncated = engine->truncated;
  out->next_byte = engine->next_byte;
  out->stopped_by_budget = engine->stopped_by_budget;
  out->clamped = engine->clamped;
  out->ink = rect_out(engine->ink, p->scale);
  {
    const GLAYINLINE_WritingMode mode = engine->writing_mode;
    const BlockAxis axis = {
      .vertical = mode != GLAYINLINE_WRITING_HORIZONTAL_TB,
      .over_far = mode != GLAYINLINE_WRITING_HORIZONTAL_TB && mode != GLAYINLINE_WRITING_SIDEWAYS_LR,
      .far_start = mode == GLAYINLINE_WRITING_VERTICAL_RL || mode == GLAYINLINE_WRITING_SIDEWAYS_RL,
    };
    for (size_t i = 0; i < engine->line_count; i++) block_exact(&engine->lines[i], &out->lines[i], axis, p->scale, c.grain);
  }
  glayinline_lay_along_exact(p->engine, engine, out, p->scale);
  out->allocator = a;
  out->storage_ = st;
  out->paragraph_ = p;
  memset(engine, 0, sizeof *engine);
  return GLAYINLINE_OK;
}

void glayinline_layout_free(GLAYINLINE_Layout * layout) {
  LayoutStorage * st;

  if (!layout || !layout->storage_) {
    if (layout) {
      memset(layout, 0, sizeof *layout);
    }
    return;
  }
  st = layout->storage_;
  glayinline_engine_layout_free(&st->engine);
  layout->allocator->free_fn(layout->allocator->ctx, st->arena);
  layout->allocator->free_fn(layout->allocator->ctx, st);
  memset(layout, 0, sizeof *layout);
}

/** The engine's layout behind a public one made from @p paragraph, or NULL. */
static const LI_Layout * engine_layout(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout) {
  if (!paragraph || !layout || !layout->storage_ || layout->paragraph_ != paragraph) {
    return NULL;
  }
  return &((const LayoutStorage *)layout->storage_)->engine;
}

/** The last step in making a public layout: one copy of its glyphs is enough. */
static GLAYINLINE_Result layout_made(const GLAYINLINE_Paragraph * p, GLAYINLINE_Layout * out, GLAYINLINE_Error * error) {
  LayoutStorage * st = out->storage_;

  if (glayinline_lay_drop_glyphs(&st->engine, out, p->scale)) return GLAYINLINE_OK;
  glayinline_layout_free(out);
  return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
}

/** A width the caller gives along the lines: GLAYINLINE_UNBOUNDED, or finite and nonnegative. */
static GLAYINLINE_Result width_in(double width, double scale, GFNT_F26Dot6 * out, LI_Part * part) {
  *part = 0;
  if (not_finite(width) && width > 0) { /* +infinity: NaN compares false */
    *out = LI_LAYOUT_UNBOUNDED;
    return GLAYINLINE_OK;
  }
  return along_in(width, scale, false, out, part);
}

static GLAYINLINE_Result refuse(GLAYINLINE_Error * error, GLAYINLINE_Result r) {
  return glayinline_error_set(error, r, 0, GFNT_GLYPH_NONE,
      r == GLAYINLINE_ERR_LIMIT ? "a length is outside the range this paragraph's scale holds"
                                : "a length is not a number, is infinite, or is negative where it may not be");
}

/** Add @p d to a coordinate along the line. */
static void shift_runs(GLAYINLINE_LineRun * runs, size_t count, double d, bool vertical) {
  for (size_t i = 0; i < count; i++) {
    GLAYINLINE_PlacedGlyph * g = (GLAYINLINE_PlacedGlyph *)runs[i].glyphs;

    runs[i].pos += d;
    for (size_t k = 0; k < runs[i].glyph_count; k++) {
      if (vertical) {
        g[k].pen_y += d;
        g[k].y += d;
      }
      else {
        g[k].pen_x += d;
        g[k].x += d;
      }
    }
  }
}

void glayinline_lay_shift_annotations(GLAYINLINE_LineAnnotation * items, size_t count, double d, bool vertical) {
  for (size_t i = 0; i < count; i++) {
    if (vertical) items[i].box.y += d;
    else items[i].box.x += d;
    for (size_t k = 0; k < items[i].part_count; k++) {
      GLAYINLINE_AnnotationPart * part = (GLAYINLINE_AnnotationPart *)&items[i].parts[k];
      if (vertical) part->box.y += d;
      else part->box.x += d;
    }
    for (size_t b = 0; b < items[i].box_count; b++) ((GLAYINLINE_BoxPiece *)items[i].boxes)[b].pos += d;
    shift_runs((GLAYINLINE_LineRun *)items[i].runs, items[i].run_count, d, vertical);
    glayinline_lay_shift_annotations((GLAYINLINE_LineAnnotation *)items[i].children, items[i].child_count, d, vertical);
  }
}

/**
 * A finite width beyond the range the paragraph's grid holds, which is at least the paragraph's max-content: the
 * paragraph is laid out at the end of the range, which breaks it as any width that wide would (no line is
 * wrapped), and each line is then moved along the line by what the real width adds to its alignment. How far a line
 * moves is read off two layouts, at the end of the range and a step inside it: its offset changes by nothing (start),
 * half of the difference in width (center) or all of it (end). A line that justification has widened would move every
 * glyph by a different share, which is not done: that is refused, as is a layout that is not of the same lines both
 * times.
 */
static GLAYINLINE_Result layout_beyond_range(const GLAYINLINE_Paragraph * paragraph, double width, GLAYINLINE_Layout * out,
    GLAYINLINE_Error * error) {
  const GFNT_F26Dot6 w1 = (GFNT_F26Dot6)API_LIMIT, w2 = w1 - (1 << 20);
  GFNT_F26Dot6 content = 0;
  LI_Layout near_end, inside;
  GLAYINLINE_Result r;
  double * shift;
  bool vertical;

  memset(&near_end, 0, sizeof near_end);
  memset(&inside, 0, sizeof inside);
  if (paragraph->engine == NULL
      || glayinline_engine_paragraph_max_content(paragraph->engine, &content, NULL) != GLAYINLINE_OK || content > w2) {
    return refuse(error, GLAYINLINE_ERR_LIMIT);
  }
  if ((r = glayinline_engine_paragraph_layout(paragraph->engine, w2, 0, &inside, error)) != GLAYINLINE_OK) {
    return r;
  }
  if ((r = glayinline_engine_paragraph_layout(paragraph->engine, w1, 0, &near_end, error)) != GLAYINLINE_OK) {
    glayinline_engine_layout_free(&inside);
    return r;
  }
  vertical = near_end.writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  shift = paragraph->allocator->calloc_fn(paragraph->allocator->ctx, near_end.line_count ? near_end.line_count : 1,
      sizeof *shift);
  r = GLAYINLINE_OK;
  if (!shift) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
  }
  else if (near_end.line_count != inside.line_count || near_end.truncated || inside.truncated
      || near_end.writing_mode == GLAYINLINE_WRITING_SIDEWAYS_LR) {
    r = GLAYINLINE_ERR_LIMIT;
  }
  for (size_t i = 0; r == GLAYINLINE_OK && i < near_end.line_count; i++) {
    const int64_t d = (int64_t)near_end.lines[i].offset - inside.lines[i].offset, whole = (int64_t)w1 - w2;
    const int64_t half = d * 2 - whole;

    if (near_end.lines[i].justified || inside.lines[i].justified) r = GLAYINLINE_ERR_LIMIT;
    else if (d >= -1 && d <= 1) shift[i] = 0;
    else if (half >= -2 && half <= 2) shift[i] = 0.5;
    else if (d - whole >= -1 && d - whole <= 1) shift[i] = 1;
    else r = GLAYINLINE_ERR_LIMIT;
  }
  glayinline_engine_layout_free(&inside);
  if (r != GLAYINLINE_OK) {
    paragraph->allocator->free_fn(paragraph->allocator->ctx, shift);
    glayinline_engine_layout_free(&near_end);
    return r == GLAYINLINE_ERR_OOM ? r : refuse(error, r);
  }
  {
    const double more = width - from26(w1, paragraph->scale);
    const GFNT_F26Dot6 box_was = vertical ? (near_end.line_count ? near_end.lines[0].box.height : 0)
                                          : (near_end.line_count ? near_end.lines[0].box.width : 0);
    const bool full_box = near_end.line_count && box_was == w1;

    if ((r = layout_out(paragraph, &near_end, out, error)) != GLAYINLINE_OK) {
      paragraph->allocator->free_fn(paragraph->allocator->ctx, shift);
      return r;
    }
    out->ink = (GLAYINLINE_Rect){0, 0, 0, 0};
    {
      bool ink_set = false;

      for (size_t i = 0; i < out->line_count; i++) {
        GLAYINLINE_Line * l = &out->lines[i];
        const double d = shift[i] * more;

        l->offset += d;
        if (vertical) {
          l->box.y += d;
          l->ink.y += d;
          if (full_box) l->box.height = width;
        }
        else {
          l->box.x += d;
          l->ink.x += d;
          if (full_box) l->box.width = width;
        }
        shift_runs((GLAYINLINE_LineRun *)l->runs, l->run_count, d, vertical);
        glayinline_lay_shift_annotations((GLAYINLINE_LineAnnotation *)l->annotations, l->annotation_count, d, vertical);
        for (size_t b = 0; b < l->box_count; b++) ((GLAYINLINE_BoxPiece *)l->boxes)[b].pos += d;
        if (l->ink.width > 0 && l->ink.height > 0) {
          if (!ink_set) {
            out->ink = l->ink;
            ink_set = true;
          }
          else {
            const double x0 = out->ink.x < l->ink.x ? out->ink.x : l->ink.x;
            const double y0 = out->ink.y < l->ink.y ? out->ink.y : l->ink.y;
            const double x1 = out->ink.x + out->ink.width > l->ink.x + l->ink.width ? out->ink.x + out->ink.width
                                                                                     : l->ink.x + l->ink.width;
            const double y1 = out->ink.y + out->ink.height > l->ink.y + l->ink.height ? out->ink.y + out->ink.height
                                                                                      : l->ink.y + l->ink.height;

            out->ink = (GLAYINLINE_Rect){x0, y0, x1 - x0, y1 - y0};
          }
        }
      }
    }
    if (vertical) out->height = width;
    else out->width = width;
  }
  paragraph->allocator->free_fn(paragraph->allocator->ctx, shift);
  return layout_made(paragraph, out, error);
}

static GLAYINLINE_Result paragraph_layout_inner(const GLAYINLINE_Paragraph * paragraph, double width,
    GLAYINLINE_Layout * out, GLAYINLINE_Error * error) {
  LI_Layout engine;
  GFNT_F26Dot6 w;
  LI_Part part;
  GLAYINLINE_Result r;
  bool clamped = false;

  if (!paragraph || !out) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a paragraph and an output are required");
  }
  if ((r = width_in(width, paragraph->scale, &w, &part)) == GLAYINLINE_ERR_LIMIT) {
    if (width > 0 && width * paragraph->scale <= 4503599627370496.0   // 2^52 steps
        && (r = layout_beyond_range(paragraph, width, out, error)) != GLAYINLINE_ERR_LIMIT) {
      return r;
    }
    /* What moving the lines cannot give (a justified line, a column read upward) is laid out at the end of the range. */
    glayinline_error_clear(error);
    r = width_in(held_place(width, paragraph->scale, &clamped), paragraph->scale, &w, &part);
  }
  if (r != GLAYINLINE_OK) {
    return refuse(error, r);
  }
  memset(&engine, 0, sizeof engine);
  if ((r = glayinline_engine_paragraph_layout(paragraph->engine, w, part, &engine, error)) != GLAYINLINE_OK) {
    return r;
  }
  if ((r = layout_out(paragraph, &engine, out, error)) == GLAYINLINE_OK) {
    if (clamped) out->clamped = true;
    r = layout_made(paragraph, out, error);
  }
  return r;
}

GLAYINLINE_Result glayinline_paragraph_layout(const GLAYINLINE_Paragraph * paragraph, double width,
    GLAYINLINE_Layout * out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, paragraph_layout_inner(paragraph, width, out, &found), &found);
}

bool glayinline_paragraph_space_removed(const GLAYINLINE_Paragraph * paragraph, size_t offset) {
  const LI_Paragraph * p = paragraph ? paragraph->engine : NULL;
  size_t lo = 0, hi = p ? p->unit_count : 0;

  if (!p || offset >= p->cp_byte[p->length]) return false;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;

    if (p->cp_byte[p->units[mid].cp_start] <= offset) lo = mid + 1;
    else hi = mid;
  }
  return lo && p->units[lo - 1].collapsed_away;
}

GLAYINLINE_Result glayinline_paragraph_min_content(const GLAYINLINE_Paragraph * paragraph, double * out) {
  GFNT_F26Dot6 v = 0;
  LI_Part part = 0;
  GLAYINLINE_Result r;

  if (!paragraph || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = glayinline_engine_paragraph_min_content(paragraph->engine, &v, &part)) == GLAYINLINE_OK) {
    *out = along_out(v, part, paragraph->scale);
  }
  return r;
}

GLAYINLINE_Result glayinline_paragraph_max_content(const GLAYINLINE_Paragraph * paragraph, double * out) {
  GFNT_F26Dot6 v = 0;
  LI_Part part = 0;
  GLAYINLINE_Result r;

  if (!paragraph || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = glayinline_engine_paragraph_max_content(paragraph->engine, &v, &part)) == GLAYINLINE_OK) {
    *out = along_out(v, part, paragraph->scale);
  }
  return r;
}

/* ------------------------------------------------------------------------------- hit testing */

GLAYINLINE_Result glayinline_layout_hit_test(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout,
    double x, double y, GLAYINLINE_Hit * out) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  GFNT_F26Dot6 ix, iy;
  GLAYINLINE_Result r;

  if (!e || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = to26(x, paragraph->scale, true, &ix)) != GLAYINLINE_OK || (r = to26(y, paragraph->scale, true, &iy)) != GLAYINLINE_OK) {
    return r;
  }
  return glayinline_engine_layout_hit_test(paragraph->engine, e, ix, iy, out);
}

GLAYINLINE_Result glayinline_layout_caret(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout,
    size_t offset, GLAYINLINE_Affinity affinity, GLAYINLINE_Caret * out) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  LI_Caret c;
  GLAYINLINE_Result r;

  if (!e || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = glayinline_engine_layout_caret(paragraph->engine, e, offset, affinity, &c)) != GLAYINLINE_OK) {
    return r;
  }
  out->line = c.line;
  out->x = from26(c.x, paragraph->scale);
  out->y = from26(c.y, paragraph->scale);
  out->length = from26(c.length, paragraph->scale);
  out->horizontal = c.horizontal;
  return GLAYINLINE_OK;
}

static void anchor_out(const GLAYINLINE_Paragraph * paragraph, const LI_Anchor * a, GLAYINLINE_Anchor * out) {
  out->line = a->line;
  out->position = from26(a->position, paragraph->scale);
  out->rtl = a->rtl;
  out->shown = a->shown;
  out->box.x = from26(a->box.x, paragraph->scale);
  out->box.y = from26(a->box.y, paragraph->scale);
  out->box.width = from26(a->box.width, paragraph->scale);
  out->box.height = from26(a->box.height, paragraph->scale);
  out->vertical = a->vertical;
}

/** Where the answers of glayinline_layout_anchors() go. */
typedef struct {
  const GLAYINLINE_Paragraph * paragraph;
  GLAYINLINE_Anchor * out;
} AnchorsOut;

static void anchors_give(void * ctx, size_t index, const LI_Anchor * a) {
  const AnchorsOut * to = ctx;

  anchor_out(to->paragraph, a, &to->out[index]);
}

GLAYINLINE_Result glayinline_layout_anchors(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout,
    const GLAYINLINE_FlowAnchor * anchors, size_t count, GLAYINLINE_Anchor * out) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  AnchorsOut to = {paragraph, out};

  if (!e || (count && (!anchors || !out))) {
    return GLAYINLINE_ERR_INVALID;
  }
  return glayinline_engine_layout_anchors(paragraph->engine, e, anchors, count, anchors_give, &to);
}

GLAYINLINE_Result glayinline_layout_anchor(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout,
    size_t offset, size_t box, size_t boxes_before, GLAYINLINE_Anchor * out) {
  const GLAYINLINE_FlowAnchor anchor = {offset, box, boxes_before};

  return glayinline_layout_anchors(paragraph, layout, &anchor, 1, out);
}

GLAYINLINE_Result glayinline_layout_annotation_anchor(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, const size_t * path, size_t depth, size_t offset, size_t box,
    size_t boxes_before, GLAYINLINE_Anchor * out) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  LI_Anchor a;
  GLAYINLINE_Result r;

  if (!e || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = glayinline_engine_layout_annotation_anchor(paragraph->engine, e, path, depth, offset, box, boxes_before,
          &a)) != GLAYINLINE_OK) {
    return r;
  }
  anchor_out(paragraph, &a, out);
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_layout_range_rects(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout,
    size_t start, size_t end, GLAYINLINE_Rect * out, size_t capacity, size_t * count) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  LI_Rect * rects = NULL;
  GLAYINLINE_Result r;

  if (!e || !count || (capacity && !out)) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (capacity) {
    rects = paragraph->allocator->malloc_fn(paragraph->allocator->ctx, capacity * sizeof *rects);
    if (!rects) {
      return GLAYINLINE_ERR_OOM;
    }
  }
  r = glayinline_engine_layout_range_rects(paragraph->engine, e, start, end, rects, capacity, count);
  for (size_t i = 0; rects && i < capacity && i < *count; i++) {
    out[i] = rect_out(rects[i], paragraph->scale);
  }
  if (rects) {
    paragraph->allocator->free_fn(paragraph->allocator->ctx, rects);
  }
  return r;
}

GLAYINLINE_Result glayinline_layout_inline_box_rects(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout,
    size_t start, size_t end, GLAYINLINE_InlineSizing sizing, double over_extent, double under_extent,
    GLAYINLINE_Rect * out, size_t capacity, size_t * count) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  LI_Rect * rects = NULL;
  GLAYINLINE_Result r;
  GFNT_F26Dot6 over = 0, under = 0;

  if (!e || !count || (capacity && !out)) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((unsigned)sizing > GLAYINLINE_INLINE_SIZING_STRETCH) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (sizing == GLAYINLINE_INLINE_SIZING_STRETCH
      && ((r = to26(over_extent, paragraph->scale, false, &over)) != GLAYINLINE_OK
          || (r = to26(under_extent, paragraph->scale, false, &under)) != GLAYINLINE_OK)) {
    return r;
  }
  if (capacity) {
    rects = paragraph->allocator->malloc_fn(paragraph->allocator->ctx, capacity * sizeof *rects);
    if (!rects) {
      return GLAYINLINE_ERR_OOM;
    }
  }
  r = glayinline_engine_layout_box_rects(paragraph->engine, e, start, end,
      sizing == GLAYINLINE_INLINE_SIZING_STRETCH, over, under, rects, capacity, count);
  for (size_t i = 0; rects && i < capacity && i < *count; i++) {
    out[i] = rect_out(rects[i], paragraph->scale);
  }
  if (rects) {
    paragraph->allocator->free_fn(paragraph->allocator->ctx, rects);
  }
  return r;
}

/* ------------------------------------------------------------------------------------ decorations */

typedef struct {
  LI_DecorationLayout engine;
  GLAYINLINE_DecorationSegment * segments;
} DecorationStorage;

static GLAYINLINE_Result paragraph_decoration_layout_inner(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t start, size_t end, GLAYINLINE_DecorationLine line, double offset,
    double thickness, GLAYINLINE_DecorationSkipInk skip_ink, GLAYINLINE_DecorationLayout * out, GLAYINLINE_Error * error) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  const GLAYINLINE_Allocator * a;
  DecorationStorage * st;
  GFNT_F26Dot6 o, t;
  GLAYINLINE_Result r;

  if (!e || !out) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a paragraph, a layout made from it and an output are required");
  }
  if ((r = to26(offset, paragraph->scale, true, &o)) != GLAYINLINE_OK
      || (r = to26(thickness, paragraph->scale, false, &t)) != GLAYINLINE_OK) {
    return refuse(error, r);
  }
  /* A paragraph of very large text is laid out scaled down, where a thin line rounds to nothing: it keeps one unit. */
  if (t == 0 && thickness > 0) {
    t = 1;
  }
  a = paragraph->allocator;
  st = a->malloc_fn(a->ctx, sizeof *st);
  if (!st) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
  }
  memset(st, 0, sizeof *st);
  r = glayinline_engine_paragraph_decoration_layout(paragraph->engine, e, start, end, line, o, t, skip_ink, &st->engine,
      error);
  if (r != GLAYINLINE_OK) {
    a->free_fn(a->ctx, st);
    return r;
  }
  if (st->engine.segment_count) {
    st->segments = a->malloc_fn(a->ctx, st->engine.segment_count * sizeof *st->segments);
    if (!st->segments) {
      glayinline_engine_decoration_layout_free(&st->engine);
      a->free_fn(a->ctx, st);
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
    }
    for (size_t i = 0; i < st->engine.segment_count; i++) {
      st->segments[i].line = st->engine.segments[i].line;
      st->segments[i].box = rect_out(st->engine.segments[i].box, paragraph->scale);
    }
  }
  memset(out, 0, sizeof *out);
  out->segments = st->segments;
  out->segment_count = st->engine.segment_count;
  out->allocator = a;
  out->storage_ = st;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_paragraph_decoration_layout(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t start, size_t end, GLAYINLINE_DecorationLine line, double offset,
    double thickness, GLAYINLINE_DecorationSkipInk skip_ink, GLAYINLINE_DecorationLayout * out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, paragraph_decoration_layout_inner(paragraph, layout, start, end, line, offset, thickness, skip_ink, out, &found), &found);
}

void glayinline_decoration_layout_free(GLAYINLINE_DecorationLayout * layout) {
  DecorationStorage * st;

  if (!layout || !layout->storage_) {
    if (layout) {
      memset(layout, 0, sizeof *layout);
    }
    return;
  }
  st = (DecorationStorage *)layout->storage_;
  glayinline_engine_decoration_layout_free(&st->engine);
  if (st->segments) {
    layout->allocator->free_fn(layout->allocator->ctx, st->segments);
  }
  layout->allocator->free_fn(layout->allocator->ctx, st);
  memset(layout, 0, sizeof *layout);
}

/* ---------------------------------------------------------------------------------------- columns */

typedef struct {
  LI_ColumnLayout engine;
} ColumnStorage;

static GLAYINLINE_Result paragraph_layout_columns_inner(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_ColumnOptions * options, GLAYINLINE_ColumnLayout * out, GLAYINLINE_Error * error) {
  LI_ColumnOptions o;
  LI_Part extent_part;   /* across the lines, where only the grid's heights are partitioned */
  ColumnStorage * st;
  const GLAYINLINE_Allocator * a;
  GLAYINLINE_Result r;

  if (!paragraph || !options || !out) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a paragraph, column options and an output are required");
  }
  memset(&o, 0, sizeof o);
  o.count = options->count;
  o.fill = options->fill;
  o.overflow = options->overflow;
  o.orphans = options->orphans;
  o.widows = options->widows;
  if ((r = along_in(options->inline_size, paragraph->scale, false, &o.inline_size, &o.inline_size_part)) != GLAYINLINE_OK
      || (r = along_in(options->inline_gap, paragraph->scale, false, &o.inline_gap, &o.inline_gap_part)) != GLAYINLINE_OK
      || (r = width_in(options->block_extent, paragraph->scale, &o.block_extent, &extent_part)) != GLAYINLINE_OK) {
    return refuse(error, r);
  }
  a = paragraph->allocator;
  st = a->malloc_fn(a->ctx, sizeof *st);
  if (!st) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
  }
  memset(st, 0, sizeof *st);
  if ((r = glayinline_engine_paragraph_layout_columns(paragraph->engine, &o, &st->engine, error)) != GLAYINLINE_OK) {
    a->free_fn(a->ctx, st);
    return r;
  }
  memset(out, 0, sizeof *out);
  out->column_count = st->engine.column_count;
  out->column_line_starts = st->engine.column_line_starts;
  out->next_byte = st->engine.next_byte;
  out->complete = st->engine.complete;
  {
    /* The lines go through layout_out, which takes the engine's layout over; the column record keeps the
       starts, which it owns apart from the layout. */
    LI_Layout lines = st->engine.layout;

    memset(&st->engine.layout, 0, sizeof st->engine.layout);
    if ((r = layout_out(paragraph, &lines, &out->layout, error)) != GLAYINLINE_OK
        || (r = layout_made(paragraph, &out->layout, error)) != GLAYINLINE_OK) {
      a->free_fn(a->ctx, st->engine.storage_);   // the starts; the lines went to layout_out, which left the engine's empty
      a->free_fn(a->ctx, st);
      memset(out, 0, sizeof *out);
      return r;
    }
  }
  out->storage_ = st;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_paragraph_layout_columns(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_ColumnOptions * options, GLAYINLINE_ColumnLayout * out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, paragraph_layout_columns_inner(paragraph, options, out, &found), &found);
}

void glayinline_column_layout_free(GLAYINLINE_ColumnLayout * layout) {
  ColumnStorage * st;
  const GLAYINLINE_Allocator * a;

  if (!layout || !layout->storage_) {
    if (layout) {
      memset(layout, 0, sizeof *layout);
    }
    return;
  }
  st = layout->storage_;
  a = layout->layout.allocator;
  glayinline_layout_free(&layout->layout);
  if (a) {
    // The starts are the column record's own; the engine's layout is empty, its lines having gone to the caller's.
    a->free_fn(a->ctx, st->engine.storage_);
    a->free_fn(a->ctx, st);
  }
  memset(layout, 0, sizeof *layout);
}

/* -------------------------------------------------------------------------------------- flow */

/** The bridge between the engine's band question, in 26.6, and the caller's, in its own units. */
typedef struct {
  const GLAYINLINE_LineConstraint * constraint;
  double scale;
  LI_Exclusions exclusions;     ///< When the caller's band is glayinline_exclusions_band: its exclusions, in 26.6.
  bool built_in;
} Bridge;

static GLAYINLINE_Result bridge_band(void * ctx, GFNT_F26Dot6 top, GFNT_F26Dot6 height, LI_Band * out) {
  Bridge * b = ctx;
  GLAYINLINE_Band band;
  GLAYINLINE_Result r;
  double t = from26(top, b->scale);

  if (b->built_in) {
    return glayinline_engine_exclusions_band(&b->exclusions, top, height, out);
  }
  memset(&band, 0, sizeof band);
  r = b->constraint->band(b->constraint->ctx, t, from26(height, b->scale), &band);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if ((r = along_in(band.start, b->scale, true, &out->start, &out->start_part)) != GLAYINLINE_OK
      || (r = along_in(band.width, b->scale, false, &out->width, &out->width_part)) != GLAYINLINE_OK) {
    return r;
  }
  /* No later room: next_top at or before top, or not a number at all. */
  if (!(band.next_top > t) || not_finite(band.next_top)) {
    out->next_top = top;
    return band.next_top != band.next_top ? GLAYINLINE_ERR_INVALID : GLAYINLINE_OK;
  }
  return to26(band.next_top, b->scale, true, &out->next_top);
}

static void exclusions_free(const GLAYINLINE_Allocator * a, LI_Exclusions * e) {
  for (size_t i = 0; e->items && i < e->count; i++) {
    if (e->items[i].shape == GLAYINLINE_EXCLUSION_POLYGON && e->items[i].geometry.polygon.points) {
      a->free_fn(a->ctx, (void *)e->items[i].geometry.polygon.points);
    }
  }
  if (e->items) {
    a->free_fn(a->ctx, (void *)e->items);
  }
  memset(e, 0, sizeof *e);
}

/** @p in at @p scale into @p out, which exclusions_free releases. */
static GLAYINLINE_Result exclusions_in(const GLAYINLINE_Allocator * a, const GLAYINLINE_Exclusions * in, double scale,
    LI_Exclusions * out) {
  LI_Exclusion * items;
  GLAYINLINE_Result r;

  memset(out, 0, sizeof *out);
  if (!in || (in->count && !in->items)) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = along_in(in->start, scale, true, &out->start, &out->start_part)) != GLAYINLINE_OK
      || (r = along_in(in->width, scale, false, &out->width, &out->width_part)) != GLAYINLINE_OK) {
    return r;
  }
  if (!in->count) {
    return GLAYINLINE_OK;
  }
  items = a->malloc_fn(a->ctx, in->count * sizeof *items);
  if (!items) {
    return GLAYINLINE_ERR_OOM;
  }
  memset(items, 0, in->count * sizeof *items);
  out->items = items;
  out->count = in->count;
  for (size_t i = 0; i < in->count; i++) {
    const GLAYINLINE_Exclusion * x = &in->items[i];

    items[i].shape = x->shape;
    items[i].side = x->side;
    if ((r = to26(x->margin, scale, false, &items[i].margin)) != GLAYINLINE_OK) {
      break;
    }
    if (x->shape == GLAYINLINE_EXCLUSION_RECTANGLE) {
      r = rect_in(x->geometry.rectangle, scale, true, &items[i].geometry.rectangle);
    }
    else if (x->shape == GLAYINLINE_EXCLUSION_CIRCLE) {
      if ((r = to26(x->geometry.circle.center.x, scale, true, &items[i].geometry.circle.center.x)) == GLAYINLINE_OK
          && (r = to26(x->geometry.circle.center.y, scale, true, &items[i].geometry.circle.center.y)) == GLAYINLINE_OK) {
        r = to26(x->geometry.circle.radius, scale, false, &items[i].geometry.circle.radius);
      }
    }
    else if (x->shape == GLAYINLINE_EXCLUSION_POLYGON) {
      size_t n = x->geometry.polygon.count;
      LI_FlowPoint * pts;

      if (n && !x->geometry.polygon.points) {
        r = GLAYINLINE_ERR_INVALID;
        break;
      }
      pts = n ? a->malloc_fn(a->ctx, n * sizeof *pts) : NULL;
      if (n && !pts) {
        r = GLAYINLINE_ERR_OOM;
        break;
      }
      items[i].geometry.polygon.points = pts;
      items[i].geometry.polygon.count = n;
      for (size_t k = 0; k < n && r == GLAYINLINE_OK; k++) {
        if ((r = to26(x->geometry.polygon.points[k].x, scale, true, &pts[k].x)) == GLAYINLINE_OK) {
          r = to26(x->geometry.polygon.points[k].y, scale, true, &pts[k].y);
        }
      }
    }
    if (r != GLAYINLINE_OK) {
      break;
    }
  }
  if (r != GLAYINLINE_OK) {
    exclusions_free(a, out);
  }
  return r;
}

/** The bridge between the engine's box question, in 26.6, and the caller's, in its own units. */
typedef struct {
  const GLAYINLINE_FlowOptions * options;
  GLAYINLINE_Segment * segments;   ///< Room for the caller's answer.
  double scale, grain;
  bool stop, clamped;              ///< `clamped`: a place or a width the caller gave is past the range, and at its end.
} BoxBridge;

/** A place or a height across the lines out, to the caller's callbacks. */
static double across_out(const BoxBridge * b, double v) {
  return on_grain(v / b->scale, b->grain);
}

static GLAYINLINE_Result bridge_boxes(void * ctx, double top, double height, LI_Segment * out,
    size_t capacity, size_t * count, double * next_top) {
  BoxBridge * b = ctx;
  const double t = across_out(b, top);
  double next = t;
  size_t n = 0;
  GLAYINLINE_Result r = b->options->boxes(b->options->ctx, t, across_out(b, height), b->segments, capacity, &n,
      &next);

  *count = 0;
  *next_top = top;
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if (n > capacity) {
    return GLAYINLINE_ERR_LIMIT;
  }
  for (size_t i = 0; i < n; i++) {
    if (not_finite(b->segments[i].start) || not_finite(b->segments[i].width)) {
      return GLAYINLINE_ERR_INVALID;
    }
    if ((r = along_in(held_place(b->segments[i].start, b->scale, &b->clamped), b->scale, true, &out[i].start, &out[i].start_part)) != GLAYINLINE_OK
        || (r = along_in(held_place(b->segments[i].width, b->scale, &b->clamped), b->scale, false, &out[i].width, &out[i].width_part)) != GLAYINLINE_OK) {
      return r;
    }
  }
  *count = n;
  // A hint that goes nowhere (not greater, not a number, or beyond the range) is none.
  if (!(next > t) || not_finite(next) || exact_in(next, b->scale, true, next_top) != GLAYINLINE_OK) {
    *next_top = top;
  }
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result bridge_lower(void * ctx, double top, double height, LI_Room width, double * next_top) {
  BoxBridge * b = ctx;
  const double t = across_out(b, top);
  double next = t;
  GLAYINLINE_Result r = b->options->lower(b->options->ctx, t, across_out(b, height),
      along_out(width.width, width.part, b->scale), &next);

  *next_top = top;
  if (r == GLAYINLINE_OK
      && (!(next > t) || not_finite(next) || exact_in(next, b->scale, true, next_top) != GLAYINLINE_OK)) {
    *next_top = top;
  }
  return r;
}

static GLAYINLINE_Result bridge_snap(void * ctx, double top, double height, double baseline, double * next_top) {
  BoxBridge * b = ctx;
  const double t = across_out(b, top);
  double next = t;
  GLAYINLINE_Result r = b->options->snap(b->options->ctx, t, across_out(b, height), across_out(b, baseline), &next);

  *next_top = top;
  if (r != GLAYINLINE_OK || !(next > t)) {
    return r == GLAYINLINE_OK && next != next ? GLAYINLINE_ERR_INVALID : r;
  }
  return exact_in(next, b->scale, true, next_top);
}

/** The engine's event as the caller's, and the answer back. */
static GLAYINLINE_Result bridge_event(void * ctx, LI_FlowEvent * event) {
  BoxBridge * b = ctx;
  GLAYINLINE_FlowEvent e;
  GLAYINLINE_FlowAnswer answer;
  GLAYINLINE_Result r;

  memset(&e, 0, sizeof e);
  e.kind = event->kind;
  e.anchor = event->anchor;
  e.top = across_out(b, event->top);
  e.height = across_out(b, event->height);
  e.used = along_out(event->used, event->used_part, b->scale);
  e.room = along_out(event->room, event->room_part, b->scale);
  e.leading = event->leading;
  e.end = event->end;
  e.box = event->box;
  answer.placed = false;
  answer.next_top = e.top;
  answer.stop = false;
  if ((r = b->options->on_event(b->options->ctx, &e, &answer)) != GLAYINLINE_OK) {
    return r;
  }
  event->placed = answer.placed;
  event->stop = answer.stop;
  if (answer.next_top > e.top) {
    return exact_in(held_place(answer.next_top, b->scale, &b->clamped), b->scale, true, &event->next_top);
  }
  return answer.next_top != answer.next_top ? GLAYINLINE_ERR_INVALID : GLAYINLINE_OK;
}

static GLAYINLINE_Result paragraph_layout_boxes_inner(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_FlowOptions * options, GLAYINLINE_Layout * out, GLAYINLINE_Error * error) {
  BoxBridge b;
  LI_FlowSpec spec;
  LI_Layout engine;
  GLAYINLINE_Result r;
  const size_t max_segments = options && options->max_segments ? options->max_segments : 64;

  if (!paragraph || !options || !options->boxes || !out) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a paragraph, options with a boxes callback and an output are required");
  }
  if ((unsigned)options->policy > GLAYINLINE_FLOW_STOP || max_segments > GLAYINLINE_SEGMENTS_MAX
      || not_finite(options->top) || !(options->search_step >= 0) || not_finite(options->search_step)
      || options->block_limit != options->block_limit
      || (unsigned)options->fragment > GLAYINLINE_FRAGMENT_SPREAD
      || (options->policy == GLAYINLINE_FLOW_STOP && !(options->block_limit > -INFINITY) )
      || (options->anchor_count && (!options->anchors || !options->on_event))
      || (options->line_end_count && !options->line_ends)
      || !(options->container_width >= 0) || not_finite(options->container_width)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the flow options are not valid");
  }
  memset(&b, 0, sizeof b);
  b.options = options;
  b.scale = paragraph->scale;
  b.grain = block_grain(paragraph->scale);
  b.stop = options->policy == GLAYINLINE_FLOW_STOP;
  b.segments = paragraph->allocator->calloc_fn(paragraph->allocator->ctx, max_segments, sizeof *b.segments);
  if (!b.segments) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "out of memory");
  }
  memset(&spec, 0, sizeof spec);
  spec.boxes = bridge_boxes;
  spec.lower = options->lower ? bridge_lower : NULL;
  spec.snap = options->snap ? bridge_snap : NULL;
  spec.ctx = &b;
  spec.stop = b.stop;
  spec.start_byte = options->start_byte;
  spec.end_byte = options->end_byte;
  if (options->stop_compatible) {
    double other_scale = 0;

    spec.compatible = glayinline_engine_of(options->stop_compatible, &other_scale);
  }
  spec.line_base = options->line_base;
  if (options->container_width > 0) {
    /* Held as the segments are, so that it cannot fail. */
    (void)to26(held_place(options->container_width, b.scale, &b.clamped), b.scale, false, &spec.container);
  }
  spec.fragment = options->fragment;
  spec.hyphenated_before = options->hyphenated_lines_before;
  spec.max_queries = options->max_queries;
  spec.max_segments = max_segments;
  spec.anchors = options->anchors;
  spec.anchor_count = options->anchor_count;
  spec.event = options->on_event ? bridge_event : NULL;
  spec.line_ends = options->line_ends;
  spec.line_end_count = options->line_end_count;
  spec.balance_heights = options->balance_heights;
  spec.block_limit = INT32_MAX;
  r = exact_in(held_place(options->top, b.scale, &b.clamped), b.scale, true, &spec.top);
  if (r == GLAYINLINE_OK && options->search_step > 0) {
    r = to26(held_place(options->search_step, b.scale, &b.clamped), b.scale, false, &spec.step);
    if (r == GLAYINLINE_OK && spec.step < 1) {
      spec.step = 1;
    }
  }
  if (r == GLAYINLINE_OK && b.stop && options->block_limit < HUGE_VAL) {
    GFNT_F26Dot6 limit;

    // A limit past the range is none: no box lies beyond the range anyway.
    spec.block_limit = to26(options->block_limit, b.scale, true, &limit) == GLAYINLINE_OK ? limit
        : options->block_limit < 0 ? INT32_MIN : INT32_MAX;
  }
  if (r != GLAYINLINE_OK) {
    paragraph->allocator->free_fn(paragraph->allocator->ctx, b.segments);
    return refuse(error, r);
  }
  memset(&engine, 0, sizeof engine);
  r = glayinline_engine_paragraph_layout_boxes(paragraph->engine, &spec, &engine, error);
  paragraph->allocator->free_fn(paragraph->allocator->ctx, b.segments);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if ((r = layout_out(paragraph, &engine, out, error)) == GLAYINLINE_OK) {
    if (b.clamped) out->clamped = true;
    r = layout_made(paragraph, out, error);
  }
  return r;
}

GLAYINLINE_Result glayinline_paragraph_layout_boxes(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_FlowOptions * options, GLAYINLINE_Layout * out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, paragraph_layout_boxes_inner(paragraph, options, out, &found), &found);
}

/** How many break opportunities before the greedy stop a first-line stop is searched among. */
#define FIRST_LINE_CANDIDATES 64

/**
 * How even a composition's lines are, as the browsers say it: the widest of them, the narrowest measure the composition
 * could be broken at. Smaller is better. (The variance of the extents gave other stops in 22 words at 39 letters.)
 */
typedef struct FirstLineScore {
  double spread;
} FirstLineScore;

static FirstLineScore first_line_score(const GLAYINLINE_Layout * head, const GLAYINLINE_Layout * rest) {
  FirstLineScore score = {head->lines[0].extent};

  for (size_t i = 0; i < rest->line_count; i++) {
    if (rest->lines[i].extent > score.spread) score.spread = rest->lines[i].extent;
  }
  return score;
}

/** The block position past a one-line layout's line: below a row; past a column, whose x is its block position where
 *  columns stack from the left, and is mirrored in the layout's width (the flow's block end) where they stack from the
 *  right. */
static double first_line_block_end(const GLAYINLINE_Layout * l) {
  const GLAYINLINE_Line * line = &l->lines[0];
  if (l->writing_mode == GLAYINLINE_WRITING_HORIZONTAL_TB) return line->box.y + line->box.height;
  if (l->writing_mode == GLAYINLINE_WRITING_VERTICAL_RL || l->writing_mode == GLAYINLINE_WRITING_SIDEWAYS_RL) {
    return l->width - line->box.x;
  }
  return line->box.x + line->box.width;
}

/* A line beside others is in one box with them, and the first formatted line is that box. */
static size_t first_box_lines(const GLAYINLINE_Layout * l) {
  size_t n = 1;
  while (n < l->line_count && l->lines[n].box_index == l->lines[0].box_index) {
    n++;
  }
  return n;
}

static bool first_line_better(FirstLineScore a, FirstLineScore b) {
  return a.spread < b.spread;
}

static GLAYINLINE_Result first_line_stop_inner(const GLAYINLINE_Paragraph * first, const GLAYINLINE_Paragraph * ordinary,
    const GLAYINLINE_FlowOptions * boxes, size_t * stop_byte, GLAYINLINE_Error * error) {
  GLAYINLINE_FlowOptions o;
  GLAYINLINE_Layout greedy_first = {0}, greedy_rest = {0};
  size_t candidates[FIRST_LINE_CANDIDATES], count = 0, greedy_stop, best;
  size_t greedy_lines = 0;
  double scale = 0;
  FirstLineScore best_score = {0};
  bool decided = false;
  GLAYINLINE_Result r;

  if (!first || !ordinary || !boxes || !boxes->boxes || !stop_byte) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "two paragraphs, boxes options and an output are required");
  }
  o = *boxes;
  o.end_byte = 0;
  o.stop_compatible = ordinary;
  r = glayinline_paragraph_layout_boxes(first, &o, &greedy_first, error);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if (!greedy_first.line_count) {
    glayinline_layout_free(&greedy_first);
    *stop_byte = 0;
    return GLAYINLINE_OK;
  }
  greedy_stop = greedy_first.lines[first_box_lines(&greedy_first) - 1].end;
  best = greedy_stop;
  if (o.anchor_count) {
    /* With something before an anchor this line is the greedy one; what is after it is balanced as it is laid. */
    r = glayinline_engine_flow_anchors_lead(glayinline_engine_of(first, &scale), o.anchors, o.anchor_count, &decided, error);
    if (r != GLAYINLINE_OK || !decided) {
      glayinline_layout_free(&greedy_first);
      if (r == GLAYINLINE_OK) *stop_byte = greedy_stop;
      return r;
    }
    decided = false;
  }
  r = glayinline_engine_first_line_candidates(glayinline_engine_of(first, &scale),
      glayinline_engine_of(ordinary, &scale), greedy_stop, candidates, FIRST_LINE_CANDIDATES, &count, &decided, error);
  if (r != GLAYINLINE_OK || decided) {
    glayinline_layout_free(&greedy_first);
    if (r == GLAYINLINE_OK) *stop_byte = greedy_stop;
    return r;
  }
  {
    // The greedy composition: its line count is what no candidate may exceed, and above ten lines it is kept.
    GLAYINLINE_FlowOptions rest = o;

    rest.start_byte = greedy_stop;
    rest.line_base = 1;
    rest.stop_compatible = NULL;
    rest.top = first_line_block_end(&greedy_first);
    r = glayinline_paragraph_layout_boxes(ordinary, &rest, &greedy_rest, error);
    if (r == GLAYINLINE_ERR_LIMIT) r = GLAYINLINE_OK, count = 0;
    if (r != GLAYINLINE_OK) {
      glayinline_layout_free(&greedy_first);
      return r;
    }
    greedy_lines = 1 + greedy_rest.line_count;
    best_score = first_line_score(&greedy_first, &greedy_rest);
    glayinline_layout_free(&greedy_rest);
  }
  if (greedy_lines > 10) count = 0;
  for (size_t i = count; i > 0; i--) {
    const size_t c = candidates[i - 1];
    GLAYINLINE_Layout head = {0}, tail = {0};
    GLAYINLINE_FlowOptions h = o, t = o;

    h.end_byte = c;
    r = glayinline_paragraph_layout_boxes(first, &h, &head, error);
    if (r == GLAYINLINE_ERR_LIMIT) { r = GLAYINLINE_OK; glayinline_layout_free(&head); break; }
    if (r != GLAYINLINE_OK) break;
    if (first_box_lines(&head) == head.line_count && head.lines[head.line_count - 1].end == c) {
      t.start_byte = c;
      t.line_base = 1;
      t.end_byte = 0;
      t.stop_compatible = NULL;
      t.top = first_line_block_end(&head);
      r = glayinline_paragraph_layout_boxes(ordinary, &t, &tail, error);
      if (r == GLAYINLINE_ERR_LIMIT) { r = GLAYINLINE_OK; glayinline_layout_free(&head); glayinline_layout_free(&tail); break; }
      if (r == GLAYINLINE_OK && 1 + tail.line_count <= greedy_lines) {
        const FirstLineScore score = first_line_score(&head, &tail);

        if (first_line_better(score, best_score)) {
          best_score = score;
          best = c;
        }
      }
    }
    glayinline_layout_free(&head);
    glayinline_layout_free(&tail);
    if (r != GLAYINLINE_OK) break;
  }
  glayinline_layout_free(&greedy_first);
  if (r != GLAYINLINE_OK) return r;
  *stop_byte = best;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_first_line_stop(const GLAYINLINE_Paragraph * first, const GLAYINLINE_Paragraph * ordinary,
    const GLAYINLINE_FlowOptions * boxes, size_t * stop_byte, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, first_line_stop_inner(first, ordinary, boxes, stop_byte, &found), &found);
}

static GLAYINLINE_Result paragraph_layout_flow_inner(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_LineConstraint * constraint, GLAYINLINE_Layout * out, GLAYINLINE_Error * error) {
  Bridge b;
  LI_LineConstraint c;
  LI_Layout engine;
  GLAYINLINE_Result r;

  if (!paragraph || !constraint || !constraint->band || !out) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a paragraph, a constraint with a band and an output are required");
  }
  memset(&b, 0, sizeof b);
  b.constraint = constraint;
  b.scale = paragraph->scale;
  if (constraint->band == glayinline_exclusions_band) {
    /* The built-in band, at this paragraph's scale, so the engine reads exactly what it would have. */
    if ((r = exclusions_in(paragraph->allocator, constraint->ctx, paragraph->scale, &b.exclusions)) != GLAYINLINE_OK) {
      return r == GLAYINLINE_ERR_OOM ? glayinline_error_set(error, r, 0, GFNT_GLYPH_NONE, "out of memory") : refuse(error, r);
    }
    b.built_in = true;
  }
  c.ctx = &b;
  c.band = bridge_band;
  memset(&engine, 0, sizeof engine);
  r = glayinline_engine_paragraph_layout_flow(paragraph->engine, &c, &engine, error);
  exclusions_free(paragraph->allocator, &b.exclusions);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  r = layout_out(paragraph, &engine, out, error);
  return r == GLAYINLINE_OK ? layout_made(paragraph, out, error) : r;
}

GLAYINLINE_Result glayinline_paragraph_layout_flow(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_LineConstraint * constraint, GLAYINLINE_Layout * out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, paragraph_layout_flow_inner(paragraph, constraint, out, &found), &found);
}

/**
 * The built-in band, asked directly: the exclusions at a scale of their own, a power of two that puts the
 * largest coordinate near the top of 26.6's range, and the answer back. Passed to
 * glayinline_paragraph_layout_flow(), it is not called here: the flow converts the exclusions at the
 * paragraph's scale and asks the engine.
 */
GLAYINLINE_Result glayinline_exclusions_band(void * ctx, double top, double height, GLAYINLINE_Band * out) {
  const GLAYINLINE_Exclusions * in = ctx;
  const GLAYINLINE_Allocator * a = glayinline_allocator_default();
  double big = magnitude(top) + magnitude(height);
  double scale;
  LI_Exclusions e;
  LI_Band band;
  GFNT_F26Dot6 t, h;
  GLAYINLINE_Result r;

  if (!in || !out || not_finite(top) || not_finite(height) || height < 0) {
    return GLAYINLINE_ERR_INVALID;
  }
  big = magnitude(in->start) + magnitude(in->width) > big ? magnitude(in->start) + magnitude(in->width) : big;
  for (size_t i = 0; in->items && i < in->count; i++) {
    const GLAYINLINE_Exclusion * x = &in->items[i];
    double m = magnitude(x->margin);

    if (x->shape == GLAYINLINE_EXCLUSION_RECTANGLE) {
      m += magnitude(x->geometry.rectangle.x) + magnitude(x->geometry.rectangle.y) + magnitude(x->geometry.rectangle.width)
          + magnitude(x->geometry.rectangle.height);
    }
    else if (x->shape == GLAYINLINE_EXCLUSION_CIRCLE) {
      m += magnitude(x->geometry.circle.center.x) + magnitude(x->geometry.circle.center.y) + magnitude(x->geometry.circle.radius);
    }
    else {
      for (size_t k = 0; x->geometry.polygon.points && k < x->geometry.polygon.count; k++) {
        double v = magnitude(x->geometry.polygon.points[k].x) + magnitude(x->geometry.polygon.points[k].y);

        m = v > m ? v : m;
      }
    }
    big = m > big ? m : big;
  }
  if (not_finite(big)) {
    return GLAYINLINE_ERR_INVALID;
  }
  scale = 64.0;
  if (big > 0) {
    scale = 1.0;
    while (big * scale * 2.0 <= API_LIMIT / 4) {
      scale *= 2.0;
    }
    while (big * scale > API_LIMIT / 4) {
      scale *= 0.5;
    }
  }
  if ((r = exclusions_in(a, in, scale, &e)) != GLAYINLINE_OK) {
    return r;
  }
  if ((r = to26(top, scale, true, &t)) == GLAYINLINE_OK && (r = to26(height, scale, false, &h)) == GLAYINLINE_OK
      && (r = glayinline_engine_exclusions_band(&e, t, h, &band)) == GLAYINLINE_OK) {
    out->start = from26(band.start, scale);
    out->width = from26(band.width, scale);
    out->next_top = band.next_top > t ? from26(band.next_top, scale) : top;
  }
  exclusions_free(a, &e);
  return r;
}

GLAYINLINE_Result glayinline_layout_text_fit(const GLAYINLINE_Paragraph * paragraph, const GLAYINLINE_Layout * layout,
    GLAYINLINE_TextFitMode mode, GLAYINLINE_TextFitScope scope, double limit, double * factors, size_t capacity,
    size_t * count) {
  const LI_Layout * e = engine_layout(paragraph, layout);

  if (!e) {
    return GLAYINLINE_ERR_INVALID;
  }
  return glayinline_engine_text_fit(paragraph->engine, e, (unsigned)mode, (unsigned)scope, limit, factors, capacity,
      count);
}

/** One cluster of a line, for `text-overflow`: a run of glyphs with one cluster value, or an inline object's run. */
static double least(double a, double b) { return b < a ? b : a; }
static double most(double a, double b) { return b > a ? b : a; }

typedef struct {
  size_t run, first, n, start, end;
  double lo, hi;  /* its extent along the line */
} OverflowCluster;

/** Call @p visit on each cluster of @p line's non-hanging runs; stops at the first false. */
static bool each_cluster(const GLAYINLINE_Line * line, GLAYINLINE_WritingMode mode,
    bool (*visit)(void *, const OverflowCluster *), void * ctx) {
  const bool vertical = mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  /* A line read upward has its pen at a glyph's far end. */
  const double way = mode == GLAYINLINE_WRITING_SIDEWAYS_LR ? -1 : 1;

  for (size_t r = 0; r < line->run_count; r++) {
    const GLAYINLINE_LineRun * run = &line->runs[r];
    OverflowCluster c;

    if (run->hanging) continue;
    c.run = r;
    if (run->glyph_count == 0) {
      c.first = c.n = 0;
      c.start = run->start;
      c.end = run->end;
      c.lo = run->pos;
      c.hi = run->pos + run->advance;
      if (!visit(ctx, &c)) return false;
      continue;
    }
    for (size_t g = 0; g < run->glyph_count;) {
      const uint32_t cluster = run->glyphs[g].cluster;
      size_t e = g;

      c.lo = INFINITY;
      c.hi = -INFINITY;
      for (; e < run->glyph_count && run->glyphs[e].cluster == cluster; e++) {
        const GLAYINLINE_PlacedGlyph * gl = &run->glyphs[e];
        const double pen = vertical ? gl->pen_y : gl->pen_x;
        const double a = least(pen, pen + way * gl->advance), b = most(pen, pen + way * gl->advance);

        c.lo = least(c.lo, a);
        c.hi = most(c.hi, b);
      }
      c.first = g;
      c.n = e - g;
      c.start = cluster;
      c.end = run->end;
      for (size_t k = 0; k < run->glyph_count; k++) {
        if (run->glyphs[k].cluster > cluster && run->glyphs[k].cluster < c.end) c.end = run->glyphs[k].cluster;
      }
      if (!visit(ctx, &c)) return false;
      g = e;
    }
  }
  return true;
}

typedef struct {
  const GLAYINLINE_Paragraph * paragraph;
  const GLAYINLINE_TextOverflowOptions * o;
  bool low_over, high_over;
  double slack;                /* what the grid leaves out of the line box's width, which its content may fill */
  size_t first_byte;           /* the character at the line's start edge, which is clipped rather than hidden */
  bool start_high;             /* the start edge is the high one */
  double first_lo, first_hi;   /* that character's extent as it is laid out */
  double low_keep, high_keep;  /* the extent of what stays visible */
  double low_hidden, high_hidden;
  GLAYINLINE_HiddenCluster * out;
  size_t capacity, count;
} OverflowScan;

/** @p cluster where it is seen to be, which the caller's extents say for some. */
static OverflowCluster overflow_seen(const OverflowScan * s, const OverflowCluster * cluster) {
  OverflowCluster c = *cluster;

  for (size_t i = 0; i < s->o->extent_count; i++) {
    if (s->o->extents[i].start == c.start) {
      c.lo = s->o->extents[i].low;
      c.hi = s->o->extents[i].high;
      break;
    }
  }
  return c;
}

static bool overflow_measure(void * ctx, const OverflowCluster * cluster) {
  OverflowScan * s = ctx;
  const OverflowCluster seen = overflow_seen(s, cluster), * c = &seen;

  if (glayinline_paragraph_space_removed(s->paragraph, cluster->start)) return true;
  s->low_over = s->low_over || c->lo < s->o->low - s->slack;
  s->high_over = s->high_over || c->hi > s->o->high + s->slack;
  /* (Of two at the edge the wider: the other is a control with no width.) */
  const double nearer = s->start_high ? cluster->hi - s->first_hi : s->first_lo - cluster->lo;
  if (s->first_byte == SIZE_MAX || nearer > 0 || (nearer == 0 && cluster->hi - cluster->lo > s->first_hi - s->first_lo)) {
    s->first_byte = cluster->start;
    s->first_lo = cluster->lo;
    s->first_hi = cluster->hi;
  }
  return true;
}

static bool overflow_hide(void * ctx, const OverflowCluster * cluster) {
  OverflowScan * s = ctx;
  const OverflowCluster seen = overflow_seen(s, cluster), * c = &seen;
  const bool by_low = s->low_over && s->o->low_mark && c->lo < s->o->low + s->o->low_advance - s->slack;
  const bool by_high = s->high_over && s->o->high_mark && c->hi > s->o->high - s->o->high_advance + s->slack;

  if (glayinline_paragraph_space_removed(s->paragraph, cluster->start)) return true;
  if ((by_low || by_high) && c->start != s->first_byte) {
    if (s->out && s->count < s->capacity) {
      GLAYINLINE_HiddenCluster * h = &s->out[s->count];

      h->run = c->run;
      h->first_glyph = c->first;
      h->glyph_count = c->n;
      h->start = c->start;
      h->end = c->end;
    }
    s->count++;
    if (by_low) s->low_hidden = most(s->low_hidden, c->hi);
    if (by_high) s->high_hidden = least(s->high_hidden, c->lo);
  }
  return true;
}

/* A kept cluster: the mark at each edge goes against the nearest one past what that edge hid (every kept one when it
 * hid nothing). Which side of the hidden part a cluster is on is where it begins from there: its far end is a sum of
 * advances, and can be the least bit over the next one's pen. */
static bool overflow_place(void * ctx, const OverflowCluster * cluster) {
  OverflowScan * s = ctx;
  const OverflowCluster seen = overflow_seen(s, cluster), * c = &seen;
  const bool by_low = s->low_over && s->o->low_mark && c->lo < s->o->low + s->o->low_advance - s->slack;
  const bool by_high = s->high_over && s->o->high_mark && c->hi > s->o->high - s->o->high_advance + s->slack;

  if (glayinline_paragraph_space_removed(s->paragraph, cluster->start)) return true;
  if ((by_low || by_high) && c->start != s->first_byte) return true;
  if (s->low_hidden == -INFINITY || c->hi > s->low_hidden) s->low_keep = least(s->low_keep, c->lo);
  if (s->high_hidden == INFINITY || c->lo < s->high_hidden) s->high_keep = most(s->high_keep, c->hi);
  return true;
}

GLAYINLINE_Result glayinline_layout_text_overflow(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t line, const GLAYINLINE_TextOverflowOptions * options,
    GLAYINLINE_TextOverflowEdge * low_edge, GLAYINLINE_TextOverflowEdge * high_edge, GLAYINLINE_HiddenCluster * hidden,
    size_t capacity, size_t * count) {
  OverflowScan s;

  if (!engine_layout(paragraph, layout) || !options || !count || line >= layout->line_count || not_finite(options->low)
      || not_finite(options->high) || options->high < options->low
      || (options->low_mark && (not_finite(options->low_advance) || options->low_advance < 0))
      || (options->high_mark && (not_finite(options->high_advance) || options->high_advance < 0))
      || (options->extent_count && !options->extents)) {
    return GLAYINLINE_ERR_INVALID;
  }
  for (size_t i = 0; i < options->extent_count; i++) {
    const GLAYINLINE_ClusterExtent * e = &options->extents[i];
    if (not_finite(e->low) || not_finite(e->high) || e->high < e->low) return GLAYINLINE_ERR_INVALID;
  }
  const GLAYINLINE_Line * l = &layout->lines[line];

  memset(&s, 0, sizeof s);
  s.o = options;
  s.paragraph = paragraph;
  s.first_byte = SIZE_MAX;
  s.start_high = l->rtl != (layout->writing_mode == GLAYINLINE_WRITING_SIDEWAYS_LR);
  s.low_keep = s.high_hidden = INFINITY;
  s.high_keep = s.low_hidden = -INFINITY;
  s.out = hidden;
  s.capacity = capacity;
  {
    /* The lines were broken against their room's exact width, which may be a fraction of a grid step over the box's: what
     * fitted there does not overflow here. */
    const LI_Line * e = &engine_layout(paragraph, layout)->lines[line];
    const int64_t tolerance = paragraph->engine->options.fit_tolerance;
    const double part = (glayinline_lay_f64(e->width_part)
        + glayinline_lay_f64(tolerance > LI_PART_SLIP ? tolerance : LI_PART_SLIP)) / glayinline_lay_f64(LI_PART_ONE);
    if (part > 0) s.slack = part / paragraph->scale;
  }
  each_cluster(l, layout->writing_mode, overflow_measure, &s);
  each_cluster(l, layout->writing_mode, overflow_hide, &s);
  each_cluster(l, layout->writing_mode, overflow_place, &s);
  if (low_edge) {
    low_edge->overflows = s.low_over;
    low_edge->marked = s.low_over && options->low_mark;
    /* Beside what is left; with nothing left, where the hidden content ended. */
    const double at = s.low_keep != INFINITY ? s.low_keep : s.low_hidden != -INFINITY ? s.low_hidden : options->low;
    low_edge->mark_pos = low_edge->marked ? at - options->low_advance : 0;
  }
  if (high_edge) {
    high_edge->overflows = s.high_over;
    high_edge->marked = s.high_over && options->high_mark;
    const double at = s.high_keep != -INFINITY ? s.high_keep : s.high_hidden != INFINITY ? s.high_hidden : options->high;
    high_edge->mark_pos = high_edge->marked ? at : 0;
  }
  *count = s.count;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_layout_block_ellipsis_cut(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t line, double mark_advance, size_t * byte) {
  const LI_Layout * e = engine_layout(paragraph, layout);
  GFNT_F26Dot6 mark;

  if (!e || !byte || line >= e->line_count || not_finite(mark_advance) || mark_advance < 0
      || to26(mark_advance, paragraph->scale, false, &mark) != GLAYINLINE_OK) {
    return GLAYINLINE_ERR_INVALID;
  }
  const LI_Paragraph * p = paragraph->engine;
  const LI_Line * l = &e->lines[line];
  const bool vertical = e->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  size_t start = 0, end;

  while (start < p->unit_count && p->cp_byte[p->units[start].cp_start] < l->start) start++;
  for (end = start; end < p->unit_count && p->cp_byte[p->units[end].cp_start] < l->end; end++) {}
  const int64_t room = vertical ? l->box.height : l->box.width;
  const size_t cut = glayinline_lay_ellipsis_cut(p, start, end, l->tab_origin, (LI_Room){(GFNT_F26Dot6)room, l->width_part}, (LI_Length){mark, 0});
  *byte = cut < p->unit_count ? p->cp_byte[p->units[cut].cp_start] : p->cp_byte[p->length];
  return GLAYINLINE_OK;
}
