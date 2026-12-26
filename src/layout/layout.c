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

static GLAYINLINE_Result paragraph_layout_internal(const LI_Paragraph * p, LI_Room room,
    const LI_FlowSpec * spec, LI_Layout * out, GLAYINLINE_Error * error);

void glayinline_engine_layout_free(LI_Layout * layout) {
  if (!layout || !layout->allocator) {
    return;
  }
  for (size_t li = 0; li < layout->line_count; li++) {
    LI_Line * line = &layout->lines[li];
    glayinline_lay_free_line_annotation_tree(layout->allocator,
        (LI_LineAnnotation *)line->annotations, line->annotation_count);
    layout->allocator->free_fn(layout->allocator->ctx, (void *)line->boxes);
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
  const GFNT_F26Dot6 * ruby_reclaim;
  GFNT_F26Dot6 top_y;
  const LineReshape * reshape;   // stretches at the line's edges that take glyphs of their own
  BoxOnLine * boxes_on_line;     // one per inline box, all unused between lines
  size_t * boxes_found;          // the boxes of this line, as indices
  size_t * box_chain, * box_tokens;
  size_t * aug_slice;            // the reorder's entries: a slice, or SIZE_MAX for an isolate's initiator or PDI
  FragEdge * frag_edges;         // the edges a cloned box has between its fragments on this line
  size_t frag_edge_count;
  /* line-padding: the slices at the line's two visual ends that take it (SIZE_MAX for none), and how much. */
  size_t pad_left_at, pad_right_at;
  GFNT_F26Dot6 pad_left, pad_right;
  size_t * box_open;
  SideEdge * side_edges;
  size_t side_edge_count, found_count;
} LineBuildState;

/**
 * css-overflow-4 rebalances what a clamp keeps, though a line of it then grows, and nothing but laying the flow again
 * moves what comes after such a line: the flow is laid again, its lines up to the clamp ending where the balanced ones
 * do. Only where @p spec lets the boxes be asked for again and nothing is anchored in the text.
 */
static GLAYINLINE_Result clamp_rebalance(const LI_Paragraph * p, const LI_FlowSpec * spec, LayoutState * state,
    GLAYINLINE_Error * error) {
  if (!p->ell_balance || !spec->balance_heights || spec->anchor_count || spec->line_end_count || !state->line_count
      || state->allowed || state->keep_lines || state->stopped_by_budget) {
    return GLAYINLINE_OK;
  }
  size_t * ends = p->allocator->calloc_fn(p->allocator->ctx, state->line_count, sizeof *ends);
  if (!ends) return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
  GLAYINLINE_Result r = GLAYINLINE_OK;
  state->starts[state->line_count] = state->next_unit;
  const size_t listed = glayinline_lay_boxes_wrap_optimize(p, state, ends);
  if (listed) {
    LI_FlowSpec again = *spec;

    again.line_ends = ends;
    again.line_end_count = listed;
    r = glayinline_lay_flow_boxes(p, &again, state, error);
  }
  p->allocator->free_fn(p->allocator->ctx, ends);
  return r;
}

/** Reserve every paragraph and output buffer before placement begins. */
static GLAYINLINE_Result layout_state_allocate(LayoutState * state, const LI_Paragraph * p,
    LI_Room room, const LI_FlowSpec * spec, GLAYINLINE_Error * error) {
  const GFNT_F26Dot6 width = room.width;
  const GLAYINLINE_Allocator * allocator = state->allocator;
  GFNT_F26Dot6 max_content;

  if (glayinline_engine_paragraph_max_content(p, &max_content, NULL) != GLAYINLINE_OK) {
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
  /* Room for every isolate initiator and PDI besides the slices of a line (build_line_slices). */
  state->order = allocator->calloc_fn(allocator->ctx, p->unit_count + 4 + p->iso_count,
      sizeof *state->order);
  state->slice_levels = allocator->calloc_fn(allocator->ctx, p->unit_count + 4 + p->iso_count, 1);
  state->ew = allocator->calloc_fn(allocator->ctx, p->unit_count + 1, sizeof *state->ew);
  state->tabadv = allocator->calloc_fn(allocator->ctx, p->glyph_count + 1,
      sizeof *state->tabadv);
  /* Two rows: what each glyph gives back of its advance, and how much of that is on its left. Then two for each
   * annotation: how far it hangs over what is before its base, and after (glayinline_lay_measure_line()). */
  state->ruby_reclaim = allocator->calloc_fn(allocator->ctx, 2 * (p->glyph_count + 1) + 2 * p->annotation_count,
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
  state->top_rests = allocator->calloc_fn(allocator->ctx, p->unit_count + 2, sizeof *state->top_rests);
  state->start_parts = allocator->calloc_fn(allocator->ctx, p->unit_count + 2, sizeof *state->start_parts);
  state->width_parts = allocator->calloc_fn(allocator->ctx, p->unit_count + 2, sizeof *state->width_parts);
  state->box_of = allocator->calloc_fn(allocator->ctx, p->unit_count + 2, sizeof *state->box_of);
  state->boxes_on_line = allocator->calloc_fn(allocator->ctx, p->box_count + 1, sizeof(BoxOnLine));
  state->boxes_found = allocator->calloc_fn(allocator->ctx, p->box_count + 1, sizeof *state->boxes_found);
  state->box_chain = allocator->calloc_fn(allocator->ctx, p->box_count + 1, sizeof *state->box_chain);
  state->box_open = allocator->calloc_fn(allocator->ctx, p->box_count + 1, sizeof *state->box_open);
  state->side_edges = allocator->calloc_fn(allocator->ctx, 2 * (p->box_count + p->box_frag_count) + 1,
      sizeof *state->side_edges);
  state->box_tokens = allocator->calloc_fn(allocator->ctx, 2 * p->box_count + 1, sizeof *state->box_tokens);
  state->frag_edges = allocator->calloc_fn(allocator->ctx, 2 * p->box_frag_count + 1, sizeof *state->frag_edges);
  state->seg_of = allocator->calloc_fn(allocator->ctx, p->unit_count + 2, sizeof *state->seg_of);
  state->aug_slice = allocator->calloc_fn(allocator->ctx, p->unit_count + 4 + p->iso_count, sizeof *state->aug_slice);
  if (!state->starts || !state->slices || !state->order || !state->slice_levels
      || !state->ew || !state->tabadv || !state->ruby_reclaim || !state->spacing_trim || !state->gjf
      || !state->hyphened || !state->gk
      || !state->kres || !state->cand_at || !state->cand_fit || !state->band_starts
      || !state->band_widths || !state->line_tops || !state->top_rests || !state->box_of || !state->seg_of || !state->aug_slice
      || !state->boxes_on_line || !state->boxes_found || !state->start_parts || !state->width_parts
      || !state->box_chain || !state->box_tokens || !state->frag_edges || !state->box_open || !state->side_edges) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for the layout");
  }
  state->container = spec ? spec->container : width;
  if (!spec) {
    state->line_count = glayinline_lay_break_lines_balanced(p, room, state->starts, state->hyphened,
        state->cand_at, state->cand_fit, state->band_starts, state->band_widths);
    const size_t kept = p->options.max_lines;
    if (p->options.text_wrap_style == GLAYINLINE_TEXT_WRAP_BALANCE && kept && state->line_count > kept
        && width != LI_LAYOUT_UNBOUNDED) {
      /* css-overflow-4: the lines were broken as `stable`; cut at the clamp, make room for the mark on the last line
       * kept, and balance what is left. */
      LI_Length mark = {0, 0};
      size_t limit = state->starts[kept];

      if (p->ell_count) {
        PGlyph ell_g[ELL_GLYPHS];
        size_t ell_n = 0;
        PRun ell_run;
        const size_t span = p->runs[p->units[limit - 1].run].span;
        GLAYINLINE_Result r = glayinline_lay_shape_string(p, span, p->ell, p->ell_count, ell_g, &ell_n, &mark.steps,
            &ell_run, -1, error);

        if (r != GLAYINLINE_OK) return r;
        mark.part = (LI_Part)glayinline_lay_glyphs_part(ell_g, ell_n);
        limit = glayinline_lay_clamp_cut(p, kept - 1, state->starts[kept - 1], limit, room, mark);
      }
      glayinline_lay_rebalance_kept(p, room, kept, limit, mark, state->starts, state->hyphened);
    }
    if (p->ell_balance && p->ell_box_hi && width != LI_LAYOUT_UNBOUNDED) {
      /* css-overflow-4: after the block ellipsis is inserted, what is kept (through the line that holds it) is
       * rebalanced; the mark is content of that line, which still ends where it did. */
      size_t n = 0;
      while (n < state->line_count && state->starts[n] != p->ell_line_unit) n++;
      if (n > 0 && n < state->line_count && n <= 10) {
        size_t stable_starts[11];
        bool stable_hyphened[11];
        memcpy(stable_starts, state->starts, (n + 1) * sizeof *stable_starts);
        memcpy(stable_hyphened, state->hyphened, (n + 1) * sizeof *stable_hyphened);
        glayinline_lay_rebalance_kept(p, room, n + 1, n + 1 < state->line_count ? state->starts[n + 1] : p->unit_count,
            (LI_Length){0, 0}, state->starts, state->hyphened);
        /* A last line that would no longer hold the whole mark is not a balance of the kept text: keep the stable ones. */
        if (state->starts[n] > p->ell_box_lo) {
          memcpy(state->starts, stable_starts, (n + 1) * sizeof *stable_starts);
          memcpy(state->hyphened, stable_hyphened, (n + 1) * sizeof *stable_hyphened);
        }
      }
    }
    if (p->ell_balance && p->clamp_unit && width != LI_LAYOUT_UNBOUNDED) {
      /* css-overflow-4: a clamp with no mark keeps the lines before its cut, which are rebalanced as a set. */
      size_t n = 0;
      while (n < state->line_count && state->starts[n] < p->clamp_unit) n++;
      if (n >= 2 && n <= 10 && n < state->line_count && state->starts[n] == p->clamp_unit) {
        glayinline_lay_rebalance_kept(p, room, n, p->clamp_unit, (LI_Length){0, 0}, state->starts, state->hyphened);
      }
    }
    GFNT_F26Dot6 top = 0;
    for (size_t li = 0; li < state->line_count; li++) {
      LI_Band band = {.width = width, .width_part = room.part};

      if (!glayinline_lay_indent_band(p, li, state->starts[li], &band)) band.width_part = room.part;
      state->start_parts[li] = band.start_part;
      state->width_parts[li] = band.width_part;
      /* The entry past the last line is not filled in yet, so the last line is measured to the text's end. */
      LayoutLineState measured = glayinline_lay_measure_line(p, state->starts[li],
          li + 1 < state->line_count ? state->starts[li + 1] : p->unit_count,
          (LI_Room){state->band_widths[li], band.width_part}, top,
          glayinline_lay_tab_origin(p, state->starts[li], state->band_starts[li], state->band_widths[li], state->container),
          state->ew, state->tabadv, state->ruby_reclaim, state->spacing_trim);
      if (measured.invalid || measured.thickness < 0) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
            "line metrics exceed the supported layout range");
      }
      top = (GFNT_F26Dot6)glayinline_lay_line_place(state, top, measured.thickness);
      state->line_tops[li] = top;
      top += measured.thickness;
    }
  }
  else {
    GLAYINLINE_Result r = glayinline_lay_flow_boxes(p, spec, state, error);

    if (r == GLAYINLINE_OK) r = clamp_rebalance(p, spec, state, error);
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
  /* A run for every unit is the most there can be, and a line has a few: the block is not cleared here, but each run and glyph where
   * it is taken (glayinline_lay_place_line()), so that the rest of it is never touched. */
  state->storage = allocator->malloc_fn(allocator->ctx, state->total_bytes);
  if (!state->lines || !state->storage) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
        "no memory for the layout");
  }
  state->runs = (LI_LineRun *)state->storage;
  state->placed = (LI_PlacedGlyph *)(state->storage + state->runs_bytes);
  return GLAYINLINE_OK;
}

