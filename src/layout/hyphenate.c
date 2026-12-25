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
 * Hyphenation points: soft hyphens and a caller-supplied dictionary.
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

static bool is_word_cp(uint32_t cp) {
  return (guni_general_category_mask(cp) & (GUNI_GC_MASK_L | GUNI_GC_MASK_M)) != 0;
}

const uint32_t * glayinline_lay_hyphen_text(const LI_Paragraph * p, size_t span, size_t * count) {
  const LI_TextStyle * style = &p->styles[span];
  if (style->hyphenate_character_given) {
    *count = style->hyphenate_character_count;
    return style->hyphenate_character;
  }
  *count = 1;
  return &p->hyphen_cp[span];
}

LI_Length glayinline_lay_hyphen_spacing(const LI_Paragraph * p, const Unit * last) {
  const PRun * run = &p->runs[last->run];
  size_t count;
  const uint32_t * text = glayinline_lay_hyphen_text(p, run->span, &count);

  return (run->level & 1) ? glayinline_lay_unit_spacing(text, 0, count, p->styles[run->span].letter_spacing) : (LI_Length){0, 0};
}

int64_t glayinline_lay_hyphen_room(const LI_Paragraph * p, const Unit * last, int64_t * part) {
  const size_t span = p->runs[last->run].span;
  const LI_Length spacing = glayinline_lay_hyphen_spacing(p, last);

  *part = (int64_t)p->hyphen_part[span] + spacing.part;
  return (int64_t)p->hyphen_width[span] + spacing.steps;
}

int64_t glayinline_lay_hyphen_over(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, const Unit * last,
    LI_Part width_part) {
  int64_t part;
  const int64_t room = glayinline_lay_hyphen_room(p, last, &part);

  if (!part) return room;
  return room + glayinline_lay_objects_over(p, start, hang_from, end, width_part, part)
      - glayinline_lay_room_over(p, start, hang_from, end, width_part);
}

/** What span @p s names its patterns to the hyphenator by. */
static GFNT_Tag hyphenation_tag(const LI_Paragraph * p, size_t s) {
  return p->styles[s].hyphenation_key ? p->styles[s].hyphenation_key : p->styles[s].language;
}

/**
 * Mark the places a line may break with a hyphen added: after a soft hyphen (unless hyphens are
 * off, when a soft hyphen is no place at all), and where the hyphenator says inside a word.
 * Then set the width and the character of the hyphen for each span that has such a place.
 */
