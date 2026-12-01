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
 * The diagnostic every failing function writes (core.h), and the two ways a failure that began
 * in font or in a nested paragraph is carried into one (layout_internal.h).
 */

#include <ghoti.io/layout-inline/core.h>
#include "../layout/layout_internal.h"

void glayinline_error_clear(GLAYINLINE_Error * error) {
  if (error) {
    *error = (GLAYINLINE_Error) {.result = GLAYINLINE_OK, .glyph = GFNT_GLYPH_NONE};
    gfnt_error_clear(&error->font);
  }
}

GLAYINLINE_Result glayinline_error_set(GLAYINLINE_Error * error, GLAYINLINE_Result result,
    size_t offset, uint32_t glyph, const char * message) {
  if (error) {
    glayinline_error_clear(error);
    error->result = result;
    error->offset = offset;
    error->glyph = glyph;
    error->message = message;
  }
  return result;
}

GLAYINLINE_Result glayinline_error_dump(const GLAYINLINE_Error * error, FILE * out) {
  if (!error || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (fprintf(out, "%s", glayinline_result_string(error->result)) < 0
      || (error->message && fprintf(out, ": %s", error->message) < 0)
      || fprintf(out, " (byte %zu", error->offset) < 0
      || (error->glyph != GFNT_GLYPH_NONE && fprintf(out, ", glyph %u", (unsigned)error->glyph) < 0)
      || fprintf(out, ")") < 0) {
    return GLAYINLINE_ERR_IO;
  }
  if (error->font.result != GFNT_OK) {
    if (fprintf(out, "; font: ") < 0 || gfnt_error_dump(&error->font, out) != GFNT_OK) {
      return GLAYINLINE_ERR_IO;
    }
    return GLAYINLINE_OK;
  }
  return fprintf(out, "\n") < 0 ? GLAYINLINE_ERR_IO : GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_lay_result_of_font(GFNT_Result result) {
  switch (result) {
  case GFNT_OK:
    return GLAYINLINE_OK;
  case GFNT_ERR_IO:
    return GLAYINLINE_ERR_IO;
  case GFNT_ERR_FORMAT:
    return GLAYINLINE_ERR_FORMAT;
  case GFNT_ERR_UNSUPPORTED:
    return GLAYINLINE_ERR_UNSUPPORTED;
  case GFNT_ERR_LIMIT:
    return GLAYINLINE_ERR_LIMIT;
  case GFNT_ERR_CORRUPT:
    return GLAYINLINE_ERR_CORRUPT;
  case GFNT_ERR_OOM:
    return GLAYINLINE_ERR_OOM;
  case GFNT_ERR_INVALID:
    return GLAYINLINE_ERR_INVALID;
  case GFNT_ERR_INTERNAL:
  case GFNT_RESULT_COUNT:
    break;
  }
  return GLAYINLINE_ERR_INTERNAL;
}

GLAYINLINE_Result glayinline_lay_error_font(GLAYINLINE_Error * error, GFNT_Result result,
    const GFNT_Error * font_error, size_t offset, const char * message) {
  GLAYINLINE_Result mapped = glayinline_lay_result_of_font(result);

  if (error) {
    glayinline_error_set(error, mapped, offset,
        font_error && font_error->result != GFNT_OK ? font_error->glyph : GFNT_GLYPH_NONE, message);
    if (font_error) {
      error->font = *font_error;
    }
  }
  return mapped;
}

GLAYINLINE_Result glayinline_lay_error_nested(GLAYINLINE_Error * error, GLAYINLINE_Result result,
    const GLAYINLINE_Error * child, size_t offset, const char * message) {
  if (error) {
    glayinline_error_set(error, result, offset, child ? child->glyph : GFNT_GLYPH_NONE, message);
    if (child) {
      error->font = child->font;
    }
  }
  return result;
}