/**
 * Make room for @p growth more placed glyphs than the paragraph has: a stretch at a line's edge that is shaped again can be more
 * glyphs than it was (a font may write a letter in one glyph beside another and in many alone). What the first @p lines_done
 * lines placed moves with the storage.
 */
static GLAYINLINE_Result make_growth_room(LayoutState * state, size_t lines_done, size_t run_used, size_t glyph_used, size_t growth,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = state->allocator;

  if (growth > state->growth_room) {
    const size_t held = (state->total_bytes - state->runs_bytes) / sizeof *state->placed;
    uint8_t * storage = NULL;

    /* Half as much again as there is, so that a text of many such lines moves a few times. */
    if (growth <= (SIZE_MAX - state->total_bytes) / sizeof *state->placed - held / 2) {
      const size_t more = growth + held / 2, bytes = state->total_bytes + more * sizeof *state->placed;

      storage = allocator->malloc_fn(allocator->ctx, bytes);
      if (storage) {
        LI_LineRun * runs = (LI_LineRun *)storage;
        LI_PlacedGlyph * placed = (LI_PlacedGlyph *)(storage + state->runs_bytes);

        memcpy(runs, state->runs, run_used * sizeof *runs);
        memcpy(placed, state->placed, glyph_used * sizeof *placed);
        for (size_t k = 0; k < run_used; k++) {
          runs[k].glyphs = placed + (runs[k].glyphs - state->placed);
        }
        for (size_t li = 0; li < lines_done; li++) {
          state->lines[li].runs = runs + (state->lines[li].runs - state->runs);
        }
        allocator->free_fn(allocator->ctx, state->storage);
        state->storage = storage;
        state->runs = runs;
        state->placed = placed;
        state->total_bytes = bytes;
        state->growth_room += more;
      }
    }
    if (!storage) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for a reshaped stretch");
    }
  }
  state->growth_room -= growth;
  return GLAYINLINE_OK;
}

static void layout_state_free(LayoutState * state) {
  const GLAYINLINE_Allocator * allocator = state->allocator;

  for (size_t li = 0; state->lines && li < state->line_count; li++) {
    LI_Line * line = &state->lines[li];
    glayinline_lay_free_line_annotation_tree(allocator,
        (LI_LineAnnotation *)line->annotations, line->annotation_count);
    allocator->free_fn(allocator->ctx, (void *)line->boxes);
  }

  allocator->free_fn(allocator->ctx, state->allowed);
  allocator->free_fn(allocator->ctx, state->starts);
  allocator->free_fn(allocator->ctx, state->band_starts);
  allocator->free_fn(allocator->ctx, state->band_widths);
  allocator->free_fn(allocator->ctx, state->start_parts);
  allocator->free_fn(allocator->ctx, state->width_parts);
  allocator->free_fn(allocator->ctx, state->line_tops);
  allocator->free_fn(allocator->ctx, state->top_rests);
  allocator->free_fn(allocator->ctx, state->box_of);
  allocator->free_fn(allocator->ctx, state->boxes_on_line);
  allocator->free_fn(allocator->ctx, state->boxes_found);
  allocator->free_fn(allocator->ctx, state->box_chain);
  allocator->free_fn(allocator->ctx, state->box_tokens);
  allocator->free_fn(allocator->ctx, state->box_open);
  allocator->free_fn(allocator->ctx, state->side_edges);
  allocator->free_fn(allocator->ctx, state->frag_edges);
  allocator->free_fn(allocator->ctx, state->seg_of);
  allocator->free_fn(allocator->ctx, state->aug_slice);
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
  allocator->free_fn(allocator->ctx, state->no_hyphen);
  allocator->free_fn(allocator->ctx, state->groups);
  allocator->free_fn(allocator->ctx, state->cand_at);
  allocator->free_fn(allocator->ctx, state->cand_fit);
  allocator->free_fn(allocator->ctx, state->lines);
  allocator->free_fn(allocator->ctx, state->storage);
}

/**
 * Give back what the lines did not take of the storage: there is room for a run for every unit, a line has a few, and the result is
 * held as long as the caller holds the layout. What the lines point at moves with it.
 */
static GLAYINLINE_Result layout_state_trim(LayoutState * state, size_t line_count, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = state->allocator;
  size_t run_used = 0, glyph_used = 0, runs_bytes, bytes;
  uint8_t * storage;

  for (size_t li = 0; li < line_count; li++) {
    const LI_Line * line = &state->lines[li];

    for (size_t k = 0; line->runs && k < line->run_count; k++) {
      const size_t run = (size_t)(line->runs - state->runs) + k;
      const size_t end = line->runs[k].glyphs ? (size_t)(line->runs[k].glyphs - state->placed) + line->runs[k].glyph_count : 0;

      run_used = run + 1 > run_used ? run + 1 : run_used;
      glyph_used = end > glyph_used ? end : glyph_used;
    }
  }
  runs_bytes = run_used * sizeof *state->runs;
  bytes = runs_bytes + glyph_used * sizeof *state->placed;
  if (bytes >= state->total_bytes) {
    return GLAYINLINE_OK;
  }
  storage = allocator->malloc_fn(allocator->ctx, bytes ? bytes : 1);
  if (!storage) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
  }
  {
    LI_LineRun * runs = (LI_LineRun *)storage;
    LI_PlacedGlyph * placed = (LI_PlacedGlyph *)(storage + runs_bytes);

    memcpy(runs, state->runs, run_used * sizeof *runs);
    memcpy(placed, state->placed, glyph_used * sizeof *placed);
    for (size_t li = 0; li < line_count; li++) {
      LI_Line * line = &state->lines[li];

      if (!line->runs) {
        continue;
      }
      line->runs = runs + (line->runs - state->runs);
      for (size_t k = 0; k < line->run_count; k++) {
        LI_LineRun * run = (LI_LineRun *)&line->runs[k];

        if (run->glyphs) {
          run->glyphs = placed + (run->glyphs - state->placed);
        }
      }
    }
    allocator->free_fn(allocator->ctx, state->storage);
    state->storage = storage;
    state->runs = runs;
    state->placed = placed;
    state->runs_bytes = runs_bytes;
    state->total_bytes = bytes;
  }
  return GLAYINLINE_OK;
}

/** Transfer the completed buffers to the public result, then release scratch storage. */
static void layout_state_finish(LayoutState * state, LI_Layout * out,
    const LI_Paragraph * p, GFNT_F26Dot6 width, bool vertical, GFNT_F26Dot6 y,
    GFNT_F26Dot6 widest, size_t line_count, bool truncated, LI_Rect ink) {
  out->lines = state->lines;
  out->line_count = line_count;
  out->writing_mode = p->mode;
  out->text_orientation = p->options.text_orientation;
  out->dominant_baseline = glayinline_lay_resolve_baseline(p, p->options.dominant_baseline);
  out->dominant_baseline_height = p->fallback_metrics.base;
  out->width = vertical ? y : width == LI_LAYOUT_UNBOUNDED ? widest : width;
  out->height = vertical ? (width == LI_LAYOUT_UNBOUNDED ? widest : width) : y;
  out->truncated = truncated;
  out->next_byte = state->next_unit >= p->unit_count ? p->cp_byte[p->length] : p->cp_byte[p->units[state->next_unit].cp_start];
  out->stopped_by_budget = state->stopped_by_budget;
  out->clamped = state->clamped;
  out->ink = ink;
  out->allocator = state->allocator;
  out->storage_ = state->storage;
  out->paragraph_ = p;
  state->lines = NULL;
  state->storage = NULL;
  layout_state_free(state);
}

static GFNT_F26Dot6 add_edge(GFNT_F26Dot6 sum, int64_t edge) {
  const int64_t v = (int64_t)sum + edge;
  return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)v;
}

/** Put the room of the empty boxes before and after a unit on its slice's sides, by the way the slice reads. */
static void add_empty_edges(const LineBuildState * state, Slice * slice, size_t at, bool before, bool after) {
  const LI_Paragraph * p = state->paragraph;
  const Unit * unit = &p->units[at];
  const BoxGoing * from = at == state->unit_start ? glayinline_lay_going(p, at) : NULL;
  const BoxGoing * to = glayinline_lay_going(p, state->unit_end);
  const bool rtl = slice->level & 1;

  if (before) {
    GFNT_F26Dot6 * side = rtl ? &slice->edge_right : &slice->edge_left;
    *side = add_edge(*side, unit->rare->empty_before);
    if (p->edge_parts) *(rtl ? &slice->right_part : &slice->left_part) += p->edge_parts[at].empty_before;
    if (from) {   // what goes on from the line before
      *side = add_edge(*side, from->width);
      *(rtl ? &slice->right_part : &slice->left_part) += from->part;
    }
  }
  if (after) {
    GFNT_F26Dot6 * side = rtl ? &slice->edge_left : &slice->edge_right;
    *side = add_edge(*side, unit->rare->empty_after);
    if (p->edge_parts) *(rtl ? &slice->left_part : &slice->right_part) += p->edge_parts[at].empty_after;
    if (to && to->unit == at) {   // what goes on to the next
      *side = add_edge(*side, -to->empty_width);
      *(rtl ? &slice->left_part : &slice->right_part) -= to->empty_part;
    }
  }
}

