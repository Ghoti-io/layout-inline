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
 * Ruby and emphasis annotations: validation, shaping and the tree kept with the paragraph.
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

/* Every field of LI_TextStyle: a field added there is added here (the test
 * RubyThatDiffersInAnyStyleFieldIsNotMerged changes each in turn). */
static bool annotation_style_equal(const LI_TextStyle * a, const LI_TextStyle * b) {
  return a->faces == b->faces && a->face_count == b->face_count && a->size == b->size && a->exact_size == b->exact_size
      && a->language == b->language && a->content_language == b->content_language && a->hyphenation_key == b->hyphenation_key && a->box_bounds == b->box_bounds && a->line_fit_over == b->line_fit_over && a->line_fit_under == b->line_fit_under
      && a->features == b->features
      && a->feature_count == b->feature_count && a->face_features == b->face_features
      && a->face_feature_counts == b->face_feature_counts && a->variation == b->variation
      && a->face_variations == b->face_variations
      && a->line_metrics == b->line_metrics && a->metrics_step == b->metrics_step 
      && a->letter_spacing.steps == b->letter_spacing.steps && a->letter_spacing.part == b->letter_spacing.part
      && a->word_spacing.steps == b->word_spacing.steps && a->word_spacing.part == b->word_spacing.part
      && a->line_height.kind == b->line_height.kind
      && a->line_height.value == b->line_height.value && a->line_height.at_most == b->line_height.at_most
      && a->line_height.step == b->line_height.step
      && a->alignment == b->alignment
      && a->baseline_shift == b->baseline_shift
      && a->baseline_shift_value == b->baseline_shift_value
      && a->inline_object == b->inline_object
      && a->text_transform == b->text_transform
      && a->case_tailoring == b->case_tailoring
      && a->caps == b->caps && a->position == b->position
      && a->forbid_synthesis == b->forbid_synthesis
      && a->requested_weight == b->requested_weight && a->requested_width == b->requested_width
      && a->requested_slant == b->requested_slant
      && a->size_adjust.metric == b->size_adjust.metric && a->size_adjust.value == b->size_adjust.value
      && a->size_adjust.from_font == b->size_adjust.from_font
      && a->text_orientation == b->text_orientation;
}

/* Whether the annotation's own baseline shift is a distance from its strut, which all its text moves by. */
static bool shifts_from_strut(const LI_TextStyle * style) {
  return style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_LENGTH
      || style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_PERCENTAGE
      || style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_SUB || style->baseline_shift == GLAYINLINE_BASELINE_SHIFT_SUPER;
}

/* The text the annotations of one level are over, and the boxes their base boxes are among. */
typedef struct {
  const char * text;
  const LI_InlineBox * boxes;
  size_t box_count;
} Bases;

/* Whether two bases are next to each other in one ruby: touching, or with only white space between them where their
 * base boxes show them to be bases of one ruby box. */
static bool bases_adjacent(const Bases * bases, const LI_Annotation * a, const LI_Annotation * b) {
  const bool boxed = a->base_box && b->base_box && a->base_box <= bases->box_count && b->base_box <= bases->box_count;
  if (boxed && bases->boxes[a->base_box - 1].parent != bases->boxes[b->base_box - 1].parent) return false;
  if (a->base_end >= b->base_start) return a->base_end == b->base_start;
  if (!a->base_box || !b->base_box || a->base_box > bases->box_count || b->base_box > bases->box_count
      || !bases->boxes[a->base_box - 1].parent) return false;
  const char * text = bases->text;
  for (size_t i = a->base_end; i < b->base_start; i++) {
    if (text[i] != ' ' && text[i] != '\t' && text[i] != '\n' && text[i] != '\r' && text[i] != '\f') return false;
  }
  return true;
}

/* What a merged run over @p a is aligned by. */
static GLAYINLINE_AnnotationAlign merged_align_of(const LI_Annotation * a) {
  return a->has_merged_align ? a->merged_align : a->align;
}

static bool merged_justify_equal(const LI_Annotation * a, const LI_Annotation * b) {
  const bool has_a = a->has_merged_text_justify || a->has_text_justify;
  const bool has_b = b->has_merged_text_justify || b->has_text_justify;
  if (has_a != has_b) return false;
  return !has_a || (a->has_merged_text_justify ? a->merged_text_justify : a->text_justify)
          == (b->has_merged_text_justify ? b->merged_text_justify : b->text_justify);
}

/** Whether two adjacent ruby siblings could be one merged annotation, whichever way `ruby-merge` is set. */
static bool annotation_mergeable(const Bases * bases, const LI_Annotation * a, const LI_Annotation * b) {
  return a->kind == GLAYINLINE_ANNOTATION_RUBY
      && b->kind == GLAYINLINE_ANNOTATION_RUBY && bases_adjacent(bases, a, b)
      && a->position == b->position && merged_align_of(a) == merged_align_of(b)
      && !a->column_count && !b->column_count
      && merged_justify_equal(a, b)
      && a->has_white_space == b->has_white_space
      && (!a->has_white_space || (a->white_space_collapse == b->white_space_collapse && a->no_wrap == b->no_wrap))
      && a->group_break == b->group_break && a->overhang == b->overhang
      && a->edge_over == b->edge_over && a->edge_under == b->edge_under
      && a->style.direction == b->style.direction
      && annotation_style_equal(&a->style, &b->style);
}

static bool annotation_merge_compatible(const Bases * bases, const LI_Annotation * a, const LI_Annotation * b) {
  return a->merge && b->merge && annotation_mergeable(bases, a, b);
}

/**
 * The ruby box whose base annotation @p a is over: its base box's parent, or 0 where it was given no base box. The
 * paragraph's boxes are made after its annotations, so this reads the given ones.
 */
static size_t ruby_of(const LI_Paragraph * p, const PAnnotation * a) {
  const size_t b = a->part_count ? a->parts[0].base_box : a->descriptor.base_box;
  return a->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY
      && a->descriptor.position != GLAYINLINE_ANNOTATION_INTER_CHARACTER && b && b <= p->options.box_count
      && p->options.boxes ? p->options.boxes[b - 1].parent : 0;
}

/**
 * Give the annotations of one level of one ruby one track (Issue 4987 (b)): the annotation container holds its
 * annotations' margin boxes and stands against the base container (css-ruby-1 "Block-axis Interlinear Layout"), so
 * annotations over the ruby's bases, each moved by its own `vertical-align` from the track's baseline, share the
 * union of their extents on each line (glayinline_lay_annotation_track()). A ruby is known by its bases' boxes, whose
 * parent it is; a level is an annotation's place among those on its side over its base, counting outward.
 */
static void track_levels(LI_Paragraph * p) {
  for (size_t i = 0; i < p->annotation_count; i++) {
    PAnnotation * a = &p->annotations[i];
    a->track_ruby = ruby_of(p, a);
    a->track_level = 0;
    for (size_t j = a->base_head; a->track_ruby && j != i; j = p->annotations[j].base_next) {
      const PAnnotation * b = &p->annotations[j];
      a->track_level += b->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY
          && b->descriptor.position != GLAYINLINE_ANNOTATION_INTER_CHARACTER
          && b->track_ruby == a->track_ruby
          && glayinline_lay_annotation_over(p, b) == glayinline_lay_annotation_over(p, a);
    }
  }
}

/** A spanning annotation's columns cover its base, whole where they are the caller's and more for a piece of one. */
static bool columns_valid(const LI_Annotation * a) {
  const size_t base = a->base_end - a->base_start, before = (size_t)-a->column_origin;
  size_t covered = 0;

  if (!a->columns || a->kind != GLAYINLINE_ANNOTATION_RUBY || a->merge || a->merge_auto || a->column_origin > 0) {
    return false;
  }
  for (size_t k = 0; k < a->column_count; k++) {
    if (!a->columns[k].length || a->columns[k].length > SIZE_MAX - covered
        || (unsigned)a->columns[k].align > GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND) return false;
    covered += a->columns[k].length;
  }
  return a->column_origin ? covered >= before && covered - before >= base : covered == base;
}

bool glayinline_lay_annotation_tree_valid(const LI_Annotation * items, size_t count, size_t text_length, size_t parent_start, size_t parent_end, size_t depth) {
  if (depth > 64 || (count && !items)) return false;
  /* By kind: the furthest end so far, and the last item that began past every end before it, with where it began. */
  size_t furthest[2] = {0, 0}, group_first[2] = {0, 0}, group_start[2] = {0, 0};
  for (size_t i = 0; i < count; i++) {
    const LI_Annotation * a = &items[i];
    const bool text_mark = a->kind == GLAYINLINE_ANNOTATION_RUBY
        || (a->kind == GLAYINLINE_ANNOTATION_EMPHASIS
            && a->mark_kind == GLAYINLINE_EMPHASIS_MARK_STRING);
    if (a->base_start >= a->base_end || a->base_end > text_length
        || a->base_start < parent_start || a->base_end > parent_end
        || (unsigned)a->kind > GLAYINLINE_ANNOTATION_EMPHASIS
        || (unsigned)a->position > GLAYINLINE_ANNOTATION_INTER_CHARACTER
        || (unsigned)a->align > GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND
        || (a->base_align_set && (unsigned)a->base_align > GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND)
        || (a->has_text_justify && (unsigned)a->text_justify > GLAYINLINE_JUSTIFY_RUBY)
        || (a->has_merged_align && (unsigned)a->merged_align > GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND)
        || (a->has_merged_text_justify && (unsigned)a->merged_text_justify > GLAYINLINE_JUSTIFY_RUBY)
        || (a->column_count && !columns_valid(a))
        || (a->has_white_space && ((unsigned)a->white_space_collapse > GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES
                                      || a->kind != GLAYINLINE_ANNOTATION_RUBY))
        || (unsigned)a->mark_kind > GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN
        || a->emphasis_skip > 15
        || (unsigned)a->overhang > GLAYINLINE_RUBY_OVERHANG_SPACES
        || !a->style.faces || !a->style.face_count || a->style.size < 0
        || (a->merge && a->kind != GLAYINLINE_ANNOTATION_RUBY)
        || (a->merge_auto && (a->kind != GLAYINLINE_ANNOTATION_RUBY || a->merge))
        || (a->kind == GLAYINLINE_ANNOTATION_RUBY && a->mark_kind != GLAYINLINE_EMPHASIS_MARK_DEFAULT)
        || (a->kind == GLAYINLINE_ANNOTATION_EMPHASIS && a->child_count)
        || (a->kind == GLAYINLINE_ANNOTATION_EMPHASIS && a->position == GLAYINLINE_ANNOTATION_INTER_CHARACTER)
        || (a->kind == GLAYINLINE_ANNOTATION_RUBY ? (a->text_length && !a->text)
               : text_mark ? (!a->text || !a->text_length) : (a->text || a->text_length))
        || (a->child_count && !a->children)
        || (a->base_box && a->kind != GLAYINLINE_ANNOTATION_RUBY)
        || ((a->span_count || a->box_count) && a->kind != GLAYINLINE_ANNOTATION_RUBY)
        || (a->span_count && !a->spans) || (a->box_count && !a->boxes)) return false;
    size_t covered = 0;
    for (size_t k = 0; k < a->span_count; k++) {
      if (a->spans[k].length > a->text_length - covered) return false;
      covered += a->spans[k].length;
    }
    if (a->span_count && covered != a->text_length) return false;
    /* Against those of its kind before it, but for the ones known to end before it: in the order bases usually come,
     * all but those over what it is over. */
    if (a->base_start < group_start[a->kind]) group_first[a->kind] = 0;
    else if (a->base_start >= furthest[a->kind]) {
      group_first[a->kind] = i;
      group_start[a->kind] = a->base_start;
    }
    if (a->base_end > furthest[a->kind]) furthest[a->kind] = a->base_end;
    for (size_t j = group_first[a->kind]; j < i; j++) {
      const LI_Annotation * b = &items[j];
      const bool disjoint = a->base_end <= b->base_start || b->base_end <= a->base_start;
      const bool coincident = a->base_start == b->base_start && a->base_end == b->base_end;
      /* Emphasis marks are per cluster, so emphasis may cross a ruby's base edges (css-text-decor-4 sets marks and
       * ruby over one text); annotations of one kind nest by coinciding, and ruby also by one base holding the other
       * (ruby inside a ruby base), which an inter-character column has no room for. Bases never cross. */
      const bool contains = a->kind == GLAYINLINE_ANNOTATION_RUBY
          && a->position != GLAYINLINE_ANNOTATION_INTER_CHARACTER
          && b->position != GLAYINLINE_ANNOTATION_INTER_CHARACTER
          && ((a->base_start <= b->base_start && b->base_end <= a->base_end)
              || (b->base_start <= a->base_start && a->base_end <= b->base_end));
      if (!disjoint && !coincident && !contains && a->kind == b->kind) return false;
    }
    if (!glayinline_lay_annotation_tree_valid(a->children, a->child_count, a->text_length, 0, a->text_length, depth + 1)) {
      return false;
    }
  }
  return true;
}

