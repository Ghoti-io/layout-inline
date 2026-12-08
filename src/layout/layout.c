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
 * Laying a paragraph out: the layout state, the line loop and the public layout calls.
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

static GLAYINLINE_Result paragraph_layout_internal(const LI_Paragraph * p, GFNT_F26Dot6 width,
    const LI_FlowSpec * spec, LI_Layout * out, GLAYINLINE_Error * error);

void glayinline_engine_layout_free(LI_Layout * layout) {
  if (!layout || !layout->allocator) {
    return;
  }
  for (size_t li = 0; li < layout->line_count; li++) {
    LI_Line * line = &layout->lines[li];
    glayinline_lay_free_line_annotation_tree(layout->allocator,
        (LI_LineAnnotation *)line->annotations, line->annotation_count);
  }
  layout->allocator->free_fn(layout->allocator->ctx, layout->lines);
  layout->allocator->free_fn(layout->allocator->ctx, layout->storage_);
  memset(layout, 0, sizeof *layout);
}

typedef struct {
  const LI_Paragraph * paragraph;
  Slice * slices;
  uint8_t * levels;
  size_t * order;
  LI_Line * line;
  size_t unit_start, unit_end, hang_from, slice_count;
  bool hyphenated, truncated, vertical;
  PGlyph * hyphen_glyphs, * ellipsis_glyphs;
  size_t hyphen_count, ellipsis_count;
  PRun * hyphen_run, * ellipsis_run;
  LayoutLineState * measured;
  GFNT_F26Dot6 top_y;
  const LineReshape * reshape;   // stretches at the line's edges that take glyphs of their own
  BoxOnLine * boxes_on_line;     // one per inline box, all unused between lines
  size_t * boxes_found;          // the boxes of this line, as indices
} LineBuildState;

