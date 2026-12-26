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
 * Whether the units [s, e] of a line can be shaped again and put back. What they must be is plain text that was shaped
 * together, of one run or of several (the text of two inline boxes): nothing the line adds to a unit afterwards (a tab's stop, a space's hanging or collapse, an inline
 * object, a composition, ruby or `text-spacing-trim` room, a justification opportunity; the spaces that hang at a
 * line's end are spaces, so excluded with the rest) would survive being
 * replaced by new glyphs. White space that collapsing removed is no part of the text, and stands in the window's way
 * no more than it did in the paragraph's. With no @p spacing_trim and @p ruby_reclaim they are on no line yet, and only
 * what holds on every line is asked: a space among them is shaped with them as it was.
 */
static bool window_ok(const LI_Paragraph * p, size_t s, size_t e,
    const GFNT_F26Dot6 * spacing_trim, const GFNT_F26Dot6 * ruby_reclaim) {
  const PRun * pr = &p->runs[p->units[s].run];
  const bool may_justify = spacing_trim && (p->options.align == GLAYINLINE_ALIGN_JUSTIFY
      || p->options.align_last == GLAYINLINE_ALIGN_LAST_JUSTIFY);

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

    const PRun * own = &p->runs[u->run];

    if (own->shape_id != pr->shape_id) {
      return false;
    }
    if (u->collapsed_away && !u->rare->ruby_added && !(j > s && u->rare->edge_before)
        && !(j < e && u->rare->edge_after)) {
      continue;
    }
    any = true;
    if ((u->space && (spacing_trim || u->replaced)) || u->tab || u->object || u->hard || u->combined
        || u->g_hi <= u->g_lo || u->autospace_after || u->rare->ruby_added || (spacing_trim && spacing_trim[j])
        || (j > s && u->rare->edge_before) || (j < e && u->rare->edge_after)
        || (may_justify && glayinline_lay_is_ideographic(p->cps[u->cp_start]))) {
      return false;
    }
    for (size_t g = u->g_lo; ruby_reclaim && g < u->g_hi; g++) {
      if (ruby_reclaim[g]) {
        return false;
      }
    }
  }
  return any;
}

/** Whether two lengths are one, whichever steps they are rounded to. */
static bool same_length(GFNT_F26Dot6 a, LI_Part a_part, GFNT_F26Dot6 b, LI_Part b_part) {
  return ((int64_t)a - b) * LI_PART_ONE == (int64_t)b_part - a_part;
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

    if (a->glyph != b->glyph || a->cluster != b->cluster || !same_length(a->advance, a->part, b->advance, b->part) || a->dx != b->dx
        || a->dy != b->dy || !same_length(a->spacing, a->spacing_part, b->spacing, b->spacing_part)) {
      return false;
    }
  }
  return true;
}

/** The unit of [s, e] that holds code point @p cp. */
static size_t unit_at(const LI_Paragraph * p, size_t s, size_t e, size_t cp) {
  while (s < e) {
    const size_t mid = s + (e - s) / 2;

    if (p->units[mid].cp_end <= cp) {
      s = mid + 1;
    }
    else {
      e = mid;
    }
  }
  return s;
}

/**
 * Add the @p count @p glyphs that the units [s, e] are now to @p out, a window for each run the units are of: a run is drawn in
 * its own style. @p of is the unit each glyph is of. @p ok is false, and nothing is added, where a run has no glyph of its own
 * (a ligature over the edge of two inline boxes) or its glyphs do not stand together: the paragraph's glyphs stand then.
 */
