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
 * Lay a paragraph out and print the result as JSON, for the differential.
 *
 * Usage: layout-inline [--size PIXELS] [--bidi ltr|rtl|auto]
 *                    [--align start|end|left|right|center|justify] [--face N]
 *                    [--mode horizontal|vertical-rl|vertical-lr|sideways-rl|sideways-lr]
 *                    [--orient mixed|mixed-pango|upright|sideways]
 *                    [--justify auto|inter-word|inter-character|kashida|none]
 *                    [--justify-last] [--align-last auto|start|end|left|right|center|justify]
 *                    [--overflow-wrap normal|anywhere|break-word]
 *                    [--line-break normal|strict|loose|anywhere]
 *                    [--word-break normal|break-all|keep-all|break-word|auto-phrase]
 *                    [--content-language ja]
 *                    [--white-space pre-wrap|pre|break-spaces|normal|nowrap|pre-line]
 *                    [--white-space-collapse preserve|collapse|discard|preserve-breaks|preserve-spaces|break-spaces]
 *                    [--no-wrap]
 *                    [--text-autospace normal|no-autospace|ideograph-alpha|ideograph-numeric]
 *                    [--text-transform none|capitalize|uppercase|lowercase]
 *                    [--case-tailoring none|turkic|lithuanian]
 *                    [--space-share 0..1] [--word-spacing PX] [--letter-spacing PX]
 *                    [--caps small-caps|all-small-caps|petite-caps|all-petite-caps|unicase|titling-caps]
 *                    [--position sub|super] [--no-synthesis small-caps,position]
 *                    [--size-adjust '[ex-height|cap-height|ch-width|ic-width|ic-height] (N|from-font)']
 *                    [--line-height-normal|--line-height-multiple N|--line-height-length PX]
 *                    [--vertical-align KIND[:VALUE]] [--split-at BYTE --second-size PX]
 *                    [--second-vertical-align KIND[:VALUE]] [--second-orient mixed|upright|sideways]
 *                    [--object-at BYTE --object-advance PX --object-ascent PX --object-descent PX]
 *                    [--strut] [--fallback <font>] [--grid]
 *                    [--text-indent PX [--hanging-indent]]
 *                    [--flow-left PX --flow-top PX --flow-depth PX]
 *                    [--hyphens manual|manual-pango|none] <font>
 *
 * Reads one request per line from standard input: `<width>\t<hex>`, where the
 * width is in 1/64 pixel or `u` for unbounded and the text is the hex of its
 * UTF-8 bytes (so a newline can be asked for). Prints one line of JSON per
 * request, every length in whole 1/64 pixels, or with --grid in whole steps of
 * the paragraph's grid (glayinline_paragraph_resolution(), in 1/64 pixel, as
 * "step"), which the library's lengths lie on exactly, so that they add up:
 *
 *   {"step":S,"min":N,"max":N,"w":N,"h":N,"ink":[x,y,w,h],
 *    "lines":[{"s":S,"e":E,"x":X,"w":W,"t":TOP,"hh":HEIGHT,"ink":[x,y,w,h],
 *              "runs":[{"l":LEVEL,"g":[[glyph,cluster,pen_x,advance,x,y],...]}]}],
 *    "carets":[[offset,x_down,line_down,x_up,line_up]...],
 *    "hits":[[offset,hit_offset,hit_affinity,x_of_that_caret]...],
 *    "rects":[[x,y,w,h]...],
 *    "chars":[[x,y,w,h]...]}   (the rectangle of each code point, in text order)
 *
 * Each line also carries "box":[x,y,w,h], its line box.
 *
 * The carets, hits and rects are there so the differential can check that the
 * hit-testing functions agree with one another and with the glyphs.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <ghoti.io/font/font.h>
#include <ghoti.io/layout-inline/layout.h>
#include <ghoti.io/font/outline.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** One line of @p in into *line, without the newline; false at the end. getline is POSIX, so this is its stand-in. */
static bool read_line(char ** line, size_t * cap, FILE * in) {
  size_t n = 0;
  for (;;) {
    if (n + 2 > *cap) {
      const size_t grown = *cap ? 2 * *cap : 256;
      char * bigger = realloc(*line, grown);
      if (!bigger) return false;
      *line = bigger;
      *cap = grown;
    }
    const int c = getc(in);
    if (c == EOF && !n) return false;
    if (c == EOF || c == '\n') break;
    (*line)[n++] = (char)c;
  }
  (*line)[n] = 0;
  return true;
}

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int decoration_length(const char * text, double * out) {
  char * end;
  double value;
  double scaled;

  errno = 0;
  value = strtod(text, &end);
  if (errno || end == text || *end || !__builtin_isfinite(value)) return 0;
  scaled = value * 64.0;
  if (!__builtin_isfinite(scaled) || scaled < INT32_MIN || scaled > INT32_MAX) return 0;
  scaled = round(scaled);
  if (scaled < INT32_MIN || scaled > INT32_MAX) return 0;
  *out = (double)scaled;
  return 1;
}

/*
 * The unit lengths are printed in: 1 (whole caller units, here 1/64 px), or with --grid the paragraph's own
 * grid step (glayinline_paragraph_resolution()), on which every length along a line lies exactly, so a comparison that
 * wants exact sums (tools/oracle/layout_diff.py) gets whole numbers that add up. A place across the lines is the exact sum
 * of the ascents and half-leadings above it, half a step at times, and is rounded here.
 */
static double out_step = 1.0;
static int out_grid = 0;
#define OUT(v) llround((v) / out_step)

static void print_rect(GLAYINLINE_Rect r) {
  printf("[%lld,%lld,%lld,%lld]", OUT(r.x), OUT(r.y), OUT(r.width), OUT(r.height));
}

