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

/** A width of whole steps and what the grid left out of the objects and edges in it, in LI_PART_ONE to the step. */
static int64_t whole_width(int64_t steps, int64_t part) {
  return steps * LI_PART_ONE + part;
}

static void width_out(int64_t whole, GFNT_F26Dot6 * out, LI_Part * part) {
  const int64_t steps = glayinline_lay_part_steps(whole);

  *out = (GFNT_F26Dot6)steps;
  if (part) *part = (LI_Part)(whole - steps * LI_PART_ONE);
}

GLAYINLINE_Result glayinline_engine_paragraph_min_content(const LI_Paragraph * p,
    GFNT_F26Dot6 * out, LI_Part * part) {
  /* The widest is in LI_PART_ONE to the step, the rest in steps. */
  int64_t total = 0, fit = 0, fit_part = 0, widest = 0, end_extra = 0;
  bool line_start = true;
  size_t seg = 0;   /* the first unit of the stretch being measured */
  int64_t end_part = 0;   /* what end_extra leaves out */
  size_t hang_from = 0;   /* past the last unit of the stretch that does not hang */
  LI_RubyReach reach = {0};
  size_t goes_on = 0;   /* where the ruby base ends that the stretch starts in */
  int64_t begun = 0;    /* and what its last piece has added */

  if (!p || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  for (size_t j = 0; j < p->unit_count; j++) {
    const Unit * u = &p->units[j];
    int64_t trim_current = 0, trim_previous = 0;
    int64_t shown;
    const bool inside = p->ruby_divisible && j + 1 < p->unit_count && glayinline_lay_ruby_inside(p, j);
    /* Whether a stretch ends at this unit: the room a cloned end edge takes counts where one does. (In a ruby base, whose
     * spaces are part of its share, they stay with what is before them, as where a line is broken.) */
    /* Under `auto-phrase` a phrase is not broken to make the block narrower. */
    const bool ends = u->hard || (u->opportunity && !glayinline_lay_within_phrase(p, seg, j + 1)
            && !(u->hyphen && glayinline_lay_unit_rules(p, u)->word_break == GLAYINLINE_WORD_BREAK_AUTO_PHRASE))
        || ((glayinline_lay_cut_rules(p, u)->overflow_wrap == GLAYINLINE_OVERFLOW_WRAP_ANYWHERE
             || glayinline_lay_cut_rules(p, u)->word_break == GLAYINLINE_WORD_BREAK_BREAK_WORD)
            && u->emergency && !(inside && p->units[j + 1].space && glayinline_lay_spaces_hang(p, &p->units[j + 1])));

    if (line_start) total += u->rare->line_lead;   /* a cloned start edge repeats where a stretch starts inside its element */

    glayinline_lay_text_spacing_trims(p, j, line_start, j && !glayinline_lay_ends_line(&p->units[j - 1]), &trim_current, &trim_previous);
    if (j && !p->units[j - 1].hard && !p->units[j - 1].opportunity) {
      total += p->units[j - 1].autospace_after;
    }
    if (trim_previous) {
      total -= trim_previous;
      fit -= trim_previous;
    }
    int64_t unit_width = glayinline_lay_eff_width_at(p, seg, j, total, 0);
    /* At most what the unit occupies: nothing from one negative spacing has given a negative width. */
    trim_current = glayinline_lay_trim_clamp(p, j, trim_current, unit_width);
    total += unit_width - trim_current;
    if (p->annotation_count) {
      LI_RubyGive ruby;
      glayinline_lay_ruby_reach(p, seg, j, &reach);
      while (glayinline_lay_ruby_giveback(p, seg, j, &reach, &ruby)) {
        total -= ruby.amount;
        glayinline_lay_ruby_note_give(p, &reach, &ruby);
      }
      glayinline_lay_ruby_past(p, j, unit_width, &reach);
      if (j + 1 == goes_on) total += begun = glayinline_lay_ruby_pieces(p, seg, goes_on, NULL, NULL);
    }
    if (!u->hard && (!u->space || !glayinline_lay_spaces_hang(p, u))) {
      hang_from = j + 1;
      fit = total;
      if (p->part_sums) fit_part = glayinline_lay_line_rest(p, seg, j + 1);
      end_extra = u->rare->line_trail;
      end_part = p->edge_parts ? p->edge_parts[j].trail : 0;
      if (!u->hard && !u->space && !glayinline_lay_preformatted(p, u)
          && (u->opportunity || j + 1 == p->unit_count || p->units[j + 1].space)) {
        /* What hangs without condition takes no room where a stretch ends after it. */
        /* Nor does what hangs conditionally (css-text-3 8.1, "not taken into account when computing min-content
           sizes"): it is measured as in a line with no room. */
        fit -= p->hang_mixed
            ? glayinline_lay_hang_line(p, seg, j + 1, total, 0, NULL, NULL, NULL, NULL, NULL)
            : glayinline_lay_hang_end(p, j, j + 1, unit_width - trim_current, total, 0);
      }
    }
    if (total > INT32_MAX || total < INT32_MIN || fit > INT32_MAX || fit < INT32_MIN) {
      return GLAYINLINE_ERR_INVALID;
    }
    const bool last = j + 1 == p->unit_count;
    int64_t hung_part = 0;
    const int64_t hung_width = ends || last ? glayinline_lay_hung_edges(p, seg, hang_from, j + 1, &hung_part) : 0;
    // A stretch that ends at a hyphenation point ends in the hyphen; the end of the text is not one.
    int64_t hyphen_part = 0;
    shown = fit + hung_width + (ends ? end_extra : 0) + (u->hyphen && u->opportunity && !last
                       ? glayinline_lay_hyphen_room(p, u, &hyphen_part) : 0);
    if (!u->hard && u->opportunity && glayinline_lay_text_spacing_end_fit_trim(p, j)
        && glayinline_lay_text_spacing_punctuation(p, u) == TEXT_SPACING_CLOSE) {
      int64_t trim_end = glayinline_lay_text_spacing_half_ic(p, j);
      if (trim_end && shown >= trim_end) shown -= trim_end;
    }
    /* A stretch that ends in a ruby base is as wide as its piece of it; one that has not ended there yet says nothing. */
    if (inside && ends) {
      shown += glayinline_lay_ruby_pieces(p, seg, j + 1, NULL, NULL) - begun + glayinline_lay_ruby_hung(&reach, j + 1);
    }
    if (shown > INT32_MAX || shown < INT32_MIN) return GLAYINLINE_ERR_INVALID;
    const int64_t ended = fit_part + hung_part + hyphen_part + (ends ? end_part : 0);
    if ((!inside || ends) && whole_width(shown, ended) > widest) {
      widest = whole_width(shown, ended);
    }
    if (ends) {
      total = fit = fit_part = end_extra = end_part = begun = 0;
      hang_from = j + 1;
      line_start = true;
      seg = j + 1;
      goes_on = p->ruby_divisible ? glayinline_lay_ruby_goes_on(p, seg) : 0;
    }
    else line_start = false;
  }
  if (whole_width(p->trail_empty_width, p->trail_empty_part) > widest) widest = whole_width(p->trail_empty_width, p->trail_empty_part);
  {
    // A tab at the start of a stretch is a whole tab stop wide there and only the way to the next
    // stop in the unbroken line, so the stretches can add up to more than the line: a width at
    // which the line does not wrap needs no more than the line.
    GFNT_F26Dot6 max = 0;
    LI_Part max_part = 0;

    if (glayinline_engine_paragraph_max_content(p, &max, &max_part) != GLAYINLINE_OK) return GLAYINLINE_ERR_INVALID;
    if (widest > max * LI_PART_ONE + max_part) {
      widest = max * LI_PART_ONE + max_part;
    }
  }
  width_out(widest, out, part);
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_engine_paragraph_max_content(const LI_Paragraph * p,
    GFNT_F26Dot6 * out, LI_Part * part) {
  int64_t total = 0, fit = 0, fit_part = 0, widest = 0, end_trim = 0, end_extra = 0;
  int64_t spaced = 0;   /* `total` where only spaces that count before a forced break follow the text, else 0 */
  size_t spaced_to = 0;    /* past the last of them */
  bool line_start = true;
  size_t seg = 0;   /* the first unit of the stretch being measured */
  int64_t end_part = 0;   /* what end_extra leaves out */
  size_t hang_from = 0;   /* past the last unit of the stretch that does not hang */
  LI_RubyReach reach = {0};

  if (!p || !out) {
    return GLAYINLINE_ERR_INVALID;
  }
  for (size_t j = 0; j < p->unit_count; j++) {
    const Unit * u = &p->units[j];
    int64_t trim_current = 0, trim_previous = 0;

    if (line_start) total += u->rare->line_lead;   /* a cloned start edge repeats where a line starts inside its element */
    glayinline_lay_text_spacing_trims(p, j, line_start, j && !glayinline_lay_ends_line(&p->units[j - 1]), &trim_current, &trim_previous);
    if (j && !glayinline_lay_ends_line(&p->units[j - 1])) total += p->units[j - 1].autospace_after;
    if (trim_previous) {
      total -= trim_previous;
      fit -= trim_previous;
    }
    int64_t unit_width = glayinline_lay_eff_width_at(p, seg, j, total, 0);
    /* At most what the unit occupies: nothing from one negative spacing has given a negative width. */
    trim_current = glayinline_lay_trim_clamp(p, j, trim_current, unit_width);
    total += unit_width - trim_current;
    if (p->annotation_count) {
      LI_RubyGive ruby;
      glayinline_lay_ruby_reach(p, seg, j, &reach);
      while (glayinline_lay_ruby_giveback(p, seg, j, &reach, &ruby)) total -= ruby.amount;
      glayinline_lay_ruby_past(p, j, unit_width, &reach);
    }
    if (!u->hard && (!u->space || !glayinline_lay_spaces_hang(p, u))) {
      hang_from = j + 1;
      fit = total;
      if (p->part_sums) fit_part = glayinline_lay_line_rest(p, seg, j + 1);
      end_extra = u->rare->line_trail;
      end_part = p->edge_parts ? p->edge_parts[j].trail : 0;
      end_trim = 0;
      // `trim-both` trims a closing mark at the end of every line, so a line that ends at this unit is
      // that much narrower.
      if (glayinline_lay_text_spacing_end_always_trim(p, j) && glayinline_lay_text_spacing_punctuation(p, u) == TEXT_SPACING_CLOSE) {
        end_trim = glayinline_lay_text_spacing_half_ic(p, j);
        if (end_trim > unit_width) end_trim = unit_width > 0 ? unit_width : 0;
      }
      spaced = 0;
    }
    else if (!glayinline_lay_unit_of_break(p, u)) {
      spaced = !p->options.annotation_text && glayinline_lay_space_may_fit(p, u) ? total : 0;
      spaced_to = j + 1;
    }
    /* What hangs conditionally is "taken into account for max-content sizes" (css-text-3 8.1). */
    const bool line_ends = glayinline_lay_ends_line(u) || j + 1 == p->unit_count;
    if (spaced > fit && line_ends) {
      hang_from = spaced_to;
      fit = spaced;
      if (p->part_sums) fit_part = glayinline_lay_line_rest(p, seg, spaced_to);
      end_extra = u->rare->line_trail;
      end_part = p->edge_parts ? p->edge_parts[j].trail : 0;
      end_trim = 0;
    }
    if (total > INT32_MAX || total < INT32_MIN || fit > INT32_MAX || fit < INT32_MIN) {
      return GLAYINLINE_ERR_INVALID;
    }
    if (!u->hard && !u->space && (u->forced || j + 1 == p->unit_count || p->units[j + 1].hard)) {
      end_trim += p->hang_mixed
          ? glayinline_lay_hang_line(p, seg, j + 1, fit, LI_LAYOUT_UNBOUNDED, NULL, NULL, NULL, NULL, NULL)
          : glayinline_lay_hang_end(p, j, j + 1, unit_width - trim_current, fit, LI_LAYOUT_UNBOUNDED);
    }
    if (whole_width(fit - end_trim, fit_part) > widest) {
      widest = whole_width(fit - end_trim, fit_part);
    }
    if (line_ends) {   /* so a cloned end edge repeats, and the edges at what hangs stand after the text */
      int64_t hung_part;
      const int64_t shown = fit - end_trim + end_extra + glayinline_lay_hung_edges(p, seg, hang_from, j + 1, &hung_part);

      if (shown > INT32_MAX || shown < INT32_MIN) return GLAYINLINE_ERR_INVALID;
      if (whole_width(shown, fit_part + end_part + hung_part) > widest) widest = whole_width(shown, fit_part + end_part + hung_part);
    }
    if (glayinline_lay_ends_line(u)) {
      end_trim = 0;
      end_extra = end_part = 0;
      total = fit = fit_part = spaced = 0;
      hang_from = j + 1;
      line_start = true;
      seg = j + 1;
    }
    else line_start = false;
  }
  if (whole_width(p->trail_empty_width, p->trail_empty_part) > widest) widest = whole_width(p->trail_empty_width, p->trail_empty_part);
  width_out(widest, out, part);
  return GLAYINLINE_OK;
}
