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
 * Placing a line: slices in visual order, glyph positions and alignment.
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

/** Of @p glyphs [@p lo, @p hi), the one that is the furthest from its exact advance on the side that @p steps go to. */
static size_t furthest_part(const PGlyph * glyphs, size_t lo, size_t hi, int64_t steps) {
  size_t at = lo;

  for (size_t g = lo + 1; g < hi; g++) {
    if (steps > 0 ? glyphs[g].part > glyphs[at].part : glyphs[g].part < glyphs[at].part) at = g;
  }
  return at;
}

/** Place the visual slices of a measured line, including glyph ink and justification. */
void glayinline_lay_place_line(PlacementState * state, LI_Line * line, size_t slice_count) {
  const LI_Paragraph * p = state->paragraph;

  line->runs = &state->runs[*state->run_used];
  line->run_count = slice_count;
  const bool rtl = glayinline_lay_unit_rtl(p, state->unit_start);   /* what hangs is at the line's left */
  AnchorExtent kept = {0, 0, 0};
  for (size_t v = 0; v < slice_count; v++) {
    const Slice * slice = &state->slices[state->order[v]];
    const PRun * pr = slice->pr;
    LI_LineRun * run = &state->runs[(*state->run_used)++];
    const size_t run_first = *state->glyph_used;

    memset(run, 0, sizeof *run);
    run->face = pr->face;
    run->span = pr->span;
    run->face_index = pr->face_index;
    run->fallback = pr->face_index != 0;
    run->ellipsis = slice->ellipsis;
    run->hyphen = slice->hyphen;
    run->hanging = slice->hang;
    run->level = slice->level;
    run->orientation = (GLAYINLINE_Orientation)pr->orient;
    run->combined = pr->combined;
    run->combine_scale = pr->combine_scale;
    run->small_caps_scale = pr->small_caps_scale;
    run->position_scale = pr->position_scale;
    run->variation = pr->object ? NULL : glayinline_lay_face_variation(&p->styles[pr->span], pr->face_index);
    run->size = pr->size;
    run->ascent = pr->ascent;
    run->descent = pr->descent;
    run->exact_ascent = pr->exact_ascent;
    run->exact_descent = pr->exact_descent;
    run->glyphs = &state->placed[*state->glyph_used];
    run->edge_before = slice->edge_left;   /* an inline box's edges lie outside the run */
    run->edge_after = slice->edge_right;
    run->before_part = slice->left_part;
    run->after_part = slice->right_part;
    if ((int64_t)state->cursor + run->edge_before > INT32_MAX || (int64_t)state->cursor + run->edge_before < INT32_MIN) {
      state->failed = true;
      return;
    }
    state->cursor += run->edge_before;
    run->pos = state->cursor;
    int64_t unit_steps = 0;       /* what the unit at hand takes for the parts of those before it, */
    size_t steps_at = SIZE_MAX;   /* on which of its glyphs */
    for (size_t g = slice->g_lo; g < slice->g_hi; g++) {
      const PGlyph * glyphs = &slice->src[g];
      size_t glyph_count = 1;

      if (line->justified && !slice->hang && slice->src == p->glyphs
          && p->kcount && state->gk[g]) {
        if (state->gk[g] == KASHIDA_SKIP) continue;
        glyphs = &state->spool[state->kres[state->gk[g] - 1].first];
        glyph_count = state->kres[state->gk[g] - 1].count;
      }
      for (size_t q = 0; q < glyph_count; q++) {
        const PGlyph * pg = &glyphs[q];
        LI_PlacedGlyph * placed = &state->placed[(*state->glyph_used)++];
        *placed = (LI_PlacedGlyph){0};
        GFNT_F26Dot6 advance = (pg->tab || pg->leader) && slice->src == p->glyphs
            ? state->tabadv[g] : pg->advance;
        /* The glyph's own advance, before what the layout adds around it (a tab's is its stop). */
        GFNT_F26Dot6 natural = pg->tab && slice->src == p->glyphs ? advance : pg->advance - pg->spacing;
        GFNT_F26Dot6 before = 0, after = 0, origin, l, t, r, b;
        GFNT_F26Dot6 trim_before = 0, trim_here = 0;
        double raised = 0;
        uint8_t marks = 0;
        int64_t part = pg->part, spacing_part = pg->spacing_part;
        if (slice->src == p->glyphs && glyphs == &slice->src[g] && pg->unit < p->unit_count) {
          const Unit * unit = &p->units[pg->unit];

          /* Its advance is not one beside a space, where that is removed. */
          const SpaceKern * kern = unit->space_kerned ? glayinline_lay_space_kern(p, pg->unit, state->text_end) : NULL;
          if (kern && g == unit->g_lo + kern->glyph) {
            advance += kern->length.steps;
            natural += kern->length.steps;
            part += kern->length.part;
          }
        }
        if (p->part_sums && slice->src == p->glyphs && glyphs == &slice->src[g] && pg->unit < p->unit_count) {
          const Unit * unit = &p->units[pg->unit];

          if (glayinline_lay_tab_stop(p, unit) > 0) {
            /* A tab goes to its stop from where what is before it ends. */
            part = -glayinline_lay_tab_rest(p, state->unit_start, pg->unit);
            spacing_part = 0;
          }
          else {
            if (g == unit->g_lo) {
              unit_steps = glayinline_lay_unit_steps(p, state->unit_start, pg->unit);
              steps_at = unit_steps ? furthest_part(p->glyphs, unit->g_lo, unit->g_hi, unit_steps) : SIZE_MAX;
            }
            if (g == steps_at) {
              advance += (GFNT_F26Dot6)unit_steps;
              natural += (GFNT_F26Dot6)unit_steps;
              part -= unit_steps * LI_PART_ONE;
            }
          }
        }
        else if (p->part_sums && slice->src == p->glyphs && glyphs != &slice->src[g] && q == 0) {
          /* The first glyph of a stroke has the steps of the units it stands for: the line is measured with them. */
          const KPoint * point = &p->kpoints[state->gk[g] - 1];
          const int64_t steps = glayinline_lay_part_steps(glayinline_lay_line_part(p, state->unit_start, point->hi + 1))
              - glayinline_lay_part_steps(glayinline_lay_line_part(p, state->unit_start, point->lo));
          advance += (GFNT_F26Dot6)steps;
          natural += (GFNT_F26Dot6)steps;
          part -= steps * LI_PART_ONE;
        }
        if (slice->src == p->glyphs) advance -= state->ruby_reclaim[g];
        if (slice->src == p->glyphs && glyphs == &slice->src[g]
            && pg->unit < p->unit_count && state->spacing_trim[pg->unit]) {
          const Unit * unit = &p->units[pg->unit];
          int64_t remaining = state->spacing_trim[pg->unit];

          /* Reduce the latest glyph advances first. A cluster can end in zero-
           * advance combining marks, so its whole trim cannot always be taken
           * from the final glyph. Later glyph offsets compensate for any earlier
           * advance reduction, preserving their shaped positions. */
          for (size_t q = unit->g_hi; q > unit->g_lo && remaining > 0;) {
            size_t candidate = --q;
            int64_t available = (int64_t)p->glyphs[candidate].advance + (candidate == steps_at ? unit_steps : 0)
                - state->ruby_reclaim[candidate];
            int64_t reduction = available > 0
                ? (available < remaining ? available : remaining) : 0;
            if (candidate == g) trim_here = (GFNT_F26Dot6)reduction;
            else if (candidate < g) trim_before += (GFNT_F26Dot6)reduction;
            remaining -= reduction;
          }
          if (remaining > 0 || trim_here > advance) {
            state->failed = true;
            return;
          }
          advance -= trim_here;
        }
        /* Ruby's room around a base is not the glyph's own: what is left of its first glyph is before the glyph. */
        if (slice->src == p->glyphs && glyphs == &slice->src[g] && pg->unit < p->unit_count
            && (p->units[pg->unit].rare->ruby_added || state->ruby_reclaim[p->glyph_count + 1 + g] || state->ruby_reclaim[g])) {
          const Unit * unit = &p->units[pg->unit];
          const bool rtl = (p->runs[unit->run].level & 1) != 0;
          const GFNT_F26Dot6 left = rtl ? unit->rare->ruby_added - unit->rare->ruby_lead : unit->rare->ruby_lead;

          if (g == unit->g_lo) {
            before = left - state->ruby_reclaim[p->glyph_count + 1 + g];
            advance -= before;
            if (!pg->tab) natural -= left;
          }
          if (g + 1 == unit->g_hi && !pg->tab) natural -= unit->rare->ruby_added - left;
        }
        if (slice->src == p->glyphs && glyphs == &slice->src[g]
            && pg->unit >= state->unit_start && pg->unit < state->unit_end) {
          /* The gap between two units, once however many glyphs they have, on the side of the one that has it. */
          const size_t j = pg->unit;
          const Unit * unit = &p->units[j];
          const bool rtl = (p->runs[unit->run].level & 1) != 0;
          GFNT_F26Dot6 left = 0, right = 0;

          if (j + 1 < state->unit_end && unit->autospace_after && !glayinline_lay_gap_is_of_next(p, j)) {
            *(rtl ? &left : &right) = unit->autospace_after;
          }
          if (j > state->unit_start && p->units[j - 1].autospace_after && glayinline_lay_gap_is_of_next(p, j - 1)) {
            *(rtl ? &right : &left) = p->units[j - 1].autospace_after;
          }
          if (g != unit->g_lo) left = 0;
          if (g + 1 != unit->g_hi) right = 0;
          if (right > 0 && advance > INT32_MAX - right) {
            state->failed = true;
            return;
          }
          before += left;
          advance += right;
        }
        else if (slice->src != p->glyphs && slice->u_lo != SIZE_MAX && slice->u_lo > state->unit_start
            && p->units[slice->u_lo - 1].autospace_after && glayinline_lay_gap_is_of_next(p, slice->u_lo - 1)) {
          /* A stretch shaped again has the gap before its first unit on the glyph at that edge; it is not one with a gap after it. */
          const GFNT_F26Dot6 gap = p->units[slice->u_lo - 1].autospace_after;
          const bool rtl = (pr->level & 1) != 0;

          if (!rtl && g == slice->g_lo) before += gap;
          if (rtl && g + 1 == slice->g_hi) {
            if (gap > 0 && advance > INT32_MAX - gap) {
              state->failed = true;
              return;
            }
            advance += gap;
          }
        }
        if (slice->gone) {
          advance = 0;
          natural = 0;   /* collapsed: the space is not there */
          part = spacing_part = 0;
        }
        /* A space that hangs past the line's end takes no room back: negative word spacing leaves it
         * zero wide at the pen, as Chromium draws it. */
        if (slice->hang && advance < 0) {
          advance = 0;
          part = spacing_part = 0;
        }
        if (!glayinline_lay_inline_shift(p, pr, state->unit_start, state->unit_end,
                state->line_ascent, state->line_descent, &kept, &raised)) {
          state->failed = true;
          return;
        }
        /* From the line's baseline to the one its pen is on: its alphabetic one, as far under the baseline its metrics are
         * measured from as that is high. An upright glyph is centred on its central baseline, which is the axis where that
         * is the dominant one; an object is placed by the baseline it is measured from. The grid's nearest step goes in
         * the pen, and what that leaves out is put back when the lines come out (api.c). */
        if (state->vertical && pr->orient == GLAYINLINE_ORIENT_RUN_UPRIGHT) raised += pr->object ? 0 : pr->central - pr->base;
        else raised -= pr->base;
        const GFNT_F26Dot6 shift = (GFNT_F26Dot6)glayinline_lay_unit(raised);
        run->raised_rest = raised - (double)shift;

        if (line->justified && !slice->hang && slice->src == p->glyphs
            && glyphs == &slice->src[g]) {
          marks |= state->gjf[g] & (LI_GLYPH_EXPANDS_BEFORE | LI_GLYPH_EXPANDS_AFTER);
          if (state->gjf[g] & 1) {
            before += state->extra + (state->expanded < (size_t)state->extra_rem ? 1 : 0);
            state->expanded++;
          }
          if (state->gjf[g] & 2) {
            after = state->extra + (state->expanded < (size_t)state->extra_rem ? 1 : 0);
            state->expanded++;
          }
        }
        origin = state->cursor + before + trim_before;
        /* A glyph that hangs off the left edge, the start edge of a left-to-right line or the end edge of a
         * right-to-left one, is drawn before the edge it no longer takes room at. */
        if (slice->src == p->glyphs && pg->unit < p->unit_count && state->spacing_trim[pg->unit]
            && ((state->start_hang == pg->unit + 1 && !glayinline_lay_unit_rtl(p, pg->unit))
                || (state->end_hang == pg->unit + 1 && glayinline_lay_unit_rtl(p, pg->unit)))) {
          origin -= state->spacing_trim[pg->unit];
        }
        /* A mark set half-width loses the half its face says is blank, which for an opening mark is before its ink. */
        else if (slice->src == p->glyphs && pg->unit < p->unit_count && state->spacing_trim[pg->unit] > 0
            && p->units[pg->unit].rare->half_shift && state->start_hang != pg->unit + 1 && state->end_hang != pg->unit + 1) {
          const Unit * unit = &p->units[pg->unit];
          origin -= (GFNT_F26Dot6)((int64_t)unit->rare->half_shift * (state->spacing_trim[pg->unit] < unit->rare->half_trim
              ? state->spacing_trim[pg->unit] : unit->rare->half_trim) / unit->rare->half_trim);
        }
        /* What a line's end removed draws nothing: an Ogham space mark has a stem, and a face that rules its lines a space with ink. */
        const bool inked = pg->has_ink && !(slice->gone && pg->unit < p->unit_count && glayinline_lay_space_goes(p, &p->units[pg->unit]));
        placed->glyph = pg->has_ink && !inked ? GFNT_GLYPH_NONE : pg->glyph;
        placed->cluster = pg->cluster;
        placed->synthetic = pg->synthetic;
        placed->marks = marks;
        placed->advance = before + advance + after;
        placed->natural_advance = natural;
        placed->space_before = before;
        placed->space_after = placed->advance - before - natural;
        placed->part = part;
        placed->spacing_part = spacing_part;
        run->part += part;
        run->parted = run->parted || part || spacing_part;
        if (!state->vertical) {
          placed->pen_x = state->cursor;
          placed->pen_y = glayinline_lay_saturated((int64_t)line->baseline - shift);
          placed->x = origin + pg->dx;
          placed->y = glayinline_lay_saturated((int64_t)line->baseline - shift - pg->dy);
          l = placed->x + pg->ix0; t = placed->y - pg->iy1;
          r = placed->x + pg->ix1; b = placed->y - pg->iy0;
        }
        else if (pr->orient == GLAYINLINE_ORIENT_RUN_UPRIGHT) {
          placed->pen_x = shift;
          placed->pen_y = state->cursor;
          placed->x = placed->pen_x + pg->dx;
          placed->y = origin - pg->dy;
          l = placed->x + pg->ix0; t = placed->y - pg->iy1;
          r = placed->x + pg->ix1; b = placed->y - pg->iy0;
        }
        else {
          placed->pen_x = shift;
          placed->pen_y = state->cursor;
          placed->x = placed->pen_x + pg->dy;
          placed->y = origin + pg->dx;
          l = placed->x + pg->iy0; t = placed->y + pg->ix0;
          r = placed->x + pg->iy1; b = placed->y + pg->ix1;
        }
        state->cursor += before + advance + after;
        if (inked) {
          if (!state->ink_set) {
            state->ink_l = l; state->ink_t = t; state->ink_r = r; state->ink_b = b;
            state->ink_set = true;
          }
          else {
            if (l < state->ink_l) state->ink_l = l;
            if (t < state->ink_t) state->ink_t = t;
            if (r > state->ink_r) state->ink_r = r;
            if (b > state->ink_b) state->ink_b = b;
          }
        }
      }
    }
    run->glyph_count = *state->glyph_used - run_first;
    run->advance = state->cursor - run->pos;
    if ((int64_t)state->cursor + run->edge_after > INT32_MAX || (int64_t)state->cursor + run->edge_after < INT32_MIN) {
      state->failed = true;
      return;
    }
    state->cursor += run->edge_after;
    run->object = pr->object ? pr->object->user : NULL;
    run->placed = pr->object;
    run->leader_width = pr->object && pr->object->leader ? pr->object->advance : 0;
    run->leader_count = 0;
    run->leader_pos = 0;
    run->start = slice->b_lo;
    run->end = slice->b_hi;
    if (slice->hang && !state->seen_text && rtl) state->lead += run->advance;
    if (!slice->hang) {
      state->seen_text = true;
      line->extent += run->advance + run->edge_before + run->edge_after;
    }
    else {
      line->extent += run->edge_before + run->edge_after;   /* a box's edge does not hang with what it holds */
    }
  }
  /* Text that negative spacing has taken back past its start measures nothing, and its line is aligned
   * as an empty one (Chromium); the glyphs keep their places, before the line's start. */
  if (line->extent < 0) {
    line->extent = 0;
  }
  if (state->ink_set) {
    line->ink.x = state->ink_l;
    line->ink.y = state->ink_t;
    line->ink.width = state->ink_r - state->ink_l;
    line->ink.height = state->ink_b - state->ink_t;
  }
}

