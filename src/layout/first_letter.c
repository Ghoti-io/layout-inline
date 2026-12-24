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
 * The first-letter text of CSS `::first-letter` (css-pseudo-4, "Finding the First Letter").
 */

#include <ghoti.io/layout-inline/layout.h>
#include <ghoti.io/unicode/break.h>
#include <ghoti.io/unicode/char.h>
#include <ghoti.io/unicode/enums.h>
#include <ghoti.io/unicode/utf.h>

/* The typographic character unit (css-text-4, 1.4: a grapheme cluster) at byte `at`: where it ends, with its first code
   point, which classes it, in `*cp`; 0 for ill-formed UTF-8. White space is given as `ws` leaves it: a carriage return
   is a space, of itself where a line feed follows it, and so are a tab and a line feed where spaces alone are kept. */
static size_t unit_at(const char * s, size_t length, size_t at, GLAYINLINE_WhiteSpaceCollapse ws, uint32_t * cp) {
  bool valid = true;
  size_t end = at + guni_utf8_decode(s + at, length - at, cp, &valid);
  if (*cp == '\r' || (ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES && (*cp == '\t' || *cp == '\n'))) {
    *cp = ' ';
    return end;
  }
  while (valid && end < length && !guni_break_at(NULL, s, length, end)) {
    uint32_t more;
    end += guni_utf8_decode(s + end, length - end, &more, &valid);
  }
  return valid ? end : 0;
}

static bool collapses(uint32_t cp, GLAYINLINE_WhiteSpaceCollapse ws) {
  const bool all = ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE || ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD;
  return cp == '\n' ? all : (cp == ' ' || cp == '\t') && (all || ws == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS);
}

/* A typographic space of the pattern: Zs, but not U+3000 IDEOGRAPHIC SPACE. */
static bool typographic_space(uint32_t cp) {
  return cp != 0x3000 && (guni_general_category_mask(cp) & GUNI_GC_MASK(GUNI_GC_SPACE_SEPARATOR)) != 0;
}

/* Where the text whose letter ends at `at` ends: with the punctuation after it, other than opening punctuation and
   dashes, and the typographic spaces between, but no word separator (of css-text-4's the spaces are U+0020 and U+00A0,
   the others being punctuation). */
static size_t following(const char * s, size_t length, size_t at, GLAYINLINE_WhiteSpaceCollapse ws) {
  const uint32_t not_after = GUNI_GC_MASK(GUNI_GC_OPEN_PUNCTUATION) | GUNI_GC_MASK(GUNI_GC_DASH_PUNCTUATION);
  size_t end = at;
  while (at < length) {
    uint32_t cp;
    const size_t next = unit_at(s, length, at, ws, &cp);
    const uint32_t mask = next ? guni_general_category_mask(cp) : 0;
    if ((mask & GUNI_GC_MASK_P) && !(mask & not_after)) {
      end = next;
    }
    else if (!next || !typographic_space(cp) || cp == 0x20 || cp == 0xA0) {
      break;
    }
    at = next;
  }
  return end;
}

GLAYINLINE_FirstLetter glayinline_first_letter(const char * text, size_t length,
    GLAYINLINE_WhiteSpaceCollapse white_space, bool after_punctuation, bool dutch, size_t * start, size_t * end) {
  size_t at = 0, next = 0, from = 0;
  uint32_t cp = 0;
  bool punctuation = after_punctuation;
  *start = *end = 0;
  /* The pattern has spaces after punctuation; those before any are taken in as Chromium and Firefox take them. */
  while (!punctuation && at < length) {
    next = unit_at(text, length, at, white_space, &cp);
    if (!next || !(cp == '\t' || cp == '\n' || cp == '\f' || cp == 0x3000 || typographic_space(cp))) break;
    if (cp == '\n' && !collapses(cp, white_space)) return GLAYINLINE_FIRST_LETTER_NONE;
    /* The text begins again after what is no space of it, and after collapsible space that nothing of it is before. */
    if (cp == 0x3000 || cp == '\f' || (collapses(cp, white_space) && from == at)) from = next;
    at = next;
  }
  for (;; at = next) {
    if (at >= length) {
      if (!punctuation) return GLAYINLINE_FIRST_LETTER_BLANK;
      *start = from;
      *end = length;
      return GLAYINLINE_FIRST_LETTER_PUNCTUATION;
    }
    next = unit_at(text, length, at, white_space, &cp);
    if (!next) return GLAYINLINE_FIRST_LETTER_NONE;
    const uint32_t mask = guni_general_category_mask(cp);
    if (mask & (GUNI_GC_MASK_L | GUNI_GC_MASK_N | GUNI_GC_MASK_S)) break;
    if (mask & GUNI_GC_MASK_P) punctuation = true;
    else if (!punctuation || !(typographic_space(cp) || collapses(cp, white_space))) return GLAYINLINE_FIRST_LETTER_NONE;
  }
  at = next;
  if (dutch && at < length && (cp == 'i' || cp == 'I' || cp == 0xED || cp == 0xCD)) {
    uint32_t j = 0;
    next = unit_at(text, length, at, white_space, &j);
    if (next && j == (cp == 'i' || cp == 0xED ? (uint32_t)'j' : (uint32_t)'J')) at = next;
  }
  *start = from;
  *end = following(text, length, at, white_space);
  return GLAYINLINE_FIRST_LETTER_TEXT;
}
