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
 * The index of a paragraph's annotations (src/layout/annotation_index.c), held to a look at every one of them.
 */

#include "test_helpers.h"

extern "C" {
#include "../../src/layout/layout_internal.h"
}

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <vector>

namespace {

// `count` annotations over a paragraph of `units` units of one character each, about one in four of them emphasis marks and
// many over the same base as another.
std::vector<PAnnotation> annotations(std::mt19937 & rng, size_t count, size_t units) {
  std::vector<PAnnotation> out(count);
  for (size_t i = 0; i < count; i++) {
    PAnnotation & a = out[i];
    a.descriptor.kind = rng() % 4 ? GLAYINLINE_ANNOTATION_RUBY : GLAYINLINE_ANNOTATION_EMPHASIS;
    const size_t start = rng() % units;
    a.unit_start = i && rng() % 3 == 0 ? out[i - 1].unit_start : start;
    a.unit_end = a.unit_start + 1 + rng() % std::min<size_t>(rng() % 8 ? 4 : units, units - a.unit_start);
    a.cp_start = a.unit_start;
    a.cp_end = a.unit_end;
  }
  return out;
}

struct Index {
  LI_Paragraph p{};
  explicit Index(std::vector<PAnnotation> & all) {
    p.allocator = glayinline_allocator_default();
    p.annotations = all.data();
    p.annotation_count = all.size();
  }
  Index(const Index &) = delete;
  Index & operator=(const Index &) = delete;
  ~Index() {
    p.allocator->free_fn(p.allocator->ctx, p.annotation_order);
    p.allocator->free_fn(p.allocator->ctx, p.annotation_ends);
  }
};

} // namespace

TEST(AnnotationIndex, FindsWhatALookAtEveryOneDoes) {
  std::mt19937 rng(7);
  size_t found = 0;
  for (int round = 0; round < 300; round++) {
    const size_t units = 1 + rng() % 40, count = 1 + rng() % 40;
    std::vector<PAnnotation> all = annotations(rng, count, units);
    Index x(all);
    ASSERT_EQ(glayinline_lay_index_annotations(&x.p), GLAYINLINE_OK);
    for (size_t lo = 0; lo <= units; lo++) {
      for (size_t hi = lo; hi <= units; hi++) {
        std::vector<size_t> want, got;
        for (size_t i = 0; i < count; i++) {
          if (all[i].unit_start <= hi && all[i].unit_end >= lo) {
            want.push_back(i);
          }
        }
        std::stable_sort(want.begin(), want.end(), [&](size_t a, size_t b) {
          return all[a].unit_start != all[b].unit_start ? all[a].unit_start < all[b].unit_start : all[a].cp_end < all[b].cp_end;
        });
        for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(&x.p, k, lo, hi, &i)) != 0;) {
          got.push_back(i);
        }
        ASSERT_EQ(got, want) << "round " << round << ", units " << lo << " to " << hi;
        found += got.size();
      }
    }
    for (size_t i = 0; i < count; i++) {
      std::vector<size_t> want{i}, got;
      if (all[i].descriptor.kind == GLAYINLINE_ANNOTATION_RUBY) {
        want.clear();
        for (size_t j = 0; j < count; j++) {
          if (all[j].descriptor.kind == GLAYINLINE_ANNOTATION_RUBY && all[j].cp_start == all[i].cp_start &&
              all[j].cp_end == all[i].cp_end) {
            want.push_back(j);
          }
        }
      }
      for (size_t j = all[i].base_head; j != SIZE_MAX; j = all[j].base_next) {
        got.push_back(j);
      }
      ASSERT_EQ(got, want) << "round " << round << ", annotation " << i;
    }
  }
  EXPECT_GT(found, 100000u);
}

TEST(AnnotationIndex, NoneAtAll) {
  std::vector<PAnnotation> none;
  Index x(none);
  size_t i = 0;
  ASSERT_EQ(glayinline_lay_index_annotations(&x.p), GLAYINLINE_OK);
  EXPECT_EQ(glayinline_lay_next_annotation(&x.p, 0, 0, SIZE_MAX, &i), 0u);
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
