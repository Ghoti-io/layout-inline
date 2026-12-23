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
#include <string.h>
#include "layout_internal.h"

static GLAYINLINE_Result cap_ratio(const GLAYINLINE_TextStyle * style, const char * what, double * out,
    GLAYINLINE_Error * error) {
  const GFNT_Variation * variation;
  const GFNT_Face * face = glayinline_lay_first_font(style, &variation);
  double ratio = 0;
  bool found;
  GLAYINLINE_Result r;

  if (!face) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, what);
  }
  if ((r = glayinline_lay_face_height_ratio(glayinline_allocator_default(), face, variation, false, 0, &ratio, &found, error))
      != GLAYINLINE_OK) {
    return r;
  }
  *out = ratio;
  return GLAYINLINE_OK;
}

/** A metric of @p units font units per em, on @p step's grid at @p size (glayinline_metric_on_grid()); exact at size 0. */
static double metric_ratio(int32_t units, uint16_t upem, double size, double step) {
  return size > 0 && step > 0 ? glayinline_metric_on_grid((double)units * size / upem, step) / size : (double)units / upem;
}

/** The central baseline per em that an @p ascent and @p descent per em stand in for: halfway, on the step at or below. */
static double halfway_ratio(double ascent, double descent, double size, double step) {
  const double half = (ascent - descent) / 2;
  return size > 0 && step > 0 ? glayinline_lay_metric_below(half * size, step) / size : half;
}

/**
 * Where a style's alignment points for @p align lie, per em: the over point's height above the origin of the glyphs and
 * the under point's depth below it. `alphabetic` is the cap height and the baseline; `ideographic` the ideographic character
 * face's edges (BASE `icft` and `icfb`; the ascent and descent where the face has none, as CSS Inline 3's Appendix A allows);
 * `hanging` the BASE `hang` baseline (the .6em that the Appendix suggests without one) and the baseline; `leading` the
 * ascent and descent, which the caller adds a body's half-leading to. The ascent and descent are on the style's
 * `metrics_step` at size @p size, or exact where that is 0 (a letter's, whose size is what they are wanted for).
 */
static GLAYINLINE_Result align_ratios(const GLAYINLINE_TextStyle * style, GLAYINLINE_InitialLetterAlign align, double size, double * over,
    double * under, GLAYINLINE_Error * error) {
  const GFNT_Variation * variation;
  const GFNT_Face * face = glayinline_lay_first_font(style, &variation);
  GFNT_LineMetrics metrics;
  GFNT_Error font_error;
  GFNT_Result got;
  LI_FaceBaselines table;
  uint16_t upem = 0;
  double coordinate;
  int32_t value;

  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(face, &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  if ((got = gfnt_face_line_metrics(face, style->line_metrics, variation, &metrics, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's line metrics");
  }
  glayinline_lay_face_baselines(face, variation, 0, upem, &table);
  if (align == GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC) {
    *under = -(double)table.alphabetic / upem;
    return cap_ratio(style, "a style has no face", over, error);
  }
  *over = metric_ratio(metrics.ascent, upem, size, style->metrics_step);
  *under = metric_ratio(-metrics.descent, upem, size, style->metrics_step);
  if (align == GLAYINLINE_INITIAL_LETTER_ALIGN_IDEOGRAPHIC) {
    if (glayinline_lay_ideographic_baseline(face, variation, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, true, &coordinate)) {
      *over = coordinate / upem;
    }
    if (glayinline_lay_ideographic_baseline(face, variation, GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK, false, &coordinate)) {
      *under = -coordinate / upem;
    }
  }
  else if (align == GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING) {
    static const char scripts[][5] = {"deva", "beng", "guru", "gujr", "orya", "taml", "telu", "knda", "mlym", "sinh", "tibt"};

    *over = (double)table.alphabetic / upem + 0.6;
    *under = -(double)table.alphabetic / upem;
    for (size_t i = 0; i < sizeof scripts / sizeof scripts[0]; i++) {
      if (gfnt_face_baseline(face, GFNT_TAG('h', 'a', 'n', 'g'), 0,
              GFNT_TAG(scripts[i][0], scripts[i][1], scripts[i][2], scripts[i][3]), variation, 0, &value)) {
        *over = (double)value / upem;
        break;
      }
    }
  }
  return GLAYINLINE_OK;
}

/** The size a style's first face is set at, over the style's: `font-size-adjust` and the face's own `size-adjust`. Zero is a size: a
 * body's text may have none, and the letter beside it is as tall as the lines are. */
static GLAYINLINE_Result first_face_factor(const GLAYINLINE_TextStyle * style, double * out, GLAYINLINE_Error * error) {
  const GFNT_Variation * variation;
  const GFNT_Face * face = glayinline_lay_first_font(style, &variation);
  const GLAYINLINE_SizeAdjust * adjust = &style->size_adjust;
  GLAYINLINE_Result r;

  if ((unsigned)adjust->metric > GLAYINLINE_SIZE_ADJUST_IC_HEIGHT || (adjust->metric != GLAYINLINE_SIZE_ADJUST_NONE
      && !adjust->from_font && !(__builtin_isfinite(adjust->value) && adjust->value >= 0))) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "size_adjust has no such metric, or a value that is negative or not a number");
  }
  if ((r = glayinline_lay_size_adjust_factor(glayinline_allocator_default(), adjust->metric, adjust->from_font, adjust->value,
          face, variation, face, variation, 0, out, error)) != GLAYINLINE_OK) {
    return r;
  }
  if (!(*out >= 0) || !__builtin_isfinite(*out * (style->size > 0 ? style->size : 1))) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a face of an initial letter or its body has a size out of range after font-size-adjust and size-adjust");
  }
  return GLAYINLINE_OK;
}