typedef struct {
  double width, inset, start, depth;
  int shape, side;
} FlowSpec;

static GLAYINLINE_Result float_band(void * context, double top, double height,
    GLAYINLINE_Band * out) {
  const FlowSpec * flow = context;
  const double bottom = flow->start + flow->depth;
  const double line_bottom = top + height;
  out->start = 0;
  out->width = flow->width;
  out->next_top = 0;
  if ((int64_t)top < bottom && line_bottom > flow->start) {
    long double intrusion = flow->inset;
    if (flow->shape == 1) {
      const long double radius = flow->inset / 2.0L;
      const long double center = (long double)flow->start + flow->depth / 2.0L;
      const long double lo = top > flow->start ? top : flow->start;
      const long double hi = line_bottom < bottom ? line_bottom : bottom;
      long double dy = 0;
      if (center < lo) dy = lo - center;
      else if (center > hi) dy = center - hi;
      intrusion = radius + sqrtl(radius * radius - dy * dy);
    }
    else if (flow->shape == 2) {
      long double y = top > flow->start ? top : flow->start;
      if (y > bottom) y = bottom;
      const long double fraction = flow->depth ? (y - flow->start) / flow->depth : 0;
      intrusion = flow->inset * (1.0L - 0.4L * fraction);
    }
    if (flow->side == 0) {
      out->start = (double)ceill(intrusion);
      out->width = flow->width - out->start;
    }
    else {
      out->start = 0;
      out->width = flow->width - (double)ceill(intrusion);
    }
    out->next_top = bottom > INT32_MAX ? INT32_MAX : (double)bottom;
  }
  return GLAYINLINE_OK;
}

