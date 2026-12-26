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
 * Measuring a line: its metrics, inline boxes and the strings shaped for hyphens and ellipses.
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
#include <ghoti.io/unicode/utf.h>
#include <stdlib.h>
#include <string.h>
#include "kashida.h"
#include "layout_internal.h"

/** Shape a short string in a span's style and first face. */
GLAYINLINE_Result glayinline_lay_shape_string(const LI_Paragraph * p, size_t span,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force,
    GLAYINLINE_Error * error) {
  return glayinline_lay_shape_string_dir(p, span, text, text_count, glyphs, count, total, run, force, -1,
      ELL_GLYPHS, error);
}

/** As glayinline_lay_shape_string(), in a given direction: @p rtl 1 or 0, or -1 for the paragraph's own. */
GLAYINLINE_Result glayinline_lay_shape_string_dir(const LI_Paragraph * p, size_t span,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force, int rtl,
    size_t cap, GLAYINLINE_Error * error) {
  return glayinline_lay_shape_string_face(p, span, 0, 0, text, text_count, glyphs, count, total, run, force, rtl, cap,
      error);
}

/**
 * As glayinline_lay_shape_string_dir(), with the span's face number @p face in place of the first, and the OpenType
 * feature @p feature, unless it is 0, on in place of the span's own.
 */
GLAYINLINE_Result glayinline_lay_shape_string_face(const LI_Paragraph * p, size_t span, size_t face, GFNT_Tag feature,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force, int rtl,
    size_t cap, GLAYINLINE_Error * error) {
  const LI_TextStyle * style = &p->styles[span];
  GFNT_ShapeOptions so;
  GFNT_FaceRuns fr;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  uint16_t upem = 0;
  GFNT_F16Dot16 scale;
  uint8_t orient = GLAYINLINE_ORIENT_RUN_HORIZONTAL;
  bool upright;

  memset(&so, 0, sizeof so);
  memset(&fr, 0, sizeof fr);
  glayinline_lay_shape_options(p, style, &so);
  if (face) {
    // One face of the list, at its own location.
    so.face_variations = NULL;
    so.variation = glayinline_lay_face_variation(style, face);
  }
  const GFNT_ShapeFeature one = {feature, 1, 0, text_count};
  if (feature) {
    so.features = &one;
    so.feature_count = 1;
    so.face_features = NULL;
    so.face_feature_counts = NULL;
  }
  if (text_count) {
    if (force >= 0) {
      orient = (uint8_t)force;
    }
    else if ((r = glayinline_lay_string_orientation(p, span, text[0], 0, &orient, error)) != GLAYINLINE_OK) {
      return r;
    }
  }
  upright = text_count && orient == GLAYINLINE_ORIENT_RUN_UPRIGHT;
  so.direction = upright ? GFNT_DIRECTION_TTB
                         : (rtl >= 0 ? rtl : (p->para_level & 1)) ? GFNT_DIRECTION_RTL
                                                                  : GFNT_DIRECTION_LTR;
  *count = 0;
  *total = 0;
  {
    GFNT_Error font_error;
    GFNT_Result fr_result;

    gfnt_error_clear(&font_error);
    fr_result = gfnt_faces_shape(style->faces + face, 1, text, text_count, &so, p->allocator, &fr,
        &font_error);
    if (fr_result != GFNT_OK) {
      return glayinline_lay_error_font(error, fr_result, &font_error, 0,
          "could not shape a span's text to measure it");
    }
  }
  memset(run, 0, sizeof *run);
  run->face = style->faces[face];
  run->face_index = face;
  run->span = span;
  run->box = p->span_box ? p->span_box[span] : 0;
  run->level = p->para_level;
  run->orient = orient;
  if ((r = glayinline_lay_face_size(p, style, face, run->face, 0, &run->size, &run->exact_size, error)) != GLAYINLINE_OK
      || (r = glayinline_lay_scale_metrics(p->allocator, run->face, style, run, &upem, 0, error)) != GLAYINLINE_OK) {
    gfnt_face_runs_free(&fr);
    return r;
  }
  if (!glayinline_lay_set_inline_metrics(p, run, style)) {
    gfnt_face_runs_free(&fr);
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a span has invalid computed line metrics");
  }
  if ((r = glayinline_lay_take_first_bounds(p, run, style, 0, error)) != GLAYINLINE_OK) {
    gfnt_face_runs_free(&fr);
    return r;
  }
  int64_t scale_wide = ((int64_t)run->size * 1024 + upem / 2) / upem;
  if (scale_wide > INT32_MAX) {
    gfnt_face_runs_free(&fr);
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "span size exceeds the supported metric range");
  }
  scale = (GFNT_F16Dot16)scale_wide;
  /* One face is shaped, so one run comes back; its synthetic scales are the string's. */
  if (fr.count) {
    run->small_caps_scale = fr.runs[0].run.small_caps_scale;
    run->position_scale = fr.runs[0].run.position_scale;
  }
  for (size_t k = 0; k < fr.count; k++) {
    for (size_t g = 0; g < fr.runs[k].run.count && *count < cap; g++) {
      const GFNT_ShapedGlyph * sg = &fr.runs[k].run.glyphs[g];
      PGlyph * pg = &glyphs[(*count)++];

      if (r == GLAYINLINE_OK) {
        r = glayinline_lay_take_glyph(pg, sg, run, style, upem, scale, upright, p->allocator);
      }
      else {
        memset(pg, 0, sizeof *pg);
        pg->glyph = sg->glyph;
        pg->cluster = (uint32_t)sg->cluster;
      }
    }
  }
  glayinline_lay_spread_parts(glyphs, *count);
  for (size_t g = 0; g < *count; g++) *total += glyphs[g].advance;
  gfnt_face_runs_free(&fr);
  return r;
}

/** An ink box in line coordinates, or nothing. */
typedef struct {
  bool set;
  GFNT_F26Dot6 l, t, r, b;
} InkBox;

/** @p run's face's baseline @p kind (resolved) above the origin of its glyphs; `middle` as the run's own resolved. */
static double baseline_of(const PRun * run, uint8_t kind) {
  switch ((GLAYINLINE_DominantBaseline)kind) {
    case GLAYINLINE_DOMINANT_BASELINE_TEXT_TOP: return run->ascent;
    case GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM: return -(int64_t)run->descent;
    case GLAYINLINE_DOMINANT_BASELINE_CENTRAL: return run->central;
    case GLAYINLINE_DOMINANT_BASELINE_MIDDLE: return run->middle_central ? run->central : run->x_height / 2;
    case GLAYINLINE_DOMINANT_BASELINE_IDEOGRAPHIC: return run->ideographic;
    case GLAYINLINE_DOMINANT_BASELINE_HANGING: return run->hanging;
    case GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL: return run->math;
    default: return run->alphabetic;
  }
}

/** The baseline an alignment names. */
static uint8_t named_kind(GLAYINLINE_Alignment alignment) {
  switch (alignment) {
    case GLAYINLINE_ALIGNMENT_IDEOGRAPHIC: return GLAYINLINE_DOMINANT_BASELINE_IDEOGRAPHIC;
    case GLAYINLINE_ALIGNMENT_CENTRAL: return GLAYINLINE_DOMINANT_BASELINE_CENTRAL;
    case GLAYINLINE_ALIGNMENT_MATHEMATICAL: return GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL;
    case GLAYINLINE_ALIGNMENT_HANGING: return GLAYINLINE_DOMINANT_BASELINE_HANGING;
    default: return GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
  }
}

/** An inline object's baseline @p kind above its origin, as css-inline-3 Appendix A.3 synthesizes an atomic inline's. */
static double object_baseline(const PRun * run, uint8_t kind) {
  switch ((GLAYINLINE_DominantBaseline)kind) {
    case GLAYINLINE_DOMINANT_BASELINE_CENTRAL:
    case GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL: return (run->exact_ascent - run->exact_descent) / 2;
    case GLAYINLINE_DOMINANT_BASELINE_HANGING: return run->exact_ascent;
    default: return -run->exact_descent;
  }
}

GLAYINLINE_DominantBaseline glayinline_lay_resolve_baseline(const LI_Paragraph * p, GLAYINLINE_DominantBaseline kind) {
  if (kind != GLAYINLINE_DOMINANT_BASELINE_AUTO) return kind;
  return glayinline_lay_central(p) ? GLAYINLINE_DOMINANT_BASELINE_CENTRAL : GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
}

GLAYINLINE_DominantBaseline glayinline_lay_style_baseline(const LI_Paragraph * p, const LI_TextStyle * style) {
  if (style->dominant_baseline != GLAYINLINE_DOMINANT_BASELINE_AUTO || !p->vertical
      || p->mode == GLAYINLINE_WRITING_SIDEWAYS_RL || p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR) {
    return glayinline_lay_resolve_baseline(p, style->dominant_baseline);
  }
  /* `auto` follows the element's own text-orientation (css-inline-3 4.1): a sideways span in a column of mixed text is
   * aligned by its alphabetic baseline, and a mixed or upright one in a sideways column by its central one. */
  switch (style->text_orientation) {
    case GLAYINLINE_SPAN_ORIENT_SIDEWAYS: return GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC;
    case GLAYINLINE_SPAN_ORIENT_PARAGRAPH: return glayinline_lay_resolve_baseline(p, GLAYINLINE_DOMINANT_BASELINE_AUTO);
    default: return GLAYINLINE_DOMINANT_BASELINE_CENTRAL;
  }
}

double glayinline_lay_baseline_height(const LI_Paragraph * p, const PRun * run, GLAYINLINE_DominantBaseline kind) {
  return baseline_of(run, (uint8_t)glayinline_lay_resolve_baseline(p, kind));
}

