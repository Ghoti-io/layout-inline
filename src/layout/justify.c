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
 * Justification: marking opportunities and spreading a line's slack.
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

/** Whether a unit is a letter of a cursive script. */
static bool joins(const LI_Paragraph * p, const Unit * u) {
  return !u->object && glayinline_lay_letter_spacing_for(p->cps[u->cp_start], (LI_Length){1, 0}).steps == 0;
}

/** The `text-justify` between units @p j and @p next: of the innermost box holding both, which are numbered from the outermost in. */
static GLAYINLINE_Justify justify_between(const LI_Paragraph * p, size_t j, size_t next) {
  uint32_t box = p->bound_rules[p->units[j].cp_end];

  for (size_t k = j + 1; k < next; k++) {
    if (p->bound_rules[p->units[k].cp_end] < box) box = p->bound_rules[p->units[k].cp_end];
  }
  return p->rules[box].justify;
}

/**
 * Mark the opportunity between unit @p j, which has glyphs, and @p next, the next that is not passed over: on the glyph at the edge
 * where it opens.
 */
static void open_after(const LI_Paragraph * p, size_t j, size_t next, uint8_t * gjf) {
  const Unit * u = &p->units[j], * v = &p->units[next];

  if (v->g_hi > v->g_lo && p->runs[v->run].level < p->runs[u->run].level) {
    const bool rtl = (p->runs[v->run].level & 1) != 0;

    gjf[rtl ? v->g_hi - 1 : v->g_lo] |= rtl ? 2 : 1;
  }
  else {
    const bool rtl = (p->runs[u->run].level & 1) != 0;

    gjf[rtl ? u->g_lo : (size_t)u->g_hi - 1] |= rtl ? 1 : 2;
  }
}

/**
 * The justification opportunities of the units [ua, hang_from) of a line, as flags on the glyphs
 * that take the space (bit 0: before the glyph, bit 1: after it, in the order the glyphs are
 * placed). Returns how many there are. Only units with glyphs can hold one, and an invisible formatting character neither has one beside
 * it nor hides the one between what is on its two sides (CSS Text 3 says it of `letter-spacing`: "Spacing must be added as if those
 * characters did not exist in the document"; both pinned browsers justify so).
 */
