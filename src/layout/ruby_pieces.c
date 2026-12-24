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
 * The room of a ruby base that a soft wrap divides (css-ruby-1, "Breaking Within Bases").
 *
 * When a paragraph is made, a base has the room its whole annotation needs, spread over it by `ruby-align`
 * (annotation.c). A line that ends or starts inside the base holds a piece of it and a piece of each annotation over it,
 * and that is a ruby column of its own: as wide as the wider of the two, and spread by itself. What a piece takes is
 * known only with both ends of the line, so lines are measured with the room of the whole base, and this says by how
 * much a line's pieces differ from that.
 */

#include "layout_internal.h"

GLAYINLINE_Result glayinline_lay_ruby_note_text(const GLAYINLINE_Allocator * allocator, PAnnotation * a) {
  const LI_Paragraph * text = a->shaped;
  if (!text || a->text_sums) return GLAYINLINE_OK;
  a->text_sums = allocator->calloc_fn(allocator->ctx, text->unit_count + 1, sizeof *a->text_sums);
  a->text_cuts = allocator->calloc_fn(allocator->ctx, text->unit_count + 1, sizeof *a->text_cuts);
  if (!a->text_sums || !a->text_cuts) return GLAYINLINE_ERR_OOM;
  LI_Length sum = {0};
  for (size_t u = 0; u < text->unit_count; u++) {
    const Unit * unit = &text->units[u];
    sum.steps += unit->width;
    sum.part += unit->part;
    a->text_sums[u + 1] = sum;
    if (unit->opportunity || unit->hard) a->text_cuts[a->text_cut_count++] = unit->cp_end;
  }
  return GLAYINLINE_OK;
}

/** How many units of annotation text @p text end at or before code point @p cp. */
static size_t units_before(const LI_Paragraph * text, size_t cp) {
  size_t lo = 0;
  for (size_t hi = text->unit_count; lo < hi;) {
    const size_t mid = lo + (hi - lo) / 2;
    if (text->units[mid].cp_end <= cp) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

/** The advance of the text of @p a from code point @p from to @p to, without the spaces that hang where a line ends after it. */
static int64_t text_piece(const PAnnotation * a, size_t from, size_t to) {
  const LI_Paragraph * text = a->shaped;
  if (!a->text_sums || from >= to) return 0;
  const size_t lo = units_before(text, from);
  size_t hi = units_before(text, to);
  while (hi < text->unit_count && hi > lo && glayinline_lay_spaces_hang(text, &text->units[hi - 1])
      && (text->units[hi - 1].space || text->units[hi - 1].hard)) hi--;
  return hi <= lo ? 0 : a->text_sums[hi].steps - a->text_sums[lo].steps
      + glayinline_lay_part_steps(a->text_sums[hi].part - a->text_sums[lo].part);
}

/** Whether a line that starts or ends at unit @p at divides the base of @p head there, at a soft wrap. */
static bool divided_at(const LI_Paragraph * p, const PAnnotation * head, size_t at) {
  return head->base_sums && at > head->unit_start && at < head->unit_end && !glayinline_lay_ends_line(&p->units[at - 1]);
}

bool glayinline_lay_ruby_divided(const LI_Paragraph * p, const PAnnotation * head, size_t start, size_t end) {
  return divided_at(p, head, start) || divided_at(p, head, end);
}

/** The shortest divided base round the line's end @p at that is longer than @p longer units, or NULL. */
static const PAnnotation * next_divided(const LI_Paragraph * p, size_t at, size_t longer) {
  const PAnnotation * found = NULL;
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, at, at, &i)) != 0;) {
    const PAnnotation * a = &p->annotations[i];
    const size_t length = a->unit_end - a->unit_start;
    if (divided_at(p, a, at) && length > longer
        && (!found || length < found->unit_end - found->unit_start)) found = a;
  }
  return found;
}

/** Take the room of the piece [@p lo, @p hi) of @p head from what its units have, and give it @p room, up to unit @p to. */
static void spread_piece(const LI_Paragraph * p, const PAnnotation * head, size_t lo, size_t to, size_t hi,
    GFNT_F26Dot6 room, GFNT_F26Dot6 * narrower, GFNT_F26Dot6 * reclaim) {
  for (size_t u = lo; u < hi; u++) {
    const Unit * unit = &p->units[u];
    const LI_BaseSum * at = &head->base_sums[u - head->unit_start];
    const bool rtl = (p->runs[unit->run].level & 1) != 0;
    GFNT_F26Dot6 lead, trail;
    glayinline_lay_ruby_unit_space_in(p, head, lo, to, u, room, &lead, &trail);
    /* What each side is to give back, less than nothing where it is to have more. */
    lead = at->lead - lead;
    trail = (GFNT_F26Dot6)(at[1].room - at->room) - at->lead - trail;
    narrower[u] += lead + trail;
    if (unit->g_hi <= unit->g_lo) continue;
    reclaim[unit->g_lo] += rtl ? trail : lead;
    reclaim[p->glyph_count + 1 + unit->g_lo] += rtl ? trail : lead;
    reclaim[unit->g_hi - 1] += rtl ? lead : trail;
  }
}

