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
 * How far ruby hangs over the blank room beside its base, for CSS `ruby-overhang: spaces` (css-ruby-1 5.1).
 *
 * A line is gone through unit by unit from its start, both where it is broken and where it is measured, and the room of
 * a tab is known only there. So what may be hung over is gathered on the way: before a base it is all known when the base
 * begins. After one it is known only at what follows the spaces, because spaces that end the line are not hung over: the
 * line would end inside the ruby.
 */

#include "layout_internal.h"

#include <ghoti.io/unicode/char.h>

#include <string.h>

/** Whether unit @p j is spaces and nothing else: white space that was kept, U+00A0, or another space separator. */
static bool is_space(const LI_Paragraph * p, size_t j) {
  const Unit * u = &p->units[j];

  if (u->object || u->hard || u->cp_end <= u->cp_start) return false;
  for (size_t c = u->cp_start; c < u->cp_end; c++) {
    if (p->cps[c] != 0x09
        && !(guni_general_category_mask(p->cps[c]) & GUNI_GC_MASK(GUNI_GC_SPACE_SEPARATOR))) return false;
  }
  return true;
}

/** The blank part of a full-width mark on its @p end or its start: half of its advance, or a quarter of a middle dot's. */
static int64_t blank_of_mark(const LI_Paragraph * p, size_t j, bool end) {
  const Unit * u = &p->units[j];
  const TextSpacingPunctuation kind = glayinline_lay_text_spacing_punctuation(p, u);
  const LI_Length spacing = p->styles[p->runs[u->run].span].letter_spacing;
  const int64_t advance = (int64_t)u->base_width - spacing.steps + glayinline_lay_part_steps((int64_t)u->part - spacing.part);

  if (!glayinline_lay_text_spacing_fullwidth(p, u)) return 0;
  if (kind == TEXT_SPACING_MIDDLE) return advance / 4;
  if (kind != (end ? TEXT_SPACING_CLOSE : TEXT_SPACING_OPEN)) return 0;
  /* What `text-spacing-trim` has taken is not there to hang over. */
  if (glayinline_lay_text_spacing_half_ic(p, j) > 0
      && (glayinline_lay_text_spacing_trims_all(p, j)
          || (!end && j > 0 && glayinline_lay_text_spacing_trim_open_pair(p, j - 1, j)))) return 0;
  return advance / 2;
}

/** Whether something is between units @p j - 1 and @p j that is not text: a box's edge, or a change of direction. */
static bool parted(const LI_Paragraph * p, size_t j) {
  const Unit * a = &p->units[j - 1], * b = &p->units[j];
  return a->rare->edge_after || b->rare->edge_before || p->runs[a->run].level != p->runs[b->run].level;
}

bool glayinline_lay_ruby_over_spaces(const LI_Paragraph * p, const PAnnotation * head) {
  bool spaces = false;
  GFNT_F26Dot6 widest = 0;

  if (!p->ruby_over_spaces || head->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY || !head->break_extra
      || head->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) return false;
  for (size_t i = head->base_head; i != SIZE_MAX; i = p->annotations[i].base_next) {
    const PAnnotation * a = &p->annotations[i];
    if (a->advance > widest) {
      widest = a->advance;
      spaces = a->descriptor.overhang == GLAYINLINE_RUBY_OVERHANG_SPACES;
    }
  }
  return spaces;
}

/** The room that ruby has made on one side of its base, as far as every annotation over the base may leave it. */
static int64_t wanted(const LI_Paragraph * p, const PAnnotation * head, bool end) {
  GFNT_F26Dot6 lead, trail;
  int64_t base = head->base_edges, part = 0, most;

  for (size_t u = head->unit_start; u < head->unit_end; u++) {
    base += p->units[u].base_width;
    part += p->units[u].part;
  }
  base += glayinline_lay_part_steps(part);
  if (base <= 0) return 0;   /* nothing stands under it for it to hang from, as in glayinline_lay_ruby_overhang() */
  glayinline_lay_ruby_unit_space(p, head, end ? head->unit_end - 1 : head->unit_start, head->break_extra, &lead, &trail);
  most = end ? trail : lead;
  for (size_t i = head->base_head; i != SIZE_MAX; i = p->annotations[i].base_next) {
    const PAnnotation * a = &p->annotations[i];
    if (a->descriptor.overhang != GLAYINLINE_RUBY_OVERHANG_SPACES && a->advance > base) {
      const int64_t spare = (base + head->break_extra - a->advance) / 2;
      if (spare < most) most = spare > 0 ? spare : 0;
    }
  }
  return most;
}

/** The next head over spaces, not divided by the line, that ends (@p end) or begins at boundary @p at, as glayinline_lay_next_annotation(). */
static size_t next_head(const LI_Paragraph * p, const LI_RubyReach * line, size_t k, size_t at, bool end, size_t * index) {
  while ((k = glayinline_lay_next_annotation(p, k, at, at, index)) != 0) {
    const PAnnotation * a = &p->annotations[*index];
    if ((end ? a->unit_end : a->unit_start) == at && a->unit_end > a->unit_start
        && glayinline_lay_ruby_head(p, a) == a && glayinline_lay_ruby_over_spaces(p, a)
        && !glayinline_lay_ruby_divided(p, a, line->line_start, line->line_end)) return k;
  }
  return 0;
}

static int64_t wanted_at(const LI_Paragraph * p, const LI_RubyReach * line, size_t at, bool end) {
  int64_t all = 0;
  for (size_t k = 0, i = 0; (k = next_head(p, line, k, at, end, &i)) != 0;) all += wanted(p, &p->annotations[i], end);
  return all;
}

