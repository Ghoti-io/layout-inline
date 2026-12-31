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
 * Laying a paragraph into line boxes of segments: the one loop that fills a flow. A box is asked for at a block
 * position; its free segments are filled with text in the paragraph's direction, each as a line of its own; the box's
 * height is what one line of all their text would have, and the box is asked for again at that height until it answers the same. A box
 * where nothing fits moves to the callback's next position, or (stopping) is searched for below it, or (making
 * progress) takes one overflowing piece.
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

/** One line of a box, as filled. */
typedef struct {
  size_t segment;          // its index among the box's segments
  size_t from, to;         // its units
  bool hyphen;
  LI_Segment band;         // its room, after the indent
  LayoutLineState measured;
} BoxLine;

/** The callbacks' budget, and what to do when it is spent. */
typedef struct {
  const LI_FlowSpec * spec;
  uint64_t calls, budget;
  bool spent;              // the budget ran out
  bool none;               // the last answer was no segment at all, and what stands for one holds nothing
} Meter;

static GLAYINLINE_Result limit_error(GLAYINLINE_Error * error) {
  return glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE,
      "line constraint did not stabilize within its callback budget");
}

/** Ask the boxes at a position, validated; a negative or non-increasing hint is no hint. */
static GLAYINLINE_Result ask(Meter * meter, double top, double height, LI_Segment * segments,
    size_t capacity, size_t * count, double * hint, GLAYINLINE_Error * error) {
  GLAYINLINE_Result r;
  double next = top;

  *count = 0;
  if (++meter->calls > meter->budget) {
    meter->spent = true;
    return GLAYINLINE_ERR_LIMIT;
  }
  r = meter->spec->boxes(meter->spec->ctx, top, height, segments, capacity, count, &next);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  for (size_t i = 0; i < *count; i++) {
    if (segments[i].width < 0 || (int64_t)segments[i].start + segments[i].width > INT32_MAX
        || (i && (int64_t)segments[i].start < (int64_t)segments[i - 1].start + segments[i - 1].width)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line constraint returned an invalid band");
    }
  }
  meter->none = *count == 0;
  if (*count == 0 && !meter->spec->stop) {
    // No room anywhere, and text that must make progress: a stretch of no width, at the start, takes one piece.
    segments[0].start = 0;
    segments[0].width = 0;
    *count = 1;
  }
  // A hint is a promise about the same height from here to there. One that goes nowhere is none, and so is one past
  // a stopping flow's limit: a callback that lies cannot end the layout or leave it to run on.
  *hint = next > top && !(meter->spec->stop && next > meter->spec->block_limit) ? next : top;
  return GLAYINLINE_OK;
}

/** Where to go on when nothing fits: the caller's answer to the @p need, or the box's @p hint. */
static GLAYINLINE_Result go_lower(Meter * meter, double top, double height, LI_Room need, double * hint) {
  const LI_FlowSpec * spec = meter->spec;
  double next = top;
  GLAYINLINE_Result r;

  if (!spec->lower) {
    return GLAYINLINE_OK;
  }
  if ((r = spec->lower(spec->ctx, top, height, need.width > 0 ? need : (LI_Room){1, 0}, &next)) != GLAYINLINE_OK) {
    return r;
  }
  *hint = next > top && !(spec->stop && next > spec->block_limit) ? next : top;
  if (*hint > top) {
    // Every place it names is a line's to be tried in, at the few questions that takes: the caller bounds their number.
    meter->budget += 8;
  }
  return GLAYINLINE_OK;
}

/** Tell the caller of an anchor or a line's end; @p event comes back with the answer. */
static GLAYINLINE_Result tell(const LI_FlowSpec * spec, LI_FlowEvent * event) {
  event->placed = false;
  event->stop = false;
  event->next_top = event->top;
  return spec->event ? spec->event(spec->ctx, event) : GLAYINLINE_OK;
}

size_t glayinline_lay_unit_at(const LI_Paragraph * p, size_t byte) {
  size_t lo = 0, hi = p->unit_count;

  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;

    if (p->cp_byte[p->units[mid].cp_start] < byte) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

/** The byte unit @p u begins at, or the text's end. */
static size_t unit_byte(const LI_Paragraph * p, size_t u) {
  return p->cp_byte[u < p->unit_count ? p->units[u].cp_start : p->length];
}

/** The unit that line @p i of the flow, which begins at @p cursor, stops before: by the caller's list, or @p limit where that says nothing. */
static GLAYINLINE_Result listed_end(const LI_Paragraph * p, const LI_FlowSpec * spec, size_t i, size_t cursor, size_t limit,
    size_t * end, GLAYINLINE_Error * error) {
  size_t u = cursor;

  *end = limit;
  if (i >= spec->line_end_count || cursor >= limit) return GLAYINLINE_OK;
  /* From the line's start: a search that costs what the line does, not what the text does. */
  while (u < p->unit_count && unit_byte(p, u) < spec->line_ends[i]) u++;
  if (u <= cursor || unit_byte(p, u) != spec->line_ends[i]) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, spec->line_ends[i], GFNT_GLYPH_NONE,
        "a line end is not the start of a character after the line's start");
  }
  if (u < limit) *end = u;
  return GLAYINLINE_OK;
}

/** The grid step nearest to @p top, a place across the lines. */
static GFNT_F26Dot6 on_step(double top) {
  return (GFNT_F26Dot6)glayinline_lay_unit(top);
}

/**
 * The height of a measured line, exact but for the last bits, by which the sums of two equal lines may differ. What is
 * dropped adds up from line to line, so it is far below the grain of the places that come out (block_grain() in api.c):
 * 2^-36 of a step, taken from the part under a step so that no height is too great for it. The one band's answers are to
 * places on the grid, and `text-wrap` moves its lines there: such a flow is on the grid throughout.
 */
