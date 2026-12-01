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
 * Vertical text: how each character sits.
 */

#include "engine.h"
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/unicode/bidi.h>
#include <ghoti.io/unicode/break.h>
#include <ghoti.io/unicode/case.h>
#include <ghoti.io/unicode/char.h>
#include <ghoti.io/unicode/norm.h>
#include <ghoti.io/unicode/script.h>
#include <ghoti.io/unicode/utf.h>
#include <stdlib.h>
#include <string.h>
#include "kashida.h"
#include "layout_internal.h"

/* Inside this file only: UAX #50's Tr, which is ORI_UPRIGHT or ORI_SIDEWAYS by whether the face has a vertical form. */
#define ORI_TRANSFORMED_ROTATED 3

/**
 * Whether the face list gives @p cp another glyph when it is set top to bottom (a `vert` or `vrt2`
 * form) than when it is set along a row, in @p out. A shaping failure is returned, not read as "no".
 */
static GLAYINLINE_Result has_vertical_form(const LI_Paragraph * p, const LI_TextStyle * style,
    uint32_t cp, size_t offset, bool * out, GLAYINLINE_Error * error) {
  uint32_t glyph[2] = {0, 0};
  uint32_t face[2] = {0, 0};

  for (int k = 0; k < 2; k++) {
    GFNT_ShapeOptions so;
    GFNT_FaceRuns fr;
    GFNT_Error font_error;
    GFNT_Result shaped;

    memset(&so, 0, sizeof so);
    memset(&fr, 0, sizeof fr);
    gfnt_error_clear(&font_error);
    glayinline_lay_shape_options(p, style, &so);
    so.direction = k ? GFNT_DIRECTION_TTB : GFNT_DIRECTION_LTR;
    shaped = gfnt_faces_shape(style->faces, style->face_count, &cp, 1, &so, p->allocator, &fr,
        &font_error);
    if (shaped != GFNT_OK) {
      return glayinline_lay_error_font(error, shaped, &font_error, offset,
          "could not shape a character to see whether it has a vertical form");
    }
    if (fr.count && fr.runs[0].run.count) {
      glyph[k] = fr.runs[0].run.glyphs[0].glyph;
      face[k] = (uint32_t)fr.runs[0].face;
    }
    gfnt_face_runs_free(&fr);
  }
  *out = glyph[0] != glyph[1] && face[0] == face[1];
  return GLAYINLINE_OK;
}

/** Whether a character takes the orientation of the character it follows. */
bool glayinline_lay_inherits_orientation(uint32_t cp) {
  if (cp == 0x200C || cp == 0x200D || (cp >= 0xFE00 && cp <= 0xFE0F)
      || (cp >= 0xE0100 && cp <= 0xE01EF)) {
    return true;
  }
  return (guni_general_category_mask(cp) & GUNI_GC_MASK_M) != 0;
}

/** How a character sits in vertical text, by the paragraph's orientation option and UAX #50. */
static uint8_t char_orientation_of_class(const LI_Paragraph * p, const LI_TextStyle * style, uint32_t cp);

GLAYINLINE_Result glayinline_lay_char_orientation(const LI_Paragraph * p, const LI_TextStyle * style,
    uint32_t cp, size_t offset, uint8_t * out, GLAYINLINE_Error * error) {
  const uint8_t by_class = char_orientation_of_class(p, style, cp);
  bool form = false;
  GLAYINLINE_Result r;

  if (by_class != ORI_TRANSFORMED_ROTATED) {
    *out = by_class;
    return GLAYINLINE_OK;
  }
  if ((r = has_vertical_form(p, style, cp, offset, &form, error)) != GLAYINLINE_OK) {
    return r;
  }
  *out = form ? ORI_UPRIGHT : ORI_SIDEWAYS;
  return GLAYINLINE_OK;
}