/** Whether a base is over unit @p j, or with @p marks any annotation. */
static bool annotated(const LI_Paragraph * p, size_t j, bool marks) {
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, j, j, &i)) != 0;) {
    const PAnnotation * a = &p->annotations[i];
    if (a->unit_start <= j && j < a->unit_end && (marks || a->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY)) return true;
  }
  return false;
}

void glayinline_lay_ruby_reach(const LI_Paragraph * p, size_t line_start, size_t unit, LI_RubyReach * at) {
  const Unit * u = &p->units[unit];

  at->cursor = 0;
  at->phase = 0;
  at->before = at->given_now = 0;
  at->ends = 0;
  at->line_start = line_start;
  if (p->ruby_divisible && unit <= line_start) memset(at->hung, 0, sizeof at->hung);
  if (!p->ruby_over_spaces) return;
  if (unit <= line_start) {
    at->blank = at->blank_part = at->given = 0;
    at->after = 0;
    return;
  }
  if (u->collapsed_away) return;
  const bool base = annotated(p, unit, false);
  const bool space = !base && is_space(p, unit);
  const bool apart = parted(p, unit);
  int64_t part = !base && !space && !apart && !annotated(p, unit, true) ? blank_of_mark(p, unit, false) : 0;
  const int64_t wants = base && !apart ? wanted_at(p, at, unit, false) : 0;

  /* A closing mark is trimmed by what comes after it. */
  if (glayinline_lay_text_spacing_half_ic(p, unit - 1) > 0
      && glayinline_lay_text_spacing_trim_close_pair(p, unit - 1, unit)) at->blank = at->blank_part = 0;
  if (at->after) {
    int64_t room = at->given;
    bool on = false;

    if (space && u->space) {
      /* It may end the line: nothing is hung over until something follows. */
      on = !apart;
    }
    else if (u->hard) {
      on = false;
    }
    else {
      room = at->blank + part;
      if (space && !apart && !u->tab) {
        room += u->width + glayinline_lay_part_steps(at->blank_part + u->part);
        on = true;
      }
      if (wants) {
        /* Another ruby wants the same spaces: each takes what the other leaves, and half where both want more. */
        const int64_t mine = wanted_at(p, at, at->after, true);
        if (mine + wants > room) {
          room = room - wants > room / 2 ? room - wants : mine < room / 2 ? mine : room / 2;
        }
      }
    }
    at->ends = at->after;
    at->given_now = room;
    if (!on) at->after = 0;
  }
  if (wants) {
    int64_t taken = at->ends ? wanted_at(p, at, at->ends, true) : 0;
    if (taken > at->given_now) taken = at->given_now;
    at->before = at->blank - taken;
  }
}

bool glayinline_lay_ruby_give_spaces(const LI_Paragraph * p, size_t unit, LI_RubyReach * at, LI_RubyGive * give) {
  size_t i = 0;

  while (at->phase == 1) {
    /* The bases that end where the spaces begin share them, each what those before it leave. */
    if (!at->ends || !(at->cursor = next_head(p, at, at->cursor, at->ends, true, &i))) {
      if (at->ends) at->given = at->given_now;
      at->phase = 2;
      at->cursor = 0;
      at->sum = 0;
      break;
    }
    const int64_t want = wanted(p, &p->annotations[i], true);
    const int64_t had = at->given < at->sum ? 0 : at->given - at->sum < want ? at->given - at->sum : want;
    const int64_t has = at->given_now < at->sum ? 0 : at->given_now - at->sum < want ? at->given_now - at->sum : want;
    at->sum += want;
    if (has == had) continue;
    *give = (LI_RubyGive){i, at->ends - 1, (GFNT_F26Dot6)(has - had), true};
    return true;
  }
  while (at->before > at->sum && (at->cursor = next_head(p, at, at->cursor, unit, false, &i)) != 0) {
    int64_t want = wanted(p, &p->annotations[i], false);
    if (want > at->before - at->sum) want = at->before - at->sum;
    at->sum += want;
    if (!want) continue;
    *give = (LI_RubyGive){i, unit, (GFNT_F26Dot6)want, false};
    return true;
  }
  return false;
}

void glayinline_lay_ruby_past(const LI_Paragraph * p, size_t unit, int64_t advance, LI_RubyReach * at) {
  const Unit * u = &p->units[unit];

  if (!p->ruby_over_spaces || u->collapsed_away) return;
  if (annotated(p, unit, false)) {
    size_t i;
    at->blank = at->blank_part = at->given = 0;
    at->after = next_head(p, at, 0, unit + 1, true, &i) ? unit + 1 : 0;
    return;
  }
  if (is_space(p, unit)) {
    const int64_t room = u->tab ? advance - u->rare->edge_before - u->rare->edge_after : u->width;
    /* A box that begins or ends at it parts it from what was before. */
    if (at->blank && unit > 0 && parted(p, unit)) at->blank = at->blank_part = 0;
    if (room > 0) {
      /* The blank room is the nearest step of its exact length, as the line's is, and not the sum of each space's. */
      const int64_t rest = at->blank_part + (u->tab ? 0 : u->part), steps = glayinline_lay_part_steps(rest);
      at->blank += room + steps;
      at->blank_part = rest - steps * LI_PART_ONE;
    }
    return;
  }
  at->blank = annotated(p, unit, true) ? 0 : blank_of_mark(p, unit, true);
  at->blank_part = 0;
}
