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
 * Lay a paragraph out and draw it.
 *
 * Usage: layout-inline-paragraph [--size PX] [--width PX] [--align start|end|left|right|center|justify]
 *            [--bidi ltr|rtl|auto] [--margin PX] [--guides]
 *            [--mode horizontal|vertical-rl|vertical-lr|sideways-rl|sideways-lr]
 *            [--orient mixed|mixed-pango|upright|sideways]
 *            [--justify auto|inter-word|inter-character|kashida|none] [--space-share 0..1]
 *            [--justify-last] [--fallback <font>] <font> <out.pgm> <text>
 *
 * One face, one size, black ink on white as a binary PGM. The lines come from
 * glayinline_paragraph_layout(): where they break, where each glyph sits, and for a
 * justified line how far its spaces were widened. `--guides` draws the column's
 * left and right edges in gray, so a justified paragraph can be seen to end on
 * the right edge and the others to fall short of it. In a vertical mode `--width` is the room along
 * the lines (a height), the guides are the top and bottom edges, and a turned glyph is drawn upright
 * and its coverage turned a quarter, which is exact.
 */

#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/font/font.h>
#include <ghoti.io/layout-inline/layout.h>
#include <ghoti.io/font/raster.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char ** argv) {
  if (argc == 1) {   // run bare: nothing to do, which is a skip and not a failure
    fprintf(stderr, "usage: %s [options] <font> <out.pgm> <text>\n", argv[0]);
    return 77;
  }
  const char * path = NULL, * out_path = NULL, * text = NULL;
  unsigned size = 20;
  int width = 520, margin = 24;
  bool guides = false;
  GLAYINLINE_ParagraphOptions options;
  GFNT_Blob * blob = NULL;
  GFNT_Face * face = NULL;
  GLAYINLINE_Error error;
  GFNT_Error font_error;
  const GFNT_Face * faces[2];
  const char * fallback = NULL;
  GFNT_Blob * fallback_blob = NULL;
  GFNT_Face * fallback_face = NULL;
  GLAYINLINE_TextSpan span;
  GLAYINLINE_Paragraph * paragraph = NULL;
  GLAYINLINE_Layout layout;
  uint8_t * canvas;
  int w, h;

  memset(&options, 0, sizeof options);
  memset(&layout, 0, sizeof layout);
  for (int a = 1; a < argc; a++) {
    if (!strcmp(argv[a], "--size") && a + 1 < argc) size = (unsigned)atoi(argv[++a]);
    else if (!strcmp(argv[a], "--width") && a + 1 < argc) width = atoi(argv[++a]);
    else if (!strcmp(argv[a], "--margin") && a + 1 < argc) margin = atoi(argv[++a]);
    else if (!strcmp(argv[a], "--guides")) guides = true;
    else if (!strcmp(argv[a], "--align") && a + 1 < argc) {
      const char * v = argv[++a];

      options.align = !strcmp(v, "end") ? GLAYINLINE_ALIGN_END
          : !strcmp(v, "left") ? GLAYINLINE_ALIGN_LEFT
          : !strcmp(v, "right") ? GLAYINLINE_ALIGN_RIGHT
          : !strcmp(v, "center") ? GLAYINLINE_ALIGN_CENTER
          : !strcmp(v, "justify") ? GLAYINLINE_ALIGN_JUSTIFY : GLAYINLINE_ALIGN_START;
    }
    else if (!strcmp(argv[a], "--mode") && a + 1 < argc) {
      const char * v = argv[++a];

      options.writing_mode = !strcmp(v, "vertical-rl") ? GLAYINLINE_WRITING_VERTICAL_RL
          : !strcmp(v, "vertical-lr") ? GLAYINLINE_WRITING_VERTICAL_LR
          : !strcmp(v, "sideways-rl") ? GLAYINLINE_WRITING_SIDEWAYS_RL
          : !strcmp(v, "sideways-lr") ? GLAYINLINE_WRITING_SIDEWAYS_LR : GLAYINLINE_WRITING_HORIZONTAL_TB;
    }
    else if (!strcmp(argv[a], "--orient") && a + 1 < argc) {
      const char * v = argv[++a];

      options.text_orientation = !strcmp(v, "upright") ? GLAYINLINE_ORIENT_UPRIGHT
          : !strcmp(v, "sideways") ? GLAYINLINE_ORIENT_SIDEWAYS
          : !strcmp(v, "mixed-pango") ? GLAYINLINE_ORIENT_MIXED_PANGO : GLAYINLINE_ORIENT_MIXED;
    }
    else if (!strcmp(argv[a], "--justify") && a + 1 < argc) {
      const char * v = argv[++a];

      options.justify = !strcmp(v, "inter-word") ? GLAYINLINE_JUSTIFY_INTER_WORD
          : !strcmp(v, "inter-character") ? GLAYINLINE_JUSTIFY_INTER_CHARACTER
          : !strcmp(v, "kashida") ? GLAYINLINE_JUSTIFY_KASHIDA
          : !strcmp(v, "none") ? GLAYINLINE_JUSTIFY_NONE : GLAYINLINE_JUSTIFY_AUTO;
    }
    else if (!strcmp(argv[a], "--fallback") && a + 1 < argc) fallback = argv[++a];
    else if (!strcmp(argv[a], "--justify-last")) {
      options.justify_last = true;
    }
    else if (!strcmp(argv[a], "--space-share") && a + 1 < argc) {
      options.space_share = atof(argv[++a]);
    }
    else if (!strcmp(argv[a], "--bidi") && a + 1 < argc) {
      const char * v = argv[++a];

      options.direction = !strcmp(v, "rtl") ? GFNT_BIDI_RTL
          : !strcmp(v, "auto") ? GFNT_BIDI_AUTO : GFNT_BIDI_LTR;
    }
    else if (argv[a][0] != '-' && !path) path = argv[a];
    else if (argv[a][0] != '-' && !out_path) out_path = argv[a];
    else if (argv[a][0] != '-' && !text) text = argv[a];
    else { fprintf(stderr, "unknown option %s\n", argv[a]); return 2; }
  }
  if (!path || !out_path || !text) {
    fprintf(stderr, "usage: layout-inline-paragraph [options] <font> <out.pgm> <text>\n");
    return 2;
  }
  glayinline_error_clear(&error);
  gfnt_error_clear(&font_error);
  if (gfnt_blob_create_file(path, NULL, NULL, &blob, &font_error) != GFNT_OK
      || gfnt_face_load(blob, 0, NULL, NULL, &face, &font_error) != GFNT_OK) {
    gfnt_error_dump(&font_error, stderr);
    return 1;
  }
  faces[0] = face;
  if (fallback) {
    if (gfnt_blob_create_file(fallback, NULL, NULL, &fallback_blob, &font_error) != GFNT_OK
        || gfnt_face_load(fallback_blob, 0, NULL, NULL, &fallback_face, &font_error) != GFNT_OK) {
      gfnt_error_dump(&font_error, stderr);
      return 1;
    }
    faces[1] = fallback_face;
  }
  memset(&span, 0, sizeof span);
  span.length = strlen(text);
  span.style.faces = faces;
  span.style.face_count = fallback ? 2 : 1;
  span.style.size = (double)(size * 64);
  /* This driver measures in 64ths of a CSS pixel (its 26.6 output format), so it says so. */
  options.css_px_per_unit = 1.0 / 64;
  if (glayinline_paragraph_create(text, span.length, &span, 1, &options, NULL, &paragraph,
          &error) != GLAYINLINE_OK
      || glayinline_paragraph_layout(paragraph, (double)(width * 64), &layout, &error)
          != GLAYINLINE_OK) {
    glayinline_error_dump(&error, stderr);
    return 1;
  }
  w = (int)ceil(layout.width / 64.0) + 2 * margin;
  h = (int)ceil(layout.height / 64.0) + 2 * margin;
  canvas = malloc((size_t)w * h);
  memset(canvas, 255, (size_t)w * h);
  if (guides) {
    if (options.writing_mode == GLAYINLINE_WRITING_HORIZONTAL_TB) {
      for (int y = 0; y < h; y++) {
        canvas[(size_t)y * w + margin - 1] = 200;
        canvas[(size_t)y * w + margin + width] = 200;
      }
    }
    else {
      for (int x = 0; x < w; x++) {
        canvas[(size_t)(margin - 1) * w + x] = 200;
        canvas[(size_t)(margin + width) * w + x] = 200;
      }
    }
  }
  for (size_t i = 0; i < layout.line_count; i++) {
    const GLAYINLINE_Line * line = &layout.lines[i];

    for (size_t k = 0; k < line->run_count; k++) {
      const GLAYINLINE_LineRun * run = &line->runs[k];

      for (size_t g = 0; g < run->glyph_count; g++) {
        const GLAYINLINE_PlacedGlyph * pg = &run->glyphs[g];
        GFNT_RasterOptions ro;
        GFNT_Coverage cov;
        const bool turned = run->orientation == GLAYINLINE_ORIENT_RUN_CW
            || run->orientation == GLAYINLINE_ORIENT_RUN_CCW;
        int gx = turned ? (int)lround(pg->x / 64.0) : (int)floor(pg->x / 64.0);
        int gy = (int)lround(pg->y / 64.0);

        memset(&ro, 0, sizeof ro);
        // Advances here are fractional and the oracles compare unfitted shapes, so the
        // glyphs are drawn as the font drew them.
        ro.hint_mode = GFNT_HINT_MODE_NONE;
        ro.origin_x = turned ? 0 : (GFNT_F26Dot6)llround(pg->x) - gx * 64;
        if (gfnt_face_render_glyph(run->face, pg->glyph, size, &ro, NULL, &cov, NULL)
                != GFNT_OK) {
          continue;
        }
        for (uint32_t row = 0; row < cov.height; row++) {
          for (uint32_t col = 0; col < cov.width; col++) {
            // A glyph pixel is (u, v) right of and above the origin. Drawn as it is, the page
            // offset is (u, -v); turned a quarter clockwise it is (v, u) and counterclockwise
            // (-v, -u), the pixel's own square landing on the square it covers.
            int u = cov.left + (int)col, v = cov.top - (int)row - 1;
            int x, y;

            if (run->orientation == GLAYINLINE_ORIENT_RUN_CW) {
              x = margin + gx + v;
              y = margin + gy + u;
            }
            else if (run->orientation == GLAYINLINE_ORIENT_RUN_CCW) {
              x = margin + gx - v - 1;
              y = margin + gy - u - 1;
            }
            else {
              x = margin + gx + u;
              y = margin + gy - v - 1;
            }

            if (x >= 0 && y >= 0 && x < w && y < h) {
              int ink = cov.data[row * cov.stride + col];
              int v = canvas[(size_t)y * w + x] - ink;

              canvas[(size_t)y * w + x] = (uint8_t)(v < 0 ? 0 : v);
            }
          }
        }
        gfnt_coverage_destroy(&cov);
      }
    }
    printf("line %zu: bytes %zu..%zu, x %.2f, width %.2f%s\n", i, line->start, line->end,
        line->offset / 64.0, line->extent / 64.0, line->justified ? ", justified" : "");
  }
  {
    FILE * out = fopen(out_path, "wb");

    if (!out) {
      perror(out_path);
      return 1;
    }
    fprintf(out, "P5\n%d %d\n255\n", w, h);
    fwrite(canvas, 1, (size_t)w * h, out);
    fclose(out);
  }
  free(canvas);
  glayinline_layout_free(&layout);
  glayinline_paragraph_free(paragraph);
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  gfnt_face_free(fallback_face);
  gfnt_blob_destroy(fallback_blob);
  return 0;
}
