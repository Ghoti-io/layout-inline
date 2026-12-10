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
 * The lines of one forced-break group that are the most even: the optimum of the balance objective over every way to
 * break the group into the lines it already has, found by dynamic programming.
 *
 * The objective is the variance of the line widths, last line included. It is what the pinned Chromium does: over 575
 * random paragraphs with the greedy line count between two and six, the variance optimum is the browser's own breaking in
 * 565 and the narrowest measure that keeps the line count, broken greedily, in 416. Where two breakings are equally
 * even the earlier lines are the longer, as the browsers' are (26 equal words in four lines are 7, 7, 6, 6).
 */

#include <stdint.h>
#include "layout_internal.h"

#define BALANCE_MEASURE_LIMIT 400000u

/* Widths are below 2^31, and ten squares of a quarter of one stay inside uint64_t. */
static uint64_t balance_term(int64_t width, int64_t target) {
  int64_t delta = (width >> 2) - (target >> 2);
  if (delta < 0) delta = -delta;
  return (uint64_t)delta * (uint64_t)delta;
}

/**
 * Breaks the group [group_start, group_end) into exactly @p line_count lines, as evenly as the objective says, and writes
 * the line starts (and whether each line ends at a hyphenation point) over @p starts and @p hyphened, which hold the
 * greedy lines on entry. Returns false and leaves them untouched when a line does not fit its place, when the search
 * costs more than its budget, or on no memory.
 */
bool glayinline_lay_balance_optimum(const LI_Paragraph * p, size_t group_start, size_t group_end, size_t line_count,
    size_t run_before, bool ends_paragraph, BalanceFits fits, void * ctx, size_t * starts, bool * hyphened) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  /* hyphenate-limit-lines as an allowance: how many more lines may end at hyphenation points, at most the group's lines
   * (more never binds within it), and all of them where there is no limit. A line that does not end at one restores it. */
  const bool limited = p->options.hyphenate_limit_lines_given;
  const size_t full = limited && p->options.hyphenate_limit_lines < line_count ? p->options.hyphenate_limit_lines
      : line_count;
  const size_t states = line_count + 1;
  size_t allowance0 = full;
  size_t point_count = 1, measures = 0;
  size_t * point = NULL, * choice = NULL, * best_starts = NULL;
  uint64_t * cost = NULL;
  bool * best_hyphened = NULL;
  bool ok = false;
  int64_t greedy_total = 0, target;

  if (line_count < 2 || group_end <= group_start) return false;
  if (limited) {
    const size_t limit = p->options.hyphenate_limit_lines;
    const size_t left = run_before >= limit ? 0 : limit - run_before;
    allowance0 = left < line_count ? left : line_count;
  }
  for (size_t i = group_start; i + 1 < group_end; i++) point_count += p->units[i].opportunity ? 1 : 0;
  point_count++;
  point = allocator->calloc_fn(allocator->ctx, point_count, sizeof *point);
  cost = allocator->calloc_fn(allocator->ctx, point_count * (line_count + 1) * states, sizeof *cost);
  choice = allocator->calloc_fn(allocator->ctx, point_count * (line_count + 1) * states, sizeof *choice);
  best_starts = allocator->calloc_fn(allocator->ctx, line_count + 1, sizeof *best_starts);
  best_hyphened = allocator->calloc_fn(allocator->ctx, line_count, sizeof *best_hyphened);
  if (!point || !cost || !choice || !best_starts || !best_hyphened) goto done;
  point[0] = group_start;
  {
    size_t n = 1;
    for (size_t i = group_start; i + 1 < group_end; i++) if (p->units[i].opportunity) point[n++] = i + 1;
    point[n++] = group_end;
  }
  /* The greedy lines are the first candidate: they set the target width and the scale. */
  for (size_t l = 0; l < line_count; l++) {
    int64_t width;
    const size_t end = l + 1 < line_count ? starts[l + 1] : group_end;
    if (fits(ctx, l, starts[l], end, l + 1 < line_count && hyphened[l], &width) != BALANCE_FITS) goto done;
    greedy_total += width;
  }
  target = greedy_total / (int64_t)line_count;
