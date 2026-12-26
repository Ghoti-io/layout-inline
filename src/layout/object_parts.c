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
 * Inline objects' advances and the edges of inline boxes along the line, which the grid of the text does not hold.
 */

#include <string.h>
#include "layout_internal.h"

/*
 * What the grid leaves out of the advances of glyphs and inline objects, and of boxes' edges.
 *
 * The engine's coordinates are whole steps. An object's advance is the caller's, and a glyph's is one of its font's units at
 * its size, which are whole steps for the font and the size the grid was made for. Rounded one by one, a line of n of them
 * would be up to n halves of a step off. So a unit's width is its nearest step, and:
 *
 * - The widths of the units from a line's start to any place in it add up to the nearest step of their exact sum: where
 *   the parts left out have added up to one, the unit at hand takes it (glayinline_lay_unit_steps()).
 * - Where a sum is held to a room, what both leave out decides (glayinline_lay_over()).
 * - The parts themselves go back in when the layout is given to the caller (glayinline_lay_along_exact()).
 *
 * An edge of an inline box is its nearest step wherever it is, on each line and fragment that repeats it too, so n of them are up
 * to n halves of a step off, and a unit after them takes none of that: it is only counted (glayinline_lay_line_rest()), held to
 * the room and put back in.
 *
 * Line-padding is on the grid, and so is what the layout puts between units (autospace, trims, the room of ruby); a tab ends at
 * a stop, which is on it too, and goes there from the exact place of what is before it.
 */

bool glayinline_lay_index_objects(LI_Paragraph * p) {
  bool any = p->edge_parts != NULL, besides = any;   /* any: something is left out; besides: more than units' parts tell */

  for (size_t j = 0; j < p->unit_count; j++) {
    const Unit * u = &p->units[j];
    const bool here = u->object || u->rare->edge_before || u->rare->edge_after || u->rare->line_lead != u->rare->line_pad || u->rare->line_trail != u->rare->line_pad;
    any = any || here || u->part;
    besides = besides || here || glayinline_lay_tab_stop(p, u) > 0;
  }
  if (!any) return true;
  p->part_sums = p->allocator->calloc_fn(p->allocator->ctx, p->unit_count + 1, sizeof *p->part_sums);
  if (!p->part_sums) return false;
  for (size_t j = 0; j < p->unit_count; j++) {
    const Unit * u = &p->units[j];
    p->part_sums[j + 1] = p->part_sums[j] + (besides && glayinline_lay_tab_stop(p, u) > 0 ? 0 : u->part);
  }
  if (!besides) return true;
  p->objects = p->allocator->calloc_fn(p->allocator->ctx, p->unit_count + 1, sizeof *p->objects);
  if (!p->objects) return false;
  for (size_t j = 0; j < p->unit_count; j++) {
    const Unit * u = &p->units[j];
    ObjectSum sum = p->objects[j];

    const EdgeParts edges = p->edge_parts ? p->edge_parts[j] : (EdgeParts){0};

    sum.objects += u->object || u->rare->edge_before || u->rare->edge_after || edges.before || edges.after;
    sum.edges += edges.before;
    if (glayinline_lay_tab_stop(p, u) > 0) {
      sum.tab = j + 1;
      sum.tab_edges = sum.edges;
    }
    sum.edges += edges.after;
    p->objects[j + 1] = sum;
  }
  return true;
}

int64_t glayinline_lay_line_rest(const LI_Paragraph * p, size_t start, size_t end) {
  if (!p->part_sums || end <= start) return 0;
  const int64_t part = glayinline_lay_line_part(p, start, end);
  const int64_t rest = part - glayinline_lay_part_steps(part) * LI_PART_ONE;

  if (!p->edge_parts) return rest;
  const ObjectSum * sum = &p->objects[end];
  if (sum->tab > start) return rest + sum->edges - sum->tab_edges;
  return rest + sum->edges - p->objects[start].edges + p->edge_parts[start].lead;
}

int64_t glayinline_lay_whole_rest(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end) {
  int64_t rest = glayinline_lay_line_rest(p, start, hang_from);

  if (!p->edge_parts) return rest;
  if (hang_from > start) rest += p->edge_parts[hang_from - 1].trail;
  if (end <= hang_from) return rest;
  int64_t hung;
  glayinline_lay_hung_edges(p, start, hang_from, end, &hung);
  return rest + hung;
}