/** Check the body's side of an alignment: the align, the pitch, the first baseline, the size, the lines and a face. */
static GLAYINLINE_Result body_args_valid(const GLAYINLINE_TextStyle * body, GLAYINLINE_InitialLetterAlign align, double pitch,
    double first_baseline, double lines, GLAYINLINE_Error * error) {
  if ((unsigned)align > GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "an initial letter's alignment is not known");
  }
  if (!__builtin_isfinite(pitch) || !(pitch > 0) || !__builtin_isfinite(first_baseline) || first_baseline < 0 || !__builtin_isfinite(body->size)
      || !(body->size >= 0) || !(lines >= 1) || !__builtin_isfinite(lines)) {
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

  if ((r = align_ratios(body, align, body->size, &body_over, &body_under, error)) != GLAYINLINE_OK) {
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

/**
 * How a frame lies: whether the line-over side of a line is toward the block-start edge (all but vertical-lr, whose lines
 * stack from the left with their over side on the right), and each paragraph's dominant baseline with `auto` resolved
 * (css-inline-3 4.1) and whether `middle` is central there. A null frame is horizontal text on alphabetic baselines.
 */
typedef struct {
  bool over_first;
  bool upright;
  GLAYINLINE_DominantBaseline body, letter;
} Frame;

static GLAYINLINE_Result frame_in(const GLAYINLINE_InitialLetterFrame * in, Frame * out, GLAYINLINE_Error * error) {
  memset(out, 0, sizeof *out);
  out->over_first = true;
  out->body = out->letter = GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
  if (!in) return GLAYINLINE_OK;
  if ((unsigned)in->writing_mode > GLAYINLINE_WRITING_SIDEWAYS_LR
      || (unsigned)in->text_orientation > GLAYINLINE_ORIENT_MIXED_PANGO
      || (unsigned)in->body_baseline > GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM
      || (unsigned)in->letter_baseline > GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's frame has a writing mode, orientation or baseline that is not known");
  }
  const bool column = in->writing_mode == GLAYINLINE_WRITING_VERTICAL_RL || in->writing_mode == GLAYINLINE_WRITING_VERTICAL_LR;
  const bool central = column && in->text_orientation != GLAYINLINE_ORIENT_SIDEWAYS;
  const GLAYINLINE_DominantBaseline automatic = central ? GLAYINLINE_DOMINANT_BASELINE_CENTRAL : GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
  out->over_first = in->writing_mode != GLAYINLINE_WRITING_VERTICAL_LR;
  out->upright = column && in->text_orientation == GLAYINLINE_ORIENT_UPRIGHT;
  out->body = in->body_baseline ? in->body_baseline : automatic;
  out->letter = in->letter_baseline ? in->letter_baseline : automatic;
  return GLAYINLINE_OK;
}

/**
 * How far a style's first face's baseline @p kind is above the origin of its glyphs, per em (css-inline-3 Appendix A.2), its
 * ascent and descent at @p size as align_ratios() has them.
 */
static GLAYINLINE_Result baseline_ratio(const GLAYINLINE_TextStyle * style, GLAYINLINE_DominantBaseline kind, bool upright,
    double size, double * out, GLAYINLINE_Error * error) {
  const GFNT_Variation * variation;
  const GFNT_Face * face = glayinline_lay_first_font(style, &variation);
  GFNT_LineMetrics metrics;
  GFNT_Error font_error;
  GFNT_Result got;
  GLAYINLINE_Result r;
  uint16_t upem = 0;
  double ascent, descent, ex;
  bool found;
  LI_FaceBaselines table;

  *out = 0;
  gfnt_error_clear(&font_error);
  if ((got = gfnt_face_units_per_em(face, &upem, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's units per em");
  }
  if (!upem) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "a face has no units per em");
  }
  if ((got = gfnt_face_line_metrics(face, style->line_metrics, variation, &metrics, &font_error)) != GFNT_OK) {
    return glayinline_lay_error_font(error, got, &font_error, 0, "could not read a face's line metrics");
  }
  ascent = metric_ratio(metrics.ascent, upem, size, style->metrics_step);
  descent = metric_ratio(-metrics.descent, upem, size, style->metrics_step);
  glayinline_lay_face_baselines(face, variation, 0, upem, &table);
  switch (kind) {
    case GLAYINLINE_DOMINANT_BASELINE_TEXT_TOP: *out = ascent; break;
    case GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM: *out = -descent; break;
    case GLAYINLINE_DOMINANT_BASELINE_CENTRAL:
      *out = table.have_central ? (double)table.central / upem
          : halfway_ratio(ascent, descent, size, style->metrics_step);
      break;
    case GLAYINLINE_DOMINANT_BASELINE_IDEOGRAPHIC:
      *out = table.have_ideographic ? (double)table.ideographic / upem : -descent;
      break;
    case GLAYINLINE_DOMINANT_BASELINE_HANGING: *out = table.have_hanging ? (double)table.hanging / upem : (double)table.alphabetic / upem + 0.6; break;
    case GLAYINLINE_DOMINANT_BASELINE_MIDDLE:
    case GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL:
      if (kind == GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL && table.have_math) {
        *out = (double)table.math / upem;
        break;
      }
      if (kind == GLAYINLINE_DOMINANT_BASELINE_MIDDLE && upright) {
        *out = table.have_central ? (double)table.central / upem
          : halfway_ratio(ascent, descent, size, style->metrics_step);
        break;
      }
      if ((r = glayinline_lay_face_height_ratio(glayinline_allocator_default(), face, variation, true, 0, &ex, &found, error))
          != GLAYINLINE_OK) return r;
      *out = ex / 2;
      break;
    default: *out = (double)table.alphabetic / upem; break;
  }
  return GLAYINLINE_OK;
}

/**
 * The body's points measured from its dominant baseline toward the block-start edge (@p start) and the block-end edge
 * (@p end), in pixels: its over and under points, the other way round where the over side is the block-end one.
 */
static GLAYINLINE_Result body_sides(const Frame * frame, const GLAYINLINE_TextStyle * body, GLAYINLINE_InitialLetterAlign align,
    double pitch, double * start, double * end, GLAYINLINE_Error * error) {
  GLAYINLINE_TextStyle set = *body;   /* at the size its first face is set at */
  double over, under, lift, factor;
  GLAYINLINE_Result r;

  if ((r = first_face_factor(body, &factor, error)) != GLAYINLINE_OK) {
    return r;
  }
  set.size *= factor;
  body = &set;
  if ((r = body_points(body, align, pitch, &over, &under, error)) != GLAYINLINE_OK
      || (r = baseline_ratio(body, frame->body, frame->upright, body->size, &lift, error)) != GLAYINLINE_OK) {
    return r;
  }
  over -= lift * body->size;
  under += lift * body->size;
  *start = frame->over_first ? over : under;
  *end = frame->over_first ? under : over;
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result initial_letter_alignment_points_inner(const GLAYINLINE_InitialLetterFrame * in,
    const GLAYINLINE_TextStyle * body, GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline,
    double lines, double * over, double * under, GLAYINLINE_Error * error) {
  double start, end;
  Frame frame;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!body || !over || !under) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = frame_in(in, &frame, error)) != GLAYINLINE_OK
      || (r = body_args_valid(body, align, pitch, first_baseline, lines, error)) != GLAYINLINE_OK
      || (r = body_sides(&frame, body, align, pitch, &start, &end, error)) != GLAYINLINE_OK) {
    return r;
  }
  const double top = first_baseline - start, bottom = first_baseline + (double)(lines - 1) * pitch + end;
  if (!__builtin_isfinite(top) || !__builtin_isfinite(bottom)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "an initial letter's place is out of range");
  }
  *over = top;
  *under = bottom;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_initial_letter_alignment_points_framed(const GLAYINLINE_InitialLetterFrame * frame,
    const GLAYINLINE_TextStyle * body, GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline,
    double lines, double * over, double * under, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, initial_letter_alignment_points_inner(frame, body, align, pitch, first_baseline,
      lines, over, under, &found), &found);
}