double glayinline_lay_own_shift(const PRun * run, const PRun * parent) {
  double shift = 0;

  switch (run->alignment) {
    case GLAYINLINE_ALIGNMENT_BASELINE:
      /* Its baseline of the parent's kind on the parent's (css-inline-3 4: corresponding baselines are matched); its
       * own metrics are measured from its dominant one. An object's are measured from its parent's already. */
      if (!glayinline_lay_atomic(run)) shift = run->base - (run->kind == parent->kind ? run->base : baseline_of(run, parent->kind));
      break;
    /* The top or bottom of the parent's content area (CSS 2 10.8.1), from its dominant baseline: its font's ascent and
     * descent, not its inline box, which its line-height's half-leading widens. */
    case GLAYINLINE_ALIGNMENT_TEXT_TOP: shift = (parent->exact_ascent - parent->base) - run->inline_ascent; break;
    case GLAYINLINE_ALIGNMENT_TEXT_BOTTOM: shift = run->inline_descent - (parent->exact_descent + parent->base); break;
    case GLAYINLINE_ALIGNMENT_MIDDLE:
      shift = (parent->middle - run->inline_ascent + run->inline_descent) / 2;
      break;
    case GLAYINLINE_ALIGNMENT_ALPHABETIC:
    case GLAYINLINE_ALIGNMENT_IDEOGRAPHIC:
    case GLAYINLINE_ALIGNMENT_CENTRAL:
    case GLAYINLINE_ALIGNMENT_MATHEMATICAL:
    case GLAYINLINE_ALIGNMENT_HANGING: {
      /* The run's baseline of that kind on the parent's, each measured from its own origin (css-inline-3 4.2). */
      const uint8_t kind = named_kind(run->alignment);
      const double own = run->object ? object_baseline(run, kind) : baseline_of(run, kind) - run->base;
      shift = (baseline_of(parent, kind) - parent->base) - own;
      break;
    }
    default: break;
  }
  return shift + run->shift;
}

/** What a side holds of nothing: under any extent there can be. */
#define NO_EXTENT (-0x1p62)

static bool line_relative(const PRun * run) {
  return run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_TOP
      || run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_BOTTOM
      || run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_CENTER;
}

/** Whether what a run or a box of anchor @p anchor moves with is centred on the line: it is placed after what is not. */
static bool anchor_centered(const LI_Paragraph * p, size_t anchor) {
  return anchor && p->boxes[anchor - 1].metrics.baseline_shift == GLAYINLINE_BASELINE_SHIFT_CENTER;
}

static bool run_centered(const LI_Paragraph * p, const PRun * run) {
  return run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_CENTER
      || (run->box && anchor_centered(p, p->boxes[run->box - 1].anchor));
}

/** How far up what spans @p top above and @p bottom below a baseline goes to sit in the middle of a line. */
static double centering_shift(double line_top, double line_bottom, double top, double bottom) {
  return ((line_top - line_bottom) - (top - bottom)) / 2;
}

/**
 * Whether a line's over side, which its ascent measures, is the side its glyphs' feet point to: sideways-lr, whose
 * lines are laid out turned half a turn, with their ascent on the right, the side away from the glyphs' tops. What is
 * measured over and under the baselines (the tops and the feet) is then the line's descent and ascent.
 */
static bool feet_over(const LI_Paragraph * p) {
  return p->vertical && p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR;
}

/** Whether the base of @p annotation is measured by its content area held to its em box (em_excess()). */
static bool em_base(const LI_Paragraph * p, const PAnnotation * annotation) {
  return p->options.ruby_em_leading && (annotation->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY
      || annotation->descriptor.kind == GLAYINLINE_ANNOTATION_EMPHASIS);
}

/**
 * What is added to the ascent and descent of @p m, together, to hold its content area to its em box
 * (GLAYINLINE_ParagraphOptions::ruby_em_leading): less than zero where the two add up to more than the font size, and zero
 * where they do not, as `line-height` gives a ruby no leading. An atomic inline is its margin box, with none to take.
 */
static double em_excess(const PRun * m) {
  const double leading = glayinline_lay_atomic(m) ? 0 : (double)m->size - m->exact_ascent - m->exact_descent;
  return leading < 0 ? leading : 0;
}

/** The part of @p leading (em_excess()) on the side of the tops: on the caller's grid as a line's half-leading is, or half. */
static double em_excess_over(const LI_Paragraph * p, double leading) {
  return p->metrics_step > 0 ? glayinline_lay_half_leading(p, leading) : leading / 2;
}

/** Take @p over and @p under, measured toward the tops and the feet, into the line's ascent and descent. */
static void take_extents(const LI_Paragraph * p, double over, double under, double * ascent, double * descent) {
  *ascent = feet_over(p) ? under : over;
  *descent = feet_over(p) ? over : under;
}

bool glayinline_lay_run_anchored(const LI_Paragraph * p, const PRun * run) {
  return line_relative(run) || (run->box && p->boxes[run->box - 1].anchor);
}

/** A run's baseline above that of its box's anchor, or the paragraph's. Text in a box sits on the box's baseline. */
static double run_offset(const LI_Paragraph * p, const PRun * run) {
  if (!run->box) return p->root_offset + glayinline_lay_own_shift(run, &p->fallback_metrics);

  const PBox * box = &p->boxes[run->box - 1];
  /* Text puts its baseline of the box's kind on the box's; its metrics are measured from its own dominant one. */
  return box->offset + (glayinline_lay_atomic(run) ? glayinline_lay_own_shift(run, &box->metrics)
      : run->kind == box->metrics.kind ? 0 : run->base - baseline_of(run, box->metrics.kind));
}

void glayinline_lay_line_empties(const LI_Paragraph * p, size_t lo, size_t hi, size_t * first, size_t * end) {
  const size_t n = p->unit_count;

  if (!p->empty_count) {
    *first = *end = 0;
    return;
  }
  *first = lo < n ? p->units[lo].rare->empty_lo : p->trail_empty_lo;
  /* The unit-less last line has those that stand beside no unit; any other line stops before them. */
  *end = lo >= n ? p->empty_count : hi < n ? p->units[hi].rare->empty_lo : p->trail_empty_lo;
  /* Where boxes go on from one line to the next, so do the empty boxes at their end. */
  const BoxGoing * from = glayinline_lay_going(p, lo), * to = glayinline_lay_going(p, hi);
  if (from) *first = from->empty_lo;
  if (to && hi > lo) *end = to->empty_lo;
}

/** Whether unit @p j is collapsible white space that CSS Text 3 section 4.1.2 removes where it begins or ends a line. */
static bool removable_space(const LI_Paragraph * p, size_t j) {
  const Unit * unit = &p->units[j];
  const PRun * run = &p->runs[unit->run];
  const GLAYINLINE_WhiteSpaceCollapse collapse = glayinline_lay_unit_collapse(p, unit);

  if (!unit->space || unit->hard || run->object || unit->rare->line_lead != unit->rare->line_pad || unit->rare->line_trail != unit->rare->line_pad
      || (collapse != GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE && collapse != GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS)) {
    return false;
  }
  return !unit->box_edge;
}

/** The units of a line that add nothing to its height: removed white space at its start and end, and a forced break beside other
 * content, each under its option. */
typedef struct {
  size_t lead_end, trail_lo, trail_hi;
  size_t still_break; ///< The forced break that does not count; SIZE_MAX for none.
  bool displaced;     ///< The block ellipsis displaced all the line held: it has the root's strut alone.
} HeightSpan;

/** Whether unit @p j counts toward its line's height, and makes its boxes' struts count. */
static bool has_height(const LI_Paragraph * p, const HeightSpan * s, size_t j) {
  const PRun * run = &p->runs[p->units[j].run];

  /* A line whose content the block ellipsis displaced all of has the root inline box's strut alone. */
  if (s->displaced || j < s->lead_end || (j >= s->trail_lo && j < s->trail_hi) || j == s->still_break) return false;
  /* White space that collapsing removed, wherever it is on the line: the quirk counts only what stays. */
  if (p->options.removed_space_no_height && p->units[j].collapsed_away) return false;
  return !(run->object && run->object->no_line_height);
}

static HeightSpan height_span(const LI_Paragraph * p, size_t lo, size_t hi) {
  HeightSpan s = {lo, hi, hi, SIZE_MAX, false};
  const bool hard = hi > lo && p->units[hi - 1].hard;

  /* The block ellipsis's line with nothing kept before the mark (css-overflow-4: "If this results in the entire contents of
   * the line box being displaced, the line box is considered to contain a strut styled according to the root inline box"). */
  if (p->ell_box_hi && lo <= p->ell_box_lo && p->ell_box_lo < hi) {
    size_t k = lo;
    while (k < p->ell_box_lo && p->units[k].collapsed_away) k++;
    s.displaced = k == p->ell_box_lo;
  }

  if (p->options.removed_space_no_height) {
    while (s.lead_end < hi && removable_space(p, s.lead_end)) s.lead_end++;
    /* A forced break is not white space; the spaces before it are at the line's end. */
    if (s.trail_hi > s.lead_end && hard) s.trail_hi--;
    s.trail_lo = s.trail_hi;
    while (s.trail_lo > s.lead_end && removable_space(p, s.trail_lo - 1)) s.trail_lo--;
  }
  if (p->options.lone_break_height && hard) {
    const size_t in = p->runs[p->units[hi - 1].run].box;
    for (size_t j = hi - 1; j-- > lo && s.still_break == SIZE_MAX;) {
      size_t at = p->runs[p->units[j].run].box;
      while (at > in) at = p->boxes[at - 1].parent;   // a box comes before what it holds
      if (at == in && has_height(p, &s, j)) s.still_break = hi - 1;
    }
  }
  return s;
}

/** The first of @p list from @p from to @p to that is not below @p at; the list is in order. */
static size_t list_from(const size_t * list, size_t from, size_t to, size_t at) {
  while (from < to) {
    const size_t mid = from + (to - from) / 2;
    if (list[mid] < at) from = mid + 1;
    else to = mid;
  }
  return from;
}

/** Set [@p from, @p to) to the units of @p annotation's ruby box within [@p lo, @p hi), where it is known by one. */
static void ruby_units(const LI_Paragraph * p, const PAnnotation * annotation, size_t lo, size_t hi, size_t * from,
    size_t * to) {
  if (!annotation->track_ruby) return;
  const PBox * ruby = &p->boxes[annotation->track_ruby - 1];
  size_t first, end;
  glayinline_lay_units_of(p, ruby->start_byte, ruby->end_byte, &first, &end);
  if (hi > p->unit_count) hi = p->unit_count;
  if (first < lo) first = lo;
  if (end > hi) end = hi;
  *from = first < hi ? first : hi;
  *to = end > *from ? end : *from;
}

