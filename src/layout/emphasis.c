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
 * Which typographic character units take an emphasis mark (CSS Text
 * Decoration 4, `text-emphasis-style`). One rule for the paragraph's
 * emphasis annotations and for any caller that draws the marks itself.
 */

#include "engine.h"
#include <ghoti.io/unicode/char.h>
#include <ghoti.io/unicode/norm.h>

/* The punctuation that NFKD-normalizes to one of these is a symbol, and is marked. */
static const uint32_t kMarkedPunctuation[] = {
  0x0023, 0x0025, 0x2030, 0x2031, 0x066A, 0x0609, 0x060A, 0x0026,
  0x204A, 0x0040, 0x00A7, 0x00B6, 0x204B, 0x2053, 0x303D,
};

static bool is_marked_punctuation(uint32_t cp) {
  uint32_t nfkd[32];
  size_t n = 0, i;

  if (guni_decompose(cp, true, nfkd, sizeof nfkd / sizeof nfkd[0], &n) != GUNI_OK
      || n != 1) {
    nfkd[0] = cp;
    n = 1;
  }
  for (i = 0; i < sizeof kMarkedPunctuation / sizeof kMarkedPunctuation[0]; i++) {
    if (nfkd[0] == kMarkedPunctuation[i]) {
      return true;
    }
  }
  return false;
}

bool glayinline_engine_emphasis_marks_unit(const uint32_t * codepoints, size_t count, unsigned skip) {
  bool symbol = false, punctuation = false;
  GUNI_EastAsianWidth width;

  if (!codepoints || count == 0) {
    return false;
  }
  if (!skip) {
    skip = GLAYINLINE_EMPHASIS_SKIP_SPACES | GLAYINLINE_EMPHASIS_SKIP_PUNCTUATION;
  }
  switch (guni_general_category(codepoints[0])) {
  case GUNI_GC_ZS:
  case GUNI_GC_ZL:
  case GUNI_GC_ZP:
    // "emphasis marks are drawn for a space that combines with any combining characters"
    if ((skip & GLAYINLINE_EMPHASIS_SKIP_SPACES) && count == 1) return false;
    break;
  case GUNI_GC_PC:
  case GUNI_GC_PD:
  case GUNI_GC_PS:
  case GUNI_GC_PE:
  case GUNI_GC_PI:
  case GUNI_GC_PF:
  case GUNI_GC_PO:
    symbol = is_marked_punctuation(codepoints[0]);
    punctuation = !symbol;
    break;
  case GUNI_GC_SM:
  case GUNI_GC_SC:
  case GUNI_GC_SK:
  case GUNI_GC_SO:
    symbol = true;
    break;
  case GUNI_GC_CC:
  case GUNI_GC_CF:
  case GUNI_GC_CN:
    // Skipped "regardless of the value of this property".
    return false;
  default:
    break;
  }
  if ((punctuation && (skip & GLAYINLINE_EMPHASIS_SKIP_PUNCTUATION)) || (symbol && (skip & GLAYINLINE_EMPHASIS_SKIP_SYMBOLS))) {
    return false;
  }
  width = guni_east_asian_width(codepoints[0]);
  return !(skip & GLAYINLINE_EMPHASIS_SKIP_NARROW) || width == GUNI_EAW_FULLWIDTH || width == GUNI_EAW_WIDE;
}