/**
 * 1 + the box a slice's text is in, or 0. White space that collapsed away where a line starts is not in the boxes that go on to
 * it: they end before the text after it.
 */
static size_t slice_box(const LineBuildState * state, const Slice * slice) {
  const LI_Paragraph * p = state->paragraph;
  const BoxGoing * from = glayinline_lay_going(p, state->unit_start);

  if (from && slice->u_lo != SIZE_MAX && glayinline_lay_going(p, slice->u_lo) == from && p->units[slice->u_lo].collapsed_away) {
    return p->boxes[from->outer - 1].parent;
  }
  return slice->pr->box;
}

static int box_index_order(const void * a, const void * b) {
  const size_t x = *(const size_t *)a, y = *(const size_t *)b;
  return x < y ? -1 : x > y;
}

static int side_edge_order(const void * a, const void * b) {
  const SideEdge * x = a, * y = b;

  if (x->slice != y->slice) return x->slice < y->slice ? -1 : 1;
  if (x->left != y->left) return x->left ? -1 : 1;
  return x->box < y->box ? -1 : x->box > y->box;
}

/** Take places along the line, each 1 + a place or 0 for none, into a box's first and last. */
static void take_places(size_t * left, size_t * right, size_t from, size_t to) {
  if (from && (!*left || from < *left)) *left = from;
  if (to > *right) *right = to;
}

/**
 * Put each inline box's edges beside the slices of this line, in visual order (CSS 2 8.6): the left edge outside
 * the leftmost piece of the box, the right edge outside the rightmost. Which of them is the start edge, and so on
 * which line it is drawn, follows the box's own direction. A space that hangs is inside its box (css-text-3 8.1); a
 * box with text on the line keeps its edges against that, not against a removed space or a break, unless a box in it is
 * beside those (past_boxes()).
 */
static void place_box_edges(LineBuildState * state, size_t ns) {
  const LI_Paragraph * p = state->paragraph;
  const size_t ua = state->unit_start, ub = state->unit_end, hung = state->hang_from;
  const BoxGoing * to = glayinline_lay_going(p, ub);
  size_t * boxes = state->boxes_found;
  size_t found = 0;

  state->side_edge_count = 0;
  /* What each slice's own box has, and then what the boxes around have, gathered from the innermost outward: a box
   * comes before those inside it. */
  for (size_t v = 0; v < ns; v++) {
    const Slice * slice = &state->slices[state->order[v]];
    const size_t b = slice->ellipsis ? 0 : slice_box(state, slice);

    if (!b) continue;
    BoxOnLine * on = &state->boxes_on_line[b - 1];
    if (!on->used) {
      on->used = true;
      boxes[found++] = b - 1;
    }
    if (slice->past) take_places(&on->hang_left, &on->hang_right, v + 1, v + 1);
    else take_places(&on->solid_left, &on->solid_right, v + 1, v + 1);
  }
  for (size_t i = 0; i < found; i++) {
    const size_t parent = p->boxes[boxes[i]].parent;
    if (parent && !state->boxes_on_line[parent - 1].used) {
      state->boxes_on_line[parent - 1].used = true;
      boxes[found++] = parent - 1;
    }
  }
  state->found_count = found;
  if (found) qsort(boxes, found, sizeof *boxes, box_index_order);
  for (size_t i = found; i--;) {
    const size_t parent = p->boxes[boxes[i]].parent;
    const BoxOnLine * on = &state->boxes_on_line[boxes[i]];
    if (!parent) continue;
    BoxOnLine * around = &state->boxes_on_line[parent - 1];
    take_places(&around->solid_left, &around->solid_right, on->solid_left, on->solid_right);
    take_places(&around->hang_left, &around->hang_right, on->hang_left, on->hang_right);
  }
  /* Where a cloned box's reordering fragments meet, each has both its edges, as the line was measured. Only the
   * boxes reordering divides are walked. */
  for (size_t v = 0; p->box_frag_count && v < ns; v++) {
    const size_t at = state->order[v];
    const Slice * slice = &state->slices[at];
    const size_t own = slice->ellipsis ? 0 : slice_box(state, slice), inner = own ? p->boxes[own - 1].divided : 0;

    if (slice->hang) continue;
    for (size_t b = inner; b;
        b = p->boxes[b - 1].parent ? p->boxes[p->boxes[b - 1].parent - 1].divided : 0) {
      const PBox * box = &p->boxes[b - 1];
      BoxOnLine * on = &state->boxes_on_line[b - 1];
      if (!box->clone) continue;
      const size_t frag = slice->u_lo == SIZE_MAX ? 0 : glayinline_lay_box_fragment(p, b - 1, slice->u_lo);

      if (on->frag_slice && frag != on->frag && state->frag_edge_count + 2 <= 2 * p->box_frag_count) {
        Slice * before = &state->slices[on->frag_slice - 1], * after = &state->slices[at];
        before->edge_right = add_edge(before->edge_right, box->rtl ? box->edge_start : box->edge_end);
        after->edge_left = add_edge(after->edge_left, box->rtl ? box->edge_end : box->edge_start);
        before->right_part += box->rtl ? box->start_part : box->end_part;
        after->left_part += box->rtl ? box->end_part : box->start_part;
        state->frag_edges[state->frag_edge_count++] = (FragEdge){on->frag_slice - 1, b - 1, false};
        state->frag_edges[state->frag_edge_count++] = (FragEdge){at, b - 1, true};
      }
      on->frag_slice = at + 1;
      on->frag = frag;
    }
  }
  for (size_t i = 0; i < found; i++) {
    const size_t index = boxes[i];
    const PBox * box = &p->boxes[index];
    BoxOnLine * on = &state->boxes_on_line[index];
    const size_t first = box->first - 1, last = box->last - 1;
    /* A cloned edge repeats on a line that starts, or ends, inside its box, as the line was measured. */
    const bool start = (first >= ua && first < ub) || (box->clone && hung > ua && first <= ua && last >= ua);
    const bool goes_on = to && to->unit == last && box->continues && !box->clone;   // its end is on the next line
    const bool end = (last >= ua && last < ub && !goes_on) || (box->clone && hung > ua && first < hung && last >= hung - 1);
    const GFNT_F26Dot6 at_start = start ? box->edge_start : 0, at_end = end ? box->edge_end : 0;

    on->hung = !on->solid_left;
    on->left = state->order[(on->hung ? on->hang_left : on->solid_left) - 1];
    on->right = state->order[(on->hung ? on->hang_right : on->solid_right) - 1];
    on->solid_up = !on->hung ? index + 1 : box->parent ? state->boxes_on_line[box->parent - 1].solid_up : 0;
    on->start = start;
    on->end = end;
    state->slices[on->left].edge_left = add_edge(state->slices[on->left].edge_left, box->rtl ? at_end : at_start);
    state->slices[on->right].edge_right = add_edge(state->slices[on->right].edge_right, box->rtl ? at_start : at_end);
    if (box->rtl ? end : start) state->slices[on->left].left_part += box->rtl ? box->end_part : box->start_part;
    if (box->rtl ? start : end) state->slices[on->right].right_part += box->rtl ? box->start_part : box->end_part;
    if (!box->first) continue;
    if (box->rtl ? end : start) state->side_edges[state->side_edge_count++] = (SideEdge){on->left, index, true};
    if (box->rtl ? start : end) state->side_edges[state->side_edge_count++] = (SideEdge){on->right, index, false};
  }
  for (size_t i = 0; i < state->frag_edge_count; i++) {
    const FragEdge * e = &state->frag_edges[i];
    state->side_edges[state->side_edge_count++] = (SideEdge){e->slice, e->box, e->left};
  }
  /* By slice and side, the outer box first, each once. */
  if (state->side_edge_count) {
    size_t kept = 1;
    qsort(state->side_edges, state->side_edge_count, sizeof *state->side_edges, side_edge_order);
    for (size_t i = 1; i < state->side_edge_count; i++) {
      if (side_edge_order(&state->side_edges[i], &state->side_edges[kept - 1])) {
        state->side_edges[kept++] = state->side_edges[i];
      }
    }
    state->side_edge_count = kept;
  }
}

/**
 * Put line-padding (CSS Text 4 8.4) at the line's two visual ends, inside the innermost box there: the amounts the
 * line was measured with, its first unit's at its start side and its last unit that does not hang's at its end side,
 * on the outermost slices that neither hang nor are a mark.
 */
static void place_line_padding(LineBuildState * state, size_t ns) {
  const LI_Paragraph * p = state->paragraph;
  const size_t ua = state->unit_start, hung = state->hang_from;
  size_t left = SIZE_MAX, right = SIZE_MAX;

  state->pad_left_at = state->pad_right_at = SIZE_MAX;
  state->pad_left = state->pad_right = 0;
  if (hung <= ua || hung > p->unit_count) return;
  for (size_t v = 0; v < ns; v++) {
    const Slice * slice = &state->slices[state->order[v]];
    if (slice->ellipsis || slice->hang) continue;
    if (left == SIZE_MAX) left = state->order[v];
    right = state->order[v];
  }
  if (left == SIZE_MAX) return;
  const bool rtl = glayinline_lay_unit_rtl(p, ua);
  const GFNT_F26Dot6 at_start = p->units[ua].rare->line_pad, at_end = p->units[hung - 1].rare->line_pad;
  state->pad_left_at = left;
  state->pad_right_at = right;
  state->pad_left = rtl ? at_end : at_start;
  state->pad_right = rtl ? at_start : at_end;
  state->slices[left].edge_left = add_edge(state->slices[left].edge_left, state->pad_left);
  state->slices[right].edge_right = add_edge(state->slices[right].edge_right, state->pad_right);
}

static GFNT_F26Dot6 saturate_coordinate(int64_t v) {
  return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)v;
}

/** The pieces of one line, as they are made. */
typedef struct {
  const LineBuildState * line;
  LI_BoxPiece * items;
  Extent * extents;
  size_t count, capacity;
  /* The boxes the things just taken are in, outermost first. Those from `base` on have a piece that goes on; those
   * outside `base` are passed over by a removed space or a break, since they have text on the line. */
  size_t base, depth;
  bool hanging;     // the slice at hand is a removed space or a break with nothing of a box after it
  bool failed;
  LI_PieceEnd at;   // where the next thing begins
} Pieces;

static const Extent nothing = {.lo = INT64_MAX, .hi = INT64_MIN};

