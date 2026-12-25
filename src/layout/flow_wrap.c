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
  LI_Part width_part[FLOW_WRAP_LINES_MAX];       ///< What the width leaves out.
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
  size_t run_before;    ///< Successive hyphenated lines before the group's first (hyphenate-limit-lines).
  bool ends_paragraph;  ///< The group's last line is the paragraph's (hyphenate-limit-last: always).
  size_t nodes, node_limit, callback_calls, callback_limit;
  size_t path_starts[FLOW_WRAP_LINES_MAX + 1];
  bool path_hyphened[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 path_starts_x[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 path_widths[FLOW_WRAP_LINES_MAX];
  LI_Part path_start_parts[FLOW_WRAP_LINES_MAX], path_width_parts[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 path_tops[FLOW_WRAP_LINES_MAX];
  int64_t path_advances[FLOW_WRAP_LINES_MAX];
  size_t best_starts[FLOW_WRAP_LINES_MAX + 1];
  bool best_hyphened[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 best_starts_x[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 best_widths[FLOW_WRAP_LINES_MAX];
  LI_Part best_start_parts[FLOW_WRAP_LINES_MAX], best_width_parts[FLOW_WRAP_LINES_MAX];
  GFNT_F26Dot6 best_tops[FLOW_WRAP_LINES_MAX];
  uint64_t best_score;
  GFNT_F26Dot6 best_end_top;
  bool found, exhausted;
  bool wide;        ///< Set by flow_wrap_measure() when a candidate failed for being too wide.
} FlowWrapSearch;

static bool flow_band_valid(const LI_Band * band) {
  return band->width >= 0 && band->next_top >= 0
      && (int64_t)band->start + band->width <= INT32_MAX;
}

/** What a measured line takes, held to a room that leaves @p part out; with the hyphen it ends in when @p hyphenated. */
static int64_t line_advance(const LI_Paragraph * p, const LayoutLineState * line, bool hyphenated, LI_Part part) {
  const size_t end = line->unit_end;
  int64_t advance = line->natural + glayinline_lay_room_over(p, line->unit_start, line->hang_from, line->unit_end, part);

  if (hyphenated && end > line->unit_start && p->units[end - 1].hyphen) {
    advance += glayinline_lay_hyphen_over(p, line->unit_start, line->hang_from, end, &p->units[end - 1], part);
  }
  return advance;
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
    tab_origin = glayinline_lay_tab_origin(p, start, band.start, band.width, search->state->container);
    measured = glayinline_lay_measure_line(p, start, end, (LI_Room){band.width, band.width_part}, top, tab_origin,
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
    if (actual.start == raw.start && actual.width == raw.width && actual.start_part == raw.start_part
        && actual.width_part == raw.width_part) {
      band = actual;
      if (!glayinline_lay_indent_band(p, line, start, &band)) return false;
      /* The tab origin can differ when the callback changes the band. */
      tab_origin = glayinline_lay_tab_origin(p, start, band.start, band.width, search->state->container);
      measured = glayinline_lay_measure_line(p, start, end, (LI_Room){band.width, band.width_part}, top, tab_origin,
          search->state->ew, search->state->tabadv, search->state->ruby_reclaim,
          search->state->spacing_trim);
      if (measured.invalid || measured.thickness < 0
          || top > INT32_MAX - measured.thickness) return false;
      const int64_t advance = line_advance(p, &measured, hyphenated, band.width_part);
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
          if (p->units[i].opportunity) {
            search->wide = true;
            return false;
          }
        }
      }
      if (hyphenated && glayinline_lay_zone_refuses(p, start, end, (LI_Room){band.width, band.width_part}, tab_origin)) return false;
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
  const LI_Room room = {slots->width[slot], slots->width_part[slot]};
  LayoutLineState measured = glayinline_lay_measure_line(p, start, end, room, slots->top[slot],
      glayinline_lay_tab_origin(p, start, slots->x[slot], slots->width[slot], search->state->container), search->state->ew, search->state->tabadv,
      search->state->ruby_reclaim, search->state->spacing_trim);

  if (measured.invalid || measured.thickness < 0) return false;
  const int64_t advance = line_advance(p, &measured, hyphenated, room.part);
  *out_measure = measured;
  *out_advance = advance;
  return advance <= slots->width[slot]
      && !(hyphenated && glayinline_lay_zone_refuses(p, start, end, room,
          glayinline_lay_tab_origin(p, start, slots->x[slot], slots->width[slot], search->state->container)));
}

/**
 * How uneven a group's lines are: the variance of their advances, or for `balance` that of the space left in each line
 * (its room less its advance), which differs where the lines have unequal room (an indent, boxes of other widths).
 */
/**
 * Whether the lines are balanced: under `balance`, or (css-overflow-4) under a block ellipsis whose paragraph asked for
 * it, which was made stable at creation so the cut is found first and what is kept is balanced after.
 */
static bool wrap_balance(const LI_Paragraph * p) {
  return p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE || (p->ell_balance && (p->ell_box_hi || p->clamp_unit));
}

/**
 * The line of @p starts that holds the block ellipsis when it is rebalanced, and where it ends; SIZE_MAX when none is.
 * What is kept ends with that line, so it ends the group that holds it, and nothing after it is rebalanced.
 */
static size_t wrap_mark_line(const LI_Paragraph * p, const size_t * starts, size_t count, size_t * end) {
  if (!p->ell_balance || (!p->ell_box_hi && !p->clamp_unit)) return SIZE_MAX;
  for (size_t i = 0; i < count; i++) {
    /* A clamp with no mark: the line that ends at its cut is the last one kept. */
    if (p->clamp_unit && starts[i + 1] == p->clamp_unit) {
      *end = p->clamp_unit;
      return i;
    }
    if (p->clamp_unit) continue;
    if (starts[i] == p->ell_line_unit) {
      *end = starts[i + 1];
      return i;
    }
  }
  return SIZE_MAX;
}

static uint64_t flow_wrap_score(const LI_Paragraph * p, const int64_t * advances, const int64_t * room, size_t count) {
  int64_t scaled[FLOW_WRAP_LINES_MAX], total = 0, largest = 0;
  uint64_t score = 0;
  const bool space_left = wrap_balance(p);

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
        || (score == search->best_score && wrap_balance(p))) {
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
      memcpy(search->best_start_parts, search->path_start_parts,
          search->target_lines * sizeof search->best_start_parts[0]);
      memcpy(search->best_width_parts, search->path_width_parts,
          search->target_lines * sizeof search->best_width_parts[0]);
      memcpy(search->best_tops, search->path_tops,
          search->target_lines * sizeof search->best_tops[0]);
    }
    return;
  }
  if (start >= search->group_end || search->group_end - start < left) return;

  const size_t last_end = left == 1 ? search->group_end : search->group_end - (left - 1);
  bool has_preferred = false;
  if (p->any_phrase && left > 1) {
    for (size_t i = start; i + 1 < search->group_end; i++) {
      if (p->units[i].opportunity
          && glayinline_lay_phrase_score_at(p, start, i + 1) > 0) {
        has_preferred = true;
        break;
      }
    }
  }
  const size_t first_end = start + 1;
  uint32_t line_min = UINT32_MAX;
  for (size_t end = first_end; end <= last_end && !search->exhausted; end++) {
    bool hyphenated;
    LI_Band band = {0};
    LayoutLineState measured = {0};
    int64_t advance = 0;

    if (left > 1) {
      const Unit * boundary = &p->units[end - 1];
      if (glayinline_lay_ends_line(boundary)) break;
      if (!boundary->opportunity) continue;
      if (glayinline_lay_break_avoided(p->units, p->unit_count, end, &line_min)
          || (has_preferred && glayinline_lay_phrase_score_at(p, start, end) <= 0)) continue;
    }
    hyphenated = left > 1 && p->units[end - 1].hyphen;
    if (hyphenated) {
      size_t run = 0, k = slot;
      while (k > 0 && search->path_hyphened[k - 1]) {
        run++;
        k--;
      }
      if (k == 0) run += search->run_before;
      if (!glayinline_lay_hyphen_line_ok(p, run, slot, search->target_lines, search->ends_paragraph)) continue;
    }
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
    search->path_start_parts[slot] = band.start_part;
    search->path_width_parts[slot] = band.width_part;
    search->path_advances[slot] = advance;
    search->path_starts[slot + 1] = end;
    if (search->path_tops[slot] > INT32_MAX - measured.thickness) continue;
    flow_wrap_search_lines(search, end, slot + 1,
        (GFNT_F26Dot6)(search->path_tops[slot] + measured.thickness));
  }
}

/* ---- The search that does not run out ---- */

/*
 * The depth-first search above is exact, and its budget ends it on a long paragraph, which then keeps its greedy
 * lines. This one is the same search made a dynamic program: what is best from a place does not depend on how the
 * lines before it got there, only on the place: the line's start, which line it is and how far down the flow it is
 * (what the callback's bands depend on). That each box of a flow of boxes comes to the height it had is not in it: it
 * is checked over the chosen lines, which are kept only if it holds. Each is solved once, so the work
 * grows with the paragraph and not with the number of ways to break it. A line is scored by the square of its measure
 * (the space left, or the width), which orders the breakings as their variance does while the lines' total is constant,
 * and the result is compared with the greedy lines at their exact variance before it is taken.
 */

#define DP_NONE UINT64_MAX

typedef struct {
  size_t start, slot, run;
  GFNT_F26Dot6 top;
  uint64_t cost;
  size_t end;
  bool used;
} DpEntry;

typedef struct {
  DpEntry * entries;
  size_t capacity, used;
  size_t measures;
} DpTable;

static size_t dp_hash(size_t start, size_t slot, GFNT_F26Dot6 top, size_t run) {
  uint64_t h = (uint64_t)start * 0x9E3779B97F4A7C15ull ^ (uint64_t)run * 0xD6E8FEB86659FD93ull;
  h ^= ((uint64_t)slot << 32) ^ (uint64_t)(uint32_t)top * 0xC2B2AE3D27D4EB4Full;
  h ^= h >> 29;
  return (size_t)(h * 0xBF58476D1CE4E5B9ull >> 11);
}

static DpEntry * dp_find(DpTable * table, size_t start, size_t slot, GFNT_F26Dot6 top, size_t run) {
  for (size_t i = dp_hash(start, slot, top, run) & (table->capacity - 1);; i = (i + 1) & (table->capacity - 1)) {
    DpEntry * e = &table->entries[i];
    if (!e->used || (e->start == start && e->slot == slot && e->top == top && e->run == run)) return e;
  }
}

/** Room for one more entry; false on no memory. */
static bool dp_reserve(const LI_Paragraph * p, DpTable * table) {
  if (table->capacity && (table->used + 1) * 2 <= table->capacity) return true;
  const size_t capacity = table->capacity ? table->capacity * 2 : 1024;
  DpEntry * entries = p->allocator->calloc_fn(p->allocator->ctx, capacity, sizeof *entries);
  DpTable grown = {entries, capacity, 0, table->measures};

  if (!entries) return false;
  for (size_t i = 0; i < table->capacity; i++) {
    const DpEntry * e = &table->entries[i];
    if (e->used) {
      *dp_find(&grown, e->start, e->slot, e->top, e->run) = *e;
      grown.used++;
    }
  }
  p->allocator->free_fn(p->allocator->ctx, table->entries);
  *table = grown;
  return true;
}

/** One line of the search: what laying [start, end) in a place gives, and where the next line is. */
typedef struct {
  int64_t advance, room;
  GFNT_F26Dot6 x, top_used, next_top;
  LI_Part start_part, width_part;   // a band's; the slots keep theirs
  bool hyphenated;
} DpStep;

/**
 * Measures the candidate line [start, end) at @p slot, as the depth-first search does. Returns false when it cannot
 * be laid there; @p wide then says it failed for being too wide, so that no longer candidate can fit either.
 */
static bool dp_step(FlowWrapSearch * search, size_t start, size_t end, size_t slot, GFNT_F26Dot6 top,
    bool left_more, DpStep * out, bool * wide) {
  const LI_Paragraph * p = search->paragraph;
  LayoutLineState measured = {0};
  int64_t advance = -1;

  *wide = false;
  out->hyphenated = left_more && p->units[end - 1].hyphen;
  if (search->slots) {
    const FlowSlots * slots = search->slots;

    if (!boxes_wrap_measure(search, start, end, out->hyphenated, slot, &measured, &advance)) {
      *wide = advance > slots->width[slot];
      return false;
    }
    /* That each box reaches the height it had is checked over the whole group, by the caller. */
    out->x = slots->x[slot];
    out->start_part = out->width_part = 0;
    out->room = slots->width[slot];
    out->top_used = slots->top[slot];
    out->next_top = top;
  }
  else {
    LI_Band band = {0};

    search->wide = false;
    if (!flow_wrap_measure(search, start, end, out->hyphenated, search->first_line + slot, top, &out->top_used,
            &band, &measured, &advance)) {
      *wide = search->wide;
      return false;
    }
    /* A defence against a callback's block position near the end of the range; no ordinary flow reaches it. */
    if (out->top_used > INT32_MAX - measured.thickness) return false;
    out->x = band.start;
    out->start_part = band.start_part;
    out->width_part = band.width_part;
    out->room = band.width;
    out->next_top = (GFNT_F26Dot6)(out->top_used + measured.thickness);
  }
  out->advance = advance;
  return true;
}

static uint64_t dp_term(const FlowWrapSearch * search, const DpStep * step) {
  const int64_t scaled = wrap_balance(search->paragraph)
      ? step->room - step->advance : step->advance;
  /* The sum of squares: the lines' total is the group's nearly whatever the breaks, so it has the minimum the variance
   * has. Scaled down so that ten of them stay inside uint64_t. */
  int64_t delta = scaled >> 2;

  if (delta < 0) delta = -delta;
  return (uint64_t)delta * (uint64_t)delta;
}

/** The least cost of laying the rest of the group from here, or DP_NONE; also records the end of the best line. */
/** The run of successive hyphenated lines as the solver keys it: none matters where there is no limit, and a run at
 *  the limit is the same as a longer one. */
static size_t dp_run(const LI_Paragraph * p, size_t run) {
  if (!p->options.hyphenate_limit_lines_given) return 0;
  return run < p->options.hyphenate_limit_lines ? run : p->options.hyphenate_limit_lines;
}

static uint64_t dp_solve(FlowWrapSearch * search, DpTable * table, size_t start, size_t slot, GFNT_F26Dot6 top,
    size_t run) {
  const LI_Paragraph * p = search->paragraph;
  const size_t left = search->target_lines - slot;
  const bool balance = wrap_balance(p);
  DpEntry * entry;
  uint64_t best = DP_NONE;
  size_t best_end = 0, last_end;
  bool has_preferred = false;

  if (slot == search->target_lines) return start == search->group_end ? 0 : DP_NONE;
  if (start >= search->group_end || search->group_end - start < left) return DP_NONE;
  entry = dp_find(table, start, slot, top, run);
  if (entry->used) return entry->cost;
  last_end = left == 1 ? search->group_end : search->group_end - (left - 1);
  if (p->any_phrase && left > 1) {
    for (size_t i = start; i + 1 < search->group_end; i++) {
      if (p->units[i].opportunity && glayinline_lay_phrase_score_at(p, start, i + 1) > 0) {
        has_preferred = true;
        break;
      }
    }
  }
  uint32_t line_min = UINT32_MAX;
  for (size_t end = left == 1 ? search->group_end : start + 1; end <= last_end && !search->exhausted; end++) {
    DpStep step;
    bool wide;
    uint64_t rest, here;

    if (left > 1) {
      const Unit * boundary = &p->units[end - 1];
      if (glayinline_lay_ends_line(boundary)) break;
      if (!boundary->opportunity) continue;
      if (glayinline_lay_break_avoided(p->units, p->unit_count, end, &line_min)
          || (has_preferred && glayinline_lay_phrase_score_at(p, start, end) <= 0)) continue;
    }
    if (++table->measures > search->node_limit) {
      search->exhausted = true;
      break;
    }
    if (left > 1 && p->units[end - 1].hyphen
        && !glayinline_lay_hyphen_line_ok(p, run, slot, search->target_lines, search->ends_paragraph)) {
      continue;
    }
    if (!dp_step(search, start, end, slot, top, left > 1, &step, &wide)) {
      if (wide) break;  /* A longer line only has more in it. */
      continue;
    }
    rest = dp_solve(search, table, end, slot + 1, step.next_top, dp_run(p, step.hyphenated ? run + 1 : 0));
    if (rest == DP_NONE) continue;
    here = dp_term(search, &step) + rest;
    /* Equally even: for balance the later end, which has the earlier lines the longer. */
    if (best == DP_NONE || here < best || (balance && here == best)) {
      best = here;
      best_end = end;
    }
  }
  if (search->exhausted || !dp_reserve(p, table)) {
    search->exhausted = true;
    return DP_NONE;
  }
  entry = dp_find(table, start, slot, top, run);
  entry->used = true;
  entry->start = start;
  entry->slot = slot;
  entry->run = run;
  entry->top = top;
  entry->cost = best;
  entry->end = best_end;
  table->used++;
  return best;
}

/**
 * Fills the search's best lines as the depth-first search does, by dynamic programming. The search is exhausted only
 * when it costs more than its budget, which grows with the paragraph, or on no memory.
 */
static void flow_wrap_search_dp(FlowWrapSearch * search, size_t first, GFNT_F26Dot6 top) {
  const LI_Paragraph * p = search->paragraph;
  DpTable table = {0};
  size_t start = first;
  int64_t advances[FLOW_WRAP_LINES_MAX], room[FLOW_WRAP_LINES_MAX];

  search->exhausted = false;
  search->found = false;
  search->node_limit = (p->unit_count + 1) * search->target_lines * 8 + 1024;
  /* The bound on a paragraph's cost, as the balance optimum's: one that costs more keeps its greedy lines. */
  if (search->node_limit > 400000) search->node_limit = 400000;
  search->callback_calls = 0;
  search->callback_limit = search->node_limit * 4;
  size_t run = dp_run(p, search->run_before);
  if (!dp_reserve(p, &table) || dp_solve(search, &table, start, 0, top, run) == DP_NONE || search->exhausted) goto done;
  for (size_t slot = 0; slot < search->target_lines; slot++) {
    const DpEntry * entry = dp_find(&table, start, slot, top, run);
    DpStep step;
    bool wide;

    if (!entry->used || !dp_step(search, start, entry->end, slot, top, slot + 1 < search->target_lines, &step, &wide)) goto done;
    search->best_starts[slot] = start;
    search->best_hyphened[slot] = step.hyphenated;
    run = dp_run(p, step.hyphenated ? run + 1 : 0);
    search->best_starts_x[slot] = step.x;
    search->best_widths[slot] = (GFNT_F26Dot6)step.room;
    search->best_start_parts[slot] = step.start_part;
    search->best_width_parts[slot] = step.width_part;
    search->best_tops[slot] = step.top_used;
    advances[slot] = step.advance;
    room[slot] = step.room;
    start = entry->end;
    top = step.next_top;
  }
  search->best_starts[search->target_lines] = start;
  search->best_end_top = top;
  search->best_score = flow_wrap_score(p, advances, room, search->target_lines);
  search->found = start == search->group_end;
done:
  p->allocator->free_fn(p->allocator->ctx, table.entries);
}

/** Whether a group's lines, from line @p first_line of the flow, keep `hyphenate-limit-lines` and `-last`. */
static bool wrap_limits_hold(const LI_Paragraph * p, const LayoutState * state, const size_t * starts,
    const bool * hyphened, size_t first_line, size_t group_lines, size_t group_end, bool marked) {
  if (state->fragment_last && first_line + group_lines == state->line_count && group_lines
      && hyphened[group_lines - 1]) {
    return false;
  }
  return glayinline_lay_hyphen_limits_hold(p, starts, hyphened, 0, group_lines, first_line ? 0 : state->hyphen_run_before,
      !marked && group_end >= p->unit_count);
}

/** Optimize stable flow groups without changing their greedy line count or forced breaks. */
void glayinline_lay_flow_wrap_optimize(const LI_Paragraph * p,
    const LI_LineConstraint * constraint, LayoutState * state) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  const size_t count = state->line_count;
  size_t * old_starts = NULL;
  bool * old_hyphened = NULL;
  GFNT_F26Dot6 * old_band_starts = NULL, * old_band_widths = NULL, * old_tops = NULL;
  LI_Part * old_parts = NULL;
  bool changed = false, failed = false;
  size_t first_line = 0, group_start = 0;
  /* css-overflow-4: as glayinline_lay_boxes_wrap_optimize, what is kept is one group ending with the mark's line. */
  size_t mark_end = SIZE_MAX;
  const size_t mark_line = wrap_mark_line(p, state->starts, count, &mark_end);

  if ((!wrap_balance(p) && p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_PRETTY) || count < 2) return;
  old_starts = allocator->calloc_fn(allocator->ctx, count + 1, sizeof *old_starts);
  old_hyphened = allocator->calloc_fn(allocator->ctx, count, sizeof *old_hyphened);
  old_band_starts = allocator->calloc_fn(allocator->ctx, count, sizeof *old_band_starts);
  old_band_widths = allocator->calloc_fn(allocator->ctx, count, sizeof *old_band_widths);
  old_tops = allocator->calloc_fn(allocator->ctx, count, sizeof *old_tops);
  old_parts = allocator->calloc_fn(allocator->ctx, 2 * count, sizeof *old_parts);
  if (!old_starts || !old_hyphened || !old_band_starts || !old_band_widths || !old_tops || !old_parts) {
    failed = true;
    goto done;
  }
  memcpy(old_starts, state->starts, (count + 1) * sizeof *old_starts);
  memcpy(old_hyphened, state->hyphened, count * sizeof *old_hyphened);
  memcpy(old_band_starts, state->band_starts, count * sizeof *old_band_starts);
  memcpy(old_band_widths, state->band_widths, count * sizeof *old_band_widths);
  memcpy(old_tops, state->line_tops, count * sizeof *old_tops);
  memcpy(old_parts, state->start_parts, count * sizeof *old_parts);
  memcpy(old_parts + count, state->width_parts, count * sizeof *old_parts);

  while (group_start < p->unit_count) {
    size_t group_end = group_start, after_group = first_line;
    size_t group_lines;
    GFNT_F26Dot6 group_top;
    FlowWrapSearch search = {0};

    while (group_end < p->unit_count && !glayinline_lay_ends_line(&p->units[group_end])) group_end++;
    if (group_end < p->unit_count) group_end++;
    const bool marked = mark_line != SIZE_MAX && mark_line >= first_line && mark_end <= group_end;
    if (marked) group_end = mark_end;
    while (after_group < count && old_starts[after_group] < group_end) after_group++;
    group_lines = after_group - first_line;
    if (!group_lines || group_lines > FLOW_WRAP_LINES_MAX) {
      /* A changed earlier group's height would invalidate these fixed greedy lines. */
      if (changed && after_group < count && state->line_tops[after_group] != old_tops[after_group]) {
        failed = true;
        break;
      }
      if (marked) break;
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
    /* A group follows a forced break, which no hyphen ends, unless it is where the flow was resumed. */
    search.run_before = first_line ? 0 : state->hyphen_run_before;
    search.ends_paragraph = !marked && group_end >= p->unit_count;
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
      /* A paragraph too long for that exact search is searched by the one that does not run out. */
      if (search.exhausted) {
        flow_wrap_search_dp(&search, group_start, group_top);
      }
      /* If even that did not finish, keep the stable greedy result. */
      if (search.exhausted) search.found = false;
    }
    if (search.found) {
      bool applied = false;
      uint64_t old_score = flow_wrap_score(p, old_advances, old_room, group_lines);
      if (search.best_score < old_score
          && wrap_limits_hold(p, state, search.best_starts, search.best_hyphened, first_line, group_lines, group_end, marked)) {
        for (size_t i = 0; i < group_lines; i++) {
          state->starts[first_line + i] = search.best_starts[i];
          state->hyphened[first_line + i] = search.best_hyphened[i];
          state->band_starts[first_line + i] = search.best_starts_x[i];
          state->band_widths[first_line + i] = search.best_widths[i];
          state->start_parts[first_line + i] = search.best_start_parts[i];
          state->width_parts[first_line + i] = search.best_width_parts[i];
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
    if (marked) {
      /* A line that would no longer hold the whole mark is not a balance of the kept text: keep the stable ones. */
      if (p->ell_box_hi && state->starts[mark_line] > p->ell_box_lo) failed = true;
      break;   // what follows the mark is not kept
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
    memcpy(state->start_parts, old_parts, count * sizeof *old_parts);
    memcpy(state->width_parts, old_parts + count, count * sizeof *old_parts);
  }
done:
  allocator->free_fn(allocator->ctx, old_starts);
  allocator->free_fn(allocator->ctx, old_hyphened);
  allocator->free_fn(allocator->ctx, old_band_starts);
  allocator->free_fn(allocator->ctx, old_band_widths);
  allocator->free_fn(allocator->ctx, old_tops);
  allocator->free_fn(allocator->ctx, old_parts);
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
    while (group_end < p->unit_count && !glayinline_lay_ends_line(&p->units[group_end])) group_end++;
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
            state->start_parts[previous] = best_previous_band.start_part;
            state->width_parts[previous] = best_previous_band.width_part;
            state->line_tops[previous] = best_previous_top;
            state->band_starts[last] = best_last_band.start;
            state->band_widths[last] = best_last_band.width;
            state->start_parts[last] = best_last_band.start_part;
            state->width_parts[last] = best_last_band.width_part;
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
  size_t cursor = start, run = search->run_before;

  for (size_t slot = 0; slot < search->target_lines; slot++) {
    BreakResult line;
    const int64_t width = (int64_t)slots->width[slot] - narrow;

    if (cursor >= search->group_end) return SIZE_MAX;  /* A narrower measure never makes fewer lines. */
    if (width < 0) return SIZE_MAX;  /* Not a width to ask the breaker for (it would say the same, by overflowing). */
    line = glayinline_lay_break_one_line(p, cursor, (LI_Room){(GFNT_F26Dot6)width, slots->width_part[slot]},
        glayinline_lay_tab_origin(p, cursor, slots->x[slot], slots->width[slot], search->state->container), glayinline_lay_hyphenate_ok(p, run),
        search->state->cand_at, search->state->cand_fit);
    if (line.end <= cursor || line.end > search->group_end) return SIZE_MAX;
    run = line.hyphen ? run + 1 : 0;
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

/**
 * Balance and pretty-wrap the lines of a flow of boxes, each line staying in the segment it was laid in.
 *
 * With @p ends (room for one per line) the state is not changed. It asks whether balancing what a clamp keeps would
 * change a line box's height, which needs the flow laid again: if so, @p ends is given the byte each line up to the
 * clamp is to end at, and their number is returned. Otherwise 0.
 */
size_t glayinline_lay_boxes_wrap_optimize(const LI_Paragraph * p, LayoutState * state, size_t * ends) {
  const size_t count = state->line_count;
  size_t first_line = 0, group_start = 0;
  /* css-overflow-4: under a block ellipsis, what is kept (through the line that holds it) is rebalanced after the
   * mark goes in, as one group that ends with that line; the mark is content of it. */
  size_t mark_end = SIZE_MAX;
  const size_t mark_line = wrap_mark_line(p, state->starts, count, &mark_end);
  const bool balance = wrap_balance(p);

  if ((!balance && p->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_PRETTY) || count < 2) return 0;
  size_t stable_starts[FLOW_WRAP_LINES_MAX + 1];
  bool stable_hyphened[FLOW_WRAP_LINES_MAX + 1];
  if (mark_line != SIZE_MAX && mark_line <= FLOW_WRAP_LINES_MAX) {
    memcpy(stable_starts, state->starts, (mark_line + 1) * sizeof *stable_starts);
    memcpy(stable_hyphened, state->hyphened, (mark_line + 1) * sizeof *stable_hyphened);
  }
  while (group_start < p->unit_count && first_line < count) {
    size_t group_end = group_start, after_group = first_line, group_lines;
    FlowWrapSearch search = {0};
    FlowSlots slots = {0};
    int64_t old_advances[FLOW_WRAP_LINES_MAX], slots_room[FLOW_WRAP_LINES_MAX];
    bool usable = true;

    while (group_end < p->unit_count && !glayinline_lay_ends_line(&p->units[group_end])) group_end++;
    if (group_end < p->unit_count) group_end++;
    const bool marked = mark_line != SIZE_MAX && mark_line >= first_line && mark_end <= group_end;
    if (marked) group_end = mark_end;
    while (after_group < count && state->starts[after_group] < group_end) after_group++;
    group_lines = after_group - first_line;
    /* A group too long to search keeps its greedy lines; one the flow stopped inside is not covered by any other. */
    if (!group_lines || group_lines > FLOW_WRAP_LINES_MAX) {
      if (marked) return 0;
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
    /* A group follows a forced break, which no hyphen ends, unless it is where the flow was resumed. */
    search.run_before = first_line ? 0 : state->hyphen_run_before;
    search.ends_paragraph = !marked && group_end >= p->unit_count;
    search.node_limit = p->unit_count > 308 ? 20000 : p->unit_count * 64 + 256;
    if (search.node_limit > 20000) search.node_limit = 20000;
    for (size_t i = 0; i < group_lines; i++) {
      slots.x[i] = state->band_starts[first_line + i];
      slots.width[i] = state->band_widths[first_line + i];
      slots.width_part[i] = state->width_parts[first_line + i];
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
    if (usable && balance
        && !p->any_phrase) {
      /* The optimum is found by dynamic programming, with no node budget to spend, unless it breaks a box's height. */
      BoxesPlace place = {&search, 0};
      size_t bounds[FLOW_WRAP_LINES_MAX + 1];
      bool hyphens[FLOW_WRAP_LINES_MAX];

      memcpy(bounds, state->starts + first_line, group_lines * sizeof bounds[0]);
      memcpy(hyphens, state->hyphened + first_line, group_lines * sizeof hyphens[0]);
      for (size_t i = 0; i < group_lines; i++) if (slots.width[i] > place.widest) place.widest = slots.width[i];
      const bool resumed = state->starts[first_line] > group_start;
      const bool found = (resumed ? boxes_narrowest_measure(&search, state->starts[first_line], bounds, hyphens)
              : glayinline_lay_balance_optimum(p, state->starts[first_line], group_end, group_lines,
                    search.run_before, search.ends_paragraph, boxes_line_fits, &place, bounds, hyphens))
          && wrap_limits_hold(p, state, bounds, hyphens, first_line, group_lines, group_end, marked);
      const bool kept = found && boxes_heights_kept(&search, bounds, hyphens);
      /* css-overflow-4 rebalances what a clamp keeps, though a line then grows: the flow is to be laid again with these
       * lines, as nothing but that moves what is after them. */
      if (found && !kept && marked && ends && memcmp(bounds, state->starts + first_line, group_lines * sizeof bounds[0])) {
        for (size_t i = 0; i < first_line + group_lines; i++) {
          const size_t u = i < first_line ? state->starts[i + 1]
              : i + 1 < first_line + group_lines ? bounds[i + 1 - first_line] : group_end;
          ends[i] = p->cp_byte[u < p->unit_count ? p->units[u].cp_start : p->length];
        }
        return first_line + group_lines;
      }
      if (kept && !ends) {   // asked for ends, the state is only read
        for (size_t i = 0; i < group_lines; i++) {
          state->starts[first_line + i] = bounds[i];
          state->hyphened[first_line + i] = hyphens[i];
        }
        usable = false;  /* done: the search below is for the groups this one could not settle */
      }
    }
    if (usable) {
      flow_wrap_search_lines(&search, state->starts[first_line], 0, 0);
      if (search.exhausted) {
        flow_wrap_search_dp(&search, state->starts[first_line], 0);
        if (search.found && !boxes_heights_kept(&search, search.best_starts, search.best_hyphened)) search.found = false;
      }
      if (!search.exhausted && search.found && search.best_score < flow_wrap_score(p, old_advances, slots_room, group_lines)
          && wrap_limits_hold(p, state, search.best_starts, search.best_hyphened, first_line, group_lines, group_end, marked)) {
        for (size_t i = 0; i < group_lines; i++) {
          state->starts[first_line + i] = search.best_starts[i];
          state->hyphened[first_line + i] = search.best_hyphened[i];
        }
      }
    }
    if (marked) {
      /* A line that would no longer hold the whole mark is not a balance of the kept text: keep the stable ones. */
      if (p->ell_box_hi && state->starts[mark_line] > p->ell_box_lo && mark_line <= FLOW_WRAP_LINES_MAX) {
        memcpy(state->starts, stable_starts, (mark_line + 1) * sizeof *stable_starts);
        memcpy(state->hyphened, stable_hyphened, (mark_line + 1) * sizeof *stable_hyphened);
      }
      return 0;   // what follows the mark is not kept
    }
    group_start = group_end;
    first_line = after_group;
  }
  return 0;
}