static double line_height(const LI_FlowSpec * spec, const LayoutLineState * line) {
  const double whole = (double)line->thickness, fine = 68719476736.0;

  return spec->band ? whole : whole + glayinline_lay_f64(glayinline_lay_unit((line->exact_thickness - whole) * fine)) / fine;
}

/** A segment as the band of a line at @p top. */
static LI_Band segment_band(const LI_Segment * segment, double top) {
  return (LI_Band){segment->start, segment->width, on_step(top), segment->start_part, segment->width_part};
}

/** A line's room, after the indent. */
static LI_Segment band_segment(const LI_Band * band) {
  return (LI_Segment){band->start, band->width, band->start_part, band->width_part};
}

/** Whether a measured line is no wider than @p band, with the hyphen it ends in. */
static bool line_fits(const LI_Paragraph * p, const LayoutLineState * line, const LI_Band * band) {
  int64_t hyphen_part = 0;
  const int64_t hyphen = line->unit_end > line->unit_start && line->unit_end < p->unit_count && p->units[line->unit_end - 1].hyphen
      ? glayinline_lay_hyphen_room(p, &p->units[line->unit_end - 1], &hyphen_part) : 0;

  return line->natural + hyphen + glayinline_lay_room_over(p, line->unit_start, line->hang_from, line->unit_end, band->width_part)
      <= band->width;
}

/** How far from a line box's block-start edge its LI_Line::baseline is, exactly. */
static double line_baseline(const LI_Paragraph * p, const LayoutLineState * line) {
  /* In the modes whose lines follow one another rightward the start is the side LI_Line::descent is measured to. */
  const bool under = p->vertical && (p->mode == GLAYINLINE_WRITING_VERTICAL_LR || p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR);
  const double side = under ? line->exact_descent : line->exact_ascent;
  double over;

  if (line->gap < 0) return side;
  if (p->vertical && glayinline_lay_central(p)) return line->thickness / 2;
  over = glayinline_lay_metric_below(line->exact_gap / 2, p->metrics_step);
  return side + (under ? line->exact_gap - over : over);
}

static bool same_segments(const LI_Segment * a, size_t an, const LI_Segment * b, size_t bn) {
  if (an != bn) {
    return false;
  }
  for (size_t i = 0; i < an; i++) {
    if (a[i].start != b[i].start || a[i].width != b[i].width || a[i].start_part != b[i].start_part
        || a[i].width_part != b[i].width_part) {
      return false;
    }
  }
  return true;
}

/**
 * Fill the box's segments with the text from @p unit, in the paragraph's direction. A segment the next piece does
 * not fit in takes nothing and the text tries the next one (only when there is another); a forced break ends the box.
 * What fits is put in @p lines; when nothing does, the widest candidate that did not is the one line, which may be
 * taken to make progress. @p fits says whether anything did. Lines are broken @p narrow short of their room (FlowGroup).
 */
static GLAYINLINE_Result fill_box(const LI_Paragraph * p, const LI_FlowSpec * spec, LayoutState * state, const LI_Segment * segments,
    size_t count, size_t unit, size_t limit, GFNT_F26Dot6 narrow, size_t line_base, double top, BoxLine * lines, size_t * line_count,
    double * height, double * baseline, bool * fits, GLAYINLINE_Error * error) {
  // The segment the text begins in: the last where its line reads leftward, or upward (sideways-lr turns the line).
  const bool from_far = glayinline_lay_unit_rtl(p, unit) != (p->vertical && p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR);
  size_t cursor = unit;
  size_t n = 0, run = state->hyphen_run;
  BoxLine fallback;
  bool have_fallback = false;
  LI_SharedBox box = {0};

  *height = *baseline = 0;
  *fits = false;
  memset(&fallback, 0, sizeof fallback);
  for (size_t k = 0; k < count; k++) {
    const size_t i = from_far ? count - 1 - k : k;
    LI_Band band = segment_band(&segments[i], top);
    BoxLine line;
    BreakResult br;
    GFNT_F26Dot6 tab_origin;
    size_t end = limit;
    bool ok;

    if (!state->list_left) {
      const GLAYINLINE_Result r = listed_end(p, spec, state->line_count + n, cursor, limit, &end, error);

      if (r != GLAYINLINE_OK) return r;
    }
    if (!glayinline_lay_indent_band(p, line_base + n, cursor, &band)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line indentation exceeds the supported coordinate range");
    }
    tab_origin = glayinline_lay_tab_origin(p, cursor, band.start, band.width, spec->container);
    br = glayinline_lay_break_one_line_to(p, cursor, end, state->allowed,
        (LI_Room){band.width > narrow ? band.width - narrow : 0, band.width_part}, tab_origin, glayinline_lay_hyphenate_ok(p, run) && !(state->no_hyphen && state->no_hyphen[state->line_count + n]),
        state->cand_at, state->cand_fit);
    line.segment = i;
    line.from = cursor;
    line.to = br.end;
    line.hyphen = br.hyphen;
    line.band = band_segment(&band);
    line.measured = glayinline_lay_measure_line(p, cursor, br.end, (LI_Room){band.width, band.width_part}, on_step(top), tab_origin, state->ew,
        state->tabadv, state->ruby_reclaim, state->spacing_trim);
    if (line.measured.invalid || line.measured.thickness < 0) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line metrics exceed the supported layout range");
    }
    if (br.end <= cursor && cursor < limit) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INTERNAL, 0, GFNT_GLYPH_NONE,
          "line breaker did not advance");
    }
    ok = line_fits(p, &line.measured, &band);
    if (!ok) {
      if (!have_fallback || line.band.width > fallback.band.width) {
        fallback = line;
        have_fallback = true;
      }
      continue;
    }
    lines[n++] = line;
    run = line.hyphen ? run + 1 : 0;
    *fits = true;
    glayinline_lay_share_box(&box, &line.measured);
    cursor = br.end;
    if (cursor >= limit || (br.end > 0 && glayinline_lay_ends_line(&p->units[br.end - 1]))) {
      break;
    }
  }
  if (!*fits && have_fallback) {
    lines[n++] = fallback;
    *height = line_height(spec, &fallback.measured);
    *baseline = line_baseline(p, &fallback.measured);
  }
  else if (n == 1) {
    *height = line_height(spec, &lines[0].measured);
    *baseline = line_baseline(p, &lines[0].measured);
  }
  else if (n) {
    LayoutLineState whole = lines[0].measured;

    glayinline_lay_shared_box(p, &box, &whole);
    if (whole.invalid) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line metrics exceed the supported layout range");
    }
    *height = line_height(spec, &whole);
    *baseline = line_baseline(p, &whole);
  }
  *line_count = n;
  return GLAYINLINE_OK;
}