static GLAYINLINE_Result add_windows(const LI_Paragraph * p, size_t s, size_t e, const PGlyph * glyphs, const size_t * of,
    size_t count, LineReshape * out, bool * ok, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  const bool rtl = (p->runs[p->units[s].run].level & 1) != 0;
  const size_t before = out->count;
  size_t taken = 0;   // glyphs given to a run, in the text's order

  *ok = false;
  for (size_t first = s; first <= e;) {
    const size_t run = p->units[first].run;
    size_t last = first, n = 0, lo;
    ReshapeWindow * w;

    while (last < e && p->units[last + 1].run == run) {
      last++;
    }
    while (taken + n < count) {
      const size_t unit = of[rtl ? count - 1 - taken - n : taken + n];

      if (unit < first || unit > last) {
        break;
      }
      n++;
    }
    if (!n) {
      break;
    }
    if (out->count == out->capacity) {
      const size_t cap = out->capacity ? out->capacity * 2 : 2;
      ReshapeWindow * bigger = allocator->realloc_fn(allocator->ctx, out->w, cap * sizeof *bigger);

      if (!bigger) {
        return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for a reshaped stretch");
      }
      out->w = bigger;
      out->capacity = cap;
    }
    w = &out->w[out->count];
    w->first = first;
    w->last = last;
    w->count = n;
    if (!(w->glyphs = allocator->calloc_fn(allocator->ctx, n, sizeof *w->glyphs))) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the glyphs");
    }
    lo = rtl ? count - taken - n : taken;
    memcpy(w->glyphs, glyphs + lo, n * sizeof *glyphs);
    out->count++;
    taken += n;
    first = last + 1;
    *ok = first > e && taken == count;
  }
  while (!*ok && out->count > before) {
    allocator->free_fn(allocator->ctx, out->w[--out->count].glyphs);
  }
  return GLAYINLINE_OK;
}

/** Glyphs of a stretch of units, and the unit each is of. */
typedef struct {
  PGlyph * glyphs;   // NULL where the stretch could not be shaped as one run: its glyphs stand
  size_t * of;
  size_t count;
} Stretch;

static void stretch_free(const LI_Paragraph * p, Stretch * stretch) {
  p->allocator->free_fn(p->allocator->ctx, stretch->of);
  p->allocator->free_fn(p->allocator->ctx, stretch->glyphs);
  memset(stretch, 0, sizeof *stretch);
}

/** Shape the units [s, e] as one string of their own. */
static GLAYINLINE_Result shape_stretch(const LI_Paragraph * p, size_t s, size_t e, Stretch * out, GLAYINLINE_Error * error) {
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
  PGlyph * glyphs;
  size_t * of;
  size_t made;

  memset(out, 0, sizeof *out);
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
  /* A letter at the line's end keeps the form the next line's first gives it, and the other way round. */
  glayinline_lay_shape_beside(p->cps, p->collapsed, p->apart, p->length, cp_lo, cp_hi, &so);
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
  made = fr.runs[0].run.count;
  glyphs = allocator->calloc_fn(allocator->ctx, made, sizeof *glyphs);
  of = allocator->calloc_fn(allocator->ctx, made, sizeof *of);
  if (!glyphs || !of) {
    allocator->free_fn(allocator->ctx, of);
    allocator->free_fn(allocator->ctx, glyphs);
    gfnt_face_runs_free(&fr);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for the glyphs");
  }
  {
    const GFNT_F16Dot16 scale = (GFNT_F16Dot16)(((int64_t)pr->size * 1024 + upem / 2) / upem);
    const size_t count = made;

    for (size_t g = 0; g < count && r == GLAYINLINE_OK; g++) {
      const GFNT_ShapedGlyph * sg = &fr.runs[0].run.glyphs[g];
      const size_t cp = cp_lo + (sg->cluster < cp_hi - cp_lo ? sg->cluster : 0);
      PRun run;

      of[g] = unit_at(p, s, e, cp);
      run = p->runs[p->units[of[g]].run];
      run.small_caps_scale = fr.runs[0].run.small_caps_scale;
      run.position_scale = fr.runs[0].run.position_scale;
      r = glayinline_lay_take_glyph(&glyphs[g], sg, &run, &p->styles[run.span], upem, scale, false, allocator);
      glyphs[g].cluster = (uint32_t)p->cp_byte[cp];
      glyphs[g].unit = p->unit_count;
    }
    // Letter-spacing, once to each cluster, on its rightmost glyph (as for the paragraph's own).
    for (size_t g = 0; g < count && r == GLAYINLINE_OK;) {
      size_t h = g + 1;

      while (h < count && glyphs[h].cluster == glyphs[g].cluster) {
        h++;
      }
      {
        const size_t cp = cp_lo + (fr.runs[0].run.glyphs[g].cluster < cp_hi - cp_lo
            ? fr.runs[0].run.glyphs[g].cluster : 0);
        PGlyph * last = &glyphs[h - 1];
        const LI_Length extra = p->collapsed && p->collapsed[cp] ? (LI_Length){0, 0}
            : glayinline_lay_unit_spacing(p->cps, cp, p->units[of[g]].cp_end, p->styles[p->runs[p->units[of[g]].run].span].letter_spacing);

        if (!glayinline_lay_space_glyph(last, extra) || !glayinline_lay_space_capitals(&glyphs[g], h - 1 - g, extra)) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, last->glyph,
              "letter spacing overflows a glyph advance");
        }
      }
      g = h;
    }
  }
  gfnt_face_runs_free(&fr);
  *out = (Stretch){glyphs, of, made};
  if (r != GLAYINLINE_OK) stretch_free(p, out);
  return r;
}