static int answer(const GFNT_Face * face, const GFNT_Face * fallback, const char * text, size_t length,
    double width, double size, const GLAYINLINE_ParagraphOptions * options,
    const GLAYINLINE_TextStyle * style_options, size_t split_at, double second_size,
    const GLAYINLINE_TextStyle * second_style_options, size_t object_at,
    GLAYINLINE_InlineObject * inline_object, const FlowSpec * flow, bool have_decoration,
    GLAYINLINE_DecorationLine decoration_line, double decoration_offset,
    double decoration_thickness, GLAYINLINE_DecorationSkipInk decoration_skip_ink,
    size_t decoration_start, size_t decoration_end) {
  const GFNT_Face * faces[2] = {face, fallback};
  GLAYINLINE_TextSpan spans[4];
  GLAYINLINE_TextSpan base_span;
  GLAYINLINE_TextSpan second_span;
  GLAYINLINE_Paragraph * p = NULL;
  GLAYINLINE_Layout l;
  GLAYINLINE_Error error;
  double min = 0, max = 0;
  GLAYINLINE_DecorationLayout decoration = {0};

  memset(spans, 0, sizeof spans);
  memset(&l, 0, sizeof l);
  if (split_at > length) split_at = length;
  spans[0].length = split_at ? split_at : length;
  spans[0].style.faces = faces;
  spans[0].style.face_count = fallback ? 2 : 1;
  spans[0].style.size = size;
  spans[0].style.content_language = style_options->content_language;
  spans[0].style.line_height = style_options->line_height;
  spans[0].style.alignment = style_options->alignment;
    spans[0].style.baseline_shift = style_options->baseline_shift;
  spans[0].style.baseline_shift_value = style_options->baseline_shift_value;
  spans[0].style.word_spacing = style_options->word_spacing;
  spans[0].style.letter_spacing = style_options->letter_spacing;
  spans[0].style.caps = style_options->caps;
  spans[0].style.position = style_options->position;
  spans[0].style.forbid_synthesis = style_options->forbid_synthesis;
  spans[0].style.size_adjust = style_options->size_adjust;
  spans[0].style.text_transform = style_options->text_transform;
  spans[0].style.case_tailoring = style_options->case_tailoring;
  base_span = spans[0];
  second_span = base_span;
  size_t span_count = 1;
  if (split_at && split_at < length) {
    spans[1] = base_span;
    spans[1].length = length - split_at;
    spans[1].style.size = second_size ? second_size : size;
    spans[1].style.content_language = second_style_options->content_language;
    spans[1].style.alignment = second_style_options->alignment;
    spans[1].style.baseline_shift = second_style_options->baseline_shift;
    spans[1].style.text_orientation = second_style_options->text_orientation;
    spans[1].style.baseline_shift_value = second_style_options->baseline_shift_value;
    spans[1].style.word_spacing = second_style_options->word_spacing;
    spans[1].style.text_transform = second_style_options->text_transform;
    spans[1].style.case_tailoring = second_style_options->case_tailoring;
    second_span = spans[1];
    span_count = 2;
  }
  if (inline_object) {
    if (object_at > length || length - object_at < 3) {
      printf("{\"error\":\"object range is outside text\"}\n");
      return 0;
    }
    if (split_at > object_at && split_at < object_at + 3) {
      printf("{\"error\":\"split falls inside inline object\"}\n");
      return 0;
    }
    size_t boundaries[] = {0, length, object_at, object_at + 3, split_at};
    size_t boundary_count = split_at && split_at < length ? 5 : 4;
    for (size_t i = 0; i < boundary_count; i++) {
      for (size_t j = i + 1; j < boundary_count; j++) {
        if (boundaries[j] < boundaries[i]) {
          size_t swap = boundaries[i];
          boundaries[i] = boundaries[j];
          boundaries[j] = swap;
        }
      }
    }
    span_count = 0;
    for (size_t i = 0; i + 1 < boundary_count; i++) {
      size_t begin = boundaries[i];
      size_t end = boundaries[i + 1];
      GLAYINLINE_TextSpan part;

      if (begin == end) continue;
      part = split_at && begin >= split_at ? second_span : base_span;
      part.length = end - begin;
      if (begin == object_at && end == object_at + 3) {
        part.style.inline_object = inline_object;
      }
      spans[span_count++] = part;
    }
  }
  glayinline_error_clear(&error);
  GLAYINLINE_LineConstraint constraint = {(void *)flow, flow ? float_band : NULL};
  if (glayinline_paragraph_create(text, length, spans, span_count, options, NULL, &p, &error)
          != GLAYINLINE_OK
      || (flow ? glayinline_paragraph_layout_flow(p, &constraint, &l, &error)
               : glayinline_paragraph_layout(p, width, &l, &error)) != GLAYINLINE_OK
      || glayinline_paragraph_min_content(p, &min) != GLAYINLINE_OK
      || glayinline_paragraph_max_content(p, &max) != GLAYINLINE_OK) {
    printf("{\"error\":\"%s\"}\n", error.message ? error.message : "refused");
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    return 0;
  }
  if (have_decoration
      && glayinline_paragraph_decoration_layout(p, &l, decoration_start, decoration_end,
          decoration_line,
          decoration_offset, decoration_thickness, decoration_skip_ink,
          &decoration, &error) != GLAYINLINE_OK) {
    printf("{\"error\":\"%s\"}\n", error.message ? error.message : "decoration refused");
    glayinline_layout_free(&l);
    glayinline_paragraph_free(p);
    return 0;
  }
  out_step = out_grid ? glayinline_paragraph_resolution(p) : 1.0;
  printf("{\"step\":%.17g,\"min\":%lld,\"max\":%lld,\"w\":%lld,\"h\":%lld,\"mode\":%d,"
         "\"truncated\":%s,\"ink\":", out_step, OUT(min), OUT(max), OUT(l.width), OUT(l.height),
      (int)l.writing_mode, l.truncated ? "true" : "false");
  print_rect(l.ink);
  printf(",\"decoration\":[");
  for (size_t i = 0; i < decoration.segment_count; i++) {
    const GLAYINLINE_DecorationSegment * segment = &decoration.segments[i];
    printf("%s[%zu,%lld,%lld,%lld,%lld]", i ? "," : "", segment->line,
        OUT(segment->box.x), OUT(segment->box.y), OUT(segment->box.width), OUT(segment->box.height));
  }
  printf("],\"lines\":[");
  for (size_t i = 0; i < l.line_count; i++) {
    const GLAYINLINE_Line * line = &l.lines[i];

    printf("%s{\"s\":%zu,\"e\":%zu,\"x\":%lld,\"w\":%lld,\"t\":%lld,\"hh\":%lld,"
           "\"baseline\":%lld,\"ascent\":%lld,\"descent\":%lld,\"justified\":%s,"
           "\"truncated\":%s,\"box\":",
        i ? "," : "", line->start, line->end, OUT(line->offset), OUT(line->extent), OUT(line->box.y),
        OUT(line->box.height), OUT(line->baseline), OUT(line->ascent), OUT(line->descent),
        line->justified ? "true" : "false",
        line->truncated ? "true" : "false");
    print_rect(line->box);
    printf(",\"ink\":");
    print_rect(line->ink);
    printf(",\"runs\":[");
    for (size_t k = 0; k < line->run_count; k++) {
      const GLAYINLINE_LineRun * run = &line->runs[k];

      printf("%s{\"span\":%zu,\"face_index\":%zu,\"fallback\":%s,\"object\":%s,\"ellipsis\":%s,"
             "\"hyphen\":%s,\"l\":%u,\"o\":%d,\"start\":%zu,\"end\":%zu,"
             "\"pos\":%lld,\"advance\":%lld,\"g\":[",
          k ? "," : "", run->span, run->face_index, run->fallback ? "true" : "false",
          !run->face && run->glyph_count ? "true" : "false",
          run->ellipsis ? "true" : "false", run->hyphen ? "true" : "false", run->level,
          (int)run->orientation, run->start, run->end, OUT(run->pos), OUT(run->advance));
      for (size_t g = 0; g < run->glyph_count; g++) {
        const GLAYINLINE_PlacedGlyph * pg = &run->glyphs[g];

        printf("%s[%u,%u,%lld,%lld,%lld,%lld]", g ? "," : "", pg->glyph, pg->cluster,
            OUT(pg->pen_x), OUT(pg->advance), OUT(pg->x), OUT(pg->y));
      }
      // The outline box of each glyph in font units, and the units per em, so that a reader
      // can place the ink: the box is "null" for a glyph with none.
      printf("],\"py\":[");
      for (size_t g = 0; g < run->glyph_count; g++) {
        printf("%s%lld", g ? "," : "", OUT(run->glyphs[g].pen_y));
      }
      printf("],\"b\":[");
      for (size_t g = 0; g < run->glyph_count; g++) {
        GFNT_Outline * outline = NULL;
        GFNT_Box box;

        printf("%s", g ? "," : "");
        if (run->face && gfnt_face_glyph_outline(run->face, run->glyphs[g].glyph, NULL, NULL, &outline, NULL)
                == GFNT_OK) {
          if (gfnt_outline_bounds(outline, &box) == GFNT_OK && !gfnt_box_is_empty(&box)) {
            printf("[%d,%d,%d,%d]", box.x_min, box.y_min, box.x_max, box.y_max);
          }
          else {
            printf("null");
          }
          gfnt_outline_destroy(outline);
        }
        else {
          printf("null");
        }
      }
      printf("]}");
    }
    printf("]}");
  }
  printf("],\"carets\":[");
  {
    size_t emitted = 0;

    for (size_t off = 0; off <= length; off++) {
      GLAYINLINE_Caret down, up;

      if (glayinline_layout_caret(p, &l, off, GLAYINLINE_AFFINITY_DOWNSTREAM, &down) != GLAYINLINE_OK
          || glayinline_layout_caret(p, &l, off, GLAYINLINE_AFFINITY_UPSTREAM, &up) != GLAYINLINE_OK) {
        continue;
      }
      printf("%s[%zu,%lld,%zu,%lld,%zu]", emitted++ ? "," : "", off, OUT(down.x), down.line,
          OUT(up.x), up.line);
    }
  }
  printf("],\"hits\":[");
  {
    size_t emitted = 0;

    for (size_t off = 0; off <= length; off++) {
      GLAYINLINE_Caret down;
      GLAYINLINE_Hit hit;
      GLAYINLINE_Caret back;

      if (glayinline_layout_caret(p, &l, off, GLAYINLINE_AFFINITY_DOWNSTREAM, &down) != GLAYINLINE_OK
          || glayinline_layout_hit_test(p, &l, down.horizontal ? down.x + 1 : down.x,
              down.horizontal ? down.y : down.y + 1, &hit) != GLAYINLINE_OK
          || glayinline_layout_caret(p, &l, hit.offset, hit.affinity, &back) != GLAYINLINE_OK) {
        continue;
      }
      printf("%s[%zu,%zu,%d,%lld]", emitted++ ? "," : "", off, hit.offset,
          (int)hit.affinity, OUT(back.x));
    }
  }
  printf("],\"rects\":[");
  {
    size_t count = 0;
    GLAYINLINE_Rect * rects;

    glayinline_layout_range_rects(p, &l, 0, length, NULL, 0, &count);
    rects = calloc(count ? count : 1, sizeof *rects);
    if (rects) {
      glayinline_layout_range_rects(p, &l, 0, length, rects, count, &count);
      for (size_t i = 0; i < count; i++) {
        printf("%s", i ? "," : "");
        print_rect(rects[i]);
      }
    }
    free(rects);
  }
  printf("],\"chars\":[");
  for (size_t at = 0, first = 1; at < length;) {
    size_t used = 1;
    GLAYINLINE_Rect r1 = {0, 0, 0, 0};
    size_t got = 0;

    while (at + used < length && ((unsigned char)text[at + used] & 0xC0) == 0x80) {
      used++;
    }
    glayinline_layout_range_rects(p, &l, at, at + used, &r1, 1, &got);
    printf("%s", first ? "" : ",");
    first = 0;
    print_rect(got ? r1 : (GLAYINLINE_Rect){0, 0, 0, 0});
    at += used;
  }
  printf("]}\n");
  glayinline_decoration_layout_free(&decoration);
  glayinline_layout_free(&l);
  glayinline_paragraph_free(p);
  return 0;
}