/** Reserve every paragraph and output buffer before placement begins. */
static GLAYINLINE_Result layout_state_allocate(LayoutState * state, const LI_Paragraph * p,
    GFNT_F26Dot6 width, const LI_FlowSpec * spec, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = state->allocator;
  GFNT_F26Dot6 max_content;

  if (glayinline_engine_paragraph_max_content(p, &max_content) != GLAYINLINE_OK) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "paragraph content width exceeds the 26.6 coordinate range");
  }

  if (spec && spec->compatible) {
    const LI_Paragraph * q = spec->compatible;
    size_t k = 0;

    if (q->length == 0 && p->length != 0) q = NULL;
    if (!q || q->cp_byte[q->length] != p->cp_byte[p->length]) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "the compatible paragraph is not the same text");
    }
    state->allowed = allocator->calloc_fn(allocator->ctx, p->unit_count + 1, sizeof *state->allowed);
    if (!state->allowed) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
    }
    // A boundary is allowed where the other paragraph has a unit of its own start at the same byte.
    for (size_t u = 0; u <= p->unit_count; u++) {
      const size_t byte = u < p->unit_count ? p->cp_byte[p->units[u].cp_start] : p->cp_byte[p->length];

      while (k < q->unit_count && q->cp_byte[q->units[k].cp_start] < byte) k++;
      state->allowed[u] = k >= q->unit_count ? byte == q->cp_byte[q->length]
                                             : q->cp_byte[q->units[k].cp_start] == byte;
    }
  }
  state->starts = allocator->calloc_fn(allocator->ctx, p->unit_count + 2,
      sizeof *state->starts);
  state->slices = allocator->calloc_fn(allocator->ctx, p->unit_count + 1,
      sizeof *state->slices);
  state->order = allocator->calloc_fn(allocator->ctx, p->unit_count + 1,
      sizeof *state->order);
  state->slice_levels = allocator->calloc_fn(allocator->ctx, p->unit_count + 1, 1);
  state->ew = allocator->calloc_fn(allocator->ctx, p->unit_count + 1, sizeof *state->ew);
  state->tabadv = allocator->calloc_fn(allocator->ctx, p->glyph_count + 1,
      sizeof *state->tabadv);
  state->ruby_reclaim = allocator->calloc_fn(allocator->ctx, p->glyph_count + 1,
      sizeof *state->ruby_reclaim);
  state->spacing_trim = allocator->calloc_fn(allocator->ctx, p->unit_count + 1,
      sizeof *state->spacing_trim);
  state->gjf = allocator->calloc_fn(allocator->ctx, p->glyph_count + 1, 1);
  state->hyphened = allocator->calloc_fn(allocator->ctx, p->unit_count + 2,
      sizeof *state->hyphened);
  state->gk = allocator->calloc_fn(allocator->ctx, p->kcount ? p->glyph_count + 1 : 1,
      sizeof *state->gk);
  state->kres = allocator->calloc_fn(allocator->ctx, p->kcount + 1, sizeof *state->kres);
  state->cand_at = allocator->calloc_fn(allocator->ctx, p->unit_count + 1,
      sizeof *state->cand_at);
  state->cand_fit = allocator->calloc_fn(allocator->ctx, p->unit_count + 1,
      sizeof *state->cand_fit);
  state->band_starts = allocator->calloc_fn(allocator->ctx, p->unit_count + 2,
      sizeof *state->band_starts);
  state->band_widths = allocator->calloc_fn(allocator->ctx, p->unit_count + 2,
      sizeof *state->band_widths);
  state->line_tops = allocator->calloc_fn(allocator->ctx, p->unit_count + 2,
      sizeof *state->line_tops);
  state->box_of = allocator->calloc_fn(allocator->ctx, p->unit_count + 2, sizeof *state->box_of);
  state->boxes_on_line = allocator->calloc_fn(allocator->ctx, p->box_count + 1, sizeof(BoxOnLine));
  state->boxes_found = allocator->calloc_fn(allocator->ctx, p->box_count + 1, sizeof *state->boxes_found);
  state->seg_of = allocator->calloc_fn(allocator->ctx, p->unit_count + 2, sizeof *state->seg_of);
  if (!state->starts || !state->slices || !state->order || !state->slice_levels
      || !state->ew || !state->tabadv || !state->ruby_reclaim || !state->spacing_trim || !state->gjf
      || !state->hyphened || !state->gk
      || !state->kres || !state->cand_at || !state->cand_fit || !state->band_starts
      || !state->band_widths || !state->line_tops || !state->box_of || !state->seg_of
      || !state->boxes_on_line || !state->boxes_found) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for the layout");
  }
  if (!spec) {
    state->line_count = glayinline_lay_break_lines_balanced(p, width, state->starts, state->hyphened,
        state->cand_at, state->cand_fit, state->band_starts, state->band_widths);
    GFNT_F26Dot6 top = 0;
    for (size_t li = 0; li < state->line_count; li++) {
      state->line_tops[li] = top;
      /* The entry past the last line is not filled in yet, so the last line is measured to the text's end. */
      LayoutLineState measured = glayinline_lay_measure_line(p, state->starts[li],
          li + 1 < state->line_count ? state->starts[li + 1] : p->unit_count,
          state->band_widths[li], top,
          p->options.tabs_from_container ? state->band_starts[li] : 0,
          state->ew, state->tabadv, state->ruby_reclaim, state->spacing_trim);
      if (measured.invalid || measured.thickness < 0
          || top > INT32_MAX - measured.thickness) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
            "line metrics exceed the supported layout range");
      }
      top += measured.thickness;
    }
  }
  else {
    GLAYINLINE_Result r = glayinline_lay_flow_boxes(p, spec, state, error);

    if (r != GLAYINLINE_OK) return r;
    if (!state->line_count && !spec->stop && !spec->start_unit) state->line_count = 1;
  }
  if (!spec) {
    for (size_t li = 0; li < state->line_count; li++) {
      state->box_of[li] = li;   // every line a box of its own
    }
  }
  // The last line ends where the text goes on, which is the text's end unless the flow stopped.
  state->starts[state->line_count] = spec ? state->next_unit : p->unit_count;
  state->total_lines = state->line_count;
  if (p->options.max_lines && state->line_count > p->options.max_lines) {
    state->line_count = p->options.max_lines;
    state->more = true;
  }
  state->runs_bytes = (p->unit_count + state->line_count + 2) * sizeof *state->runs;
  state->stroke_room = p->kcount * (KASHIDA_COPIES_MAX + 4);
  if (p->kcount && width != LI_LAYOUT_UNBOUNDED) {
    const size_t per_line = (size_t)(width / p->kmin_adv) + 1;

    if (state->line_count <= (SIZE_MAX / 8) / per_line
        && state->line_count * per_line + 4 * p->kcount < state->stroke_room) {
      state->stroke_room = state->line_count * per_line + 4 * p->kcount;
    }
  }
  state->total_bytes = state->runs_bytes
      + (p->glyph_count + state->line_count * p->hyphen_glyphs
          + (p->options.overflow_ellipsis ? state->line_count : 1) * ELL_GLYPHS + 1
          + state->stroke_room) * sizeof *state->placed;
  state->lines = allocator->calloc_fn(allocator->ctx, state->line_count ? state->line_count : 1, sizeof *state->lines);
  state->storage = allocator->calloc_fn(allocator->ctx, state->total_bytes, 1);
  if (!state->lines || !state->storage) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for the layout");
  }
  state->runs = (LI_LineRun *)state->storage;
  state->placed = (LI_PlacedGlyph *)(state->storage + state->runs_bytes);
  return GLAYINLINE_OK;
}