GLAYINLINE_TextOrientation glayinline_lay_orientation_of(const LI_Paragraph * p, const LI_TextStyle * style) {
  switch (style->text_orientation) {
    case GLAYINLINE_SPAN_ORIENT_MIXED:
      return GLAYINLINE_ORIENT_MIXED;
    case GLAYINLINE_SPAN_ORIENT_UPRIGHT:
      return GLAYINLINE_ORIENT_UPRIGHT;
    case GLAYINLINE_SPAN_ORIENT_SIDEWAYS:
      return GLAYINLINE_ORIENT_SIDEWAYS;
    default:
      return p->options.text_orientation;
  }
}

/**
 * How @p cp sits by its span's orientation (or the paragraph's) and UAX #50 alone: ORI_UPRIGHT,
 * ORI_SIDEWAYS, or ORI_TRANSFORMED_ROTATED when that depends on whether the face has a vertical form.
 */
static uint8_t char_orientation_of_class(const LI_Paragraph * p, const LI_TextStyle * style, uint32_t cp) {
  const GLAYINLINE_TextOrientation orientation = glayinline_lay_orientation_of(p, style);

  if (p->mode == GLAYINLINE_WRITING_SIDEWAYS_RL || p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR
      || orientation == GLAYINLINE_ORIENT_SIDEWAYS) {
    return ORI_SIDEWAYS;
  }
  if (orientation == GLAYINLINE_ORIENT_UPRIGHT) {
    return ORI_UPRIGHT;
  }
  if (orientation == GLAYINLINE_ORIENT_MIXED_PANGO) {
    // Pango's natural gravity: UAX #50 with every transformed-rotated character turned whether
    // or not the face has a vertical form for it, three symbols turned that UAX #50 sets
    // upright, and one letter set upright that it turns.
    if (cp == 0x0D4E) {
      return ORI_UPRIGHT;
    }
    if (cp == 0x2B97 || cp == 0x2E50 || cp == 0x2E51
        || guni_vertical_orientation(cp) == GUNI_VO_TRANSFORMED_ROTATED) {
      return ORI_SIDEWAYS;
    }
  }
  switch (guni_vertical_orientation(cp)) {
    case GUNI_VO_UPRIGHT:
    case GUNI_VO_TRANSFORMED_UPRIGHT:
      return ORI_UPRIGHT;
    case GUNI_VO_TRANSFORMED_ROTATED:
      return ORI_TRANSFORMED_ROTATED;
    default:
      return ORI_SIDEWAYS;
  }
}

GLAYINLINE_Result glayinline_lay_string_orientation(const LI_Paragraph * p, size_t span, uint32_t cp,
    size_t offset, uint8_t * out, GLAYINLINE_Error * error) {
  uint8_t ori = ORI_SIDEWAYS;
  GLAYINLINE_Result r;

  if (!p->vertical) {
    *out = GLAYINLINE_ORIENT_RUN_HORIZONTAL;
    return GLAYINLINE_OK;
  }
  if ((r = glayinline_lay_char_orientation(p, &p->styles[span], cp, offset, &ori, error)) != GLAYINLINE_OK) {
    return r;
  }
  *out = ori == ORI_UPRIGHT ? GLAYINLINE_ORIENT_RUN_UPRIGHT : GLAYINLINE_ORIENT_RUN_CW;
  return GLAYINLINE_OK;
}

/**
 * How the hyphen a line ends in sits. In vertical text that reads CSS's way (the columns of
 * `vertical-rl` and `vertical-lr`, orientation mixed or upright) Chromium draws it upright, on
 * the vertical advance, however the letters before it sit; everywhere else it is set as the
 * character it is, which for a hyphen is sideways (and Pango's way, whatever the orientation).
 * -1 means that.
 */
int glayinline_lay_hyphen_orientation(const LI_Paragraph * p, size_t span) {
  const GLAYINLINE_TextOrientation orientation = glayinline_lay_orientation_of(p, &p->styles[span]);

  if ((p->mode == GLAYINLINE_WRITING_VERTICAL_RL || p->mode == GLAYINLINE_WRITING_VERTICAL_LR)
      && (orientation == GLAYINLINE_ORIENT_MIXED || orientation == GLAYINLINE_ORIENT_UPRIGHT)) {
    return GLAYINLINE_ORIENT_RUN_UPRIGHT;
  }
  return -1;
}