/** Whether anything in box @p box counts on the line [lo, hi): a unit with height, or an empty box of it. */
static bool subtree_on_line(const LI_Paragraph * p, const PBox * box, const HeightSpan * span, size_t lo, size_t hi) {
  const size_t end = hi < p->unit_count ? hi : p->unit_count + 1;   // the last line has what follows the text

  if ((box->empty_unit_lo > lo ? box->empty_unit_lo : lo) < (box->empty_unit_hi < end ? box->empty_unit_hi : end)) {
    return true;
  }
  for (size_t j = box->unit_lo > lo ? box->unit_lo : lo; j < hi && j < box->unit_hi; j++) {
    if (has_height(p, span, j)) return true;
  }
  return false;
}

/** The top and bottom of what moves with box @p anchor on the line [lo, hi), from the anchor's baseline. */
static void anchored_extent(const LI_Paragraph * p, size_t anchor, size_t lo, size_t hi,
    double * top, double * bottom) {
  const PBox * root = &p->boxes[anchor - 1];
  const HeightSpan span = height_span(p, lo, hi);

  /* A box whose strut is not counted is aligned by what it holds, or by its baseline where it holds nothing. */
  *top = root->strut ? root->strut_ascent : NO_EXTENT;
  *bottom = root->strut ? root->strut_descent : NO_EXTENT;
  for (size_t g = list_from(p->group_units, root->group_lo, root->group_hi, lo);
      g < root->group_hi && p->group_units[g] < hi; g++) {
    const size_t j = p->group_units[g];
    const PRun * run = &p->runs[p->units[j].run];
    if (line_relative(run) || !has_height(p, &span, j)) continue;
    const double at = run_offset(p, run);
    if (run->inline_ascent + at > *top) *top = run->inline_ascent + at;
    if (run->inline_descent - at > *bottom) *bottom = run->inline_descent - at;
    const PBox * box = &p->boxes[run->box - 1];
    if (box->strut && box->strut_ascent > *top) *top = box->strut_ascent;
    if (box->strut && box->strut_descent > *bottom) *bottom = box->strut_descent;
  }
  size_t first, end;
  glayinline_lay_line_empties(p, lo, hi, &first, &end);
  for (size_t g = list_from(p->group_empties, root->group_empty_lo, root->group_empty_hi, first);
      g < root->group_empty_hi && p->group_empties[g] < end; g++) {
    const PBox * box = &p->boxes[p->empties[p->group_empties[g]].box];
    if (box->strut && box->strut_ascent > *top) *top = box->strut_ascent;
    if (box->strut && box->strut_descent > *bottom) *bottom = box->strut_descent;
  }
  /* A box aligned in its own right takes what it holds with it, but not the boxes that hold it: their struts move
   * with this one, though none of their text may. */
  for (size_t c = root->children_lo; c < root->children_hi; c++) {
    const PBox * child = &p->boxes[p->group_children[c] - 1];
    const PBox * box = &p->boxes[child->parent - 1];
    if (!box->strut || !subtree_on_line(p, child, &span, lo, hi)) continue;
    if (box->strut_ascent > *top) *top = box->strut_ascent;
    if (box->strut_descent > *bottom) *bottom = box->strut_descent;
  }
  if (*top <= NO_EXTENT) *top = 0;
  if (*bottom <= NO_EXTENT) *bottom = 0;
}

/** Where box @p index's baseline is above the line's. */
double glayinline_lay_box_shift(const LI_Paragraph * p, size_t index, size_t lo, size_t hi,
    double line_ascent, double line_descent, AnchorExtent * kept) {
  const PBox * box = &p->boxes[index - 1];
  AnchorExtent own = {0, 0, 0};

  if (!box->anchor) return box->offset;
  if (!kept) kept = &own;
  if (kept->anchor != box->anchor) {
    kept->anchor = box->anchor;
    anchored_extent(p, box->anchor, lo, hi, &kept->top, &kept->bottom);
  }
  const double line_top = feet_over(p) ? line_descent : line_ascent;
  const double line_bottom = feet_over(p) ? line_ascent : line_descent;
  switch (p->boxes[box->anchor - 1].metrics.baseline_shift) {
    case GLAYINLINE_BASELINE_SHIFT_TOP:
      return box->offset + line_top - kept->top;
    case GLAYINLINE_BASELINE_SHIFT_CENTER:
      return box->offset + centering_shift(line_top, line_bottom, kept->top, kept->bottom);
    default:
      return box->offset + kept->bottom - line_bottom;
  }
}

bool glayinline_lay_inline_shift(const LI_Paragraph * p, const PRun * run, size_t line_lo, size_t line_hi,
    double line_ascent, double line_descent, AnchorExtent * kept, double * out) {
  double shift;
  /* The line's top and bottom are its over and under sides, toward the tops and the feet. */
  const double line_top = feet_over(p) ? line_descent : line_ascent;
  const double line_bottom = feet_over(p) ? line_ascent : line_descent;

  if (run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_TOP) {
    shift = line_top - run->inline_ascent;
  } else if (run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_BOTTOM) {
    shift = run->inline_descent - line_bottom;
  } else if (run->baseline_shift == GLAYINLINE_BASELINE_SHIFT_CENTER) {
    shift = centering_shift(line_top, line_bottom, run->inline_ascent, run->inline_descent);
  } else {
    shift = run_offset(p, run);
    if (run->box && p->boxes[run->box - 1].anchor) {
      shift += glayinline_lay_box_shift(p, run->box, line_lo, line_hi, line_ascent, line_descent, kept)
          - p->boxes[run->box - 1].offset;
    }
  }
  if (!glayinline_lay_held(shift)) return false;
  *out = shift;
  return true;
}

/** Round what the line reaches over and under its baseline to engine units, once it is all in it. */
static void settle(LayoutLineState * state) {
  state->ascent = (GFNT_F26Dot6)glayinline_lay_unit(state->exact_ascent);
  state->descent = (GFNT_F26Dot6)glayinline_lay_unit(state->exact_descent);
  if (state->gap >= 0) state->gap = (GFNT_F26Dot6)glayinline_lay_unit(state->exact_gap);
}

/** Take a strut's @p over and @p under, from the line's baseline, into the line. */
static void take_strut(const LI_Paragraph * p, double over, double under, LayoutLineState * state, bool * any) {
  double a, d;
  take_extents(p, over, under, &a, &d);
  if (!glayinline_lay_held(a) || !glayinline_lay_held(d)) {
    state->invalid = true;
    return;
  }
  *any = true;
  if (a > state->exact_ascent) state->exact_ascent = a;
  if (d > state->exact_descent) state->exact_descent = d;
}

/**
 * Take the struts of centred box @p b and those around it that move with it. Where the line is as tall as all that
 * moves with them none can move it; until then each is placed against the line as the ones before left it.
 */
static void take_centered_struts(const LI_Paragraph * p, size_t b, size_t lo, size_t hi, AnchorExtent * kept,
    LayoutLineState * state, bool * any) {
  const size_t anchor = p->boxes[b - 1].anchor;

  for (; b && p->boxes[b - 1].anchor == anchor; b = p->boxes[b - 1].parent) {
    const PBox * box = &p->boxes[b - 1];
    if (!box->strut) return;   // nor any around it
    const double shift = glayinline_lay_box_shift(p, anchor, lo, hi, state->exact_ascent, state->exact_descent, kept);
    if (state->exact_ascent + state->exact_descent >= kept->top + kept->bottom) {
      *any = true;
      return;
    }
    if (box->no_strut) continue;
    take_strut(p, box->metrics.inline_ascent + box->offset + shift,
        box->metrics.inline_descent - box->offset - shift, state, any);
    if (state->invalid) return;
  }
}

/**
 * One box and those around it, of the kind asked for. @p before is the box the last call began at: what that one
 * reached of those around it is not taken again.
 */
static void add_strut_chain(const LI_Paragraph * p, size_t innermost, size_t before, size_t lo, size_t hi,
    bool anchored, int centered, AnchorExtent * kept, LayoutLineState * state, bool * any) {
  if (!innermost) return;
  if (!anchored) {
    const size_t b = p->boxes[innermost - 1].free_up;
    if (!b) return;
    const PBox * box = &p->boxes[b - 1];
    if (box->strut_range) state->invalid = true;
    else if (box->strut) take_strut(p, box->strut_ascent, box->strut_descent, state, any);
    return;
  }
  /* A group at a time: the boxes that move with one anchor, then those that hold the anchor. */
  for (size_t b = innermost; b && p->boxes[b - 1].anchor;) {
    const PBox * box = &p->boxes[b - 1];
    const size_t anchor = box->anchor;
    const PBox * root = &p->boxes[anchor - 1];
    if (box->strut && anchor_centered(p, anchor) == (centered != 0)) {
      if (centered) {
        take_centered_struts(p, b, lo, hi, kept, state, any);
      }
      else {
        const double shift = glayinline_lay_box_shift(p, anchor, lo, hi, state->exact_ascent, state->exact_descent, kept);
        take_strut(p, box->strut_ascent + shift, box->strut_descent - shift, state, any);
      }
      if (state->invalid) return;
    }
    /* A group aligned to the line's top or bottom taken again does nothing; one centred in it may, as the line grows. */
    if (!root->centred_around && before >= anchor && before <= root->end) return;
    b = root->parent;
  }
}

/**
 * Take into the line the struts of the boxes that hold units [lo, hi): those that move with the line's top or
 * bottom (@p anchored), against the line as measured so far, or the others.
 */