int64_t glayinline_lay_tab_rest(const LI_Paragraph * p, size_t start, size_t j) {
  int64_t rest = glayinline_lay_line_rest(p, start, j);

  if (p->edge_parts) rest += p->edge_parts[j].before + (j == start ? p->edge_parts[j].lead : 0);
  return rest;
}

int64_t glayinline_lay_tab_eff_width(const LI_Paragraph * p, size_t start, size_t j, int64_t pos, int64_t origin) {
  /* It goes to its stop from where what is before it ends, to the nearest step. */
  if (glayinline_lay_tab_stop(p, &p->units[j]) <= 0) {
    return glayinline_lay_tab_width_at(p, j, pos, origin) + glayinline_lay_unit_steps(p, start, j);
  }
  const int64_t by = p->part_sums ? glayinline_lay_part_steps(glayinline_lay_tab_rest(p, start, j)) : 0;
  return glayinline_lay_tab_width_at(p, j, pos + by, origin) - by;
}

LI_Part glayinline_lay_spread_parts(PGlyph * glyphs, size_t count) {
  int64_t part = 0, taken = 0;

  for (size_t g = 0; g < count; g++) {
    part += glyphs[g].part;
    const int64_t steps = glayinline_lay_part_steps(part) - taken;
    glyphs[g].advance += (GFNT_F26Dot6)steps;
    glyphs[g].part = (LI_Part)(glyphs[g].part - steps * LI_PART_ONE);
    taken += steps;
  }
  return (LI_Part)(part - taken * LI_PART_ONE);
}

/** glayinline_lay_objects_over() for a line that may be too long by @p tolerance. */
static int64_t over_by(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, LI_Part width_part, int64_t with,
    int64_t tolerance) {
  if (end <= start && !with) return 0;
  const int64_t rest = (end > start ? glayinline_lay_whole_rest(p, start, hang_from, end) : 0) + with;
  if (!rest && !tolerance && (!p->objects || p->objects[end].objects == p->objects[start].objects)) return 0;
  return glayinline_lay_past_steps(rest, width_part, tolerance);
}

int64_t glayinline_lay_objects_over(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, LI_Part width_part,
    int64_t with) {
  return over_by(p, start, hang_from, end, width_part, with, p->options.fit_tolerance);
}

int64_t glayinline_lay_filled_over(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, LI_Part width_part) {
  return p->part_sums ? over_by(p, start, hang_from, end, width_part, 0, 0) : 0;
}

/* --------------------------------------------------------------------------------- the layout given to the caller */

/* The lengths below are in steps. */

static double steps_of(int64_t part) {
  return glayinline_lay_f64(part) / glayinline_lay_f64(LI_PART_ONE);
}

/** Where a line's content begins in its room, as align_line() has it: the group's padding, then the alignment. */
typedef struct {
  double left, pad;  ///< The group's padding before the content, and all of it.
  double off;
} Aligned;

static Aligned aligned(const LI_Paragraph * p, const LI_Line * line, double available, double natural, double extent,
    bool on_grid) {
  const double remaining = available - natural;
  Aligned a = {0, 0, 0};

  if (p->options.text_group_align != GLAYINLINE_TEXT_GROUP_ALIGN_NONE && remaining > 0) {
    a.pad = p->options.text_group_space < remaining ? p->options.text_group_space : remaining;
    switch (p->options.text_group_align) {
      case GLAYINLINE_TEXT_GROUP_ALIGN_START: a.left = line->rtl ? a.pad : 0; break;
      case GLAYINLINE_TEXT_GROUP_ALIGN_END: a.left = line->rtl ? 0 : a.pad; break;
      case GLAYINLINE_TEXT_GROUP_ALIGN_RIGHT: a.left = a.pad; break;
      case GLAYINLINE_TEXT_GROUP_ALIGN_CENTER: a.left = a.pad / 2; break;
      default: break;
    }
    if (on_grid) a.left = glayinline_lay_f64(glayinline_lay_i64(a.left));
  }
  const double slack = available - a.pad - extent;
  a.off = slack < 0 ? (line->rtl ? slack : 0) : slack * line->align_halves / 2;
  if (on_grid && slack > 0) a.off = glayinline_lay_f64(glayinline_lay_i64(a.off));
  return a;
}

/** A line's runs in the order of their coordinates, given and made. */
typedef struct {
  const LI_LineRun * grid;
  const GLAYINLINE_LineRun * exact;
  size_t count;
  bool turned;      ///< The runs are in the order of the line, whose coordinates fall.
  double scale;
  double all;       ///< What a line of no run moves by.
} Moved;