GLAYINLINE_Result glayinline_lay_mark_hyphens(LI_Paragraph * p, const char * text, const size_t * span_cp,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * a = p->allocator;
  const GLAYINLINE_Hyphenator * hy = &p->options.hyphenator;
  bool automatic = false;
  size_t * unit_by_end = NULL;
  uint8_t * allowed = NULL;
  size_t allowed_cap = 0;
  bool * wanted = NULL;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  bool any = false;
  size_t i;

  for (i = 0; hy->points && !automatic && i < p->length; i++) {
    automatic = glayinline_lay_cp_rules(p, i)->hyphens == GLAYINLINE_HYPHENS_AUTO
        && glayinline_lay_cp_rules(p, i)->word_break != GLAYINLINE_WORD_BREAK_BREAK_ALL;
  }
  for (i = 0; i < p->unit_count; i++) {
    Unit * u = &p->units[i];

    if (p->cps[u->cp_end - 1] != 0x00AD) {
      continue;
    }
    const GLAYINLINE_Hyphens hyphens = glayinline_lay_cp_rules(p, u->cp_end - 1)->hyphens;
    if (hyphens == GLAYINLINE_HYPHENS_NONE) {
      u->opportunity = false;
    }
    else if (!u->hard) {
      // A soft hyphen is a place to break, and a hyphen is shown there, unless the character before
      // it is an ideograph: neither Chromium nor Pango shows one, and Chromium does not break there
      // either (Pango does).
      const bool ideograph = u->cp_end >= 2 && glayinline_lay_is_ideographic(p->cps[u->cp_end - 2]);

      u->opportunity = !ideograph || hyphens == GLAYINLINE_HYPHENS_MANUAL_PANGO;
      u->hyphen = !ideograph;
      any = any || u->hyphen;
    }
  }
  if (automatic && p->length > 1 && p->unit_count) {
    size_t c = 0;
    size_t sp = 0;

    unit_by_end = a->calloc_fn(a->ctx, p->length + 1, sizeof *unit_by_end);
    if (!unit_by_end) {
      return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for hyphenation");
    }
    for (i = 0; i <= p->length; i++) {
      unit_by_end[i] = (size_t)-1;
    }
    for (i = 0; i < p->unit_count; i++) {
      unit_by_end[p->units[i].cp_end] = i;
    }
    while (c < p->length && r == GLAYINLINE_OK) {
      size_t first;
      size_t limit;
      size_t bytes;
      size_t total = 1, seen;
      GUNI_BreakOptions grapheme;
      bool soft = false;

      if (!is_word_cp(p->cps[c])) {
        c++;
        continue;
      }
      first = c;
      while (sp + 1 < p->span_count && span_cp[sp + 1] <= first) {
        sp++;
      }
      /* A word goes on across the edges of inline boxes, as far as the text is in the one language. */
      limit = p->length;
      for (size_t s = sp + 1; s < p->span_count; s++) {
        if (hyphenation_tag(p, s) != hyphenation_tag(p, sp)) {
          limit = span_cp[s];
          break;
        }
      }
      while (c < limit && (is_word_cp(p->cps[c]) || p->cps[c] == 0x00AD)) {
        soft = soft || p->cps[c] == 0x00AD;
        c++;
      }
      if (c - first < 2 || soft) {
        continue;
      }
      // The word's characters are its grapheme clusters; a point is limited by how many stand before and after it.
      memset(&grapheme, 0, sizeof grapheme);
      grapheme.kind = GUNI_BREAK_GRAPHEME;
      for (i = first + 1; i < c; i++) {
        if (p->cp_byte[i] > p->cp_byte[i - 1] && guni_break_at_codepoints(&grapheme, p->cps, p->length, i)) {
          total++;
        }
      }
      if (total < glayinline_lay_cp_rules(p, first)->hyphenate_limit_word) {
        continue;   // too short a word to hyphenate: the hyphenator is not asked
      }
      seen = 0;
      bytes = p->cp_byte[c] - p->cp_byte[first];
      if (bytes + 1 > allowed_cap) {
        a->free_fn(a->ctx, allowed);
        allowed_cap = bytes + 1;
        allowed = a->calloc_fn(a->ctx, allowed_cap, 1);
        if (!allowed) {
          r = glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
              "no memory for hyphenation");
          break;
        }
      }
      else {
        memset(allowed, 0, bytes + 1);
      }
      r = hy->points(hy->ctx, text + p->cp_byte[first], bytes,
          hyphenation_tag(p, sp), allowed);
      if (r != GLAYINLINE_OK) {
        break;
      }
      for (i = first + 1; i < c; i++) {
        const size_t k = p->cp_byte[i] - p->cp_byte[first];
        const size_t unit = unit_by_end[i];
        const GLAYINLINE_TextRules * rules = glayinline_lay_cp_rules(p, i - 1);

        if (p->cp_byte[i] > p->cp_byte[i - 1] && guni_break_at_codepoints(&grapheme, p->cps, p->length, i)) {
          const size_t before = ++seen;   // the clusters in front of this point

          if (before < rules->hyphenate_limit_before || total - before < rules->hyphenate_limit_after) {
            continue;
          }
        }
        if (rules->hyphens != GLAYINLINE_HYPHENS_AUTO || rules->word_break == GLAYINLINE_WORD_BREAK_BREAK_ALL) {
          continue;
        }
        if (p->cp_byte[i] > p->cp_byte[i - 1] && allowed[k]
            && unit != (size_t)-1 && !p->units[unit].hard
            && !p->units[unit].opportunity) {
          p->units[unit].opportunity = true;
          p->units[unit].hyphen = !glayinline_lay_is_ideographic(p->cps[i - 1]);
          any = any || p->units[unit].hyphen;
        }
      }
    }
  }
  a->free_fn(a->ctx, unit_by_end);
  a->free_fn(a->ctx, allowed);
  if (r != GLAYINLINE_OK || !any) {
    return r;
  }
  p->hyphen_width = a->calloc_fn(a->ctx, p->span_count, sizeof *p->hyphen_width);
  p->hyphen_part = a->calloc_fn(a->ctx, p->span_count, sizeof *p->hyphen_part);
  p->hyphen_cp = a->calloc_fn(a->ctx, p->span_count, sizeof *p->hyphen_cp);
  p->hyphen_face = a->calloc_fn(a->ctx, p->span_count, sizeof *p->hyphen_face);
  wanted = a->calloc_fn(a->ctx, p->span_count, sizeof *wanted);
  if (!p->hyphen_width || !p->hyphen_part || !p->hyphen_cp || !p->hyphen_face || !wanted) {
    a->free_fn(a->ctx, wanted);
    return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE, "no memory for hyphenation");
  }
  for (i = 0; i < p->unit_count; i++) {
    if (p->units[i].hyphen) {
      wanted[p->runs[p->units[i].run].span] = true;
    }
  }
  for (i = 0; i < p->span_count && r == GLAYINLINE_OK; i++) {
    PGlyph g[ELL_GLYPHS];
    size_t count = 0;
    GFNT_F26Dot6 width = 0;
    PRun run;

    if (!wanted[i]) {
      continue;
    }
    // U+2010 from the first face of the list that has it, else U+002D from the first that has that ("Hyphens: the hyphenate-character property" in the
    // pinned CSS Text 4 does not say which font, so the whole list is looked through), else U+002D in the first face.
    // A string of the span's own is set with the first face that has all of it, else the first.
    p->hyphen_cp[i] = 0x2D;
    p->hyphen_face[i] = 0;
    if (p->styles[i].hyphenate_character_given) {
      const LI_TextStyle * style = &p->styles[i];
      for (size_t k = 0; k < style->face_count; k++) {
        size_t c = 0;
        while (c < style->hyphenate_character_count
            && glayinline_lay_face_maps(style->faces[k], style->hyphenate_character[c])) c++;
        if (c == style->hyphenate_character_count) {
          p->hyphen_face[i] = k;
          break;
        }
      }
    }
    for (size_t k = 0; !p->styles[i].hyphenate_character_given && k < p->styles[i].face_count; k++) {
      if (glayinline_lay_face_maps(p->styles[i].faces[k], 0x2010)) {
        p->hyphen_cp[i] = 0x2010;
        p->hyphen_face[i] = k;
        break;
      }
    }
    for (size_t k = 0; !p->styles[i].hyphenate_character_given && p->hyphen_cp[i] == 0x2D
         && k < p->styles[i].face_count; k++) {
      if (glayinline_lay_face_maps(p->styles[i].faces[k], 0x2D)) {
        p->hyphen_face[i] = k;
        break;
      }
    }
    size_t length;
    const uint32_t * text = glayinline_lay_hyphen_text(p, i, &length);
    r = glayinline_lay_shape_string_face(p, i, p->hyphen_face[i], 0, text, length, g, &count, &width, &run,
        -1, -1, ELL_GLYPHS, error);
    p->hyphen_width[i] = width;
    p->hyphen_part[i] = (LI_Part)glayinline_lay_glyphs_part(g, count);
    if (count > p->hyphen_glyphs) {
      p->hyphen_glyphs = count;
    }
  }
  a->free_fn(a->ctx, wanted);
  return r;
}
