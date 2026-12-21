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
 * Shaping text whose white space has been collapsed. CSS Text 3 section 4.1.1 removes the collapsed characters before
 * anything is set, so the font is given the text without them: the space that stays kerns with its neighbours, and
 * characters that a removed segment break stood between are shaped together. The paragraph keeps the removed characters,
 * since its offsets are the source text's, so each gets its glyph back afterwards: a space that takes no room.
 */

#include <ghoti.io/font/cmap.h>
#include <stdlib.h>
#include <string.h>
#include "layout_internal.h"

/** What a place in the shaped text is: where a cluster begins (or the end of a stretch), and whether it may be cut. */
#define PLACE_BEGINS 1u
#define PLACE_UNSAFE 2u

/** A range of the text as a range of what is left of it: `before[i]` characters are left before character i of n. */
typedef struct {
  const size_t * before;
  size_t n;
} Compaction;

static bool compact_feature(const void * ctx, GFNT_ShapeFeature * f) {
  const Compaction * c = ctx;
  const size_t start = f->start > c->n ? c->n : f->start;
  const size_t end = f->end > c->n ? c->n : f->end;   /* GFNT_SHAPE_END is past any text */

  if (c->before[start] >= c->before[end]) return false;   /* it covers removed characters only */
  f->start = c->before[start];
  if (f->end != GFNT_SHAPE_END) f->end = c->before[end];
  return true;
}

static uint32_t space_glyph(const GFNT_Face * face) {
  uint32_t glyph = 0;

  return gfnt_face_glyph_for_codepoint(face, 0x20, &glyph, NULL) == GFNT_OK ? glyph : 0;
}

/** How the shaped text stands to the whole: what restores one to the other. */
typedef struct {
  const bool * removed;   /* by the whole text's index */
  const size_t * before;  /* by the whole text's: how many characters before it are left */
  const size_t * source;  /* by the shaped text's: where in the whole each is, and at the end the whole's length */
  const uint8_t * place;  /* by the shaped text's: PLACE_ flags */
} Restore;

/** Where in the whole text stretch @p f starts: what was removed between two is the first one's. */
static size_t whole_start(const Restore * t, const GFNT_FaceRun * f) {
  return f->start ? t->source[f->start] : 0;
}

/** Whether removed character @p i gets a glyph: not one inside a cluster, a ligature across it, which is its. */
static bool gets_blank(const Restore * t, size_t i) {
  return t->removed[i] && (t->place[t->before[i]] & PLACE_BEGINS);
}

/** How many removed characters get a glyph in stretch @p f. A stretch with no glyphs stays one with none. */
static size_t count_blanks(const Restore * t, const GFNT_FaceRun * f) {
  size_t count = 0;

  for (size_t i = whole_start(t, f); f->run.count && i < t->source[f->start + f->length]; i++) count += gets_blank(t, i);
  return count;
}

/** Put the removed characters of one stretch back among its glyphs, and its clusters in the whole text's indices. */
static GFNT_Result restore_run(const Restore * t, GFNT_FaceRun * f, const GFNT_Face * face, bool backward,
    const GLAYINLINE_Allocator * allocator, GFNT_Error * error) {
  GFNT_ShapedRun * run = &f->run;
  const size_t end = f->start + f->length, from = whole_start(t, f), to = t->source[end];
  const size_t blanks = count_blanks(t, f);

  f->start = from;
  f->length = to - from;
  if (!blanks) {
    for (size_t g = 0; g < run->count; g++) run->glyphs[g].cluster = (uint32_t)t->source[run->glyphs[g].cluster];
    return GFNT_OK;
  }

  const size_t total = run->count + blanks;
  const uint32_t space = space_glyph(face);
  GFNT_ShapedGlyph * glyphs = allocator->calloc_fn(allocator->ctx, total, sizeof *glyphs);
  size_t at = from, out = 0;

  if (!glyphs) {
    return gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE, "no memory for the collapsed white space");
  }
  /* In the order of the text; a right-to-left run is stored the other way round. After the last glyph, what is left. */
  for (size_t g = 0; g <= run->count; g++) {
    const GFNT_ShapedGlyph * next = g == run->count ? NULL : &run->glyphs[backward ? run->count - 1 - g : g];
    const size_t reach = next ? next->cluster : end;

    for (; at < to && t->before[at] <= reach; at++) {
      if (!gets_blank(t, at)) continue;
      GFNT_ShapedGlyph * blank = &glyphs[backward ? total - 1 - out : out];

      blank->glyph = space;
      blank->cluster = (uint32_t)at;
      /* A cut before it is a cut before what follows it. */
      if (t->before[at] < end && (t->place[t->before[at]] & PLACE_UNSAFE)) blank->flags = GFNT_GLYPH_UNSAFE_TO_BREAK;
      out++;
    }
    if (next) {
      GFNT_ShapedGlyph * kept = &glyphs[backward ? total - 1 - out : out];

      *kept = *next;
      kept->cluster = (uint32_t)t->source[next->cluster];
      out++;
    }
  }
  run->allocator->free_fn(run->allocator->ctx, run->glyphs);
  run->glyphs = glyphs;
  run->allocator = allocator;
  run->count = total;
  return GFNT_OK;
}

