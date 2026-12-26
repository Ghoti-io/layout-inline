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
 * The anchors of a flow (::GLAYINLINE_FlowOptions::anchors): which line each is on, and what is before it there. The loop that
 * lays the lines and reports them is glayinline_lay_flow_boxes().
 */

#include "engine.h"
#include "layout_internal.h"
#include <string.h>

/** Whether empty box @p e lies before the anchor in the document. */
static bool empty_before(const LI_Paragraph * p, size_t e, const GLAYINLINE_FlowAnchor * anchor) {
  return p->empties[e].box < anchor->boxes_before;
}

/** The empty boxes between the text before unit @p u, whose last unit is @p live - 1, and the unit: [*lo, *hi). */
static void empties_at(const LI_Paragraph * p, size_t live, size_t u, size_t * lo, size_t * hi) {
  size_t a = 0, b;

  *lo = *hi = 0;
  if (!p->empty_count) {
    return;
  }
  *hi = u >= p->unit_count ? p->empty_count : u + 1 < p->unit_count ? p->units[u + 1].rare->empty_lo : p->trail_empty_lo;
  if (live) {
    // Of the empties beside the last unit, those after it: they follow those before it.
    a = p->units[live - 1].rare->empty_lo;
    b = live < p->unit_count ? p->units[live].rare->empty_lo : p->trail_empty_lo;
    while (a < b) {
      const size_t mid = a + (b - a) / 2;

      if (p->empties[mid].after) {
        b = mid;
      }
      else {
        a = mid + 1;
      }
    }
  }
  *lo = a;
  // Those after unit u are beyond it.
  for (a = *lo, b = *hi; a < b;) {
    const size_t mid = a + (b - a) / 2;

    if (p->empties[mid].unit < u || !p->empties[mid].after) {
      a = mid + 1;
    }
    else {
      b = mid;
    }
  }
  *hi = a;
}

/** The first of the empties [lo, hi) that is not before the anchor. */
static size_t empties_split(const LI_Paragraph * p, size_t lo, size_t hi, const GLAYINLINE_FlowAnchor * anchor) {
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;

    if (empty_before(p, mid, anchor)) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  return lo;
}

/**
 * Whether a box that holds the anchor begins after the text before it, whose last unit is @p live - 1. Collapsed white
 * space may be between, in the box too: the box begins at its first text that did not collapse (set_box_edges()), and a
 * line that ends before it ends "at its margin edge" (CSS Text 3 5.1), so the anchor, which is in the box, is after that.
 */
static bool begins_after(const LI_Paragraph * p, size_t live, const GLAYINLINE_FlowAnchor * anchor) {
  const size_t text = live < p->unit_count ? p->cp_byte[p->units[live].cp_start] : p->cp_byte[p->length];

  for (size_t b = anchor->box; b && p->boxes[b - 1].end_byte > anchor->offset; b = p->boxes[b - 1].parent) {
    if (p->boxes[b - 1].start_byte >= text) return true;
  }
  return false;
}

GLAYINLINE_Result glayinline_lay_flow_anchors_init(FlowAnchors * out, const LI_Paragraph * p, const LI_FlowSpec * spec,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  size_t unit = 0, live = 0;

  memset(out, 0, sizeof *out);
  out->paragraph = p;
  out->anchors = spec->anchors;
  if (!spec->anchor_count) {
    return GLAYINLINE_OK;
  }
  out->at = allocator->calloc_fn(allocator->ctx, spec->anchor_count, sizeof *out->at);
  out->empty_sum = allocator->calloc_fn(allocator->ctx, p->empty_count + 1, sizeof *out->empty_sum);
  out->empty_part = allocator->calloc_fn(allocator->ctx, p->empty_count + 1, sizeof *out->empty_part);
  if (!out->at || !out->empty_sum || !out->empty_part) {
    glayinline_lay_flow_anchors_free(out);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the flow's anchors");
  }
  out->count = spec->anchor_count;
  for (size_t e = 0; e < p->empty_count; e++) {
    const PBox * box = &p->boxes[p->empties[e].box];

    out->empty_sum[e + 1] = out->empty_sum[e] + box->edge_start + box->edge_end;
    out->empty_part[e + 1] = out->empty_part[e] + box->start_part + box->end_part;
  }
  for (size_t i = 0; i < out->count; i++) {
    const GLAYINLINE_FlowAnchor * anchor = &spec->anchors[i];
    FlowAnchorAt * at = &out->at[i];

    if (!glayinline_lay_anchor_valid(p, anchor)
        || (i && (anchor->offset < anchor[-1].offset || anchor->boxes_before < anchor[-1].boxes_before))) {
      glayinline_lay_flow_anchors_free(out);
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, anchor->offset, GFNT_GLYPH_NONE,
          "a flow anchor is not a place in the text, or not in its order");
    }
    while (unit < p->unit_count && p->cp_byte[p->units[unit].cp_start] < anchor->offset) {
      unit++;
      if (!p->units[unit - 1].collapsed_away) {
        live = unit;
      }
    }
    at->unit = unit;
    at->live = live;
    empties_at(p, live, unit, &at->empty_lo, &at->empty_hi);
    at->empty_split = empties_split(p, at->empty_lo, at->empty_hi, anchor);
    // Past a forced break, whatever white space collapsed after it, is the next line.
    at->stays = !(live && p->units[live - 1].hard) && !glayinline_lay_anchor_goes_on(p, anchor)
        && !begins_after(p, live, anchor)
        && (at->empty_split == at->empty_lo || (p->empties[at->empty_split - 1].after
            && !p->boxes[p->empties[at->empty_split - 1].box].goes_on));
  }
  // The anchors that lines laid before this flow had are theirs.
  while (out->first < out->count && spec->start_unit
      && (out->at[out->first].unit < spec->start_unit
          || (out->at[out->first].live <= spec->start_unit && out->at[out->first].stays))) {
    out->first++;
  }
  return GLAYINLINE_OK;
}