/** One `vertical-align` keyword as the alignment and baseline shift it is short for. */
static void shorthand_vertical_align(const char * v, GLAYINLINE_Alignment * alignment, GLAYINLINE_BaselineShift * shift) {
  *alignment = strcmp(v, "text-top") == 0 ? GLAYINLINE_ALIGNMENT_TEXT_TOP
      : strcmp(v, "text-bottom") == 0 ? GLAYINLINE_ALIGNMENT_TEXT_BOTTOM
      : strcmp(v, "middle") == 0 ? GLAYINLINE_ALIGNMENT_MIDDLE
      : GLAYINLINE_ALIGNMENT_BASELINE;
  *shift = strcmp(v, "sub") == 0 ? GLAYINLINE_BASELINE_SHIFT_SUB
      : strcmp(v, "super") == 0 ? GLAYINLINE_BASELINE_SHIFT_SUPER
      : strcmp(v, "length") == 0 ? GLAYINLINE_BASELINE_SHIFT_LENGTH
      : strcmp(v, "percentage") == 0 ? GLAYINLINE_BASELINE_SHIFT_PERCENTAGE
      : strcmp(v, "top") == 0 ? GLAYINLINE_BASELINE_SHIFT_TOP
      : strcmp(v, "bottom") == 0 ? GLAYINLINE_BASELINE_SHIFT_BOTTOM
      : GLAYINLINE_BASELINE_SHIFT_NONE;
}