static void add_box_struts(const LI_Paragraph * p, size_t lo, size_t hi, bool anchored, int centered,
    LayoutLineState * state, bool * any) {
  size_t last = 0, first, end;
  const HeightSpan span = height_span(p, lo, hi);
  AnchorExtent kept = {0, 0, 0};

  if (span.displaced) return;   /* no strut of a box open on the line */
  for (size_t j = lo; j < hi; j++) {
    const size_t innermost = p->runs[p->units[j].run].box;
    if (innermost == last || !has_height(p, &span, j)) continue;
    add_strut_chain(p, innermost, last, lo, hi, anchored, centered, &kept, state, any);
    last = innermost;
  }
  glayinline_lay_line_empties(p, lo, hi, &first, &end);
  for (size_t e = first; e < end; e++) {
    add_strut_chain(p, p->empties[e].box + 1, last, lo, hi, anchored, centered, &kept, state, any);
    last = p->empties[e].box + 1;
  }
}

/**
 * Whether the line [lo, hi) is one CSS 2 section 9.4.2 gives no height: nothing on it but inline boxes without
 * edges and white space that is removed there (which U+3000 is not).
 */
static bool phantom_line(const LI_Paragraph * p, size_t lo, size_t hi) {
  size_t first, end;

  if (!p->box_count) return false;
  for (size_t j = lo; j < hi; j++) {
    const Unit * unit = &p->units[j];
    const PRun * run = &p->runs[unit->run];

    if (!glayinline_lay_space_goes(p, unit) || run->object || unit->rare->line_lead != unit->rare->line_pad
        || unit->rare->line_trail != unit->rare->line_pad || unit->box_edge) return false;
  }
  glayinline_lay_line_empties(p, lo, hi, &first, &end);
  for (size_t e = first; e < end; e++) {
    const PBox * box = &p->boxes[p->empties[e].box];
    if (box->start_edged || box->end_edged) return false;
  }
  return true;
}

bool glayinline_lay_inter_character_span(const LI_Paragraph * p, const PAnnotation * annotation, size_t start,
    size_t end, double line_ascent, double line_descent, double * top, double * bottom) {
  const size_t lo = annotation->unit_start > start ? annotation->unit_start : start;
  const size_t hi = annotation->unit_end < end ? annotation->unit_end : end;
  double over, under;
  if (lo >= hi
      || !glayinline_lay_base_edge(p, annotation, lo, hi, true, start, end, line_ascent, line_descent, &over)
      || !glayinline_lay_base_edge(p, annotation, lo, hi, false, start, end, line_ascent, line_descent, &under)) {
    return false;
  }
  const double base = over + under, height = (double)annotation->advance > base ? (double)annotation->advance : base;
  if (annotation->descriptor.align == GLAYINLINE_ANNOTATION_ALIGN_START) *top = -over;
  else *top = -over + (base - height) / 2;
  *bottom = *top + height;
  return true;
}

bool glayinline_lay_annotation_over(const LI_Paragraph * p, const PAnnotation * annotation) {
  const bool under = annotation->descriptor.position == GLAYINLINE_ANNOTATION_UNDER;
  /* Ruby follows the writing mode's over side, which sideways-lr puts on the left. */
  return annotation->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY && p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR
      ? under : !under;
}

bool glayinline_lay_central(const LI_Paragraph * p) {
  return p->vertical && p->mode != GLAYINLINE_WRITING_SIDEWAYS_RL && p->mode != GLAYINLINE_WRITING_SIDEWAYS_LR
      && p->options.text_orientation != GLAYINLINE_ORIENT_SIDEWAYS;
}

/**
 * How far the content area of @p m, its baseline @p shift toward the tops from the line's, reaches on the line's side
 * @p over (its ascent's). In a column of central baselines the content is centred on the baseline; in one of
 * alphabetic baselines it stands on it, as in a row.
 */
static double content_reach(const LI_Paragraph * p, const PRun * m, bool over, double shift, bool em) {
  double ascent, descent;
  /* From the baseline its metrics are measured from: the content area stands on an alphabetic one and is centred on a
   * central one. */
  double tops = m->exact_ascent - m->base + shift;
  double feet = m->exact_descent + m->base - shift;
  if (em) {
    const double leading = em_excess(m);
    const double half = em_excess_over(p, leading);
    tops += half;
    feet += leading - half;
  }
  take_extents(p, tops, feet, &ascent, &descent);
  return over ? ascent : descent;
}

/** How far units reach: text as far as the first face of its style does, whatever face it is in. */
static bool content_edge(const LI_Paragraph * p, size_t unit_lo, size_t unit_hi, bool over,
    size_t line_lo, size_t line_hi,
    double line_ascent, double line_descent, bool em, double * out) {
  bool found = false;
  AnchorExtent kept = {0, 0, 0};
  *out = 0;
  for (size_t j = unit_lo; j < unit_hi; j++) {
    const PRun * run = &p->runs[p->units[j].run];
    double shift, edge;
    if (!glayinline_lay_inline_shift(p, run, line_lo, line_hi, line_ascent, line_descent, &kept, &shift)) return false;
    if (p->mark_metrics && !run->object && p->mark_metrics[run->span].face) run = &p->mark_metrics[run->span];
    edge = content_reach(p, run, over, shift, em);
    if (!found || edge > *out) *out = edge;
    found = true;
  }
  return true;
}

bool glayinline_lay_content_edge(const LI_Paragraph * p, size_t unit_lo, size_t unit_hi, bool over,
    size_t line_lo, size_t line_hi,
    double line_ascent, double line_descent, double * out) {
  return content_edge(p, unit_lo, unit_hi, over, line_lo, line_hi, line_ascent, line_descent, false, out);
}

/** How far box @p index's content area reaches on side @p over from a baseline @p shift above the one measured from. */
static double box_edge(const LI_Paragraph * p, size_t index, bool over, double shift, bool em) {
  return content_reach(p, &p->boxes[index - 1].metrics, over, shift, em);
}

/** Base box @p k of @p annotation (a part's, if it is merged) when it is over units [lo, hi), else 0. */
static size_t base_box_on(const LI_Paragraph * p, const PAnnotation * annotation, size_t k, size_t lo, size_t hi) {
  const bool merged = annotation->part_count != 0;
  const size_t b = merged ? annotation->parts[k].base_box : annotation->descriptor.base_box;
  const size_t start = merged ? annotation->parts[k].base_start : annotation->descriptor.base_start;
  const size_t end = merged ? annotation->parts[k].base_end : annotation->descriptor.base_end;
  return b && b <= p->box_count && lo < hi && start < p->cp_byte[p->units[hi - 1].cp_end]
      && p->cp_byte[p->units[lo].cp_start] < end ? b : 0;
}

bool glayinline_lay_base_edge(const LI_Paragraph * p, const PAnnotation * annotation, size_t unit_lo,
    size_t unit_hi, bool over, size_t line_lo, size_t line_hi,
    double line_ascent, double line_descent, double * out) {
  const bool em = em_base(p, annotation);
  if (!content_edge(p, unit_lo, unit_hi, over, line_lo, line_hi, line_ascent, line_descent, em, out)) {
    return false;
  }
  for (size_t k = 0; k < (annotation->part_count ? annotation->part_count : 1); k++) {
    const size_t b = base_box_on(p, annotation, k, unit_lo, unit_hi);
    if (!b) continue;
    /* Its content area, not its margin box, which css-ruby-1 has the base container hold: as browsers do. */
    const double edge = box_edge(p, b, over,
        glayinline_lay_box_shift(p, b, line_lo, line_hi, line_ascent, line_descent, NULL), em);
    if (edge > *out) *out = edge;
  }
  return true;
}

void glayinline_lay_annotation_track(const LI_Paragraph * p, size_t index, size_t line_lo, size_t line_hi,
    double * ascent, double * descent) {
  const PAnnotation * a = &p->annotations[index];
  *ascent = a->ascent;
  *descent = a->descent;
  if (!a->track_ruby) return;
  const bool over = glayinline_lay_annotation_over(p, a);
  size_t lo = line_lo, hi = line_hi;
  ruby_units(p, a, line_lo, line_hi, &lo, &hi);   /* the others of the track are over the same ruby */
  for (size_t k = 0, j = 0; (k = glayinline_lay_next_annotation(p, k, lo, hi, &j)) != 0;) {
    const PAnnotation * b = &p->annotations[j];
    if (b->track_ruby != a->track_ruby || b->track_level != a->track_level
        || b->unit_end <= line_lo || b->unit_start >= line_hi || glayinline_lay_annotation_over(p, b) != over) continue;
    if (b->ascent > *ascent) *ascent = b->ascent;
    if (b->descent > *descent) *descent = b->descent;
  }
}

double glayinline_lay_annotation_thickness(const LI_Paragraph * p, size_t index, size_t line_lo, size_t line_hi) {
  double ascent, descent;
  glayinline_lay_annotation_track(p, index, line_lo, line_hi, &ascent, &descent);
  return ascent + descent;
}

/* Whether @p inner's base is inside @p outer's and smaller. */
static bool base_within(const PAnnotation * inner, const PAnnotation * outer) {
  return inner->cp_start >= outer->cp_start && inner->cp_end <= outer->cp_end
      && (inner->cp_start != outer->cp_start || inner->cp_end != outer->cp_end);
}

double glayinline_lay_annotation_inside(const LI_Paragraph * p, size_t index, size_t unit_lo, size_t unit_hi,
    size_t line_lo, size_t line_hi, bool nested_only) {
  const PAnnotation * self = &p->annotations[index];
  const bool over = glayinline_lay_annotation_over(p, self);
  const bool ruby = self->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY;
  double inside = 0;

  /* What stands inside stacks where it is over one character: side by side it does not add up. */
  for (size_t j = unit_lo; j < unit_hi; j++) {
    double here = 0;
    for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, j, j, &i)) != 0;) {
      const PAnnotation * other = &p->annotations[i];
      const bool other_ruby = other->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY;
      if (i == index || other->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER
          || glayinline_lay_annotation_over(p, other) != over
          || other->unit_start > j || other->unit_end <= j) continue;
      if (ruby) {
        if (!other_ruby || base_within(self, other)) continue;
        if (!base_within(other, self) && (nested_only || i > index)) continue;
      }
      else if (nested_only || (!other_ruby && i > index)) continue;
      here += glayinline_lay_annotation_thickness(p, i, line_lo, line_hi);
    }
    if (here > inside) inside = here;
  }
  return inside;
}

