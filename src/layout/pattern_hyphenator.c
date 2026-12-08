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
 * Liang's pattern hyphenation (the algorithm of TeX), over the pattern and exception files of the TeX hyphenation
 * project's plain-text form: a hyphenator a caller builds from a language's data.
 */

#include "engine.h"
#include <ghoti.io/unicode/case.h>
#include <ghoti.io/unicode/utf.h>
#include <string.h>
#include "layout_internal.h"

/** The longest word the patterns are applied to, in characters; a longer one has no points. */
#define WORD_MAX 4096

typedef struct {
  size_t key;     /* offset of the key's characters in `keys`, or SIZE_MAX for an empty slot */
  size_t vals;    /* offset of its len + 1 values in `values` */
  uint32_t len;   /* characters */
} Entry;

typedef struct {
  Entry * slots;
  size_t capacity;   /* a power of two, or 0 */
  size_t count;
} Table;

struct GLAYINLINE_PatternHyphenator {
  const GLAYINLINE_Allocator * allocator;
  uint32_t * keys;
  size_t key_count, key_cap;
  uint8_t * values;
  size_t value_count, value_cap;
  Table patterns, exceptions;
  uint32_t longest;   /* the longest pattern, in characters, '.' included */
};

#define EMPTY ((size_t)-1)

