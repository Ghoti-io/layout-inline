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
 * text-transform: case, full-width and full-size kana mappings.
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

static uint32_t full_width_scalar(uint32_t cp, GLAYINLINE_WhiteSpaceCollapse collapse) {
  if (cp >= 0x21 && cp <= 0x7e) return cp + 0xfee0;
  if (cp == 0x20) {
    return glayinline_lay_spaces_collapse(collapse) ? cp : 0x3000;
  }
  switch (cp) {
    case 0x2985: return 0xff5f;
    case 0x2986: return 0xff60;
    case 0x00a2: return 0xffe0;
    case 0x00a3: return 0xffe1;
    case 0x00ac: return 0xffe2;
    case 0x00af: return 0xffe3;
    case 0x00a6: return 0xffe4;
    case 0x00a5: return 0xffe5;
    case 0x20a9: return 0xffe6;
    default: return cp;
  }
}

static uint32_t full_size_kana_scalar(uint32_t cp) {
  switch (cp) {
    case 0x3041: return 0x3042; case 0x3043: return 0x3044;
    case 0x3045: return 0x3046; case 0x3047: return 0x3048;
    case 0x3049: return 0x304a; case 0x3095: return 0x304b;
    case 0x3096: return 0x3051; case 0x1b132: return 0x3053;
    case 0x3063: return 0x3064; case 0x3083: return 0x3084;
    case 0x3085: return 0x3086; case 0x3087: return 0x3088;
    case 0x308e: return 0x308f; case 0x1b150: return 0x3090;
    case 0x1b151: return 0x3091; case 0x1b152: return 0x3092;
    case 0x30a1: return 0x30a2; case 0x30a3: return 0x30a4;
    case 0x30a5: return 0x30a6; case 0x30a7: return 0x30a8;
    case 0x30a9: return 0x30aa; case 0x30f5: return 0x30ab;
    case 0x31f0: return 0x30af; case 0x30f6: return 0x30b1;
    case 0x1b155: return 0x30b3; case 0x31f1: return 0x30b7;
    case 0x31f2: return 0x30b9; case 0x30c3: return 0x30c4;
    case 0x31f3: return 0x30c8; case 0x31f4: return 0x30cc;
    case 0x31f5: return 0x30cf; case 0x31f6: return 0x30d2;
    case 0x31f7: return 0x30d5; case 0x31f8: return 0x30d8;
    case 0x31f9: return 0x30db; case 0x31fa: return 0x30e0;
    case 0x30e3: return 0x30e4; case 0x30e5: return 0x30e6;
    case 0x30e7: return 0x30e8; case 0x31fb: return 0x30e9;
    case 0x31fc: return 0x30ea; case 0x31fd: return 0x30eb;
    case 0x31fe: return 0x30ec; case 0x31ff: return 0x30ed;
    case 0x30ee: return 0x30ef; case 0x1b164: return 0x30f0;
    case 0x1b165: return 0x30f1; case 0x1b166: return 0x30f2;
    case 0x1b167: return 0x30f3; case 0xff67: return 0xff71;
    case 0xff68: return 0xff72; case 0xff69: return 0xff73;
    case 0xff6a: return 0xff74; case 0xff6b: return 0xff75;
    case 0xff6f: return 0xff82; case 0xff6c: return 0xff94;
    case 0xff6d: return 0xff95; case 0xff6e: return 0xff96;
    default: return cp;
  }
}

/*
 * MathML Core's italic mapping table ("italic mappings", tables/mathvariants-italic.html at w3c/mathml-core
 * 41fc7bb115190397debcdfe00512759cf9c354b2), as runs: `count` characters from `from` map to as many from `to`.
 */