static void layout_state_free(LayoutState * state) {
  const GLAYINLINE_Allocator * allocator = state->allocator;

  for (size_t li = 0; state->lines && li < state->line_count; li++) {
    LI_Line * line = &state->lines[li];
    glayinline_lay_free_line_annotation_tree(allocator,
        (LI_LineAnnotation *)line->annotations, line->annotation_count);
  }

  allocator->free_fn(allocator->ctx, state->allowed);
  allocator->free_fn(allocator->ctx, state->starts);
  allocator->free_fn(allocator->ctx, state->band_starts);
  allocator->free_fn(allocator->ctx, state->band_widths);
  allocator->free_fn(allocator->ctx, state->line_tops);
  allocator->free_fn(allocator->ctx, state->box_of);
  allocator->free_fn(allocator->ctx, state->boxes_on_line);
  allocator->free_fn(allocator->ctx, state->boxes_found);
  allocator->free_fn(allocator->ctx, state->seg_of);
  allocator->free_fn(allocator->ctx, state->slices);
  allocator->free_fn(allocator->ctx, state->order);
  allocator->free_fn(allocator->ctx, state->slice_levels);
  allocator->free_fn(allocator->ctx, state->ew);
  allocator->free_fn(allocator->ctx, state->tabadv);
  allocator->free_fn(allocator->ctx, state->ruby_reclaim);
  allocator->free_fn(allocator->ctx, state->spacing_trim);
  allocator->free_fn(allocator->ctx, state->gjf);
  allocator->free_fn(allocator->ctx, state->gk);
  allocator->free_fn(allocator->ctx, state->kres);
  allocator->free_fn(allocator->ctx, state->spool);
  allocator->free_fn(allocator->ctx, state->hyphened);
  allocator->free_fn(allocator->ctx, state->cand_at);
  allocator->free_fn(allocator->ctx, state->cand_fit);
  allocator->free_fn(allocator->ctx, state->lines);
  allocator->free_fn(allocator->ctx, state->storage);
}

/** Transfer the completed buffers to the public result, then release scratch storage. */
static void layout_state_finish(LayoutState * state, LI_Layout * out,
    const LI_Paragraph * p, GFNT_F26Dot6 width, bool vertical, GFNT_F26Dot6 y,
    GFNT_F26Dot6 widest, size_t line_count, bool truncated, LI_Rect ink) {
  out->lines = state->lines;
  out->line_count = line_count;
  out->writing_mode = p->mode;
  out->width = vertical ? y : width == LI_LAYOUT_UNBOUNDED ? widest : width;
  out->height = vertical ? (width == LI_LAYOUT_UNBOUNDED ? widest : width) : y;
  out->truncated = truncated;
  out->next_byte = state->next_unit >= p->unit_count ? p->cp_byte[p->length] : p->cp_byte[p->units[state->next_unit].cp_start];
  out->stopped_by_budget = state->stopped_by_budget;
  out->ink = ink;
  out->allocator = state->allocator;
  out->storage_ = state->storage;
  out->paragraph_ = p;
  state->lines = NULL;
  state->storage = NULL;
  layout_state_free(state);
}

static GFNT_F26Dot6 add_edge(GFNT_F26Dot6 sum, GFNT_F26Dot6 edge) {
  const int64_t v = (int64_t)sum + edge;
  return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)v;
}

/** Put the room of the empty boxes before and after a unit on its slice's sides, by the way the slice reads. */
static void add_empty_edges(Slice * slice, const Unit * unit, bool before, bool after) {
  const bool rtl = slice->level & 1;

  if (before) {
    GFNT_F26Dot6 * side = rtl ? &slice->edge_right : &slice->edge_left;
    *side = add_edge(*side, unit->empty_before);
  }
  if (after) {
    GFNT_F26Dot6 * side = rtl ? &slice->edge_left : &slice->edge_right;
    *side = add_edge(*side, unit->empty_after);
  }
}

/**
 * Put each inline box's edges beside the slices of this line, in visual order (CSS 2 8.6): the left edge outside
 * the leftmost piece of the box, the right edge outside the rightmost. Which of them is the start edge, and so on
 * which line it is drawn, follows the box's own direction. A box with text on the line keeps its edges against
 * that, not against a space or break that hangs.
 */
static void place_box_edges(LineBuildState * state, size_t ns) {
  const LI_Paragraph * p = state->paragraph;
  const size_t ua = state->unit_start, ub = state->unit_end, hung = state->hang_from;
  size_t found = 0;

  for (size_t v = 0; v < ns; v++) {
    const size_t at = state->order[v];
    const Slice * slice = &state->slices[at];

    if (slice->ellipsis) continue;
    for (size_t b = slice->pr->box; b; b = p->boxes[b - 1].parent) {
      BoxOnLine * on = &state->boxes_on_line[b - 1];

      if (!on->used || (!slice->hang && on->hung)) {
        if (!on->used) state->boxes_found[found++] = b - 1;
        on->used = true;
        on->hung = slice->hang;
        on->left = on->right = at;
      }
      else if (slice->hang == on->hung) {
        on->right = at;
      }
    }
  }
  for (size_t i = 0; i < found; i++) {
    const PBox * box = &p->boxes[state->boxes_found[i]];
    BoxOnLine * on = &state->boxes_on_line[state->boxes_found[i]];
    const size_t first = box->first - 1, last = box->last - 1;
    /* A cloned edge repeats on a line that starts, or ends, inside its box, as the line was measured. */
    const bool start = (first >= ua && first < ub) || (box->clone && hung > ua && first <= ua && last >= ua);
    const bool end = (last >= ua && last < ub) || (box->clone && hung > ua && first < hung && last >= hung - 1);
    const GFNT_F26Dot6 at_start = start ? box->edge_start : 0, at_end = end ? box->edge_end : 0;

    state->slices[on->left].edge_left = add_edge(state->slices[on->left].edge_left, box->rtl ? at_end : at_start);
    state->slices[on->right].edge_right = add_edge(state->slices[on->right].edge_right, box->rtl ? at_start : at_end);
    on->used = false;
  }
}