/** Whether the next piece takes no width: a forced break alone, objects of no width. It fits where a band has no width left. */
static bool takes_no_width(const LI_Paragraph * p, LayoutState * state, size_t unit, size_t limit, double top) {
  const BreakResult br = glayinline_lay_break_one_line_to(p, unit, limit, state->allowed, (LI_Room){0, 0}, 0,
      glayinline_lay_hyphenate_ok(p, state->hyphen_run)
          && !(state->no_hyphen && state->no_hyphen[state->line_count]),
      state->cand_at, state->cand_fit);
  const LayoutLineState piece = glayinline_lay_measure_line(p, unit, br.end, (LI_Room){0, 0}, on_step(top), 0, state->ew,
      state->tabadv, state->ruby_reclaim, state->spacing_trim);
  const LI_Band none = {0, 0, on_step(top), 0, 0};

  return !piece.invalid && br.end > unit && line_fits(p, &piece, &none);
}

/**
 * The block position below @p top where the next piece first takes a segment, when the boxes there have no hint to
 * go by: a step at a time, then bisections between the last position that failed and the first that succeeded, down
 * to the lowest one. Success is found by asking the boxes at the height the piece's line would be and comparing
 * each segment's room (less the indent) with the piece's width, which is measured once.
 * @return OK with *found set, or the position left unset when none lies within the limit or the budget is spent.
 */
static GLAYINLINE_Result search_room(const LI_Paragraph * p, LayoutState * state, Meter * meter, LI_Segment * segments,
    size_t capacity, size_t unit, size_t limit, size_t line_base, double top, double * found, bool * have,
    GLAYINLINE_Error * error) {
  const LI_FlowSpec * spec = meter->spec;
  const GFNT_F26Dot6 tab_origin = 0;
  BreakResult br = glayinline_lay_break_one_line_to(p, unit, limit, state->allowed, (LI_Room){0, 0}, tab_origin,
      glayinline_lay_hyphenate_ok(p, state->hyphen_run)
          && !(state->no_hyphen && state->no_hyphen[state->line_count]),
      state->cand_at, state->cand_fit);
  LayoutLineState piece = glayinline_lay_measure_line(p, unit, br.end, (LI_Room){0, 0}, on_step(top), tab_origin, state->ew, state->tabadv,
      state->ruby_reclaim, state->spacing_trim);
  GFNT_F26Dot6 step;
  double lo = top, probe, hint, height;
  size_t count;
  bool exact = false;

  *have = false;
  if (piece.invalid || piece.thickness < 0) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "line metrics exceed the supported layout range");
  }
  height = line_height(spec, &piece);
  step = spec->step > 0 ? spec->step : piece.thickness / 4;
  if (step < 1) {
    step = 1;
  }
  for (probe = top;;) {
    GLAYINLINE_Result r;
    bool takes = false;

    if (probe > top) {
      r = ask(meter, probe, height, segments, capacity, &count, &hint, error);
      if (r != GLAYINLINE_OK) {
        return meter->spent ? GLAYINLINE_OK : r;
      }
      for (size_t i = 0; i < count && !takes; i++) {
        LI_Band band = segment_band(&segments[i], probe);

        takes = glayinline_lay_indent_band(p, line_base, unit, &band) && line_fits(p, &piece, &band);
      }
      if (takes) {
        break;
      }
      lo = probe;
      exact = hint > probe;
      probe = exact ? hint : probe + step > INT32_MAX ? INT32_MAX : probe + step;
    }
    else {
      probe = probe + step > INT32_MAX ? INT32_MAX : probe + step;
    }
    if (probe > spec->block_limit || probe <= lo) {
      return GLAYINLINE_OK;
    }
  }
  if (!exact) {
    // The lowest position that takes it, between the last that did not and this one.
    double hi = probe;

    for (int refine = 0; refine < 14 && hi - lo > 1; refine++) {
      const double mid = lo + (double)((GFNT_F26Dot6)(hi - lo) / 2);
      GLAYINLINE_Result r = ask(meter, mid, height, segments, capacity, &count, &hint, error);
      bool takes = false;

      if (r != GLAYINLINE_OK) {
        return meter->spent ? GLAYINLINE_OK : r;
      }
      for (size_t i = 0; i < count && !takes; i++) {
        LI_Band band = segment_band(&segments[i], mid);

        takes = glayinline_lay_indent_band(p, line_base, unit, &band) && line_fits(p, &piece, &band);
      }
      if (takes) {
        hi = mid;
      }
      else {
        lo = mid;
      }
    }
    probe = hi;
  }
  *found = probe;
  *have = true;
  return GLAYINLINE_OK;
}

