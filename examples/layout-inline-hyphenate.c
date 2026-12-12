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
 * Hyphenate the words of a list with TeX patterns, for the differential against TeX itself.
 *
 * Usage: layout-inline-hyphenate PATTERNS [EXCEPTIONS] < words
 *
 * PATTERNS is a TeX hyphenation project `hyph-xx.pat.txt`, EXCEPTIONS a `hyph-xx.hyp.txt`. Each line of the input is one
 * word; each is printed with a hyphen at every place the patterns allow, however close to a word's ends.
 */

#include <ghoti.io/layout-inline/layout.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char * slurp(const char * path, size_t * length) {
  FILE * f = fopen(path, "rb");
  char * data = NULL;
  size_t size = 0, cap = 0;

  if (!f) {
    return NULL;
  }
  for (;;) {
    char * grown;
    size_t got;

    if (size == cap) {
      cap = cap ? cap * 2 : 65536;
      grown = realloc(data, cap);
      if (!grown) {
        free(data);
        fclose(f);
        return NULL;
      }
      data = grown;
    }
    got = fread(data + size, 1, cap - size, f);
    if (!got) {
      break;
    }
    size += got;
  }
  fclose(f);
  *length = size;
  return data ? data : malloc(1);
}

int main(int argc, char ** argv) {
  if (argc == 1) {   // run bare: nothing to do, which is a skip and not a failure
    fprintf(stderr, "usage: %s PATTERNS [EXCEPTIONS] < words\n", argv[0]);
    return 77;
  }
  GLAYINLINE_PatternHyphenator * h = NULL;
  GLAYINLINE_Error error;
  char * patterns, * exceptions = NULL;
  size_t patterns_length = 0, exceptions_length = 0;
  char line[8192];
  uint8_t allowed[8193];

  if (argc < 2 || argc > 3) {
    fprintf(stderr, "usage: %s PATTERNS [EXCEPTIONS] < words\n", argv[0]);
    return 2;
  }
  patterns = slurp(argv[1], &patterns_length);
  if (!patterns || (argc == 3 && !(exceptions = slurp(argv[2], &exceptions_length)))) {
    fprintf(stderr, "%s: cannot read a pattern file\n", argv[0]);
    return 2;
  }
  if (glayinline_pattern_hyphenator_create(patterns, patterns_length, exceptions, exceptions_length, NULL, &h, &error)
      != GLAYINLINE_OK) {
    fprintf(stderr, "%s: %s\n", argv[0], error.message ? error.message : "cannot build the hyphenator");
    return 2;
  }
  while (fgets(line, sizeof line, stdin)) {
    const size_t length = strcspn(line, "\r\n");

    memset(allowed, 0, length + 1);
    if (glayinline_pattern_hyphenator_points(h, line, length, 0, allowed) != GLAYINLINE_OK) {
      fprintf(stderr, "%s: out of memory\n", argv[0]);
      return 2;
    }
    for (size_t i = 0; i < length; i++) {
      if (i && allowed[i]) {
        putchar('-');
      }
      putchar(line[i]);
    }
    putchar('\n');
  }
  glayinline_pattern_hyphenator_free(h);
  free(patterns);
  free(exceptions);
  return 0;
}
