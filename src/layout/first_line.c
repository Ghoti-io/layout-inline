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
 * Where a `::first-line` may stop: the byte candidates of glayinline_first_line_stop(), which are the break opportunities of
 * the first-line paragraph that the ordinary paragraph can be resumed at.
 */

#include "engine.h"
#include "layout_internal.h"

GLAYINLINE_Result glayinline_engine_first_line_candidates(const LI_Paragraph * first, const LI_Paragraph * ordinary,
    size_t greedy_stop, size_t * out, size_t capacity, size_t * count, bool * decided, GLAYINLINE_Error * error) {
  size_t found = 0, k = 0;

  *count = 0;
  *decided = true;
  if (!first || !ordinary || !out || !capacity) return GLAYINLINE_ERR_INVALID;
  if (first->cp_byte[first->length] != ordinary->cp_byte[ordinary->length]) {
    return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, 0, GFNT_GLYPH_NONE,
        "the two paragraphs are not the same text");
  }
  if (ordinary->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_BALANCE
      && ordinary->options.text_wrap_style != GLAYINLINE_TEXT_WRAP_PRETTY) {
    return GLAYINLINE_OK;
  }
  if (greedy_stop >= first->cp_byte[first->length]) return GLAYINLINE_OK;
  for (size_t u = 1; u < first->unit_count; u++) {
    const size_t byte = first->cp_byte[first->units[u].cp_start];

    if (byte > greedy_stop) break;
    while (k < ordinary->unit_count && ordinary->cp_byte[ordinary->units[k].cp_start] < byte) k++;
    if (k >= ordinary->unit_count || ordinary->cp_byte[ordinary->units[k].cp_start] != byte) continue;
    if (!first->units[u - 1].opportunity && !first->units[u - 1].hard) continue;
    // The nearest to the greedy stop are kept: a line much shorter than the room is not where the balance goes.
    if (found == capacity) {
      for (size_t i = 1; i < capacity; i++) out[i - 1] = out[i];
      found--;
    }
    out[found++] = byte;
  }
  *count = found;
  *decided = found < 2;
  return GLAYINLINE_OK;
}