/**
 * How far what the grid has at @p at has moved: at the run that begins there when @p before, else at the one that ends
 * there; inside a run, by its part of the way through it.
 */
static double moved_at(const Moved * m, double at, bool before) {
  size_t lo = 0, hi = m->count, k;

  if (!m->count) return m->all;
  while (lo < hi) {   /* past the runs that end before the place, or at it unless they begin there and that is asked */
    const size_t mid = lo + (hi - lo) / 2;
    const LI_LineRun * run = &m->grid[m->turned ? m->count - 1 - mid : mid];

    if ((double)run->pos + run->advance <= at && !(before && run->pos >= at)) lo = mid + 1;
    else hi = mid;
  }
  k = lo;
  if (k == m->count) k--;
  else if (k) {
    const LI_LineRun * run = &m->grid[m->turned ? m->count - 1 - k : k];
    if (before ? at < (double)run->pos - run->edge_before : at <= run->pos) k--;
  }
  const size_t at_run = m->turned ? m->count - 1 - k : k;
  const LI_LineRun * run = &m->grid[at_run];
  const double low = m->exact[at_run].pos * m->scale - run->pos;
  const double high = (m->exact[at_run].pos + m->exact[at_run].advance) * m->scale - run->pos - run->advance;
  if (at <= run->pos || run->advance <= 0) return at <= run->pos ? low : high;
  return at >= (double)run->pos + run->advance ? high : low + (high - low) * (at - run->pos) / run->advance;
}

/** How far an end of a box's piece has moved: with the end of the run it is told from, and by what the edges between leave out. */
static double piece_end_moved(const Moved * m, const LI_PieceEnd * end) {
  const double part = m->turned ? -steps_of(end->part) : steps_of(end->part);

  if (end->run >= m->count) return m->all + part;
  const LI_LineRun * run = &m->grid[end->run];
  const GLAYINLINE_LineRun * r = &m->exact[end->run];
  return part + (end->after != m->turned ? (r->pos + r->advance) * m->scale - run->pos - run->advance
                                         : r->pos * m->scale - run->pos);
}