int main(int argc, char ** argv) {
  if (argc == 1) {   // run bare: nothing to do, which is a skip and not a failure
    fprintf(stderr, "usage: %s [options] <font>\n", argv[0]);
    return 77;
  }
  const char * path = NULL;
  const char * fallback_path = NULL;
  double size = 16 * 64;
  uint32_t index = 0;
  GLAYINLINE_ParagraphOptions options;
  GLAYINLINE_TextStyle style_options;
  GLAYINLINE_TextStyle second_style_options;
  double second_size = 0;
  size_t split_at = 0;
  size_t object_at = 0;
  FlowSpec flow = {0};
  int have_flow = 0;
  GLAYINLINE_InlineObject inline_object;
  int have_object = 0;
  bool have_decoration = false;
  GLAYINLINE_DecorationLine decoration_line = GLAYINLINE_DECORATION_UNDERLINE;
  double decoration_offset = 0;
  double decoration_thickness = 64;
  GLAYINLINE_DecorationSkipInk decoration_skip_ink = GLAYINLINE_DECORATION_SKIP_INK_AUTO;
  size_t decoration_start = 0, decoration_end = 0;
  bool have_decoration_range = false;
  GFNT_Blob * blob = NULL;
  GFNT_Blob * fallback_blob = NULL;
  GFNT_Face * face = NULL;
  GFNT_Face * fallback = NULL;
  GLAYINLINE_Error error;
  GFNT_Error font_error;
  char * line = NULL;
  size_t cap = 0;

  memset(&options, 0, sizeof options);
  /* This driver measures in 64ths of a CSS pixel (its 26.6 output format), so it says so. */
  options.css_px_per_unit = 1.0 / 64;
  memset(&style_options, 0, sizeof style_options);
  memset(&second_style_options, 0, sizeof second_style_options);
  memset(&inline_object, 0, sizeof inline_object);
  for (int a = 1; a < argc; a++) {
    if (strcmp(argv[a], "--size") == 0 && a + 1 < argc) {
      size = trunc(atof(argv[++a]) * 64);
    }
    else if (strcmp(argv[a], "--split-at") == 0 && a + 1 < argc) {
      split_at = (size_t)strtoul(argv[++a], NULL, 10);
    }
    else if (strcmp(argv[a], "--second-orient") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      second_style_options.text_orientation = strcmp(v, "mixed") == 0 ? GLAYINLINE_SPAN_ORIENT_MIXED
          : strcmp(v, "upright") == 0 ? GLAYINLINE_SPAN_ORIENT_UPRIGHT
          : strcmp(v, "sideways") == 0 ? GLAYINLINE_SPAN_ORIENT_SIDEWAYS : GLAYINLINE_SPAN_ORIENT_PARAGRAPH;
    }
    else if (strcmp(argv[a], "--second-size") == 0 && a + 1 < argc) {
      second_size = trunc(atof(argv[++a]) * 64);
    }
    else if (strcmp(argv[a], "--object-at") == 0 && a + 1 < argc) {
      object_at = (size_t)strtoul(argv[++a], NULL, 10);
      have_object = 1;
    }
    else if (strcmp(argv[a], "--object-advance") == 0 && a + 1 < argc) {
      inline_object.advance = trunc(atof(argv[++a]) * 64.0 + 0.5);
    }
    else if (strcmp(argv[a], "--object-ascent") == 0 && a + 1 < argc) {
      inline_object.ascent = trunc(atof(argv[++a]) * 64.0 + 0.5);
    }
    else if (strcmp(argv[a], "--object-descent") == 0 && a + 1 < argc) {
      inline_object.descent = trunc(atof(argv[++a]) * 64.0 + 0.5);
    }
    else if (strcmp(argv[a], "--flow-left") == 0 && a + 1 < argc) {
      flow.inset = trunc(atof(argv[++a]) * 64.0 + 0.5);
      have_flow = 1;
    }
    else if (strcmp(argv[a], "--flow-depth") == 0 && a + 1 < argc) {
      flow.depth = trunc(atof(argv[++a]) * 64.0 + 0.5);
      have_flow = 1;
    }
    else if (strcmp(argv[a], "--flow-top") == 0 && a + 1 < argc) {
      flow.start = trunc(atof(argv[++a]) * 64.0 + 0.5);
      have_flow = 1;
    }
    else if (strcmp(argv[a], "--flow-shape") == 0 && a + 1 < argc) {
      const char * shape = argv[++a];
      flow.shape = strcmp(shape, "circle") == 0 ? 1
          : strcmp(shape, "polygon") == 0 ? 2 : 0;
      have_flow = 1;
    }
    else if (strcmp(argv[a], "--flow-side") == 0 && a + 1 < argc) {
      flow.side = strcmp(argv[++a], "right") == 0 ? 1 : 0;
      have_flow = 1;
    }
    else if (strcmp(argv[a], "--face") == 0 && a + 1 < argc) {
      index = (uint32_t)atoi(argv[++a]);
    }
    else if (strcmp(argv[a], "--bidi") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.direction = strcmp(v, "rtl") == 0 ? GFNT_BIDI_RTL
          : strcmp(v, "auto") == 0 ? GFNT_BIDI_AUTO : GFNT_BIDI_LTR;
    }
    else if (strcmp(argv[a], "--align") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.align = strcmp(v, "end") == 0 ? GLAYINLINE_ALIGN_END
          : strcmp(v, "left") == 0 ? GLAYINLINE_ALIGN_LEFT
          : strcmp(v, "right") == 0 ? GLAYINLINE_ALIGN_RIGHT
          : strcmp(v, "justify") == 0 ? GLAYINLINE_ALIGN_JUSTIFY
          : strcmp(v, "center") == 0 ? GLAYINLINE_ALIGN_CENTER : GLAYINLINE_ALIGN_START;
    }
    else if (strcmp(argv[a], "--mode") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.writing_mode = strcmp(v, "vertical-rl") == 0 ? GLAYINLINE_WRITING_VERTICAL_RL
          : strcmp(v, "vertical-lr") == 0 ? GLAYINLINE_WRITING_VERTICAL_LR
          : strcmp(v, "sideways-rl") == 0 ? GLAYINLINE_WRITING_SIDEWAYS_RL
          : strcmp(v, "sideways-lr") == 0 ? GLAYINLINE_WRITING_SIDEWAYS_LR
          : GLAYINLINE_WRITING_HORIZONTAL_TB;
    }
    else if (strcmp(argv[a], "--justify") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.justify = strcmp(v, "inter-word") == 0 ? GLAYINLINE_JUSTIFY_INTER_WORD
          : strcmp(v, "inter-character") == 0 ? GLAYINLINE_JUSTIFY_INTER_CHARACTER
          : strcmp(v, "kashida") == 0 ? GLAYINLINE_JUSTIFY_KASHIDA
          : strcmp(v, "none") == 0 ? GLAYINLINE_JUSTIFY_NONE : GLAYINLINE_JUSTIFY_AUTO;
    }
    else if (strcmp(argv[a], "--justify-last") == 0) {
      options.justify_last = true;
    }
    else if (strcmp(argv[a], "--align-last") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.align_last = strcmp(v, "start") == 0 ? GLAYINLINE_ALIGN_LAST_START
          : strcmp(v, "end") == 0 ? GLAYINLINE_ALIGN_LAST_END
          : strcmp(v, "left") == 0 ? GLAYINLINE_ALIGN_LAST_LEFT
          : strcmp(v, "right") == 0 ? GLAYINLINE_ALIGN_LAST_RIGHT
          : strcmp(v, "center") == 0 ? GLAYINLINE_ALIGN_LAST_CENTER
          : strcmp(v, "justify") == 0 ? GLAYINLINE_ALIGN_LAST_JUSTIFY : GLAYINLINE_ALIGN_LAST_AUTO;
    }
    else if (strcmp(argv[a], "--line-break") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.line_break = strcmp(v, "anywhere") == 0 ? GLAYINLINE_LINE_BREAK_ANYWHERE
          : strcmp(v, "strict") == 0 ? GLAYINLINE_LINE_BREAK_STRICT
          : strcmp(v, "loose") == 0 ? GLAYINLINE_LINE_BREAK_LOOSE : GLAYINLINE_LINE_BREAK_NORMAL;
    }
    else if (strcmp(argv[a], "--overflow-wrap") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.overflow_wrap = strcmp(v, "anywhere") == 0 ? GLAYINLINE_OVERFLOW_WRAP_ANYWHERE
          : strcmp(v, "break-word") == 0 ? GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD
          : GLAYINLINE_OVERFLOW_WRAP_NORMAL;
    }
    else if (strcmp(argv[a], "--word-break") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.word_break = strcmp(v, "break-all") == 0 ? GLAYINLINE_WORD_BREAK_BREAK_ALL
          : strcmp(v, "keep-all") == 0 ? GLAYINLINE_WORD_BREAK_KEEP_ALL
          : strcmp(v, "break-word") == 0 ? GLAYINLINE_WORD_BREAK_BREAK_WORD
          : strcmp(v, "auto-phrase") == 0 ? GLAYINLINE_WORD_BREAK_AUTO_PHRASE
          : GLAYINLINE_WORD_BREAK_NORMAL;
    }
    else if (strcmp(argv[a], "--content-language") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      style_options.content_language = strcmp(v, "ja") == 0
          ? GLAYINLINE_CONTENT_LANGUAGE_JAPANESE : GLAYINLINE_CONTENT_LANGUAGE_UNSPECIFIED;
      second_style_options.content_language = style_options.content_language;
    }
    else if (strcmp(argv[a], "--white-space-collapse") == 0 && a + 1 < argc) {
      static const char * const names[] = {"preserve", "collapse", "discard", "preserve-breaks", "preserve-spaces",
          "break-spaces"};
      const char * v = argv[++a];

      for (int k = 0; k < 6; k++) {
        if (strcmp(v, names[k]) == 0) options.white_space_collapse = (GLAYINLINE_WhiteSpaceCollapse)k;
      }
    }
    else if (strcmp(argv[a], "--no-wrap") == 0) {
      options.no_wrap = true;
    }
    else if (strcmp(argv[a], "--white-space") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      /* The CSS shorthand: a collapse mode and whether lines wrap. */
      options.white_space_collapse = strcmp(v, "break-spaces") == 0 ? GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES
          : strcmp(v, "normal") == 0 || strcmp(v, "nowrap") == 0 ? GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE
          : strcmp(v, "pre-line") == 0 ? GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS
          : GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
      options.no_wrap = strcmp(v, "pre") == 0 || strcmp(v, "nowrap") == 0;
    }
    else if (strcmp(argv[a], "--text-wrap-style") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      if (strcmp(v, "auto") == 0) options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AUTO;
      else if (strcmp(v, "balance") == 0) options.text_wrap_style = GLAYINLINE_TEXT_WRAP_BALANCE;
      else if (strcmp(v, "stable") == 0) options.text_wrap_style = GLAYINLINE_TEXT_WRAP_STABLE;
      else if (strcmp(v, "pretty") == 0) options.text_wrap_style = GLAYINLINE_TEXT_WRAP_PRETTY;
      else if (strcmp(v, "avoid-short-last-line") == 0)
        options.text_wrap_style = GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE;
      else {
        fprintf(stderr, "invalid text-wrap-style value %s\n", v);
        return 2;
      }
    }
    else if (strcmp(argv[a], "--text-autospace") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      options.text_autospace = strcmp(v, "no-autospace") == 0 ? GLAYINLINE_TEXT_AUTOSPACE_NONE
          : strcmp(v, "ideograph-alpha") == 0 ? GLAYINLINE_TEXT_AUTOSPACE_ALPHA
          : strcmp(v, "ideograph-numeric") == 0 ? GLAYINLINE_TEXT_AUTOSPACE_NUMERIC
          : GLAYINLINE_TEXT_AUTOSPACE_NORMAL;
    }
    else if (strcmp(argv[a], "--text-spacing-trim") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      options.text_spacing_trim = strcmp(v, "space-all") == 0
          ? GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL
          : strcmp(v, "space-first") == 0 ? GLAYINLINE_TEXT_SPACING_TRIM_SPACE_FIRST
          : strcmp(v, "trim-start") == 0 ? GLAYINLINE_TEXT_SPACING_TRIM_TRIM_START
          : GLAYINLINE_TEXT_SPACING_TRIM_NORMAL;
    }
    else if (strcmp(argv[a], "--decoration-line") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      if (strcmp(v, "underline") == 0) decoration_line = GLAYINLINE_DECORATION_UNDERLINE;
      else if (strcmp(v, "overline") == 0) decoration_line = GLAYINLINE_DECORATION_OVERLINE;
      else if (strcmp(v, "line-through") == 0) decoration_line = GLAYINLINE_DECORATION_LINE_THROUGH;
      else {
        fprintf(stderr, "invalid decoration line %s\n", v);
        return 2;
      }
      have_decoration = true;
    }
    else if (strcmp(argv[a], "--decoration-offset") == 0 && a + 1 < argc) {
      if (!decoration_length(argv[++a], &decoration_offset)) {
        fprintf(stderr, "invalid decoration offset\n");
        return 2;
      }
    }
    else if (strcmp(argv[a], "--decoration-thickness") == 0 && a + 1 < argc) {
      if (!decoration_length(argv[++a], &decoration_thickness)
          || decoration_thickness <= 0) {
        fprintf(stderr, "invalid decoration thickness\n");
        return 2;
      }
    }
    else if (strcmp(argv[a], "--decoration-skip-ink") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      if (strcmp(v, "none") == 0) decoration_skip_ink = GLAYINLINE_DECORATION_SKIP_INK_NONE;
      else if (strcmp(v, "auto") == 0) decoration_skip_ink = GLAYINLINE_DECORATION_SKIP_INK_AUTO;
      else if (strcmp(v, "all") == 0) decoration_skip_ink = GLAYINLINE_DECORATION_SKIP_INK_ALL;
      else {
        fprintf(stderr, "invalid decoration skip-ink value %s\n", v);
        return 2;
      }
    }
    else if (strcmp(argv[a], "--decoration-range") == 0 && a + 1 < argc) {
      char extra;
      if (sscanf(argv[++a], "%zu:%zu%c", &decoration_start, &decoration_end, &extra) != 2) {
        fprintf(stderr, "invalid decoration range\n");
        return 2;
      }
      have_decoration_range = true;
    }
    else if (strcmp(argv[a], "--text-transform") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      if (strcmp(v, "capitalize") == 0) style_options.text_transform |= GLAYINLINE_TEXT_TRANSFORM_CAPITALIZE;
      else if (strcmp(v, "uppercase") == 0) style_options.text_transform |= GLAYINLINE_TEXT_TRANSFORM_UPPERCASE;
      else if (strcmp(v, "lowercase") == 0) style_options.text_transform |= GLAYINLINE_TEXT_TRANSFORM_LOWERCASE;
      else if (strcmp(v, "full-width") == 0) style_options.text_transform |= GLAYINLINE_TEXT_TRANSFORM_FULL_WIDTH;
      else if (strcmp(v, "full-size-kana") == 0) style_options.text_transform |= GLAYINLINE_TEXT_TRANSFORM_FULL_SIZE_KANA;
      else style_options.text_transform = GLAYINLINE_TEXT_TRANSFORM_NONE;
    }
    else if (strcmp(argv[a], "--case-tailoring") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      style_options.case_tailoring = strcmp(v, "turkic") == 0 ? GLAYINLINE_CASE_TAILORING_TURKIC
          : strcmp(v, "lithuanian") == 0 ? GLAYINLINE_CASE_TAILORING_LITHUANIAN
          : GLAYINLINE_CASE_TAILORING_NONE;
    }
    else if (strcmp(argv[a], "--space-share") == 0 && a + 1 < argc) {
      options.space_share = atof(argv[++a]);
    }
    else if (strcmp(argv[a], "--word-spacing") == 0 && a + 1 < argc) {
      style_options.word_spacing = (double)llround(atof(argv[++a]) * 64.0);
    }
    else if (strcmp(argv[a], "--line-height-multiple") == 0 && a + 1 < argc) {
      style_options.line_height.kind = GLAYINLINE_LINE_HEIGHT_MULTIPLE;
      style_options.line_height.value = atof(argv[++a]);
    }
    else if (strcmp(argv[a], "--line-height-length") == 0 && a + 1 < argc) {
      style_options.line_height.kind = GLAYINLINE_LINE_HEIGHT_LENGTH;
      style_options.line_height.value = trunc(atof(argv[++a]) * 64.0 + 0.5);
    }
    else if (strcmp(argv[a], "--vertical-align") == 0 && a + 1 < argc) {
      char * v = argv[++a];
      char * colon = strchr(v, ':');
      double amount = 0;
      if (colon) {
        *colon++ = 0;
        amount = atof(colon);
      }
      shorthand_vertical_align(v, &style_options.alignment, &style_options.baseline_shift);
      style_options.baseline_shift_value = style_options.baseline_shift == GLAYINLINE_BASELINE_SHIFT_PERCENTAGE
          ? amount
          : (double)llround(amount * 64.0);
    }
    else if (strcmp(argv[a], "--second-vertical-align") == 0 && a + 1 < argc) {
      char * v = argv[++a];
      char * colon = strchr(v, ':');
      double amount = 0;
      if (colon) {
        *colon++ = 0;
        amount = atof(colon);
      }
      shorthand_vertical_align(v, &second_style_options.alignment, &second_style_options.baseline_shift);
      second_style_options.baseline_shift_value = second_style_options.baseline_shift
              == GLAYINLINE_BASELINE_SHIFT_PERCENTAGE
          ? amount
          : (double)llround(amount * 64.0);
    }
    else if (strcmp(argv[a], "--caps") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      style_options.caps = strcmp(v, "small-caps") == 0 ? GFNT_CAPS_SMALL
          : strcmp(v, "all-small-caps") == 0 ? GFNT_CAPS_ALL_SMALL
          : strcmp(v, "petite-caps") == 0 ? GFNT_CAPS_PETITE
          : strcmp(v, "all-petite-caps") == 0 ? GFNT_CAPS_ALL_PETITE
          : strcmp(v, "unicase") == 0 ? GFNT_CAPS_UNICASE
          : strcmp(v, "titling-caps") == 0 ? GFNT_CAPS_TITLING
          : GFNT_CAPS_NORMAL;
    }
    else if (strcmp(argv[a], "--position") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      style_options.position = strcmp(v, "sub") == 0 ? GFNT_POSITION_SUB
          : strcmp(v, "super") == 0 ? GFNT_POSITION_SUPER : GFNT_POSITION_NORMAL;
    }
    else if (strcmp(argv[a], "--no-synthesis") == 0 && a + 1 < argc) {
      const char * v = argv[++a];
      style_options.forbid_synthesis = (strstr(v, "small-caps") ? GFNT_SYNTHESIS_NO_SMALL_CAPS : 0u)
          | (strstr(v, "position") ? GFNT_SYNTHESIS_NO_POSITION : 0u);
    }
    else if (strcmp(argv[a], "--size-adjust") == 0 && a + 1 < argc) {
      /* CSS syntax: [metric] (number | from-font), the metric ex-height when it is left out. */
      const char * v = argv[++a];
      const char * rest = strchr(v, ' ');
      const char * amount = rest ? rest + 1 : v;
      style_options.size_adjust.metric = GLAYINLINE_SIZE_ADJUST_EX_HEIGHT;
      if (rest) {
        style_options.size_adjust.metric = strncmp(v, "cap-height", 10) == 0 ? GLAYINLINE_SIZE_ADJUST_CAP_HEIGHT
            : strncmp(v, "ch-width", 8) == 0 ? GLAYINLINE_SIZE_ADJUST_CH_WIDTH
            : strncmp(v, "ic-width", 8) == 0 ? GLAYINLINE_SIZE_ADJUST_IC_WIDTH
            : strncmp(v, "ic-height", 9) == 0 ? GLAYINLINE_SIZE_ADJUST_IC_HEIGHT
            : GLAYINLINE_SIZE_ADJUST_EX_HEIGHT;
      }
      style_options.size_adjust.from_font = strcmp(amount, "from-font") == 0;
      style_options.size_adjust.value = style_options.size_adjust.from_font ? 0 : atof(amount);
    }
    else if (strcmp(argv[a], "--letter-spacing") == 0 && a + 1 < argc) {
      style_options.letter_spacing = (double)llround(atof(argv[++a]) * 64.0);
    }
    else if (strcmp(argv[a], "--text-indent") == 0 && a + 1 < argc) {
      options.text_indent = (double)llround(atof(argv[++a]) * 64.0);
    }
    else if (strcmp(argv[a], "--hanging-indent") == 0) {
      options.hanging_indent = true;
    }
    else if (strcmp(argv[a], "--grid") == 0) {
      out_grid = 1;
    }
    else if (strcmp(argv[a], "--strut") == 0) {
      options.strut = true;
    }
    else if (strcmp(argv[a], "--hyphens") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.hyphens = strcmp(v, "none") == 0 ? GLAYINLINE_HYPHENS_NONE
          : strcmp(v, "manual-pango") == 0 ? GLAYINLINE_HYPHENS_MANUAL_PANGO : GLAYINLINE_HYPHENS_MANUAL;
    }
    else if (strcmp(argv[a], "--orient") == 0 && a + 1 < argc) {
      const char * v = argv[++a];

      options.text_orientation = strcmp(v, "upright") == 0 ? GLAYINLINE_ORIENT_UPRIGHT
          : strcmp(v, "sideways") == 0 ? GLAYINLINE_ORIENT_SIDEWAYS
          : strcmp(v, "mixed-pango") == 0 ? GLAYINLINE_ORIENT_MIXED_PANGO : GLAYINLINE_ORIENT_MIXED;
    }
    else if (strcmp(argv[a], "--fallback") == 0 && a + 1 < argc) {
      fallback_path = argv[++a];
    }
    else if (argv[a][0] != '-') {
      path = argv[a];
    }
    else {
      fprintf(stderr, "unknown option %s\n", argv[a]);
      return 2;
    }
  }
  if (!path) {
    fprintf(stderr, "usage: layout-inline [options] <font>\n");
    return 2;
  }
  gfnt_error_clear(&font_error);
  glayinline_error_clear(&error);
  if (gfnt_blob_create_file(path, NULL, NULL, &blob, &font_error) != GFNT_OK
      || gfnt_face_load(blob, index, NULL, NULL, &face, &font_error) != GFNT_OK) {
    gfnt_error_dump(&font_error, stderr);
    gfnt_blob_destroy(blob);
    return 1;
  }
  if (fallback_path
      && (gfnt_blob_create_file(fallback_path, NULL, NULL, &fallback_blob, &font_error) != GFNT_OK
          || gfnt_face_load(fallback_blob, 0, NULL, NULL, &fallback, &font_error) != GFNT_OK)) {
    gfnt_error_dump(&font_error, stderr);
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
    gfnt_blob_destroy(fallback_blob);
    return 1;
  }
  while (read_line(&line, &cap, stdin)) {
    char * tab = strchr(line, '\t');
    double width;
    char * hex;
    size_t n = 0;
    char * text;

    if (!tab) {
      continue;
    }
    *tab = 0;
    width = line[0] == 'u' ? GLAYINLINE_UNBOUNDED : strtod(line, NULL);
    hex = tab + 1;
    text = malloc(strlen(hex) / 2 + 1);
    if (!text) {
      return 1;
    }
    for (; hexval(hex[0]) >= 0 && hexval(hex[1]) >= 0; hex += 2) {
      text[n++] = (char)(hexval(hex[0]) * 16 + hexval(hex[1]));
    }
    flow.width = width;
    answer(face, fallback, text, n, width, size, &options, &style_options,
        split_at, second_size, &second_style_options, object_at,
        have_object ? &inline_object : NULL, have_flow ? &flow : NULL,
        have_decoration, decoration_line, decoration_offset, decoration_thickness,
        decoration_skip_ink, have_decoration_range ? decoration_start : 0,
        have_decoration_range ? decoration_end : n);
    free(text);
  }
  free(line);
  gfnt_face_free(face);
  gfnt_face_free(fallback);
  gfnt_blob_destroy(blob);
  gfnt_blob_destroy(fallback_blob);
  return 0;
}