bool glayinline_lay_annotation_byte_cp(const LI_Paragraph * p, size_t byte, size_t * cp) {
  size_t lo = 0, hi = p->length + 1;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (p->cp_byte[mid] < byte) lo = mid + 1;
    else hi = mid;
  }
  if (lo > p->length || p->cp_byte[lo] != byte) return false;
  *cp = lo;
  return true;
}



/** The width of one annotation's text on one line, for `ruby-merge: auto` to compare with its base. */
static bool annotation_text_advance(const LI_Paragraph * p, const LI_Annotation * a, GFNT_F26Dot6 * out) {
  LI_AnnotationContent content;
  LI_ParagraphOptions options = p->options;
  LI_Paragraph * shaped = NULL;
  GLAYINLINE_Error error;
  bool ok;

  /* With its own spans and boxes, as it is laid out. */
  if (glayinline_lay_annotation_content(p->allocator, a, &a->style, 0, a->text_length, &content) != GLAYINLINE_OK) {
    glayinline_lay_annotation_content_free(p->allocator, &content);
    return false;
  }
  options.direction = glayinline_lay_annotation_direction(p, a);
  options.align = GLAYINLINE_ALIGN_START;
  options.max_lines = 0;
  options.line_height_step = 0;   /* a step is of the lines that hold the marks */
  options.ellipsis = NULL;
  options.annotation_text = true;
  options.block_ellipsis_box = 0;   // the base text's mark, not the annotation's
  options.block_ellipsis_line_start = 0;
  options.clamp_end = 0;   // the base text's clamp
  glayinline_lay_annotation_white_space(a, &options);
  LI_TextStyle strut_style;
  glayinline_lay_annotation_strut(a, &options, &strut_style);
  glayinline_lay_annotation_writing_mode(a, &options);
  options.text_indent = 0;
  options.hanging_indent = false;
  options.annotations = NULL;
  options.annotation_count = 0;
  options.boxes = content.boxes;   // its own, not the base text's
  options.box_count = content.box_count;
  ok = glayinline_engine_paragraph_create(a->text, a->text_length, content.spans, content.span_count, &options,
           p->allocator, &shaped, &error) == GLAYINLINE_OK
      && glayinline_engine_paragraph_max_content(shaped, out, NULL) == GLAYINLINE_OK;
  glayinline_engine_paragraph_free(shaped);
  glayinline_lay_annotation_content_free(p->allocator, &content);
  return ok;
}

/** The advance of the units a ruby's base range covers, or false when the range does not fall on units. */
static bool annotation_base_width(const LI_Paragraph * p, const LI_Annotation * a, int64_t * out) {
  size_t cp_start, cp_end;
  int64_t part = 0;

  *out = 0;
  if (!glayinline_lay_annotation_byte_cp(p, a->base_start, &cp_start)
      || !glayinline_lay_annotation_byte_cp(p, a->base_end, &cp_end)) return false;
  for (size_t u = 0; u < p->unit_count; u++) {
    if (p->units[u].cp_start >= cp_start && p->units[u].cp_end <= cp_end && !glayinline_lay_in_mark(p, u)) {
      *out += p->units[u].width;
      part += p->units[u].part;
    }
  }
  *out += glayinline_lay_part_steps(part);
  return true;
}

/* A ruby's base range, for finding the rubies nested in another's base. */
typedef struct NestedBase {
  size_t start, end, index;
} NestedBase;

static int nested_base_order(const void * a, const void * b) {
  const NestedBase * x = a, * y = b;
  if (x->start != y->start) return x->start < y->start ? -1 : 1;
  if (x->end != y->end) return x->end > y->end ? -1 : 1;  /* the outer first */
  return x->index < y->index ? -1 : x->index > y->index;
}

/* css-ruby-1 "Nested pairing": a ruby whose base is made of the bases of rubies nested in it spans their columns. The columns of `source`, where the
 * rubies strictly inside its base cover it without gap or overlap and are two or more: written to `out` (room for `count`), and counted; 0
 * otherwise. `bases` is every ruby's base, ordered by nested_base_order(). */
static size_t nested_columns(const NestedBase * bases, size_t count, const LI_Annotation * items, const LI_Annotation * source,
    GLAYINLINE_RubyColumn * out) {
  size_t lo = 0, hi = count, at = source->base_start, n = 0;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (bases[mid].start < source->base_start) lo = mid + 1;
    else hi = mid;
  }
  for (; lo < count && bases[lo].start < source->base_end; lo++) {
    const NestedBase * b = &bases[lo];
    if (b->start < at || b->end > source->base_end || (b->start == source->base_start && b->end == source->base_end)) continue;
    if (b->start != at) return 0;
    const LI_Annotation * a = &items[b->index];
    out[n].length = b->end - b->start;
    out[n++].align = a->base_align_set ? a->base_align : a->align;
    at = b->end;
  }
  return at == source->base_end && n > 1 ? n : 0;
}

static GLAYINLINE_Result create_annotations_resolved(LI_Paragraph * p, const char * base,
    const LI_Annotation * items,
    size_t count, GLAYINLINE_Error * error);

/** Whether ruby @p a is hidden: asked to be, or its text is its base's (css-ruby-1 "Hiding Annotations"). */
static bool annotation_hidden(const char * text, const LI_Annotation * a) {
  if (a->kind != GLAYINLINE_ANNOTATION_RUBY || a->white_space) return false;
  if (a->hidden) return true;
  if (a->merge) return false;   // css-ruby-1 2.4: under `ruby-merge: merge`, hiding is disabled
  if (a->own_text) return false;   // the caller knows of text that is not here
  return a->text_length == a->base_end - a->base_start && a->text_length
      && memcmp(a->text, text + a->base_start, a->text_length) == 0;
}

static GLAYINLINE_Result create_annotations_shown(LI_Paragraph * p, const char * text,
    const LI_Annotation * items, size_t count,
    GLAYINLINE_Error * error);

/** Whether box @p k of annotation @p a has a part in the slice [@p start, @p end) of its text. */
static bool box_in_slice(const LI_Annotation * a, size_t k, size_t start, size_t end) {
  const LI_InlineBox * b = &a->boxes[k];
  if (start == 0 && end == a->text_length) return true;
  if (b->start != b->end) return b->start < end && b->end > start;
  /* An empty box where a box around it with content ends goes with that end, so that it stays inside it. */
  for (size_t up = b->parent, guard = 0; up && up <= a->box_count && guard < a->box_count; up = a->boxes[up - 1].parent, guard++) {
    const LI_InlineBox * q = &a->boxes[up - 1];
    if (q->start == q->end) continue;
    if (q->end == b->start) return b->start > start && b->start <= end;
    break;
  }
  return b->start >= start && b->start < end;
}

void glayinline_lay_annotation_cut_base_boxes(const LI_Annotation * a, size_t start, size_t end,
    LI_Annotation * children, size_t child_count) {
  for (size_t i = 0; i < child_count; i++) {
    const size_t box = children[i].base_box;
    if (!box || box > a->box_count) continue;
    size_t at = 0;
    for (size_t k = 0; k < box; k++) at += box_in_slice(a, k, start, end);
    children[i].base_box = box_in_slice(a, box - 1, start, end) ? at : 0;
  }
}

/** A stretch of a paragraph under emphasis marks, on one side. */
typedef struct {
  int position;
  size_t start, end;
} MarkedStretch;

static int stretch_order(const void * x, const void * y) {
  const MarkedStretch * a = x, * b = y;
  if (a->position != b->position) return a->position < b->position ? -1 : 1;
  return a->start < b->start ? -1 : a->start > b->start;
}

/**
 * The stretches under emphasis marks, by side and start; no two on a side overlap but where they are the same
 * (glayinline_lay_annotation_tree_valid()). @p out has room for every annotation.
 */
static size_t marked_stretches(const LI_Annotation * items, size_t count, MarkedStretch * out) {
  size_t n = 0;
  for (size_t i = 0; i < count; i++) {
    if (items[i].kind != GLAYINLINE_ANNOTATION_EMPHASIS) continue;
    out[n++] = (MarkedStretch){(int)items[i].position, items[i].base_start, items[i].base_end};
  }
  if (n > 1) qsort(out, n, sizeof *out, stretch_order);
  return n;
}

/** Whether emphasis marks on ruby @p a's side cover any of its base. */
static bool under_emphasis(const MarkedStretch * marked, size_t count, const LI_Annotation * a) {
  size_t from = 0;   // those on its side, or one before, that begin before its base ends: the last of them ends last
  for (size_t to = count; from < to;) {
    const size_t mid = from + (to - from) / 2;
    if (marked[mid].position < (int)a->position
        || (marked[mid].position == (int)a->position && marked[mid].start < a->base_end)) from = mid + 1;
    else to = mid;
  }
  return from && marked[from - 1].position == (int)a->position && marked[from - 1].end > a->base_start;
}

GFNT_BidiDirection glayinline_lay_annotation_direction(const LI_Paragraph * p, const LI_Annotation * a) {
  const LI_InlineBox * boxes = p->options.boxes;
  const size_t box_count = p->options.box_count;
  if (a->kind != GLAYINLINE_ANNOTATION_RUBY) return GFNT_BIDI_AUTO;
  if (a->style.direction != GLAYINLINE_SPAN_DIRECTION_PARAGRAPH) {
    return a->style.direction == GLAYINLINE_SPAN_DIRECTION_RTL ? GFNT_BIDI_RTL : GFNT_BIDI_LTR;
  }
  if (a->base_box && a->base_box <= box_count) {
    /* The ruby box and the boxes it is in, nearest first. */
    for (size_t b = boxes[a->base_box - 1].parent, guard = 0; b && b <= box_count && guard < box_count;
        b = boxes[b - 1].parent, guard++) {
      if (boxes[b - 1].style.direction != GLAYINLINE_SPAN_DIRECTION_PARAGRAPH) {
        return boxes[b - 1].style.direction == GLAYINLINE_SPAN_DIRECTION_RTL ? GFNT_BIDI_RTL : GFNT_BIDI_LTR;
      }
    }
  }
  else {
    size_t narrowest = SIZE_MAX;
    GLAYINLINE_SpanDirection direction = GLAYINLINE_SPAN_DIRECTION_PARAGRAPH;
    for (size_t b = 0; b < box_count; b++) {
      if (boxes[b].start > a->base_start || boxes[b].end < a->base_end || boxes[b].end - boxes[b].start >= narrowest
          || boxes[b].style.direction == GLAYINLINE_SPAN_DIRECTION_PARAGRAPH) continue;
      narrowest = boxes[b].end - boxes[b].start;
      direction = boxes[b].style.direction;
    }
    if (direction != GLAYINLINE_SPAN_DIRECTION_PARAGRAPH) {
      return direction == GLAYINLINE_SPAN_DIRECTION_RTL ? GFNT_BIDI_RTL : GFNT_BIDI_LTR;
    }
  }
  return (p->para_level & 1) ? GFNT_BIDI_RTL : GFNT_BIDI_LTR;
}