/** The anchors of the line box at hand. */
typedef struct {
  size_t lead;     // the first that did not come before everything on the box's first line
  size_t next;     // the next to be met
  size_t wait;     // the first that waits for the line's end, or SIZE_MAX
  bool own;        // something was placed beside the text of this very box, which then stays where it is
  size_t limit;    // where the box's text ends at most: the flow's end, or where the line ended that lost an anchor
  bool whole;      // the text up to `limit` is broken in all of the room, however short of it lines are broken
} BoxAnchors;

/** Where the first piece ends that a line may be broken after at or after unit @p unit, and @p limit at most. */
static size_t piece_end(const LI_Paragraph * p, const LayoutState * state, size_t unit, size_t limit) {
  if (unit >= limit || (unit > 0 && p->units[unit - 1].opportunity)) {
    return unit < limit ? unit : limit;
  }
  return glayinline_lay_break_one_line_to(p, unit, limit, state->allowed, (LI_Room){0, 0}, 0,
      glayinline_lay_hyphenate_ok(p, state->hyphen_run) && !(state->no_hyphen && state->no_hyphen[state->line_count]),
      state->cand_at, state->cand_fit).end;
}

/** Which of a box's lines anchor @p i is on, from line @p k on, or @p filled. */
static size_t anchor_line(const FlowAnchors * a, size_t i, const BoxLine * lines, size_t filled, size_t k) {
  while (k < filled && !glayinline_lay_flow_anchor_on(a, i, lines[k].from, lines[k].to)) {
    k++;
  }
  return k;
}

/**
 * Report the anchors that the box's lines, just laid at @p top in the segments @p raw, have reached. *again says to lay the
 * box again: something was placed beside it, or the lines laid again after that no longer reach an anchor that was,
 * which is dropped; the box then has its room back and still ends where it did.
 */
