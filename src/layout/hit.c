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
 * Hit testing, carets and selection rectangles.
 *
 * Everything is built from the *boxes* of a line: one per grapheme, in visual
 * order, with the bytes it stands for and the range it covers along the line.
 * In vertical text the line is a column and the range is a span of y; for
 * sideways-lr, whose lines read upward, the boxes are worked out in the frame
 * of sideways-rl (coordinates measured from the bottom) and turned back at the
 * edges. A cluster of
 * several graphemes (a ligature) is divided at the font's `GDEF` ligature
 * carets when it has one per component and evenly otherwise. A newline is not a
 * box, so nothing lands after it.
 */

#include "engine.h"
#include <ghoti.io/unicode/break.h>
#include <stdlib.h>
#include <string.h>
#include "layout_internal.h"

typedef struct {
  size_t lo, hi;        // bytes
  /* Along the line, in the frame where it reads toward larger values: the pen where the cluster begins and
   * where its advance takes it. x0 > x1 when negative spacing takes the pen back; carets use the two as
   * they are, and geometry uses box_left() and box_right(). */
  GFNT_F26Dot6 x0, x1;
  bool rtl;
  bool past;            // removed white space outside the end edges of the boxes that hold it
} Box;

static GFNT_F26Dot6 box_left(const Box * b) {
  return b->x0 < b->x1 ? b->x0 : b->x1;
}

static GFNT_F26Dot6 box_right(const Box * b) {
  return b->x0 < b->x1 ? b->x1 : b->x0;
}

static bool is_vertical(const LI_Layout * l) {
  return l->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
}

static bool is_flipped(const LI_Layout * l) {
  return l->writing_mode == GLAYINLINE_WRITING_SIDEWAYS_LR;
}

/** A coordinate along the line, turned to the frame the boxes are in (and back: it is its own inverse). */
static GFNT_F26Dot6 canon(const LI_Layout * l, GFNT_F26Dot6 c) {
  return is_flipped(l) ? l->height - c : c;
}

static bool is_newline(uint32_t cp) {
  return cp == 0x0A || cp == 0x0B || cp == 0x0C || cp == 0x0D || cp == 0x85
      || cp == 0x2028 || cp == 0x2029;
}

/** The index of the code point that starts at byte @p b, or the count. */
static size_t cp_of_byte(const LI_Paragraph * p, size_t b) {
  size_t lo = 0, hi = p->length;

  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;

    if (p->cp_byte[mid] < b) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  return lo;
}

/** Where a line's text ends, not counting a newline that ended it. */
static size_t text_end(const LI_Paragraph * p, const LI_Line * line) {
  size_t c = cp_of_byte(p, line->end);

  if (c > cp_of_byte(p, line->start) && is_newline(p->cps[c - 1])) {
    return p->cp_byte[c - 1];
  }
  return line->end;
}

static GFNT_F26Dot6 mul_div(GFNT_F26Dot6 a, size_t num, size_t den) {
  return (GFNT_F26Dot6)((int64_t)a * (int64_t)num / (int64_t)den);
}

/**
 * Append the boxes of one glyph group (glyphs [g0, g1) of a run, one cluster)
 * covering the bytes [lo, hi). Returns the new count.
 */
static size_t add_group(const LI_Paragraph * p, const LI_Layout * layout,
    const LI_LineRun * run, const LI_PlacedGlyph * glyphs, size_t g0, size_t g1, size_t lo, size_t hi, Box * boxes,
    size_t n) {
  const LI_PlacedGlyph * first = &glyphs[g0];
  GFNT_F26Dot6 x0 = canon(layout, is_vertical(layout) ? first->pen_y : first->pen_x), x1 = x0;
  bool rtl = (run->level & 1) != 0;
  size_t c0 = cp_of_byte(p, lo), c1 = cp_of_byte(p, hi);
  size_t graphemes = 0;
  size_t cuts[64];   // grapheme starts, as code point indices
  GFNT_F26Dot6 edge[65];
  GUNI_BreakOptions bo;

  for (size_t g = g0; g < g1; g++) {
    x1 += glyphs[g].advance;
  }
  if (c1 > c0 && c1 - c0 == 1 && is_newline(p->cps[c0])) {
    return n;   // a newline is not a place
  }
  memset(&bo, 0, sizeof bo);
  bo.kind = GUNI_BREAK_GRAPHEME;
  for (size_t c = c0; c < c1 && graphemes < 64; c++) {
    // A character that collapsing removed inside the cluster has no part of it.
    if (c == c0 || (p->cp_byte[c] > p->cp_byte[c - 1] && !(p->collapsed && p->collapsed[c])
            && guni_break_at_codepoints(&bo, p->cps, p->length, c))) {
      cuts[graphemes++] = c;
    }
  }
  if (graphemes <= 1) {
    boxes[n].lo = lo;
    boxes[n].hi = hi;
    boxes[n].x0 = x0;
    boxes[n].x1 = x1;
    boxes[n].rtl = rtl;
    return n + 1;
  }
  // The visual edges between the graphemes: the font's carets when it gives
  // one fewer than the graphemes for a lone glyph, an even division otherwise.
  edge[0] = x0;
  edge[graphemes] = x1;
  {
    int32_t carets[64];
    size_t have = 0;

    if (g1 - g0 == 1 && run->face && run->orientation != GLAYINLINE_ORIENT_RUN_UPRIGHT) {
      const LI_TextStyle * style = &p->styles[run->span];
      uint16_t upem = 0;

      have = gfnt_face_ligature_carets(run->face, first->glyph, 0,
          glayinline_lay_face_variation(style, run->face_index), 0, carets, 64);
      if (have == graphemes - 1 && gfnt_face_units_per_em(run->face, &upem, NULL)
              == GFNT_OK && upem) {
        GFNT_F16Dot16 scale = (GFNT_F16Dot16)(((int64_t)run->size * 1024
            + upem / 2) / upem);

        for (size_t i = 0; i < have; i++) {
          edge[i + 1] = x0 + gfnt_units_to_pixels(carets[i], scale);
        }
      }
      else {
        have = 0;
      }
    }
    if (!have) {
      for (size_t i = 1; i < graphemes; i++) {
        edge[i] = x0 + mul_div(x1 - x0, i, graphemes);
      }
    }
  }
  for (size_t v = 0; v < graphemes; v++) {
    size_t j = rtl ? graphemes - 1 - v : v;   // the logical index

    boxes[n].lo = p->cp_byte[cuts[j]];
    boxes[n].hi = j + 1 < graphemes ? p->cp_byte[cuts[j + 1]] : hi;
    boxes[n].x0 = edge[v];
    boxes[n].x1 = edge[v + 1];
    boxes[n].rtl = rtl;
    n++;
  }
  return n;
}