static size_t mark_justification(const LI_Paragraph * p, size_t ua, size_t hang_from,
    uint8_t * gjf) {
  const GLAYINLINE_Justify mode = p->options.justify;
  size_t n = 0;

  if (mode == GLAYINLINE_JUSTIFY_RUBY) {
    for (size_t j = ua; j + 1 < hang_from; j++) {
      const Unit * u = &p->units[j];
      if (u->g_hi <= u->g_lo || !glayinline_lay_ruby_opportunity(p, j, hang_from, GLAYINLINE_JUSTIFY_RUBY)) continue;
      open_after(p, j, glayinline_lay_next_seen(p, j, hang_from), gjf);
      n++;
    }
    return n;
  }
  for (size_t j = ua; j < hang_from; j++) {
    const Unit * u = &p->units[j];
    const size_t next = glayinline_lay_next_seen(p, j, hang_from);
    const bool more = next < hang_from;

    /* The unit's own `text-justify`, which a box may give, says what the unit offers by itself, and that of the innermost box round it and
     * the next what the two offer between them. */
    const GLAYINLINE_Justify own = p->cp_rules ? glayinline_lay_cp_rules(p, u->cp_start)->justify : mode;
    const GLAYINLINE_Justify between = more && p->bound_rules ? justify_between(p, j, next) : own;

    /* White space that collapsing removed is not there to be widened: the space it left is. */
    if (u->collapsed_away || u->g_hi <= u->g_lo || u->tab || glayinline_lay_passed_over(p, u)) {
      continue;
    }
    if (own == GLAYINLINE_JUSTIFY_RUBY) {
      if (more && glayinline_lay_ruby_opportunity(p, j, hang_from, own)) {
        open_after(p, j, next, gjf);
        n++;
      }
      continue;
    }
    if (between == GLAYINLINE_JUSTIFY_INTER_CHARACTER) {
      // A run of atomic inlines is one typographic character unit, as for letter-spacing (CSS Text 4, `inter-character`).
      // Two letters that join are not spaced apart either ("Cursive Scripts" there), as they are not by letter-spacing.
      if (more && !(u->object && p->units[next].object) && !(joins(p, u) && joins(p, &p->units[next]))) {
        // After the unit in the text: its far edge as the glyphs are placed.
        open_after(p, j, next, gjf);
        n++;
      }
      continue;
    }
    if (u->replaced) {
      continue;   // the autospace gap, not a space to widen
    }
    if (own != GLAYINLINE_JUSTIFY_NONE && own != GLAYINLINE_JUSTIFY_INTER_CHARACTER && (glayinline_lay_space_widens(p, u) || (u->cp_end == u->cp_start + 1 && glayinline_lay_is_word_separator(p->cps[u->cp_start])))) {
      // A space, or another word separator such as the no-break space (both browsers widen it, as CSS Text 3 says).
      gjf[(size_t)u->g_hi - 1] |= 2;
      n++;
      continue;
    }
    if (between == GLAYINLINE_JUSTIFY_AUTO && more) {
      const Unit * v = &p->units[next];

      if (u->combined || glayinline_lay_is_ideographic(p->cps[u->cp_start])) {
        // After an ideograph, whatever follows (a space included).
        open_after(p, j, next, gjf);
        n++;
      }
      else if (!u->object && !u->space && !v->space && !v->tab && v->g_hi > v->g_lo
          && (v->combined || glayinline_lay_is_ideographic(p->cps[v->cp_start]))) {
        // Before an ideograph that follows something else but a space.
        const bool vrtl = (p->runs[v->run].level & 1) != 0;

        gjf[vrtl ? v->g_hi - 1 : v->g_lo] |= vrtl ? 2 : 1;
        n++;
      }
    }
  }
  return n;
}

/**
 * Where justifying the line of the units [ua, ub) may begin: after its last tab, one that hangs at the end included. Widening
 * anything before a tab would move the text off its tab stop, which CSS Text 3 does not let justification do.
 */
static size_t after_tabs(const LI_Paragraph * p, size_t ua, size_t ub) {
  size_t from = ub;

  while (from > ua && !(p->units[from - 1].tab && !p->units[from - 1].collapsed_away)) from--;
  return from;
}