static GLAYINLINE_Result meet_anchors(const LI_Paragraph * p, LayoutState * state, Meter * meter, const FlowAnchors * a,
    BoxAnchors * box, BoxLine * lines, size_t filled, GFNT_F26Dot6 narrow, size_t line_base, bool fits, double top, double height,
    double tall, LI_Segment * raw, size_t * raw_count, LI_Segment * act, size_t capacity, bool * again, GLAYINLINE_Error * error) {
  const LI_FlowSpec * spec = meter->spec;
  FlowAnchorSum sum = {0};
  size_t summed = SIZE_MAX, k = 0;
  size_t lo = box->lead, hi = box->next;
  GLAYINLINE_Result r;

  *again = false;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;

    if (anchor_line(a, mid, lines, filled, 0) < filled) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  if (lo < box->next) {
    LI_FlowEvent event = {.kind = GLAYINLINE_FLOW_EVENT_DROPPED, .anchor = lo};
    const bool placed = lo < box->wait;

    box->next = lo;
    if (box->wait >= lo) {
      box->wait = SIZE_MAX;
    }
    if ((r = tell(spec, &event)) != GLAYINLINE_OK) {
      return r;
    }
    if (placed) {
      box->limit = lines[filled - 1].to;
      box->whole = false;
      *again = true;
      return GLAYINLINE_OK;
    }
  }
  while (box->next < a->count) {
    LI_FlowEvent event = {.kind = GLAYINLINE_FLOW_EVENT_MET, .anchor = box->next, .top = top, .height = height};
    size_t act_count = 0;
    double hint;

    k = anchor_line(a, box->next, lines, filled, k);
    if (k == filled) {
      break;
    }
    if (box->wait != SIZE_MAX) {
      box->next++;
      continue;
    }
    if (summed != k) {
      memset(&sum, 0, sizeof sum);
      sum.from = sum.at = lines[k].from;
      summed = k;
    }
    event.room = lines[k].band.width;
    event.room_part = lines[k].band.width_part;
    event.used = glayinline_lay_flow_anchor_used(a, box->next, &sum, state->ew, lines[k].measured.hang_from,
        (LI_Room){event.room, event.room_part}, &event.used_part);
    if ((r = tell(spec, &event)) != GLAYINLINE_OK) {
      return r;
    }
    box->next++;
    if (!event.placed) {
      box->wait = event.anchor;
      continue;
    }
    box->own = true;
    if ((r = ask(meter, top, tall, act, capacity, &act_count, &hint, error)) != GLAYINLINE_OK) {
      return r;
    }
    if (same_segments(raw, *raw_count, act, act_count)) {
      continue;
    }
    if (filled == 1 && *raw_count == 1 && act_count == 1) {
      // Text that still fits, or did not before, breaks where it did: only the line's room is another.
      LI_Band band = segment_band(&act[0], top);

      if (!glayinline_lay_indent_band(p, line_base, lines[0].from, &band)) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
            "line indentation exceeds the supported coordinate range");
      }
      LI_Band broken_in = band;
      bool keeps = !fits || line_fits(p, &lines[0].measured, &band);

      broken_in.width = band.width > narrow ? band.width - narrow : 0;
      if (fits && keeps && !box->whole && !line_fits(p, &lines[0].measured, &broken_in)) {
        // The text before what was placed stays: what is after it is broken that much short of the room.
        const size_t end = piece_end(p, state, a->at[event.anchor].unit, lines[0].to);
        bool held = end >= lines[0].to;

        if (!held && end > lines[0].from) {
          const GFNT_F26Dot6 origin = glayinline_lay_tab_origin(p, lines[0].from, band.start, band.width, spec->container);
          const LayoutLineState least = glayinline_lay_measure_line(p, lines[0].from, end, (LI_Room){band.width, band.width_part}, on_step(top),
              origin, state->ew, state->tabadv, state->ruby_reclaim, state->spacing_trim);

          if (!least.invalid && !line_fits(p, &least, &broken_in)) {
            box->limit = end;
            box->whole = true;
          }
        }
        keeps = held;
      }
      if (keeps) {
        raw[0] = act[0];
        lines[0].band = band_segment(&band);
        continue;
      }
    }
    *again = true;
    return GLAYINLINE_OK;
  }
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result flow_once(const LI_Paragraph * p, const LI_FlowSpec * spec, const FlowAnchors * anchors, LayoutState * state,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = state->allocator;
  const size_t capacity = spec->max_segments ? spec->max_segments : 64;
  const uint64_t default_budget = 16u * ((uint64_t)p->unit_count + 1) + 4096;
  Meter meter = {spec, 0, 0, false, false};
  LI_Segment * raw = allocator->calloc_fn(allocator->ctx, 3 * capacity, sizeof *raw);
  LI_Segment * act = raw ? raw + capacity : NULL, * scratch = raw ? raw + 2 * capacity : NULL;
  BoxLine * lines = allocator->calloc_fn(allocator->ctx, capacity, sizeof *lines);
  GLAYINLINE_Result r = GLAYINLINE_OK;
  double top = spec->top;   /* the sum of the boxes' heights, rounded to the grid only where a line is placed on it */
  size_t unit = spec->start_unit;
  const size_t resumed = spec->line_base;   /* the lines the calls before this one placed */
  size_t box = 0, next_anchor = anchors->first;
  FlowGroup * group = state->groups;
  bool trailing_empty = false;
  bool finished = false;

  if (!raw || !lines) {
    allocator->free_fn(allocator->ctx, raw);
    allocator->free_fn(allocator->ctx, lines);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
  }
  meter.budget = spec->max_queries ? spec->max_queries : default_budget;
  if (!spec->max_queries && spec->stop && spec->block_limit < INT32_MAX && spec->block_limit > top) {
    // A tall shape with short text costs the scan of its height (four probes to a step), not the text's length.
    const uint64_t step = spec->step > 0 ? (uint64_t)spec->step : 16u;
    uint64_t scan = 4u * ((uint64_t)((int64_t)spec->block_limit - on_step(top)) / step + 1);

    if (scan > ((uint64_t)1 << 24)) {
      scan = (uint64_t)1 << 24;
    }
    meter.budget += scan;
  }
  meter.budget += 8u * (uint64_t)anchors->count;
  if (anchors->count) {
    LI_FlowEvent event = {.kind = GLAYINLINE_FLOW_EVENT_DROPPED, .anchor = anchors->first};

    if ((r = tell(spec, &event)) != GLAYINLINE_OK) {
      goto out;
    }
  }
  state->line_count = 0;
  state->stopped_by_caller = state->list_left = state->clamped = false;
  state->hyphen_run = spec->hyphenated_before;
  for (size_t i = 0; i < state->group_count; i++) {
    group[i].lines = 0;
    group[i].widest = 0;
    group[i].left = 0;
    group[i].squares = 0;
  }
  if (spec->start_unit >= p->unit_count && spec->start_unit > 0) {
    // Resumed at the end of the text: what is left is the empty line after a forced break that ends it, if one does.
    if (p->unit_count && p->units[p->unit_count - 1].hard) {
      trailing_empty = true;
    }
    else {
      finished = true;
    }
  }
  while (!finished && r == GLAYINLINE_OK) {
    size_t raw_count = 0, act_count = 0, filled = 0;
    double raw_hint = top, act_hint = top, height = 0, tall = 0, asked = 0, baseline = 0, stands = 0;
    LI_Room need = {0, 0};
    size_t retries = 0;
    bool stable = false, have = false, fits = false, again = false, fell = false, kept = false;
    bool asked_width = false, no_width = false;
    bool follows = false;   // the line box was moved with what is beside its text, which is placed before the next move
    BoxAnchors met;

    if (spec->stop && top > spec->block_limit) {
      break;
    }
    // What comes before everything on the line is placed before the line is asked for.
    while (next_anchor < anchors->count && glayinline_lay_flow_anchor_leads(anchors, next_anchor, unit)) {
      LI_FlowEvent event = {.kind = GLAYINLINE_FLOW_EVENT_MET, .anchor = next_anchor, .top = top, .leading = true};

      if ((r = tell(spec, &event)) != GLAYINLINE_OK) {
        goto out;
      }
      next_anchor++;
    }
  begin_again:
    met = (BoxAnchors){next_anchor, next_anchor, SIZE_MAX, false, spec->end_unit, false};
  lay_again:
    for (;;) {
      // Stabilise the box: fill it at one height, ask again at the height it came to, until the answer is the same.
      stable = false;
      retries = 0;
      have = false;
      do {
        bool room = false;

        if (!have) {
          r = ask(&meter, top, 0, raw, capacity, &raw_count, &raw_hint, error);
          if (r != GLAYINLINE_OK) {
            goto out;
          }
          have = true;
          tall = asked = 0;
          fell = kept = false;
        }
        for (size_t i = 0; i < raw_count && !room; i++) {
          LI_Band band = segment_band(&raw[i], top);

          if (!glayinline_lay_indent_band(p, state->line_count + resumed, unit, &band)) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
                "line indentation exceeds the supported coordinate range");
            goto out;
          }
          if (band.width == 0 && !meter.none && !asked_width) {
            asked_width = true;   // once a line, however many bands are full
            no_width = takes_no_width(p, state, unit, spec->end_unit, top);
          }
          room = band.width > 0 || (band.width == 0 && !meter.none && no_width);
        }
        if (!room && raw_hint > top && !met.own) {
          top = raw_hint;
          have = false;
          continue;
        }
        r = fill_box(p, spec, state, raw, raw_count, unit, met.limit, group && !met.whole ? group->narrow : 0, state->line_count + resumed, top, lines, &filled, &height,
            &baseline, &fits, error);
        if (r != GLAYINLINE_OK) {
          goto out;
        }
        need = (LI_Room){0, 0};
        if (!fits && filled) {
          // The indent is part of what the line needs, a hanging one less of it.
          const int64_t whole = (int64_t)lines[0].measured.natural
              + glayinline_lay_line_indent(p, state->line_count + resumed, unit);

          need.width = whole > INT32_MAX ? INT32_MAX : whole > 0 ? (GFNT_F26Dot6)whole : 0;
          if (p->part_sums) {
            // As exact as the room is held to it: a place for less would be refused again.
            const int64_t part = glayinline_lay_whole_rest(p, lines[0].measured.unit_start, lines[0].measured.hang_from,
                lines[0].measured.unit_end), steps = glayinline_lay_part_steps(part);

            need.width = (GFNT_F26Dot6)(whole + steps > INT32_MAX ? INT32_MAX : whole + steps > 0 ? whole + steps : 0);
            need.part = (LI_Part)(part - steps * LI_PART_ONE);
            if (glayinline_lay_line_indented(p, state->line_count + resumed, unit)) {
              need.part += p->options.text_indent_part;
            }
          }
        }
        // A piece that made the line taller and was then without room for it goes on, and what stays is asked for at its own
        // height. Where the piece fits again in the room that has, and so on for ever, or where nothing fitted, the line
        // keeps the room it had at the greatest height.
        kept = kept || !fits || (fell && height > asked);
        fell = fell || height < asked;
        tall = height > tall ? height : tall;
        asked = kept ? tall : height;
        r = ask(&meter, top, asked, act, capacity, &act_count, &act_hint, error);
        if (r != GLAYINLINE_OK) {
          goto out;
        }
        if (same_segments(raw, raw_count, act, act_count)) {
          stable = true;
          act_hint = act_hint > top ? act_hint : raw_hint;
        }
        else if (act_count == 0 && height > 0 && met.own) {
          stable = true;   // its text stays, and overflows
        }
        else if (act_count == 0 && height > 0) {
          // A box as tall as the line has no room here, though a box of no height had: nothing fits at this position.
          stable = true;
          raw_count = 0;
          filled = 0;
          fits = false;
        }
        else {
          memcpy(raw, act, act_count * sizeof *raw);
          raw_count = act_count;
          raw_hint = act_hint;
          have = true;
          if (++retries > meter.budget) {
            break;
          }
        }
      } while (!stable && retries <= meter.budget);
      if (finished) {
        break;
      }
      if (!stable) {
        r = glayinline_error_set(error, GLAYINLINE_ERR_LIMIT, 0, GFNT_GLYPH_NONE,
            "line constraint changed continuously while measuring a line");
        goto out;
      }
      if (fits || met.own) {
        break;
      }
      // Nothing fits at this position.
      if ((r = go_lower(&meter, top, height, need, &act_hint)) != GLAYINLINE_OK) {
        goto out;
      }
      if (act_hint > top) {
        top = act_hint;   // a hint is never past a stopping flow's limit
        continue;
      }
      if (spec->stop) {
        double found = top;
        bool got = false;

        r = search_room(p, state, &meter, scratch, capacity, unit, spec->end_unit, state->line_count + resumed, top, &found, &got,
            error);
        if (r != GLAYINLINE_OK) {
          goto out;
        }
        if (!got) {
          finished = true;
          break;
        }
        top = found;
        continue;
      }
      break;   // making progress: the overflow is taken
    }
    if (finished) {
      break;
    }
    if (spec->snap && filled && !met.own && !follows) {
      if ((r = spec->snap(spec->ctx, top, height, baseline, &stands)) != GLAYINLINE_OK) {
        goto out;
      }
      if (stands > top) {
        top = stands;
        if (spec->stop && top > spec->block_limit) {
          break;
        }
        goto lay_again;
      }
    }
    if ((met.limit == spec->end_unit || met.whole) && next_anchor < anchors->count && filled) {
      r = meet_anchors(p, state, &meter, anchors, &met, lines, filled, group ? group->narrow : 0, state->line_count + resumed, fits, top, height, asked, raw,
          &raw_count, act, capacity, &again, error);
      if (r != GLAYINLINE_OK) {
        goto out;
      }
      if (again) {
        goto lay_again;
      }
    }
    if (spec->snap && filled && (met.own || follows)) {
      // What was placed beside the line has left it other text, whose baseline is elsewhere.
      if ((r = spec->snap(spec->ctx, top, height, baseline, &stands)) != GLAYINLINE_OK) {
        goto out;
      }
      if (stands > top) {
        LI_FlowEvent event = {.kind = GLAYINLINE_FLOW_EVENT_DROPPED, .anchor = next_anchor};

        if (met.next > next_anchor && (r = tell(spec, &event)) != GLAYINLINE_OK) {
          goto out;
        }
        follows = met.own;
        top = stands;
        if (spec->stop && top > spec->block_limit) {
          break;
        }
        goto begin_again;
      }
    }
    top = glayinline_lay_line_place(state, top, height);
    // The box's lines.
    for (size_t k = 0; k < filled; k++) {
      const size_t li = state->line_count++;

      if (li >= p->unit_count + 2) {
        r = glayinline_error_set(error, GLAYINLINE_ERR_INTERNAL, 0, GFNT_GLYPH_NONE, "too many lines");
        goto out;
      }
      if (li < spec->line_end_count && lines[k].from < p->unit_count && unit_byte(p, lines[k].to) != spec->line_ends[li]) {
        state->list_left = true;
      }
      state->starts[li] = lines[k].from;
      state->hyphened[li] = lines[k].hyphen;
      state->hyphen_run = lines[k].hyphen ? state->hyphen_run + 1 : 0;
      state->band_starts[li] = lines[k].band.start;
      state->band_widths[li] = lines[k].band.width;
      state->start_parts[li] = lines[k].band.start_part;
      state->width_parts[li] = lines[k].band.width_part;
      state->line_tops[li] = on_step(top);
      state->top_rests[li] = top - (double)on_step(top);
      state->box_of[li] = box;
      state->seg_of[li] = lines[k].segment;
      if (group && lines[k].from < group->end) {
        const int64_t left = ((int64_t)lines[k].band.width - lines[k].measured.natural) / 8;

        group->lines++;
        group->widest = lines[k].band.width > group->widest ? lines[k].band.width : group->widest;
        group->left += left;
        group->squares += (uint64_t)(left * left);
      }
    }
    box++;
    top += height;
    {
      // The text goes on from the furthest unit any line of the box reached (they lie in the text's order).
      bool empty_line = filled && lines[0].from >= p->unit_count;

      for (size_t k = 0; k < filled; k++) {
        if (lines[k].to > unit) {
          unit = lines[k].to;
        }
      }
      for (size_t i = met.wait; i < met.next; i++) {
        LI_FlowEvent event = {.kind = GLAYINLINE_FLOW_EVENT_BELOW, .anchor = i, .top = top};

        if ((r = tell(spec, &event)) != GLAYINLINE_OK) {
          goto out;
        }
      }
      next_anchor = met.next;
      while (group && group < state->groups + state->group_count - 1 && unit >= group->end) {
        group++;
      }
      if (spec->event) {
        LI_FlowEvent event = {.kind = GLAYINLINE_FLOW_EVENT_LINE_END, .top = top, .box = box,
            .end = p->cp_byte[unit < p->unit_count ? p->units[unit].cp_start : p->length]};

        if ((r = tell(spec, &event)) != GLAYINLINE_OK) {
          goto out;
        }
        if (event.next_top > top) {
          top = event.next_top;
        }
        if (event.stop) {
          state->stopped_by_caller = true;
          break;
        }
      }
      if (empty_line) {
        break;   // the empty line the text ends in: nothing follows it
      }
    }
    if (unit == p->unit_count && p->unit_count && p->units[p->unit_count - 1].hard && !trailing_empty) {
      trailing_empty = true;
    }
    else if (unit >= spec->end_unit) {
      break;
    }
    if (state->line_count >= p->unit_count + 2) {
      break;
    }
  }
  state->next_unit = unit;
  state->stopped_by_budget = meter.spent;
