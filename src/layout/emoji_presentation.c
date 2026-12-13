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
 * `font-variant-emoji` (CSS Fonts 4): which presentation an Emoji Presentation Participating Code Point is drawn
 * in. Under `text`, `emoji` and `unicode` such a code point is shaped as if U+FE0E or U+FE0F followed it, and a
 * selector the text already has wins. A cluster that asks for one presentation takes, of the faces that cover
 * it, the first that draws in that presentation: one with color glyphs (`COLR`, `SVG `, `CBDT` or `sbix`) for
 * emoji, one without for text.
 */

#include "engine.h"
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/color.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/svg.h>
#include <ghoti.io/unicode/char.h>
#include <string.h>
#include "layout_internal.h"

/**
 * The Emoji Presentation Participating Code Points: every code point that begins a sequence of
 * emoji-variation-sequences.txt, Unicode 17.0.0 (SHA-256
 * bb3d09ef03f206012c7532dd52dc0a21c9efddba0135ea4cf0d9201b8b9bba7e), as runs.
 */
static const uint32_t kParticipating[][2] = {
  {0x0023, 0x0023}, {0x002A, 0x002A}, {0x0030, 0x0039}, {0x00A9, 0x00A9}, {0x00AE, 0x00AE}, {0x203C, 0x203C},
  {0x2049, 0x2049}, {0x2122, 0x2122}, {0x2139, 0x2139}, {0x2194, 0x2199}, {0x21A9, 0x21AA}, {0x231A, 0x231B},
  {0x2328, 0x2328}, {0x23CF, 0x23CF}, {0x23E9, 0x23F3}, {0x23F8, 0x23FA}, {0x24C2, 0x24C2}, {0x25AA, 0x25AB},
  {0x25B6, 0x25B6}, {0x25C0, 0x25C0}, {0x25FB, 0x25FE}, {0x2600, 0x2604}, {0x260E, 0x260E}, {0x2611, 0x2611},
  {0x2614, 0x2615}, {0x2618, 0x2618}, {0x261D, 0x261D}, {0x2620, 0x2620}, {0x2622, 0x2623}, {0x2626, 0x2626},
  {0x262A, 0x262A}, {0x262E, 0x262F}, {0x2638, 0x263A}, {0x2640, 0x2640}, {0x2642, 0x2642}, {0x2648, 0x2653},
  {0x265F, 0x2660}, {0x2663, 0x2663}, {0x2665, 0x2666}, {0x2668, 0x2668}, {0x267B, 0x267B}, {0x267E, 0x267F},
  {0x2692, 0x2697}, {0x2699, 0x2699}, {0x269B, 0x269C}, {0x26A0, 0x26A1}, {0x26A7, 0x26A7}, {0x26AA, 0x26AB},
  {0x26B0, 0x26B1}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26C8, 0x26C8}, {0x26CE, 0x26CF}, {0x26D1, 0x26D1},
  {0x26D3, 0x26D4}, {0x26E9, 0x26EA}, {0x26F0, 0x26F5}, {0x26F7, 0x26FA}, {0x26FD, 0x26FD}, {0x2702, 0x2702},
  {0x2705, 0x2705}, {0x2708, 0x270D}, {0x270F, 0x270F}, {0x2712, 0x2712}, {0x2714, 0x2714}, {0x2716, 0x2716},
  {0x271D, 0x271D}, {0x2721, 0x2721}, {0x2728, 0x2728}, {0x2733, 0x2734}, {0x2744, 0x2744}, {0x2747, 0x2747},
  {0x274C, 0x274C}, {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2763, 0x2764}, {0x2795, 0x2797},
  {0x27A1, 0x27A1}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF}, {0x2934, 0x2935}, {0x2B05, 0x2B07}, {0x2B1B, 0x2B1C},
  {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x3030, 0x3030}, {0x303D, 0x303D}, {0x3297, 0x3297}, {0x3299, 0x3299},
  {0x1F004, 0x1F004}, {0x1F170, 0x1F171}, {0x1F17E, 0x1F17F}, {0x1F202, 0x1F202}, {0x1F21A, 0x1F21A},
  {0x1F22F, 0x1F22F}, {0x1F237, 0x1F237}, {0x1F30D, 0x1F30F}, {0x1F315, 0x1F315}, {0x1F31C, 0x1F31C},
  {0x1F321, 0x1F321}, {0x1F324, 0x1F32C}, {0x1F336, 0x1F336}, {0x1F378, 0x1F378}, {0x1F37D, 0x1F37D},
  {0x1F393, 0x1F393}, {0x1F396, 0x1F397}, {0x1F399, 0x1F39B}, {0x1F39E, 0x1F39F}, {0x1F3A7, 0x1F3A7},
  {0x1F3AC, 0x1F3AE}, {0x1F3C2, 0x1F3C2}, {0x1F3C4, 0x1F3C4}, {0x1F3C6, 0x1F3C6}, {0x1F3CA, 0x1F3CE},
  {0x1F3D4, 0x1F3E0}, {0x1F3ED, 0x1F3ED}, {0x1F3F3, 0x1F3F3}, {0x1F3F5, 0x1F3F5}, {0x1F3F7, 0x1F3F7},
  {0x1F408, 0x1F408}, {0x1F415, 0x1F415}, {0x1F41F, 0x1F41F}, {0x1F426, 0x1F426}, {0x1F43F, 0x1F43F},
  {0x1F441, 0x1F442}, {0x1F446, 0x1F449}, {0x1F44D, 0x1F44E}, {0x1F453, 0x1F453}, {0x1F46A, 0x1F46A},
  {0x1F47D, 0x1F47D}, {0x1F4A3, 0x1F4A3}, {0x1F4B0, 0x1F4B0}, {0x1F4B3, 0x1F4B3}, {0x1F4BB, 0x1F4BB},
  {0x1F4BF, 0x1F4BF}, {0x1F4CB, 0x1F4CB}, {0x1F4DA, 0x1F4DA}, {0x1F4DF, 0x1F4DF}, {0x1F4E4, 0x1F4E6},
  {0x1F4EA, 0x1F4ED}, {0x1F4F7, 0x1F4F7}, {0x1F4F9, 0x1F4FB}, {0x1F4FD, 0x1F4FD}, {0x1F508, 0x1F508},
  {0x1F50D, 0x1F50D}, {0x1F512, 0x1F513}, {0x1F549, 0x1F54A}, {0x1F550, 0x1F567}, {0x1F56F, 0x1F570},
  {0x1F573, 0x1F579}, {0x1F587, 0x1F587}, {0x1F58A, 0x1F58D}, {0x1F590, 0x1F590}, {0x1F5A5, 0x1F5A5},
  {0x1F5A8, 0x1F5A8}, {0x1F5B1, 0x1F5B2}, {0x1F5BC, 0x1F5BC}, {0x1F5C2, 0x1F5C4}, {0x1F5D1, 0x1F5D3},
  {0x1F5DC, 0x1F5DE}, {0x1F5E1, 0x1F5E1}, {0x1F5E3, 0x1F5E3}, {0x1F5E8, 0x1F5E8}, {0x1F5EF, 0x1F5EF},
  {0x1F5F3, 0x1F5F3}, {0x1F5FA, 0x1F5FA}, {0x1F610, 0x1F610}, {0x1F687, 0x1F687}, {0x1F68D, 0x1F68D},
  {0x1F691, 0x1F691}, {0x1F694, 0x1F694}, {0x1F698, 0x1F698}, {0x1F6AD, 0x1F6AD}, {0x1F6B2, 0x1F6B2},
  {0x1F6B9, 0x1F6BA}, {0x1F6BC, 0x1F6BC}, {0x1F6CB, 0x1F6CB}, {0x1F6CD, 0x1F6CF}, {0x1F6E0, 0x1F6E5},
  {0x1F6E9, 0x1F6E9}, {0x1F6F0, 0x1F6F0}, {0x1F6F3, 0x1F6F3},
};