bool glayinline_lay_annotation_edge(const LI_Paragraph * p, size_t index, size_t unit_lo, size_t unit_hi,
    size_t line_lo, size_t line_hi, double line_ascent, double line_descent, double * out) {
  const PAnnotation * a = &p->annotations[index];
  const bool over = glayinline_lay_annotation_over(p, a);
  if (!glayinline_lay_base_edge(p, a, unit_lo, unit_hi, over, line_lo, line_hi, line_ascent, line_descent, out)) {
    return false;
  }
  *out += glayinline_lay_annotation_inside(p, index, unit_lo, unit_hi, line_lo, line_hi, false);
  if (!a->track_ruby) return true;

  /* The base container on this line: every base's content and content area, annotated or not. */
  size_t lo = line_lo, hi = line_hi;
  ruby_units(p, a, line_lo, line_hi, &lo, &hi);
  double base = 0;
  if (lo < hi) {
    if (!content_edge(p, lo, hi, over, line_lo, line_hi, line_ascent, line_descent, em_base(p, a), &base)) {
      return false;
    }
    const size_t from = p->cp_byte[p->units[lo].cp_start], to = p->cp_byte[p->units[hi - 1].cp_end];
    for (size_t b = a->track_ruby + 1; b <= p->boxes[a->track_ruby - 1].end; b++) {
      const PBox * box = &p->boxes[b - 1];
      if (box->parent != a->track_ruby || box->start_byte >= to || box->end_byte <= from) continue;
      const double edge = box_edge(p, b, over,
          glayinline_lay_box_shift(p, b, line_lo, line_hi, line_ascent, line_descent, NULL), em_base(p, a));
      if (edge > base) base = edge;
    }
  }
  for (size_t k = 0, j = 0; (k = glayinline_lay_next_annotation(p, k, lo, hi, &j)) != 0;) {
    const PAnnotation * other = &p->annotations[j];
    const size_t from = other->unit_start > line_lo ? other->unit_start : line_lo;
    const size_t to = other->unit_end < line_hi ? other->unit_end : line_hi;
    double own;
    if (other->track_ruby != a->track_ruby || other->track_level != a->track_level || from >= to
        || glayinline_lay_annotation_over(p, other) != over) continue;
    if (!glayinline_lay_base_edge(p, other, from, to, over, line_lo, line_hi, line_ascent, line_descent, &own)) {
      return false;
    }
    /* Past the levels under it from the base container, and past what is nested in its own columns. */
    const double all = glayinline_lay_annotation_inside(p, j, from, to, line_lo, line_hi, false);
    const double under = all - glayinline_lay_annotation_inside(p, j, from, to, line_lo, line_hi, true);
    if (base + under > *out) *out = base + under;
    if (own + all > *out) *out = own + all;
  }
  return true;
}

/** The distance from the baseline or center to the far side of one mark's piece over units [lo, hi). */
static bool mark_edge(const LI_Paragraph * p, size_t index, size_t lo, size_t hi, size_t start, size_t end,
    double line_ascent, double line_descent, double * out) {
  if (!glayinline_lay_annotation_edge(p, index, lo, hi, start, end, line_ascent, line_descent, out)) return false;
  *out += glayinline_lay_annotation_thickness(p, index, start, end);
  return true;
}

/** Whether mark @p annotation stands by unit @p j: ruby by all of its base, an emphasis mark only by some. */
static bool mark_on_unit(const LI_Paragraph * p, const PAnnotation * annotation, size_t j) {
  const Unit * unit = &p->units[j];

  return annotation->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY
      || (glayinline_engine_emphasis_marks_unit(p->cps + unit->cp_start, unit->cp_end - unit->cp_start,
              annotation->descriptor.emphasis_skip)
          && !glayinline_lay_is_newline(p->cps[unit->cp_start]));
}

/**
 * What the line has to spare on side @p over, as zero or a negative number: the room from the furthest of its content
 * and of the marks on that side to the line's edge. It is the whole line's, not the room past the marked base alone:
 * text beside the base (a base moved by `vertical-align`, a mark on another base) fills what the base leaves, and a
 * mark standing in it would cross the line beside it.
 */
static bool opposite_spare(const LI_Paragraph * p, bool over, size_t start, size_t end,
    double line_ascent, double line_descent, double room, double * out) {
  double furthest, content;
  const size_t lo = start, hi = end;
  if (!glayinline_lay_content_edge(p, lo, hi, over, start, end, line_ascent, line_descent, &furthest)) return false;
  content = furthest;
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, lo, hi, &i)) != 0;) {
    const PAnnotation * other = &p->annotations[i];
    const size_t from = other->unit_start > lo ? other->unit_start : lo;
    const size_t to = other->unit_end < hi ? other->unit_end : hi;
    if (other->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER || from >= to
        || glayinline_lay_annotation_over(p, other) != over) continue;
    for (size_t j = from; j < to; j++) {
      double edge;
      if (!mark_on_unit(p, other, j)) continue;
      if (!mark_edge(p, i, j, j + 1, start, end, line_ascent, line_descent, &edge)) return false;
      if (edge > furthest) furthest = edge;
    }
  }
  /* What the opposite side has to spare (negative), or how far its content stands past the line, which a line height
   * below the content area leaves: three lines alike must not overlap either way (CSS Ruby 1 3.6). Marks of that side
   * that stand further out are that side's own growth, which already holds the content. */
  *out = furthest < room ? furthest - room : furthest == content ? content - room : 0;
  return true;
}

/**
 * How much the marks on units [start, end) add to each side of a line.
 *
 * As CSS Ruby 3.6 has it for ruby, and CSS Text Decoration 4 for emphasis marks: the line grows only when it is
 * shorter than the distance across the base and its marks, so a mark may stand in what the line before or after
 * has to spare.
 */
static bool annotation_growth(const LI_Paragraph * p, size_t start, size_t end,
    double line_ascent, double line_descent, double * over_growth, double * under_growth) {
  /* Measured about the line's baseline, or a column's axis, on each side. */
  const double room_over = line_ascent, room_under = line_descent;
  double spare_over, spare_under;
  if (!opposite_spare(p, true, start, end, line_ascent, line_descent, room_over, &spare_over)
      || !opposite_spare(p, false, start, end, line_ascent, line_descent, room_under, &spare_under)) return false;
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, start, end, &i)) != 0;) {
    const PAnnotation * annotation = &p->annotations[i];
    const bool ruby = annotation->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY;
    size_t lo = annotation->unit_start > start ? annotation->unit_start : start;
    const size_t hi = annotation->unit_end < end ? annotation->unit_end : end;
    if (annotation->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) continue;
    const bool over = glayinline_lay_annotation_over(p, annotation);
    double * growth = over ? over_growth : under_growth;
    /* Ruby is one box over its base; each emphasis mark stands by its own character. */
    while (lo < hi) {
      const size_t next = ruby ? hi : lo + 1;
      if (mark_on_unit(p, annotation, lo)) {
        double past;
        if (!mark_edge(p, i, lo, next, start, end, line_ascent, line_descent, &past)) return false;
        past -= over ? room_over : room_under;
        past += over ? spare_under : spare_over;
        if (past > *growth) *growth = past;
      }
      lo = next;
    }
  }
  return true;
}

static double exact_thickness(const LayoutLineState * line) {
  return (double)line->thickness + (line->exact_ascent - (double)line->ascent)
      + (line->exact_descent - (double)line->descent) + (line->gap > 0 ? line->exact_gap - (double)line->gap : 0);
}

void glayinline_lay_step_line(const LI_Paragraph * p, LayoutLineState * line) {
  const double step = p->options.line_height_step;
  const double height = exact_thickness(line);

  line->exact_thickness = height;
  line->plain_thickness = line->thickness;
  line->step_over = line->step_under = 0;
  if (!(step > 0) || line->invalid || line->thickness <= 0) return;
  /* The multiple at or above it. A size is rounded to the grid, and a height that is a multiple of one is off with it: what
   * is less than half a unit over a multiple of the step is that multiple. */
  const double whole = -glayinline_lay_metric_below(0.5 - height, step), half = (whole - height) / 2;
  if (!glayinline_lay_held(whole) || !glayinline_lay_held(line->exact_ascent + half)
      || !glayinline_lay_held(line->exact_descent + half)) {
    line->invalid = true;
    return;
  }
  line->step_over = line->step_under = half;
  line->exact_ascent += half;
  line->exact_descent += half;
  const GFNT_F26Dot6 ascent = (GFNT_F26Dot6)glayinline_lay_unit(line->exact_ascent);
  const GFNT_F26Dot6 descent = (GFNT_F26Dot6)glayinline_lay_unit(line->exact_descent);
  /* The text's own part of the line grows with it, but on a side where an annotation stands between the two. */
  if (line->text_ascent == line->ascent) line->text_ascent = ascent;
  if (line->text_descent == line->descent) line->text_descent = descent;
  line->ascent = ascent;
  line->descent = descent;
  line->thickness = (GFNT_F26Dot6)glayinline_lay_unit(whole);
  line->exact_thickness = whole;
}

static void raise_to(double * most, double v) {
  if (v > *most) *most = v;
}

