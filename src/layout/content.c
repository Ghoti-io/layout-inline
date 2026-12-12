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
 * Min-content and max-content widths.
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

/* ------------------------------------------------------------ content widths */

GLAYINLINE_Result glayinline_engine_paragraph_min_content(const LI_Paragraph * p,
    GFNT_F26Dot6 * out) {
  int64_t total = 0, fit = 0, widest = 0, end_extra = 0;
  bool line_start = true;
  size_t seg = 0;   /* the first unit of the stretch being measured */

  if (!p || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  for (size_t j = 0; j < p->unit_count; j++) {
    const Unit * u = &p->units[j];
    int64_t trim_current = 0, trim_previous = 0;
    int64_t shown;
    /* Whether a stretch ends at this unit: the room a cloned end edge takes counts where one does. */
    const bool ends = u->hard || u->opportunity
        || ((glayinline_lay_unit_rules(p, u)->overflow_wrap == GLAYINLINE_OVERFLOW_WRAP_ANYWHERE
             || glayinline_lay_unit_rules(p, u)->word_break == GLAYINLINE_WORD_BREAK_BREAK_WORD)
            && u->emergency);

    if (line_start) total += u->line_lead;   /* a cloned start edge repeats where a stretch starts inside its element */

    glayinline_lay_text_spacing_trims(p, j, line_start, j && !glayinline_lay_ends_line(&p->units[j - 1]), &trim_current, &trim_previous);
    if (j && !p->units[j - 1].hard && !p->units[j - 1].opportunity) {
      total += p->units[j - 1].autospace_after;
    }
    if (trim_previous) {
      total -= trim_previous;
      fit -= trim_previous;
    }
    int64_t unit_width = glayinline_lay_eff_width(p, u, total);
    /* At most what the unit occupies: nothing from one negative spacing has given a negative width. */
    trim_current = glayinline_lay_trim_clamp(p, j, trim_current, unit_width);
    total += unit_width - trim_current;
    if (!u->hard && (!u->space || !glayinline_lay_spaces_hang(p, u))) {
      fit = total;
      end_extra = u->line_trail;
      if (!u->hard && !u->space && !glayinline_lay_preformatted(p, u)
          && (u->opportunity || j + 1 == p->unit_count || p->units[j + 1].space)) {
        /* What hangs without condition takes no room where a stretch ends after it. */
        fit -= p->hang_mixed
            ? glayinline_lay_hang_line(p, seg, j + 1, total, LI_LAYOUT_UNBOUNDED, NULL, NULL, NULL, NULL, NULL)
            : glayinline_lay_hang_end(p, j, j + 1, unit_width - trim_current, total, LI_LAYOUT_UNBOUNDED);
      }
    }
    if (total > INT32_MAX || total < INT32_MIN || fit > INT32_MAX || fit < INT32_MIN) {
      return GLAYINLINE_ERR_INVALID;
    }
    // A stretch that ends at a hyphenation point ends in the hyphen; the end of the text is not one.
    shown = fit + (ends ? end_extra : 0) + (u->hyphen && u->opportunity && j + 1 < p->unit_count
                       ? p->hyphen_width[p->runs[u->run].span] : 0);
    if (!u->hard && u->opportunity && glayinline_lay_text_spacing_end_fit_trim(p, j)
        && glayinline_lay_text_spacing_punctuation(p, u) == TEXT_SPACING_CLOSE) {
      int64_t trim_end = glayinline_lay_text_spacing_half_ic(p, j);
      if (trim_end && shown >= trim_end) shown -= trim_end;
    }
    if (shown > INT32_MAX || shown < INT32_MIN) return GLAYINLINE_ERR_INVALID;
    if (shown > widest) {
      widest = shown;
    }
    if (ends) {
      total = fit = end_extra = 0;
      line_start = true;
      seg = j + 1;
    }
    else line_start = false;
  }
  if (p->trail_empty_width > widest) widest = p->trail_empty_width;
  {
    // A tab at the start of a stretch is a whole tab stop wide there and only the way to the next
    // stop in the unbroken line, so the stretches can add up to more than the line: a width at
    // which the line does not wrap needs no more than the line.
    GFNT_F26Dot6 max = 0;

    if (glayinline_engine_paragraph_max_content(p, &max) != GLAYINLINE_OK) return GLAYINLINE_ERR_INVALID;
    if (widest > max) {
      widest = max;
    }
  }
  *out = widest;
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_engine_paragraph_max_content(const LI_Paragraph * p,
    GFNT_F26Dot6 * out) {
  int64_t total = 0, fit = 0, widest = 0, end_trim = 0, end_extra = 0;
  bool line_start = true;
  size_t seg = 0;   /* the first unit of the stretch being measured */

  if (!p || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  for (size_t j = 0; j < p->unit_count; j++) {
    const Unit * u = &p->units[j];
    int64_t trim_current = 0, trim_previous = 0;

    if (line_start) total += u->line_lead;   /* a cloned start edge repeats where a line starts inside its element */
    glayinline_lay_text_spacing_trims(p, j, line_start, j && !glayinline_lay_ends_line(&p->units[j - 1]), &trim_current, &trim_previous);
    if (j && !glayinline_lay_ends_line(&p->units[j - 1])) total += p->units[j - 1].autospace_after;
    if (trim_previous) {
      total -= trim_previous;
      fit -= trim_previous;
    }
    int64_t unit_width = glayinline_lay_eff_width(p, u, total);
    /* At most what the unit occupies: nothing from one negative spacing has given a negative width. */
    trim_current = glayinline_lay_trim_clamp(p, j, trim_current, unit_width);
    total += unit_width - trim_current;
    if (!u->hard && (!u->space || !glayinline_lay_spaces_hang(p, u))) {
      fit = total;
      end_extra = u->line_trail;
      end_trim = 0;
      // `trim-both` trims a closing mark at the end of every line, so a line that ends at this unit is
      // that much narrower.
      if (glayinline_lay_text_spacing_end_always_trim(p, j) && glayinline_lay_text_spacing_punctuation(p, u) == TEXT_SPACING_CLOSE) {
        end_trim = glayinline_lay_text_spacing_half_ic(p, j);
        if (end_trim > unit_width) end_trim = unit_width > 0 ? unit_width : 0;
      }
    }
    if (total > INT32_MAX || total < INT32_MIN || fit > INT32_MAX || fit < INT32_MIN) {
      return GLAYINLINE_ERR_INVALID;
    }
    if (!u->hard && !u->space && (u->forced || j + 1 == p->unit_count || p->units[j + 1].hard)) {
      end_trim += p->hang_mixed
          ? glayinline_lay_hang_line(p, seg, j + 1, fit, LI_LAYOUT_UNBOUNDED, NULL, NULL, NULL, NULL, NULL)
          : glayinline_lay_hang_end(p, j, j + 1, unit_width - trim_current, fit, LI_LAYOUT_UNBOUNDED);
    }
    if (fit - end_trim > widest) {
      widest = fit - end_trim;
    }
    if ((glayinline_lay_ends_line(u) || j + 1 == p->unit_count) && fit - end_trim + end_extra > widest) {
      widest = fit - end_trim + end_extra;   /* the line ends here, so a cloned end edge repeats */
    }
    if (glayinline_lay_ends_line(u)) {
      end_trim = 0;
      end_extra = 0;
      total = fit = 0;
      line_start = true;
      seg = j + 1;
    }
    else line_start = false;
  }
  if (p->trail_empty_width > widest) widest = p->trail_empty_width;
  *out = (GFNT_F26Dot6)widest;
  return GLAYINLINE_OK;
}