bool glayinline_lay_emoji_participates(uint32_t cp) {
  size_t lo = 0, hi = sizeof kParticipating / sizeof kParticipating[0];

  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;

    if (cp < kParticipating[mid][0]) hi = mid;
    else if (cp > kParticipating[mid][1]) lo = mid + 1;
    else return true;
  }
  return false;
}

uint32_t glayinline_lay_emoji_selector(const uint32_t * cps, size_t n, size_t i, GLAYINLINE_FontVariantEmoji value,
    bool * in_text) {
  *in_text = false;
  if (i >= n || !glayinline_lay_emoji_participates(cps[i])) return 0;
  if (i + 1 < n && (cps[i + 1] == 0xFE0E || cps[i + 1] == 0xFE0F)) {
    *in_text = true;
    return cps[i + 1];
  }
  switch (value) {
  case GLAYINLINE_FONT_VARIANT_EMOJI_TEXT:
    return 0xFE0E;
  case GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI:
    return 0xFE0F;
  case GLAYINLINE_FONT_VARIANT_EMOJI_UNICODE:
    return guni_has_property(cps[i], GUNI_PROP_EMOJI_PRESENTATION) ? 0xFE0F : 0xFE0E;
  default:
    return 0;
  }
}

bool glayinline_lay_face_is_color(const GFNT_Face * face) {
  return gfnt_face_has_color_layers(face) || gfnt_face_has_svg(face)
      || gfnt_face_has_table(face, GFNT_TAG('C', 'B', 'D', 'T')) || gfnt_face_has_table(face, GFNT_TAG('s', 'b', 'i', 'x'));
}