/** Where the piece [@p lo, @p end) of a base ends that ends the line: the spaces that hang there, and a forced break, are not in it. */
static size_t piece_end(const LI_Paragraph * p, size_t lo, size_t end) {
  while (end > lo && (p->units[end - 1].hard
             || (p->units[end - 1].space && glayinline_lay_spaces_hang(p, &p->units[end - 1])))) end--;
  return end;
}

size_t glayinline_lay_ruby_piece_end(const LI_Paragraph * p, const PAnnotation * head, size_t start, size_t end) {
  const size_t lo = start > head->unit_start ? start : head->unit_start;
  return end <= head->unit_end && glayinline_lay_ruby_divided(p, head, start, end) ? piece_end(p, lo, end) : SIZE_MAX;
}

/** By how much the piece of @p head on the line is wider than its units are, @p inner of that being bases inside it. */
static int64_t piece_width(const LI_Paragraph * p, const PAnnotation * head, size_t start, size_t end, int64_t inner,
    GFNT_F26Dot6 * narrower, GFNT_F26Dot6 * reclaim) {
  const size_t lo = start > head->unit_start ? start : head->unit_start;
  const size_t hi = end < head->unit_end ? end : head->unit_end;
  const size_t to = hi < end ? hi : piece_end(p, lo, hi);
  const LI_BaseSum * from = &head->base_sums[lo - head->unit_start], * till = &head->base_sums[to - head->unit_start];
  const size_t cp_lo = lo == head->unit_start ? head->cp_start : p->units[lo].cp_start;
  const size_t cp_hi = hi == head->unit_end ? head->cp_end : p->units[hi].cp_start;
  const int64_t base = till->width - from->width + glayinline_lay_part_steps(till->part - from->part)
      + till->edges - from->edges + inner;
  int64_t room = 0;
  for (size_t i = head->base_head; i != SIZE_MAX; i = p->annotations[i].base_next) {
    const PAnnotation * a = &p->annotations[i];
    if (a->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) continue;
    const int64_t text = text_piece(a, glayinline_lay_annotation_split(a, cp_lo), glayinline_lay_annotation_split(a, cp_hi));
    if (text - base > room) room = text - base;
  }
  if (room > INT32_MAX) room = INT32_MAX;
  if (narrower) spread_piece(p, head, lo, to, hi, (GFNT_F26Dot6)room, narrower, reclaim);
  return room - (till->room - from->room);
}

int64_t glayinline_lay_ruby_pieces(const LI_Paragraph * p, size_t start, size_t end, GFNT_F26Dot6 * narrower,
    GFNT_F26Dot6 * reclaim) {
  int64_t wider = 0;
  if (!p->ruby_divisible) return 0;
  /* From the innermost out, as the rooms were made: those divided at one end of the line alone are inside, or beside, those
   * that are divided at both. */
  for (int side = 0; side < 2; side++) {
    const size_t at = side ? end : start, other = side ? start : end;
    int64_t inner = 0;
    for (const PAnnotation * a = next_divided(p, at, 0); a && !divided_at(p, a, other);
        a = next_divided(p, at, a->unit_end - a->unit_start)) {
      inner += piece_width(p, a, start, end, inner, narrower, reclaim);
    }
    wider += inner;
  }
  for (const PAnnotation * a = next_divided(p, start, 0); a; a = next_divided(p, start, a->unit_end - a->unit_start)) {
    if (divided_at(p, a, end)) wider += piece_width(p, a, start, end, wider, narrower, reclaim);
  }
  return wider;
}

size_t glayinline_lay_ruby_inside(const LI_Paragraph * p, size_t unit) {
  size_t to = 0;
  if (!p->ruby_divisible) return 0;
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, unit, unit, &i)) != 0;) {
    const PAnnotation * a = &p->annotations[i];
    if (a->base_sums && a->unit_start <= unit && unit + 1 < a->unit_end && a->unit_end > to) to = a->unit_end;
  }
  return to;
}

size_t glayinline_lay_ruby_goes_on(const LI_Paragraph * p, size_t start) {
  return !start || start >= p->unit_count || glayinline_lay_ends_line(&p->units[start - 1]) ? 0
      : glayinline_lay_ruby_inside(p, start - 1);
}

void glayinline_lay_ruby_note_give(const LI_Paragraph * p, LI_RubyReach * at, const LI_RubyGive * give) {
  const PAnnotation * head = &p->annotations[give->head];
  const size_t count = sizeof at->hung / sizeof *at->hung;
  size_t k = 0;
  if (give->at_end || !head->base_sums) return;
  /* (Bases that begin together and all hang are nested; past the fourth they are taken as one, as long as the longest.) */
  while (k + 1 < count && at->hung[k].unit_end > give->base) k++;
  if (at->hung[k].unit_end <= give->base) at->hung[k].amount = 0;
  at->hung[k].amount += give->amount;
  if (head->unit_end > at->hung[k].unit_end) at->hung[k].unit_end = head->unit_end;
}

int64_t glayinline_lay_ruby_hung(const LI_RubyReach * at, size_t end) {
  int64_t sum = 0;
  for (size_t k = 0; k < sizeof at->hung / sizeof *at->hung; k++) {
    if (at->hung[k].unit_end > end) sum += at->hung[k].amount;
  }
  return sum;
}