static const struct {
  uint32_t from, to, count;
} kMathItalic[] = {
  {0x0041, 0x1D434, 26}, {0x0061, 0x1D44E, 7}, {0x0068, 0x0210E, 1}, {0x0069, 0x1D456, 18},
  {0x0131, 0x1D6A4, 1}, {0x0237, 0x1D6A5, 1}, {0x0391, 0x1D6E2, 17}, {0x03F4, 0x1D6F3, 1},
  {0x03A3, 0x1D6F4, 7}, {0x2207, 0x1D6FB, 1}, {0x03B1, 0x1D6FC, 25}, {0x2202, 0x1D715, 1},
  {0x03F5, 0x1D716, 1}, {0x03D1, 0x1D717, 1}, {0x03F0, 0x1D718, 1}, {0x03D5, 0x1D719, 1},
  {0x03F1, 0x1D71A, 1}, {0x03D6, 0x1D71B, 1},
};

/** @p cp as the italic table has it, or itself where the table has no row for it. */
static uint32_t math_italic_scalar(uint32_t cp) {
  for (size_t i = 0; i < sizeof kMathItalic / sizeof kMathItalic[0]; i++) {
    if (cp >= kMathItalic[i].from && cp - kMathItalic[i].from < kMathItalic[i].count) {
      return kMathItalic[i].to + (cp - kMathItalic[i].from);
    }
  }
  return cp;
}

bool glayinline_lay_word_space_transform_valid(unsigned value) {
  const unsigned space = value & 3u;

  return (value & ~7u) == 0 && space != 3u && (space != 0 || value == 0);
}

/** The span code point @p i is in. */
static size_t span_of(const size_t * source_span_cp, size_t span_count, size_t i) {
  size_t span = 0;

  while (span + 1 < span_count && source_span_cp[span + 1] <= i) span++;
  return span;
}

/** Whether code point @p i is a forced line break, as its span's white space says. */
static bool forced_break_at(const uint32_t * source, size_t source_length, const size_t * source_span_cp,
    size_t span_count, const uint8_t * span_ws, size_t i) {
  return i < source_length
      && glayinline_lay_hard_break(glayinline_lay_ws_collapse(span_ws[span_of(source_span_cp, span_count, i)]), source[i]);
}

/** Whether a forced line break is just before code point @p before or at @p after: no separator is transformed there. */
static bool beside_forced_break(const uint32_t * source, size_t source_length, const size_t * source_span_cp,
    size_t span_count, const uint8_t * span_ws, size_t before, size_t after) {
  return (before > 0 && forced_break_at(source, source_length, source_span_cp, span_count, span_ws, before - 1))
      || forced_break_at(source, source_length, source_span_cp, span_count, span_ws, after);
}

/** The character a word-space-transform value replaces an expandable separator with. */
static uint32_t separator_for(unsigned value) {
  return (value & GLAYINLINE_WORD_SPACE_TRANSFORM_IDEOGRAPHIC_SPACE) ? 0x3000 : 0x20;
}

/** A word separator, an other space separator or U+200B: a phrase boundary beside one needs no virtual separator. */
static bool separates_already(uint32_t cp) {
  return cp == 0x200B || glayinline_lay_is_word_separator(cp) || guni_general_category(cp) == GUNI_GC_ZS;
}