/** Start a piece for box @p b, 1 + its index. */
static bool new_piece(Pieces * out, size_t b) {
  const GLAYINLINE_Allocator * allocator = out->line->paragraph->allocator;
  BoxOnLine * on = &out->line->boxes_on_line[b - 1];

  if (out->count == out->capacity) {
    const size_t capacity = out->capacity ? out->capacity * 2 : 8;
    LI_BoxPiece * grown = capacity <= SIZE_MAX / sizeof *grown
        ? allocator->realloc_fn(allocator->ctx, out->items, capacity * sizeof *grown) : NULL;
    if (grown) out->items = grown;
    Extent * extents = grown ? allocator->realloc_fn(allocator->ctx, out->extents, capacity * sizeof *extents) : NULL;
    if (!extents) {
      out->failed = true;
      return false;
    }
    out->extents = extents;
    out->capacity = capacity;
  }
  memset(&out->items[out->count], 0, sizeof *out->items);
  out->items[out->count].box = b - 1;
  on->has = nothing;
  out->extents[out->count] = nothing;
  on->piece = ++out->count;
  on->broken = false;
  return true;
}

static void take_extent(Extent * has, const Extent * more) {
  if (more->lo < has->lo) {
    has->lo = more->lo;
    has->low = more->low;
  }
  if (more->hi >= has->hi) {   /* what is met later is further along, by less than a step here */
    has->hi = more->hi;
    has->high = more->high;
  }
}

/** Give the open box at level @p level what it has taken: to its piece, and to the open box around it. */
static void give_extent(Pieces * out, size_t level) {
  const size_t b = out->line->box_open[level];
  BoxOnLine * on = &out->line->boxes_on_line[b - 1];

  if (on->has.lo == INT64_MAX) return;
  take_extent(&out->extents[on->piece - 1], &on->has);
  if (level > out->base) {
    BoxOnLine * around = &out->line->boxes_on_line[out->line->box_open[level - 1] - 1];
    take_extent(&around->has, &on->has);
  }
  on->has = nothing;
}

/** Give every open box what has been taken. */
static void give_all(Pieces * out) {
  if (out->failed) return;   // some open box has no piece
  for (size_t level = out->depth; level-- > out->base;) give_extent(out, level);
}

/** Close every box: what comes next begins new pieces. */
static void close_pieces(Pieces * out) {
  give_all(out);
  out->base = out->depth = 0;
}

/**
 * Take the next thing along the line, at @p pos and @p size long, its ends at out->at and @p end, into the piece of box @p innermost (1 + its index)
 * and of every box around it: the same piece as the thing before where that was the box's too, else a new one. Only
 * the boxes that differ from the thing before's are walked.
 */
static void add_to_pieces(Pieces * out, size_t innermost, int64_t pos, int64_t size, LI_PieceEnd end) {
  const Extent thing = {pos, pos + size, out->at, end};
  const LI_Paragraph * p = out->line->paragraph;
  size_t * open = out->line->box_open;
  const size_t depth = innermost ? p->boxes[innermost - 1].depth + 1 : 0;
  size_t common = 0, base = 0, broken = SIZE_MAX;

  if (out->failed) return;
  for (size_t b = innermost; b; b = p->boxes[b - 1].parent) {
    const size_t level = p->boxes[b - 1].depth;
    if (level < out->depth && open[level] == b) {
      common = level + 1;
      break;
    }
  }
  /* A box with text on the line does not reach out to what is removed of it, nor do those around it. */
  if (out->hanging && innermost) {
    size_t b = innermost;
    while (b && !out->line->boxes_on_line[b - 1].used) b = p->boxes[b - 1].parent;
    b = b ? out->line->boxes_on_line[b - 1].solid_up : 0;
    base = b ? p->boxes[b - 1].depth + 1 : 0;
  }
  /* A box that reordering has divided here begins a new piece, though it goes on being met. */
  for (size_t b = innermost ? p->boxes[innermost - 1].divided : 0; b;
      b = p->boxes[b - 1].parent ? p->boxes[p->boxes[b - 1].parent - 1].divided : 0) {
    const size_t level = p->boxes[b - 1].depth;
    if (level < common && out->line->boxes_on_line[b - 1].broken) broken = level;
  }
  if (base != out->base || broken != SIZE_MAX) give_all(out);
  while (out->depth > common) {
    if (out->depth > out->base) give_extent(out, out->depth - 1);
    out->depth--;
  }
  /* What is met again after being passed over, or divided, begins a new piece. */
  for (size_t level = base; level < out->base && level < common; level++) {
    if (!new_piece(out, open[level])) return;
  }
  for (size_t level = broken; level < common; level++) {
    if (level >= base && out->line->boxes_on_line[open[level] - 1].broken && !new_piece(out, open[level])) return;
  }
  for (size_t b = innermost, level = depth; level > common; level--, b = p->boxes[b - 1].parent) open[level - 1] = b;
  out->depth = depth;
  out->base = base;
  for (size_t level = common > base ? common : base; level < depth; level++) {
    if (!new_piece(out, open[level])) return;
  }
  if (depth > base) {
    BoxOnLine * on = &out->line->boxes_on_line[innermost - 1];
    take_extent(&on->has, &thing);
  }
}

/** Take a box's left or right edge, @p drawn or not, and return how far along the line it goes. */
static int64_t add_edge_to_pieces(Pieces * out, size_t index, bool left, bool drawn, int64_t pos) {
  const PBox * box = &out->line->paragraph->boxes[index];
  const bool start = left != box->rtl;   // the box's start edge is the left one of a left-to-right box
  const int64_t size = drawn ? (start ? box->edge_start : box->edge_end) : 0;

  if (!drawn) return pos;
  LI_PieceEnd end = out->at;
  end.part += start ? box->start_part : box->end_part;
  add_to_pieces(out, index + 1, pos, size, end);
  out->at = end;
  const size_t at = out->line->boxes_on_line[index].piece;
  if (at && !out->failed) {
    if (start) out->items[at - 1].start_edge = true;
    else out->items[at - 1].end_edge = true;
  }
  return pos + size;
}

/**
 * Note how far box @p b's piece reaches past the slice at hand, on the side of its start or its end; the boxes noted
 * are listed from @p noted, each 1 + its index.
 */
static void take_overhang(const LineBuildState * state, size_t * noted, size_t b, bool left, int64_t by) {
  BoxOnLine * on = &state->boxes_on_line[b - 1];

  if (!by) return;
  if (!on->over_left && !on->over_right) {
    on->over_next = *noted;
    *noted = b;
  }
  *(left ? &on->over_left : &on->over_right) += by;
}

/**
 * How far the pieces of the boxes around @p slice reach past it: where a box begins with a ruby base, or ends with
 * one, and that base's annotation hangs over the neighbor outside the box. A base spans its column, which the
 * overhanging annotation widens (css-ruby-1 3.1.1, 5.1), and a box that begins or ends with a base holds that column
 * whatever else it holds (several bases, or text beside them). A box that begins before the base already covers the
 * neighbor the annotation hangs over, so nothing is added there. @p pos and @p size are the slice's text's.
 */
static void add_overhangs(Pieces * out, const Slice * slice, size_t v, size_t inner, int64_t pos, int64_t size) {
  const LineBuildState * state = out->line;
  const LI_Paragraph * p = state->paragraph;

  size_t noted = 0;

  if (!p->annotation_count || slice->u_lo == SIZE_MAX || slice->hang || out->failed) return;
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, slice->u_lo, slice->u_hi + 1, &i)) != 0;) {
    const PAnnotation * a = &p->annotations[i];
    GFNT_F26Dot6 before, after;

    if (a->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY || a->unit_end <= a->unit_start
        || glayinline_lay_ruby_head(p, a) != a) continue;
    const bool starts = slice->u_lo <= a->unit_start && a->unit_start <= slice->u_hi;
    const bool ends = slice->u_lo <= a->unit_end - 1 && a->unit_end - 1 <= slice->u_hi;
    if (!starts && !ends) continue;
    glayinline_lay_ruby_overhang(p, a, state->unit_start, state->unit_end, state->ruby_reclaim, &before, &after);
    const bool rtl = slice->level & 1;
    /* The further out a box, the earlier it begins and the later it ends. */
    for (size_t b = inner; starts && b && p->boxes[b - 1].first > a->unit_start; b = p->boxes[b - 1].parent) {
      if (p->boxes[b - 1].first - 1 == a->unit_start) take_overhang(state, &noted, b, !rtl, before);
    }
    for (size_t b = inner; ends && b && p->boxes[b - 1].last <= a->unit_end; b = p->boxes[b - 1].parent) {
      if (p->boxes[b - 1].last == a->unit_end) take_overhang(state, &noted, b, rtl, after);
    }
  }
  /* Its own piece only reaches further, not those around. */
  while (noted) {
    BoxOnLine * on = &state->boxes_on_line[noted - 1];
    const Extent reach = {pos - on->over_left, pos + size + on->over_right, {v, false, 0}, {v, true, 0}};
    take_extent(&out->extents[on->piece - 1], &reach);
    on->over_left = on->over_right = 0;
    noted = on->over_next;
  }
}

/**
 * How far the piece of box @p inner, around @p slice, reaches past it over a mark of its own that hangs: such a glyph "is still
 * enclosed inside its parent inline box", its advance "an additional negative margin on the affected edge" of that box alone
 * (css-text-4 8.1), so the boxes around that one do not reach over it.
 */
static void add_hung(Pieces * out, const Slice * slice, size_t v, size_t inner, int64_t pos, int64_t size) {
  const LineBuildState * state = out->line;
  const LayoutLineState * line = state->measured;
  const bool rtl = glayinline_lay_unit_rtl(state->paragraph, state->unit_start);

  if (slice->u_lo == SIZE_MAX || slice->hang || out->failed) return;
  for (int end = 0; end < 2; end++) {
    const size_t unit = end ? line->end_hang : line->start_hang;
    const GFNT_F26Dot6 hung = end ? line->end_hung : line->start_hung;
    if (!unit || hung <= 0 || unit - 1 < slice->u_lo || unit - 1 > slice->u_hi) continue;
    const size_t piece = state->boxes_on_line[inner - 1].piece - 1;
    const bool low = (end != 0) == rtl;
    const Extent reach = {pos - (low ? hung : 0), pos + size + (low ? 0 : hung), {v, false, 0}, {v, true, 0}};
    take_extent(&out->extents[piece], &reach);
    *(low ? &out->items[piece].hung_low : &out->items[piece].hung_high) = hung;
  }
}

static bool box_inside(const LI_Paragraph * p, size_t index, size_t outer) {
  size_t b = p->boxes[index].parent;

  while (b && p->boxes[b - 1].depth > p->boxes[outer].depth) b = p->boxes[b - 1].parent;
  return b == outer + 1;
}

/**
 * The empty boxes of unit @p unit on its before or after side, as tokens in reading order: 2 * index to open a box,
 * 2 * index + 1 to close it, but those that go on to the next line with @p to, if any. Returns how many.
 */