out:
  if (r == GLAYINLINE_ERR_LIMIT && meter.spent) {
    if (spec->stop) {
      state->next_unit = unit;
      state->stopped_by_budget = true;
      r = GLAYINLINE_OK;
    }
    else {
      r = limit_error(error);
    }
  }
  allocator->free_fn(allocator->ctx, raw);
  allocator->free_fn(allocator->ctx, lines);
  return r;
}

/** Whether the flow stopped at the break after its region and `hyphenate-limit-last` reaches that break. */
static bool fragment_last_applies(const LI_Paragraph * p, const LI_FlowSpec * spec, const LayoutState * state) {
  GLAYINLINE_FragmentBreak least;

  switch (p->options.hyphenate_limit_last) {
    case GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS:
    case GLAYINLINE_HYPHENATE_LIMIT_LAST_COLUMN: least = GLAYINLINE_FRAGMENT_COLUMN; break;
    case GLAYINLINE_HYPHENATE_LIMIT_LAST_PAGE: least = GLAYINLINE_FRAGMENT_PAGE; break;
    case GLAYINLINE_HYPHENATE_LIMIT_LAST_SPREAD: least = GLAYINLINE_FRAGMENT_SPREAD; break;
    default: return false;
  }
  return (spec->stop || state->stopped_by_caller) && !state->stopped_by_budget && state->next_unit < spec->end_unit && spec->fragment >= least;
}

