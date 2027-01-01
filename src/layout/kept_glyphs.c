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
 * One copy of a laid-out line's glyphs.
 *
 * A public layout has every glyph of the engine's layout, in the caller's units and put off the grid where the text's
 * exact places are. So once the public arrays are made, the engine's glyphs are let go, and a query has those of the runs
 * it reads back from the public ones, into memory of its own: a layout is not written when it is read. A run keeps how far the public places are from the grid (one shift across, one along), which is all
 * there is for most lines, and, where a glyph differs from that by whole steps (a justified or a parted line), the steps
 * for each of its glyphs. A run with a difference too large for that keeps its glyphs.
 */

#include "engine.h"
#include <ghoti.io/layout-inline/layout.h>
#include <string.h>

/** The values of a glyph that come back from the public one, in the order a ::LI_GlyphSteps has them. */
enum { PEN_X, PEN_Y, ORIGIN_X, ORIGIN_Y, ADVANCE, NATURAL, BEFORE, AFTER };

/** @p v on the grid: the nearest step, or false when there is none a ::GFNT_F26Dot6 holds. */
static bool nearest_step(double v, double scale, int64_t * out) {
  const double steps = v * scale;

  if (!(steps > -2147483000.0 && steps < 2147483000.0)) return false;
  *out = (int64_t)(steps < 0 ? steps - 0.5 : steps + 0.5);
  return true;
}

/** @p g's values on the grid, its places less the run's shift. */
static bool steps_of_glyph(const GLAYINLINE_PlacedGlyph * g, double dx, double dy, double scale, int64_t out[8]) {
  return nearest_step(g->pen_x - dx, scale, &out[PEN_X]) && nearest_step(g->pen_y - dy, scale, &out[PEN_Y])
      && nearest_step(g->x - dx, scale, &out[ORIGIN_X]) && nearest_step(g->y - dy, scale, &out[ORIGIN_Y])
      && nearest_step(g->advance, scale, &out[ADVANCE]) && nearest_step(g->natural_advance, scale, &out[NATURAL])
      && nearest_step(g->space_before, scale, &out[BEFORE]) && nearest_step(g->space_after, scale, &out[AFTER]);
}

static void values_of(const LI_PlacedGlyph * g, int64_t out[8]) {
  out[PEN_X] = g->pen_x;
  out[PEN_Y] = g->pen_y;
  out[ORIGIN_X] = g->x;
  out[ORIGIN_Y] = g->y;
  out[ADVANCE] = g->advance;
  out[NATURAL] = g->natural_advance;
  out[BEFORE] = g->space_before;
  out[AFTER] = g->space_after;
}

/** What is kept of a run instead of its glyphs. */
typedef struct {
  bool dropped;  ///< Its glyphs come back from the public ones.
  bool steps;    ///< Some differ from them by whole steps.
  double dx, dy; ///< How far the public places are from the grid.
} Plan;

/** What can be done with @p run, whose public glyphs are @p out's. @p steps, when not NULL, is filled in. */
static Plan plan_run(const LI_LineRun * run, const GLAYINLINE_LineRun * out, double scale, LI_GlyphSteps * steps) {
  Plan plan = {false, false, 0, 0};

  if (!run->glyph_count || !run->glyphs || out->glyph_count != run->glyph_count) return plan;
  plan.dx = out->glyphs[0].pen_x - (double)run->glyphs[0].pen_x / scale;
  plan.dy = out->glyphs[0].pen_y - (double)run->glyphs[0].pen_y / scale;
  for (size_t k = 0; k < run->glyph_count; k++) {
    const LI_PlacedGlyph * e = &run->glyphs[k];
    const GLAYINLINE_PlacedGlyph * g = &out->glyphs[k];
    int64_t was[8], back[8];

    if (e->glyph != g->glyph || e->cluster != g->cluster || e->synthetic != g->synthetic
        || !steps_of_glyph(g, plan.dx, plan.dy, scale, back)) {
      return plan;
    }
    values_of(e, was);
    for (int i = 0; i < 8; i++) {
      const int64_t by = was[i] - back[i];

      if (by < INT8_MIN || by > INT8_MAX) return plan;
      plan.steps = plan.steps || by != 0;
      if (steps) steps[k].by[i] = (int8_t)by;
    }
  }
  plan.dropped = true;
  return plan;
}