void glayinline_lay_annotation_spread(const LI_Annotation * a, LI_ParagraphOptions * options) {
  options->ruby_spread = 0;
  if (a->kind != GLAYINLINE_ANNOTATION_RUBY || a->position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) return;
  if (a->align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN) options->ruby_spread = 1;
  else if (a->align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND) options->ruby_spread = 2;
  else return;
  /* The sheet's `rt { text-justify: ruby }`, unless it has its own. */
  options->justify = a->has_text_justify ? a->text_justify : GLAYINLINE_JUSTIFY_RUBY;
  /* Justified only when laid out as wide as its base: an unbounded layout (its own width) is not. */
  options->align = GLAYINLINE_ALIGN_JUSTIFY;
  options->align_last = GLAYINLINE_ALIGN_LAST_JUSTIFY;
}

void glayinline_lay_annotation_white_space(const LI_Annotation * a, LI_ParagraphOptions * options) {
  /* Its text is one space already where white space collapses (glayinline_lay_create_annotations()); preserved and
   * not wrapping (it is laid out on one line anyway), its spaces neither collapse nor hang as a line's end. */
  if (a->white_space) {
    options->white_space_collapse = GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
    options->no_wrap = true;
  }
  else if (a->has_white_space) {
    /* Its own, where its rt's is not the block's. */
    options->white_space_collapse = a->white_space_collapse;
    options->no_wrap = a->no_wrap;
  }
}

GLAYINLINE_Result glayinline_lay_annotation_content(const GLAYINLINE_Allocator * allocator, const LI_Annotation * a,
    const LI_TextStyle * style, size_t start, size_t end, LI_AnnotationContent * out) {
  memset(out, 0, sizeof *out);
  out->one.length = end - start;
  out->one.style = *style;
  out->spans = &out->one;
  out->span_count = 1;
  if (a->span_count) {
    /* Each span's piece in the slice; where none is (an empty slice), the one it is at, empty. */
    size_t at = 0, n = 0, holder = a->span_count - 1;
    LI_TextSpan * spans = allocator->calloc_fn(allocator->ctx, a->span_count, sizeof *spans);
    if (!spans) return GLAYINLINE_ERR_OOM;
    out->spans = spans;
    out->span_count = 0;
    for (size_t k = 0; k < a->span_count; at += a->spans[k].length, k++) {
      const size_t lo = at > start ? at : start, hi = at + a->spans[k].length < end ? at + a->spans[k].length : end;
      if (holder == a->span_count - 1 && start < at + a->spans[k].length) holder = k;
      if (lo >= hi) continue;
      spans[n].length = hi - lo;
      spans[n].style = a->spans[k].style;
      n++;
    }
    if (!n) {
      spans[0].length = 0;
      spans[0].style = a->spans[holder].style;
      n = 1;
    }
    out->span_count = n;
  }
  if (a->box_count) {
    /* The boxes with content in the slice, or empty at a place in it, keep their order and so their parents; a box
     * cut by the slice has no edge at the cut unless it is a clone (box-decoration-break). */
    size_t n = 0;
    out->boxes = allocator->calloc_fn(allocator->ctx, a->box_count, sizeof *out->boxes);
    out->from = allocator->calloc_fn(allocator->ctx, a->box_count, sizeof *out->from);
    out->cut = allocator->calloc_fn(allocator->ctx, a->box_count, sizeof *out->cut);
    if (!out->boxes || !out->from || !out->cut) return GLAYINLINE_ERR_OOM;
    for (size_t k = 0; k < a->box_count; k++) {
      const LI_InlineBox * b = &a->boxes[k];
      if (!box_in_slice(a, k, start, end)) continue;
      LI_InlineBox * c = &out->boxes[n];
      *c = *b;
      c->start = (b->start > start ? b->start : start) - start;
      c->end = (b->end < end ? b->end : end) - start;
      if (c->end < c->start) c->end = c->start;
      out->cut[n] = (unsigned char)((a->box_cut ? a->box_cut[k] : 0) | (b->start < start ? 1 : 0)
          | (b->end > end ? 2 : 0));
      if ((out->cut[n] & 1) && !b->clone) c->edge_start = 0, c->start_part = 0, c->edge_start_cancels = false;
      if ((out->cut[n] & 2) && !b->clone) c->edge_end = 0, c->end_part = 0, c->edge_end_cancels = false;
      c->parent = 0;
      /* What is kept so far is in order, so its parent is found by halves. */
      for (size_t lo = 0, hi = n; b->parent && lo < hi;) {
        const size_t mid = lo + (hi - lo) / 2;
        if (out->from[mid] == b->parent - 1) {
          c->parent = mid + 1;
          break;
        }
        if (out->from[mid] < b->parent - 1) lo = mid + 1;
        else hi = mid;
      }
      out->from[n] = k;
      n++;
    }
    out->box_count = n;
    /* Indices into the annotation's own boxes, through those of the whole it is a piece of. */
    for (size_t q = 0; a->box_from && q < n; q++) out->from[q] = a->box_from[out->from[q]];
  }
  return GLAYINLINE_OK;
}

void glayinline_lay_annotation_content_free(const GLAYINLINE_Allocator * allocator, LI_AnnotationContent * content) {
  if (content->spans != &content->one) allocator->free_fn(allocator->ctx, content->spans);
  allocator->free_fn(allocator->ctx, content->boxes);
  allocator->free_fn(allocator->ctx, content->from);
  allocator->free_fn(allocator->ctx, content->cut);
  memset(content, 0, sizeof *content);
}

GLAYINLINE_Result glayinline_lay_annotation_content_copy(const GLAYINLINE_Allocator * allocator,
    const LI_Annotation * a, LI_Annotation * out) {
  LI_TextSpan * spans = NULL;
  LI_InlineBox * boxes = NULL;
  size_t * from = NULL;
  unsigned char * cut = NULL;
  out->spans = NULL;
  out->boxes = NULL;
  out->box_from = NULL;
  out->box_cut = NULL;
  if (a->span_count && !(spans = allocator->calloc_fn(allocator->ctx, a->span_count, sizeof *spans))) goto oom;
  if (a->box_count && !(boxes = allocator->calloc_fn(allocator->ctx, a->box_count, sizeof *boxes))) goto oom;
  if (a->box_from && !(from = allocator->calloc_fn(allocator->ctx, a->box_count, sizeof *from))) goto oom;
  if (a->box_cut && !(cut = allocator->calloc_fn(allocator->ctx, a->box_count, sizeof *cut))) goto oom;
  if (spans) memcpy(spans, a->spans, a->span_count * sizeof *spans);
  if (boxes) memcpy(boxes, a->boxes, a->box_count * sizeof *boxes);
  if (from) memcpy(from, a->box_from, a->box_count * sizeof *from);
  if (cut) memcpy(cut, a->box_cut, a->box_count * sizeof *cut);
  out->spans = spans;
  out->boxes = boxes;
  out->box_from = from;
  out->box_cut = cut;
  return GLAYINLINE_OK;
oom:
  allocator->free_fn(allocator->ctx, spans);
  allocator->free_fn(allocator->ctx, boxes);
  allocator->free_fn(allocator->ctx, from);
  allocator->free_fn(allocator->ctx, cut);
  out->span_count = 0;
  out->box_count = 0;
  return GLAYINLINE_ERR_OOM;
}

void glayinline_lay_annotation_content_release(const GLAYINLINE_Allocator * allocator, LI_Annotation * a) {
  allocator->free_fn(allocator->ctx, (void *)a->spans);
  allocator->free_fn(allocator->ctx, (void *)a->boxes);
  allocator->free_fn(allocator->ctx, (void *)a->box_from);
  allocator->free_fn(allocator->ctx, (void *)a->box_cut);
  a->spans = NULL;
  a->boxes = NULL;
  a->box_from = NULL;
  a->box_cut = NULL;
  a->span_count = 0;
  a->box_count = 0;
}

void glayinline_lay_annotation_strut(const LI_Annotation * a, LI_ParagraphOptions * options, LI_TextStyle * storage) {
  /* Its own content has its container's strut: under spans or boxes, and under a vertical-align of its own. White space with
   * no text left has it too, and so the height its space would have. */
  if (!(a->white_space && !a->text_length) && (a->kind != GLAYINLINE_ANNOTATION_RUBY
      || (a->style.alignment == GLAYINLINE_ALIGNMENT_BASELINE && !a->span_count && !a->box_count
          && a->style.baseline_shift == GLAYINLINE_BASELINE_SHIFT_NONE))) return;
  *storage = a->style;
  storage->alignment = GLAYINLINE_ALIGNMENT_BASELINE;
  storage->baseline_shift = GLAYINLINE_BASELINE_SHIFT_NONE;
  storage->baseline_shift_value = 0;
  storage->baseline_shift_exact = 0;
  options->strut = true;
  options->strut_style = storage;
  /* Spans carry their own styles, so the annotation's shift is not in them; without spans the text is in its style. */
  if (a->span_count && shifts_from_strut(&a->style)) {
    options->root_shift = a->style.baseline_shift;
    options->root_shift_value = a->style.baseline_shift_value;
    options->root_shift_exact = a->style.baseline_shift_exact;
  }
}

void glayinline_lay_annotation_writing_mode(const LI_Annotation * a, LI_ParagraphOptions * options) {
  /* An inter-character annotation is set `vertical-rl` (css-ruby-1); it is one only in horizontal text, `over` having
   * taken its place in a column. */
  if (a->kind == GLAYINLINE_ANNOTATION_RUBY && a->position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) {
    options->writing_mode = GLAYINLINE_WRITING_VERTICAL_RL;
  }
}

GFNT_F26Dot6 glayinline_lay_inter_character_width(const PAnnotation * a) {
  const double width = a->ascent + a->descent;
  return width < 0 ? 0 : width > (double)(INT32_MAX / 4) ? INT32_MAX / 4 : (GFNT_F26Dot6)glayinline_lay_unit(width);
}

static bool inter_character(const PAnnotation * a) {
  return a->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER;
}

/**
 * An inter-character annotation is spliced into the base level right of its base, as an inline block (css-ruby-1,
 * "Inter-character Ruby Layout"): its column's thickness is room after the base's rightmost unit, which no line break
 * comes between. Levels on one base stack rightward, each a column of its own.
 */

/** Whether ruby annotation @p a's text may be broken across lines: it has a soft wrap opportunity within it. */
static bool breakable_within(const PAnnotation * a) {
  const LI_Paragraph * text = a->shaped;
  if (!text || a->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) return false;
  for (size_t u = 0; u < text->unit_count; u++) {
    if ((text->units[u].opportunity || text->units[u].hard) && text->units[u].cp_end > 0
        && text->units[u].cp_end < text->length) return true;
  }
  return false;
}

/*
 * Where text [@p lo, @p hi) of annotation paragraph @p text is divided when @p before of the @p base_count code points of
 * its base are on the lines before: the unit boundary nearest in proportion; where it has none inside,
 * for a part of a merged annotation the whole staying with the base's first piece (@p merged_part).
 */