size_t glayinline_lay_flow_last_hyphen(const LI_Paragraph * p, const LI_FlowSpec * spec, const LayoutState * state) {
  const size_t n = state->line_count;
  size_t last;

  if (!n) return SIZE_MAX;
  if (fragment_last_applies(p, spec, state)) return state->hyphened[n - 1] ? n - 1 : SIZE_MAX;
  /* `always`: the last full line of the paragraph, where the flow reached its end (a call before may have placed it). */
  if (p->options.hyphenate_limit_last != GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS || spec->end_unit < p->unit_count
      || state->next_unit < p->unit_count) {
    return SIZE_MAX;
  }
  last = n - 1;
  if (state->starts[last] >= p->unit_count) {
    if (!last) return SIZE_MAX;
    last--;
  }
  return last && state->hyphened[last - 1] ? last - 1 : SIZE_MAX;
}

static GLAYINLINE_Result flow_boxes(const LI_Paragraph * p, const LI_FlowSpec * spec, const FlowAnchors * anchors, LayoutState * state,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Result r;

  state->hyphen_run_before = spec->hyphenated_before;
  r = flow_once(p, spec, anchors, state, error);
  state->fragment_last = false;
  /* css-text-4 hyphenate-limit-last: a last line that ends at a hyphenation point is laid again without it, and the
   * flow from it again. Each time the line is a later one (what comes before it is laid as it was), so this ends. */
  while (r == GLAYINLINE_OK && p->options.hyphenate_limit_last != GLAYINLINE_HYPHENATE_LIMIT_LAST_NONE) {
    const size_t line = glayinline_lay_flow_last_hyphen(p, spec, state);

    if (line == SIZE_MAX || (state->no_hyphen && state->no_hyphen[line])) break;
    if (!state->no_hyphen) {
      state->no_hyphen = state->allocator->calloc_fn(state->allocator->ctx, p->unit_count + 2, sizeof *state->no_hyphen);
      if (!state->no_hyphen) {
        return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
      }
    }
    state->no_hyphen[line] = true;
    r = flow_once(p, spec, anchors, state, error);
  }
  if (r == GLAYINLINE_OK) state->fragment_last = fragment_last_applies(p, spec, state);
  return r;
}

