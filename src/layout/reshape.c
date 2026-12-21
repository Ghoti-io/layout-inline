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
 * Reshaping at a line break. The paragraph is shaped a whole item at a time, so a glyph at the edge of a line
 * has the form it had inside the word. Where the font says a cut there would change the shaping (the glyph's
 * ::GFNT_GLYPH_UNSAFE_TO_BREAK flag), the stretch of units around the cut that were shaped together is shaped
 * again as text of its own, and the line takes those glyphs: a letter that now ends or starts a word takes its
 * final or initial form, a kerning pair that the cut separates is not kerned.
 */

#include "engine.h"
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/unicode/utf.h>
#include <stdlib.h>
#include <string.h>
#include "layout_internal.h"

/** The most code points one window shapes: a longer chain of unsafe cuts is left as it was. */
#define RESHAPE_MAX 512

/**
 * Whether the units [s, e] of a line can be shaped again and put back. What they must be is plain text of one
 * run: nothing the line adds to a unit afterwards (a tab's stop, a space's hanging or collapse, an inline
 * object, a composition, ruby or `text-spacing-trim` room, a justification opportunity; the spaces that hang at a
 * line's end are spaces, so excluded with the rest) would survive being
 * replaced by new glyphs. White space that collapsing removed is no part of the text, and stands in the window's way
 * no more than it did in the paragraph's.
 */
static bool window_ok(const LI_Paragraph * p, size_t s, size_t e,
    const GFNT_F26Dot6 * spacing_trim, const GFNT_F26Dot6 * ruby_reclaim) {
  const PRun * pr = &p->runs[p->units[s].run];
  const bool may_justify = p->options.align == GLAYINLINE_ALIGN_JUSTIFY
      || p->options.align_last == GLAYINLINE_ALIGN_LAST_JUSTIFY;

  if (!pr->shape_id || pr->object || pr->combined || pr->orient == GLAYINLINE_ORIENT_RUN_UPRIGHT
      || !pr->script) {
    return false;
  }
  if (may_justify && (p->kcount || (p->any_justify & (1u << GLAYINLINE_JUSTIFY_INTER_CHARACTER)))) {
    return false;
  }
  bool any = false;
  for (size_t j = s; j <= e; j++) {
    const Unit * u = &p->units[j];

    if (u->collapsed_away && u->run == p->units[s].run && !u->ruby_added && !(j > s && u->edge_before)
        && !(j < e && u->edge_after)) {
      continue;
    }
    any = true;
    if (u->run != p->units[s].run || u->space || u->tab || u->object || u->hard || u->combined
        || u->g_hi <= u->g_lo || u->autospace_after || u->ruby_added || spacing_trim[j]
        || (j > s && u->edge_before) || (j < e && u->edge_after)
        || (may_justify && glayinline_lay_is_ideographic(p->cps[u->cp_start]))) {
      return false;
    }
    for (size_t g = u->g_lo; g < u->g_hi; g++) {
      if (ruby_reclaim[g]) {
        return false;
      }
    }
  }
  return any;
}

/** Whether @p glyphs are exactly the paragraph's own for the units [s, e]: then there is nothing to replace. */
static bool window_unchanged(const LI_Paragraph * p, size_t s, size_t e, const PGlyph * glyphs, size_t count) {
  const bool rtl = (p->runs[p->units[s].run].level & 1) != 0;
  const size_t lo = rtl ? p->units[e].g_lo : p->units[s].g_lo;
  const size_t hi = rtl ? p->units[s].g_hi : p->units[e].g_hi;

  if (hi - lo != count) {
    return false;
  }
  for (size_t g = 0; g < count; g++) {
    const PGlyph * a = &p->glyphs[lo + g], * b = &glyphs[g];

    if (a->glyph != b->glyph || a->cluster != b->cluster || a->advance != b->advance || a->dx != b->dx
        || a->dy != b->dy || a->spacing != b->spacing) {
      return false;
    }
  }
  return true;
}