static uint64_t hash_of(const uint32_t * c, size_t n) {
  uint64_t h = 1469598103934665603ULL;

  for (size_t i = 0; i < n; i++) {
    h ^= c[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static void * grow(const GLAYINLINE_Allocator * a, void * old, size_t * cap, size_t need, size_t unit) {
  size_t next = *cap ? *cap : 256;
  void * p;

  if (need <= *cap) return old;
  while (next < need) {
    if (next > SIZE_MAX / 2 / unit) return NULL;
    next *= 2;
  }
  p = a->realloc_fn(a->ctx, old, next * unit);
  if (!p) return NULL;
  *cap = next;
  return p;
}

/** Find a key's entry, or the empty slot it belongs in. */
static Entry * find(const struct GLAYINLINE_PatternHyphenator * h, const Table * t, const uint32_t * c, size_t n) {
  size_t i = (size_t)(hash_of(c, n) & (t->capacity - 1));

  for (;;) {
    Entry * e = &t->slots[i];

    if (e->key == EMPTY) return e;
    if (e->len == n && memcmp(&h->keys[e->key], c, n * sizeof *c) == 0) return e;
    i = (i + 1) & (t->capacity - 1);
  }
}

/** Make the table big enough for one more entry (at most half full) and rehash. */
static bool reserve(struct GLAYINLINE_PatternHyphenator * h, Table * t) {
  const GLAYINLINE_Allocator * a = h->allocator;
  Entry * old = t->slots;
  const size_t old_cap = t->capacity;
  size_t cap;

  if (t->capacity && (t->count + 1) * 2 <= t->capacity) return true;
  cap = t->capacity ? t->capacity * 2 : 256;
  t->slots = a->malloc_fn(a->ctx, cap * sizeof *t->slots);
  if (!t->slots) {
    t->slots = old;
    return false;
  }
  for (size_t i = 0; i < cap; i++) t->slots[i].key = EMPTY;
  t->capacity = cap;
  for (size_t i = 0; i < old_cap; i++) {
    if (old[i].key != EMPTY) *find(h, t, &h->keys[old[i].key], old[i].len) = old[i];
  }
  if (old) a->free_fn(a->ctx, old);
  return true;
}

/** Add one key with its values (a later one with the same key replaces the earlier). */
static GLAYINLINE_Result add(struct GLAYINLINE_PatternHyphenator * h, Table * t, const uint32_t * c, size_t n,
    const uint8_t * v) {
  const GLAYINLINE_Allocator * a = h->allocator;
  Entry * e;
  void * p;

  if (!reserve(h, t)) return GLAYINLINE_ERR_OOM;
  e = find(h, t, c, n);
  if (e->key == EMPTY) {
    if (!(p = grow(a, h->keys, &h->key_cap, h->key_count + n, sizeof *h->keys))) return GLAYINLINE_ERR_OOM;
    h->keys = p;
    e->key = h->key_count;
    e->len = (uint32_t)n;
    e->vals = EMPTY;
    memcpy(&h->keys[h->key_count], c, n * sizeof *c);
    h->key_count += n;
    t->count++;
  }
  if (!(p = grow(a, h->values, &h->value_cap, h->value_count + n + 1, sizeof *h->values))) return GLAYINLINE_ERR_OOM;
  h->values = p;
  e->vals = h->value_count;
  memcpy(&h->values[h->value_count], v, n + 1);
  h->value_count += n + 1;
  return GLAYINLINE_OK;
}

static bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/**
 * Read a file of whitespace-separated tokens, `%` to the end of the line a comment. A token of a pattern file is letters
 * with digits between them (`.ach4`); of an exception file, a word with `-` where it may break.
 */
static GLAYINLINE_Result parse(struct GLAYINLINE_PatternHyphenator * h, const char * text, size_t length, bool exceptions,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * a = h->allocator;
  uint32_t * cps = NULL;
  uint8_t * vals = NULL;
  size_t cap = 0;
  GLAYINLINE_Result r = GLAYINLINE_OK;
  size_t i = 0;

  while (i < length) {
    size_t start, n = 0;

    if (is_space(text[i])) {
      i++;
      continue;
    }
    if (text[i] == '%') {
      while (i < length && text[i] != '\n') i++;
      continue;
    }
    start = i;
    while (i < length && !is_space(text[i])) i++;
    /* The token's characters and the value before each, and after the last. */
    {
      size_t at = start, bytes = i - start;

      if (bytes + 1 > cap) {
        uint32_t * nc = a->realloc_fn(a->ctx, cps, (bytes + 1) * sizeof *cps);
        uint8_t * nv;

        if (!nc) {
          r = GLAYINLINE_ERR_OOM;
          goto done;
        }
        cps = nc;
        nv = a->realloc_fn(a->ctx, vals, bytes + 2);
        if (!nv) {
          r = GLAYINLINE_ERR_OOM;
          goto done;
        }
        vals = nv;
        cap = bytes + 1;
      }
      memset(vals, 0, bytes + 2);
      while (at < i) {
        const unsigned char ch = (unsigned char)text[at];

        if (!exceptions && ch >= '0' && ch <= '9') {
          vals[n] = (uint8_t)(ch - '0');
          at++;
          continue;
        }
        if (exceptions && ch == '-') {
          vals[n] = 1;
          at++;
          continue;
        }
        {
          uint32_t cp;
          bool valid;
          const size_t used = guni_utf8_decode(text + at, i - at, &cp, &valid);

          if (!valid || !used) {
            r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, at, GFNT_GLYPH_NONE,
                "a hyphenation pattern or exception is not valid UTF-8");
            goto done;
          }
          cps[n++] = cp;
          at += used;
        }
      }
      if (!n) {
        r = glayinline_error_set(error, GLAYINLINE_ERR_INVALID, start, GFNT_GLYPH_NONE,
            "a hyphenation pattern has no letters");
        goto done;
      }
      if (exceptions) {
        /* A word breaks only inside: no value before its first letter or after its last. */
        vals[0] = 0;
        vals[n] = 0;
        for (size_t k = 0; k < n; k++) cps[k] = guni_to_lower_simple(cps[k]);
      }
      if ((r = add(h, exceptions ? &h->exceptions : &h->patterns, cps, n, vals)) != GLAYINLINE_OK) goto done;
      if (!exceptions && n > h->longest) h->longest = (uint32_t)n;
    }
  }
done:
  if (cps) a->free_fn(a->ctx, cps);
  if (vals) a->free_fn(a->ctx, vals);
  return r;
}

static GLAYINLINE_Result pattern_hyphenator_create_inner(const char * patterns, size_t patterns_length,
    const char * exceptions, size_t exceptions_length, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_PatternHyphenator ** out, GLAYINLINE_Error * error) {
  struct GLAYINLINE_PatternHyphenator * h;
  GLAYINLINE_Result r;

  glayinline_error_clear(error);
  if ((!patterns && patterns_length) || (!exceptions && exceptions_length) || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  if (!allocator) allocator = glayinline_allocator_default();
  h = allocator->calloc_fn(allocator->ctx, 1, sizeof *h);
  if (!h) {
    return GLAYINLINE_ERR_OOM;
  }
  h->allocator = allocator;
  if ((r = parse(h, patterns, patterns_length, false, error)) != GLAYINLINE_OK
      || (r = parse(h, exceptions, exceptions_length, true, error)) != GLAYINLINE_OK) {
    glayinline_pattern_hyphenator_free(h);
    return r;
  }
  *out = h;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_pattern_hyphenator_create(const char * patterns, size_t patterns_length,
    const char * exceptions, size_t exceptions_length, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_PatternHyphenator ** out, GLAYINLINE_Error * error) {
  GLAYINLINE_Error found;

  glayinline_error_clear(&found);
  return glayinline_lay_recorded(error, pattern_hyphenator_create_inner(patterns, patterns_length, exceptions, exceptions_length, allocator, out, &found), &found);
}

void glayinline_pattern_hyphenator_free(GLAYINLINE_PatternHyphenator * h) {
  const GLAYINLINE_Allocator * a;

  if (!h) return;
  a = h->allocator;
  if (h->patterns.slots) a->free_fn(a->ctx, h->patterns.slots);
  if (h->exceptions.slots) a->free_fn(a->ctx, h->exceptions.slots);
  if (h->keys) a->free_fn(a->ctx, h->keys);
  if (h->values) a->free_fn(a->ctx, h->values);
  a->free_fn(a->ctx, h);
}

GLAYINLINE_Result glayinline_pattern_hyphenator_points(void * ctx, const char * word, size_t length, GFNT_Tag language,
    uint8_t * allowed) {
  const struct GLAYINLINE_PatternHyphenator * h = ctx;
  const GLAYINLINE_Allocator * a;
  uint32_t * w;
  size_t * at;
  uint8_t * level;
  size_t n = 0, off = 0;

  (void)language;
  if (!h || (!word && length) || !allowed) return GLAYINLINE_ERR_INVALID;
  a = h->allocator;
  if (length > WORD_MAX * 4) return GLAYINLINE_OK;
  /* The word's characters, lowercased, between the two edge marks, and the byte offset each starts at. */
  w = a->malloc_fn(a->ctx, (length + 3) * sizeof *w);
  at = a->malloc_fn(a->ctx, (length + 3) * sizeof *at);
  level = a->calloc_fn(a->ctx, length + 4, 1);
  if (!w || !at || !level) {
    if (w) a->free_fn(a->ctx, w);
    if (at) a->free_fn(a->ctx, at);
    if (level) a->free_fn(a->ctx, level);
    return GLAYINLINE_ERR_OOM;
  }
  w[n] = '.';
  at[n++] = 0;
  while (off < length) {
    uint32_t cp;
    const size_t used = guni_utf8_decode(word + off, length - off, &cp, NULL);

    w[n] = guni_to_lower_simple(cp);
    at[n++] = off;
    off += used ? used : 1;
  }
  w[n] = '.';
  at[n] = length;
  /* w[0..n] is the '.', the word's n - 1 characters and the closing '.'; level[k] is the value before w[k]. */
  if (n - 1 >= 2 && n - 1 <= WORD_MAX) {
    const size_t chars = n - 1;   /* the word's characters */
    const Entry * ex = h->exceptions.capacity ? find(h, &h->exceptions, w + 1, chars) : NULL;

    if (ex && ex->key != EMPTY) {
      /* An exception is the whole answer: its value before character k (k >= 1) is a break between k - 1 and k. */
      for (size_t k = 1; k < chars; k++) {
        if (h->values[ex->vals + k]) allowed[at[k + 1]] = 1;
      }
    }
    else if (h->patterns.capacity) {
      const size_t total = n + 1;   /* with the closing '.' */
      for (size_t i = 0; i < total; i++) {
        for (size_t l = 1; l <= h->longest && i + l <= total; l++) {
          const Entry * e = find(h, &h->patterns, w + i, l);

          if (e->key == EMPTY) continue;
          for (size_t j = 0; j <= l; j++) {
            const uint8_t v = h->values[e->vals + j];

            if (v > level[i + j]) level[i + j] = v;
          }
        }
      }
      /* A break between character c - 1 and c of the word (1 <= c < chars) is the value before w[c + 1]. */
      for (size_t c = 1; c < chars; c++) {
        if (level[c + 1] & 1) allowed[at[c + 1]] = 1;
      }
    }
  }
  a->free_fn(a->ctx, w);
  a->free_fn(a->ctx, at);
  a->free_fn(a->ctx, level);
  return GLAYINLINE_OK;
}

GLAYINLINE_Hyphenator glayinline_pattern_hyphenator_callback(const GLAYINLINE_PatternHyphenator * h) {
  GLAYINLINE_Hyphenator out;

  out.ctx = (void *)h;
  out.points = glayinline_pattern_hyphenator_points;
  return out;
}
