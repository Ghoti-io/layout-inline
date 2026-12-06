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
 * The text-wrap optimiser for flow layouts.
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

#define FLOW_WRAP_LINES_MAX 10
#define FLOW_AVOID_CALLBACK_LIMIT 512

/**
 * The places of a group's lines in a flow of boxes, which are already chosen: each line keeps its segment and its
 * box's block position, and a box keeps its height, so no box is asked for again.
 */
typedef struct {
  GFNT_F26Dot6 x[FLOW_WRAP_LINES_MAX], width[FLOW_WRAP_LINES_MAX], top[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 box_height[FLOW_WRAP_LINES_MAX];  ///< The height of the box the line is in.
  size_t box[FLOW_WRAP_LINES_MAX];               ///< Which box: lines of one box share the number.
} FlowSlots;

typedef struct {
  const LI_Paragraph * paragraph;
  const LI_LineConstraint * constraint;
  const FlowSlots * slots;                       ///< Set for a flow of boxes; then no callback is called.
  GFNT_F26Dot6 path_box_max[FLOW_WRAP_LINES_MAX];
  LayoutState * state;
  size_t group_end, first_line, target_lines;
  size_t nodes, node_limit, callback_calls, callback_limit;
  size_t path_starts[FLOW_WRAP_LINES_MAX + 1];
  bool path_hyphened[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 path_starts_x[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 path_widths[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 path_tops[FLOW_WRAP_LINES_MAX];
  int64_t path_advances[FLOW_WRAP_LINES_MAX];
  size_t best_starts[FLOW_WRAP_LINES_MAX + 1];
  bool best_hyphened[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 best_starts_x[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 best_widths[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 best_tops[FLOW_WRAP_LINES_MAX];
  uint64_t best_score;
  GFNT_F26Dot6 best_end_top;
  bool found, exhausted;
} FlowWrapSearch;

static bool flow_band_valid(const LI_Band * band) {
  return band->width >= 0 && band->next_top >= 0
      && (int64_t)band->start + band->width <= INT32_MAX;
}

/** Measure a candidate against the callback's actual-height band, retrying changed bands. */
static bool flow_wrap_measure(FlowWrapSearch * search, size_t start, size_t end,
    bool hyphenated, size_t line, GFNT_F26Dot6 top, GFNT_F26Dot6 * out_top,
    LI_Band * out_band,
    LayoutLineState * out_measure, int64_t * out_advance) {
  const LI_Paragraph * p = search->paragraph;
  LI_Band raw = {0}, band = {0};
  GLAYINLINE_Result result;
  size_t retry_limit = p->unit_count > (SIZE_MAX - 16) / 2
      ? SIZE_MAX : p->unit_count * 2 + 16;

  if (++search->callback_calls > search->callback_limit) {
    search->exhausted = true;
    return false;
  }
  result = search->constraint->band(search->constraint->ctx, top, 0, &raw);
  if (result != GLAYINLINE_OK || !flow_band_valid(&raw)) return false;
  for (size_t retry = 0; retry <= retry_limit; retry++) {
    LayoutLineState measured;
    GFNT_F26Dot6 tab_origin;
    LI_Band actual = {0};

    band = raw;
    if (!glayinline_lay_indent_band(p, line, start, &band)) return false;
    if (!band.width && band.next_top > top) {
      top = band.next_top;
      raw = (LI_Band){0};
      if (++search->callback_calls > search->callback_limit) {
        search->exhausted = true;
        return false;
      }
      result = search->constraint->band(search->constraint->ctx, top, 0, &raw);
      if (result != GLAYINLINE_OK || !flow_band_valid(&raw)) return false;
      continue;
    }
    tab_origin = p->options.tabs_from_container ? band.start : 0;
    measured = glayinline_lay_measure_line(p, start, end, band.width, top, tab_origin,
        search->state->ew, search->state->tabadv, search->state->ruby_reclaim,
        search->state->spacing_trim);
    if (measured.invalid || measured.thickness < 0
        || top > INT32_MAX - measured.thickness) return false;
    if (++search->callback_calls > search->callback_limit) {
      search->exhausted = true;
      return false;
    }
    result = search->constraint->band(search->constraint->ctx, top,
        measured.thickness, &actual);
    if (result != GLAYINLINE_OK || !flow_band_valid(&actual)) return false;
    if (actual.start == raw.start && actual.width == raw.width) {
      band = actual;
      if (!glayinline_lay_indent_band(p, line, start, &band)) return false;
      /* The tab origin can differ when the callback changes the band. */
      tab_origin = p->options.tabs_from_container ? band.start : 0;
      measured = glayinline_lay_measure_line(p, start, end, band.width, top, tab_origin,
          search->state->ew, search->state->tabadv, search->state->ruby_reclaim,
          search->state->spacing_trim);
      if (measured.invalid || measured.thickness < 0
          || top > INT32_MAX - measured.thickness) return false;
      int64_t advance = measured.natural;
      if (hyphenated && end > start && p->units[end - 1].hyphen) {
        advance += p->hyphen_width[p->runs[p->units[end - 1].run].span];
      }
      if (advance > band.width && band.next_top > top) {
        top = band.next_top;
        if (++search->callback_calls > search->callback_limit) {
          search->exhausted = true;
          return false;
        }
        result = search->constraint->band(search->constraint->ctx, top, 0, &raw);
        if (result != GLAYINLINE_OK || !flow_band_valid(&raw)) return false;
        continue;
      }
      if (advance > band.width) {
        for (size_t i = start; i + 1 < end; i++) {
          if (p->units[i].opportunity) return false;
        }
      }
      *out_top = top;
      *out_band = band;
      *out_measure = measured;
      *out_advance = advance;
      return true;
    }
    raw = actual;
  }
  return false;
}

/** Measure a candidate line in the place a flow of boxes gave its slot; false when it does not fit there. */
static bool boxes_wrap_measure(const FlowWrapSearch * search, size_t start, size_t end, bool hyphenated, size_t slot,
    LayoutLineState * out_measure, int64_t * out_advance) {
  const LI_Paragraph * p = search->paragraph;
  const FlowSlots * slots = search->slots;
  LayoutLineState measured = glayinline_lay_measure_line(p, start, end, slots->width[slot], slots->top[slot],
      p->options.tabs_from_container ? slots->x[slot] : 0, search->state->ew, search->state->tabadv,
      search->state->ruby_reclaim, search->state->spacing_trim);
  int64_t advance;

  if (measured.invalid || measured.thickness < 0) return false;
  advance = measured.natural;
  if (hyphenated && end > start && p->units[end - 1].hyphen) {
    advance += p->hyphen_width[p->runs[p->units[end - 1].run].span];
  }
  *out_measure = measured;
  *out_advance = advance;
  return advance <= slots->width[slot];
}

/**
 * How uneven a group's lines are: the variance of their advances, or for `balance` that of the space left in each line
 * (its room less its advance), which differs where the lines have unequal room (an indent, boxes of other widths).
 */
static uint64_t flow_wrap_score(const LI_Paragraph * p, const int64_t * advances, const int64_t * room, size_t count) {
  int64_t scaled[FLOW_WRAP_LINES_MAX], total = 0, largest = 0;
  uint64_t score = 0;
  const bool space_left = p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE;

  for (size_t i = 0; i < count; i++) {
    scaled[i] = space_left ? room[i] - advances[i] : advances[i];
    if (scaled[i] > largest) largest = scaled[i];
  }
  while (largest > INT64_C(900000000)) {
    largest >>= 1;
    for (size_t i = 0; i < count; i++) scaled[i] >>= 1;
  }
  for (size_t i = 0; i < count; i++) total += scaled[i];
  const int64_t average = total / (int64_t)count;
  for (size_t i = 0; i < count; i++) {
    int64_t delta = scaled[i] - average;
    if (delta < 0) delta = -delta;
    score += (uint64_t)(delta * delta);
  }
  return score;
}

static void flow_wrap_search_lines(FlowWrapSearch * search, size_t start,
    size_t slot, GFNT_F26Dot6 top) {
  const LI_Paragraph * p = search->paragraph;
  const size_t left = search->target_lines - slot;

  if (search->exhausted || ++search->nodes > search->node_limit) {
    search->exhausted = true;
    return;
  }
  if (slot == search->target_lines) {
    if (start != search->group_end) return;
    int64_t room[FLOW_WRAP_LINES_MAX];
    for (size_t i = 0; i < search->target_lines; i++) room[i] = search->path_widths[i];
    uint64_t score = flow_wrap_score(p, search->path_advances, room, search->target_lines);
    /* Equally even: for balance the later, which has the earlier lines the longer. */
    if (!search->found || score < search->best_score
        || (score == search->best_score && p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE)) {
      search->found = true;
      search->best_score = score;
      search->best_end_top = top;
      memcpy(search->best_starts, search->path_starts,
          (search->target_lines + 1) * sizeof search->best_starts[0]);
      memcpy(search->best_hyphened, search->path_hyphened,
          search->target_lines * sizeof search->best_hyphened[0]);
      memcpy(search->best_starts_x, search->path_starts_x,
          search->target_lines * sizeof search->best_starts_x[0]);
      memcpy(search->best_widths, search->path_widths,
          search->target_lines * sizeof search->best_widths[0]);
      memcpy(search->best_tops, search->path_tops,
          search->target_lines * sizeof search->best_tops[0]);
    }
    return;
  }
  if (start >= search->group_end || search->group_end - start < left) return;

  const size_t last_end = left == 1 ? search->group_end : search->group_end - (left - 1);
  bool has_preferred = false;
  if (p->options.word_break == GLAYINLINE_WORD_BREAK_AUTO_PHRASE && left > 1) {
    for (size_t i = start; i + 1 < search->group_end; i++) {
      if (p->units[i].opportunity
          && glayinline_lay_phrase_score_at(p, start, i + 1, last_end, 0) > 0) {
        has_preferred = true;
        break;
      }
    }
  }
  const size_t first_end = start + 1;
  for (size_t end = first_end; end <= last_end && !search->exhausted; end++) {
    bool hyphenated;
    LI_Band band = {0};
    LayoutLineState measured = {0};
    int64_t advance = 0;

    if (left > 1) {
      const Unit * boundary = &p->units[end - 1];
      if (boundary->hard) break;
      if (!boundary->opportunity
          || (has_preferred && glayinline_lay_phrase_score_at(p, start, end, last_end, 0) <= 0)) continue;
    }
    hyphenated = left > 1 && p->units[end - 1].hyphen;
    if (search->slots) {
      const FlowSlots * slots = search->slots;
      int64_t advance;
      GFNT_F26Dot6 box_max;

      if (!boxes_wrap_measure(search, start, end, hyphenated, slot, &measured, &advance)
          || measured.thickness > slots->box_height[slot]) continue;
      /* A box must come to the height it had, or the boxes below it would have to be asked for again. */
      box_max = slot && slots->box[slot - 1] == slots->box[slot] && search->path_box_max[slot - 1] > measured.thickness
          ? search->path_box_max[slot - 1] : measured.thickness;
      if ((slot + 1 == search->target_lines || slots->box[slot + 1] != slots->box[slot])
          && box_max != slots->box_height[slot]) continue;
      search->path_box_max[slot] = box_max;
      search->path_starts[slot] = start;
      search->path_hyphened[slot] = hyphenated;
      search->path_starts_x[slot] = slots->x[slot];
      search->path_widths[slot] = slots->width[slot];
      search->path_tops[slot] = slots->top[slot];
      search->path_advances[slot] = advance;
      search->path_starts[slot + 1] = end;
      flow_wrap_search_lines(search, end, slot + 1, top);
      continue;
    }
    if (!flow_wrap_measure(search, start, end, hyphenated,
            search->first_line + slot, top, &search->path_tops[slot],
            &band, &measured, &advance)) {
      if (search->exhausted) break;
      continue;
    }
    search->path_starts[slot] = start;
    search->path_hyphened[slot] = hyphenated;
    search->path_starts_x[slot] = band.start;
    search->path_widths[slot] = band.width;
    search->path_advances[slot] = advance;
    search->path_starts[slot + 1] = end;
    if (search->path_tops[slot] > INT32_MAX - measured.thickness) continue;
    flow_wrap_search_lines(search, end, slot + 1,
        (GFNT_F26Dot6)(search->path_tops[slot] + measured.thickness));
  }
}

/** Optimize stable flow groups without changing their greedy line count or forced breaks. */
void glayinline_lay_flow_wrap_optimize(const LI_Paragraph * p,
    const LI_LineConstraint * constraint, LayoutState * state) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  const size_t count = state->line_count;
  size_t * old_starts = NULL;
  bool * old_hyphened = NULL;
  GFNT_F26Dot6 * old_band_starts = NULL, * old_band_widths = NULL, * old_tops = NULL;
  bool changed = false, failed = false;
  size_t first_line = 0, group_start = 0;

  if ((p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_BALANCE
          && p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_PRETTY)
      || count < 2) return;
  old_starts = allocator->calloc_fn(allocator->ctx, count + 1, sizeof *old_starts);
  old_hyphened = allocator->calloc_fn(allocator->ctx, count, sizeof *old_hyphened);
  old_band_starts = allocator->calloc_fn(allocator->ctx, count, sizeof *old_band_starts);
  old_band_widths = allocator->calloc_fn(allocator->ctx, count, sizeof *old_band_widths);
  old_tops = allocator->calloc_fn(allocator->ctx, count, sizeof *old_tops);
  if (!old_starts || !old_hyphened || !old_band_starts || !old_band_widths || !old_tops) {
    failed = true;
    goto done;
  }
  memcpy(old_starts, state->starts, (count + 1) * sizeof *old_starts);
  memcpy(old_hyphened, state->hyphened, count * sizeof *old_hyphened);
  memcpy(old_band_starts, state->band_starts, count * sizeof *old_band_starts);
  memcpy(old_band_widths, state->band_widths, count * sizeof *old_band_widths);
  memcpy(old_tops, state->line_tops, count * sizeof *old_tops);

  while (group_start < p->unit_count) {
    size_t group_end = group_start, after_group = first_line;
    size_t group_lines;
    GFNT_F26Dot6 group_top;
    FlowWrapSearch search = {0};

    while (group_end < p->unit_count && !p->units[group_end].hard) group_end++;
    if (group_end < p->unit_count) group_end++;
    while (after_group < count && old_starts[after_group] < group_end) after_group++;
    group_lines = after_group - first_line;
    if (!group_lines || group_lines > FLOW_WRAP_LINES_MAX) {
      /* A changed earlier group's height would invalidate these fixed greedy lines. */
      if (changed && after_group < count && state->line_tops[after_group] != old_tops[after_group]) {
        failed = true;
        break;
      }
      group_start = group_end;
      first_line = after_group;
      continue;
    }
    group_top = first_line ? state->line_tops[first_line] : state->line_tops[0];
    search.paragraph = p;
    search.constraint = constraint;
    search.state = state;
    search.group_end = group_end;
    search.first_line = first_line;
    search.target_lines = group_lines;
    search.node_limit = p->unit_count > 308 ? 20000 : p->unit_count * 64 + 256;
    if (search.node_limit > 20000) search.node_limit = 20000;
    search.callback_limit = search.node_limit > SIZE_MAX / 16
        ? SIZE_MAX : search.node_limit * 16;
    int64_t old_advances[FLOW_WRAP_LINES_MAX], old_room[FLOW_WRAP_LINES_MAX];
    bool old_measurable = true;
    for (size_t i = 0; i < group_lines; i++) {
      LI_Band band = {0};
      LayoutLineState measured = {0};
      GFNT_F26Dot6 measured_old_top = old_tops[first_line + i];
      if (!flow_wrap_measure(&search, old_starts[first_line + i],
              old_starts[first_line + i + 1], old_hyphened[first_line + i],
              first_line + i, old_tops[first_line + i], &measured_old_top,
              &band, &measured, &old_advances[i])) {
        old_measurable = false;
        break;
      }
      old_room[i] = band.width;
      if (measured_old_top != old_tops[first_line + i]) {
        old_measurable = false;
        break;
      }
    }
    if (old_measurable) {
      flow_wrap_search_lines(&search, group_start, 0, group_top);
      /* If the bounded search did not finish, keep the stable greedy result. */
      if (search.exhausted) search.found = false;
    }
    if (search.found) {
      bool applied = false;
      uint64_t old_score = flow_wrap_score(p, old_advances, old_room, group_lines);
      if (search.best_score < old_score) {
        for (size_t i = 0; i < group_lines; i++) {
          state->starts[first_line + i] = search.best_starts[i];
          state->hyphened[first_line + i] = search.best_hyphened[i];
          state->band_starts[first_line + i] = search.best_starts_x[i];
          state->band_widths[first_line + i] = search.best_widths[i];
          state->line_tops[first_line + i] = search.best_tops[i];
        }
        state->starts[after_group] = group_end;
        changed = true;
        applied = true;
      }
      if (applied && after_group < count
          && search.best_end_top != old_tops[after_group]) {
        failed = true;
        break;
      }
    }
    else if (changed) {
      failed = true;
      break;
    }
    group_start = group_end;
    first_line = after_group;
  }
  if (failed) {
    memcpy(state->starts, old_starts, (count + 1) * sizeof *old_starts);
    memcpy(state->hyphened, old_hyphened, count * sizeof *old_hyphened);
    memcpy(state->band_starts, old_band_starts, count * sizeof *old_band_starts);
    memcpy(state->band_widths, old_band_widths, count * sizeof *old_band_widths);
    memcpy(state->line_tops, old_tops, count * sizeof *old_tops);
  }
done:
  allocator->free_fn(allocator->ctx, old_starts);
  allocator->free_fn(allocator->ctx, old_hyphened);
  allocator->free_fn(allocator->ctx, old_band_starts);
  allocator->free_fn(allocator->ctx, old_band_widths);
  allocator->free_fn(allocator->ctx, old_tops);
}

/** Apply the whitespace-only last-line move using the callback band at each candidate height. */
void glayinline_lay_flow_avoid_short_last_line(const LI_Paragraph * p,
    const LI_LineConstraint * constraint, LayoutState * state) {
  size_t group_start = 0, first_line = 0;
  FlowWrapSearch measure_search = {0};

  if (p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE
      || state->line_count < 2) return;
  measure_search.paragraph = p;
  measure_search.constraint = constraint;
  measure_search.state = state;
  measure_search.callback_limit = FLOW_AVOID_CALLBACK_LIMIT;
  while (group_start < p->unit_count && !measure_search.exhausted) {
    size_t group_end = group_start, after_group = first_line;
    while (group_end < p->unit_count && !p->units[group_end].hard) group_end++;
    if (group_end < p->unit_count) group_end++;
    while (after_group < state->line_count && state->starts[after_group] < group_end) after_group++;
    if (after_group - first_line >= 2) {
      const size_t last = after_group - 1, previous = last - 1;
      const size_t previous_start = state->starts[previous];
      const size_t last_start = state->starts[last];
      LI_Band old_last_band = {0};
      LayoutLineState old_last_measure = {0};
      int64_t old_last_advance = 0;
      GFNT_F26Dot6 old_last_top = state->line_tops[last];

      if (flow_wrap_measure(&measure_search, last_start, group_end,
              state->hyphened[last], last, state->line_tops[last], &old_last_top,
              &old_last_band,
              &old_last_measure, &old_last_advance)
          && old_last_band.width > 0
          && old_last_advance < old_last_band.width / 3) {
        size_t best_boundary = 0;
        int64_t best_advance = INT64_MAX;
        LI_Band best_previous_band = {0}, best_last_band = {0};
        LayoutLineState best_last_measure = {0};
        GFNT_F26Dot6 best_previous_top = 0, best_last_top = 0;

        for (size_t boundary = last_start; boundary > previous_start + 1
                && !measure_search.exhausted;) {
          LI_Band previous_band = {0}, last_band = {0};
          LayoutLineState previous_measure = {0}, last_measure = {0};
          int64_t previous_advance = 0, last_advance = 0;
          GFNT_F26Dot6 new_previous_top = state->line_tops[previous];
          GFNT_F26Dot6 measured_last_top = 0;
          boundary--;
          if (!p->units[boundary - 1].opportunity || !p->units[boundary - 1].space) continue;
          if (!flow_wrap_measure(&measure_search, previous_start, boundary,
                  p->units[boundary - 1].hyphen, previous,
                  state->line_tops[previous], &new_previous_top,
                  &previous_band, &previous_measure,
                  &previous_advance)
              || previous_advance > previous_band.width) continue;
          const int64_t new_last_top64 = (int64_t)new_previous_top
              + previous_measure.thickness;
          if (new_last_top64 > INT32_MAX) continue;
          GFNT_F26Dot6 new_last_top = (GFNT_F26Dot6)new_last_top64;
          if (!flow_wrap_measure(&measure_search, boundary, group_end, false, last,
                  new_last_top, &measured_last_top,
                  &last_band, &last_measure, &last_advance)
              || last_advance > last_band.width
              || last_advance < last_band.width / 3
              || last_advance <= old_last_advance) continue;
          if (last_advance < best_advance) {
            best_boundary = boundary;
            best_advance = last_advance;
            best_previous_band = previous_band;
            best_last_band = last_band;
            best_last_measure = last_measure;
            best_previous_top = new_previous_top;
            best_last_top = measured_last_top;
          }
        }
        if (best_boundary && !measure_search.exhausted) {
          const int64_t after_group_top = (int64_t)best_last_top
              + best_last_measure.thickness;
          if (after_group == state->line_count || after_group_top == state->line_tops[after_group]) {
            state->starts[last] = best_boundary;
            state->hyphened[previous] = p->units[best_boundary - 1].hyphen;
            state->hyphened[last] = false;
            state->band_starts[previous] = best_previous_band.start;
            state->band_widths[previous] = best_previous_band.width;
            state->line_tops[previous] = best_previous_top;
            state->band_starts[last] = best_last_band.start;
            state->band_widths[last] = best_last_band.width;
            state->line_tops[last] = best_last_top;
          }
        }
      }
    }
    group_start = group_end;
    first_line = after_group;
  }
}

/** The place of a group's lines in a flow of boxes, for the balance optimum. */
typedef struct {
  const FlowWrapSearch * search;
  GFNT_F26Dot6 widest;  ///< The widest slot of the group.
} BoxesPlace;

static BalanceVerdict boxes_line_fits(void * ctx, size_t slot, size_t start, size_t end, bool hyphenated,
    int64_t * width) {
  const BoxesPlace * place = ctx;
  const FlowSlots * slots = place->search->slots;
  LayoutLineState measured = {0};
  int64_t advance = -1;

  if (!boxes_wrap_measure(place->search, start, end, hyphenated, slot, &measured, &advance)) {
    *width = advance + ((int64_t)place->widest - slots->width[slot]);
    return advance > slots->width[slot] ? BALANCE_TOO_WIDE : BALANCE_UNUSABLE;
  }
  /* The space left in the line is what is balanced; a narrower slot is reported as wider by what it lacks. */
  *width = advance + ((int64_t)place->widest - slots->width[slot]);
  /* That each box reaches the height it had is checked over the whole group, by boxes_heights_kept(). */
  return BALANCE_FITS;
}

/** The lines the greedy breaking makes of the group at the slots' widths less `narrow`; SIZE_MAX when it needs more than the slots. */
static size_t boxes_greedy_count(const FlowWrapSearch * search, size_t start, int64_t narrow, size_t * bounds,
    bool * hyphens) {
  const LI_Paragraph * p = search->paragraph;
  const FlowSlots * slots = search->slots;
  size_t cursor = start;

  for (size_t slot = 0; slot < search->target_lines; slot++) {
    BreakResult line;
    const int64_t width = (int64_t)slots->width[slot] - narrow;

    if (cursor >= search->group_end) return SIZE_MAX;  /* A narrower measure never makes fewer lines. */
    if (width < 0) return SIZE_MAX;  /* Not a width to ask the breaker for (it would say the same, by overflowing). */
    line = glayinline_lay_break_one_line(p, cursor, (GFNT_F26Dot6)width,
        p->options.tabs_from_container ? slots->x[slot] : 0, search->state->cand_at, search->state->cand_fit);
    if (line.end <= cursor || line.end > search->group_end) return SIZE_MAX;
    bounds[slot] = cursor;
    hyphens[slot] = line.hyphen;
    cursor = line.end;
  }
  return cursor == search->group_end ? search->target_lines : SIZE_MAX;
}

/**
 * The lines of a group at the narrowest measure that keeps its line count, broken greedily there. Both pinned browsers
 * break what is left of a paragraph this way once a first line has been taken from it (a `::first-line` of another size:
 * 22 words at 39 letters under it are 3/7/7/5, where the paragraph by itself is 8/7/7), so a flow resumed inside a group
 * is broken so, and the same flow from the group's start is broken as Chromium breaks a paragraph by itself.
 */
static bool boxes_narrowest_measure(const FlowWrapSearch * search, size_t start, size_t * bounds, bool * hyphens) {
  const FlowSlots * slots = search->slots;
  /* A measure that leaves a slot no room is one no line fits, and the count there is not the group's. */
  int64_t low = 0, high = slots->width[0];

  while (low < high) {
    const int64_t middle = low + (high - low + 1) / 2;
    if (boxes_greedy_count(search, start, middle, bounds, hyphens) == search->target_lines) low = middle;
    else high = middle - 1;
  }
  return boxes_greedy_count(search, start, low, bounds, hyphens) == search->target_lines;
}

/**
 * Whether the lines of a group, as chosen, leave every box the height it had: a box must come to the height it had, or
 * the boxes below it would have to be asked for again.
 */
static bool boxes_heights_kept(const FlowWrapSearch * search, const size_t * starts, const bool * hyphened) {
  const FlowSlots * slots = search->slots;
  const size_t count = search->target_lines;
  GFNT_F26Dot6 reached[FLOW_WRAP_LINES_MAX];

  for (size_t i = 0; i < count; i++) {
    LayoutLineState measured = {0};
    int64_t advance;
    const size_t end = i + 1 < count ? starts[i + 1] : search->group_end;

    if (!boxes_wrap_measure(search, starts[i], end, hyphened[i], i, &measured, &advance)) return false;
    reached[i] = measured.thickness;
  }
  for (size_t i = 0; i < count; i++) {
    GFNT_F26Dot6 box_max = 0;
    for (size_t j = 0; j < count; j++) {
      if (slots->box[j] == slots->box[i] && reached[j] > box_max) box_max = reached[j];
    }
    if (box_max != slots->box_height[i]) return false;
  }
  return true;
}

/** Balance and pretty-wrap the lines of a flow of boxes, each line staying in the segment it was laid in. */
void glayinline_lay_boxes_wrap_optimize(const LI_Paragraph * p, LayoutState * state) {
  const size_t count = state->line_count;
  size_t first_line = 0, group_start = 0;

  if ((p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_BALANCE
          && p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_PRETTY)
      || count < 2) return;
  while (group_start < p->unit_count && first_line < count) {
    size_t group_end = group_start, after_group = first_line, group_lines;
    FlowWrapSearch search = {0};
    FlowSlots slots = {0};
    int64_t old_advances[FLOW_WRAP_LINES_MAX], slots_room[FLOW_WRAP_LINES_MAX];
    bool usable = true;

    while (group_end < p->unit_count && !p->units[group_end].hard) group_end++;
    if (group_end < p->unit_count) group_end++;
    while (after_group < count && state->starts[after_group] < group_end) after_group++;
    group_lines = after_group - first_line;
    /* A group too long to search keeps its greedy lines; one the flow stopped inside is not covered by any other. */
    if (!group_lines || group_lines > FLOW_WRAP_LINES_MAX) {
      group_start = group_end;
      first_line = after_group;
      continue;
    }
    search.paragraph = p;
    search.state = state;
    search.slots = &slots;
    search.group_end = group_end;
    search.first_line = first_line;
    search.target_lines = group_lines;
    search.node_limit = p->unit_count > 308 ? 20000 : p->unit_count * 64 + 256;
    if (search.node_limit > 20000) search.node_limit = 20000;
    for (size_t i = 0; i < group_lines; i++) {
      slots.x[i] = state->band_starts[first_line + i];
      slots.width[i] = state->band_widths[first_line + i];
      slots.top[i] = state->line_tops[first_line + i];
      slots.box[i] = state->box_of[first_line + i];
      slots_room[i] = slots.width[i];
    }
    for (size_t i = 0; i < group_lines && usable; i++) {
      LayoutLineState measured = {0};

      /* The greedy lines are the baseline: one that overflows its segment is not something to compare with. */
      if (!boxes_wrap_measure(&search, state->starts[first_line + i], state->starts[first_line + i + 1],
              state->hyphened[first_line + i], i, &measured, &old_advances[i])) {
        usable = false;
        break;
      }
      for (size_t j = 0; j < group_lines; j++) {
        if (slots.box[j] == slots.box[i] && measured.thickness > slots.box_height[j]) {
          slots.box_height[j] = measured.thickness;
        }
      }
    }
    if (usable && p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE
        && p->options.word_break != GLAYINLINE_WORD_BREAK_AUTO_PHRASE) {
      /* The optimum is found by dynamic programming, with no node budget to spend, unless it breaks a box's height. */
      BoxesPlace place = {&search, 0};
      size_t bounds[FLOW_WRAP_LINES_MAX + 1];
      bool hyphens[FLOW_WRAP_LINES_MAX];

      memcpy(bounds, state->starts + first_line, group_lines * sizeof bounds[0]);
      memcpy(hyphens, state->hyphened + first_line, group_lines * sizeof hyphens[0]);
      for (size_t i = 0; i < group_lines; i++) if (slots.width[i] > place.widest) place.widest = slots.width[i];
      const bool resumed = state->starts[first_line] > group_start;
      if ((resumed ? boxes_narrowest_measure(&search, state->starts[first_line], bounds, hyphens)
                   : glayinline_lay_balance_optimum(p, state->starts[first_line], group_end, group_lines,
                         boxes_line_fits, &place, bounds, hyphens))
          && boxes_heights_kept(&search, bounds, hyphens)) {
        for (size_t i = 0; i < group_lines; i++) {
          state->starts[first_line + i] = bounds[i];
          state->hyphened[first_line + i] = hyphens[i];
        }
        usable = false;  /* done: the search below is for the groups this one could not settle */
      }
    }
    if (usable) {
      flow_wrap_search_lines(&search, state->starts[first_line], 0, 0);
      if (!search.exhausted && search.found && search.best_score < flow_wrap_score(p, old_advances, slots_room, group_lines)) {
        for (size_t i = 0; i < group_lines; i++) {
          state->starts[first_line + i] = search.best_starts[i];
          state->hyphened[first_line + i] = search.best_hyphened[i];
        }
      }
    }
    group_start = group_end;
    first_line = after_group;
  }
}