static size_t empty_tokens(const LI_Paragraph * p, size_t unit, bool after, const BoxGoing * to, size_t * tokens) {
  size_t first, end, n = 0, open = SIZE_MAX;

  if (!p->empty_count) return 0;
  if (unit < p->unit_count) {
    first = p->units[unit].rare->empty_lo;
    end = unit + 1 < p->unit_count ? p->units[unit + 1].rare->empty_lo : p->trail_empty_lo;
  }
  else {
    first = p->trail_empty_lo;
    end = p->empty_count;
  }
  if (to && to->unit == unit && to->empty_lo < end) end = to->empty_lo;
  for (size_t e = first; e < end; e++) {
    const size_t index = p->empties[e].box;

    if (p->empties[e].after != after) continue;
    /* Close what does not hold this one. Only empty boxes are open here. */
    while (open != SIZE_MAX && !box_inside(p, index, open)) {
      tokens[n++] = 2 * open + 1;
      const size_t parent = p->boxes[open].parent;
      open = parent && !p->boxes[parent - 1].first ? parent - 1 : SIZE_MAX;
    }
    tokens[n++] = 2 * index;
    open = index;
  }
  while (open != SIZE_MAX) {
    tokens[n++] = 2 * open + 1;
    const size_t parent = p->boxes[open].parent;
    open = parent && !p->boxes[parent - 1].first ? parent - 1 : SIZE_MAX;
  }
  return n;
}

/** Close box *@p open, 1 + its index, and take the one around it. */
static size_t close_token(const LI_Paragraph * p, size_t * open, bool rtl, size_t * tokens, size_t n) {
  const PBox * box = &p->boxes[*open - 1];

  if (!box->continues || box->clone || box->rtl == rtl) tokens[n++] = 2 * (*open - 1) + 1;
  *open = box->parent;
  return n;
}

/**
 * The same of the boxes that go on from the line before with @p going, by the slice's own way to read, @p rtl: of one that is
 * not cloned the end edge alone, on the side its own direction puts it.
 */
static size_t going_tokens(const LI_Paragraph * p, const BoxGoing * going, bool rtl, size_t * tokens) {
  const size_t stop = p->boxes[going->outer - 1].parent;
  size_t n = 0, open = going->inner;

  for (size_t b = open; b != stop; b = p->boxes[b - 1].parent) {
    if (p->boxes[b - 1].clone || p->boxes[b - 1].rtl != rtl) tokens[n++] = 2 * (b - 1);
  }
  for (size_t k = 0; k < n / 2; k++) {   // the outermost first
    const size_t swap = tokens[k];
    tokens[k] = tokens[n - 1 - k];
    tokens[n - 1 - k] = swap;
  }
  for (size_t e = going->empty_lo; e < going->empty_hi; e++) {
    const size_t index = p->empties[e].box;

    while (open != stop && !box_inside(p, index, open - 1)) n = close_token(p, &open, rtl, tokens, n);
    tokens[n++] = 2 * index;
    open = index + 1;
  }
  while (open != stop) n = close_token(p, &open, rtl, tokens, n);
  return n;
}

/**
 * How many of the boxes around a slice hold box @p index: @p depth of them, in state->box_chain, outermost first.
 */
static size_t chain_depth_of(const LineBuildState * state, size_t depth, size_t index) {
  const LI_Paragraph * p = state->paragraph;

  /* A box without content is around no slice. */
  for (size_t b = p->boxes[index].holder; b; b = p->boxes[b - 1].holder) {
    const size_t level = p->boxes[b - 1].depth;
    if (level < depth && state->box_chain[level] == b - 1) return level + 1;
  }
  return 0;
}

/**
 * Add one side of a slice: the edges of its boxes there, from the outside in on the left and from the inside out
 * on the right, with the empty boxes between them where each belongs. Returns where it ends.
 */
static int64_t add_side(Pieces * out, const Slice * slice, size_t at, size_t depth, bool left, int64_t pos) {
  const LineBuildState * state = out->line;
  const LI_Paragraph * p = state->paragraph;
  const bool rtl = slice->level & 1, after = left == rtl;
  const size_t unit = after ? slice->u_hi : slice->u_lo;
  size_t * tokens = state->box_tokens;
  const BoxGoing * from = !after && unit == state->unit_start ? glayinline_lay_going(p, unit) : NULL;
  size_t n = from ? going_tokens(p, from, rtl, tokens) : 0;
  if (unit != SIZE_MAX) n += empty_tokens(p, unit, after, after ? glayinline_lay_going(p, state->unit_end) : NULL, tokens + n);
  const SideEdge want = {at, 0, left};
  size_t t = 0, lo = 0, hi = state->side_edge_count;

  if (rtl) {   // read the other way, so that what opens a box on the screen is on its left
    for (size_t k = 0; k < n / 2; k++) {
      const size_t swap = tokens[k];
      tokens[k] = tokens[n - 1 - k];
      tokens[n - 1 - k] = swap;
    }
    for (size_t k = 0; k < n; k++) tokens[k] ^= 1;
  }
  while (lo < hi) {   // the first edge beside this side of the slice: box 0 is the outermost
    const size_t mid = lo + (hi - lo) / 2;
    if (side_edge_order(&state->side_edges[mid], &want) < 0) lo = mid + 1;
    else hi = mid;
  }
  for (hi = lo; hi < state->side_edge_count && state->side_edges[hi].slice == at
      && state->side_edges[hi].left == left; hi++) {}
  if (left) {
    /* Level by level inward: the empty boxes that many boxes hold, then the edge of the box at that level. */
    for (size_t k = lo, level = 0; ; ) {
      size_t token = t < n ? chain_depth_of(state, depth, tokens[t] / 2) : SIZE_MAX;
      if (t < n && token < level) {   // it was to come outside what has been passed: no more are drawn
        t = n;
        token = SIZE_MAX;
      }
      const size_t edge = k < hi ? p->boxes[state->side_edges[k].box].depth : SIZE_MAX;
      if (token != SIZE_MAX && token <= edge) {
        pos = add_edge_to_pieces(out, tokens[t] / 2, !(tokens[t] & 1), true, pos);
        t++;
        level = token;
      }
      else if (edge != SIZE_MAX) {
        pos = add_edge_to_pieces(out, state->side_edges[k++].box, true, edge < depth, pos);
        level = edge + 1;
      }
      else break;
    }
  }
  else {
    for (size_t k = hi, level = depth; ; ) {
      size_t token = t < n ? chain_depth_of(state, depth, tokens[t] / 2) : 0;
      const bool more = t < n && token <= level;
      if (!more) t = n;
      const size_t edge = k > lo ? p->boxes[state->side_edges[k - 1].box].depth : 0;
      if (k > lo && (!more || edge >= token)) {
        pos = add_edge_to_pieces(out, state->side_edges[--k].box, false, edge < depth, pos);
        level = edge;
      }
      else if (more) {
        pos = add_edge_to_pieces(out, tokens[t] / 2, !(tokens[t] & 1), true, pos);
        t++;
        level = token;
      }
      else break;
    }
  }
  return pos;
}

static int piece_order(const void * a, const void * b) {
  const LI_BoxPiece * x = a, * y = b;

  if (x->pos != y->pos) return x->pos < y->pos ? -1 : 1;
  if (x->size != y->size) return x->size > y->size ? -1 : 1;
  return x->box < y->box ? -1 : x->box > y->box;
}

/**
 * Make the line's box pieces from its placed runs, in the coordinates the runs have before alignment, and leave the
 * per-box scratch unused again.
 */
static GLAYINLINE_Result make_box_pieces(const LineBuildState * state, LI_Line * line, size_t ns,
    GLAYINLINE_Error * error) {
  const LI_Paragraph * p = state->paragraph;
  Pieces out = {.line = state};
  size_t chain = 0;   // how much of state->box_chain is one chain of boxes

  for (size_t v = 0; v < ns && !out.failed; v++) {
    const size_t at = state->order[v];
    const Slice * slice = &state->slices[at];
    const LI_LineRun * run = &line->runs[v];

    if (slice->ellipsis) continue;
    /* A box of collapsed white space alone has no unit: it is placed as an empty one, not around this slice. */
    size_t inner = slice_box(state, slice);
    if (inner && !p->boxes[inner - 1].first) inner = p->boxes[inner - 1].holder;
    for (size_t b = inner; b; b = p->boxes[b - 1].parent) {
      const size_t level = p->boxes[b - 1].depth;
      if (level < chain && state->box_chain[level] == b - 1) break;
      state->box_chain[level] = b - 1;
    }
    const size_t depth = chain = inner ? p->boxes[inner - 1].depth + 1 : 0;
    /* A box's reordering fragments are pieces of their own even where the line puts them side by side
     * (CSS Writing Modes 4, 2.4.4). */
    for (size_t b = inner ? p->boxes[inner - 1].divided : 0; b && slice->u_lo != SIZE_MAX;
        b = p->boxes[b - 1].parent ? p->boxes[p->boxes[b - 1].parent - 1].divided : 0) {
      BoxOnLine * on = &state->boxes_on_line[b - 1];
      const size_t frag = glayinline_lay_box_fragment(p, b - 1, slice->u_lo);
      if (on->piece && frag != on->piece_frag) on->broken = true;
      on->piece_frag = frag;
    }
    out.hanging = slice->past;
    /* line-padding is inside the innermost box: its piece covers it, and the box's edges are outside it. */
    const int64_t pad_left = at == state->pad_left_at ? state->pad_left : 0;
    const int64_t pad_right = at == state->pad_right_at ? state->pad_right : 0;
    out.at = (LI_PieceEnd){v, false, -run->before_part};
    add_side(&out, slice, at, depth, true, (int64_t)run->pos - run->edge_before);
    out.at = (LI_PieceEnd){v, false, 0};
    if (inner) {
      add_to_pieces(&out, inner, run->pos - pad_left, run->advance + pad_left + pad_right, (LI_PieceEnd){v, true, 0});
      add_overhangs(&out, slice, v, inner, run->pos - pad_left, run->advance + pad_left + pad_right);
      add_hung(&out, slice, v, inner, run->pos - pad_left, run->advance + pad_left + pad_right);
    }
    else close_pieces(&out);   // text of no box still comes between the pieces of one
    out.at = (LI_PieceEnd){v, true, 0};
    add_side(&out, slice, at, depth, false, (int64_t)run->pos + run->advance + pad_right);
  }
  if (!ns && state->unit_start == p->unit_count && p->trail_empty_lo < p->empty_count) {
    Slice alone;

    memset(&alone, 0, sizeof alone);
    alone.level = glayinline_lay_level_at(p, p->length);
    alone.u_lo = alone.u_hi = p->unit_count;
    out.hanging = false;
    out.at = (LI_PieceEnd){SIZE_MAX, false, 0};
    add_side(&out, &alone, SIZE_MAX, 0, !(alone.level & 1), 0);
  }
  give_all(&out);
  AnchorExtent kept = {0, 0, 0};
  for (size_t k = 0; k < out.count; k++) {
    LI_BoxPiece * piece = &out.items[k];
    const PBox * box = &p->boxes[piece->box];
    if (!out.failed) {
      piece->pos = saturate_coordinate(out.extents[k].lo);
      piece->size = saturate_coordinate(out.extents[k].hi - out.extents[k].lo);
      piece->low = out.extents[k].low;
      piece->high = out.extents[k].high;
    }
    const double raised = glayinline_lay_box_shift(p, piece->box + 1, state->unit_start, state->unit_end,
        state->measured->exact_ascent - state->measured->marks_over, state->measured->exact_descent - state->measured->marks_under, &kept);
    const int64_t shift = glayinline_lay_held(raised) ? glayinline_lay_unit(raised) : raised < 0 ? INT32_MIN : INT32_MAX;

    /* A column's baseline is across from its center, which alignment adds. */
    piece->baseline = saturate_coordinate(state->vertical ? shift : (int64_t)line->baseline - shift);
    piece->raised_rest = glayinline_lay_held(raised) ? raised - glayinline_lay_f64(shift) : 0;
    /* Its content area about its dominant baseline: standing on an alphabetic one, centred on a central one. In
     * sideways-lr, placed turned half a turn, the feet are on the side a line's ascent is. */
    {
      const double tops = box->content_over - box->metrics.base;
      const double feet = box->content_under + box->metrics.base;
      const bool turned = state->vertical && p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR;
      piece->ascent = turned ? feet : tops;
      piece->descent = turned ? tops : feet;
    }
    memset(&state->boxes_on_line[piece->box], 0, sizeof *state->boxes_on_line);
  }
  /* A box of the line that got no piece, and every one when memory ran out. */
  for (size_t i = 0; i < state->found_count; i++) {
    memset(&state->boxes_on_line[state->boxes_found[i]], 0, sizeof *state->boxes_on_line);
  }
  p->allocator->free_fn(p->allocator->ctx, out.extents);
  if (out.failed) {
    p->allocator->free_fn(p->allocator->ctx, out.items);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the inline boxes");
  }
  if (out.count) qsort(out.items, out.count, sizeof *out.items, piece_order);
  line->boxes = out.items;
  line->box_count = out.count;
  return GLAYINLINE_OK;
}