void glayinline_lay_share_box(LI_SharedBox * box, const LayoutLineState * line) {
  const double over = line->exact_ascent - line->step_over, under = line->exact_descent - line->step_under;

  if (!box->any) {
    /* (A line shorter than its glyphs can end above the baseline: less than none.) */
    box->any = true;
    box->ascent = box->descent = box->level_ascent = box->level_descent = INT32_MIN;
    box->bare_ascent = box->bare_descent = box->level_bare_ascent = box->level_bare_descent = INT32_MIN;
  }
  box->invalid = box->invalid || line->invalid;
  box->inline_mode = box->inline_mode || line->gap < 0;
  raise_to(&box->ascent, over);
  raise_to(&box->descent, under);
  raise_to(&box->level_ascent, over - line->loose_ascent);
  raise_to(&box->level_descent, under - line->loose_descent);
  raise_to(&box->bare_ascent, over - line->marks_over);
  raise_to(&box->bare_descent, under - line->marks_under);
  raise_to(&box->level_bare_ascent, over - line->loose_ascent - line->marks_over);
  raise_to(&box->level_bare_descent, under - line->loose_descent - line->marks_under);
  raise_to(&box->loose_ascent, line->loose_ascent);
  raise_to(&box->loose_descent, line->loose_descent);
  if (line->gap >= 0) raise_to(&box->gap, line->exact_gap);
  raise_to(&box->over_growth, line->over_growth);
  raise_to(&box->under_growth, line->under_growth);
  raise_to(&box->tallest, line->exact_thickness - line->step_over - line->step_under - line->over_growth - line->under_growth);
  if (line->plain_thickness > box->plain_thickness) box->plain_thickness = line->plain_thickness;
}

void glayinline_lay_shared_box(const LI_Paragraph * p, const LI_SharedBox * box, LayoutLineState * line) {
  double over = box->ascent, under = box->descent;
  int64_t whole;

  if (box->inline_mode) {
    /* What stands at an edge of the line box has no place about the baseline: it takes what the rest leaves it, and only the box as a
     * whole must be as tall. */
    over = box->level_ascent;
    under = box->level_descent;
    const double more = box->tallest + box->over_growth + box->under_growth - (over + under);
    if (more > 0) *(box->loose_descent > 0 ? &under : &over) += more;
  }
  line->marks_over = box->inline_mode ? box->level_ascent - box->level_bare_ascent : box->ascent - box->bare_ascent;
  line->marks_under = box->inline_mode ? box->level_descent - box->level_bare_descent : box->descent - box->bare_descent;
  line->over_growth = box->over_growth;
  line->under_growth = box->under_growth;
  if (box->invalid || !glayinline_lay_held(over) || !glayinline_lay_held(under) || !glayinline_lay_held(box->gap)) {
    line->invalid = true;
    return;
  }
  line->exact_ascent = over;
  line->exact_descent = under;
  line->exact_gap = box->inline_mode ? 0 : box->gap;
  line->gap = box->inline_mode ? -1 : 0;
  settle(line);
  whole = (int64_t)line->ascent + line->descent;
  if (!box->inline_mode) whole = p->vertical && !glayinline_lay_central(p) ? whole + line->gap : box->plain_thickness;
  if (whole < INT32_MIN || whole > INT32_MAX) {
    line->invalid = true;
    return;
  }
  line->thickness = (GFNT_F26Dot6)whole;
  glayinline_lay_step_line(p, line);
}