static size_t annotation_divide(const PAnnotation * a, size_t lo, size_t hi, size_t before, size_t base_count,
    bool merged_part) {
  const LI_Paragraph * text = a->shaped;
  /* Distances are kept times base_count, so that they are whole numbers. */
  const uint64_t at = (uint64_t)before * (hi - lo);
  size_t best = lo;
  uint64_t best_distance = at;
  bool divisible = false;
  if (a->text_cuts) {
    /* The two places on either side of the share itself. */
    size_t from = 0;
    for (size_t to = a->text_cut_count; from < to;) {
      const size_t mid = from + (to - from) / 2;
      const size_t cut = a->text_cuts[mid];
      if (cut <= lo || (uint64_t)(cut - lo) * base_count < at) from = mid + 1;
      else to = mid;
    }
    const size_t after = from < a->text_cut_count && a->text_cuts[from] < hi ? a->text_cuts[from] : hi;
    const size_t before_it = from && a->text_cuts[from - 1] > lo ? a->text_cuts[from - 1] : lo;
    divisible = after < hi || before_it > lo;
    /* The later of two as near. */
    best = (uint64_t)(after - lo) * base_count - at <= at - (uint64_t)(before_it - lo) * base_count ? after : before_it;
    return !merged_part || divisible ? best : hi;
  }
  for (size_t u = 0; u <= text->unit_count; u++) {
    size_t candidate;
    if (u == text->unit_count) candidate = hi;
    else if (text->units[u].opportunity || text->units[u].hard) candidate = text->units[u].cp_end;
    else continue;
    if (candidate <= lo || candidate > hi) continue;
    divisible = divisible || candidate < hi;
    const uint64_t place = (uint64_t)(candidate - lo) * base_count;
    const uint64_t distance = place > at ? place - at : at - place;
    if (distance < best_distance || (distance == best_distance && candidate > best)) {
      best = candidate;
      best_distance = distance;
    }
  }
  return !merged_part || divisible ? best : hi;
}

size_t glayinline_lay_annotation_split(const PAnnotation * a, size_t base_cp) {
  const LI_Paragraph * text = a->shaped;
  /* A block ellipsis mark inside the base is not of it: the annotation is divided as it is without the mark. */
  const size_t mark = a->mark_cp_hi - a->mark_cp_lo;
  const size_t n = text ? text->length : 0, base_count = a->cp_end - a->cp_start - mark;
  if (!n || base_cp <= a->cp_start) return 0;
  if (base_cp >= a->cp_end) return n;
  /* A merged annotation divided between two of its bases, or in the white space between them, is divided there: each
   * part of the text stays over its own base. */
  for (size_t k = 1; k < a->part_count; k++) {
    if (base_cp < a->parts[k - 1].cp_end || base_cp > a->parts[k].cp_start) continue;
    for (size_t c = 0; c <= n; c++) if (text->cp_byte[c] == a->parts[k].text_start) return c;
  }
  /* Divided inside one of its bases, it is that base's text alone that is divided, so that each sibling's goes to the
   * line its base is on. */
  for (size_t k = 0; k < a->part_count; k++) {
    const PMergePart * part = &a->parts[k];
    if (base_cp <= part->cp_start || base_cp >= part->cp_end) continue;
    size_t lo = 0, hi = 0;
    while (lo < n && text->cp_byte[lo] < part->text_start) lo++;
    for (hi = lo; hi < n && text->cp_byte[hi] < part->text_end;) hi++;
    /* A line may end after the white space a base starts with: the text is all on what follows. */
    if (base_cp <= part->cp_content) return lo;
    return annotation_divide(a, lo, hi, base_cp - part->cp_start, part->cp_end - part->cp_start, true);
  }
  size_t before = base_cp - a->cp_start;
  if (mark && base_cp > a->mark_cp_lo) before -= (base_cp < a->mark_cp_hi ? base_cp : a->mark_cp_hi) - a->mark_cp_lo;
  return annotation_divide(a, 0, n, before, base_count, false);
}

/** The length of the units [@p lo, @p hi) of a base, without a block ellipsis mark among them, to the nearest step. */
static GFNT_F26Dot6 units_length(const LI_Paragraph * p, size_t lo, size_t hi) {
  int64_t width = 0, part = 0;

  for (size_t u = lo; u < hi; u++) {
    if (glayinline_lay_in_mark(p, u)) continue;
    width += p->units[u].width;
    part += p->units[u].part;
  }
  return (GFNT_F26Dot6)(width + glayinline_lay_part_steps(part));
}

/** The advance of annotation @p a's text from code point @p lo to @p hi, its units' boundaries, without the spaces that hang at a line's end. */
static GFNT_F26Dot6 annotation_piece_advance(const PAnnotation * a, size_t lo, size_t hi) {
  int64_t sum = 0, part = 0;
  if (!a->shaped) return 0;
  size_t end = a->shaped->unit_count;
  while (end && a->shaped->units[end - 1].cp_end > hi) end--;
  while (end && a->shaped->units[end - 1].cp_start >= lo && a->shaped->units[end - 1].space
      && glayinline_lay_spaces_hang(a->shaped, &a->shaped->units[end - 1])) end--;
  for (size_t u = 0; u < end; u++) {
    const Unit * unit = &a->shaped->units[u];
    if (unit->cp_start < lo) continue;
    sum += unit->width;
    part += unit->part;
  }
  sum += glayinline_lay_part_steps(part);
  return sum > INT32_MAX ? INT32_MAX : (GFNT_F26Dot6)sum;
}

bool glayinline_lay_box_base(const LI_Paragraph * p, size_t b, size_t * start, size_t * end) {
  if (!b || !p->boxes[b - 1].first) return false;
  /* The nearest base box at or around it: one further out covers more, so is outside a base if this one is. */
  const size_t base = p->boxes[b - 1].base_around;
  if (!base) return false;
  const PBox * box = &p->boxes[base - 1];
  *start = p->cp_byte[p->units[box->first - 1].cp_start];
  *end = p->cp_byte[p->units[box->last - 1].cp_end];
  return true;
}

bool glayinline_lay_box_outside_base(const LI_Paragraph * p, size_t b, size_t base_box) {
  if (!base_box || base_box > p->box_count) return false;
  const size_t parent = p->boxes[base_box - 1].parent;
  const size_t outer = parent ? p->boxes[parent - 1].base_around : 0;
  return b && outer && b <= outer && outer <= p->boxes[b - 1].end;
}

/**
 * The next box after box @p b, or the first with @p b 0, that is a base box within bytes [@p start, @p end) or inside one and
 * whose edges are in the bases there; 0 when there is none. @p base is the caller's to keep between calls, from 0.
 */
static size_t next_base_box(const LI_Paragraph * p, const bool * is_base, size_t start, size_t end, size_t b, size_t * base) {
  if (!b) {
    /* Boxes come in the order they start: one that starts before the units is no base within them. */
    for (size_t to = p->options.box_count; b < to;) {
      const size_t mid = b + (to - b) / 2;
      if (p->options.boxes[mid].start < start) b = mid + 1;
      else to = mid;
    }
  }
  /* (*base is the outermost base box within the bytes whose boxes are being passed, or 0.) */
  for (b++; b <= p->options.box_count && p->options.boxes[b - 1].start <= end; b++) {
    const LI_InlineBox * box = &p->options.boxes[b - 1];
    /* A box comes before those inside it, which are the ones whose parents are no earlier than it. */
    if (*base && box->parent < *base) *base = 0;
    if (!*base && box->start >= start && box->end <= end && is_base[b - 1]) *base = b;
    if (box->start == box->end && (box->start <= start || box->start >= end)) continue;
    if (*base) return b;
  }
  return 0;
}

/*
 * The inline-axis margins, borders and paddings inside the bases of units [lo, hi): a ruby column is as wide as its
 * base box's margin box (css-ruby-1 3.1.1), which the units' own widths leave out. It is read while the paragraph is
 * created, when its boxes are still the given ones. @p is_base says of each of those whether it is an annotation's base.
 */
static GFNT_F26Dot6 base_edges(const LI_Paragraph * p, const bool * is_base, size_t lo, size_t hi) {
  if (!p->options.boxes || hi <= lo) return 0;
  const size_t start = p->cp_byte[p->units[lo].cp_start], end = p->cp_byte[p->units[hi - 1].cp_end];
  int64_t sum = 0;
  for (size_t b = 0, base = 0; (b = next_base_box(p, is_base, start, end, b, &base)) != 0;) {
    sum += (int64_t)p->options.boxes[b - 1].edge_start + p->options.boxes[b - 1].edge_end;
  }
  return sum > INT32_MAX ? INT32_MAX : sum < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)sum;
}

/** Whether a soft wrap may divide the base of @p a. */
static bool divisible_base(const LI_Paragraph * p, const PAnnotation * a) {
  for (size_t u = a->unit_start; u + 1 < a->unit_end; u++) {
    if ((p->units[u].opportunity || p->units[u].emergency) && !glayinline_lay_ends_line(&p->units[u])) return true;
  }
  return false;
}

/** The unit of base @p a, counted from its first, that holds byte @p at, or the number of them. */
static size_t base_unit_of(const LI_Paragraph * p, const PAnnotation * a, size_t at) {
  size_t lo = a->unit_start;
  for (size_t hi = a->unit_end; lo < hi;) {
    const size_t mid = lo + (hi - lo) / 2;
    if (p->cp_byte[p->units[mid].cp_end] <= at) lo = mid + 1;
    else hi = mid;
  }
  return lo - a->unit_start;
}

/** Note what a line needs to know of the base of @p a that it divides, before its room is made, and of the texts over it. */
static GLAYINLINE_Result note_divisible(LI_Paragraph * p, const bool * is_base, PAnnotation * a) {
  const size_t count = a->unit_end - a->unit_start;
  LI_BaseSum * sums = p->allocator->calloc_fn(p->allocator->ctx, count + 1, sizeof *sums);
  if (!sums) return GLAYINLINE_ERR_OOM;
  a->base_sums = sums;
  p->ruby_divisible = true;
  for (size_t j = a->base_head; j != SIZE_MAX; j = p->annotations[j].base_next) {
    const GLAYINLINE_Result r = glayinline_lay_ruby_note_text(p->allocator, &p->annotations[j]);
    if (r != GLAYINLINE_OK) return r;
  }
  if (p->options.boxes) {
    const size_t start = p->cp_byte[p->units[a->unit_start].cp_start], end = p->cp_byte[p->units[a->unit_end - 1].cp_end];
    for (size_t b = 0, base = 0; (b = next_base_box(p, is_base, start, end, b, &base)) != 0;) {
      const LI_InlineBox * box = &p->options.boxes[b - 1];
      const size_t first = base_unit_of(p, a, box->start), last = base_unit_of(p, a, box->end > box->start ? box->end - 1 : box->start);
      sums[first < count ? first + 1 : count].edges += box->edge_start;
      sums[last < count ? last + 1 : count].edges += box->edge_end;
    }
  }
  for (size_t k = 0; k < count; k++) {
    const Unit * unit = &p->units[a->unit_start + k];
    const bool mark = glayinline_lay_in_mark(p, a->unit_start + k);
    sums[k + 1].width = sums[k].width + (mark ? 0 : unit->width);
    sums[k + 1].part = sums[k].part + (mark ? 0 : unit->part);
    sums[k + 1].edges += sums[k].edges;
  }
  return GLAYINLINE_OK;
}

/** Give unit @p u of base @p a room for its ruby before and after its content. */
static void add_ruby_room(LI_Paragraph * p, const PAnnotation * a, size_t u, GFNT_F26Dot6 lead, GFNT_F26Dot6 trail) {
  Unit * unit = &p->units[u];
  const bool rtl = (p->runs[unit->run].level & 1) != 0;
  /* The glyphs are placed left to right, so right-to-left content has its logical lead on its right. */
  if (unit->g_hi > unit->g_lo) {
    p->glyphs[unit->g_lo].advance += rtl ? trail : lead;
    p->glyphs[unit->g_hi - 1].advance += rtl ? lead : trail;
  }
  unit->width += lead + trail;
  LI_SET_RARE(p, unit, ruby_added, unit->rare->ruby_added + lead + trail);
  LI_SET_RARE(p, unit, ruby_lead, unit->rare->ruby_lead + lead);
  if (a->base_sums) {
    LI_BaseSum * at = &a->base_sums[u - a->unit_start];
    at->lead = lead;
    at[1].room = lead + trail;   /* made a sum when all of them have theirs: sum_ruby_room() */
  }
}