/** The part of a line gap over the line's glyphs: half, on the paragraph's metrics grid the step at or below it. */
static double exact_half_gap(const LI_Paragraph * p, double gap) {
  return glayinline_lay_metric_below(gap / 2, p->metrics_step);
}

static GFNT_F26Dot6 half_gap(const LI_Paragraph * p, const LayoutLineState * m) {
  return m->gap < 0 ? 0 : (GFNT_F26Dot6)glayinline_lay_unit(exact_half_gap(p, m->exact_gap));
}

/**
 * The first unit from @p gone_from on, of a line's end that takes no room, with nothing of an inline box after it: before it is a
 * box with none of the line's text, or an empty one. Those have a place on the line, inside the end edges of the boxes that hold
 * them, and so has what is before them.
 */
static size_t past_boxes(const LineBuildState * state, size_t gone_from) {
  const LI_Paragraph * p = state->paragraph;
  const BoxGoing * to = glayinline_lay_going(p, state->unit_end);

  for (size_t j = state->unit_end; p->box_count && j > gone_from; j--) {
    const size_t b = p->runs[p->units[j - 1].run].box, first = p->units[j - 1].rare->empty_lo;
    size_t end = j < p->unit_count ? p->units[j].rare->empty_lo : p->trail_empty_lo;

    if (to && to->unit == j - 1) end = to->empty_lo;
    if (first < end || (b && p->boxes[b - 1].first > gone_from)) return j;
  }
  return gone_from;
}

/** Assemble logical units into bidi-reordered visual run slices and establish the line box. */
static GLAYINLINE_Result build_line_slices(LineBuildState * state, GLAYINLINE_Error * error) {
  const LI_Paragraph * p = state->paragraph;
  const size_t ua = state->unit_start, ub = state->unit_end;
  LI_Line * line = state->line;
  size_t ns = 0;
  size_t gone_from = ub;   // where what takes no room at the line's end begins

  while (gone_from > state->hang_from
      && (glayinline_lay_unit_of_break(p, &p->units[gone_from - 1]) || glayinline_lay_space_goes(p, &p->units[gone_from - 1]))) gone_from--;
  const size_t past_from = past_boxes(state, gone_from);
  size_t next_window = 0;

  for (size_t j = ua; j < ub; j++) {
    const Unit * unit = &p->units[j];
    const PRun * run = &p->runs[unit->run];
    const bool hang = j >= state->hang_from, gone = j >= gone_from, past = j >= past_from;
    uint8_t level = hang || j >= state->measured->solid_end ? glayinline_lay_level_at(p, unit->cp_start) : run->level;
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
      slice->hang = slice->gone = slice->past = false;
      slice->g_lo = 0;
      slice->g_hi = w->count;
      slice->b_lo = p->cp_byte[p->units[w->first].cp_start];
      slice->b_hi = p->cp_byte[p->units[w->last].cp_end];
      slice->advance = 0;
      slice->edge_left = slice->edge_right = 0;
      slice->left_part = slice->right_part = 0;
      j = w->last;
      add_empty_edges(state, slice, w->first, true, false);
      slice->u_lo = w->first;
      slice->u_hi = w->last;
      add_empty_edges(state, slice, w->last, false, true);
      continue;
    }
    if (!slice || slice->src != p->glyphs || slice->pr != run || slice->level != level || slice->hang != hang
        || slice->gone != gone || slice->past != past) {
      slice = &state->slices[ns++];
      slice->pr = run;
      slice->src = p->glyphs;
      slice->ellipsis = false;
      slice->hyphen = false;
      slice->level = level;
      slice->hang = hang;
      slice->gone = gone;
      slice->past = past;
      slice->g_lo = unit->g_lo;
      slice->g_hi = unit->g_hi;
      slice->b_lo = p->cp_byte[unit->cp_start];
      slice->b_hi = p->cp_byte[unit->cp_end];
      slice->advance = 0;
      slice->edge_left = slice->edge_right = 0;
      slice->left_part = slice->right_part = 0;
      slice->u_lo = j;
    }
    slice->u_hi = j;
    add_empty_edges(state, slice, j, true, true);
    if (p->cp_byte[unit->cp_start] < slice->b_lo) slice->b_lo = p->cp_byte[unit->cp_start];
    if (p->cp_byte[unit->cp_end] > slice->b_hi) slice->b_hi = p->cp_byte[unit->cp_end];
    if (unit->g_lo < slice->g_lo) slice->g_lo = unit->g_lo;
    if (unit->g_hi > slice->g_hi) slice->g_hi = unit->g_hi;
  }
  if (state->hyphenated) {
    /* The last unit of the line, or the last before a block ellipsis the line is cut for at a hyphenation point. */
    size_t after = ub;
    if (p->ell_box_hi && ua < p->ell_box_lo && p->ell_box_lo < ub) after = p->ell_box_lo;
    const size_t at = p->cp_byte[p->units[after - 1].cp_end];
    Slice * slice = &state->slices[ns++];

    for (size_t g = 0; g < state->hyphen_count; g++) {
      state->hyphen_glyphs[g].cluster = (uint32_t)at;
    }
    slice->pr = state->hyphen_run;
    slice->src = state->hyphen_glyphs;
    slice->ellipsis = false;
    slice->hyphen = true;
    slice->u_lo = slice->u_hi = SIZE_MAX;
    slice->level = state->hyphen_run->level;
    slice->hang = slice->gone = slice->past = false;
    slice->g_lo = 0;
    slice->g_hi = state->hyphen_count;
    slice->b_lo = slice->b_hi = at;
    slice->advance = 0;
    slice->edge_left = slice->edge_right = 0;
      slice->left_part = slice->right_part = 0;
    if (after < ub) {
      /* It stands before the mark, in logical order. */
      const Slice hyphen = *slice;
      size_t k = ns - 1;
      while (k > 0 && state->slices[k - 1].u_lo >= after) k--;
      memmove(&state->slices[k + 1], &state->slices[k], (ns - 1 - k) * sizeof state->slices[0]);
      state->slices[k] = hyphen;
    }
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
    slice->u_lo = slice->u_hi = SIZE_MAX;
    slice->hyphen = false;
    slice->level = glayinline_lay_level_at(p, ua < p->unit_count ? p->units[ua].cp_start : p->length);
    slice->hang = slice->gone = slice->past = false;
    slice->g_lo = 0;
    slice->g_hi = state->ellipsis_count;
    slice->b_lo = slice->b_hi = at;
    slice->advance = 0;
    slice->edge_left = slice->edge_right = 0;
      slice->left_part = slice->right_part = 0;
  }
  /* An isolate's initiator and PDI keep its content apart from the text beside it in reordering (UAX #9 BD13, L2):
   * they are put back between two slices of different spans, at their own level, and dropped from the order. */
  size_t na = 0;
  for (size_t k = 0; k < ns; k++) {
    if (p->iso_count && k && state->slices[k - 1].u_lo != SIZE_MAX && state->slices[k].u_lo != SIZE_MAX) {
      const Slice * b = &state->slices[k];
      const size_t at = p->units[b->u_lo].cp_start;
      size_t lo = 0, hi = p->iso_count;
      while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (p->iso_cp[mid] < at) lo = mid + 1;
        else hi = mid;
      }
      /* L1: among the white space that ends the line they are at the paragraph's level, as it is. */
      for (; lo < p->iso_count && p->iso_cp[lo] == at; lo++) {
        state->aug_slice[na] = SIZE_MAX;
        state->levels[na++] = b->hang || b->u_lo >= state->measured->solid_end ? glayinline_lay_level_at(p, at)
            : p->iso_level[lo];
      }
    }
    state->aug_slice[na] = k;
    state->levels[na++] = state->slices[k].level;
  }
  if (ns && guni_bidi_reorder(state->levels, na, state->order, p->unit_count + 4 + p->iso_count) != GUNI_OK) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INTERNAL, 0, GFNT_GLYPH_NONE,
        "the line could not be put in visual order");
  }
  if (na != ns) {
    size_t v = 0;
    for (size_t i = 0; i < na; i++) {
      const size_t k = state->aug_slice[state->order[i]];
      if (k != SIZE_MAX) state->order[v++] = k;
    }
  }
  else {
    for (size_t i = 0; i < ns; i++) state->order[i] = state->aug_slice[state->order[i]];
  }
  for (size_t k = 0; k < ns; k++) state->levels[k] = state->slices[k].level;
  if (p->box_count) place_box_edges(state, ns);
  place_line_padding(state, ns);
  line->start = ua < p->unit_count ? p->cp_byte[p->units[ua].cp_start] : p->cp_byte[p->length];
  line->end = ub > ua ? p->cp_byte[p->units[ub - 1].cp_end] : line->start;
  if (state->vertical) {
    line->box.x = state->measured->top_y;
    /* (A column measured by its runs' heights, about their centers, is as wide as the greatest of them.) */
    line->box.width = state->measured->gap >= 0 && glayinline_lay_central(p) ? state->measured->thickness
        : state->measured->ascent + state->measured->descent + (state->measured->gap > 0 ? state->measured->gap : 0);
    if (state->measured->gap < 0) {
      /* Measured about the central baselines, or the alphabetic ones: the axis is where they meet. */
      line->ascent = state->measured->ascent;
      line->descent = state->measured->descent;
      line->text_ascent = state->measured->text_ascent;
      line->text_descent = state->measured->text_descent;
    }
    else if (!glayinline_lay_central(p)) {
      /* A row's line box turned: the line gap is shared out on both sides as in a row. */
      const GFNT_F26Dot6 gap_over = half_gap(p, state->measured);
      line->ascent = state->measured->ascent + gap_over;
      line->descent = state->measured->descent + (state->measured->gap - gap_over);
      line->text_ascent = state->measured->text_ascent;
      line->text_descent = state->measured->text_descent;
    }
    else {
      /* (No mark is on a line of this kind: a marked one is measured about its baselines.) */
      line->ascent = line->descent = line->text_ascent = line->text_descent = state->measured->thickness / 2;
    }
  }
  else {
    line->box.y = state->measured->top_y;
    line->box.height = state->measured->gap < 0
        ? state->measured->ascent + state->measured->descent
        : state->measured->ascent + state->measured->descent + state->measured->gap;
    line->ascent = state->measured->ascent;
    line->descent = state->measured->descent;
    line->text_ascent = state->measured->text_ascent;
    line->text_descent = state->measured->text_descent;
    line->baseline = state->top_y + half_gap(p, state->measured)
        + state->measured->ascent;
  }
  {
    /* What the engine's steps leave out of the line box on each side of the baseline, the line gap's halves with it. */
    const LayoutLineState * m = state->measured;
    const double over = m->gap < 0 ? 0 : exact_half_gap(p, m->exact_gap), under = m->gap < 0 ? 0 : m->exact_gap - over;
    const GFNT_F26Dot6 gap_over = half_gap(p, m), gap_under = m->gap < 0 ? 0 : m->gap - gap_over;

    line->ascent_rest = m->exact_ascent - (double)m->ascent;
    line->descent_rest = m->exact_descent - (double)m->descent;
    line->annotation_over = m->marks_over;
    line->annotation_under = m->marks_under;
    line->over_rest = line->ascent_rest + (over - (double)gap_over);
    line->under_rest = line->descent_rest + (under - (double)gap_under);
    if (state->vertical && m->gap >= 0) {
      if (glayinline_lay_central(p)) {
        /* Half the column is on either side of its axis. */
        line->ascent_rest = line->descent_rest = line->over_rest = line->under_rest = 0;
      }
      else {
        line->ascent_rest = line->over_rest;
        line->descent_rest = line->under_rest;
      }
    }
  }
  state->slice_count = ns;
  return GLAYINLINE_OK;
}