/** Measure the shaped units that will be placed on one line. */
LayoutLineState glayinline_lay_measure_line(const LI_Paragraph * p, size_t start, size_t end,
    LI_Room room, GFNT_F26Dot6 top_y, GFNT_F26Dot6 tab_origin, GFNT_F26Dot6 * ew,
    GFNT_F26Dot6 * tabadv, GFNT_F26Dot6 * ruby_reclaim, GFNT_F26Dot6 * spacing_trim) {
  const GFNT_F26Dot6 width = room.width;
  LayoutLineState state = {0};
  GFNT_F26Dot6 pos = 0;
  bool inline_mode = p->options.strut || p->box_count || p->mixed_baselines;
  bool inline_has_box = false, annotation_on_line = false;
  const HeightSpan span = height_span(p, start, end);

  for (size_t j = start; j < end; j++) {
    const PRun * run = &p->runs[p->units[j].run];
    const LI_TextStyle * style = &p->styles[run->span];
    if (style->line_height.kind != GLAYINLINE_LINE_HEIGHT_NORMAL
        || run->alignment != GLAYINLINE_ALIGNMENT_BASELINE
        || run->baseline_shift != GLAYINLINE_BASELINE_SHIFT_NONE
        || (run->kind == GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC && run->base != 0)) inline_mode = true;   /* off its glyphs' origin */
  }
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, start, end, &i)) != 0;) {
    if (p->annotations[i].unit_end > start && p->annotations[i].unit_start < end) {
      inline_mode = true;
      annotation_on_line = true;
    }
  }
  if (inline_mode) {
    state.exact_ascent = state.exact_descent = INT32_MIN;
    state.gap = -1; /* sentinel: placement uses the union box */
  }

  /* After the glyphs' rows, how far each base's ruby hangs over what is before it and after it. */
  GFNT_F26Dot6 * const ruby_over = ruby_reclaim + 2 * (p->glyph_count + 1);
  LI_RubyReach reach = {.line_end = end};
  for (size_t k = 0, i = 0; p->ruby_over_spaces && (k = glayinline_lay_next_annotation(p, k, start, end, &i)) != 0;) {
    if (p->annotations[i].unit_start >= start && p->annotations[i].unit_start < end) ruby_over[2 * i] = 0;
    if (p->annotations[i].unit_end > start && p->annotations[i].unit_end <= end) ruby_over[2 * i + 1] = 0;
  }
  state.unit_start = start;
  state.unit_end = end;
  state.available_width = width;
  state.top_y = top_y;
  for (size_t j = start; j < end; j++) {
    const Unit * unit = &p->units[j];
    spacing_trim[j] = 0;
    ew[j] = 0;   /* until it is measured, what it gives back of the ruby base that the line divides */
    if (unit->g_hi > unit->g_lo) {
      ruby_reclaim[unit->g_lo] = ruby_reclaim[unit->g_hi - 1] = 0;
      ruby_reclaim[p->glyph_count + 1 + unit->g_lo] = 0;
    }
  }
  glayinline_lay_ruby_pieces(p, start, end, ew, ruby_reclaim);
  for (size_t j = start; j < end; j++) {
    const Unit * unit = &p->units[j];
    const PRun * run = &p->runs[unit->run];
    int64_t trim_current = 0, trim_previous = 0;
    GFNT_F26Dot6 refund_here = ew[j];

    /* Ruby that hangs over a neighbor gives back that much of its base's room: over this unit, the one after a base,
     * or over the one before, now that its base begins here. */
    LI_RubyGive ruby;
    glayinline_lay_ruby_reach(p, start, j, &reach);
    while (glayinline_lay_ruby_giveback(p, start, j, &reach, &ruby)) {
      const size_t k = ruby.base;
      const GFNT_F26Dot6 give = ruby.amount;
      const bool ends = ruby.at_end;
      const Unit * base = &p->units[k];
      const bool rtl = (p->runs[base->run].level & 1) != 0;
      const bool left = ends == rtl;   /* the side of the base the room is taken from */
      if (k < j) {
        if (give > ew[k]) {
          state.invalid = true;
          continue;
        }
        ew[k] -= give;
        pos -= give;
      }
      else {
        refund_here += give;
      }
      if (base->g_hi > base->g_lo) {
        ruby_over[2 * ruby.head + ends] += give;
        ruby_reclaim[left ? base->g_lo : base->g_hi - 1] += give;
        if (left) ruby_reclaim[p->glyph_count + 1 + base->g_lo] += give;
      }
    }

    if (j > start && p->units[j - 1].autospace_after) {
      ew[j - 1] += p->units[j - 1].autospace_after;
      pos += p->units[j - 1].autospace_after;
    }
    glayinline_lay_text_spacing_trims(p, j, j == start, j > start, &trim_current, &trim_previous);
    /* A trim takes at most what the unit occupies; a unit that negative spacing has given a negative
     * width has nothing to give, and keeps its width. */
    const size_t before = trim_previous ? glayinline_lay_adjoins(p, j) : j;
    if (before < start) trim_previous = 0; /* (what this line does not hold) */
    if (trim_previous && trim_previous > ew[before]) trim_previous = ew[before] > 0 ? ew[before] : 0;
    if (trim_previous) {
      ew[before] -= (GFNT_F26Dot6)trim_previous;
      pos -= trim_previous;
      spacing_trim[before] += (GFNT_F26Dot6)trim_previous;
    }
    /* A line that starts inside a cloned element repeats that element's start edge before its first unit. */
    ew[j] = glayinline_lay_eff_width_at(p, start, j, pos + (j == start ? unit->rare->line_lead : 0), tab_origin);
    if (j == start) ew[j] += unit->rare->line_lead;
    trim_current = glayinline_lay_trim_clamp(p, j, trim_current, ew[j]);
    ew[j] -= (GFNT_F26Dot6)trim_current;
    spacing_trim[j] += (GFNT_F26Dot6)trim_current;
    if (refund_here) {
      if (refund_here > ew[j]) state.invalid = true;
      else ew[j] -= refund_here;
    }
    pos += ew[j];
    if (unit->tab) {
      tabadv[unit->g_lo] = ew[j] + refund_here - unit->rare->edge_before - unit->rare->edge_after - (j == start ? unit->rare->line_lead : 0);   /* the tab glyph's own distance */
    }
    glayinline_lay_ruby_past(p, j, (int64_t)ew[j] - (j == start ? unit->rare->line_lead : 0), &reach);
    if (!has_height(p, &span, j)) continue;
    if (inline_mode) {
      double a = run->inline_ascent, d = run->inline_descent, shift = 0;
      if (glayinline_lay_run_anchored(p, run)) continue;
      if (!glayinline_lay_inline_shift(p, run, start, end, 0, 0, NULL, &shift)) {
        state.invalid = true;
        continue;
      }
      take_extents(p, a + shift, d - shift, &a, &d);
      if (!glayinline_lay_held(a) || !glayinline_lay_held(d)) {
        state.invalid = true;
        continue;
      }
      inline_has_box = true;
      if (a > state.exact_ascent) state.exact_ascent = a;
      if (d > state.exact_descent) state.exact_descent = d;
    } else {
      int64_t thickness = (int64_t)run->ascent + run->descent + run->gap;
      if (thickness < INT32_MIN || thickness > INT32_MAX) {
        state.invalid = true;
        continue;
      }
      double a, d;
      take_extents(p, run->exact_ascent, run->exact_descent, &a, &d);
      if (a > state.exact_ascent) state.exact_ascent = a;
      if (d > state.exact_descent) state.exact_descent = d;
      if (run->exact_gap > state.exact_gap) state.exact_gap = run->exact_gap;
      if (thickness > state.thickness) {
        state.thickness = (GFNT_F26Dot6)thickness;
      }
    }
  }
  add_box_struts(p, start, end, false, 0, &state, &inline_has_box);
  /* (The strut of a line wholly displaced is the root's whatever the line-height quirk says.) */
  if (inline_mode && (p->options.strut || span.displaced)) {
    const PRun * root = &p->fallback_metrics;
    double a, d;
    take_extents(p, root->inline_ascent + root->shift, root->inline_descent - root->shift, &a, &d);
    if (!glayinline_lay_held(a) || !glayinline_lay_held(d)) {
      state.invalid = true;
    }
    inline_has_box = true;
    if (a > state.exact_ascent) state.exact_ascent = a;
    if (d > state.exact_descent) state.exact_descent = d;
  }
  if (inline_mode && !inline_has_box && start < end) {
    /* Nothing but what moves with the line's top or bottom: the first unit that has a height sets the baseline's place;
     * with none, the line has no height (all it held was removed white space and objects that take none). */
    size_t first = start;
    while (first < end && !has_height(p, &span, first)) first++;
    if (first < end) {
      const PRun * run = &p->runs[p->units[first].run];
      take_extents(p, run->inline_ascent, run->inline_descent, &state.exact_ascent, &state.exact_descent);
    }
    else {
      state.exact_ascent = state.exact_descent = 0;
    }
  }
  const double level_ascent = state.exact_ascent, level_descent = state.exact_descent;
  for (int centered = 0; inline_mode && start < end && centered < 2; centered++) {
    AnchorExtent kept = {0, 0, 0};
    for (size_t j = start; j < end; j++) {
      const PRun * run = &p->runs[p->units[j].run];
      double a, d, shift;
      if (!glayinline_lay_run_anchored(p, run) || run_centered(p, run) != (centered != 0) || !has_height(p, &span, j)) {
        continue;
      }
      if (!glayinline_lay_inline_shift(p, run, start, end, state.exact_ascent, state.exact_descent, &kept, &shift)) {
        state.invalid = true;
        continue;
      }
      take_extents(p, run->inline_ascent + shift, run->inline_descent - shift, &a, &d);
      if (!glayinline_lay_held(a) || !glayinline_lay_held(d)) {
        state.invalid = true;
        continue;
      }
      if (a > state.exact_ascent) state.exact_ascent = a;
      if (d > state.exact_descent) state.exact_descent = d;
    }
    bool any = false;
    add_box_struts(p, start, end, true, centered, &state, &any);
  }
  if (!inline_mode || start >= end) {
    bool any = false;
    add_box_struts(p, start, end, true, 0, &state, &any);
    add_box_struts(p, start, end, true, 1, &state, &any);
  }
  settle(&state);
  state.text_ascent = state.ascent;
  state.text_descent = state.descent;
  if (inline_mode && inline_has_box) {
    state.loose_ascent = state.exact_ascent - level_ascent;
    state.loose_descent = state.exact_descent - level_descent;
  }
  /* The greatest growth on each side, not the sum over the marked ranges. */
  if (annotation_on_line) {
    double grow_over = 0, grow_under = 0;
    if (!annotation_growth(p, start, end, state.exact_ascent, state.exact_descent, &grow_over, &grow_under)) {
      state.invalid = true;
    }
    /* An inter-character annotation is an inline block beside its base, as tall as the base's content box or its own
     * column if that is longer, from the base's top or about its center (css-ruby-1): the line holds it. */
    for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, start, end, &i)) != 0;) {
      const PAnnotation * annotation = &p->annotations[i];
      double top, bottom;
      if (annotation->descriptor.position != GLAYINLINE_ANNOTATION_INTER_CHARACTER
          || annotation->unit_end <= start || annotation->unit_start >= end) continue;
      if (!glayinline_lay_inter_character_span(p, annotation, start, end, state.exact_ascent, state.exact_descent, &top,
              &bottom)) {
        state.invalid = true;
        continue;
      }
      if (-top - state.exact_ascent > grow_over) grow_over = -top - state.exact_ascent;
      if (bottom - state.exact_descent > grow_under) grow_under = bottom - state.exact_descent;
    }
    if (!glayinline_lay_held(state.exact_ascent + grow_over) || !glayinline_lay_held(state.exact_descent + grow_under)) {
      state.invalid = true;
    }
    else {
      state.exact_ascent += grow_over;
      state.exact_descent += grow_under;
      state.marks_over = grow_over;
      state.marks_under = grow_under;
      settle(&state);
      if (p->vertical) {
        state.over_growth = grow_over;
        state.under_growth = grow_under;
      }
    }
  }
  state.hang_from = end;
  if (state.hang_from > start && p->units[state.hang_from - 1].hard) {
    state.hang_from--;
  }
  while (state.hang_from > start && p->units[state.hang_from - 1].space
      && glayinline_lay_spaces_hang(p, &p->units[state.hang_from - 1])) {
    state.hang_from--;
  }
  state.solid_end = state.hang_from;
  /* Before a forced break, or at the text's end, preserved spaces hang only as far as they do not fit (css-text-3 4.1.2 and
   * 8.1); white space of another kind before them, which hangs whether it fits or not, does so only if all of them do. (An
   * annotation's text is measured apart from the rest of it, and its end is no such break.) */
  if (!p->options.annotation_text && state.hang_from < end
      && (end == p->unit_count || glayinline_lay_ends_line(&p->units[end - 1]))) {
    size_t stop = end;
    while (stop > state.hang_from && glayinline_lay_unit_of_break(p, &p->units[stop - 1])) stop--;
    int64_t solid = 0, blank = 0, edges_part;
    const int64_t edges = glayinline_lay_hung_edges(p, start, state.hang_from, end, &edges_part);

    if (stop > start && stop > state.hang_from && glayinline_lay_space_may_fit(p, &p->units[stop - 1])) {
      size_t may_from = stop;   // where those that may fit begin: what is before them has its room first
      while (may_from > state.hang_from && glayinline_lay_space_may_fit(p, &p->units[may_from - 1])) may_from--;
      if (state.hang_from > start) solid = p->units[state.hang_from - 1].rare->line_trail;
      for (size_t j = start; j < state.hang_from; j++) solid += ew[j];
      for (size_t j = state.hang_from; j < may_from; j++) solid += ew[j] - p->units[j].rare->edge_before - p->units[j].rare->edge_after;
      for (size_t j = may_from; j < stop; j++) blank += ew[j] - p->units[j].rare->edge_before - p->units[j].rare->edge_after;
      const int64_t filled = solid + edges;
      const int64_t over = glayinline_lay_room_over(p, start, stop, end, room.part);
      if (blank > 0 && filled + blank + over <= width) state.hang_from = stop;
      else if (blank > 0) {
        /* Room no longer than what a line may be too long by is none: a room that was rounded has it. */
        const int64_t left = width - (filled + glayinline_lay_filled_over(p, start, state.hang_from, end, room.part));
        if (left > p->options.fit_tolerance / LI_PART_ONE) state.held = (GFNT_F26Dot6)left;
        for (size_t j = state.hang_from; state.held && j < may_from; j++) {
          state.held += ew[j] - p->units[j].rare->edge_before - p->units[j].rare->edge_after;
        }
      }
    }
  }
  /* ... and a cloned end edge after the last unit that does not hang, where the line ends inside its element. */
  if (state.hang_from > start) ew[state.hang_from - 1] += p->units[state.hang_from - 1].rare->line_trail;
  for (size_t j = start; j < state.hang_from; j++) {
    state.natural += ew[j];
  }
  /* What hangs takes no room, but a box that starts or ends at it, a forced break included, keeps its edge
   * there, against the text before it (placement puts it there). */
  int64_t hung_part;
  state.natural += glayinline_lay_hung_edges(p, start, state.hang_from, end, &hung_part);
  state.natural += state.held;
  /* How wide the line is, held to its room: what hangs or is trimmed where it does not fit goes by this. */
  const int64_t over = glayinline_lay_room_over(p, start, state.hang_from, end, room.part);
  if (start == 0 && glayinline_lay_hang_start(p, 0)) {
    state.start_hang = 1;
    state.start_hung = end > 0 ? spacing_trim[0] : 0;
  }
  if (p->hang_mixed && state.hang_from > start) {
    /* The units at the line's visual edges, found from its visual order, hang. */
    size_t su, eu;
    int64_t sa, ea;

    glayinline_lay_hang_line(p, start, state.hang_from, state.natural + over, width, ew, &su, &sa, &eu, &ea);
    if (sa > 0) {
      ew[su] -= (GFNT_F26Dot6)sa;
      state.natural -= (GFNT_F26Dot6)sa;
      spacing_trim[su] += (GFNT_F26Dot6)sa;
      state.start_hang = su + 1;
      state.start_hung = (GFNT_F26Dot6)sa;
    }
    if (ea > 0) {
      ew[eu] -= (GFNT_F26Dot6)ea;
      state.natural -= (GFNT_F26Dot6)ea;
      spacing_trim[eu] += (GFNT_F26Dot6)ea;
      state.end_hang = eu + 1;
      state.end_hung = (GFNT_F26Dot6)ea;
    }
  }
  else if (state.hang_from > start && !state.held) {   /* css-text-3 8.1: not before spaces some of which do not hang */
    /* A closing mark or a stop that hangs takes no room, and the line is that much narrower. */
    const size_t last = state.hang_from - 1;
    const int64_t hung = ew[last] > 0
        ? glayinline_lay_hang_end(p, last, last + 1, ew[last], state.natural + over, width) : 0;

    if (hung > 0) {
      ew[last] -= (GFNT_F26Dot6)hung;
      state.natural -= (GFNT_F26Dot6)hung;
      spacing_trim[last] += (GFNT_F26Dot6)hung;
      state.end_hang = last + 1;
      state.end_hung = (GFNT_F26Dot6)hung;
    }
  }
  if (state.hang_from > start && !state.end_hang && !state.held
      && (state.natural + over > width || glayinline_lay_text_spacing_end_always_trim(p, state.hang_from - 1))
      && glayinline_lay_text_spacing_end_fit_trim(p, state.hang_from - 1)) {
    size_t last = state.hang_from - 1;
    if (glayinline_lay_text_spacing_punctuation(p, &p->units[last]) == TEXT_SPACING_CLOSE) {
      int64_t trim_end = glayinline_lay_text_spacing_half_ic(p, last);
      if (trim_end && (glayinline_lay_text_spacing_end_always_trim(p, last) || state.natural + over - trim_end <= width)
          && trim_end <= ew[last]) {
        ew[last] -= (GFNT_F26Dot6)trim_end;
        state.natural -= (GFNT_F26Dot6)trim_end;
        spacing_trim[last] += (GFNT_F26Dot6)trim_end;
      }
    }
  }
  if (start == end && !p->options.strut) {
    const PRun * run = start < p->unit_count ? &p->runs[p->units[start].run]
                                              : &p->fallback_metrics;
    const PRun * source = p->run_count ? (start > 0 ? &p->runs[p->units[start - 1].run] : run)
                                        : run;

    take_extents(p, source->exact_ascent, source->exact_descent, &state.exact_ascent, &state.exact_descent);
    state.exact_gap = source->exact_gap;
    settle(&state);
    state.gap = source->gap;
    state.thickness = state.ascent + state.descent + state.gap;
  }
  if (start == end && start == p->unit_count && p->trail_empty_lo < p->empty_count) {
    bool any = false;
    add_box_struts(p, start, end, false, 0, &state, &any);
    add_box_struts(p, start, end, true, 0, &state, &any);
    add_box_struts(p, start, end, true, 1, &state, &any);
    settle(&state);
    state.natural = p->trail_empty_width;
  }
  if (!annotation_on_line && phantom_line(p, start, end)) {
    state.ascent = state.descent = state.gap = state.thickness = 0;
    state.exact_ascent = state.exact_descent = state.exact_gap = 0;
    state.loose_ascent = state.loose_descent = 0;
  }
  if (inline_mode) {
    int64_t thickness = (int64_t)state.ascent + state.descent;
    if (thickness < INT32_MIN || thickness > INT32_MAX) state.invalid = true;
    else state.thickness = (GFNT_F26Dot6)thickness;
  }
  else if (p->vertical && !glayinline_lay_central(p)) {
    /* A column of alphabetic baselines is a row's line box turned: its runs share a baseline, not a centre. */
    int64_t thickness = (int64_t)state.ascent + state.descent + state.gap;
    if (thickness < INT32_MIN || thickness > INT32_MAX) state.invalid = true;
    else state.thickness = (GFNT_F26Dot6)thickness;
  }
  glayinline_lay_step_line(p, &state);
  return state;
}