void glayinline_lay_flow_anchors_free(FlowAnchors * a) {
  if (a->paragraph) {
    a->paragraph->allocator->free_fn(a->paragraph->allocator->ctx, a->at);
    a->paragraph->allocator->free_fn(a->paragraph->allocator->ctx, a->empty_sum);
    a->paragraph->allocator->free_fn(a->paragraph->allocator->ctx, a->empty_part);
  }
  memset(a, 0, sizeof *a);
}

bool glayinline_lay_flow_anchor_on(const FlowAnchors * a, size_t i, size_t from, size_t to) {
  const LI_Paragraph * p = a->paragraph;
  const FlowAnchorAt * at = &a->at[i];

  // The text's end has no line after it but the empty one that a forced break leaves.
  return at->unit < to || (at->live <= to
      && (at->stays || (to == p->unit_count && (from == to || !p->units[to - 1].hard))));
}

/**
 * The room the edges of inline boxes take between the text before anchor @p i and it, beyond what the widths of that text's units
 * hold: less than zero where those hold an edge that comes after the anchor. White space that collapsed after that text holds the
 * empty boxes before it, too: @p held says whether its widths are counted with the text's, or its boxes are here. @p part
 * receives what the grid leaves out of it.
 */
static int64_t edges_before(const FlowAnchors * a, size_t i, size_t from, bool held, int64_t * part) {
  const LI_Paragraph * p = a->paragraph;
  const FlowAnchorAt * at = &a->at[i];
  // The line has text before it, or the end of boxes that go on from the line before, whose edges its lead has.
  const bool text = at->live > from || glayinline_lay_going(p, from);
  const size_t lo = at->empty_lo, hi = at->empty_split;
  int64_t edges = 0;

  *part = 0;

  // Empty boxes: those after a unit are in its width, those before the anchor's own are in no width yet.
  if (lo < at->empty_hi) {
    size_t mid_lo = lo, mid_hi = at->empty_hi;

    while (mid_lo < mid_hi) {
      const size_t mid = mid_lo + (mid_hi - mid_lo) / 2;

      if (p->empties[mid].after || (held && p->empties[mid].unit < at->unit)) {
        mid_lo = mid + 1;
      }
      else {
        mid_hi = mid;
      }
    }
    if (hi > mid_lo) {
      edges += a->empty_sum[hi] - a->empty_sum[mid_lo];
      *part += a->empty_part[hi] - a->empty_part[mid_lo];
    }
    else if (text) {
      edges -= a->empty_sum[mid_lo] - a->empty_sum[hi];
      *part -= a->empty_part[mid_lo] - a->empty_part[hi];
    }
  }
  // The boxes that hold it: a box that has text on both sides has no edge here, and nor has any that holds it.
  for (size_t b = a->anchors[i].box; b; b = p->boxes[b - 1].parent) {
    const PBox * box = &p->boxes[b - 1];

    if (!box->first) {
      edges -= box->edge_end;
      *part -= box->end_part;
      continue;
    }
    if (box->first <= at->unit && box->last > at->unit) {
      break;
    }
    if (box->first > at->unit) {
      edges += box->edge_start;
      *part += box->start_part;
    }
    else if (text) {
      edges -= box->edge_end;
      *part -= box->end_part;
    }
  }
  return edges;
}