/** Where what is at @p at along a line is in a line turned half a turn: @p both is the sum of the band's two ends. */
static GFNT_F26Dot6 turned_along(int64_t both, int64_t at) {
  const int64_t to = both - at;

  return to > INT32_MAX ? INT32_MAX : to < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)to;
}

/** Apply paragraph alignment and convert a line from line-relative to physical coordinates. */
static void align_line(const LI_Paragraph * p, LI_Line * line, GFNT_F26Dot6 indent,
    GFNT_F26Dot6 band_start, GFNT_F26Dot6 available, GFNT_F26Dot6 block_extent,
    bool vertical) {
  const bool para_rtl = line->rtl;   // the line's own inline base direction (CSS Text 3, 7.3)
  const GFNT_F26Dot6 whole_start = band_start, whole = available;
  {
    /* text-group-align: the group's space as padding on the side or sides it names, no more than the line has left;
     * the line is then aligned in the room within it. */
    const int64_t remaining = (int64_t)available - line->natural;
    line->remaining = remaining > INT32_MAX ? INT32_MAX : remaining < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)remaining;
    if (p->options.text_group_align != GLAYINLINE_TEXT_GROUP_ALIGN_NONE && remaining > 0) {
      const GFNT_F26Dot6 pad = p->options.text_group_space < remaining ? p->options.text_group_space : (GFNT_F26Dot6)remaining;
      GFNT_F26Dot6 left = 0;
      switch (p->options.text_group_align) {
        case GLAYINLINE_TEXT_GROUP_ALIGN_START: left = para_rtl ? pad : 0; break;
        case GLAYINLINE_TEXT_GROUP_ALIGN_END: left = para_rtl ? 0 : pad; break;
        case GLAYINLINE_TEXT_GROUP_ALIGN_RIGHT: left = pad; break;
        case GLAYINLINE_TEXT_GROUP_ALIGN_CENTER: left = pad / 2; break;
        default: break;
      }
      band_start += left;
      available -= pad;
    }
  }
  GFNT_F26Dot6 slack = available - line->extent;
  GFNT_F26Dot6 off;
  GLAYINLINE_Align align = p->options.align;
  /* The paragraph's last line, or one before a forced break: a break character's or a `wrap-*: line` edge's. */
  const bool last = line->last;
  GFNT_F26Dot6 shift;
  GFNT_F26Dot6 across = 0;

  if (last && p->options.align_last != GLAYINLINE_ALIGN_LAST_AUTO) {
    switch (p->options.align_last) {
      case GLAYINLINE_ALIGN_LAST_START: align = GLAYINLINE_ALIGN_START; break;
      case GLAYINLINE_ALIGN_LAST_END: align = GLAYINLINE_ALIGN_END; break;
      case GLAYINLINE_ALIGN_LAST_LEFT: align = GLAYINLINE_ALIGN_LEFT; break;
      case GLAYINLINE_ALIGN_LAST_RIGHT: align = GLAYINLINE_ALIGN_RIGHT; break;
      case GLAYINLINE_ALIGN_LAST_CENTER: align = GLAYINLINE_ALIGN_CENTER; break;
      case GLAYINLINE_ALIGN_LAST_JUSTIFY: align = GLAYINLINE_ALIGN_JUSTIFY; break;
      default: break;
    }
  }
  else if (last && align == GLAYINLINE_ALIGN_JUSTIFY) {
    align = GLAYINLINE_ALIGN_START;
  }
  if (align == GLAYINLINE_ALIGN_JUSTIFY) {
    align = GLAYINLINE_ALIGN_START;
  }
  if (align == GLAYINLINE_ALIGN_START) {
    align = para_rtl ? GLAYINLINE_ALIGN_RIGHT : GLAYINLINE_ALIGN_LEFT;
  }
  else if (align == GLAYINLINE_ALIGN_END) {
    align = para_rtl ? GLAYINLINE_ALIGN_LEFT : GLAYINLINE_ALIGN_RIGHT;
  }
  if (slack < 0) {
    off = para_rtl ? slack : 0;
  }
  else {
    off = align == GLAYINLINE_ALIGN_RIGHT ? slack
        : align == GLAYINLINE_ALIGN_CENTER ? slack / 2 : 0;
  }
  line->align_halves = align == GLAYINLINE_ALIGN_RIGHT ? 2 : align == GLAYINLINE_ALIGN_CENTER ? 1 : 0;
  /* The line's content was placed from the band's start: the group's line-left padding moves it too. */
  shift = off + line->offset + (band_start - whole_start);
  line->offset = band_start + off;
  if (vertical) {
    const GFNT_F26Dot6 before = line->box.x;

    line->box.x = p->mode == GLAYINLINE_WRITING_VERTICAL_LR
        ? before : block_extent - before - line->box.width;
    line->box.y = band_start;
    line->box.height = available;
    /* The center of the content: off the middle of the box where marks grew one side. */
    across = glayinline_lay_saturated((int64_t)line->box.x + (p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR ? line->ascent : line->descent));
    line->baseline = across;
  }
  else {
    line->box.x = band_start;
    line->box.width = available;
  }
  if (line->ink.width || line->ink.height) {
    if (vertical) {
      line->ink.x += across;
      line->ink.y += shift;
    }
    else {
      line->ink.x += shift;
    }
  }
  for (size_t k = 0; k < line->box_count; k++) {
    LI_BoxPiece * piece = (LI_BoxPiece *)&line->boxes[k];

    piece->pos += shift;
    if (vertical) piece->baseline = glayinline_lay_saturated((int64_t)piece->baseline + across);
  }
  for (size_t k = 0; k < line->run_count; k++) {
    LI_LineRun * run = (LI_LineRun *)&line->runs[k];

    run->pos += shift;
    if (run->leader_count) run->leader_pos += shift;
    for (size_t g = 0; g < run->glyph_count; g++) {
      LI_PlacedGlyph * glyph = (LI_PlacedGlyph *)&run->glyphs[g];

      if (vertical) {
        glyph->pen_x = glayinline_lay_saturated((int64_t)glyph->pen_x + across);
        glyph->x = glayinline_lay_saturated((int64_t)glyph->x + across);
        glyph->pen_y = glayinline_lay_saturated((int64_t)glyph->pen_y + shift);
        glyph->y = glayinline_lay_saturated((int64_t)glyph->y + shift);
      }
      else {
        glyph->pen_x = glayinline_lay_saturated((int64_t)glyph->pen_x + shift);
        glyph->x = glayinline_lay_saturated((int64_t)glyph->x + shift);
      }
    }
  }
  if (p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR) {
    const GFNT_F26Dot6 bw = block_extent;
    // Turned within the band the caller gave, which the indent has taken its part of at the line's start.
    const int64_t bh = 2 * (int64_t)whole_start + whole + (para_rtl ? indent : -(int64_t)indent);

    line->box.x = bw - (line->box.x + line->box.width);
    line->box.y = turned_along(bh, (int64_t)line->box.y + line->box.height);
    line->offset = turned_along(bh, (int64_t)line->offset + line->extent);
    line->baseline = bw - line->baseline;
    if (line->ink.width || line->ink.height) {
      line->ink.x = bw - (line->ink.x + line->ink.width);
      line->ink.y = turned_along(bh, (int64_t)line->ink.y + line->ink.height);
    }
    for (size_t k = 0; k < line->box_count; k++) {
      LI_BoxPiece * piece = (LI_BoxPiece *)&line->boxes[k];

      piece->pos = turned_along(bh, (int64_t)piece->pos + piece->size);
      piece->baseline = bw - piece->baseline;
      const GFNT_F26Dot6 low = piece->hung_low;
      piece->hung_low = piece->hung_high;
      piece->hung_high = low;
    }
    for (size_t k = 0; k < line->run_count; k++) {
      LI_LineRun * run = (LI_LineRun *)&line->runs[k];

      run->pos = turned_along(bh, (int64_t)run->pos + run->advance);
      if (run->leader_count) {
        run->leader_pos = turned_along(bh, run->leader_pos + (int64_t)run->leader_count * run->leader_width);
      }
      {
        const GFNT_F26Dot6 before = run->edge_before;

        run->edge_before = run->edge_after;
        run->edge_after = before;
        const int64_t part = run->before_part;
        run->before_part = run->after_part;
        run->after_part = part;
      }
      if (run->orientation == GLAYINLINE_ORIENT_RUN_CW) {
        run->orientation = GLAYINLINE_ORIENT_RUN_CCW;
      }
      for (size_t g = 0; g < run->glyph_count; g++) {
        LI_PlacedGlyph * glyph = (LI_PlacedGlyph *)&run->glyphs[g];

        glyph->pen_x = bw - glyph->pen_x;
        glyph->pen_y = turned_along(bh, glyph->pen_y);
        glyph->x = bw - glyph->x;
        glyph->y = turned_along(bh, glyph->y);
      }
    }
  }
}