/** Shape the units [s, e] as one string of their own and keep the glyphs in @p out; @p width is their advance. */
static GLAYINLINE_Result shape_window(const LI_Paragraph * p, size_t s, size_t e, ReshapeWindow * out,
    GFNT_F26Dot6 * width, bool * ok, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  const PRun * pr = &p->runs[p->units[s].run];
  const LI_TextStyle * style = &p->styles[pr->span];
  const size_t cp_lo = p->units[s].cp_start, cp_hi = p->units[e].cp_end;
  const bool rtl = (pr->level & 1) != 0;
  const GFNT_Face * face = pr->face;
  GFNT_ShapeOptions so;
  GFNT_FaceRuns fr;
  GFNT_Error font_error;
  GFNT_ShapeFeature * features;
  size_t feature_count = 0;
  GFNT_Result shaped;
  uint16_t upem = 0;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  PRun run;
  PGlyph * glyphs;
  int64_t sum = 0;

  *ok = false;
  *width = 0;
  if (cp_hi <= cp_lo || cp_hi - cp_lo > RESHAPE_MAX
      || gfnt_face_units_per_em(face, &upem, NULL) != GFNT_OK || !upem) {
    return GLAYINLINE_OK;
  }
  memset(&so, 0, sizeof so);
  glayinline_lay_shape_options(p, style, &so);
  so.script = pr->script;
  so.direction = rtl ? GFNT_DIRECTION_RTL : GFNT_DIRECTION_LTR;
  // One face, so its own location and none of the list's.
  so.face_variations = NULL;
  so.variation = glayinline_lay_face_variation(style, pr->face_index);
  {
    size_t own;
    const GFNT_ShapeFeature * list = glayinline_lay_face_feature_list(style, pr->face_index, &own);

    features = glayinline_lay_cut_features(allocator, list, own, p->span_cp[pr->span], cp_lo, cp_hi, &feature_count);
    if (own && !features) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the features");
    }
  }
  so.features = features;
  so.feature_count = feature_count;
  memset(&fr, 0, sizeof fr);
  gfnt_error_clear(&font_error);
  shaped = glayinline_lay_shape_collapsed(&face, 1, p->cps + cp_lo, p->collapsed ? p->collapsed + cp_lo : NULL,
      cp_hi - cp_lo, &so, style->font_variant_emoji, 0, allocator, &fr, &font_error);
  allocator->free_fn(allocator->ctx, features);
  if (shaped != GFNT_OK) {
    return glayinline_lay_error_font(error, shaped, &font_error, p->cp_byte[cp_lo],
        "could not shape the edge of a line again");
  }
  // A face that is the whole run's, shaped as one run: anything else is left as it was.
  if (fr.count != 1 || fr.runs[0].run.count == 0) {
    gfnt_face_runs_free(&fr);
    return GLAYINLINE_OK;
  }
  run = *pr;
  run.small_caps_scale = fr.runs[0].run.small_caps_scale;
  run.position_scale = fr.runs[0].run.position_scale;
  glyphs = allocator->calloc_fn(allocator->ctx, fr.runs[0].run.count, sizeof *glyphs);
  if (!glyphs) {
    gfnt_face_runs_free(&fr);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the glyphs");
  }
  {
    const GFNT_F16Dot16 scale = (GFNT_F16Dot16)(((int64_t)pr->size * 1024 + upem / 2) / upem);
    const size_t count = fr.runs[0].run.count;

    for (size_t g = 0; g < count && r == GLAYINLINE_OK; g++) {
      const GFNT_ShapedGlyph * sg = &fr.runs[0].run.glyphs[g];

      r = glayinline_lay_take_glyph(&glyphs[g], sg, &run, style, scale, false, allocator);
      glyphs[g].cluster = (uint32_t)p->cp_byte[cp_lo + (sg->cluster < cp_hi - cp_lo ? sg->cluster : 0)];
      glyphs[g].unit = p->unit_count;
    }
    // Letter-spacing, once to each cluster, on the glyph that ends it in reading order (as for the paragraph's own).
    for (size_t g = 0; g < count && r == GLAYINLINE_OK;) {
      size_t h = g + 1;

      while (h < count && glyphs[h].cluster == glyphs[g].cluster) {
        h++;
      }
      {
        const size_t cp = cp_lo + (fr.runs[0].run.glyphs[g].cluster < cp_hi - cp_lo
            ? fr.runs[0].run.glyphs[g].cluster : 0);
        PGlyph * last = &glyphs[rtl ? g : h - 1];
        const int64_t extra = p->collapsed && p->collapsed[cp] ? 0
            : glayinline_lay_letter_spacing_for(p->cps[cp], style->letter_spacing);
        const int64_t advance = (int64_t)last->advance + extra;

        if (advance < INT32_MIN || advance > INT32_MAX) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, last->glyph,
              "letter spacing overflows a glyph advance");
        }
        else {
          last->advance = (GFNT_F26Dot6)advance;
          last->spacing = (GFNT_F26Dot6)((int64_t)last->spacing + extra);
        }
      }
      g = h;
    }
    for (size_t g = 0; g < count; g++) {
      sum += glyphs[g].advance;
    }
    out->count = count;
  }
  gfnt_face_runs_free(&fr);
  if (r != GLAYINLINE_OK) {
    allocator->free_fn(allocator->ctx, glyphs);
    return r;
  }
  if (sum < INT32_MIN || sum > INT32_MAX) {
    allocator->free_fn(allocator->ctx, glyphs);
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a reshaped stretch is longer than the layout can hold");
  }
  if (window_unchanged(p, s, e, glyphs, out->count)) {
    // The cut changes nothing here after all (the flag only says it may): the paragraph's glyphs stand.
    allocator->free_fn(allocator->ctx, glyphs);
    return GLAYINLINE_OK;
  }
  out->first = s;
  out->last = e;
  out->glyphs = glyphs;
  *width = (GFNT_F26Dot6)sum;
  *ok = true;
  return GLAYINLINE_OK;
}