bool glayinline_lay_faces_mixed(const GFNT_Face * const * faces, size_t count) {
  bool color = false, plain = false;

  for (size_t f = 0; f < count; f++) {
    if (glayinline_lay_face_is_color(faces[f])) color = true;
    else plain = true;
  }
  return color && plain;
}

/** A character that stays in the cluster before it whatever face draws it: a mark or a default-ignorable. */
static bool attached(uint32_t cp) {
  return (guni_general_category_mask(cp) & GUNI_GC_MASK_M) != 0
      || guni_has_property(cp, GUNI_PROP_DEFAULT_IGNORABLE_CODE_POINT);
}

static bool covers(const GFNT_Face * face, uint32_t cp) {
  uint32_t glyph = 0;

  return gfnt_face_glyph_for_codepoint(face, cp, &glyph, NULL) == GFNT_OK && glyph != 0;
}

/**
 * The face of @p faces that draws the cluster starting at @p i, as font chooses it: the first that covers all of
 * the cluster, else the first that covers its first character, else the first.
 */
static const GFNT_Face * drawing_face(const GFNT_Face * const * faces, size_t count, const uint32_t * cps, size_t n,
    size_t i) {
  size_t end = i + 1;

  while (end < n && attached(cps[end])) end++;
  for (size_t f = 0; f < count; f++) {
    size_t k = i;

    while (k < end && (guni_has_property(cps[k], GUNI_PROP_DEFAULT_IGNORABLE_CODE_POINT) || covers(faces[f], cps[k]))) {
      k++;
    }
    if (k == end) return faces[f];
  }
  for (size_t f = 0; f < count; f++) {
    if (covers(faces[f], cps[i])) return faces[f];
  }
  return faces[0];
}

/** A range moved past the selectors added before it: `shift[i]` before code point i of n, in m all told. */
typedef struct {
  const size_t * shift;
  size_t n, m;
} SelectorShift;

static bool shift_feature(const void * ctx, GFNT_ShapeFeature * f) {
  const SelectorShift * s = ctx;

  if (f->start != GFNT_SHAPE_END) {
    f->start = f->start >= s->n ? s->m : f->start + s->shift[f->start];
  }
  if (f->end != GFNT_SHAPE_END) {
    f->end = f->end >= s->n ? s->m : f->end + s->shift[f->end];
  }
  return true;
}