static void line_exact(const LI_Paragraph * p, const LI_Line * s, GLAYINLINE_Line * l, double width_part, bool vertical,
    double scale) {
  const bool turned = p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR;
  const int64_t available = (int64_t)s->natural + s->remaining;
  double held = 0, extent = 0, spread = 0, share = 0, fill = 0;
  size_t expansions = 0, leaders = 0;

  for (size_t i = 0; i < s->run_count; i++) {
    const LI_LineRun * run = &s->runs[i];

    held += steps_of(run->before_part + run->after_part);   /* a box's edge does not hang with what it holds */
    if (!run->hanging) {
      held += steps_of(run->part);
      extent += (double)run->advance;
      leaders += run->leader_width > 0;
      for (size_t g = 0; s->justified && g < run->glyph_count; g++) {
        expansions += (run->glyphs[g].marks & LI_GLYPH_EXPANDS_BEFORE) != 0;
        expansions += (run->glyphs[g].marks & LI_GLYPH_EXPANDS_AFTER) != 0;
      }
    }
    extent += (double)run->edge_before + run->edge_after;
  }
  if (s->justified && s->share_count && expansions) {
    /* The shares are of the exact room, and equal. */
    share = ((double)s->share * s->share_count + s->share_rest + width_part - held) / s->share_count;
    if (share < 0) share = 0;
    spread = share * expansions - ((double)s->share * expansions
        + (expansions < (size_t)s->share_rest ? expansions : (size_t)s->share_rest));
  }
  else if (leaders && !s->unbounded && s->remaining == 0) {
    fill = (width_part - held) / leaders;
    spread = width_part - held;
  }
  extent += held + spread;
  if (extent < 0) extent = 0;
  if (!s->run_count) {
    held = steps_of(s->empty_part);
    extent = s->extent + held;
  }
  /* Leaders are in the natural width; what justification adds is not. */
  if (s->filled) extent = (double)available + width_part;   /* its last spaces take what room there is */
  const double natural = s->filled ? extent : s->natural + held + (leaders && !s->justified ? spread : 0);
  const Aligned was = aligned(p, s, (double)available, s->natural, s->extent, true);
  const Aligned is = aligned(p, s, available + width_part, natural, extent, false);
  const double band = steps_of(s->start_part), column = steps_of(s->column_part);
  const double box_low = band + is.left - was.left, box_more = width_part - (is.pad - was.pad);
  const double low = box_low + is.off - was.off;
  const double longer = extent - s->extent;
  /* sideways-lr is set in its band and then turned in it end for end. */
  const double ends = 2 * band + width_part + (s->rtl ? 1 : -1) * steps_of(s->indent_part);
  double d = low;
  size_t expanded = 0;

  /* Right to left, what follows the spaces that fill the line ends at its right edge. */
  if (s->filled && s->rtl) d += longer - held - spread;
  /* Nor do the spaces that hang at a line's left move the text after them. */
  for (size_t i = 0; i < s->run_count && s->runs[i].hanging; i++) d -= steps_of(s->runs[i].part);

  for (size_t i = 0; i < s->run_count; i++) {
    const LI_LineRun * run = &s->runs[i];
    GLAYINLINE_LineRun * r = (GLAYINLINE_LineRun *)&l->runs[i];
    d += steps_of(turned ? run->after_part : run->before_part);
    const double at = d;

    for (size_t g = 0; g < run->glyph_count; g++) {
      GLAYINLINE_PlacedGlyph * glyph = (GLAYINLINE_PlacedGlyph *)&r->glyphs[g];
      const uint8_t marks = run->glyphs[g].marks;
      const double pen = d;
      double before = 0, own = 0, after = 0;

      if (marks & LI_GLYPH_EXPANDS_BEFORE && s->share_count) {
        before = share - s->share - (expanded++ < (size_t)s->share_rest ? 1 : 0);
      }
      own = steps_of(run->glyphs[g].part);
      const double spacing = steps_of(run->glyphs[g].spacing_part);
      if (marks & LI_GLYPH_EXPANDS_AFTER && s->share_count) {
        after = share - s->share - (expanded++ < (size_t)s->share_rest ? 1 : 0);
      }
      if (run->leader_width > 0 && !run->hanging) after += fill;
      d += before + own + after;
      const double pen_by = ((turned ? ends - pen : pen) + column) / scale;
      /* (Most glyphs have nothing added beside them: what would be 0, or the quotient at hand again, is not divided out.) */
      const double by = before == 0 ? pen_by : ((turned ? ends - pen - before : pen + before) + column) / scale;
      const double wider = (before + own + after) / scale;
      if (vertical) {
        glyph->pen_y += pen_by;
        glyph->y += by;
      }
      else {
        glyph->pen_x += pen_by;
        glyph->x += by;
      }
      glyph->advance += wider;
      if (before == 0 && after == 0 && spacing == 0) glyph->natural_advance += wider;
      else {
        glyph->natural_advance += (own - spacing) / scale;
        glyph->space_before += before / scale;
        glyph->space_after += (after + spacing) / scale;
      }
    }
    r->pos += ((turned ? ends - d : at) + column) / scale;
    r->advance += (d - at) / scale;
    d += steps_of(turned ? run->before_part : run->after_part);
  }
  for (size_t i = 0; i < s->run_count; i++) {
    /* A leader's copies are on a grid from the line's end edge. */
    if (s->runs[i].leader_count) {
      const double edge = s->rtl ? low : low + longer;
      ((GLAYINLINE_LineRun *)l->runs)[i].leader_pos += ((turned ? ends - edge : edge) + column) / scale;
    }
  }
  l->offset += ((turned ? ends - low - longer : low) + column) / scale;
  l->extent += longer / scale;
  l->remaining = (available + width_part - natural) / scale;
  {
    const double box = ((turned ? ends - box_low - box_more : box_low) + column) / scale;

    if (vertical) {
      l->box.y += box;
      l->box.height += box_more / scale;
    }
    else {
      l->box.x += box;
      l->box.width += box_more / scale;
    }
  }
  const Moved m = {s->runs, l->runs, s->run_count, turned, scale, (turned ? ends - low : low) + column};
  if (s->ink.width || s->ink.height) {
    const double at = vertical ? s->ink.y : s->ink.x, size = vertical ? s->ink.height : s->ink.width;
    const double from = moved_at(&m, at, true), to = moved_at(&m, at + size, false);

    *(vertical ? &l->ink.y : &l->ink.x) += from / scale;
    *(vertical ? &l->ink.height : &l->ink.width) += (to - from) / scale;
  }
  for (size_t i = 0; i < s->box_count; i++) {
    const LI_BoxPiece * piece = &s->boxes[i];
    /* A turned piece's low end is where its place ends. */
    const double low_by = piece_end_moved(&m, &piece->low), high_by = piece_end_moved(&m, &piece->high);
    const double from = turned ? high_by : low_by, to = turned ? low_by : high_by;

    ((GLAYINLINE_BoxPiece *)l->boxes)[i].pos += from / scale;
    ((GLAYINLINE_BoxPiece *)l->boxes)[i].size += (to - from) / scale;
  }
  for (size_t i = 0; i < s->annotation_count; i++) {
    const LI_Rect * box = &s->annotations[i].box;
    const double center = vertical ? box->y + (double)box->height / 2 : box->x + (double)box->width / 2;

    glayinline_lay_shift_annotations((GLAYINLINE_LineAnnotation *)&l->annotations[i], 1,
        moved_at(&m, center, true) / scale, vertical);
  }
}