/** The boxes of a line, in visual order. Free with the paragraph's allocator. */
static GLAYINLINE_Result line_boxes(const LI_Paragraph * p, const LI_Layout * layout,
    const LI_Line * line, Box ** out, size_t * count) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  Box * boxes = allocator->calloc_fn(allocator->ctx, p->length + 2, sizeof *boxes);
  size_t n = 0;
  LI_GlyphBuffer buffer = {NULL, 0};

  if (!boxes) {
    return GLAYINLINE_ERR_OOM;
  }
  for (size_t k = 0; k < line->run_count; k++) {
    const LI_LineRun * run = &line->runs[k];
    const size_t made = n;
    bool rtl = (run->level & 1) != 0;
    size_t g = 0;
    const LI_PlacedGlyph * glyphs;

    if (!glayinline_lay_run_glyphs(layout, run, &buffer, &glyphs)) {
      allocator->free_fn(allocator->ctx, boxes);
      return GLAYINLINE_ERR_OOM;
    }
    if (run->combined && run->glyph_count && run->end > run->start) {
      // A composition is one character: one place, whatever its glyphs and characters.
      GFNT_F26Dot6 x0 = canon(layout, glyphs[0].pen_y), x1 = x0;

      for (size_t q = 0; q < run->glyph_count; q++) {
        x1 += glyphs[q].advance;
      }
      boxes[n].lo = run->start;
      boxes[n].hi = run->end;
      boxes[n].x0 = x0;
      boxes[n].x1 = x1;
      boxes[n].rtl = rtl;
      n++;
      continue;
    }
    while (g < run->glyph_count) {
      size_t e = g + 1;
      size_t lo = glyphs[g].cluster, hi;

      while (e < run->glyph_count && glyphs[e].cluster == lo) {
        e++;
      }
      if (rtl) {
        // Visual order: clusters fall along the array, so the previous
        // group's cluster is where this one ends.
        hi = g == 0 ? run->end : glyphs[g - 1].cluster;
      }
      else {
        hi = e < run->glyph_count ? glyphs[e].cluster : run->end;
      }
      if (hi > lo) {
        n = add_group(p, layout, run, glyphs, g, e, lo, hi, boxes, n);
      }
      g = e;
    }
    for (size_t i = made; i < n; i++) {
      boxes[i].past = run->hanging;
    }
  }
  glayinline_lay_glyph_buffer_free(layout, &buffer);
  *out = boxes;
  *count = n;
  return GLAYINLINE_OK;
}

static bool valid(const LI_Paragraph * p, const LI_Layout * l) {
  return p && l && l->lines && l->line_count;
}

static bool annotation_contains(const LI_LineAnnotation * a, GFNT_F26Dot6 x, GFNT_F26Dot6 y) {
  if (x >= a->box.x && x < a->box.x + a->box.width
      && y >= a->box.y && y < a->box.y + a->box.height) return true;
  for (size_t i = 0; i < a->child_count; i++) {
    if (annotation_contains(&a->children[i], x, y)) return true;
  }
  return false;
}

static const LI_LineAnnotation * annotation_at(const LI_LineAnnotation * annotations,
    size_t count, GFNT_F26Dot6 x, GFNT_F26Dot6 y) {
  for (size_t i = 0; i < count; i++) {
    const LI_LineAnnotation * a = &annotations[i];
    if (annotation_contains(a, x, y)) return a;
  }
  return NULL;
}