typedef struct {
  size_t glyphs; ///< Glyphs of line runs that stay.
  size_t steps;  ///< Glyphs, of any run, that need steps.
  double scale;
  const GLAYINLINE_Allocator * allocator;
  LI_PlacedGlyph * next_glyph;
  LI_GlyphSteps * next_steps;
} Drop;

/** Count what is kept of the runs, which have @p own glyph arrays when they are a line's. */
static void count_dropped(Drop * d, const LI_LineRun * runs, const GLAYINLINE_LineRun * out, size_t n, bool line) {
  for (size_t i = 0; i < n; i++) {
    const Plan plan = plan_run(&runs[i], &out[i], d->scale, NULL);

    if (line && !plan.dropped) d->glyphs += runs[i].glyph_count;
    if (plan.dropped && plan.steps) d->steps += runs[i].glyph_count;
  }
}

static void count_annotations(Drop * d, const LI_LineAnnotation * items, const GLAYINLINE_LineAnnotation * out, size_t n) {
  for (size_t i = 0; i < n; i++) {
    count_dropped(d, items[i].runs, out[i].runs, items[i].run_count, false);
    count_annotations(d, items[i].children, out[i].children, items[i].child_count);
  }
}

/** Note in @p run what brings its glyphs back, if they may go, and say whether they may. */
static bool drop_run(Drop * d, LI_LineRun * run, const GLAYINLINE_LineRun * out) {
  const Plan plan = plan_run(run, out, d->scale, NULL);

  run->kept = NULL;
  run->steps = NULL;
  if (!plan.dropped) return false;
  run->kept = out->glyphs;
  run->shift_x = plan.dx;
  run->shift_y = plan.dy;
  if (plan.steps) {
    plan_run(run, out, d->scale, d->next_steps);
    run->steps = d->next_steps;
    d->next_steps += run->glyph_count;
  }
  return true;
}

/* An annotation's runs each own their glyphs. */
static void drop_annotations(Drop * d, LI_LineAnnotation * items, const GLAYINLINE_LineAnnotation * out, size_t n) {
  for (size_t i = 0; i < n; i++) {
    LI_LineRun * runs = (LI_LineRun *)items[i].runs;

    for (size_t k = 0; k < items[i].run_count; k++) {
      if (drop_run(d, &runs[k], &out[i].runs[k])) {
        d->allocator->free_fn(d->allocator->ctx, (void *)runs[k].glyphs);
        runs[k].glyphs = NULL;
      }
    }
    drop_annotations(d, (LI_LineAnnotation *)items[i].children, out[i].children, items[i].child_count);
  }
}