bool glayinline_lay_flow_anchor_leads(const FlowAnchors * a, size_t i, size_t from) {
  const LI_Paragraph * p = a->paragraph;

  int64_t part;
  return a->at[i].live <= from && edges_before(a, i, from, false, &part) == 0 && !part
      && !(from < p->unit_count && (p->units[from].rare->line_lead || (p->edge_parts && p->edge_parts[from].lead)));
}

bool glayinline_lay_flow_anchors_lead(const FlowAnchors * a) {
  for (size_t i = 0; i < a->count; i++) {
    if (!glayinline_lay_flow_anchor_leads(a, i, 0)) {
      return false;
    }
  }
  return true;
}

GLAYINLINE_Result glayinline_engine_flow_anchors_lead(const LI_Paragraph * p, const GLAYINLINE_FlowAnchor * anchors,
    size_t count, bool * lead, GLAYINLINE_Error * error) {
  const LI_FlowSpec spec = {.anchors = anchors, .anchor_count = count};
  FlowAnchors a;
  const GLAYINLINE_Result r = glayinline_lay_flow_anchors_init(&a, p, &spec, error);

  if (r == GLAYINLINE_OK) {
    *lead = glayinline_lay_flow_anchors_lead(&a);
    glayinline_lay_flow_anchors_free(&a);
  }
  return r;
}

GFNT_F26Dot6 glayinline_lay_flow_anchor_used(const FlowAnchors * a, size_t i, FlowAnchorSum * sum, const GFNT_F26Dot6 * ew,
    size_t hang_from, LI_Room room, LI_Part * used_part) {
  const LI_Paragraph * p = a->paragraph;
  int64_t used, whole;

  for (; sum->at < a->at[i].unit; sum->at++) {
    const Unit * u = &p->units[sum->at];
    const int64_t width = (int64_t)ew[sum->at] - (sum->at + 1 == hang_from ? u->rare->line_trail : 0);

    sum->width += width;
    if (u->collapsed_away) {
      continue;
    }
    if (u->space && !u->hard && glayinline_lay_spaces_hang(p, u)) {
      const int64_t blank = width - u->rare->edge_before - u->rare->edge_after - (sum->at == sum->from ? u->rare->line_lead : 0);
      const bool goes = glayinline_lay_space_goes(p, u);

      /* What the grid leaves out of the space goes with it. */
      const int64_t part = !p->part_sums ? 0
          : glayinline_lay_tab_stop(p, u) > 0 ? -glayinline_lay_tab_rest(p, sum->from, sum->at)
          : u->part - glayinline_lay_unit_steps(p, sum->from, sum->at) * LI_PART_ONE;

      sum->hangs += blank;
      sum->hangs_part += part;
      sum->removed = goes ? sum->removed + blank : 0;
      sum->removed_part = goes ? sum->removed_part + part : 0;
    }
    else {
      sum->hangs = sum->removed = 0;
      sum->hangs_part = sum->removed_part = 0;
    }
  }
  used = edges_before(a, i, sum->from, true, &whole);
  if (a->at[i].unit == sum->from && sum->from < p->unit_count) {
    used += p->units[sum->from].rare->line_lead;
    if (p->edge_parts) whole += p->edge_parts[sum->from].lead;
  }
  // Preserved spaces take the room there is, and hang beyond it (css-text-3 4.1.2).
  {
    whole += glayinline_lay_line_rest(p, sum->from, a->at[i].unit);
    const int64_t kept_whole = whole - sum->removed_part, bare_whole = whole - sum->hangs_part;
    const int64_t kept_steps = glayinline_lay_part_steps(kept_whole), bare_steps = glayinline_lay_part_steps(bare_whole);
    const int64_t kept = used + kept_steps + sum->width - sum->removed, bare = used + bare_steps + sum->width - sum->hangs;
    const LI_Part kept_part = (LI_Part)(kept_whole - kept_steps * LI_PART_ONE);
    const LI_Part bare_part = (LI_Part)(bare_whole - bare_steps * LI_PART_ONE);

    if (kept < room.width || (kept == room.width && kept_part <= room.part)) used = kept, *used_part = kept_part;
    else if (bare > room.width || (bare == room.width && bare_part > room.part)) used = bare, *used_part = bare_part;
    else used = room.width, *used_part = room.part;
  }
  return used > INT32_MAX ? INT32_MAX : used < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)used;
}