GLAYINLINE_Result glayinline_engine_layout_hit_test(const LI_Paragraph * p, const LI_Layout * l,
    GFNT_F26Dot6 x, GFNT_F26Dot6 y, GLAYINLINE_Hit * out) {
  size_t li = 0;
  Box * boxes = NULL;
  size_t n = 0;
  GLAYINLINE_Hit hit;
  GLAYINLINE_Result r;

  if (!valid(p, l) || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (!is_vertical(l)) {
    while (li + 1 < l->line_count && y >= l->lines[li].box.y + l->lines[li].box.height) {
      li++;
    }
  }
  else if (l->writing_mode == GLAYINLINE_WRITING_VERTICAL_RL
      || l->writing_mode == GLAYINLINE_WRITING_SIDEWAYS_RL) {
    // Columns read from the right: the next one is further left.
    while (li + 1 < l->line_count && x < l->lines[li].box.x) {
      li++;
    }
  }
  else {
    while (li + 1 < l->line_count && x >= l->lines[li].box.x + l->lines[li].box.width) {
      li++;
    }
  }
  r = line_boxes(p, l, &l->lines[li], &boxes, &n);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  hit.line = li;
  hit.offset = l->lines[li].start;
  hit.affinity = GLAYINLINE_AFFINITY_DOWNSTREAM;
  {
    const LI_LineAnnotation * annotation = annotation_at(l->lines[li].annotations,
        l->lines[li].annotation_count, x, y);
    if (annotation) {
    const LI_Rect box = annotation->box;
      const GFNT_F26Dot6 along = is_vertical(l) ? y : x;
      const GFNT_F26Dot6 start = is_vertical(l) ? box.y : box.x;
      const GFNT_F26Dot6 extent = is_vertical(l) ? box.height : box.width;
      /* Nested annotation offsets belong to the parent annotation text. Until that text has
       * a source mapping, a hit on any descendant resolves to the top-level base range. */
      hit.offset = along < start + extent / 2 ? annotation->base_start : annotation->base_end;
      hit.affinity = hit.offset == annotation->base_start
          ? GLAYINLINE_AFFINITY_DOWNSTREAM : GLAYINLINE_AFFINITY_UPSTREAM;
      p->allocator->free_fn(p->allocator->ctx, boxes);
      *out = hit;
      return GLAYINLINE_OK;
    }
  }
  if (n) {
    size_t pick = n;
    bool leading;

    x = canon(l, is_vertical(l) ? y : x);
    // The box the point is in; boxes are in visual order unless negative spacing took the pen back, so
    // when none holds it, the first that ends past it.
    for (size_t i = 0; i < n; i++) {
      if (box_left(&boxes[i]) <= x && x < box_right(&boxes[i])) {
        pick = i;
        break;
      }
    }
    for (size_t i = 0; pick == n && i < n; i++) {
      if (x < box_right(&boxes[i])) {
        pick = i;
      }
    }
    if (pick == n) {
      pick = n - 1;
      leading = false;   // past the last box: its far visual edge
    }
    else if (x < box_left(&boxes[pick])) {
      leading = true;    // before the first box (or in a gap): its near edge
    }
    else {
      leading = x - box_left(&boxes[pick]) < box_right(&boxes[pick]) - x;   // the left half
    }
    // A cluster whose pen went back has its start on the right: the half nearer the pen is the start.
    if (boxes[pick].x0 > boxes[pick].x1) {
      leading = !leading;
    }
    // `leading` here means the visual left; the logical start is the left
    // edge in a left-to-right box and the right edge in a right-to-left one.
    {
      const Box * b = &boxes[pick];
      bool logical_start = b->rtl ? !leading : leading;

      hit.offset = logical_start ? b->lo : b->hi;
      hit.affinity = logical_start ? GLAYINLINE_AFFINITY_DOWNSTREAM
                                   : GLAYINLINE_AFFINITY_UPSTREAM;
    }
  }
  p->allocator->free_fn(p->allocator->ctx, boxes);
  *out = hit;
  return GLAYINLINE_OK;
}

/** Whether box @p b (1 + its index) is @p inner or holds it. */
static bool holds(const LI_Paragraph * p, size_t b, size_t inner) {
  while (inner > b) {   // a box's holder is earlier in the array
    inner = p->boxes[inner - 1].parent;
  }
  return inner == b;
}

/** 1 + the innermost box of the unit whose text starts at or before byte @p byte, or 0. */
static size_t box_at_byte(const LI_Paragraph * p, size_t byte) {
  size_t lo = 0, hi = p->unit_count;
  const size_t c = cp_of_byte(p, byte);

  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;

    if (p->units[mid].cp_start <= c) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  return lo ? p->runs[p->units[lo - 1].run].box : 0;
}

/** Whether what is just before byte @p offset is a forced break. */
static bool after_break(const LI_Paragraph * p, size_t offset) {
  size_t c = cp_of_byte(p, offset);
  uint32_t cp;
  GLAYINLINE_WhiteSpaceCollapse ws;

  if (!c) {
    return false;
  }
  cp = p->cps[c - 1];
  ws = glayinline_lay_ws_collapse(p->cp_ws[c - 1]);
  if (cp == 0x0A || cp == 0x0D) {
    return ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE || ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS
        || ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES;
  }
  return is_newline(cp);
}

/** Whether what is just before byte @p offset ends a line for whatever follows it: a forced break, or kept space. */
static bool sends_on(const LI_Paragraph * p, size_t offset) {
  size_t c = cp_of_byte(p, offset);
  uint32_t cp;
  GLAYINLINE_WhiteSpaceCollapse ws;

  if (!c || after_break(p, offset)) {
    return c != 0;
  }
  cp = p->cps[c - 1];
  ws = glayinline_lay_ws_collapse(p->cp_ws[c - 1]);
  return (cp == 0x20 || cp == 0x09) && (ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE
      || ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES || ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES);
}

/** A place in a paragraph's text, as ::glayinline_layout_anchor() names it. */
typedef struct {
  size_t offset, box, boxes_before;
} Place;

/** Whether an empty inline box of @p p begins at the place and lies before it. */
static bool follows_empty(const LI_Paragraph * p, const Place * place) {
  size_t around = place->box, lo = 0, index = place->boxes_before;

  // The boxes are in document order, so those that begin there are together, and one with text there holds the place.
  while (lo < index) {
    const size_t mid = lo + (index - lo) / 2;

    if (p->boxes[mid].start_byte <= place->offset) {
      lo = mid + 1;
    }
    else {
      index = mid;
    }
  }
  while (index-- && p->boxes[index].start_byte == place->offset) {
    while (around > index + 1) {
      around = p->boxes[around - 1].parent;
    }
    if (!p->boxes[index].first && around != index + 1) {
      return true;
    }
  }
  return false;
}

/** Whether @p place is one of @p p's. */
static bool valid_place(const LI_Paragraph * p, const Place * place) {
  const size_t offset = place->offset, box = place->box;

  return box <= place->boxes_before && place->boxes_before <= p->box_count && offset <= p->cp_byte[p->length]
      && p->cp_byte[cp_of_byte(p, offset)] == offset
      && (!box || (offset >= p->boxes[box - 1].start_byte && offset <= p->boxes[box - 1].end_byte));
}

/** Whether a box that begins at the place holds it and has content after it. */
static bool opens_box(const LI_Paragraph * p, const Place * place) {
  for (size_t b = place->box; b; b = p->boxes[b - 1].parent) {
    if (p->boxes[b - 1].start_byte == place->offset && p->boxes[b - 1].end_byte > place->offset) {
      return true;
    }
  }
  return false;
}

bool glayinline_lay_anchor_valid(const LI_Paragraph * p, const GLAYINLINE_FlowAnchor * anchor) {
  const Place place = {anchor->offset, anchor->box, anchor->boxes_before};

  return valid_place(p, &place);
}

bool glayinline_lay_anchor_goes_on(const LI_Paragraph * p, const GLAYINLINE_FlowAnchor * anchor) {
  const Place place = {anchor->offset, anchor->box, anchor->boxes_before};

  return opens_box(p, &place) || after_break(p, place.offset);
}

/** A box of a line among those in the order of their ends, and what an anchor before the next of them is beside. */
typedef struct {
  size_t hi, box;   // where it ends, and its index in the line's boxes
  size_t before;    // of it and those that end before it, the last in the text
  size_t after;     // of it and those that end after it, the first in the text
} Near;

/** An empty inline box of a line: where it is, its index in the paragraph's boxes, and the edges of those before it. */
typedef struct {
  size_t at, box;
  int64_t sum;
} Beside;

/** One line of text as anchors are looked up in it, so that each costs no pass over the line. */
typedef struct {
  Box * boxes;
  Near * near;       // count of them
  size_t count;
  Beside * empties;  // empty_count of them in document order, and one past them for the sum
  size_t empty_count;
  size_t solid_end, end; // the bytes past the last of its text that is not removed at its end, and past the line
} AnchorLine;

static int near_order(const void * a, const void * b) {
  const Near * x = a, * y = b;

  return x->hi != y->hi ? (x->hi < y->hi ? -1 : 1) : x->box < y->box ? -1 : x->box > y->box;
}

static int beside_order(const void * a, const void * b) {
  const Beside * x = a, * y = b;

  return x->box < y->box ? -1 : x->box > y->box;
}

static void anchor_line_free(const LI_Paragraph * p, AnchorLine * line) {
  p->allocator->free_fn(p->allocator->ctx, line->boxes);
  p->allocator->free_fn(p->allocator->ctx, line->near);
  p->allocator->free_fn(p->allocator->ctx, line->empties);
  memset(line, 0, sizeof *line);
}

/**
 * Make @p out of a line of @p p whose boxes are those of @p line: the empty inline boxes on it are among [first, end) of
 * p->empties, and begin in the bytes [lo, hi]. Free with anchor_line_free(), a failure included.
 */
static GLAYINLINE_Result anchor_line_make(AnchorLine * out, const LI_Paragraph * p, const LI_Layout * l,
    const LI_Line * line, size_t first, size_t end, size_t lo, size_t hi) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  GLAYINLINE_Result r;
  int64_t sum = 0;

  memset(out, 0, sizeof *out);
  r = line_boxes(p, l, line, &out->boxes, &out->count);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  out->near = allocator->calloc_fn(allocator->ctx, out->count + 1, sizeof *out->near);
  out->empties = allocator->calloc_fn(allocator->ctx, end - first + 1, sizeof *out->empties);
  if (!out->near || !out->empties) {
    return GLAYINLINE_ERR_OOM;
  }
  out->end = line->end;
  for (size_t i = 0; i < out->count; i++) {
    if (!out->boxes[i].past && out->solid_end < out->boxes[i].hi) {
      out->solid_end = out->boxes[i].hi;
    }
    out->near[i].hi = out->boxes[i].hi;
    out->near[i].box = i;
  }
  if (out->count > 1) {
    qsort(out->near, out->count, sizeof *out->near, near_order);
  }
  for (size_t i = 0; i < out->count; i++) {
    const size_t box = out->near[i].box, last = i ? out->near[i - 1].before : box;

    out->near[i].before = out->boxes[box].lo > out->boxes[last].lo ? box : last;
  }
  for (size_t i = out->count; i--;) {
    const size_t box = out->near[i].box, next = i + 1 < out->count ? out->near[i + 1].after : box;

    out->near[i].after = out->boxes[box].lo < out->boxes[next].lo ? box : next;
  }
  for (size_t e = first; e < end; e++) {
    const size_t box = p->empties[e].box, at = p->boxes[box].start_byte;

    if (at >= lo && at <= hi) {
      out->empties[out->empty_count].at = at;
      out->empties[out->empty_count++].box = box;
    }
  }
  if (out->empty_count > 1) {
    qsort(out->empties, out->empty_count, sizeof *out->empties, beside_order);
  }
  for (size_t e = 0; e < out->empty_count; e++) {
    const PBox * box = &p->boxes[out->empties[e].box];

    out->empties[e].sum = sum;
    sum += (int64_t)box->edge_start + box->edge_end;
  }
  out->empties[out->empty_count].sum = sum;
  return GLAYINLINE_OK;
}