bool glayinline_lay_drop_glyphs(LI_Layout * engine, const GLAYINLINE_Layout * out, double scale) {
  Drop d = {0, 0, scale, engine->allocator, NULL, NULL};
  size_t runs = 0, bytes;
  char * block;
  LI_LineRun * next;

  for (size_t i = 0; i < engine->line_count; i++) {
    const LI_Line * line = &engine->lines[i];

    runs += line->run_count;
    count_dropped(&d, line->runs, out->lines[i].runs, line->run_count, true);
    count_annotations(&d, line->annotations, out->lines[i].annotations, line->annotation_count);
  }
  /* The runs, the glyphs that stay and the steps, in that order and alignment. */
  bytes = runs * sizeof(LI_LineRun) + d.glyphs * sizeof(LI_PlacedGlyph) + d.steps * sizeof(LI_GlyphSteps);
  block = d.allocator->malloc_fn(d.allocator->ctx, bytes ? bytes : 1);
  if (!block) return false;
  next = (LI_LineRun *)block;
  d.next_glyph = (LI_PlacedGlyph *)(block + runs * sizeof(LI_LineRun));
  d.next_steps = (LI_GlyphSteps *)(block + runs * sizeof(LI_LineRun) + d.glyphs * sizeof(LI_PlacedGlyph));
  for (size_t i = 0; i < engine->line_count; i++) {
    LI_Line * line = &engine->lines[i];

    if (line->run_count) memcpy(next, line->runs, line->run_count * sizeof *next);
    for (size_t k = 0; k < line->run_count; k++) {
      LI_LineRun * run = &next[k];

      if (drop_run(&d, run, &out->lines[i].runs[k])) {
        run->glyphs = NULL;
      }
      else if (run->glyph_count && run->glyphs) {
        memcpy(d.next_glyph, run->glyphs, run->glyph_count * sizeof *d.next_glyph);
        run->glyphs = d.next_glyph;
        d.next_glyph += run->glyph_count;
      }
    }
    drop_annotations(&d, (LI_LineAnnotation *)line->annotations, out->lines[i].annotations, line->annotation_count);
    line->runs = line->run_count ? next : NULL;
    next += line->run_count;
  }
  d.allocator->free_fn(d.allocator->ctx, engine->storage_);
  engine->storage_ = block;
  engine->glyph_scale = scale;
  return true;
}

/* ------------------------------------------------------------------------------------ getting them back */

bool glayinline_lay_run_glyphs(const LI_Layout * engine, const LI_LineRun * run, LI_GlyphBuffer * buffer,
    const LI_PlacedGlyph ** glyphs) {
  *glyphs = run->glyphs;
  if (!run->kept) return true;
  if (run->glyph_count > buffer->capacity) {
    const GLAYINLINE_Allocator * a = engine->allocator;
    const size_t capacity = run->glyph_count > buffer->capacity * 2 ? run->glyph_count : buffer->capacity * 2;

    a->free_fn(a->ctx, buffer->glyphs);
    buffer->capacity = 0;
    buffer->glyphs = a->malloc_fn(a->ctx, capacity * sizeof *buffer->glyphs);
    if (!buffer->glyphs) return false;
    buffer->capacity = capacity;
  }
  for (size_t k = 0; k < run->glyph_count; k++) {
    const GLAYINLINE_PlacedGlyph * g = &run->kept[k];
    LI_PlacedGlyph * e = &buffer->glyphs[k];
    int64_t v[8] = {0};

    /* (What was dropped is known to be in range.) */
    (void)steps_of_glyph(g, run->shift_x, run->shift_y, engine->glyph_scale, v);
    for (int f = 0; run->steps && f < 8; f++) v[f] += run->steps[k].by[f];
    memset(e, 0, sizeof *e);
    e->glyph = g->glyph;
    e->cluster = g->cluster;
    e->synthetic = g->synthetic;
    e->pen_x = (GFNT_F26Dot6)v[PEN_X];
    e->pen_y = (GFNT_F26Dot6)v[PEN_Y];
    e->x = (GFNT_F26Dot6)v[ORIGIN_X];
    e->y = (GFNT_F26Dot6)v[ORIGIN_Y];
    e->advance = (GFNT_F26Dot6)v[ADVANCE];
    e->natural_advance = (GFNT_F26Dot6)v[NATURAL];
    e->space_before = (GFNT_F26Dot6)v[BEFORE];
    e->space_after = (GFNT_F26Dot6)v[AFTER];
  }
  *glyphs = buffer->glyphs;
  return true;
}

void glayinline_lay_glyph_buffer_free(const LI_Layout * engine, LI_GlyphBuffer * buffer) {
  engine->allocator->free_fn(engine->allocator->ctx, buffer->glyphs);
  buffer->glyphs = NULL;
  buffer->capacity = 0;
}