/** Assemble logical units into bidi-reordered visual run slices and establish the line box. */
static GLAYINLINE_Result build_line_slices(LineBuildState * state, GLAYINLINE_Error * error) {
  const LI_Paragraph * p = state->paragraph;
  const size_t ua = state->unit_start, ub = state->unit_end;
  LI_Line * line = state->line;
  size_t ns = 0;

  size_t next_window = 0;

  for (size_t j = ua; j < ub; j++) {
    const Unit * unit = &p->units[j];
    const PRun * run = &p->runs[unit->run];
    bool hang = j >= state->hang_from;
    uint8_t level = hang ? p->para_level : run->level;
    Slice * slice = ns ? &state->slices[ns - 1] : NULL;

    if (state->reshape && next_window < state->reshape->count && state->reshape->w[next_window].first == j) {
      // Units shaped again as text of their own: a slice that draws those glyphs, and that nothing joins.
      const ReshapeWindow * w = &state->reshape->w[next_window++];

      slice = &state->slices[ns++];
      slice->pr = run;
      slice->src = w->glyphs;
      slice->ellipsis = false;
      slice->hyphen = false;
      slice->level = level;
      slice->hang = false;
      slice->g_lo = 0;
      slice->g_hi = w->count;
      slice->b_lo = p->cp_byte[p->units[w->first].cp_start];
      slice->b_hi = p->cp_byte[p->units[w->last].cp_end];
      slice->advance = 0;
      slice->edge_left = slice->edge_right = 0;
      j = w->last;
      add_empty_edges(slice, &p->units[w->first], true, false);
      add_empty_edges(slice, &p->units[w->last], false, true);
      continue;
    }
    if (!slice || slice->src != p->glyphs || slice->pr != run || slice->level != level || slice->hang != hang) {
      slice = &state->slices[ns++];
      slice->pr = run;
      slice->src = p->glyphs;
      slice->ellipsis = false;
      slice->hyphen = false;
      slice->level = level;
      slice->hang = hang;
      slice->g_lo = unit->g_lo;
      slice->g_hi = unit->g_hi;
      slice->b_lo = p->cp_byte[unit->cp_start];
      slice->b_hi = p->cp_byte[unit->cp_end];
      slice->advance = 0;
      slice->edge_left = slice->edge_right = 0;
    }
    add_empty_edges(slice, unit, true, true);
    if (p->cp_byte[unit->cp_start] < slice->b_lo) slice->b_lo = p->cp_byte[unit->cp_start];
    if (p->cp_byte[unit->cp_end] > slice->b_hi) slice->b_hi = p->cp_byte[unit->cp_end];
    if (unit->g_lo < slice->g_lo) slice->g_lo = unit->g_lo;
    if (unit->g_hi > slice->g_hi) slice->g_hi = unit->g_hi;
  }
  if (state->hyphenated) {
    const size_t at = p->cp_byte[p->units[ub - 1].cp_end];
    Slice * slice = &state->slices[ns++];

    for (size_t g = 0; g < state->hyphen_count; g++) {
      state->hyphen_glyphs[g].cluster = (uint32_t)at;
    }
    slice->pr = state->hyphen_run;
    slice->src = state->hyphen_glyphs;
    slice->ellipsis = false;
    slice->hyphen = true;
    slice->level = state->hyphen_run->level;
    slice->hang = false;
    slice->g_lo = 0;
    slice->g_hi = state->hyphen_count;
    slice->b_lo = slice->b_hi = at;
    slice->advance = 0;
    slice->edge_left = slice->edge_right = 0;
  }
  if (state->truncated) {
    size_t at = ub > ua ? p->cp_byte[p->units[ub - 1].cp_end]
        : (ua < p->unit_count ? p->cp_byte[p->units[ua].cp_start] : p->cp_byte[p->length]);
    Slice * slice = &state->slices[ns++];

    for (size_t g = 0; g < state->ellipsis_count; g++) {
      state->ellipsis_glyphs[g].cluster = (uint32_t)at;
    }
    slice->pr = state->ellipsis_run;
    slice->src = state->ellipsis_glyphs;
    slice->ellipsis = true;
    slice->hyphen = false;
    slice->level = p->para_level;
    slice->hang = false;
    slice->g_lo = 0;
    slice->g_hi = state->ellipsis_count;
    slice->b_lo = slice->b_hi = at;
    slice->advance = 0;
    slice->edge_left = slice->edge_right = 0;
  }
  for (size_t k = 0; k < ns; k++) state->levels[k] = state->slices[k].level;
  if (ns && guni_bidi_reorder(state->levels, ns, state->order, p->unit_count + 1) != GUNI_OK) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INTERNAL, 0, GFNT_GLYPH_NONE,
        "the line could not be put in visual order");
  }
  if (p->box_count) place_box_edges(state, ns);
  line->start = ua < p->unit_count ? p->cp_byte[p->units[ua].cp_start] : p->cp_byte[p->length];
  line->end = ub > ua ? p->cp_byte[p->units[ub - 1].cp_end] : line->start;
  if (state->vertical) {
    line->box.x = state->measured->top_y;
    line->box.width = state->measured->thickness;
    const GFNT_F26Dot6 half = (state->measured->thickness - state->measured->over_growth
        - state->measured->under_growth) / 2;
    line->ascent = half + state->measured->over_growth;
    line->descent = half + state->measured->under_growth;
  }
  else {
    line->box.y = state->measured->top_y;
    line->box.height = state->measured->gap < 0
        ? state->measured->ascent + state->measured->descent
        : state->measured->ascent + state->measured->descent + state->measured->gap;
    line->ascent = state->measured->ascent;
    line->descent = state->measured->descent;
    line->baseline = state->top_y + (state->measured->gap < 0 ? 0 : state->measured->gap / 2)
        + state->measured->ascent;
  }
  state->slice_count = ns;
  return GLAYINLINE_OK;
}