/** How many of a line's empty boxes begin before byte @p at, or at it with an index below @p box. */
static size_t empties_before(const AnchorLine * line, size_t at, size_t box) {
  size_t lo = 0, hi = line->empty_count;

  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    const Beside * e = &line->empties[mid];

    if (e->at < at || (e->at == at && e->box < box)) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  return lo;
}

/**
 * The end edge of box @p b (1 + its index) where it lies between the box's text on the line and the removed white space after that, which
 * is drawn past it though the box holds it; else 0.
 */
static int64_t edge_before_removed(const LI_Paragraph * p, const AnchorLine * line, size_t b) {
  const PBox * box = &p->boxes[b - 1];

  return box->first && box->start_byte < line->solid_end && (box->clone || (box->end_byte <= line->end && !box->continues))
      ? box->edge_end : 0;
}

/**
 * Where @p place stands along one line of text: the text runs from @p from to @p to in the frame it reads toward larger
 * values in.
 */
static GFNT_F26Dot6 place_on_line(const LI_Paragraph * p, const AnchorLine * line, int64_t from, int64_t to,
    bool line_rtl, const Place * place, bool * out_rtl) {
  const size_t offset = place->offset, box = place->box;
  const Box * before = NULL, * after = NULL;
  int64_t x, back = 0, on = 0, edges_in = 0, preceding = 0, following = 0;
  bool rtl;

  {
    size_t lo = 0, hi = line->count;   // the boxes that end by the offset

    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;

      if (line->near[mid].hi <= offset) {
        lo = mid + 1;
      }
      else {
        hi = mid;
      }
    }
    if (lo) {
      before = &line->boxes[line->near[lo - 1].before];
    }
    if (lo < line->count) {
      after = &line->boxes[line->near[lo].after];
    }
  }
  // Between two directions it takes the line's, as a neutral there would.
  rtl = before && after ? (before->rtl == after->rtl ? before->rtl : line_rtl)
      : before ? (before->rtl == line_rtl ? before->rtl : line_rtl)
      : after ? (after->rtl == line_rtl ? after->rtl : line_rtl) : line_rtl;
  // In what goes on from the line before it is where that is: beside the text, by the way that reads.
  if (!before && after && box && (p->boxes[box - 1].continues || p->boxes[box - 1].goes_on)) {
    rtl = after->rtl;
  }
  // The inline boxes' edges between the neighbor it is measured from and itself.
  for (size_t b = box; b; b = p->boxes[b - 1].parent) {
    if (p->boxes[b - 1].end_byte == offset && p->boxes[b - 1].start_byte < offset) {
      const PBox * around = &p->boxes[b - 1];
      // One that goes on from the line before has its end edge where its own direction puts it.
      const bool turned = !before && around->continues && around->rtl != rtl;
      back += !turned ? around->edge_end : around->clone ? around->edge_start : 0;
    }
    else if (after && after->past && p->boxes[b - 1].end_byte > offset) {
      back += edge_before_removed(p, line, b);
    }
    if (before && before->past) {
      on -= edge_before_removed(p, line, b);
    }
    if (p->boxes[b - 1].start_byte == offset && p->boxes[b - 1].end_byte > offset) {
      edges_in += p->boxes[b - 1].edge_start;
    }
  }
  if (after) {
    for (size_t b = box_at_byte(p, after->lo); b; b = p->boxes[b - 1].parent) {
      if (p->boxes[b - 1].start_byte == offset && !holds(p, b, box)) {
        back += p->boxes[b - 1].edge_start;
      }
    }
  }
  if (before) {
    for (size_t b = box_at_byte(p, before->lo); b; b = p->boxes[b - 1].parent) {
      if (p->boxes[b - 1].end_byte == offset && !holds(p, b, box) && !(before->past && edge_before_removed(p, line, b))) {
        on += p->boxes[b - 1].edge_end;
      }
    }
  }
  // Empty boxes are no text's: their edges lie before it or after it by the order of the two in the document.
  {
    const size_t split = empties_before(line, offset, place->boxes_before);
    size_t lo = before ? empties_before(line, before->hi, 0) : 0;
    size_t hi = after ? empties_before(line, after->lo, SIZE_MAX) : line->empty_count;

    lo = lo < split ? lo : split;
    hi = hi > split ? hi : split;
    preceding = line->empties[split].sum - line->empties[lo].sum;
    following = line->empties[hi].sum - line->empties[split].sum;
    // One that holds it has an edge on each side.
    for (size_t b = box; b && !p->boxes[b - 1].first; b = p->boxes[b - 1].parent) {
      const PBox * empty = &p->boxes[b - 1];
      const size_t e = empties_before(line, empty->start_byte, b - 1);

      if (e == line->empty_count || line->empties[e].box != b - 1) {
        continue;
      }
      if (e >= lo && e < split) {
        preceding -= (int64_t)empty->edge_start + empty->edge_end;
      }
      preceding += empty->edge_start;
      following += empty->edge_end;
    }
  }
  back += following;
  if (after && after->rtl == rtl) {
    x = rtl ? (int64_t)box_right(after) + back : (int64_t)box_left(after) - back;
  }
  else if (before && before->rtl == rtl) {
    on += edges_in + preceding;
    x = rtl ? (int64_t)box_left(before) - on : (int64_t)box_right(before) + on;
  }
  else if (!before) {
    edges_in += preceding;
    x = line_rtl ? to - edges_in : from + edges_in;
  }
  else {
    x = line_rtl ? from + back : to - back;
  }
  *out_rtl = rtl;
  return x > INT32_MAX ? INT32_MAX : x < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)x;
}