/** What a line leaves out of its extent, and whether something on it can: a part, an object or an edge of a box. */
static double line_held(const LI_Line * line, bool * object) {
  int64_t part = line->run_count ? 0 : line->empty_part;

  *object = *object || part;

  for (size_t i = 0; i < line->run_count; i++) {
    const LI_LineRun * run = &line->runs[i];

    *object = *object || run->placed || run->parted || run->edge_before || run->edge_after || run->before_part || run->after_part;
    part += run->before_part + run->after_part;
    if (!line->runs[i].hanging) part += line->runs[i].part;
  }
  return steps_of(part);
}

/** Whether a glyph on it has a part. */
static bool parted(const LI_Line * line) {
  for (size_t i = 0; i < line->run_count; i++) {
    if (line->runs[i].parted) return true;
  }
  return false;
}

/**
 * Whether the engine's shares of a justified line are not equal shares of its exact room: what does not divide goes to the first
 * of them, a step each. Every such line is spread anew, with an object or an edge on it or not, so that the same words stand alike.
 */
static bool spread_unevenly(const LI_Line * line) {
  return line->justified && line->share_count && (line->share_rest || line->width_part != 0);
}

void glayinline_lay_along_exact(const LI_Paragraph * p, const LI_Layout * engine, GLAYINLINE_Layout * out, double scale) {
  const bool vertical = engine->writing_mode != GLAYINLINE_WRITING_HORIZONTAL_TB;
  const bool unbounded = engine->line_count && engine->lines[0].unbounded;
  double room = steps_of(engine->width_part);
  bool ink = false, any = p->part_sums != NULL;

  for (size_t i = 0; !any && i < engine->line_count; i++) any = spread_unevenly(&engine->lines[i]) || parted(&engine->lines[i]);
  if (!any) return;   /* text alone, on the grid already */
  if (unbounded) {
    /* The room is the widest line's length. */
    double widest = 0;
    bool object = false;

    for (size_t i = 0; i < engine->line_count; i++) {
      const double extent = engine->lines[i].extent + line_held(&engine->lines[i], &object);
      if (extent > widest) widest = extent;
    }
    room = widest - (vertical ? engine->height : engine->width);
  }
  *(vertical ? &out->height : &out->width) += room / scale;
  out->ink = (GLAYINLINE_Rect){0, 0, 0, 0};
  for (size_t i = 0; i < engine->line_count; i++) {
    const LI_Line * line = &engine->lines[i];
    GLAYINLINE_Line * l = &out->lines[i];
    const double width_part = unbounded ? room : steps_of(line->width_part);
    bool object = false;

    line_held(line, &object);
    if (object || spread_unevenly(line) || (unbounded && room != 0)) line_exact(p, line, l, width_part, vertical, scale);
    if (l->ink.width <= 0 || l->ink.height <= 0) continue;
    if (!ink) {
      out->ink = l->ink;
      ink = true;
      continue;
    }
    const double right = out->ink.x + out->ink.width, bottom = out->ink.y + out->ink.height;
    const double x1 = l->ink.x + l->ink.width, y1 = l->ink.y + l->ink.height;
    if (l->ink.x < out->ink.x) out->ink.x = l->ink.x;
    if (l->ink.y < out->ink.y) out->ink.y = l->ink.y;
    out->ink.width = (x1 > right ? x1 : right) - out->ink.x;
    out->ink.height = (y1 > bottom ? y1 : bottom) - out->ink.y;
  }
}