/** Record the phase results and apply physical alignment to every line. */
static void layout_process_finish(LayoutState * state, const LI_Paragraph * p,
    GFNT_F26Dot6 width, bool vertical, bool para_rtl, PGlyph * spool,
    size_t spool_len, size_t spool_cap, size_t run_used, size_t glyph_used,
    bool truncated, GFNT_F26Dot6 y, GFNT_F26Dot6 widest) {
  state->spool = spool;
  state->spool_len = spool_len;
  state->spool_cap = spool_cap;
  state->run_used = run_used;
  state->glyph_used = glyph_used;
  state->any_truncated = truncated;
  state->y = y;
  state->widest = widest;
  state->ink = glayinline_lay_align_lines(p, state->lines, state->line_count,
      state->band_starts, state->band_widths, width, widest, y, para_rtl, vertical);
}

/** Run measurement, justification, visual-run construction, placement, then alignment. */
static GLAYINLINE_Result layout_process_lines(const LI_Paragraph * p, GFNT_F26Dot6 width,
    bool vertical, bool para_rtl, LayoutState * state, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = state->allocator;
  size_t * starts = state->starts, * order = state->order;
  Slice * slices = state->slices;
  uint8_t * slice_levels = state->slice_levels, * gjf = state->gjf;
  GFNT_F26Dot6 * ew = state->ew, * tabadv = state->tabadv;
  uint32_t * gk = state->gk;
  KReshape * kres = state->kres;
  PGlyph * spool = state->spool;
  size_t spool_len = state->spool_len, spool_cap = state->spool_cap;
  bool * hyphened = state->hyphened;
  LI_Line * lines = state->lines;
  LI_LineRun * runs = state->runs;
  LI_PlacedGlyph * placed = state->placed;
  size_t line_count = state->line_count, total_lines = state->total_lines;
  GFNT_F26Dot6 * band_starts = state->band_starts, * band_widths = state->band_widths;
  GFNT_F26Dot6 * line_tops = state->line_tops;
  size_t run_used = state->run_used, glyph_used = state->glyph_used;
  bool more = state->more, any_truncated = false;
  GFNT_F26Dot6 y = 0, widest = 0;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  // Lines of one box share a thickness and a baseline: the tallest of each, as one line would have.
  GFNT_F26Dot6 * box_ascent = allocator->calloc_fn(allocator->ctx, 5 * (line_count + 1), sizeof *box_ascent);
  GFNT_F26Dot6 * box_descent = box_ascent ? box_ascent + line_count + 1 : NULL;
  GFNT_F26Dot6 * box_thickness = box_ascent ? box_ascent + 2 * (line_count + 1) : NULL;
  GFNT_F26Dot6 * box_over = box_ascent ? box_ascent + 3 * (line_count + 1) : NULL;
  GFNT_F26Dot6 * box_under = box_ascent ? box_ascent + 4 * (line_count + 1) : NULL;
  bool shared = false;

  if (!box_ascent) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
  }
  for (size_t li = 1; li < line_count; li++) {
    shared = shared || state->box_of[li] == state->box_of[li - 1];
  }
  for (size_t li = 0; shared && li < line_count; li++) {
    LayoutLineState m = glayinline_lay_measure_line(p, starts[li], starts[li + 1], band_widths[li], line_tops[li],
        p->options.tabs_from_container ? band_starts[li] : 0, ew, tabadv, state->ruby_reclaim, state->spacing_trim);
    const size_t b = state->box_of[li] < line_count ? state->box_of[li] : line_count;

    if (m.ascent > box_ascent[b]) box_ascent[b] = m.ascent;
    if (m.descent > box_descent[b]) box_descent[b] = m.descent;
    const GFNT_F26Dot6 base = m.thickness - m.over_growth - m.under_growth;
    if (base > box_thickness[b]) box_thickness[b] = base;
    if (m.over_growth > box_over[b]) box_over[b] = m.over_growth;
    if (m.under_growth > box_under[b]) box_under[b] = m.under_growth;
  }

  for (size_t li = 0; li < line_count; li++) {
    size_t ua = starts[li];
    size_t ub = starts[li + 1];
    LI_Line * line = &lines[li];
    GFNT_F26Dot6 line_width = band_widths[li];
    GFNT_F26Dot6 line_top = line_tops[li];
    GFNT_F26Dot6 tab_origin = p->options.tabs_from_container ? band_starts[li] : 0;
    LayoutLineState line_state = glayinline_lay_measure_line(p, ua, ub, line_width, line_top, tab_origin,
        ew, tabadv, state->ruby_reclaim, state->spacing_trim);
    size_t hang_from;
    size_t ns = 0;
    PlacementState placement = {0};
    PGlyph ell_g[ELL_GLYPHS];
    size_t ell_n = 0;
    GFNT_F26Dot6 ell_w = 0, natural = 0, extra = 0, extra_rem = 0;
    PRun ell_run;
    LineReshape reshape;
    PGlyph hy_g[ELL_GLYPHS];
    size_t hy_n = 0;
    GFNT_F26Dot6 hy_w = 0;
    PRun hy_run;
    bool hy_line = false;
    bool trunc_line = false;
    bool bounded = line_width != LI_LAYOUT_UNBOUNDED;

    line_state.start_offset = band_starts[li];
    if (shared) {
      const size_t b = state->box_of[li] < line_count ? state->box_of[li] : line_count;

      line_state.ascent = box_ascent[b];
      line_state.descent = box_descent[b];
      line_state.thickness = box_thickness[b] + box_over[b] + box_under[b];
      line_state.over_growth = box_over[b];
      line_state.under_growth = box_under[b];
    }

    if (line_state.invalid) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line metrics exceed the supported layout range");
      break;
    }

    hang_from = line_state.hang_from;
    natural = line_state.natural;
    if (hyphened[li] && ub > ua) {
      // The line ends inside a word: a hyphen follows its last letter, and takes room.
      const PRun * last = &p->runs[p->units[ub - 1].run];

      r = glayinline_lay_shape_string_face(p, last->span, p->hyphen_face[last->span], &p->hyphen_cp[last->span], 1,
          hy_g, &hy_n, &hy_w, &hy_run, glayinline_lay_hyphen_orientation(p, last->span), -1, ELL_GLYPHS, error);
      if (r != GLAYINLINE_OK) {
        state->spool = spool;
        state->spool_len = spool_len;
        state->spool_cap = spool_cap;
        allocator->free_fn(allocator->ctx, box_ascent);
        return r;
      }
      hy_run.level = last->level;
      hy_line = true;
      natural += hy_w;
    }
    if (p->ell_count
        && ((p->options.max_lines && li + 1 == line_count && (more || (bounded && natural > line_width)))
            || (p->options.overflow_ellipsis && bounded && natural > line_width))) {
      size_t span = ub > ua ? p->runs[p->units[ub - 1].run].span
                            : (ua < p->unit_count ? p->runs[p->units[ua].run].span
                                                  : 0);

      r = glayinline_lay_shape_string(p, span, p->ell, p->ell_count, ell_g, &ell_n, &ell_w,
          &ell_run, -1, error);
      if (r != GLAYINLINE_OK) {
        state->spool = spool;
        state->spool_len = spool_len;
        state->spool_cap = spool_cap;
        allocator->free_fn(allocator->ctx, box_ascent);
        return r;
      }
      if (bounded) {
        GFNT_F26Dot6 room = line_width - ell_w, used = 0;
        size_t k = ua;

        while (k < ub && used + ew[k] <= room) {
          used += ew[k];
          k++;
        }
        ub = k;
      }
      while (ub > ua && p->units[ub - 1].space) {
        ub--;
      }
      hang_from = ub;
      trunc_line = true;
      hy_line = false;   // the mark takes the hyphen's place
      any_truncated = true;
    }
    if (more && li + 1 == line_count) {
      any_truncated = true;
    }
    r = glayinline_lay_reshape_line(p, ua, ub, state->spacing_trim, state->ruby_reclaim,
        &reshape, error);
    if (r != GLAYINLINE_OK) {
      state->spool = spool;
      state->spool_len = spool_len;
      state->spool_cap = spool_cap;
      return r;
    }
    natural += reshape.delta;
    {
      JustificationState justification = {
          p, allocator, gjf, gk, kres, &spool, &spool_len, &spool_cap
      };

      r = glayinline_lay_justify_line(&justification, line, ua, ub, hang_from, natural,
          line_width, li, total_lines, bounded, trunc_line,
          &extra, &extra_rem, error);
      if (r != GLAYINLINE_OK) {
        glayinline_lay_reshape_free(p, &reshape);
        state->spool = spool;
        state->spool_len = spool_len;
        state->spool_cap = spool_cap;
        allocator->free_fn(allocator->ctx, box_ascent);
        return r;
      }
    }
    {
      LineBuildState build = {
        p, slices, slice_levels, order, line, ua, ub, hang_from, 0,
        hy_line, trunc_line, vertical, hy_g, ell_g, hy_n, ell_n,
        &hy_run, &ell_run, &line_state, line_top, &reshape, state->boxes_on_line, state->boxes_found
      };

      r = build_line_slices(&build, error);
      if (r != GLAYINLINE_OK) {
        glayinline_lay_reshape_free(p, &reshape);
        state->spool = spool;
        state->spool_len = spool_len;
        state->spool_cap = spool_cap;
        allocator->free_fn(allocator->ctx, box_ascent);
        return r;
      }
      ns = build.slice_count;
    }
    placement.paragraph = p;
    placement.slices = slices;
    placement.order = order;
    placement.runs = runs;
    placement.run_used = &run_used;
    placement.placed = placed;
    placement.glyph_used = &glyph_used;
    placement.gjf = gjf;
    placement.gk = gk;
    placement.kres = kres;
    placement.spool = spool;
    placement.tabadv = tabadv;
    placement.ruby_reclaim = state->ruby_reclaim;
    placement.spacing_trim = state->spacing_trim;
    placement.unit_start = ua;
    placement.unit_end = ub;
    placement.end_hang = line_state.end_hang;
    placement.start_hang = line_state.start_hang;
    placement.extra = extra;
    placement.extra_rem = extra_rem;
    placement.vertical = vertical;
    placement.inline_mode = line_state.gap < 0;
    placement.line_ascent = line_state.ascent;
    placement.line_descent = line_state.descent;
    glayinline_lay_place_line(&placement, line, ns);
    glayinline_lay_reshape_free(p, &reshape);
    if (placement.failed) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line alignment exceeds the supported layout range");
      break;
    }
    line->truncated = trunc_line;
    line->box_index = state->box_of[li];
    line->segment = state->seg_of[li];
    line->last = ub >= p->unit_count || (ub > ua && p->units[ub - 1].hard);
    line->offset = line_state.start_offset - placement.lead;
    if (ua == p->unit_count && p->trail_empty_width > 0) line->extent = p->trail_empty_width;
    if (line->extent > widest) {
      widest = line->extent;
    }
    {
      GFNT_F26Dot6 line_height = vertical ? line->box.width : line->box.height;
      if (line_top <= INT32_MAX - line_height && line_top + line_height > y) {
        y = line_top + line_height;
      }
    }
  }
  allocator->free_fn(allocator->ctx, box_ascent);
  layout_process_finish(state, p, width, vertical, para_rtl, spool, spool_len,
      spool_cap, run_used, glyph_used, any_truncated, y, widest);
  return r;
}