/** Whether a removed character would be shown by a face with no space, where another of the list has one. */
static bool lacks_space(const Restore * t, const GFNT_Face * const * faces, size_t face_count,
    const GFNT_FaceRuns * runs) {
  bool lacks = false, has = false;

  for (size_t s = 0; s < runs->count && !lacks; s++) {
    lacks = !space_glyph(faces[runs->runs[s].face]) && count_blanks(t, &runs->runs[s]);
  }
  for (size_t f = 0; lacks && f < face_count; f++) has = has || space_glyph(faces[f]);
  return has;
}

GFNT_Result glayinline_lay_shape_collapsed(const GFNT_Face * const * faces, size_t face_count, const uint32_t * cps,
    const bool * removed, size_t n, const GFNT_ShapeOptions * options, GLAYINLINE_FontVariantEmoji value,
    uint32_t prefer, const GLAYINLINE_Allocator * allocator, GFNT_FaceRuns * out, GFNT_Error * error) {
  size_t m = 0;

  for (size_t i = 0; i < n; i++) m += !removed || !removed[i];
  if (m == n || !m) {
    return glayinline_lay_shape_presented(faces, face_count, cps, n, options, value, prefer, allocator, out, error);
  }

  const bool backward = options->direction == GFNT_DIRECTION_RTL || options->direction == GFNT_DIRECTION_BTT;
  GFNT_ShapeOptions so = *options;
  uint32_t * text = allocator->malloc_fn(allocator->ctx, m * sizeof *text);
  size_t * source = allocator->malloc_fn(allocator->ctx, (m + 1) * sizeof *source);
  size_t * before = allocator->malloc_fn(allocator->ctx, (n + 1) * sizeof *before);
  uint8_t * place = allocator->calloc_fn(allocator->ctx, m + 1, sizeof *place);
  GFNT_ShapeFeature * features = options->feature_count
      ? allocator->malloc_fn(allocator->ctx, options->feature_count * sizeof *features) : NULL;
  void * lists = NULL;
  GFNT_Result r = GFNT_OK;

  if (!text || !source || !before || !place || (options->feature_count && !features)) {
    r = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE, "no memory for the collapsed text");
    goto done;
  }
  for (size_t i = 0, k = 0; i <= n; i++) {
    before[i] = k;
    if (i < n && !removed[i]) {
      text[k] = cps[i];
      source[k++] = i;
    }
  }
  source[m] = n;

  const Compaction left = {before, n};
  so.features = features;
  so.feature_count = 0;
  for (size_t f = 0; f < options->feature_count; f++) {
    features[so.feature_count] = options->features[f];
    so.feature_count += compact_feature(&left, &features[so.feature_count]);
  }
  if (options->face_features) {
    lists = glayinline_lay_map_feature_lists(allocator, options->face_features, options->face_feature_counts,
        face_count, compact_feature, &left, &so.face_features, &so.face_feature_counts);
    if (!lists) {
      r = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE, "no memory for the collapsed text");
      goto done;
    }
  }
  r = glayinline_lay_shape_presented(faces, face_count, text, m, &so, value, prefer, allocator, out, error);
  if (r != GFNT_OK) goto done;

  const Restore whole = {removed, before, source, place};
  for (size_t s = 0; s < out->count; s++) {
    const GFNT_FaceRun * f = &out->runs[s];

    for (size_t g = 0; g < f->run.count; g++) {
      const GFNT_ShapedGlyph * glyph = &f->run.glyphs[g];

      place[glyph->cluster] |= PLACE_BEGINS;
      if (glyph->flags & GFNT_GLYPH_UNSAFE_TO_BREAK) place[glyph->cluster] |= PLACE_UNSAFE;
    }
    place[f->start + f->length] |= PLACE_BEGINS;
  }
  if (lacks_space(&whole, faces, face_count, out)) {
    /* The blank has to come from another face, which cuts the run where it stands: shaped with it in place. */
    gfnt_face_runs_free(out);
    r = glayinline_lay_shape_presented(faces, face_count, cps, n, options, value, prefer, allocator, out, error);
    goto done;
  }
  for (size_t s = 0; s < out->count && r == GFNT_OK; s++) {
    r = restore_run(&whole, &out->runs[s], faces[out->runs[s].face], backward, allocator, error);
  }
  if (r != GFNT_OK) gfnt_face_runs_free(out);

done:
  allocator->free_fn(allocator->ctx, text);
  allocator->free_fn(allocator->ctx, source);
  allocator->free_fn(allocator->ctx, before);
  allocator->free_fn(allocator->ctx, place);
  allocator->free_fn(allocator->ctx, features);
  allocator->free_fn(allocator->ctx, lists);
  return r;
}