/** Record the phase results and apply physical alignment to every line. */
static void layout_process_finish(LayoutState * state, const LI_Paragraph * p,
    GFNT_F26Dot6 width, bool vertical, PGlyph * spool,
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
      state->starts, state->line_base, state->band_starts, state->band_widths, width, widest, y, vertical);
}

/* Give the leaders of units [from, to) the room the line has left; the glyphs' advances go into @p tabadv. */
static GFNT_F26Dot6 fill_leaders(const LI_Paragraph * p, size_t from, size_t to, GFNT_F26Dot6 natural,
    GFNT_F26Dot6 width, GFNT_F26Dot6 * tabadv) {
  int64_t count = 0;

  for (size_t j = from; j < to; j++) count += p->units[j].leader;
  if (!count) return natural;
  const int64_t slack = width > natural ? (int64_t)width - natural : 0;
  int64_t k = 0;
  for (size_t j = from; j < to; j++) {
    const Unit * u = &p->units[j];
    if (!u->leader) continue;
    tabadv[u->g_lo] = (GFNT_F26Dot6)(p->glyphs[u->g_lo].advance + slack / count + (k < slack % count ? 1 : 0));
    k++;
  }
  return (GFNT_F26Dot6)(natural + slack);
}

/* The whole copies each leader on the line shows, on a grid from the line's end edge. */
static void place_leaders(LI_Line * line, size_t run_count) {
  int64_t end = 0;

  for (size_t i = 0; i < run_count && i < line->run_count; i++) {
    const int64_t right = (int64_t)line->runs[i].pos + line->runs[i].advance + line->runs[i].edge_after;
    if (right > end) end = right;
  }
  for (size_t i = 0; i < line->run_count; i++) {
    LI_LineRun * run = (LI_LineRun *)&line->runs[i];   /* this layout owns them */
    const int64_t w = run->leader_width, x0 = run->pos, x1 = x0 + run->advance;

    if (w <= 0 || run->advance < w) continue;
    const int64_t edge = line->rtl ? 0 : end;
    /* The grid point at or past x0: edge - k * w from the right, edge + k * w from the left. */
    int64_t first = x0 - edge;
    first = edge + (first >= 0 ? (first + w - 1) / w : -(-first / w)) * w;
    int64_t count = first <= x1 ? (x1 - first) / w : 0;
    if (!count) {
      first = x1 - w;
      count = 1;
    }
    run->leader_pos = (GFNT_F26Dot6)first;
    run->leader_count = (size_t)count;
  }
}
/** Run measurement, justification, visual-run construction, placement, then alignment. */
static GLAYINLINE_Result layout_process_lines(const LI_Paragraph * p, GFNT_F26Dot6 width,
    bool vertical, LayoutState * state, GLAYINLINE_Error * error) {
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
  // Lines of one box share a thickness and a baseline, those one line of all their text would have.
  LI_SharedBox * boxes = NULL;
  bool shared = false;

  for (size_t li = 1; li < line_count; li++) {
    shared = shared || state->box_of[li] == state->box_of[li - 1];
  }
  if (shared && !(boxes = allocator->calloc_fn(allocator->ctx, line_count + 1, sizeof *boxes))) {
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the layout");
  }
  for (size_t li = 0; shared && li < line_count; li++) {
    LayoutLineState m = glayinline_lay_measure_line(p, starts[li], starts[li + 1],
        (LI_Room){band_widths[li], state->width_parts[li]}, line_tops[li],
        glayinline_lay_tab_origin(p, starts[li], band_starts[li], band_widths[li], state->container), ew, tabadv, state->ruby_reclaim, state->spacing_trim);
    const size_t b = state->box_of[li] < line_count ? state->box_of[li] : line_count;

    /* The box's height is rounded to the step once, below, and not each line's in it. */
    glayinline_lay_share_box(&boxes[b], &m);
  }

  for (size_t li = 0; li < line_count; li++) {
    size_t ua = starts[li];
    size_t ub = starts[li + 1];
    LI_Line * line = &lines[li];
    GFNT_F26Dot6 line_width = band_widths[li];
    GFNT_F26Dot6 line_top = line_tops[li];
    GFNT_F26Dot6 tab_origin = glayinline_lay_tab_origin(p, ua, band_starts[li], line_width, state->container);
    LayoutLineState line_state = glayinline_lay_measure_line(p, ua, ub,
        (LI_Room){line_width, state->width_parts[li]}, line_top, tab_origin,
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

    line->top_rest = state->top_rests[li];
    bool trunc_line = false;
    bool bounded = line_width != LI_LAYOUT_UNBOUNDED;

    line_state.start_offset = band_starts[li];
    if (shared) {
      const size_t b = state->box_of[li] < line_count ? state->box_of[li] : line_count;

      glayinline_lay_shared_box(p, &boxes[b], &line_state);
    }

    if (line_state.invalid) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line metrics exceed the supported layout range");
      break;
    }

    hang_from = line_state.hang_from;
    natural = line_state.natural;
    /* The unit the hyphen follows: the line's last, or the last before a block ellipsis cut at a hyphenation point. */
    size_t hy_after = ub;
    bool at_mark = p->ell_box_hi && ua < p->ell_box_lo && p->ell_box_lo < ub && p->units[p->ell_box_lo - 1].hyphen
        && p->units[p->ell_box_lo - 1].opportunity;
    if (at_mark) hy_after = p->ell_box_lo;
    if ((hyphened[li] || at_mark) && hy_after > ua) {
      // The line ends inside a word: a hyphen follows its last letter, and takes room.
      const PRun * last = &p->runs[p->units[hy_after - 1].run];

      size_t hy_length;
      const uint32_t * hy_text = glayinline_lay_hyphen_text(p, last->span, &hy_length);
      r = glayinline_lay_shape_string_face(p, last->span, p->hyphen_face[last->span], 0, hy_text, hy_length,
          hy_g, &hy_n, &hy_w, &hy_run, -1, -1, ELL_GLYPHS, error);
      if (r != GLAYINLINE_OK) {
        goto fail;
      }
      hy_run.level = last->level;
      const LI_Length apart = glayinline_lay_hyphen_spacing(p, &p->units[hy_after - 1]);
      if (hy_n && (apart.steps || apart.part)) {
        const GFNT_F26Dot6 own = hy_g[hy_n - 1].advance;
        const bool spaced = glayinline_lay_space_glyph(&hy_g[hy_n - 1], apart);
        const int64_t width = (int64_t)hy_w + hy_g[hy_n - 1].advance - own;

        /*
         * No spacing a caller gives comes here: one is under 2^30 steps, and with those of its line, which the caller's side
         * holds to 3/2 of 2^30 together (hold_spacing()), one more is under 2^31.
         */
        if (!spaced || width < INT32_MIN || width > INT32_MAX) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, hy_g[hy_n - 1].glyph,
              "letter or word spacing overflows a glyph advance");
          goto fail;
        }
        hy_w = (GFNT_F26Dot6)width;
      }
      /* A cut that parted a word anywhere, for want of room at an opportunity, inserts no hyphen: one that does not fit. */
      if (at_mark && natural + hy_w > line_width) {
        at_mark = false;
        hy_n = 0;
        hy_w = 0;
      }
      else {
        hy_line = true;
        natural += hy_w;
      }
    }
    const int64_t hy_part = hy_line ? glayinline_lay_glyphs_part(hy_g, hy_n) : 0;
    const bool too_long = bounded
        && natural + (hy_part ? glayinline_lay_objects_over(p, ua, hang_from, ub, state->width_parts[li], hy_part)
                              : glayinline_lay_room_over(p, ua, hang_from, ub, state->width_parts[li])) > line_width;
    if (p->ell_count
        && ((p->options.max_lines && li + 1 == line_count && (more || too_long))
            || (p->options.overflow_ellipsis && too_long))) {
      size_t span = ub > ua ? p->runs[p->units[ub - 1].run].span
                            : (ua < p->unit_count ? p->runs[p->units[ua].run].span
                                                  : 0);

      r = glayinline_lay_shape_string(p, span, p->ell, p->ell_count, ell_g, &ell_n, &ell_w,
          &ell_run, -1, error);
      if (r != GLAYINLINE_OK) {
        goto fail;
      }
      if (bounded) {
        GFNT_F26Dot6 room = line_width - ell_w, used = 0;
        const int64_t ell_part = glayinline_lay_glyphs_part(ell_g, ell_n);
        size_t k = ua;

        while (k < ub && used + ew[k] + glayinline_lay_over_with(p, ua, k + 1, state->width_parts[li], ell_part) <= room) {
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
    const size_t text_end = hang_from < ub ? hang_from : ub;
    r = glayinline_lay_reshape_line(p, ua, ub, text_end, state->spacing_trim, state->ruby_reclaim,
        &reshape, error);
    if (r != GLAYINLINE_OK) {
      goto fail;
    }
    if (reshape.growth) {
      r = make_growth_room(state, li, run_used, glyph_used, reshape.growth, error);
      if (r != GLAYINLINE_OK) {
        glayinline_lay_reshape_free(p, &reshape);
        goto fail;
      }
      runs = state->runs;
      placed = state->placed;
    }
    natural += reshape.delta;
    if (bounded) natural = fill_leaders(p, ua, hang_from, natural, line_width, tabadv);
    {
      JustificationState justification = {
          p, allocator, gjf, gk, kres, &spool, &spool_len, &spool_cap
      };

      line->natural = natural;
      line->start_part = state->start_parts[li];
      line->width_part = state->width_parts[li];
      if (glayinline_lay_line_indented(p, state->line_base + li, ua)) line->indent_part = p->options.text_indent_part;
      line->group_pad = 0;
      if (bounded && p->options.text_group_align != GLAYINLINE_TEXT_GROUP_ALIGN_NONE) {
        /* Group alignment's padding takes room from justification too, never more than the line has left. */
        const int64_t left = (int64_t)line_width - natural;
        line->group_pad = left <= 0 ? 0 : p->options.text_group_space < left ? p->options.text_group_space : (GFNT_F26Dot6)left;
      }
      r = glayinline_lay_justify_line(&justification, line, ua, ub,
          hang_from < line_state.solid_end ? hang_from : line_state.solid_end, natural,
          line_width - line->group_pad, li, total_lines, bounded, trunc_line,
          &extra, &extra_rem, error);
      if (r != GLAYINLINE_OK) {
        glayinline_lay_reshape_free(p, &reshape);
        goto fail;
      }
    }
    LineBuildState build;
    {
      build = (LineBuildState){
        p, slices, slice_levels, order, line, ua, ub, hang_from, 0,
        hy_line, trunc_line, vertical, hy_g, ell_g, hy_n, ell_n,
        &hy_run, &ell_run, &line_state, state->ruby_reclaim, line_top, &reshape, state->boxes_on_line, state->boxes_found,
        state->box_chain, state->box_tokens, state->aug_slice, state->frag_edges, 0, SIZE_MAX, SIZE_MAX, 0, 0,
        state->box_open, state->side_edges, 0, 0
      };

      r = build_line_slices(&build, error);
      if (r != GLAYINLINE_OK) {
        glayinline_lay_reshape_free(p, &reshape);
        goto fail;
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
    placement.text_end = text_end;
    placement.end_hang = line_state.end_hang;
    placement.start_hang = line_state.start_hang;
    placement.extra = extra;
    placement.extra_rem = extra_rem;
    placement.vertical = vertical;
    placement.inline_mode = line_state.gap < 0;
    placement.line_ascent = line_state.exact_ascent - line_state.marks_over;
    placement.line_descent = line_state.exact_descent - line_state.marks_under;
    glayinline_lay_place_line(&placement, line, ns);
    if (p->box_count && !placement.failed) {
      build.reshape = NULL;
      r = make_box_pieces(&build, line, ns, error);
    }
    glayinline_lay_reshape_free(p, &reshape);
    if (r != GLAYINLINE_OK) break;
    if (placement.failed) {
      r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
          "line alignment exceeds the supported layout range");
      break;
    }
    line->truncated = trunc_line;
    line->box_index = state->box_of[li];
    line->segment = state->seg_of[li];
    line->last = ub >= p->unit_count || (ub > ua && glayinline_lay_ends_line(&p->units[ub - 1]));
    line->rtl = glayinline_lay_unit_rtl(p, ua);
    line->tab_origin = tab_origin;
    place_leaders(line, line->run_count);
    /* What fits of spaces that hang counts, on the side they are on. */
    if (line_state.held && !trunc_line) {
      line->extent += line_state.held;
      line->filled = true;
      if (placement.lead) placement.lead -= line_state.held;
    }
    line->offset = line_state.start_offset - placement.lead;
    if (ua == p->unit_count && p->trail_empty_width > 0) {
      line->extent = p->trail_empty_width;
      line->empty_part = p->trail_empty_part;
    }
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
  allocator->free_fn(allocator->ctx, boxes);
  layout_process_finish(state, p, width, vertical, spool, spool_len,
      spool_cap, run_used, glyph_used, any_truncated, y, widest);
  return r;

fail:
  // The one way out for a line that fails part way: the pool may have moved, and is the caller's to free.
  state->spool = spool;
  state->spool_len = spool_len;
  state->spool_cap = spool_cap;
  allocator->free_fn(allocator->ctx, boxes);
  return r;
}





GLAYINLINE_Result glayinline_engine_paragraph_layout(const LI_Paragraph * p, GFNT_F26Dot6 width, LI_Part width_part,
    LI_Layout * out, GLAYINLINE_Error * error) {
  return paragraph_layout_internal(p, (LI_Room){width, width_part}, NULL, out, error);
}

static GLAYINLINE_Result paragraph_layout_internal(const LI_Paragraph * p, LI_Room room,
    const LI_FlowSpec * spec, LI_Layout * out, GLAYINLINE_Error * error) {
  LayoutState state = {0};
  GFNT_F26Dot6 width = room.width;
  const LI_LineConstraint * constraint = spec ? spec->band : NULL;
  const bool flow = spec != NULL;
  LI_FlowSpec local;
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
      const size_t u = glayinline_lay_unit_at(p, spec->start_byte);

      if (u < p->unit_count ? p->cp_byte[p->units[u].cp_start] != spec->start_byte
                            : spec->start_byte != p->cp_byte[p->length]) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, spec->start_byte, GFNT_GLYPH_NONE,
            "the start byte is inside a character");
      }
      local.start_unit = u;
    }
    local.end_unit = p->unit_count;
    if (spec->end_byte && spec->end_byte != p->cp_byte[p->length]) {
      const size_t u = glayinline_lay_unit_at(p, spec->end_byte);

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
  state.allocator = p->allocator;
  r = layout_state_allocate(&state, p, flow ? (LI_Room){LI_LAYOUT_UNBOUNDED, 0} : room,
      spec, error);
  if (r != GLAYINLINE_OK) goto done;
  if (constraint && !state.more && !state.stopped_by_budget) {
    glayinline_lay_flow_wrap_optimize(p, constraint, &state);
    glayinline_lay_flow_avoid_short_last_line(p, constraint, &state);
  }
  else if (spec && !state.allowed && !state.keep_lines && !spec->line_end_count && !state.more && !state.stopped_by_budget) {
    glayinline_lay_boxes_wrap_optimize(p, &state, NULL);
  }
  if (!flow) {
    state.next_unit = p->unit_count;
  }
  if (state.more) {
    state.next_unit = state.starts[state.line_count];
  }
  r = layout_process_lines(p, flow ? 0 : width, vertical, &state, error);
  if (r != GLAYINLINE_OK) goto done;
  r = glayinline_lay_add_line_annotations(p, state.lines, state.line_count, state.ruby_reclaim, error);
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
      if (end > width) {
        width = (GFNT_F26Dot6)end;
        room.part = state.start_parts[li] + state.width_parts[li];
      }
    }
  }
  r = layout_state_trim(&state, state.line_count, error);
  if (r != GLAYINLINE_OK) goto done;
  layout_state_finish(&state, out, p, width, vertical, state.y, state.widest,
      state.line_count, state.any_truncated, state.ink);
  out->width_part = room.part;
  return GLAYINLINE_OK;