#define AT(l, i, a) ((((l) * point_count) + (i)) * states + (a))
  {
    const uint64_t none = UINT64_MAX;
    const bool last_whole = ends_paragraph && p->options.hyphenate_limit_last == GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS;

    /* cost[AT(l, i, a)]: the least cost of laying the rest from point i in l more lines with allowance a. */
    for (size_t i = 0; i < point_count; i++) {
      for (size_t a = 0; a < states; a++) cost[AT(0, i, a)] = point[i] == group_end ? 0 : none;
    }
    for (size_t l = 1; l <= line_count; l++) {
      const size_t slot = line_count - l;
      for (size_t i = 0; i < point_count; i++) {
        for (size_t a = 0; a < states; a++) cost[AT(l, i, a)] = none;
        if (point[i] >= group_end) continue;
        uint32_t line_min = UINT32_MAX;
        for (size_t j = i + 1; j < point_count; j++) {
          int64_t width;
          const bool last = l == 1;
          const bool hyphen = !last && p->units[point[j] - 1].hyphen;
          BalanceVerdict verdict;
          /* Only the last line reaches the end of the group, and it must. The cost table says the same (no cost from
           * a middle line to the end, none from the last line to anywhere else); this skips the measuring of such lines,
           * and removing it changes no result. */
          /* wrap-*: avoid: not past an opportunity of lower rank on the same line. */
          if (glayinline_lay_break_avoided(p->units, p->unit_count, point[j], &line_min)) continue;
          if (last != (point[j] == group_end)) continue;
          /* The last full line of the paragraph does not end at a hyphenation point (`hyphenate-limit-last: always`). */
          if (hyphen && last_whole && l == 2) continue;
          if (++measures > BALANCE_MEASURE_LIMIT) goto done;
          verdict = fits(ctx, slot, point[i], point[j], hyphen, &width);
          if (verdict == BALANCE_TOO_WIDE) break;  /* A longer line only has more in it. */
          if (verdict != BALANCE_FITS) continue;
          const uint64_t term = balance_term(width, target);
          for (size_t a = 0; a < states; a++) {
            if (hyphen && a == 0) continue;
            const size_t next = hyphen ? a - 1 : full;
            const uint64_t rest = cost[AT(l - 1, j, next)];
            if (rest == none) continue;
            /* Equal: the later end, so that the earlier lines are the longer. */
            if (term + rest <= cost[AT(l, i, a)] || cost[AT(l, i, a)] == none) {
              cost[AT(l, i, a)] = term + rest;
              choice[AT(l, i, a)] = j;
            }
          }
        }
      }
    }
    if (cost[AT(line_count, 0, allowance0)] == none) goto done;
    {
      size_t i = 0, a = allowance0;
      for (size_t l = line_count; l >= 1; l--) {
        const size_t j = choice[AT(l, i, a)];
        int64_t width;
        const bool last = l == 1;
        best_starts[line_count - l] = point[i];
        best_hyphened[line_count - l] = !last && p->units[point[j] - 1].hyphen;
        if (fits(ctx, line_count - l, point[i], point[j], best_hyphened[line_count - l], &width) != BALANCE_FITS) goto done;
        a = best_hyphened[line_count - l] ? a - 1 : full;
        i = j;
      }
    }
  }
#undef AT
  for (size_t l = 0; l < line_count; l++) {
    starts[l] = best_starts[l];
    hyphened[l] = best_hyphened[l];
  }
  ok = true;
done:
  allocator->free_fn(allocator->ctx, point);
  allocator->free_fn(allocator->ctx, cost);
  allocator->free_fn(allocator->ctx, choice);
  allocator->free_fn(allocator->ctx, best_starts);
  allocator->free_fn(allocator->ctx, best_hyphened);
  return ok;
}
