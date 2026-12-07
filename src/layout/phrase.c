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
#include "layout_internal.h"

#include <limits.h>
#include <stdint.h>

/*
 * Japanese `word-break: auto-phrase`: is there a phrase boundary before `boundary`?
 *
 * Chromium reads the boundaries from the text starting at the line's first character, so the same boundary can
 * differ between two line starts, and the model does the same: a linear score over the characters around the
 * boundary - singles at -3..+2, pairs at -2..0, triples at -3..0 - with a pad standing for anything before the line
 * start or after the end of the text. Above zero is a phrase boundary. The weights are learned from pinned
 * Chromium's own labels of first-party text (tools/layout/train_phrase_model.py, design.md).
 */

#define PHRASE_PAD 0x110000u

#include "phrase_model_ja.h"

static int32_t feature_weight(size_t table, const uint32_t * cps, size_t cp_count, size_t line_start,
    int64_t first, uint8_t width) {
  const uint64_t * keys = phrase_model_ja_keys[table];
  uint64_t key = 0;
  size_t low = 0, high = phrase_model_ja_counts[table];

  /* Three code points of 21 bits, the first highest; a window narrower than three leaves the rest zero. */
  for (uint8_t i = 0; i < 3; i++) {
    const int64_t at = first + i;

    key <<= 21;
    if (i < width) key |= at >= (int64_t)line_start && at < (int64_t)cp_count ? cps[at] : PHRASE_PAD;
  }
  while (low < high) {
    const size_t middle = low + (high - low) / 2;

    if (keys[middle] == key) return phrase_model_ja_weights[table][middle];
    if (keys[middle] < key) low = middle + 1;
    else high = middle;
  }
  return 0;
}

int32_t glayinline_phrase_japanese_boundary_score(const uint32_t * cps, size_t cp_count, size_t line_start,
    size_t boundary) {
  static const int offsets[13] = {-3, -2, -1, 0, 1, 2, -2, -1, 0, -3, -2, -1, 0};
  static const uint8_t widths[13] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 3, 3, 3};
  int64_t score = phrase_model_ja_bias;

  if (!cps || line_start >= boundary || boundary >= cp_count) {
    return INT32_MIN;
  }
  for (size_t table = 0; table < 13; table++) {
    score += feature_weight(table, cps, cp_count, line_start, (int64_t)boundary + offsets[table], widths[table]);
  }
  if (score > INT32_MAX) score = INT32_MAX;
  if (score < INT32_MIN) score = INT32_MIN;
  return (int32_t)score;
}