/** Whether an empty box at the place, which holds it or is before it, is with text past line @p line of @p p. */
static bool with_later_text(const LI_Paragraph * p, const LI_Line * line, const Place * place) {
  for (size_t b = place->boxes_before; p->any_goes_on && b && p->boxes[b - 1].start_byte >= place->offset; b--) {
    const PBox * box = &p->boxes[b - 1];

    if (box->goes_on) {
      return p->cp_byte[p->units[box->goes_on - 1].cp_start] >= line->end;
    }
  }
  return false;
}

/** The line @p place is on, l->line_count where that is one after them all, or SIZE_MAX where its text was cut off. */
static size_t line_of_place(const LI_Paragraph * p, const LI_Layout * l, const Place * place) {
  const size_t offset = place->offset;
  size_t li = 0;

  // The first line that reaches the offset (lines are in the order of the text).
  for (size_t hi = l->line_count; li < hi;) {
    size_t mid = li + (hi - li) / 2;

    if (l->lines[mid].end < offset) {
      li = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  if (li == l->line_count) {
    if (l->truncated) {
      return SIZE_MAX;
    }
    li--;
  }
  if (with_later_text(p, &l->lines[li], place)) {
    return li + 1 < l->line_count ? li + 1 : l->truncated ? SIZE_MAX : li;
  }
  if (offset && offset == l->lines[li].end
      && (opens_box(p, place) || sends_on(p, offset) || (li + 1 < l->line_count && follows_empty(p, place)))) {
    if (li + 1 < l->line_count) {
      li++;
    }
    else if (l->truncated) {
      return SIZE_MAX;
    }
    else if (text_end(p, &l->lines[li]) != l->lines[li].end) {
      return l->line_count;
    }
  }
  return li;
}

/** Make @p out of line @p line of a layout. */
static GLAYINLINE_Result anchor_line_of(AnchorLine * out, const LI_Paragraph * p, const LI_Layout * l,
    const LI_Line * line) {
  size_t lo = 0, hi = p->unit_count, end, first_empty, end_empty;

  // The empty boxes on the line: those beside its units.
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;

    if (p->cp_byte[p->units[mid].cp_end] <= line->start) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  for (end = lo; end < p->unit_count && p->cp_byte[p->units[end].cp_start] < line->end; end++) {}
  glayinline_lay_line_empties(p, lo, end, &first_empty, &end_empty);
  return anchor_line_make(out, p, l, line, first_empty, end_empty, 0, SIZE_MAX);
}

GLAYINLINE_Result glayinline_engine_layout_anchors(const LI_Paragraph * p, const LI_Layout * l,
    const GLAYINLINE_FlowAnchor * anchors, size_t count, void (*give)(void * ctx, size_t index, const LI_Anchor * anchor),
    void * ctx) {
  AnchorLine text = {0};
  size_t made = SIZE_MAX;   // the line `text` is
  GLAYINLINE_Result r = GLAYINLINE_OK;

  if (!valid(p, l) || (count && !anchors)) {
    return GLAYINLINE_ERR_INVALID;
  }
  for (size_t i = 0; i < count; i++) {
    if (!glayinline_lay_anchor_valid(p, &anchors[i])) {
      return GLAYINLINE_ERR_INVALID;
    }
  }
  for (size_t i = 0; i < count; i++) {
    const Place place = {anchors[i].offset, anchors[i].box, anchors[i].boxes_before};
    LI_Anchor anchor = {0, 0, false, true, {0, 0, 0, 0}, is_vertical(l)};
    const size_t li = line_of_place(p, l, &place);

    if (li == SIZE_MAX) {
      anchor.shown = false;
    }
    else if (li == l->line_count) {
      anchor.line = li;
      anchor.rtl = l->lines[li - 1].rtl;
    }
    else {
      const LI_Line * line = &l->lines[li];
      // Where the line's text runs, in the frame it reads toward larger values in.
      const GFNT_F26Dot6 from = is_flipped(l) ? l->height - (line->offset + line->extent) : line->offset;

      if (li != made) {
        anchor_line_free(p, &text);
        made = li;
        r = anchor_line_of(&text, p, l, line);
        if (r != GLAYINLINE_OK) {
          break;
        }
      }
      anchor.line = li;
      anchor.position = canon(l, place_on_line(p, &text, from, (int64_t)from + line->extent, line->rtl, &place, &anchor.rtl));
      anchor.box = line->box;
    }
    give(ctx, i, &anchor);
  }
  anchor_line_free(p, &text);
  return r;
}

/** The record of annotation @p index among @p count, merged ones by any of the siblings in it, or NULL. */
static const LI_LineAnnotation * ruby_record(const LI_LineAnnotation * records, size_t count, size_t index) {
  for (size_t i = 0; i < count; i++) {
    const LI_LineAnnotation * a = &records[i];

    if (a->kind != GLAYINLINE_ANNOTATION_RUBY) {
      continue;
    }
    if (a->annotation_index == index) {
      return a;
    }
    for (size_t k = 0; k < a->part_count; k++) {
      if (a->parts[k].annotation_index == index) {
        return a;
      }
    }
  }
  return NULL;
}

/**
 * The annotation of @p p with descriptor index @p index, and in @p part the sibling of a merged one it is, or NULL.
 */
static const PAnnotation * ruby_of(const LI_Paragraph * p, size_t index, const PMergePart ** part) {
  for (size_t i = 0; i < p->annotation_count; i++) {
    const PAnnotation * a = &p->annotations[i];

    if (a->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY) {
      continue;
    }
    for (size_t k = 0; k < a->part_count; k++) {
      if (a->parts[k].index == index) {
        *part = &a->parts[k];
        return a;
      }
    }
    if (!a->part_count && a->descriptor.index == index) {
      *part = NULL;
      return a;
    }
  }
  return NULL;
}

GLAYINLINE_Result glayinline_engine_layout_annotation_anchor(const LI_Paragraph * p, const LI_Layout * l,
    const size_t * path, size_t depth, size_t offset, size_t box, size_t boxes_before, LI_Anchor * out) {
  Place place = {offset, box, boxes_before};
  LI_Anchor anchor = {0, 0, false, false, {0, 0, 0, 0}, false};
  const LI_Paragraph * text = p;
  const PMergePart * part = NULL;
  const PAnnotation * a = NULL;
  const LI_LineAnnotation * found = NULL;
  size_t found_line = 0;
  AnchorLine line = {0};
  bool rtl, sends, done = false;
  GFNT_F26Dot6 from, x;
  LI_Line run_line = {0};
  GLAYINLINE_Result r;

  if (!valid(p, l) || !out || !path || !depth) {
    return GLAYINLINE_ERR_INVALID;
  }
  // The paragraph the annotation's text is.
  for (size_t d = 0; d < depth; d++) {
    for (size_t k = 0; k < text->hidden_ruby_count; k++) {
      if (text->hidden_ruby[k] == path[d]) {
        anchor.shown = false;
        *out = anchor;
        return GLAYINLINE_OK;
      }
    }
    a = ruby_of(text, path[d], &part);
    if (!a || !a->shaped) {
      return GLAYINLINE_ERR_INVALID;
    }
    text = a->shaped;
  }
  if (part) {
    // A sibling merged with others: its text and its boxes are a stretch of the joined ones.
    size_t b;

    if (offset > part->text_end - part->text_start || box > boxes_before || boxes_before > part->box_count) {
      return GLAYINLINE_ERR_INVALID;
    }
    place.offset = part->text_start + offset;
    place.boxes_before = part->box_first + boxes_before;
    place.box = 0;
    for (b = part->box_first; box && b < part->box_first + part->box_count; b++) {
      if (a->part_box && a->part_box[b] == box - 1) {
        place.box = b + 1;
      }
    }
    if (box && !place.box) {
      return GLAYINLINE_ERR_INVALID;
    }
  }
  if (!valid_place(text, &place)) {
    return GLAYINLINE_ERR_INVALID;
  }
  // The first piece of it that reaches the offset, or the next where the offset is sent on to it.
  sends = opens_box(text, &place) || sends_on(text, place.offset);
  for (size_t li = 0; !done && li < l->line_count; li++) {
    const LI_LineAnnotation * records = l->lines[li].annotations;
    size_t count = l->lines[li].annotation_count;
    const LI_LineAnnotation * record = NULL;

    for (size_t d = 0; d < depth; d++) {
      record = ruby_record(records, count, path[d]);
      if (!record) {
        break;
      }
      records = record->children;
      count = record->child_count;
    }
    if (!record) {
      continue;
    }
    if (found && sends && place.offset == found->text_hi && record->text_lo >= place.offset) {
      found = record;
      found_line = li;
      break;
    }
    if (found && place.offset == found->text_hi) {
      break;
    }
    found = record;
    found_line = li;
    done = place.offset < record->text_hi || (place.offset == record->text_hi && !sends);
  }
  if (!found) {
    anchor.shown = false;
    *out = anchor;
    return GLAYINLINE_OK;
  }
  run_line.runs = found->runs;
  run_line.run_count = found->run_count;
  {
    // The annotation's text is a line of its own: a column in a column, and between characters of a row.
    LI_Layout frame = *l;

    if (found->vertical && !is_vertical(l)) {
      frame.writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
    }
    r = anchor_line_make(&line, text, &frame, &run_line, 0, text->empty_count,
        part && part->text_start > found->text_lo ? part->text_start : found->text_lo,
        part && part->text_end < found->text_hi ? part->text_end : found->text_hi);
    if (r != GLAYINLINE_OK) {
      anchor_line_free(text, &line);
      return r;
    }
    from = is_flipped(&frame) ? frame.height - (found->along + found->extent) : found->along;
    x = place_on_line(text, &line, from, (int64_t)from + found->extent, found->rtl, &place, &rtl);
    // Under ruby-align: space-around the two ends of the text are the two ends of its column.
    if (place.offset == 0 && text->length) {
      x += found->rtl ? (is_flipped(&frame) ? found->lead : found->trail)
                      : -(is_flipped(&frame) ? found->trail : found->lead);
    }
    else if (text->length && place.offset == text->cp_byte[text->length]) {
      x += found->rtl ? -(is_flipped(&frame) ? found->trail : found->lead)
                      : (is_flipped(&frame) ? found->lead : found->trail);
    }
    anchor.position = canon(&frame, x);
  }
  anchor_line_free(text, &line);
  anchor.line = found_line;
  anchor.rtl = rtl;
  anchor.shown = true;
  anchor.box = found->box;
  anchor.vertical = found->vertical;
  *out = anchor;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_engine_layout_caret(const LI_Paragraph * p, const LI_Layout * l,
    size_t offset, GLAYINLINE_Affinity affinity, LI_Caret * out) {
  size_t li = (size_t)-1;
  Box * boxes = NULL;
  size_t n = 0;
  LI_Caret caret;
  GLAYINLINE_Result r;
  size_t total;

  if (!valid(p, l) || !out || (unsigned)affinity > GLAYINLINE_AFFINITY_UPSTREAM) {
    return GLAYINLINE_ERR_INVALID;
  }
  total = p->cp_byte[p->length];
  if (offset > total) {
    offset = total;
  }
  if (affinity == GLAYINLINE_AFFINITY_UPSTREAM) {
    for (size_t i = 0; i < l->line_count; i++) {
      if (l->lines[i].start < offset && offset <= text_end(p, &l->lines[i])) {
        li = i;
        break;
      }
    }
  }
  if (li == (size_t)-1) {
    for (size_t i = 0; i < l->line_count; i++) {
      if (l->lines[i].start <= offset && offset < l->lines[i].end) {
        li = i;
        break;
      }
    }
  }
  if (li == (size_t)-1) {
    li = l->line_count - 1;   // the end of the text
  }
  r = line_boxes(p, l, &l->lines[li], &boxes, &n);
  if (r != GLAYINLINE_OK) {
    return r;
  }
  caret.line = li;
  caret.horizontal = is_vertical(l);
  {
    GFNT_F26Dot6 along;   // in the boxes' frame

    along = is_flipped(l) ? l->height - l->lines[li].offset - l->lines[li].extent
                          : l->lines[li].offset;
    caret.length = caret.horizontal ? l->lines[li].box.width : l->lines[li].box.height;
    caret.x = l->lines[li].box.x;
    caret.y = l->lines[li].box.y;
    {
    const Box * after = NULL, * before = NULL;

    for (size_t i = 0; i < n; i++) {
      if (!after && boxes[i].lo <= offset && offset < boxes[i].hi) {
        after = &boxes[i];
      }
      if (!before && boxes[i].hi == offset) {
        before = &boxes[i];
      }
    }
    if (affinity == GLAYINLINE_AFFINITY_UPSTREAM && before) {
      along = before->rtl ? before->x0 : before->x1;
    }
    else if (after) {
      along = after->rtl ? after->x1 : after->x0;
    }
    else if (before) {
      along = before->rtl ? before->x0 : before->x1;
    }
    along = canon(l, along);
    if (caret.horizontal) {
      caret.y = along;
    }
    else {
      caret.x = along;
    }
    }
  }
  p->allocator->free_fn(p->allocator->ctx, boxes);
  *out = caret;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_engine_layout_box_rects(const LI_Paragraph * p,
    const LI_Layout * l, size_t start, size_t end, bool stretch, GFNT_F26Dot6 over, GFNT_F26Dot6 under,
    LI_Rect * out, size_t capacity, size_t * count) {
  size_t total = 0;

  if (!valid(p, l) || !count) {
    return GLAYINLINE_ERR_INVALID;
  }
  for (size_t li = 0; end > start && li < l->line_count; li++) {
    const LI_Line * line = &l->lines[li];
    Box * boxes = NULL;
    size_t n = 0;
    bool open = false;
    GFNT_F26Dot6 base_ascent, base_descent;
    LI_Rect cur = {0, 0, 0, 0};   // x and width: the span along the line, in the boxes' frame
    GLAYINLINE_Result r;

    if (line->end <= start || line->start >= end) {
      continue;
    }
    /* The text's own metrics: annotation tracks are painted apart, and are not of the selection. */
    base_ascent = line->text_ascent;
    base_descent = line->text_descent;
    r = line_boxes(p, l, line, &boxes, &n);
    if (r != GLAYINLINE_OK) {
      return r;
    }
    for (size_t i = 0; i <= n; i++) {
      bool in = i < n && boxes[i].lo < end && boxes[i].hi > start;

      // A box that touches the open span on either side joins it (one whose pen went back touches it on
      // the left).
      if (in && open && (box_left(&boxes[i]) == cur.x + cur.width || box_right(&boxes[i]) == cur.x)) {
        const GFNT_F26Dot6 left = box_left(&boxes[i]) < cur.x ? box_left(&boxes[i]) : cur.x;
        const GFNT_F26Dot6 right = box_right(&boxes[i]) > cur.x + cur.width
            ? box_right(&boxes[i]) : cur.x + cur.width;
        cur.x = left;
        cur.width = right - left;   // along the line, in the boxes' frame for now
        continue;
      }
      if (open) {
        LI_Rect rect = cur;

        if (is_vertical(l)) {
          const GFNT_F26Dot6 cross_extent = base_ascent + base_descent;
          /* The text's own extents on either side of the axis, its descent to the left (sideways-lr too: its lines
           * are laid out with the descent on the right and turned half a turn). */
          rect.x = line->baseline - base_descent;
          rect.y = is_flipped(l) ? l->height - (cur.x + cur.width) : cur.x;
          rect.width = cross_extent;
          rect.height = cur.width;
          if (stretch) {
            /* The line's over side is the right of a column, the left for sideways-lr. */
            const GFNT_F26Dot6 left = is_flipped(l) ? over : under;
            const GFNT_F26Dot6 right = is_flipped(l) ? under : over;

            rect.x = line->box.x + left;
            rect.width = line->box.width - left - right;
            if (rect.width < 0) rect.width = 0;
          }
        }
        else {
          rect.y = line->baseline - base_ascent;
          rect.height = base_ascent + base_descent;
          if (stretch) {
            rect.y = line->box.y + over;
            rect.height = line->box.height - over - under;
            if (rect.height < 0) rect.height = 0;
          }
        }
        if (out && total < capacity) {
          out[total] = rect;
        }
        total++;
        open = false;
      }
      if (in) {
        cur.x = box_left(&boxes[i]);
        cur.width = box_right(&boxes[i]) - box_left(&boxes[i]);
        open = true;
      }
    }
    p->allocator->free_fn(p->allocator->ctx, boxes);
  }
  *count = total;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_engine_layout_range_rects(const LI_Paragraph * p,
    const LI_Layout * l, size_t start, size_t end, LI_Rect * out,
    size_t capacity, size_t * count) {
  return glayinline_engine_layout_box_rects(p, l, start, end, false, 0, 0, out, capacity, count);
}