GFNT_Result glayinline_lay_shape_presented(const GFNT_Face * const * faces, size_t face_count, const uint32_t * cps,
    size_t n, const GFNT_ShapeOptions * options, GLAYINLINE_FontVariantEmoji value, uint32_t prefer,
    const GLAYINLINE_Allocator * allocator, GFNT_FaceRuns * out, GFNT_Error * error) {
  const bool reorder = prefer && face_count > 1 && glayinline_lay_faces_mixed(faces, face_count);
  const bool may_add = value != GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL;

  if (!may_add && !reorder) {
    return gfnt_faces_shape(faces, face_count, cps, n, options, allocator, out, error);
  }

  GFNT_ShapeOptions so = *options;
  bool * add = allocator->calloc_fn(allocator->ctx, n ? n : 1, sizeof *add);
  const GFNT_Face ** ordered = reorder ? allocator->malloc_fn(allocator->ctx, face_count * sizeof *ordered) : NULL;
  const GFNT_Variation ** located = reorder && options->face_variations
      ? allocator->malloc_fn(allocator->ctx, face_count * sizeof *located) : NULL;
  size_t * from = reorder ? allocator->malloc_fn(allocator->ctx, face_count * sizeof *from) : NULL;
  uint32_t * text = NULL;
  size_t * before = NULL;    /* selectors added before each index of the shaped text */
  size_t * shift = NULL;     /* selectors added before each index of the source */
  GFNT_ShapeFeature * features = NULL;
  const GFNT_ShapeFeature ** face_lists = reorder && options->face_features
      ? allocator->malloc_fn(allocator->ctx, face_count * sizeof *face_lists) : NULL;
  size_t * face_counts = reorder && options->face_features
      ? allocator->malloc_fn(allocator->ctx, face_count * sizeof *face_counts) : NULL;
  void * shifted = NULL;
  size_t added = 0;
  GFNT_Result r = GFNT_OK;

  if (!add || (reorder && (!ordered || !from)) || (reorder && options->face_variations && !located)
      || (reorder && options->face_features && (!face_lists || !face_counts))) {
    r = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE, "no memory for the emoji presentation");
    goto done;
  }
  if (reorder) {
    /* The faces that draw in the wanted presentation first, each kind in the list's order. */
    const bool want_color = prefer == 0xFE0F;
    size_t k = 0;

    for (int pass = 0; pass < 2; pass++) {
      for (size_t f = 0; f < face_count; f++) {
        if ((glayinline_lay_face_is_color(faces[f]) == want_color) == (pass == 0)) {
          from[k] = f;
          ordered[k] = faces[f];
          if (located) located[k] = options->face_variations[f];
          if (face_lists) {
            face_lists[k] = options->face_features[f];
            face_counts[k] = options->face_feature_counts[f];
          }
          k++;
        }
      }
    }
    if (located) so.face_variations = located;
    if (face_lists) {
      so.face_features = face_lists;
      so.face_feature_counts = face_counts;
    }
  }
  /* A selector the value implies is added where the face that draws the character has a sequence for it, which
   * takes the selector into the character's glyph; one it has none for would be drawn as the face's space. */
  for (size_t i = 0; may_add && i < n; i++) {
    bool in_text;
    const uint32_t selector = glayinline_lay_emoji_selector(cps, n, i, value, &in_text);
    GFNT_UvsKind kind = GFNT_UVS_NONE;
    uint32_t glyph = 0;

    if (!selector || in_text) continue;
    if (gfnt_face_variation_glyph(drawing_face(reorder ? ordered : faces, face_count, cps, n, i), cps[i], selector,
            &glyph, &kind, NULL) == GFNT_OK && kind != GFNT_UVS_NONE) {
      add[i] = true;
      added++;
    }
  }
  if (!added) {
    r = gfnt_faces_shape(reorder ? ordered : faces, face_count, cps, n, &so, allocator, out, error);
  }
  else {
    const size_t m = n + added;

    text = allocator->malloc_fn(allocator->ctx, m * sizeof *text);
    before = allocator->malloc_fn(allocator->ctx, (m + 1) * sizeof *before);
    shift = allocator->malloc_fn(allocator->ctx, (n + 1) * sizeof *shift);
    features = options->feature_count ? allocator->malloc_fn(allocator->ctx, options->feature_count * sizeof *features)
                                      : NULL;
    if (!text || !before || !shift || (options->feature_count && !features)) {
      r = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE, "no memory for the emoji presentation");
      goto done;
    }
    for (size_t i = 0, k = 0, count = 0; i < n; i++) {
      bool in_text;

      shift[i] = count;
      before[k] = count;
      text[k++] = cps[i];
      if (add[i]) {
        before[k] = count++;
        text[k++] = glayinline_lay_emoji_selector(cps, n, i, value, &in_text);
      }
    }
    shift[n] = added;
    before[m] = added;
    const SelectorShift moved = {shift, n, m};
    for (size_t f = 0; f < options->feature_count; f++) {
      features[f] = options->features[f];
      shift_feature(&moved, &features[f]);
    }
    so.features = features;
    if (so.face_features) {
      shifted = glayinline_lay_map_feature_lists(allocator, so.face_features, so.face_feature_counts, face_count,
          shift_feature, &moved, &so.face_features, &so.face_feature_counts);
      if (!shifted) {
        r = gfnt_error_set(error, GFNT_ERR_OOM, 0, 0, GFNT_GLYPH_NONE, "no memory for the emoji presentation");
        goto done;
      }
    }
    r = gfnt_faces_shape(reorder ? ordered : faces, face_count, text, m, &so, allocator, out, error);
    /* Back to the source's indices: the font took each added selector into its character's glyph and cluster. */
    for (size_t s = 0; r == GFNT_OK && s < out->count; s++) {
      GFNT_FaceRun * run = &out->runs[s];
      const size_t end = run->start + run->length;

      for (size_t g = 0; g < run->run.count; g++) {
        run->run.glyphs[g].cluster -= (uint32_t)before[run->run.glyphs[g].cluster < m ? run->run.glyphs[g].cluster : m];
      }
      run->start -= before[run->start];
      run->length = end - before[end] - run->start;
    }
  }
  for (size_t s = 0; r == GFNT_OK && reorder && s < out->count; s++) {
    out->runs[s].face = from[out->runs[s].face];
  }

done:
  allocator->free_fn(allocator->ctx, add);
  allocator->free_fn(allocator->ctx, text);
  allocator->free_fn(allocator->ctx, before);
  allocator->free_fn(allocator->ctx, shift);
  allocator->free_fn(allocator->ctx, features);
  allocator->free_fn(allocator->ctx, ordered);
  allocator->free_fn(allocator->ctx, located);
  allocator->free_fn(allocator->ctx, from);
  allocator->free_fn(allocator->ctx, face_lists);
  allocator->free_fn(allocator->ctx, face_counts);
  allocator->free_fn(allocator->ctx, shifted);
  return r;
}