/** Shape the units [s, e] as one string of their own and add their glyphs to @p out; @p width is their advance. */
static GLAYINLINE_Result shape_window(const LI_Paragraph * p, size_t s, size_t e, LineReshape * out,
    GFNT_F26Dot6 * width, bool * ok, GLAYINLINE_Error * error) {
  const bool rtl = (p->runs[p->units[s].run].level & 1) != 0;
  int64_t sum = 0;
  Stretch made;

  *ok = false;
  *width = 0;
  GLAYINLINE_Result r = shape_stretch(p, s, e, &made, error);
  if (r != GLAYINLINE_OK || !made.glyphs) return r;
  const bool unchanged = window_unchanged(p, s, e, made.glyphs, made.count);
  glayinline_lay_spread_parts(made.glyphs, made.count);
  for (size_t g = 0; g < made.count; g++) {
    sum += made.glyphs[g].advance;
  }
  if (r == GLAYINLINE_OK && (sum < INT32_MIN || sum > INT32_MAX)) {
    r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "a reshaped stretch is longer than the layout can hold");
  }
  // Where the cut changes nothing after all (the flag only says it may), the paragraph's glyphs stand.
  if (r == GLAYINLINE_OK && !unchanged) {
    const size_t was = rtl ? (size_t)p->units[s].g_hi - p->units[e].g_lo : (size_t)p->units[e].g_hi - p->units[s].g_lo;

    r = add_windows(p, s, e, made.glyphs, made.of, made.count, out, ok, error);
    out->growth += *ok && made.count > was ? made.count - was : 0;
    *width = (GFNT_F26Dot6)sum;
  }
  stretch_free(p, &made);
  return r;
}

void glayinline_lay_reshape_free(const LI_Paragraph * p, LineReshape * reshape) {
  for (size_t i = 0; i < reshape->count; i++) {
    p->allocator->free_fn(p->allocator->ctx, reshape->w[i].glyphs);
  }
  p->allocator->free_fn(p->allocator->ctx, reshape->w);
  memset(reshape, 0, sizeof *reshape);
}

/** The unit of a line's text before unit @p at, from @p from on, past white space that collapsing removed; or @p at. */
static size_t text_before(const LI_Paragraph * p, size_t from, size_t at) {
  size_t u = at;

  while (u > from && p->units[u - 1].collapsed_away) u--;
  return u > from ? u - 1 : at;
}

/** Whether the line that ends with the units [s, e] can take other glyphs for them: what window_ok() asks of a line and not before. */
static bool line_can_reshape(const LI_Paragraph * p, size_t s, size_t e) {
  const bool may_justify = p->options.align == GLAYINLINE_ALIGN_JUSTIFY
      || p->options.align_last == GLAYINLINE_ALIGN_LAST_JUSTIFY;

  if (may_justify && (p->kcount || (p->any_justify & (1u << GLAYINLINE_JUSTIFY_INTER_CHARACTER)))) return false;
  for (size_t j = s; j <= e; j++) {
    const Unit * u = &p->units[j];

    if (!u->collapsed_away && (u->space || (may_justify && glayinline_lay_is_ideographic(p->cps[u->cp_start])))) return false;
  }
  return true;
}