bool glayinline_lay_index_boxes(LI_Paragraph * p) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  bool anchored = false;

  for (size_t i = 0; i < p->box_count; i++) p->boxes[i].end = i + 1;
  for (size_t i = p->box_count; i--;) {
    const PBox * box = &p->boxes[i];
    if (box->parent && p->boxes[box->parent - 1].end < box->end) p->boxes[box->parent - 1].end = box->end;
  }
  for (size_t i = 0; i < p->box_count; i++) {
    PBox * box = &p->boxes[i];
    const PBox * parent = box->parent ? &p->boxes[box->parent - 1] : NULL;
    const double over = box->metrics.inline_ascent + box->offset;
    const double under = box->metrics.inline_descent - box->offset;

    box->divided = box->frag_hi > box->frag_lo ? i + 1 : parent ? parent->divided : 0;
    box->free_up = !box->anchor ? i + 1 : parent ? parent->free_up : 0;
    anchored = anchored || box->anchor;
    box->centred_around = anchor_centered(p, box->anchor) || (parent && parent->centred_around);
    box->strut = !box->no_strut;
    box->strut_ascent = box->strut ? over : NO_EXTENT;
    box->strut_descent = box->strut ? under : NO_EXTENT;
    box->strut_range = !box->anchor && box->strut
        && (!glayinline_lay_held(over) || !glayinline_lay_held(under));
    /* What holds it and moves as it does: with no anchor, or with the same one. */
    if (parent && parent->anchor == box->anchor) {
      box->strut = box->strut || parent->strut;
      box->strut_range = box->strut_range || parent->strut_range;
      if (parent->strut_ascent > box->strut_ascent) box->strut_ascent = parent->strut_ascent;
      if (parent->strut_descent > box->strut_descent) box->strut_descent = parent->strut_descent;
    }
  }
  /* The nearest ruby base box at or around each. */
  for (size_t i = 0; i < p->annotation_count; i++) {
    const PAnnotation * a = &p->annotations[i];
    if (a->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY) continue;
    const size_t base = a->part_count ? 0 : a->descriptor.base_box;
    if (base && base <= p->box_count) p->boxes[base - 1].base_around = base;
    for (size_t k = 0; k < a->part_count; k++) {
      const size_t part = a->parts[k].base_box;
      if (part && part <= p->box_count) p->boxes[part - 1].base_around = part;
    }
  }
  for (size_t i = 0; i < p->box_count; i++) {
    PBox * box = &p->boxes[i];
    if (!box->base_around && box->parent) box->base_around = p->boxes[box->parent - 1].base_around;
  }
  if (!anchored) return true;

  /* Where each box's units and empty boxes are, those inside it included: a box comes before what it holds. */
  for (size_t i = 0; i < p->box_count; i++) {
    PBox * box = &p->boxes[i];
    box->unit_lo = box->empty_unit_lo = SIZE_MAX;
  }
  for (size_t j = 0; j < p->unit_count; j++) {
    const size_t b = p->runs[p->units[j].run].box;
    if (!b) continue;
    if (p->boxes[b - 1].unit_lo > j) p->boxes[b - 1].unit_lo = j;
    p->boxes[b - 1].unit_hi = j + 1;
  }
  for (size_t j = 0, e = 0; j <= p->unit_count; j++) {
    const size_t end = j < p->unit_count ? (j + 1 < p->unit_count ? p->units[j + 1].rare->empty_lo : p->trail_empty_lo)
        : p->empty_count;
    for (; e < end; e++) {
      PBox * box = &p->boxes[p->empties[e].box];
      const size_t on = box->goes_on ? box->goes_on - 1 : j;   // where a line is broken before it, it is on the next
      if (box->empty_unit_lo > on) box->empty_unit_lo = on;
      if (box->empty_unit_hi < on + 1) box->empty_unit_hi = on + 1;
    }
  }
  for (size_t i = p->box_count; i--;) {
    const PBox * box = &p->boxes[i];
    if (!box->parent) continue;
    PBox * around = &p->boxes[box->parent - 1];
    if (around->unit_lo > box->unit_lo) around->unit_lo = box->unit_lo;
    if (around->unit_hi < box->unit_hi) around->unit_hi = box->unit_hi;
    if (around->empty_unit_lo > box->empty_unit_lo) around->empty_unit_lo = box->empty_unit_lo;
    if (around->empty_unit_hi < box->empty_unit_hi) around->empty_unit_hi = box->empty_unit_hi;
  }

  /* Each anchor's units and empty boxes, in order: counted, then placed. */
  p->group_units = allocator->calloc_fn(allocator->ctx, p->unit_count + 1, sizeof *p->group_units);
  p->group_empties = allocator->calloc_fn(allocator->ctx, p->empty_count + 1, sizeof *p->group_empties);
  p->group_children = allocator->calloc_fn(allocator->ctx, p->box_count + 1, sizeof *p->group_children);
  if (!p->group_units || !p->group_empties || !p->group_children) return false;
  /* Each anchor's aligned children: those aligned in their own right inside a box that moves with it. */
  for (size_t i = 0; i < p->box_count; i++) {
    const PBox * box = &p->boxes[i];
    const size_t anchor = box->anchor == i + 1 && box->parent ? p->boxes[box->parent - 1].anchor : 0;
    if (anchor) p->boxes[anchor - 1].children_hi++;
  }
  for (size_t i = 0, children = 0; i < p->box_count; i++) {
    PBox * box = &p->boxes[i];
    box->children_lo = children;
    children += box->children_hi;
    box->children_hi = box->children_lo;
  }
  for (size_t i = 0; i < p->box_count; i++) {
    const PBox * box = &p->boxes[i];
    const size_t anchor = box->anchor == i + 1 && box->parent ? p->boxes[box->parent - 1].anchor : 0;
    if (anchor) p->group_children[p->boxes[anchor - 1].children_hi++] = i + 1;
  }
  for (size_t j = 0; j < p->unit_count; j++) {
    const size_t b = p->runs[p->units[j].run].box;
    if (b && p->boxes[b - 1].anchor) p->boxes[p->boxes[b - 1].anchor - 1].group_hi++;
  }
  for (size_t e = 0; e < p->empty_count; e++) {
    const size_t anchor = p->boxes[p->empties[e].box].anchor;
    if (anchor) p->boxes[anchor - 1].group_empty_hi++;
  }
  for (size_t i = 0, units = 0, empties = 0; i < p->box_count; i++) {
    PBox * box = &p->boxes[i];
    box->group_lo = units;
    units += box->group_hi;
    box->group_hi = box->group_lo;
    box->group_empty_lo = empties;
    empties += box->group_empty_hi;
    box->group_empty_hi = box->group_empty_lo;
  }
  for (size_t j = 0; j < p->unit_count; j++) {
    const size_t b = p->runs[p->units[j].run].box;
    if (b && p->boxes[b - 1].anchor) p->group_units[p->boxes[p->boxes[b - 1].anchor - 1].group_hi++] = j;
  }
  for (size_t e = 0; e < p->empty_count; e++) {
    const size_t anchor = p->boxes[p->empties[e].box].anchor;
    if (anchor) p->group_empties[p->boxes[anchor - 1].group_empty_hi++] = e;
  }
  return true;
}