done:
  layout_state_free(&state);
  return r;
}

/** The one-band callback as boxes: a band is one segment, of no width when it has no room. */
static GLAYINLINE_Result band_boxes(void * ctx, double top, double height, LI_Segment * segments,
    size_t capacity, size_t * count, double * next_top) {
  const LI_LineConstraint * constraint = ctx;
  LI_Band band = {0};
  GLAYINLINE_Result r = constraint->band(constraint->ctx, (GFNT_F26Dot6)glayinline_lay_unit(top),
      (GFNT_F26Dot6)glayinline_lay_unit(height), &band);

  (void)capacity;
  if (r != GLAYINLINE_OK) {
    return r;
  }
  if (band.width < 0 || band.next_top < 0 || (int64_t)band.start + band.width > INT32_MAX) {
    return GLAYINLINE_ERR_INVALID;
  }
  segments[0].start = band.start;
  segments[0].width = band.width;
  segments[0].start_part = band.start_part;
  segments[0].width_part = band.width_part;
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
  return paragraph_layout_internal(p, (LI_Room){LI_LAYOUT_UNBOUNDED, 0}, &spec, out, error);
}

GLAYINLINE_Result glayinline_engine_paragraph_layout_boxes(const LI_Paragraph * p, const LI_FlowSpec * spec,
    LI_Layout * out, GLAYINLINE_Error * error) {
  if (!spec || !spec->boxes || !p) return GLAYINLINE_ERR_INVALID;
  return paragraph_layout_internal(p, (LI_Room){LI_LAYOUT_UNBOUNDED, 0}, spec, out, error);
}