void glayinline_lay_reshape_free(const LI_Paragraph * p, LineReshape * reshape) {
  for (size_t i = 0; i < reshape->count; i++) {
    p->allocator->free_fn(p->allocator->ctx, reshape->w[i].glyphs);
  }
  memset(reshape, 0, sizeof *reshape);
}

GLAYINLINE_Result glayinline_lay_reshape_line(const LI_Paragraph * p, size_t ua, size_t ub,
    const GFNT_F26Dot6 * spacing_trim, const GFNT_F26Dot6 * ruby_reclaim, LineReshape * out,
    GLAYINLINE_Error * error) {
  size_t first[2], last[2];
  size_t n = 0;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  memset(out, 0, sizeof *out);
  if (ub <= ua) {
    return GLAYINLINE_OK;
  }
  // Where the line's first unit is cut from the one before it: the chain of units that follow it and were
  // shaped with it, up to a cut that is safe or the line's end.
  if (ua > 0 && p->units[ua].unsafe_before) {
    size_t e = ua;

    while (e + 1 < ub && p->units[e + 1].unsafe_before) {
      e++;
    }
    first[n] = ua;
    last[n++] = e;
  }
  // And its last, from the first unit of the next line (or the text a truncation dropped): the chain before it,
  // back to a safe cut or the line's start.
  if (ub < p->unit_count && p->units[ub].unsafe_before) {
    size_t s = ub - 1;

    while (s > ua && p->units[s].unsafe_before) {
      s--;
    }
    if (n && s <= last[0] + 1) {
      last[0] = ub - 1;      // the two meet: one stretch
    }
    else {
      first[n] = s;
      last[n++] = ub - 1;
    }
  }
  for (size_t i = 0; i < n && r == GLAYINLINE_OK; i++) {
    GFNT_F26Dot6 width = 0, was = 0;
    bool ok = false;

    if (!window_ok(p, first[i], last[i], spacing_trim, ruby_reclaim)) {
      continue;
    }
    r = shape_window(p, first[i], last[i], &out->w[out->count], &width, &ok, error);
    if (r != GLAYINLINE_OK || !ok) {
      continue;
    }
    for (size_t j = first[i]; j <= last[i]; j++) {
      was += p->units[j].width;
    }
    out->delta += width - was;
    out->count++;
  }
  if (r != GLAYINLINE_OK) {
    glayinline_lay_reshape_free(p, out);
  }
  return r;
}