GLAYINLINE_Result glayinline_engine_paragraph_layout(const LI_Paragraph * p, GFNT_F26Dot6 width,
    LI_Layout * out, GLAYINLINE_Error * error) {
  return paragraph_layout_internal(p, width, NULL, out, error);
}

static GLAYINLINE_Result paragraph_layout_internal(const LI_Paragraph * p, GFNT_F26Dot6 width,
    const LI_FlowSpec * spec, LI_Layout * out, GLAYINLINE_Error * error) {
  LayoutState state = {0};
  const LI_LineConstraint * constraint = spec ? spec->band : NULL;
  const bool flow = spec != NULL;
  LI_FlowSpec local;
  bool para_rtl;
  const bool vertical = p ? p->vertical : false;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  glayinline_error_clear(error);
  if (!p || !out || width < 0 || (spec && !spec->boxes)) return GLAYINLINE_ERR_INVALID;
  if (!flow && width != LI_LAYOUT_UNBOUNDED
      && (int64_t)width - p->options.text_indent > INT32_MAX) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "line indentation exceeds the supported coordinate range");
  }
  if (spec) {
    // The unit the text starts at: a byte that begins one, the start, or the end.
    local = *spec;
    local.start_unit = 0;
    if (spec->start_byte) {
      size_t u = 0;

      while (u < p->unit_count && p->cp_byte[p->units[u].cp_start] < spec->start_byte) {
        u++;
      }
      if (u < p->unit_count ? p->cp_byte[p->units[u].cp_start] != spec->start_byte
                            : spec->start_byte != p->cp_byte[p->length]) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, spec->start_byte, GFNT_GLYPH_NONE,
            "the start byte is inside a character");
      }
      local.start_unit = u;
    }
    local.end_unit = p->unit_count;
    if (spec->end_byte && spec->end_byte != p->cp_byte[p->length]) {
      size_t u = 0;

      while (u < p->unit_count && p->cp_byte[p->units[u].cp_start] < spec->end_byte) {
        u++;
      }
      if (u >= p->unit_count || p->cp_byte[p->units[u].cp_start] != spec->end_byte) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, spec->end_byte, GFNT_GLYPH_NONE,
            "the end byte is not the start of a character");
      }
      if (u <= local.start_unit) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, spec->end_byte, GFNT_GLYPH_NONE,
            "the end byte is not after the start byte");
      }
      local.end_unit = u;
    }
    spec = &local;
  }
  para_rtl = (p->para_level & 1) != 0;
  state.allocator = p->allocator;
  r = layout_state_allocate(&state, p, flow ? LI_LAYOUT_UNBOUNDED : width,
      spec, error);
  if (r != GLAYINLINE_OK) goto done;
  if (constraint && !state.more && !state.stopped_by_budget) {
    glayinline_lay_flow_wrap_optimize(p, constraint, &state);
    glayinline_lay_flow_avoid_short_last_line(p, constraint, &state);
  }
  else if (spec && !state.allowed && !state.more && !state.stopped_by_budget) {
    glayinline_lay_boxes_wrap_optimize(p, &state);
  }
  if (!flow) {
    state.next_unit = p->unit_count;
  }
  if (state.more) {
    state.next_unit = state.starts[state.line_count];
  }
  r = layout_process_lines(p, flow ? 0 : width, vertical, para_rtl, &state, error);
  if (r != GLAYINLINE_OK) goto done;
  r = glayinline_lay_add_line_annotations(p, state.lines, state.line_count, error);
  if (r != GLAYINLINE_OK) goto done;
  state.ink = (LI_Rect){0};
  bool ink_set = false;
  for (size_t li = 0; li < state.line_count; li++) {
    const LI_Rect * ink = &state.lines[li].ink;
    if (ink->width <= 0 || ink->height <= 0) continue;
    if (!ink_set) {
      state.ink = *ink;
      ink_set = true;
    }
    else if (!glayinline_lay_layout_union_rect(&state.ink, ink)) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, state.lines[li].start,
          GFNT_GLYPH_NONE, "layout ink bounds exceed the supported coordinate range");
      goto done;
    }
  }
  if (flow) {
    width = 0;
    for (size_t li = 0; li < state.line_count; li++) {
      int64_t end = (int64_t)state.band_starts[li] + state.band_widths[li];
      if (end > width) width = (GFNT_F26Dot6)end;
    }
  }
  layout_state_finish(&state, out, p, width, vertical, state.y, state.widest,
      state.line_count, state.any_truncated, state.ink);
  return GLAYINLINE_OK;