/** How the glyphs of the units [s, e] differ from @p now, what they are without the space that is after them: onto unit @p e.
 * False where there is no memory for it. */
static bool set_space_kern(LI_Paragraph * p, size_t s, size_t e, size_t space, const Stretch * now) {
  const bool rtl = (p->runs[p->units[s].run].level & 1) != 0;
  Unit * u = &p->units[e];
  const size_t lo = rtl ? u->g_lo : p->units[s].g_lo, hi = rtl ? p->units[s].g_hi : u->g_hi;
  int64_t steps = 0, part = 0;
  size_t at = rtl ? u->g_lo : (size_t)u->g_hi - 1;
  bool forms = hi - lo != now->count;

  for (size_t g = 0; g < now->count; g++) {
    steps += now->glyphs[g].advance;
    part += now->glyphs[g].part;
  }
  for (size_t g = lo; g < hi; g++) {
    steps -= p->glyphs[g].advance;
    part -= p->glyphs[g].part;
  }
  for (size_t g = lo, longer = 0; !forms && g < hi; g++) {
    const PGlyph * a = &p->glyphs[g], * b = &now->glyphs[g - lo];
    const bool own = same_length(a->advance, a->part, b->advance, b->part);

    if (!own) at = g;
    forms = a->glyph != b->glyph || a->cluster != b->cluster || a->dx != b->dx || a->dy != b->dy
        || (!own && (longer++ || g < u->g_lo || g >= u->g_hi));
  }
  const int64_t whole = glayinline_lay_part_steps(part);
  steps += whole;
  part -= whole * LI_PART_ONE;
  if (forms ? !line_can_reshape(p, s, e) : !steps && !part) return true;
  const int64_t text = u->width + steps, base = u->base_width + steps;
  if (text != (GFNT_F26Dot6)text || base != (GFNT_F26Dot6)base) return true;   /* past what a line can hold */
  if (!(p->space_kern_count & (p->space_kern_count + 1))) {   /* full: one less than a power of two holds */
    const size_t room = 2 * (p->space_kern_count + 1) - 1;
    SpaceKern * more = p->allocator->realloc_fn(p->allocator->ctx, p->space_kerns, room * sizeof *more);
    if (!more) return false;
    p->space_kerns = more;
  }
  p->space_kerns[p->space_kern_count++] = (SpaceKern){.unit = e, .space = space, .length = {(GFNT_F26Dot6)steps, (LI_Part)part},
      .glyph = (uint32_t)(at - u->g_lo), .forms = forms};
  u->space_kerned = true;
  u->width = (GFNT_F26Dot6)text;
  u->base_width = (GFNT_F26Dot6)base;
  u->part = (LI_Part)((int64_t)u->part + part);
  return true;
}

const SpaceKern * glayinline_lay_space_kern(const LI_Paragraph * p, size_t j, size_t text_end) {
  if (!p->units[j].space_kerned) return NULL;
  size_t lo = 0;
  for (size_t hi = p->space_kern_count; lo < hi;) {
    const size_t mid = lo + (hi - lo) / 2;
    if (p->space_kerns[mid].unit < j) lo = mid + 1;
    else hi = mid;
  }
  return p->space_kerns[lo].space >= text_end ? &p->space_kerns[lo] : NULL;
}

/** Whether unit @p j is in a base that was given room for its ruby, reckoned from the lengths its text had then. */
static bool in_spread_base(const LI_Paragraph * p, size_t j) {
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, j, j, &i)) != 0;) {
    const PAnnotation * a = &p->annotations[i];

    if (a->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY && a->unit_start <= j && j < a->unit_end
        && glayinline_lay_ruby_head(p, a)->break_extra) return true;
  }
  return false;
}