/** Align every line and union the placed glyph ink boxes. */
LI_Rect glayinline_lay_align_lines(const LI_Paragraph * p, LI_Line * lines, size_t line_count,
    const size_t * starts, size_t line_base,
    const GFNT_F26Dot6 * band_starts, const GFNT_F26Dot6 * band_widths,
    GFNT_F26Dot6 default_width, GFNT_F26Dot6 widest, GFNT_F26Dot6 block_extent, bool vertical) {
  LI_Rect ink = {0, 0, 0, 0};
  bool ink_any = false;

  for (size_t li = 0; li < line_count; li++) {
    LI_Line * line = &lines[li];

    GFNT_F26Dot6 available = band_widths[li];
    line->unbounded = default_width == LI_LAYOUT_UNBOUNDED;
    if (line->unbounded) available = widest;
    align_line(p, line, glayinline_lay_line_indent(p, line_base + li, starts[li]), band_starts[li], available, block_extent,
        vertical);
    if (line->ink.width || line->ink.height) {
      if (ink_any) {
        GFNT_F26Dot6 r1 = ink.x + ink.width, b1 = ink.y + ink.height;
        GFNT_F26Dot6 r2 = line->ink.x + line->ink.width;
        GFNT_F26Dot6 b2 = line->ink.y + line->ink.height;

        if (line->ink.x < ink.x) ink.x = line->ink.x;
        if (line->ink.y < ink.y) ink.y = line->ink.y;
        ink.width = (r2 > r1 ? r2 : r1) - ink.x;
        ink.height = (b2 > b1 ? b2 : b1) - ink.y;
      }
      else {
        ink = line->ink;
        ink_any = true;
      }
    }
  }
  return ink;
}