done:
  layout_state_free(&state);
  return r;
}

/** The one-band callback as boxes: a band is one segment, of no width when it has no room. */
static GLAYINLINE_Result band_boxes(void * ctx, GFNT_F26Dot6 top, GFNT_F26Dot6 height, LI_Segment * segments,
    size_t capacity, size_t * count, GFNT_F26Dot6 * next_top) {
  const LI_LineConstraint * constraint = ctx;
  LI_Band band = {0};
  GLAYINLINE_Result r = constraint->band(constraint->ctx, top, height, &band);

  (void)capacity;
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if (band.width < 0 || band.next_top < 0 || (int64_t)band.start + band.width > INT32_MAX) {
    return GLAYINLINE_ERR_INVALID;
  }
  segments[0].start = band.start;
  segments[0].width = band.width;
  *count = 1;
  *next_top = band.next_top;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_engine_paragraph_layout_flow(const LI_Paragraph * p,
    const LI_LineConstraint * constraint, LI_Layout * out, GLAYINLINE_Error * error) {
  LI_FlowSpec spec;

  if (!constraint || !constraint->band) return GLAYINLINE_ERR_INVALID;
  memset(&spec, 0, sizeof spec);
  spec.boxes = band_boxes;
  spec.ctx = (void *)constraint;
  spec.band = constraint;
  spec.block_limit = INT32_MAX;
  spec.max_segments = 1;
  spec.max_queries = p ? (p->unit_count > (SIZE_MAX - 16) / 2 ? UINT64_MAX : 2 * (uint64_t)p->unit_count + 16) : 0;
  return paragraph_layout_internal(p, LI_LAYOUT_UNBOUNDED, &spec, out, error);
}

GLAYINLINE_Result glayinline_engine_paragraph_layout_boxes(const LI_Paragraph * p, const LI_FlowSpec * spec,
    LI_Layout * out, GLAYINLINE_Error * error) {
  if (!spec || !spec->boxes || !p) return GLAYINLINE_ERR_INVALID;
  return paragraph_layout_internal(p, LI_LAYOUT_UNBOUNDED, spec, out, error);
}
