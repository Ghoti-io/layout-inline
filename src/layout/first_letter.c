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
 * Which text is a paragraph's first letter (CSS `::first-letter`).
 */

#include "engine.h"
#include <ghoti.io/unicode/break.h>
#include <ghoti.io/unicode/char.h>
#include <ghoti.io/unicode/enums.h>
#include <ghoti.io/unicode/utf.h>
#include "layout_internal.h"

/** The code point at @p pos: its length in bytes, 0 at the end; false for ill-formed bytes. */
static bool decode_at(const char * text, size_t length, size_t pos, uint32_t * cp, size_t * bytes) {
  bool valid = true;

  *bytes = guni_utf8_decode(text + pos, length - pos, cp, &valid);
  return valid;
}

static bool is_punctuation(uint32_t cp) {
  return (guni_general_category_mask(cp) & GUNI_GC_MASK_P) != 0;
}

/** A space that the text goes over on its way to the letter: U+0009 and the space separators. */
static bool is_skipped_space(uint32_t cp) {
  return cp == 0x09 || (guni_general_category_mask(cp) & GUNI_GC_MASK(GUNI_GC_SPACE_SEPARATOR)) != 0;
}

/** What ends the search for a letter: a segment break, or a control, format, unassigned, private or surrogate code point. */
static bool ends_search(uint32_t cp) {
  // The segment breaks U+000A, U+000D and U+0085 are controls.
  return (guni_general_category_mask(cp) & (GUNI_GC_MASK_C | GUNI_GC_MASK(GUNI_GC_LINE_SEPARATOR)
                                            | GUNI_GC_MASK(GUNI_GC_PARAGRAPH_SEPARATOR))) != 0;
}

static GLAYINLINE_Result first_letter_length_inner(const char * text, size_t length, size_t * out,
    GLAYINLINE_Error * error) {
  size_t pos = 0, bytes = 0, end;
  uint32_t cp = 0;

  glayinline_error_clear(error);
  if (!out || (!text && length)) {
    return GLAYINLINE_ERR_INVALID;
  }
  // Spaces and punctuation before the letter belong with it.
  for (;;) {
    if (pos >= length) {
      *out = 0;
      return GLAYINLINE_OK;
    }
    if (!decode_at(text, length, pos, &cp, &bytes)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, pos, GFNT_GLYPH_NONE, "the text is not valid UTF-8");
    }
    if (is_skipped_space(cp) || is_punctuation(cp)) {
      pos += bytes;
      continue;
    }
    if (ends_search(cp)) {
      *out = 0;
      return GLAYINLINE_OK;
    }
    break;
  }
  // The letter is one grapheme cluster.
  end = pos + bytes;
  while (end < length && !guni_break_at(NULL, text, length, end)) {
    if (!decode_at(text, length, end, &cp, &bytes)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, end, GFNT_GLYPH_NONE, "the text is not valid UTF-8");
    }
    end += bytes;
  }
  // Punctuation straight after it belongs too.
  while (end < length) {
    if (!decode_at(text, length, end, &cp, &bytes)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, end, GFNT_GLYPH_NONE, "the text is not valid UTF-8");
    }
    if (!is_punctuation(cp)) {
      break;
    }
    end += bytes;
  }
  *out = end;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_first_letter_length(const char * text, size_t length, size_t * out,
    GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, first_letter_length_inner(text, length, out, &found), &found);
}