static void sum_ruby_room(const PAnnotation * a) {
  for (size_t k = 0; a->base_sums && k < a->unit_end - a->unit_start; k++) a->base_sums[k + 1].room += a->base_sums[k].room;
}

/**
 * Reserve room for the ruby over base @p a piece by piece, where a forced break inside the base divides it: each piece
 * of the base is on a line of its own with its piece of each level (css-ruby-1, "Breaking Within Bases"), so each is
 * widened to its widest piece as a base is to its widest level, by the alignment over that piece. Whether a forced break
 * is there.
 */
static bool reserve_ruby_pieces(LI_Paragraph * p, const bool * is_base, size_t i) {
  const PAnnotation * a = &p->annotations[i];
  bool divided = false;
  for (size_t u = a->unit_start; u + 1 < a->unit_end; u++) if (glayinline_lay_ends_line(&p->units[u])) divided = true;
  if (!divided) return false;
  size_t lo = a->unit_start;
  for (size_t u = a->unit_start; u < a->unit_end; u++) {
    if (!glayinline_lay_ends_line(&p->units[u]) && u + 1 < a->unit_end) continue;
    const size_t hi = u + 1;
    const size_t cp_lo = lo == a->unit_start ? a->cp_start : p->units[lo].cp_start;
    const size_t cp_hi = hi == a->unit_end ? a->cp_end : p->units[hi].cp_start;
    /* The forced break itself takes no room on its line: the piece's room is spread over what is before it. */
    size_t room_hi = hi;
    while (room_hi > lo && p->units[room_hi - 1].hard) room_hi--;
    GFNT_F26Dot6 base_width = units_length(p, lo, room_hi), target;
    base_width += base_edges(p, is_base, lo, room_hi);
    target = base_width;
    for (size_t j = i; j != SIZE_MAX; j = p->annotations[j].base_next) {
      const PAnnotation * b = &p->annotations[j];
      if (inter_character(b)) continue;
      const GFNT_F26Dot6 piece = annotation_piece_advance(b, glayinline_lay_annotation_split(b, cp_lo),
          glayinline_lay_annotation_split(b, cp_hi));
      if (piece > target) target = piece;
    }
    for (size_t k = lo; target > base_width && k < room_hi; k++) {
      GFNT_F26Dot6 lead, trail;
      glayinline_lay_ruby_unit_space_in(p, a, lo, room_hi, k, target - base_width, &lead, &trail);
      add_ruby_room(p, a, k, lead, trail);
    }
    lo = hi;
  }
  return true;
}

static void reserve_inter_character(LI_Paragraph * p, const PAnnotation * a) {
  if (a->unit_end <= a->unit_start) return;
  const bool rtl = (p->runs[p->units[a->unit_start].run].level & 1) != 0;
  Unit * unit = &p->units[rtl ? a->unit_start : a->unit_end - 1];
  const GFNT_F26Dot6 width = glayinline_lay_inter_character_width(a);
  if (width <= 0 || unit->g_hi <= unit->g_lo) return;
  /* The glyphs are placed left to right: the room goes after the rightmost, and none of it before the first. */
  p->glyphs[unit->g_hi - 1].advance += width;
  unit->width += width;
  UnitRare * rare = glayinline_lay_unit_rare(p, unit);
  rare->ruby_added += width;
  if (rtl) rare->ruby_lead += width;   // read from the right, it is the unit's lead
  rare->inter_after += width;
}

GLAYINLINE_Result glayinline_lay_create_annotations(LI_Paragraph * p, const char * text, const LI_Annotation * items,
    size_t count, GLAYINLINE_Error * error) {
  size_t shown = 0, spaces = 0;
  LI_Annotation * kept;
  GLAYINLINE_Result r;

  for (size_t i = 0; i < count; i++) {
    if (!items[i].white_space) continue;
    bool only_space = true;
    for (size_t b = 0; b < items[i].text_length; b++) {
      const char c = items[i].text[b];
      only_space = only_space && (c == ' ' || c == '\t' || c == '\n' || c == '\r');
    }
    if (items[i].kind != GLAYINLINE_ANNOTATION_RUBY || !only_space || items[i].child_count) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, items[i].base_start, GFNT_GLYPH_NONE,
          "inter-annotation white space is a ruby of white space only, with no children");
    }
    spaces += items[i].text_length > 1 || (items[i].text_length && items[i].text[0] != ' ');   /* not already one space, or none */
  }
  if (spaces && glayinline_lay_spaces_collapse(p->options.white_space_collapse)) {
    /* Collapsing white space inside a line of annotations leaves one space. */
    LI_Annotation * one = p->allocator->malloc_fn(p->allocator->ctx, count * sizeof *one);

    if (!one) return GLAYINLINE_ERR_OOM;
    for (size_t i = 0; i < count; i++) {
      one[i] = items[i];
      if (one[i].white_space && one[i].text_length) {
        one[i].text = " ";
        one[i].text_length = 1;
      }
    }
    r = glayinline_lay_create_annotations(p, text, one, count, error);
    p->allocator->free_fn(p->allocator->ctx, one);
    return r;
  }
  for (size_t i = 0; i < count; i++) {
    shown += !annotation_hidden(text, &items[i]);
  }
  if (shown == count) return create_annotations_shown(p, text, items, count, error);
  /* Which they were, for who asks after one (glayinline_layout_annotation_anchor()). */
  p->hidden_ruby = p->allocator->malloc_fn(p->allocator->ctx, (count - shown) * sizeof *p->hidden_ruby);
  if (!p->hidden_ruby) return GLAYINLINE_ERR_OOM;
  for (size_t i = 0; i < count; i++) {
    if (annotation_hidden(text, &items[i])) p->hidden_ruby[p->hidden_ruby_count++] = items[i].index;
  }
  /* A hidden annotation is left out: what was beside it is now apart, since merging needs bases that touch. Under
   * emphasis marks on its side it is kept as an empty one instead, which takes no room along the line and joins
   * nothing, so that the marks go outside it as they do outside a shown one (css-text-decor-4: "This includes
   * auto-hidden and empty ruby annotations"). */
  MarkedStretch * marked = p->allocator->malloc_fn(p->allocator->ctx, count * sizeof *marked);
  if (!marked) return GLAYINLINE_ERR_OOM;
  const size_t marks = marked_stretches(items, count, marked);
  for (size_t i = 0; marks && i < count; i++) {
    shown += annotation_hidden(text, &items[i]) && under_emphasis(marked, marks, &items[i]);
  }
  kept = shown ? p->allocator->malloc_fn(p->allocator->ctx, shown * sizeof *kept) : NULL;
  if (shown && !kept) {
    p->allocator->free_fn(p->allocator->ctx, marked);
    return GLAYINLINE_ERR_OOM;
  }
  for (size_t i = 0, k = 0; i < count; i++) {
    if (!annotation_hidden(text, &items[i])) kept[k++] = items[i];
    else if (marks && under_emphasis(marked, marks, &items[i])) {
      kept[k] = items[i];
      kept[k].text = NULL;
      kept[k].text_length = 0;
      kept[k].hidden = false;
      kept[k].merge = kept[k].merge_auto = false;
      kept[k].children = NULL;
      kept[k].child_count = 0;
      k++;
    }
  }
  p->allocator->free_fn(p->allocator->ctx, marked);
  r = create_annotations_shown(p, text, kept, shown, error);
  if (kept) p->allocator->free_fn(p->allocator->ctx, kept);
  return r;
}

static GLAYINLINE_Result create_annotations_shown(LI_Paragraph * p, const char * text,
    const LI_Annotation * items, size_t count,
    GLAYINLINE_Error * error) {
  LI_Annotation * work = NULL;
  GLAYINLINE_Result r;
  bool any_auto = false;

  for (size_t i = 0; i < count; i++) any_auto = any_auto || items[i].merge_auto;
  const Bases bases = {text, p->options.boxes, p->options.boxes ? p->options.box_count : 0};
  if (!any_auto) return create_annotations_resolved(p, text, items, count, error);
  /* `ruby-merge: auto` (CSS Ruby 1, the specification's simplest rule): a run of compatible siblings is laid out
   * as separate when every annotation fits within the advance of its base, which is what `separate` gives, and as
   * merged when any is wider. The run is decided here; what follows sees `merge` or not. */
  work = p->allocator->malloc_fn(p->allocator->ctx, count * sizeof *work);
  if (!work) return GLAYINLINE_ERR_OOM;
  memcpy(work, items, count * sizeof *work);
  for (size_t i = 0; i < count;) {
    size_t end = i + 1;
    bool wide = false;

    while (work[i].merge_auto && end < count && work[end].merge_auto && annotation_mergeable(&bases, &work[end - 1], &work[end])) end++;
    /* A run of one has nothing to merge with, so nothing is shaped for it (the result would be the same). */
    for (size_t k = i; end > i + 1 && k < end; k++) {
      GFNT_F26Dot6 advance = 0;
      int64_t base = 0;

      if (!annotation_text_advance(p, &work[k], &advance) || !annotation_base_width(p, &work[k], &base)
          || advance > base) {
        wide = true;
        break;
      }
    }
    if (wide) {
      for (size_t k = i; k < end; k++) work[k].merge = true;
    }
    i = end;
  }
  r = create_annotations_resolved(p, text, work, count, error);
  p->allocator->free_fn(p->allocator->ctx, work);
  return r;
}

/**
 * The spans and boxes of siblings [@p first, @p last) merged into @p merged, in their order: a sibling without
 * spans of its own is one span in its style; each box moved to where its sibling's text is in the joined text.
 * @p part_box gets each box's index among its own sibling's (through the whole a sibling is a piece of). The arrays
 * set on @p merged are the caller's to free with merged_content_free.
 */
static GLAYINLINE_Result merged_content(const GLAYINLINE_Allocator * allocator, const LI_Annotation * items,
    size_t first, size_t last, LI_Annotation * merged, size_t ** part_box) {
  size_t spans = 0, boxes = 0;
  bool cut = false;
  *part_box = NULL;
  merged->spans = NULL;
  merged->span_count = 0;
  merged->boxes = NULL;
  merged->box_count = 0;
  merged->box_from = NULL;
  merged->box_cut = NULL;
  merged->children = NULL;
  merged->child_count = 0;
  size_t children = 0;
  for (size_t j = first; j < last; j++) children += items[j].child_count;
  for (size_t j = first; j < last; j++) {
    spans += items[j].span_count ? items[j].span_count : 1;
    boxes += items[j].box_count;
    cut = cut || items[j].box_cut;
  }
  LI_TextSpan * s = allocator->calloc_fn(allocator->ctx, spans, sizeof *s);
  LI_InlineBox * b = boxes ? allocator->calloc_fn(allocator->ctx, boxes, sizeof *b) : NULL;
  size_t * local = boxes ? allocator->calloc_fn(allocator->ctx, boxes, sizeof *local) : NULL;
  unsigned char * c = cut ? allocator->calloc_fn(allocator->ctx, boxes, sizeof *c) : NULL;
  LI_Annotation * kids = children ? allocator->calloc_fn(allocator->ctx, children, sizeof *kids) : NULL;
  merged->children = kids;
  merged->spans = s;
  merged->boxes = b;
  merged->box_cut = c;
  *part_box = local;
  if (!s || (boxes && (!b || !local)) || (cut && !c) || (children && !kids)) return GLAYINLINE_ERR_OOM;
  size_t at = 0, ns = 0, nb = 0, nk = 0;
  for (size_t j = first; j < last; j++) {
    const LI_Annotation * a = &items[j];
    if (!a->span_count) {
      s[ns].length = a->text_length;
      s[ns].style = a->style;
      /* The merged annotation's shift raises it with the rest. */
      if (shifts_from_strut(&a->style)) {
        s[ns].style.baseline_shift = GLAYINLINE_BASELINE_SHIFT_NONE;
        s[ns].style.baseline_shift_value = 0;
        s[ns].style.baseline_shift_exact = 0;
      }
      ns++;
    }
    for (size_t k = 0; k < a->span_count; k++) s[ns++] = a->spans[k];
    const size_t box_base = nb;
    for (size_t k = 0; k < a->box_count; k++, nb++) {
      b[nb] = a->boxes[k];
      b[nb].start += at;
      b[nb].end += at;
      if (b[nb].parent) b[nb].parent += box_base;
      local[nb] = a->box_from ? a->box_from[k] : k;
      if (c && a->box_cut) c[nb] = a->box_cut[k];
    }
    /* A nested ruby or emphasis marks stay over the same text, and on the same boxes, of the joined one. */
    for (size_t k = 0; k < a->child_count; k++, nk++) {
      kids[nk] = a->children[k];
      kids[nk].base_start += at;
      kids[nk].base_end += at;
      if (kids[nk].base_box) kids[nk].base_box += box_base;
    }
    at += a->text_length;
  }
  merged->span_count = ns;
  merged->box_count = nb;
  merged->child_count = nk;
  return GLAYINLINE_OK;
}

