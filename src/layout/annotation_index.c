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
 * Which annotations are over a stretch of a paragraph, which are over the same base, and which units a range is in.
 *
 * A line asks for its annotations many times: at every unit, for every one of them. Going through all the paragraph's
 * each time would make a paragraph of ruby cost the square of its length.
 */

#include "layout_internal.h"

#include <stdlib.h>

/** An annotation's place in the index: by where it begins, those over one base together and in their own order. */
typedef struct {
  size_t unit_start, cp_start, cp_end, index;
} IndexKey;

static int key_order(const void * x, const void * y) {
  const IndexKey * a = x, * b = y;
  if (a->unit_start != b->unit_start) return a->unit_start < b->unit_start ? -1 : 1;
  if (a->cp_start != b->cp_start) return a->cp_start < b->cp_start ? -1 : 1;
  if (a->cp_end != b->cp_end) return a->cp_end < b->cp_end ? -1 : 1;
  return a->index < b->index ? -1 : a->index > b->index;
}

GLAYINLINE_Result glayinline_lay_index_annotations(LI_Paragraph * p) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  const size_t count = p->annotation_count;
  size_t leaves = 1, last = SIZE_MAX;

  if (!count) return GLAYINLINE_OK;
  while (leaves < count) leaves *= 2;   /* no more than twice the count, whose records are larger than a key */
  IndexKey * keys = allocator->calloc_fn(allocator->ctx, count, sizeof *keys);
  p->annotation_order = allocator->calloc_fn(allocator->ctx, count, sizeof *p->annotation_order);
  p->annotation_ends = allocator->calloc_fn(allocator->ctx, 2 * leaves, sizeof *p->annotation_ends);
  if (!keys || !p->annotation_order || !p->annotation_ends) {
    allocator->free_fn(allocator->ctx, keys);
    return GLAYINLINE_ERR_OOM;
  }
  p->annotation_leaves = leaves;
  for (size_t i = 0; i < count; i++) {
    const PAnnotation * a = &p->annotations[i];
    keys[i] = (IndexKey){a->unit_start, a->cp_start, a->cp_end, i};
  }
  if (count > 1) {
    qsort(keys, count, sizeof *keys, key_order);
  }
  for (size_t k = 0; k < count; k++) {
    PAnnotation * a = &p->annotations[keys[k].index];
    p->annotation_order[k] = keys[k].index;
    p->annotation_ends[leaves + k] = a->unit_end + 1;   /* 0 where there is none */
    a->base_head = keys[k].index;
    a->base_next = SIZE_MAX;
    if (a->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY) continue;
    if (last != SIZE_MAX && p->annotations[last].cp_start == a->cp_start && p->annotations[last].cp_end == a->cp_end) {
      p->annotations[last].base_next = keys[k].index;
      a->base_head = p->annotations[last].base_head;
    }
    last = keys[k].index;
  }
  for (size_t node = leaves; node-- > 1;) {
    const size_t l = p->annotation_ends[2 * node], r = p->annotation_ends[2 * node + 1];
    p->annotation_ends[node] = l > r ? l : r;
  }
  allocator->free_fn(allocator->ctx, keys);
  return GLAYINLINE_OK;
}

size_t glayinline_lay_next_annotation(const LI_Paragraph * p, size_t at, size_t lo, size_t hi, size_t * index) {
  const size_t * ends = p->annotation_ends;
  size_t node;

  if (at >= p->annotation_count) return 0;
  /* The first at or after `at` that ends no earlier than `lo`. */
  for (node = p->annotation_leaves + at; ends[node] <= lo; node++) {
    while (node & 1) node /= 2;
    if (!node) return 0;
  }
  while (node < p->annotation_leaves) {
    node *= 2;
    if (ends[node] <= lo) node++;
  }
  *index = p->annotation_order[node - p->annotation_leaves];
  return p->annotations[*index].unit_start <= hi ? node - p->annotation_leaves + 1 : 0;
}

void glayinline_lay_units_of(const LI_Paragraph * p, size_t start, size_t end, size_t * lo, size_t * hi) {
  size_t from = 0, to = p->unit_count;
  while (from < to) {
    const size_t mid = from + (to - from) / 2;
    if (p->cp_byte[p->units[mid].cp_end] <= start) from = mid + 1;
    else to = mid;
  }
  *lo = from;
  for (to = p->unit_count; from < to;) {
    const size_t mid = from + (to - from) / 2;
    if (p->cp_byte[p->units[mid].cp_start] < end) from = mid + 1;
    else to = mid;
  }
  *hi = from;
}