/** Distribute line slack through spaces and any eligible Arabic joining strokes. */
GLAYINLINE_Result glayinline_lay_justify_line(JustificationState * state, LI_Line * line,
    size_t ua, size_t ub, size_t hang_from, GFNT_F26Dot6 natural, GFNT_F26Dot6 width,
    size_t li, size_t total_lines, bool bounded, bool truncated,
    GFNT_F26Dot6 * extra, GFNT_F26Dot6 * extra_rem, GLAYINLINE_Error * error) {
  const LI_Paragraph * p = state->paragraph;
  /* The last line laid is the paragraph's last only where the text ended: a flow that stopped goes on elsewhere. */
  const bool paragraph_last = li + 1 == total_lines && ub >= p->unit_count;
  const bool hard_last = ub > ua && glayinline_lay_ends_line(&p->units[ub - 1]);
  const bool align_last = paragraph_last || hard_last;
  const bool last_justify = p->options.align_last == GLAYINLINE_ALIGN_LAST_JUSTIFY
      || (p->options.align_last == GLAYINLINE_ALIGN_LAST_AUTO && p->options.justify_last);

  if ((p->options.align == GLAYINLINE_ALIGN_JUSTIFY
          || (align_last && p->options.align_last == GLAYINLINE_ALIGN_LAST_JUSTIFY))
      && bounded && !truncated
      && ub > ua && ((align_last && last_justify)
          || (!align_last && !hard_last))) {
    const size_t from = after_tabs(p, ua, ub);
    const size_t opportunities = mark_justification(p, from, hang_from, state->gjf);
    GFNT_F26Dot6 slack = width - natural;
    size_t strokes = 0;

    if (p->kcount && slack > 0) {
      for (size_t j = from; j + 1 < hang_from; j++) {
        const Unit * unit = &p->units[j];

        if (unit->rare->kashida && p->kpoints[unit->rare->kashida - 1].lo >= from
            && p->kpoints[unit->rare->kashida - 1].hi < hang_from) {
          strokes++;
        }
      }
    }
    if ((opportunities || strokes) && slack > 0) {
      GFNT_F26Dot6 spaced = slack;

      if (strokes) {
        GFNT_F26Dot6 want = opportunities
            ? (GFNT_F26Dot6)((int64_t)slack * (0x10000 - p->options.space_share) / 0x10000)
            : slack;
        GFNT_F26Dot6 each = want / (GFNT_F26Dot6)strokes;
        GFNT_F26Dot6 rem = want % (GFNT_F26Dot6)strokes;
        GFNT_F26Dot6 carry = 0;

        for (size_t j = from; j + 1 < hang_from; j++) {
          const Unit * unit = &p->units[j];
          const KPoint * point;
          GFNT_F26Dot6 share;
          PGlyph fit_glyphs[KASHIDA_PROBE];
          KReshape fit;
          bool fits;
          GLAYINLINE_Result r;

          if (!unit->rare->kashida) continue;
          point = &p->kpoints[unit->rare->kashida - 1];
          if (point->lo < from || point->hi >= hang_from) continue;
          share = each + (rem > 0 ? 1 : 0) + carry;
          if (rem > 0) rem--;
          r = glayinline_lay_kashida_fit(p, point, share, fit_glyphs, &fit, &fits, error);
          if (r != GLAYINLINE_OK) return r;
          if (!fits) {
            carry = share;
            continue;
          }
          carry = share - fit.growth;
          if (*state->spool_len + fit.count > *state->spool_cap) {
            size_t cap2 = *state->spool_cap ? *state->spool_cap * 2 : 256;
            PGlyph * grown;

            while (cap2 < *state->spool_len + fit.count) cap2 *= 2;
            grown = state->allocator->realloc_fn(state->allocator->ctx, *state->spool,
                cap2 * sizeof *grown);
            if (!grown) {
              return glayinline_error_set(error, GLAYINLINE_ERR_OOM, 0, GFNT_GLYPH_NONE,
                  "no memory for the layout");
            }
            *state->spool = grown;
            *state->spool_cap = cap2;
          }
          fit.first = *state->spool_len;
          for (size_t q = 0; q < fit.count; q++) {
            (*state->spool)[(*state->spool_len)++] = fit_glyphs[q];
          }
          state->kres[unit->rare->kashida - 1] = fit;
          state->gk[fit.g_lo] = unit->rare->kashida;
          for (size_t g = fit.g_lo + 1; g < fit.g_hi; g++) state->gk[g] = KASHIDA_SKIP;
          spaced -= fit.growth;
        }
      }
      if (opportunities) {
        /* Under ruby-align: space-around one share more is left for the annotation's two ends. */
        const size_t slots = opportunities + (p->options.ruby_spread == 2 ? 1 : 0);
        *extra = spaced / (GFNT_F26Dot6)slots;
        *extra_rem = spaced % (GFNT_F26Dot6)slots;
        line->share = *extra;
        line->share_rest = *extra_rem;
        line->share_count = slots;
      }
      line->justified = true;
    }
    else {
      for (size_t j = from; j < hang_from; j++) {
        for (size_t g = p->units[j].g_lo; g < p->units[j].g_hi; g++) state->gjf[g] = 0;
      }
    }
  }
  return GLAYINLINE_OK;
}