static void merged_content_free(const GLAYINLINE_Allocator * allocator, LI_Annotation * merged) {
  allocator->free_fn(allocator->ctx, (void *)merged->spans);
  allocator->free_fn(allocator->ctx, (void *)merged->boxes);
  allocator->free_fn(allocator->ctx, (void *)merged->box_cut);
}

/** An annotation by how many units its base has. */
typedef struct {
  size_t length, index;
} BaseLength;

static int length_order(const void * x, const void * y) {
  const BaseLength * a = x, * b = y;
  if (a->length != b->length) return a->length < b->length ? -1 : 1;
  return a->index < b->index ? -1 : a->index > b->index;
}

/**
 * Reserve the full annotation advance for breaking. Overhang is decided from the actual rendered line; it must
 * never reduce this paragraph-wide reservation. An inner base first (@p order), so that an outer base is measured with
 * the room its inner ones took.
 */
static GLAYINLINE_Result reserve_rubies(LI_Paragraph * p, const bool * is_base, const BaseLength * order) {
  for (size_t o = 0; o < p->annotation_count; o++) {
    const size_t i = order[o].index;
    PAnnotation * a = &p->annotations[i];
    if (a->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY) continue;
    if (a->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) {
      reserve_inter_character(p, a);
      continue;
    }
    bool first = true;
    GFNT_F26Dot6 base_width = 0, target = 0;
    for (size_t j = a->base_head; j != i; j = p->annotations[j].base_next) {
      if (!inter_character(&p->annotations[j])) {
        first = false;
        break;
      }
    }
    if (!first) continue;
    if (divisible_base(p, a)) {
      const GLAYINLINE_Result r = note_divisible(p, is_base, a);
      if (r != GLAYINLINE_OK) return r;
    }
    if (reserve_ruby_pieces(p, is_base, i)) {
      sum_ruby_room(a);
      continue;
    }
    base_width = units_length(p, a->unit_start, a->unit_end);
    p->annotations[i].base_edges = base_edges(p, is_base, a->unit_start, a->unit_end);
    base_width += p->annotations[i].base_edges;
    target = base_width;
    for (size_t j = i; j != SIZE_MAX; j = p->annotations[j].base_next) {
      const PAnnotation * b = &p->annotations[j];
      if (!inter_character(b) && b->advance > target) target = b->advance;
    }
    if (target > base_width) {
      GFNT_F26Dot6 auto_target = base_width;
      for (size_t j = i; j != SIZE_MAX; j = p->annotations[j].base_next) {
        const PAnnotation * b = &p->annotations[j];
        if (!inter_character(b) && b->descriptor.overhang != GLAYINLINE_RUBY_OVERHANG_NONE
            && b->advance > auto_target) auto_target = b->advance;
      }
      if (auto_target == target) {
        for (size_t j = i; j != SIZE_MAX; j = p->annotations[j].base_next) {
          PAnnotation * b = &p->annotations[j];
          if (!inter_character(b)) b->break_extra = target - base_width;
          if (b->descriptor.overhang == GLAYINLINE_RUBY_OVERHANG_SPACES) p->ruby_over_spaces = true;
        }
      }
    }
    if (target > base_width) {
      for (size_t u = a->unit_start; u < a->unit_end; u++) {
        GFNT_F26Dot6 lead, trail;
        glayinline_lay_ruby_unit_space(p, a, u, target - base_width, &lead, &trail);
        add_ruby_room(p, a, u, lead, trail);
      }
      sum_ruby_room(a);
    }
  }
  return GLAYINLINE_OK;
}