/** How uneven the room is that a group's lines leave: its variance, times the square of their number (at most ten). */
static uint64_t group_spread(const FlowGroup * g) {
  return g->lines * g->squares - (uint64_t)(g->left * g->left);
}

/** Whether two lines of the paragraph may differ in height: its text is not all of one height, or it holds objects. */
static bool heights_differ(const LI_Paragraph * p) {
  for (size_t i = 0; i < p->run_count; i++) {
    const PRun * run = &p->runs[i];
    if (run->object || run->inline_ascent != p->runs[0].inline_ascent || run->inline_descent != p->runs[0].inline_descent) return true;
  }
  return false;
}

/** Whether the lines of a flow are to be balanced as they are laid: glayinline_lay_boxes_wrap_optimize() cannot move them. */
static bool balances_laid(const LI_Paragraph * p, const LI_FlowSpec * spec, const LayoutState * state) {
  return state->keep_lines && !state->allowed && !spec->line_end_count && p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE
      && !p->options.max_lines && !p->clamp_unit && !p->ell_box_hi;
}

static GLAYINLINE_Result groups_init(const LI_Paragraph * p, const LI_FlowSpec * spec, LayoutState * state, GLAYINLINE_Error * error) {
  size_t n = 1;

  for (size_t u = spec->start_unit; u < spec->end_unit; u++) n += glayinline_lay_ends_line(&p->units[u]);
  state->groups = state->allocator->calloc_fn(state->allocator->ctx, n, sizeof *state->groups);
  if (!state->groups) return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
  for (size_t u = spec->start_unit; u < spec->end_unit; u++) {
    if (glayinline_lay_ends_line(&p->units[u])) state->groups[state->group_count++].end = u + 1;
  }
  state->groups[state->group_count++].end = spec->end_unit;
  return GLAYINLINE_OK;
}

/**
 * Balance a flow whose anchors move with its lines, just laid greedily: css-text-4 balances "the remaining (empty) space in
 * each line box", which "remains after placing floats". Each forced-break group of two to ten lines is broken short of its
 * room by as much as leaves it as many lines, found by halving; the whole flow is laid for each trial, with every
 * group's at once, since the lines of one may move the floats beside the next. Lines that are not more even than the
 * greedy ones, or not as many once every group is narrowed, are given up for those.
 */
static GLAYINLINE_Result balance_laid(const LI_Paragraph * p, const LI_FlowSpec * spec, const FlowAnchors * anchors,
    LayoutState * state, GLAYINLINE_Error * error) {
  FlowGroup * const groups = state->groups;
  const size_t count = state->group_count;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  bool open = false;

  for (size_t i = 0; i < count; i++) {
    groups[i].greedy_lines = groups[i].lines;
    if (groups[i].lines > 1 && groups[i].lines <= 10) {
      groups[i].greedy_spread = group_spread(&groups[i]);
      groups[i].high = groups[i].widest;
      open = open || groups[i].high > 0;
    }
  }
  if (!open) return GLAYINLINE_OK;
  while (open && r == GLAYINLINE_OK) {
    for (size_t i = 0; i < count; i++) {
      groups[i].narrow = (GFNT_F26Dot6)(groups[i].low + (groups[i].high - groups[i].low + 1) / 2);
    }
    r = flow_boxes(p, spec, anchors, state, error);
    open = false;
    for (size_t i = 0; i < count; i++) {
      FlowGroup * g = &groups[i];

      if (g->low >= g->high) continue;
      if (g->lines == g->greedy_lines) g->low = g->narrow;
      else g->high = (int64_t)g->narrow - 1;
      open = open || g->low < g->high;
    }
  }
  for (int again = 0;; again++) {
    bool good = r == GLAYINLINE_OK, same = true;

    if (r != GLAYINLINE_OK && r != GLAYINLINE_ERR_LIMIT) return r;
    for (size_t i = 0; i < count; i++) groups[i].narrow = good && again < 3 ? (GFNT_F26Dot6)groups[i].low : 0;
    // (With nothing narrowed this is the greedy flow, which has been laid once and is the answer whatever it says.)
    const bool last = !good || again >= 3;
    r = flow_boxes(p, spec, anchors, state, error);
    if (last) return r;
    if (r != GLAYINLINE_OK) continue;
    for (size_t i = 0; i < count; i++) same = same && groups[i].lines == groups[i].greedy_lines;
    for (size_t i = 0; i < count; i++) {
      if (groups[i].low && (!same || group_spread(&groups[i]) >= groups[i].greedy_spread)) {
        groups[i].low = 0;
        good = false;
      }
    }
    if (good) return r;
  }
}

GLAYINLINE_Result glayinline_lay_flow_boxes(const LI_Paragraph * p, const LI_FlowSpec * spec, LayoutState * state,
    GLAYINLINE_Error * error) {
  FlowAnchors anchors;
  GLAYINLINE_Result r = glayinline_lay_flow_anchors_init(&anchors, p, spec, error);

  if (r != GLAYINLINE_OK) return r;
  state->line_base = spec->line_base;
  state->keep_lines = spec->snap || !glayinline_lay_flow_anchors_lead(&anchors)
      /* Lines of differing heights: balancing may give a box another height, which only laying the flow again can do. */
      || (spec->balance_heights && p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE && !p->options.max_lines
          && !p->clamp_unit && !p->ell_box_hi && heights_differ(p));
  if (balances_laid(p, spec, state)) r = groups_init(p, spec, state, error);
  if (r == GLAYINLINE_OK) r = flow_boxes(p, spec, &anchors, state, error);
  if (r == GLAYINLINE_OK && state->groups && !state->stopped_by_budget && state->next_unit >= spec->end_unit) {
    r = balance_laid(p, spec, &anchors, state, error);
  }
  glayinline_lay_flow_anchors_free(&anchors);
  return r;
}