GLAYINLINE_Result glayinline_lay_measure_without_spaces(LI_Paragraph * p, GLAYINLINE_Error * error) {
  size_t first = 1;

  /* Without a forced break only the space at the text's end is removed: the units before it are not read for it. */
  if (!p->any_hard) {
    for (first = p->unit_count; first > 1 && p->units[first - 1].collapsed_away; first--) {}
    if (first > 1) first--;
  }
  for (size_t j = first; j < p->unit_count; j++) {
    const Unit * space = &p->units[j];
    size_t s, next = j + 1;

    if (!glayinline_lay_space_goes(p, space) || space->collapsed_away || space->replaced || space->tab || space->object
        || space->rare->ruby_added) continue;
    const size_t e = text_before(p, 0, j);
    if (e == j || p->units[e].space || !(space->unsafe_before || p->units[e + 1].unsafe_before)) continue;
    /* Only where a line is sure to end there: where one wraps at the space, the letter keeps its kerning (design.md 2.9). */
    while (next < p->unit_count && p->units[next].collapsed_away) next++;
    if (next < p->unit_count && !glayinline_lay_unit_of_break(p, &p->units[next])) continue;
    for (s = e; s > 0 && p->units[s].unsafe_before; s--) {}
    if (!window_ok(p, s, e, NULL, NULL) || in_spread_base(p, e)) continue;
    Stretch now;
    const GLAYINLINE_Result r = shape_stretch(p, s, e, &now, error);
    if (r != GLAYINLINE_OK) return r;
    const bool held = !now.glyphs || set_space_kern(p, s, e, j, &now);
    stretch_free(p, &now);
    if (!held) return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for a length before a space");
  }
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_lay_reshape_line(const LI_Paragraph * p, size_t ua, size_t ub, size_t text_end,
    const GFNT_F26Dot6 * spacing_trim, const GFNT_F26Dot6 * ruby_reclaim, LineReshape * out,
    GLAYINLINE_Error * error) {
  size_t first[2], last[2];
  size_t n = 0;
  GLAYINLINE_Result r = GLAYINLINE_OK;

  memset(out, 0, sizeof *out);
  if (ub <= ua || text_end <= ua) {
    return GLAYINLINE_OK;
  }
  // Where the space after the text is removed at the end of the text or before a forced break, the line ends before it here.
  const size_t before = text_before(p, ua, text_end);
  const SpaceKern * kern = before < text_end ? glayinline_lay_space_kern(p, before, text_end) : NULL;
  const size_t stop = kern ? text_end : ub;
  // Where the line's first unit is cut from the one before it: the chain of units that follow it and were
  // shaped with it, up to a cut that is safe or the line's end.
  if (ua > 0 && p->units[ua].unsafe_before) {
    size_t e = ua;

    while (e + 1 < stop && p->units[e + 1].unsafe_before) {
      e++;
    }
    first[n] = ua;
    last[n++] = e;
  }
  // And its last, from the first unit of the next line (or the text a truncation dropped): the chain before it,
  // back to a safe cut or the line's start. Before a removed space, only where the glyphs are others without it: where one is
  // only longer they stand, and placement has the length (SpaceKern).
  if (kern ? kern->forms : ub < p->unit_count && p->units[ub].unsafe_before) {
    size_t s = stop - 1;

    while (s > ua && p->units[s].unsafe_before) {
      s--;
    }
    if (n && s <= last[0] + 1) {
      last[0] = stop - 1;      // the two meet: one stretch
    }
    else {
      first[n] = s;
      last[n++] = stop - 1;
    }
  }
  for (size_t i = 0; i < n && r == GLAYINLINE_OK; i++) {
    GFNT_F26Dot6 width = 0, was = 0;
    bool ok = false;

    if (!window_ok(p, first[i], last[i], spacing_trim, ruby_reclaim)) {
      continue;
    }
    r = shape_window(p, first[i], last[i], out, &width, &ok, error);
    if (r != GLAYINLINE_OK || !ok) {
      continue;
    }
    for (size_t j = first[i]; j <= last[i]; j++) {
      was += p->units[j].width;
    }
    /* The stretch has its own steps for what is left out of it, not the ones its units took on this line. */
    was += (GFNT_F26Dot6)(glayinline_lay_part_steps(glayinline_lay_line_part(p, ua, last[i] + 1))
        - glayinline_lay_part_steps(glayinline_lay_line_part(p, ua, first[i])));
    out->delta += width - was;
  }
  if (r != GLAYINLINE_OK) {
    glayinline_lay_reshape_free(p, out);
  }
  return r;
}