/* create_annotations_resolved() with its room for the nested pairing: `nested` the rubies' bases in order, `inner` room for `count` columns. */
static GLAYINLINE_Result create_annotations_paired(LI_Paragraph * p, const char * base, const LI_Annotation * items, size_t count,
    const NestedBase * nested, size_t nested_count, GLAYINLINE_RubyColumn * inner, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  if (!count) return GLAYINLINE_OK;
  p->annotations = allocator->calloc_fn(allocator->ctx, count, sizeof *p->annotations);
  if (!p->annotations) return GLAYINLINE_ERR_OOM;
  p->annotation_count = count;
  size_t out_i = 0;
  for (size_t i = 0; i < count; i++) {
    LI_Annotation merged_source;
    const LI_Annotation * source = &items[i];
    const Bases bases = {base, p->options.boxes, p->options.boxes ? p->options.box_count : 0};
    size_t group_end = i + 1;
    size_t merged_text_length = source->text_length;
    while (group_end < count && annotation_merge_compatible(&bases, &items[group_end - 1],
            &items[group_end])) {
      merged_text_length += items[group_end].text_length;
      group_end++;
    }
    PAnnotation * annotation = &p->annotations[out_i];
    bool merged_own = false;   // merged_source holds spans and boxes of the siblings', to be freed below
    /* A merged box is aligned by its container's values, a run of one included. */
    if (group_end > i + 1 || source->merge) {
      merged_source = *source;
      merged_source.align = merged_align_of(source);
      if (source->has_merged_text_justify) {
        merged_source.has_text_justify = true;
        merged_source.text_justify = source->merged_text_justify;
      }
    }
    if (group_end > i + 1) {
      merged_source.base_end = items[group_end - 1].base_end;
      merged_source.text_length = merged_text_length;
      merged_source.white_space = false;   /* a joined text is set as text, its white space already one space */
      bool content = false;
      for (size_t j = i; j < group_end; j++) content = content || items[j].span_count || items[j].box_count || items[j].child_count;
      if (content) {
        GLAYINLINE_Result mr = merged_content(allocator, items, i, group_end, &merged_source, &annotation->part_box);
        if (mr != GLAYINLINE_OK) {
          merged_content_free(allocator, &merged_source);
          allocator->free_fn(allocator->ctx, (void *)merged_source.children);
          return glayinline_error_set(error, mr, source->base_start, GFNT_GLYPH_NONE, "out of memory");
        }
        merged_own = true;
        /* Read while the annotation's own paragraph is made, below; the paragraph owns it from here. */
        annotation->merged_children = (void *)merged_source.children;
      }
      source = &merged_source;
    }
    else if (source->merge) source = &merged_source;
    LI_ParagraphOptions options = p->options;
    GLAYINLINE_Error child_error;
    LI_Layout annotation_layout = {0};
    size_t text_length = source->text_length;
    const char * text = source->text;
    GLAYINLINE_Result r;

    annotation->descriptor = *source;
    annotation->descriptor.children = NULL;   // the caller's, which are laid out in the annotation's own paragraph
    annotation->descriptor.child_count = 0;
    r = glayinline_lay_annotation_content_copy(allocator, source, &annotation->descriptor);
    if (merged_own) merged_content_free(allocator, &merged_source);
    if (r != GLAYINLINE_OK) {
      return glayinline_error_set(error, r, items[i].base_start, GFNT_GLYPH_NONE, "out of memory");
    }
    if (!glayinline_lay_annotation_byte_cp(p, source->base_start, &annotation->cp_start)
        || !glayinline_lay_annotation_byte_cp(p, source->base_end, &annotation->cp_end)) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, source->base_start, GFNT_GLYPH_NONE,
          "an annotation range ends inside a UTF-8 character");
    }
    if (p->ell_box_hi) {
      const size_t mark_lo = p->units[p->ell_box_lo].cp_start, mark_hi = p->units[p->ell_box_hi - 1].cp_end;
      if (mark_lo > annotation->cp_start && mark_hi < annotation->cp_end) {
        annotation->mark_cp_lo = mark_lo;
        annotation->mark_cp_hi = mark_hi;
      }
    }
    if (source->kind == GLAYINLINE_ANNOTATION_EMPHASIS
        && source->mark_kind != GLAYINLINE_EMPHASIS_MARK_STRING) {
      /* CSS Text Decoration 4, text-emphasis-style: the filled and the open form of each shape, by ::GLAYINLINE_EmphasisMark. */
      static const char * const filled_marks[] = {"•", "•", "●", "◉", "▲", "﹅", ""};
      static const char * const open_marks[] = {"◦", "◦", "○", "◎", "△", "﹆", ""};
      const bool default_shape = source->mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT
          || source->mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN;
      size_t base = annotation->cp_start;
      uint32_t cp = base < p->length ? p->cps[base] : 0;
      bool cjk = glayinline_lay_is_ideographic(cp);
      size_t mark = (size_t)source->mark_kind;
      bool filled = source->filled;
      if (default_shape) {
        mark = cjk && p->vertical ? GLAYINLINE_EMPHASIS_MARK_SESAME : GLAYINLINE_EMPHASIS_MARK_DOT;
        /* ::GLAYINLINE_EMPHASIS_MARK_DEFAULT is the filled dot or sesame, and ::GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN the open one */
        filled = source->mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT;
      }
      text = filled ? filled_marks[mark] : open_marks[mark];
      text_length = strlen(text);
    }
    annotation->unit_start = 0;
    for (size_t hi = p->unit_count; annotation->unit_start < hi;) {
      const size_t mid = annotation->unit_start + (hi - annotation->unit_start) / 2;
      if (p->units[mid].cp_end <= annotation->cp_start) annotation->unit_start = mid + 1;
      else hi = mid;
    }
    annotation->unit_end = annotation->unit_start;
    while (annotation->unit_end < p->unit_count
        && p->units[annotation->unit_end].cp_start < annotation->cp_end) {
      const Unit * unit = &p->units[annotation->unit_end];
      if (unit->cp_start < annotation->cp_start || unit->cp_end > annotation->cp_end) {
        return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, source->base_start, GFNT_GLYPH_NONE,
            "an annotation range splits a shaped cluster");
      }
      annotation->unit_end++;
    }
    if (annotation->unit_start == annotation->unit_end) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, source->base_start, GFNT_GLYPH_NONE,
          "an annotation range contains no shaped text");
    }
    annotation->text = allocator->calloc_fn(allocator->ctx, text_length + 1, 1);
    if (!annotation->text) return GLAYINLINE_ERR_OOM;
    annotation->descriptor.columns = NULL;
    /* A ruby with no columns of its own over the bases of rubies nested in it spans theirs. */
    LI_Annotation paired;
    if (!source->column_count && source->kind == GLAYINLINE_ANNOTATION_RUBY && !source->white_space && !source->merge && !source->merge_auto
        && group_end == i + 1) {
      const size_t columns = nested_columns(nested, nested_count, items, source, inner);
      if (columns) {
        paired = *source;
        paired.columns = inner;
        paired.column_count = columns;
        paired.column_origin = 0;
        source = &paired;
      }
    }
    if (source->column_count) {
      annotation->columns = allocator->calloc_fn(allocator->ctx, source->column_count, sizeof *annotation->columns);
      annotation->given_columns = allocator->calloc_fn(allocator->ctx, source->column_count,
          sizeof *annotation->given_columns);
      if (!annotation->columns || !annotation->given_columns) return GLAYINLINE_ERR_OOM;
      memcpy(annotation->given_columns, source->columns, source->column_count * sizeof *source->columns);
      annotation->descriptor.columns = annotation->given_columns;
      annotation->column_count = source->column_count;
      /* A column the piece does not reach ends where the base does, and holds nothing. */
      ptrdiff_t at = (ptrdiff_t)source->base_start + source->column_origin;
      for (size_t k = 0; k < source->column_count; k++) {
        at += (ptrdiff_t)source->columns[k].length;
        const size_t end = at <= (ptrdiff_t)source->base_start ? source->base_start
            : at >= (ptrdiff_t)source->base_end ? source->base_end : (size_t)at;
        if (!glayinline_lay_annotation_byte_cp(p, end, &annotation->columns[k].cp_end)) {
          return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, source->base_start, GFNT_GLYPH_NONE,
              "a ruby column ends inside a UTF-8 character");
        }
        annotation->columns[k].align = source->columns[k].align;
      }
    }
    if (group_end > i + 1) {
      size_t at = 0, box_at = 0;
      /* Each sibling is kept, with its base and its text in the joined text, for the boxes of a merged line track. */
      annotation->parts = allocator->calloc_fn(allocator->ctx, group_end - i, sizeof *annotation->parts);
      if (!annotation->parts) return GLAYINLINE_ERR_OOM;
      annotation->part_count = group_end - i;
      for (size_t j = i; j < group_end; j++) {
        PMergePart * part = &annotation->parts[j - i];
        part->index = items[j].index;
        part->base_start = items[j].base_start;
        part->base_end = items[j].base_end;
        if (!glayinline_lay_annotation_byte_cp(p, part->base_start, &part->cp_start)
            || !glayinline_lay_annotation_byte_cp(p, part->base_end, &part->cp_end)) {
          return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, part->base_start, GFNT_GLYPH_NONE,
              "an annotation range ends inside a UTF-8 character");
        }
        part->cp_content = part->cp_start;
        while (part->cp_content + 1 < part->cp_end && (p->cps[part->cp_content] == ' ' || p->cps[part->cp_content] == '\t'
                   || p->cps[part->cp_content] == '\n' || p->cps[part->cp_content] == '\r')) part->cp_content++;
        part->base_box = items[j].base_box;
        part->text_start = at;
        part->box_first = box_at;
        part->box_count = items[j].box_count;
        box_at += items[j].box_count;
        memcpy(annotation->text + at, items[j].text, items[j].text_length);
        at += items[j].text_length;
        part->text_end = at;
      }
      annotation->columns = allocator->calloc_fn(allocator->ctx, annotation->part_count, sizeof *annotation->columns);
      if (!annotation->columns) return GLAYINLINE_ERR_OOM;
      annotation->column_count = annotation->part_count;
      for (size_t j = i; j < group_end; j++) {
        annotation->columns[j - i].cp_end = annotation->parts[j - i].cp_end;
        annotation->columns[j - i].align = items[j].base_align_set ? items[j].base_align : items[j].align;
      }
      text = annotation->text;
    }
    else if (text_length) memcpy(annotation->text, text, text_length);
    annotation->descriptor.text = annotation->text;
    annotation->descriptor.text_length = text_length;
    LI_AnnotationContent content;
    r = glayinline_lay_annotation_content(allocator, &annotation->descriptor, &source->style, 0, text_length,
        &content);
    if (r != GLAYINLINE_OK) {
      glayinline_lay_annotation_content_free(allocator, &content);
      return glayinline_error_set(error, r, source->base_start, GFNT_GLYPH_NONE, "out of memory");
    }
    annotation->direction = glayinline_lay_annotation_direction(p, source);
    options.direction = annotation->direction;
    options.align = GLAYINLINE_ALIGN_START;
    options.max_lines = 0;
    options.line_height_step = 0;   /* a step is of the lines that hold the marks */
    options.ellipsis = NULL;
    options.annotation_text = true;
    options.block_ellipsis_box = 0;   // the base text's mark, not the annotation's
    options.block_ellipsis_line_start = 0;
    options.clamp_end = 0;   // the base text's clamp
    glayinline_lay_annotation_white_space(source, &options);
    glayinline_lay_annotation_spread(source, &options);
    LI_TextStyle strut_style;
    glayinline_lay_annotation_strut(source, &options, &strut_style);
    options.text_indent = 0;
    options.hanging_indent = false;
    options.annotations = source->children;
    options.annotation_count = source->child_count;
    options.boxes = content.boxes;   // its own, not the base text's
    options.box_count = content.box_count;
    glayinline_lay_annotation_writing_mode(source, &options);
    r = glayinline_engine_paragraph_create(annotation->text, text_length, content.spans, content.span_count, &options,
        allocator, &annotation->shaped, &child_error);
    glayinline_lay_annotation_content_free(allocator, &content);
    if (r != GLAYINLINE_OK) {
      return glayinline_lay_error_nested(error, r, &child_error, source->base_start, "could not shape ruby annotation text");
    }
    if (glayinline_engine_paragraph_max_content(annotation->shaped, &annotation->advance, NULL) != GLAYINLINE_OK) {
      return glayinline_error_set(error, GLAYINLINE_ERR_INVALID, source->base_start, GFNT_GLYPH_NONE,
          "ruby annotation advance exceeds the supported range");
    }
    r = glayinline_engine_paragraph_layout(annotation->shaped, LI_LAYOUT_UNBOUNDED, 0,
        &annotation_layout, &child_error);
    if (r != GLAYINLINE_OK) {
      return glayinline_lay_error_nested(error, r, &child_error, source->base_start, "could not measure ruby annotation text");
    }
    annotation->ascent = glayinline_lay_annotation_side(glayinline_lay_line_over(&annotation_layout.lines[0]), source->edge_over);
    annotation->descent = glayinline_lay_annotation_side(glayinline_lay_line_under(&annotation_layout.lines[0]), source->edge_under);
    glayinline_engine_layout_free(&annotation_layout);
    if (source->kind == GLAYINLINE_ANNOTATION_EMPHASIS) {
      if (source->mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT
          || source->mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN) {
        PAnnotation alternate = {0};
        const bool primary_cjk = strcmp(annotation->text, "﹅") == 0 || strcmp(annotation->text, "﹆") == 0;
        const uint32_t alternate_cp = primary_cjk ? 'A' : 0x4E00;
        r = glayinline_lay_shape_default_emphasis(p, annotation, alternate_cp, &alternate, error);
        if (r != GLAYINLINE_OK) return r;
        annotation->alternate_shaped = alternate.shaped;
        annotation->alternate_advance = alternate.advance;
        annotation->alternate_ascent = alternate.ascent;
        annotation->alternate_descent = alternate.descent;
      }
      out_i++;
      i = group_end - 1;
      continue;
    }
    for (size_t u = annotation->unit_start; u < annotation->unit_end; u++) {
      if (source->group_break && u + 1 < annotation->unit_end) {
        p->units[u].opportunity = false;
        p->units[u].emergency = false;
        p->units[u].hyphen = false;
      }
    }
    out_i++;
    i = group_end - 1;
  }
  p->annotation_count = out_i;
  const GLAYINLINE_Result indexed = glayinline_lay_index_annotations(p);
  if (indexed != GLAYINLINE_OK) return indexed;
  track_levels(p);
  /* css-ruby-1, "Breaking Within Bases": a line breaks within a base only where every annotation over it can be broken
   * too, at a soft wrap opportunity within it; none is in an inter-character annotation. A forced break still breaks. */
  for (size_t i = 0; i < p->annotation_count; i++) {
    const PAnnotation * a = &p->annotations[i];
    if (a->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY || breakable_within(a)) continue;
    for (size_t u = a->unit_start; u + 1 < a->unit_end; u++) {
      p->units[u].opportunity = false;
      p->units[u].emergency = false;
      p->units[u].hyphen = false;
    }
  }
  const size_t box_count = p->options.boxes ? p->options.box_count : 0;
  BaseLength * order = allocator->calloc_fn(allocator->ctx, out_i, sizeof *order);
  bool * is_base = allocator->calloc_fn(allocator->ctx, box_count + 1, sizeof *is_base);
  if (!order || !is_base) {
    allocator->free_fn(allocator->ctx, order);
    allocator->free_fn(allocator->ctx, is_base);
    return GLAYINLINE_ERR_OOM;
  }
  for (size_t i = 0; i < out_i; i++) {
    const PAnnotation * a = &p->annotations[i];
    order[i] = (BaseLength){a->unit_end - a->unit_start, i};
    if (a->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY) continue;
    for (size_t k = 0; k < (a->part_count ? a->part_count : 1); k++) {
      const size_t b = a->part_count ? a->parts[k].base_box : a->descriptor.base_box;
      if (b && b <= box_count) is_base[b - 1] = true;
    }
  }
  if (out_i > 1) {
    qsort(order, out_i, sizeof *order, length_order);
  }
  const GLAYINLINE_Result reserved = reserve_rubies(p, is_base, order);
  allocator->free_fn(allocator->ctx, order);
  allocator->free_fn(allocator->ctx, is_base);
  return reserved;
}

static GLAYINLINE_Result create_annotations_resolved(LI_Paragraph * p, const char * base, const LI_Annotation * items, size_t count,
    GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  if (!count) return GLAYINLINE_OK;
  NestedBase * nested = allocator->calloc_fn(allocator->ctx, count, sizeof *nested);
  GLAYINLINE_RubyColumn * inner = allocator->calloc_fn(allocator->ctx, count, sizeof *inner);
  GLAYINLINE_Result r = GLAYINLINE_ERR_OOM;
  if (nested && inner) {
    size_t nested_count = 0;
    for (size_t i = 0; i < count; i++) {
      if (items[i].kind == GLAYINLINE_ANNOTATION_RUBY && !items[i].white_space && items[i].base_end > items[i].base_start) {
        nested[nested_count++] = (NestedBase){items[i].base_start, items[i].base_end, i};
      }
    }
    qsort(nested, nested_count, sizeof *nested, nested_base_order);
    r = create_annotations_paired(p, base, items, count, nested, nested_count, inner, error);
  }
  allocator->free_fn(allocator->ctx, nested);
  allocator->free_fn(allocator->ctx, inner);
  return r;
}

void glayinline_lay_ruby_unit_space(const LI_Paragraph * p, const PAnnotation * annotation, size_t unit,
    GFNT_F26Dot6 extra, GFNT_F26Dot6 * lead, GFNT_F26Dot6 * trail) {
  glayinline_lay_ruby_unit_space_in(p, annotation, annotation->unit_start, annotation->unit_end, unit, extra, lead, trail);
}

/** A character of the Bopomofo script (Scripts.txt: Bopo). */
static bool is_bopomofo(uint32_t cp) {
  return (cp >= 0x02EA && cp <= 0x02EB) || (cp >= 0x3105 && cp <= 0x312F) || (cp >= 0x31A0 && cp <= 0x31BF);
}

