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
 * Paragraph creation for tests whose lengths are in 1/64 pixel.
 *
 * Most of the unit tests, and the fuzz harness, were written when the API took
 * 26.6 pixels, and their sizes, widths and expected positions are still
 * numbers of 1/64 pixel. The API now takes any unit, and what
 * reads a length as CSS pixels (whole-pixel half-leading, the skip-ink
 * clearance, the Japanese phrase model's width buckets) is told how large the
 * caller's unit is by GLAYINLINE_ParagraphOptions::css_px_per_unit. These
 * tests say 1/64, unless a test sets the option itself.
 *
 * Its own header, with no gtest in it, so the fuzz harness can use it too.
 */

#ifndef GHOTI_IO_GLAYINLINE_TEST_SIXTY_FOURTHS_H
#define GHOTI_IO_GLAYINLINE_TEST_SIXTY_FOURTHS_H

#include <cstddef>

#include <ghoti.io/layout-inline/layout.h>

namespace glayinlinetest {

/** glayinline_paragraph_create(), with css_px_per_unit 1/64 unless @p options sets it. */
inline GLAYINLINE_Result create_in_64ths(const char * text, size_t length, const GLAYINLINE_TextSpan * spans,
    size_t span_count, const GLAYINLINE_ParagraphOptions * options, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_Paragraph ** out, GLAYINLINE_Error * error) {
  GLAYINLINE_ParagraphOptions copy = options ? *options : GLAYINLINE_ParagraphOptions{};
  if (copy.css_px_per_unit == 0) {
    copy.css_px_per_unit = 1.0 / 64;
  }
  return glayinline_paragraph_create(text, length, spans, span_count, &copy, allocator, out, error);
}

} // namespace glayinlinetest

#endif