GLAYINLINE_Result glayinline_initial_letter_alignment_points(const GLAYINLINE_TextStyle * body,
    GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline, double lines, double * over, double * under,
    GLAYINLINE_Error * error) {
  return glayinline_initial_letter_alignment_points_framed(NULL, body, align, pitch, first_baseline, lines, over, under,
      error);
}

/**
 * A letter's points from its dominant baseline toward the block-start edge (@p start) and the block-end edge (@p end), per em:
 * as body_sides() has a body's, with the ascent and descent those of text at @p size (exact where it is 0).
 */
static GLAYINLINE_Result letter_sides(const Frame * frame, const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align,
    double size, double * start, double * end, GLAYINLINE_Error * error) {
  double over, under, lift;
  GLAYINLINE_Result r;

  if ((r = align_ratios(letter, align, size, &over, &under, error)) != GLAYINLINE_OK
      || (r = baseline_ratio(letter, frame->letter, frame->upright, size, &lift, error)) != GLAYINLINE_OK) {
    return r;
  }
  *start = frame->over_first ? over - lift : under + lift;
  *end = frame->over_first ? under + lift : over - lift;
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result initial_letter_box_aligned_inner(const GLAYINLINE_InitialLetterFrame * in,
    const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align,
    double pitch, double first_baseline, double lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error) {
  double body_start, body_end, letter_start, letter_end, size, factor;
  Frame frame;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if (!body || !letter || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if ((r = frame_in(in, &frame, error)) != GLAYINLINE_OK
      || (r = body_args_valid(body, align, pitch, first_baseline, lines, error)) != GLAYINLINE_OK) {
    return r;
  }
  if (!sink) {
    if (lines >= (double)SIZE_MAX) {
      return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "an initial letter's sink is too large");
    }
    sink = (size_t)lines;   // css-inline-3: a sink left out is the size rounded down
  }
  if (!body->faces || !body->face_count || !body->faces[0] || !letter->faces || !letter->face_count || !letter->faces[0]) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE, "an initial letter's style has no face");
  }
  if ((r = body_sides(&frame, body, align, pitch, &body_start, &body_end, error)) != GLAYINLINE_OK
      || (r = first_face_factor(letter, &factor, error)) != GLAYINLINE_OK
      || (r = letter_sides(&frame, letter, align, 0, &letter_start, &letter_end, error)) != GLAYINLINE_OK) {
    return r;
  }
  if (!(factor > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's face has no size after font-size-adjust and size-adjust");
  }
  if (!(letter_start + letter_end > 0)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's face has no height between its alignment points");
  }
  size = ((double)(lines - 1) * pitch + body_start + body_end) / (letter_start + letter_end);
  /* `size` is the one the face is set at; the style's, which the caller sets, is that without the factor. */
  if (!__builtin_isfinite(size / factor) || !(size / factor >= 0)) {
    return glayinline_error_set(error, __builtin_isinf(size / factor) ? GLAYINLINE_ERR_LIMIT : GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "an initial letter's size is out of range");
  }
  /* The size is what its exact metrics span; it is placed by those it is set with at that size. */
  if (letter->metrics_step > 0
      && (r = letter_sides(&frame, letter, align, size, &letter_start, &letter_end, error)) != GLAYINLINE_OK) {
    return r;
  }
  GLAYINLINE_InitialLetterBox box = *out;
  box.size = size / factor;
  if ((double)sink <= lines) {
    /* Its under point meets the body's on line `sink` (css-inline-3 7.4.1): its block-end side, which is the over side
     * where that faces the block end. */
    box.baseline = first_baseline + (double)(sink - 1) * pitch + body_end - letter_end * size;
  }
  else {
    /* Sunk further than it is tall: its over point meets the first line's (its block-start side). */
    box.baseline = first_baseline - body_start + letter_start * size;
  }
  box.extent = (double)sink * pitch;
  if (!__builtin_isfinite(box.baseline) || !__builtin_isfinite(box.extent)) {
    return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE, "an initial letter's place is out of range");
  }
  *out = box;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_initial_letter_box_framed(const GLAYINLINE_InitialLetterFrame * frame,
    const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align,
    double pitch, double first_baseline, double lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, initial_letter_box_aligned_inner(frame, body, letter, align, pitch, first_baseline,
      lines, sink, out, &found), &found);
}

GLAYINLINE_Result glayinline_initial_letter_box_aligned(const GLAYINLINE_TextStyle * body,
    const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline,
    double lines, size_t sink, GLAYINLINE_InitialLetterBox * out, GLAYINLINE_Error * error) {
  return glayinline_initial_letter_box_framed(NULL, body, letter, align, pitch, first_baseline, lines, sink, out, error);
}

static GLAYINLINE_Result initial_letter_box_inner(const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter,
    double pitch, double first_baseline, double lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error) {
  return glayinline_initial_letter_box_aligned(body, letter, GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC, pitch,
      first_baseline, lines, sink, out, error);
}

GLAYINLINE_Result glayinline_initial_letter_box(const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter,
    double pitch, double first_baseline, double lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, initial_letter_box_inner(body, letter, pitch, first_baseline, lines, sink, out, &found), &found);
}