bool glayinline_lay_ruby_opportunity(const LI_Paragraph * p, size_t j, size_t hi, GLAYINLINE_Justify mode) {
  const size_t next = glayinline_lay_next_seen(p, j, hi);
  if (next >= hi || glayinline_lay_passed_over(p, &p->units[j])) return false;
  const Unit * u = &p->units[j], * v = &p->units[next];
  const bool u_cjk = u->combined || glayinline_lay_is_ideographic(p->cps[u->cp_start]);
  const bool v_cjk = v->combined || glayinline_lay_is_ideographic(p->cps[v->cp_start]);
  const bool separator = glayinline_lay_space_widens(p, u)
      || (u->cp_end == u->cp_start + 1 && glayinline_lay_is_word_separator(p->cps[u->cp_start]));
  if (u->collapsed_away) return false;   /* white space that collapsing removed is not there */
  switch (mode) {
    case GLAYINLINE_JUSTIFY_NONE: return false;
    case GLAYINLINE_JUSTIFY_INTER_CHARACTER: return true;
    case GLAYINLINE_JUSTIFY_RUBY:
      /* auto, but none at a word separator and none between two Bopomofo characters (CSS Text 4). */
      if (separator || u->tab || u->replaced || v->tab
          || (is_bopomofo(p->cps[u->cp_start]) && is_bopomofo(p->cps[v->cp_start]))) {
        return false;
      }
      return u_cjk || (v_cjk && !u->object && !v->space);
    default: break;
  }
  if (separator) return true;
  /* text-justify: auto, which ruby-align takes for Han, Kana and Hangul as inter-character (css-ruby-1). */
  return mode == GLAYINLINE_JUSTIFY_AUTO && (u_cjk || (v_cjk && !u->object && !v->space && !v->tab));
}

GLAYINLINE_AnnotationAlign glayinline_lay_base_align(const PAnnotation * annotation) {
  return annotation->descriptor.base_align_set ? annotation->descriptor.base_align : annotation->descriptor.align;
}

void glayinline_lay_ruby_unit_space_in(const LI_Paragraph * p, const PAnnotation * annotation, size_t lo, size_t hi,
    size_t unit, GFNT_F26Dot6 extra, GFNT_F26Dot6 * lead, GFNT_F26Dot6 * trail) {
  *lead = *trail = 0;
  /* A block ellipsis mark inside the base is not of it, and takes none of the room. */
  while (lo < hi && glayinline_lay_in_mark(p, lo)) lo++;
  while (hi > lo && glayinline_lay_in_mark(p, hi - 1)) hi--;
  if (hi == lo || extra <= 0 || unit < lo || unit >= hi || glayinline_lay_in_mark(p, unit)) return;
  GLAYINLINE_AnnotationAlign align = glayinline_lay_base_align(annotation);
  if (annotation->column_count > 1) {
    /* css-ruby-1 "Column sizing": the columns here share the difference equally, each placing its own. */
    size_t at = lo, count = 0, mine = 0, mine_lo = lo, mine_hi = hi;
    for (size_t k = 0; k < annotation->column_count && at < hi; k++) {
      const PColumn * column = &annotation->columns[k];
      size_t end = at;
      while (end < hi && (p->units[end].cp_start < column->cp_end || k + 1 == annotation->column_count)) end++;
      if (end == at) continue;
      if (unit >= at && unit < end) {
        mine = count;
        mine_lo = at;
        mine_hi = end;
        align = column->align;
      }
      count++;
      at = end;
    }
    extra = (GFNT_F26Dot6)(extra / (GFNT_F26Dot6)count + ((GFNT_F26Dot6)mine < extra % (GFNT_F26Dot6)count ? 1 : 0));
    lo = mine_lo;
    hi = mine_hi;
    if (extra <= 0) return;
  }
  const bool first = unit == lo, last = unit + 1 == hi;
  /* css-ruby-1 ruby-align: space-between and space-around spread the room at the base's justification opportunities
   * (its text-justify), space-around with one more split between its ends; with none they center it. Keep the
   * divisors wide: an annotation can cover more units than fit in GFNT_F26Dot6. */
  uint64_t opportunities = 0, before = 0;
  if (align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN || align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND) {
    for (size_t j = lo; j + 1 < hi; j++) {
      if (glayinline_lay_in_mark(p, j) || glayinline_lay_in_mark(p, j + 1)
          || !glayinline_lay_ruby_opportunity(p, j, hi, glayinline_lay_cp_rules(p, p->units[j].cp_start)->justify)) continue;
      if (j < unit) before++;
      opportunities++;
    }
  }
  if (align == GLAYINLINE_ANNOTATION_ALIGN_START) {
    if (last) *trail = extra;
  }
  else if (opportunities && align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN) {
    if (!last && !glayinline_lay_in_mark(p, unit + 1)
        && glayinline_lay_ruby_opportunity(p, unit, hi, glayinline_lay_cp_rules(p, p->units[unit].cp_start)->justify)) {
      *trail = (GFNT_F26Dot6)((uint64_t)extra / opportunities + (before < (uint64_t)extra % opportunities ? 1 : 0));
    }
  }
  else if (opportunities && align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND) {
    /* One more opportunity than there are, half of it before the first unit and half after the last. */
    const uint64_t slots = opportunities + 1;
    const GFNT_F26Dot6 end_share = (GFNT_F26Dot6)((uint64_t)extra / slots + ((uint64_t)extra % slots ? 1 : 0));
    if (first) *lead = end_share / 2;
    if (last) *trail = end_share - end_share / 2;
    if (!last && !glayinline_lay_in_mark(p, unit + 1)
        && glayinline_lay_ruby_opportunity(p, unit, hi, glayinline_lay_cp_rules(p, p->units[unit].cp_start)->justify)) {
      *trail += (GFNT_F26Dot6)((uint64_t)extra / slots + (before + 1 < (uint64_t)extra % slots ? 1 : 0));
    }
  }
  else {
    /* Centered as a whole; so is space-between or space-around with no opportunity to put space at. */
    if (first) *lead = extra / 2;
    if (last) *trail = extra - extra / 2;
  }
}

const PAnnotation * glayinline_lay_ruby_head(const LI_Paragraph * p, const PAnnotation * annotation) {
  return annotation->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY ? &p->annotations[annotation->base_head] : annotation;
}

/** Whether a ruby on base unit @p base may hang over unit @p neighbor without meeting what is in it. */
static bool ruby_may_hang_over(const LI_Paragraph * p, const PAnnotation * head, size_t base, size_t neighbor) {
  const Unit * unit = &p->units[neighbor];
  const PRun * run = &p->runs[unit->run];

  if (unit->space || unit->tab || unit->hard || unit->object || unit->base_width <= 0) return false;
  /* Next to each other on the page only at one embedding level. */
  if (run->level != p->runs[p->units[base].run].level) return false;
  if (glayinline_lay_run_anchored(p, run)) return false;
  for (size_t u = head->unit_start; u < head->unit_end; u++) {
    if (glayinline_lay_run_anchored(p, &p->runs[p->units[u].run])) return false;
  }
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, neighbor, neighbor, &i)) != 0;) {
    const PAnnotation * a = &p->annotations[i];
    if (a->unit_start <= neighbor && neighbor < a->unit_end) return false;
  }
  /* The ruby stands against the base's content area: a neighbor that reaches further would be written over. */
  for (size_t i = head->base_head; i != SIZE_MAX; i = p->annotations[i].base_next) {
    const PAnnotation * a = &p->annotations[i];
    double of_base, of_neighbor;
    const bool over = glayinline_lay_annotation_over(p, a);
    if (!glayinline_lay_base_edge(p, a, head->unit_start, head->unit_end, over, head->unit_start, head->unit_end,
            0, 0, &of_base)
        || !glayinline_lay_content_edge(p, neighbor, neighbor + 1, over, neighbor, neighbor + 1, 0, 0,
            &of_neighbor)
        || glayinline_lay_unit(of_neighbor - of_base) > 0) return false;
  }
  return true;
}

void glayinline_lay_ruby_overhang(const LI_Paragraph * p, const PAnnotation * head, size_t line_start,
    size_t line_end, const GFNT_F26Dot6 * reclaim, GFNT_F26Dot6 * before, GFNT_F26Dot6 * after) {
  int64_t base_width = 0, widest_fixed = 0, widest = 0;
  GFNT_F26Dot6 cap = 0;

  *before = *after = 0;
  if (head->descriptor.kind != GLAYINLINE_ANNOTATION_RUBY || !head->break_extra
      || head->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER
      || head->unit_end <= head->unit_start || glayinline_lay_ruby_divided(p, head, line_start, line_end)) return;
  if (glayinline_lay_ruby_over_spaces(p, head)) {
    if (!reclaim) return;
    const GFNT_F26Dot6 * over = reclaim + 2 * (p->glyph_count + 1) + 2 * (size_t)(head - p->annotations);
    if (head->unit_start > line_start && head->unit_start < line_end) *before = over[0];
    if (head->unit_end < line_end && head->unit_end > line_start) *after = over[1];
    return;
  }
  int64_t base_part = 0;
  for (size_t u = head->unit_start; u < head->unit_end; u++) {
    base_width += p->units[u].base_width;
    base_part += p->units[u].part;
  }
  base_width += glayinline_lay_part_steps(base_part);
  base_width += head->base_edges;
  /* Nothing stands under the annotation, so there is no base for it to overhang from: it sits between its
   * neighbors, and what it needs is room, not a claim on theirs (css-ruby-1 5.1). */
  if (base_width <= 0) return;
  for (size_t i = head->base_head; i != SIZE_MAX; i = p->annotations[i].base_next) {
    const PAnnotation * a = &p->annotations[i];
    if (a->descriptor.overhang != GLAYINLINE_RUBY_OVERHANG_AUTO) {
      if (a->advance > widest_fixed) widest_fixed = a->advance;
    }
    else if (a->advance > widest && a->shaped->run_count) {
      widest = a->advance;
      cap = a->shaped->runs[0].size / 2;   /* JIS X 4051: half a character of the annotation */
    }
  }
  /* An annotation that may not hang keeps its width within the base's room. */
  if (widest_fixed > base_width) {
    const int64_t spare = (base_width + head->break_extra - widest_fixed) / 2;
    if (spare < cap) cap = spare > 0 ? (GFNT_F26Dot6)spare : 0;
  }
  for (int side = 0; side < 2; side++) {
    const size_t edge = side ? head->unit_end - 1 : head->unit_start;
    GFNT_F26Dot6 lead, trail, amount;

    if (side ? head->unit_end >= line_end || edge < line_start
             : edge <= line_start || edge >= line_end) continue;
    const size_t neighbor = side ? edge + 1 : edge - 1;
    if (!ruby_may_hang_over(p, head, edge, neighbor)) continue;
    glayinline_lay_ruby_unit_space(p, head, edge, head->break_extra, &lead, &trail);
    amount = side ? trail : lead;
    if (amount > cap) amount = cap;
    /* Half the neighbor at most, so that ruby on both sides of it cannot meet. */
    if (amount > p->units[neighbor].base_width / 2) amount = p->units[neighbor].base_width / 2;
    *(side ? after : before) = amount;
  }
}

bool glayinline_lay_ruby_giveback(const LI_Paragraph * p, size_t line_start, size_t unit, LI_RubyReach * at,
    LI_RubyGive * give) {
  size_t i = 0;
  if (unit <= line_start) return false;
  while (!at->phase && (at->cursor = glayinline_lay_next_annotation(p, at->cursor, unit, unit, &i)) != 0) {
    const PAnnotation * head = &p->annotations[i];
    GFNT_F26Dot6 before, after;
    const bool ends = head->unit_end == unit, begins = head->unit_start == unit;

    if (!head->break_extra || (!ends && !begins) || glayinline_lay_ruby_head(p, head) != head) continue;
    if (glayinline_lay_ruby_divided(p, head, line_start, at->line_end)) continue;
    /* (As if the line went on to the base's end: where it ends inside it is not known here, or was just asked.) */
    glayinline_lay_ruby_overhang(p, head, line_start, head->unit_end > unit + 1 ? head->unit_end : unit + 1, NULL, &before, &after);
    if (!(ends ? after : before)) continue;
    *give = (LI_RubyGive){i, ends ? unit - 1 : unit, ends ? after : before, ends};
    return true;
  }
  if (!p->ruby_over_spaces) return false;
  if (!at->phase) {
    at->phase = 1;
    at->cursor = 0;
    at->sum = 0;
  }
  return glayinline_lay_ruby_give_spaces(p, unit, at, give);
}