/** Apply CSS text transforms while retaining a monotone map to source UTF-8 bytes. */
GLAYINLINE_Result glayinline_lay_transform_case(const uint32_t * source, size_t source_length,
    const size_t * source_bytes, const LI_TextSpan * spans, size_t span_count,
    const size_t * source_span_cp, const uint8_t * span_ws, const unsigned * edge_word_space,
    const GLAYINLINE_Allocator * allocator,
    uint32_t ** result_cps, size_t ** result_bytes, size_t * result_length,
    size_t ** result_span_cp, size_t ** result_source_to_layout) {
  uint32_t * mapped = NULL;
  size_t * mapped_bytes = NULL;
  size_t * mapped_spans = NULL;
  size_t * source_to_layout = NULL;
  size_t * breaks = NULL;
  size_t break_count = 0;
  size_t out = 0, span = 0, break_index = 0;
  /* What `capitalize` takes for a word's first letter: a typographic letter unit, any of the Letter or Number categories (CSS
   * Text 3, 1.4), so the `s` of "1st" is not one, and one that has no title case leaves its word as it is. */
  const uint32_t letter_unit = GUNI_GC_MASK_L | GUNI_GC_MASK_N;
  bool word_has_letter = false;
  GUNI_BreakOptions word_options = { .kind = GUNI_BREAK_WORD };

  /* Each code point gives at most a full expansion, and a virtual separator before it. */
  if (source_length > (SIZE_MAX - 1) / (GUNI_CASE_MAX_EXPANSION * GUNI_NORM_MAX_EXPANSION_NFKD + 1)) return GLAYINLINE_ERR_INVALID;
  const size_t capacity = source_length * (GUNI_CASE_MAX_EXPANSION * GUNI_NORM_MAX_EXPANSION_NFKD + 1);
  mapped = ALLOC(mapped, capacity);
  mapped_bytes = allocator->calloc_fn(allocator->ctx, capacity + 1, sizeof *mapped_bytes);
  mapped_spans = ALLOC(mapped_spans, span_count + 1);
  source_to_layout = ALLOC(source_to_layout, source_length + 1);
  breaks = ALLOC(breaks, source_length + 1);
  if (!mapped || !mapped_bytes || !mapped_spans || !source_to_layout || !breaks) goto oom;
  if (source_length && guni_break_all_codepoints(&word_options, source, source_length,
          breaks, source_length + 1, &break_count) != GUNI_OK) goto invalid;
  mapped_spans[0] = 0;
  source_to_layout[0] = 0;

  for (size_t i = 0; i < source_length; i++) {
    uint32_t piece[GUNI_CASE_MAX_EXPANSION * GUNI_NORM_MAX_EXPANSION_NFKD];
    size_t piece_length = 1;
    const LI_TextStyle * style;
    GUNI_CaseTailoring tailoring;
    GUNI_GeneralCategory category = guni_general_category(source[i]);

    while (span + 1 < span_count && source_span_cp[span + 1] <= i) {
      span++;
      mapped_spans[span] = out;
    }
    while (break_index < break_count && breaks[break_index] < i) break_index++;
    if (break_index < break_count && breaks[break_index] == i) word_has_letter = false;
    style = &spans[span].style;
    tailoring = (GUNI_CaseTailoring)style->case_tailoring;
    {
      /* auto-phrase: a virtual expandable separator before this character, at a phrase boundary that has none. */
      const bool at_edge = source_span_cp[span] == i;
      const unsigned value = at_edge && edge_word_space ? edge_word_space[span] : style->word_space_transform;
      const LI_TextStyle * left = i > 0 ? &spans[span_of(source_span_cp, span_count, i - 1)].style : NULL;

      if (i > 0 && (value & GLAYINLINE_WORD_SPACE_TRANSFORM_AUTO_PHRASE) && (value & 3u)
          && left->content_language == GLAYINLINE_CONTENT_LANGUAGE_JAPANESE
          && style->content_language == GLAYINLINE_CONTENT_LANGUAGE_JAPANESE
          && !separates_already(source[i - 1]) && !separates_already(source[i])
          && !beside_forced_break(source, source_length, source_span_cp, span_count, span_ws, i, i)
          && glayinline_phrase_japanese_boundary_score(source, source_length, 0, i) > 0) {
        mapped[out] = separator_for(value);
        mapped_bytes[out++] = source_bytes[i];
      }
    }
    piece[0] = source[i];
    if (source[i] == 0x200B && (style->word_space_transform & 3u)
        && !beside_forced_break(source, source_length, source_span_cp, span_count, span_ws, i, i + 1)) {
      piece[0] = separator_for(style->word_space_transform);
    }
    if (style->text_transform & GLAYINLINE_TEXT_TRANSFORM_MATH_AUTO) {
      /* Only a span (a text node) of this one character. */
      const size_t span_end = span + 1 < span_count ? source_span_cp[span + 1] : source_length;
      if (source_span_cp[span] == i && span_end == i + 1) piece[0] = math_italic_scalar(source[i]);
    }
    const unsigned case_mode = (unsigned)style->text_transform & GLAYINLINE_TEXT_TRANSFORM_CASE_MASK;
    if (case_mode == GLAYINLINE_TEXT_TRANSFORM_UPPERCASE) {
      if (guni_to_upper_at(source, source_length, i, tailoring, piece,
              GUNI_CASE_MAX_EXPANSION, &piece_length) != GUNI_OK) goto invalid;
    }
    else if (case_mode == GLAYINLINE_TEXT_TRANSFORM_LOWERCASE) {
      if (guni_to_lower_at(source, source_length, i, tailoring, piece,
              GUNI_CASE_MAX_EXPANSION, &piece_length) != GUNI_OK) goto invalid;
    }
    else if (case_mode == GLAYINLINE_TEXT_TRANSFORM_CAPITALIZE
        && !word_has_letter && (GUNI_GC_MASK(category) & letter_unit)) {
      uint32_t lowered[GUNI_CASE_MAX_EXPANSION];
      size_t lowered_length = 0;
      if (guni_to_lower_at(source, source_length, i, tailoring, lowered,
              GUNI_CASE_MAX_EXPANSION, &lowered_length) != GUNI_OK) goto invalid;
      if (lowered_length == 1 && lowered[0] == source[i]
          && guni_to_title_at(source, source_length, i, tailoring, piece,
              GUNI_CASE_MAX_EXPANSION, &piece_length) != GUNI_OK) goto invalid;
    }
    if (GUNI_GC_MASK(category) & letter_unit) word_has_letter = true;
    for (size_t j = 0; j < piece_length; j++) {
      uint32_t expanded[GUNI_NORM_MAX_EXPANSION_NFKD];
      size_t expanded_length = 1;
      expanded[0] = piece[j];
      if ((style->text_transform & GLAYINLINE_TEXT_TRANSFORM_FULL_WIDTH)
          && guni_decomposition_type(piece[j]) == GUNI_DT_NARROW) {
        if (guni_decompose(piece[j], true, expanded, GUNI_NORM_MAX_EXPANSION_NFKD,
                &expanded_length) != GUNI_OK) goto invalid;
      }
      else if (style->text_transform & GLAYINLINE_TEXT_TRANSFORM_FULL_WIDTH) {
        expanded[0] = full_width_scalar(piece[j], glayinline_lay_ws_collapse(span_ws[span]));
      }
      for (size_t k = 0; k < expanded_length; k++) {
        if (style->text_transform & GLAYINLINE_TEXT_TRANSFORM_FULL_SIZE_KANA) {
          expanded[k] = full_size_kana_scalar(expanded[k]);
        }
        mapped[out] = expanded[k];
        mapped_bytes[out++] = source_bytes[i];
      }
    }
    mapped_bytes[out] = source_bytes[i + 1];
    source_to_layout[i + 1] = out;
  }
  while (span + 1 < span_count) {
    span++;
    mapped_spans[span] = out;
  }
  mapped_spans[span_count] = out;
  allocator->free_fn(allocator->ctx, breaks);
  *result_cps = mapped;
  *result_bytes = mapped_bytes;
  *result_length = out;
  *result_span_cp = mapped_spans;
  *result_source_to_layout = source_to_layout;
  return GLAYINLINE_OK;

oom:
  allocator->free_fn(allocator->ctx, mapped);
  allocator->free_fn(allocator->ctx, mapped_bytes);
  allocator->free_fn(allocator->ctx, mapped_spans);
  allocator->free_fn(allocator->ctx, source_to_layout);
  allocator->free_fn(allocator->ctx, breaks);
  return GLAYINLINE_ERR_OOM;
invalid:
  allocator->free_fn(allocator->ctx, mapped);
  allocator->free_fn(allocator->ctx, mapped_bytes);
  allocator->free_fn(allocator->ctx, mapped_spans);
  allocator->free_fn(allocator->ctx, source_to_layout);
  allocator->free_fn(allocator->ctx, breaks);
  return GLAYINLINE_ERR_INVALID;
}
