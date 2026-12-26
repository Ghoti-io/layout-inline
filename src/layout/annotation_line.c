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
 * Annotation tracks on a laid-out line: fragments, ruby, emphasis marks.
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

/* ------------------------------------------------------------------ layout */

void glayinline_lay_free_line_annotation_tree(const GLAYINLINE_Allocator * allocator,
    LI_LineAnnotation * annotations, size_t count) {
  if (!annotations) return;
  for (size_t ai = 0; ai < count; ai++) {
    LI_LineRun * runs = (LI_LineRun *)annotations[ai].runs;
    for (size_t ri = 0; ri < annotations[ai].run_count; ri++) {
      allocator->free_fn(allocator->ctx, (void *)runs[ri].glyphs);
    }
    allocator->free_fn(allocator->ctx, runs);
    allocator->free_fn(allocator->ctx, (void *)annotations[ai].parts);
    allocator->free_fn(allocator->ctx, (void *)annotations[ai].boxes);
    glayinline_lay_free_line_annotation_tree(allocator,
        (LI_LineAnnotation *)annotations[ai].children, annotations[ai].child_count);
  }
  allocator->free_fn(allocator->ctx, annotations);
}

static void free_annotation_runs(const GLAYINLINE_Allocator * allocator, LI_LineRun * runs,
    size_t count) {
  if (!runs) return;
  for (size_t i = 0; i < count; i++) {
    allocator->free_fn(allocator->ctx, (void *)runs[i].glyphs);
  }
  allocator->free_fn(allocator->ctx, runs);
}

static void free_annotation_tree(const GLAYINLINE_Allocator * allocator,
    LI_LineAnnotation * annotation) {
  free_annotation_runs(allocator, (LI_LineRun *)annotation->runs, annotation->run_count);
  glayinline_lay_free_line_annotation_tree(allocator, (LI_LineAnnotation *)annotation->children,
      annotation->child_count);
  allocator->free_fn(allocator->ctx, (void *)annotation->parts);
  allocator->free_fn(allocator->ctx, (void *)annotation->boxes);
  annotation->runs = NULL;
  annotation->children = NULL;
  annotation->parts = NULL;
  annotation->boxes = NULL;
}

/**
 * Copy @p count box pieces into @p out, moved @p along the line and @p across it: a piece's position is along it and
 * its baseline across.
 */
static GLAYINLINE_Result copy_pieces(const GLAYINLINE_Allocator * allocator, const LI_BoxPiece * in, size_t count,
    int64_t along, int64_t across, LI_LineAnnotation * out) {
  out->boxes = NULL;
  out->box_count = 0;
  if (!count) return GLAYINLINE_OK;
  LI_BoxPiece * pieces = allocator->calloc_fn(allocator->ctx, count, sizeof *pieces);
  if (!pieces) return GLAYINLINE_ERR_OOM;
  for (size_t k = 0; k < count; k++) {
    const int64_t pos = (int64_t)in[k].pos + along, baseline = (int64_t)in[k].baseline + across;
    if (pos < INT32_MIN || pos > INT32_MAX || baseline < INT32_MIN || baseline > INT32_MAX) {
      allocator->free_fn(allocator->ctx, pieces);
      return GLAYINLINE_ERR_LIMIT;
    }
    pieces[k] = in[k];
    pieces[k].pos = (GFNT_F26Dot6)pos;
    pieces[k].baseline = (GFNT_F26Dot6)baseline;
  }
  out->boxes = pieces;
  out->box_count = count;
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result clone_annotation_tree(const GLAYINLINE_Allocator * allocator,
    const LI_LineAnnotation * source, GFNT_F26Dot6 dx, GFNT_F26Dot6 dy,
    bool vertical, LI_LineAnnotation * out) {
  *out = *source;
  out->runs = NULL;
  out->children = NULL;
  out->parts = NULL;
  out->box.x += dx;
  out->box.y += dy;
  {
    const GLAYINLINE_Result r = copy_pieces(allocator, source->boxes, source->box_count,
        vertical ? dy : dx, vertical ? dx : dy, out);
    if (r != GLAYINLINE_OK) {
      out->run_count = 0;
      out->child_count = 0;
      return r;
    }
  }
  if (source->part_count) {
    LI_AnnotationPart * parts = allocator->calloc_fn(allocator->ctx, source->part_count, sizeof *parts);
    if (!parts) {
      out->run_count = 0;
      out->child_count = 0;
      free_annotation_tree(allocator, out);
      return GLAYINLINE_ERR_OOM;
    }
    for (size_t k = 0; k < source->part_count; k++) {
      parts[k] = source->parts[k];
      parts[k].box.x += dx;
      parts[k].box.y += dy;
    }
    out->parts = parts;
  }
  LI_LineRun * runs = allocator->calloc_fn(allocator->ctx,
      source->run_count ? source->run_count : 1, sizeof *runs);
  if (!runs) {
    out->run_count = 0;
    out->child_count = 0;
    free_annotation_tree(allocator, out);
    return GLAYINLINE_ERR_OOM;
  }
  out->runs = runs;
  for (size_t ri = 0; ri < source->run_count; ri++) {
    const LI_LineRun * in = &source->runs[ri];
    runs[ri] = *in;
    LI_PlacedGlyph * glyphs = allocator->calloc_fn(allocator->ctx,
        in->glyph_count ? in->glyph_count : 1, sizeof *glyphs);
    if (!glyphs) {
      out->run_count = ri;
      free_annotation_tree(allocator, out);
      return GLAYINLINE_ERR_OOM;
    }
    runs[ri].glyphs = glyphs;
    for (size_t gi = 0; gi < in->glyph_count; gi++) {
      glyphs[gi] = in->glyphs[gi];
      glyphs[gi].pen_x += dx;
      glyphs[gi].x += dx;
      glyphs[gi].pen_y += dy;
      glyphs[gi].y += dy;
    }
    runs[ri].pos += vertical ? dy : dx;
  }
  out->along += vertical ? dy : dx;
  if (source->child_count) {
    LI_LineAnnotation * children = allocator->calloc_fn(allocator->ctx,
        source->child_count, sizeof *children);
    if (!children) {
      free_annotation_tree(allocator, out);
      return GLAYINLINE_ERR_OOM;
    }
    out->children = children;
    out->child_count = 0;
    for (size_t ci = 0; ci < source->child_count; ci++) {
      GLAYINLINE_Result r = clone_annotation_tree(allocator, &source->children[ci], dx, dy,
          vertical, &children[ci]);
      if (r != GLAYINLINE_OK) {
        free_annotation_tree(allocator, out);
        return r;
      }
      out->child_count++;
    }
  }
  return GLAYINLINE_OK;
}

/** A glyph of a line: its cluster, and where it runs along the line. */
typedef struct {
  size_t cluster;
  GFNT_F26Dot6 lo, hi;
} BaseGlyph;

/** A box piece of a line in an annotation's base: the bytes of the nearest base box at or around it. */
typedef struct {
  size_t start, end;
  const LI_BoxPiece * piece;
} BasePiece;

/** What the bases on one line are made of, in the order of the text: a base is a stretch of it. */
typedef struct {
  BaseGlyph * glyphs;
  BasePiece * pieces;
  size_t glyph_count, piece_count;
} LineBases;

static int glyph_order(const void * x, const void * y) {
  const BaseGlyph * a = x, * b = y;
  return a->cluster < b->cluster ? -1 : a->cluster > b->cluster;
}

static int piece_order(const void * x, const void * y) {
  const BasePiece * a = x, * b = y;
  return a->start < b->start ? -1 : a->start > b->start;
}

static void line_bases_free(const GLAYINLINE_Allocator * allocator, LineBases * bases) {
  allocator->free_fn(allocator->ctx, bases->glyphs);
  allocator->free_fn(allocator->ctx, bases->pieces);
}

/**
 * The bases' glyphs and box pieces on @p line. A block ellipsis mark the caller put inside a base is not the base, and
 * on the mark's line nothing of the base after it is kept (what hangs or ends the line there is not text it shows).
 */
static GLAYINLINE_Result line_bases_init(const LI_Paragraph * p, const LI_Line * line, bool vertical, LineBases * out) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  size_t mark_lo = 0, mark_hi = 0, count = 0;
  memset(out, 0, sizeof *out);
  if (p->ell_box_hi) {
    mark_lo = p->cp_byte[p->units[p->ell_box_lo].cp_start];
    mark_hi = line->start <= mark_lo && mark_lo < line->end ? SIZE_MAX : p->cp_byte[p->units[p->ell_box_hi - 1].cp_end];
  }
  for (size_t ri = 0; ri < line->run_count; ri++) count += line->runs[ri].glyph_count;
  out->glyphs = allocator->calloc_fn(allocator->ctx, count ? count : 1, sizeof *out->glyphs);
  out->pieces = allocator->calloc_fn(allocator->ctx, line->box_count ? line->box_count : 1, sizeof *out->pieces);
  if (!out->glyphs || !out->pieces) {
    line_bases_free(allocator, out);
    return GLAYINLINE_ERR_OOM;
  }
  for (size_t ri = 0; ri < line->run_count; ri++) {
    const LI_LineRun * run = &line->runs[ri];
    for (size_t gi = 0; gi < run->glyph_count; gi++) {
      const LI_PlacedGlyph * glyph = &run->glyphs[gi];
      if (glyph->cluster >= mark_lo && glyph->cluster < mark_hi) continue;
      /* A line read upward has its pen at a glyph's far end. */
      const GFNT_F26Dot6 start = !vertical ? glyph->pen_x
          : p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR ? glyph->pen_y - glyph->advance : glyph->pen_y;
      out->glyphs[out->glyph_count++] = (BaseGlyph){glyph->cluster, start, start + glyph->advance};
    }
  }
  for (size_t k = 0; k < line->box_count; k++) {
    const LI_BoxPiece * piece = &line->boxes[k];
    size_t start, end;
    if (!glayinline_lay_box_base(p, piece->box + 1, &start, &end)) continue;
    out->pieces[out->piece_count++] = (BasePiece){start, end, piece};
  }
  if (out->glyph_count > 1) qsort(out->glyphs, out->glyph_count, sizeof *out->glyphs, glyph_order);
  if (out->piece_count > 1) qsort(out->pieces, out->piece_count, sizeof *out->pieces, piece_order);
  return GLAYINLINE_OK;
}

/** Where the base's glyphs and boxes on a line run. */
static bool line_base_extent(const LI_Paragraph * p, const LineBases * bases, size_t base_start, size_t base_end,
    size_t base_box, GFNT_F26Dot6 hang_lo, GFNT_F26Dot6 hang_hi, GFNT_F26Dot6 * lo, GFNT_F26Dot6 * hi) {
  bool found = false;
  size_t at = 0;
  for (size_t to = bases->glyph_count; at < to;) {
    const size_t mid = at + (to - at) / 2;
    if (bases->glyphs[mid].cluster < base_start) at = mid + 1;
    else to = mid;
  }
  for (; at < bases->glyph_count && bases->glyphs[at].cluster < base_end; at++) {
    const BaseGlyph * glyph = &bases->glyphs[at];
    if (!found || glyph->lo < *lo) *lo = glyph->lo;
    if (!found || glyph->hi > *hi) *hi = glyph->hi;
    found = true;
  }
  /* What the ruby hangs over its neighbors, which the base's content gave back, is part of the column. */
  if (found) {
    *lo -= hang_lo;
    *hi += hang_hi;
  }
  /* So are the margins, borders and paddings of the base boxes, whose pieces already reach out over what hangs. */
  at = 0;
  for (size_t to = bases->piece_count; at < to;) {
    const size_t mid = at + (to - at) / 2;
    if (bases->pieces[mid].start < base_start) at = mid + 1;
    else to = mid;
  }
  for (; at < bases->piece_count && bases->pieces[at].start <= base_end; at++) {
    const LI_BoxPiece * piece = bases->pieces[at].piece;
    if (bases->pieces[at].end > base_end || glayinline_lay_box_outside_base(p, piece->box + 1, base_box)) continue;
    if (!found || piece->pos < *lo) *lo = piece->pos;
    if (!found || piece->pos + piece->size > *hi) *hi = piece->pos + piece->size;
    found = true;
  }
  return found;
}

static bool ruby_fragment_text_range(const PAnnotation * source, size_t cp_start,
    size_t cp_end, size_t * byte_start, size_t * byte_end) {
  const size_t first = glayinline_lay_annotation_split(source, cp_start);
  const size_t last = glayinline_lay_annotation_split(source, cp_end);
  if (first >= last) return false;
  *byte_start = source->shaped->cp_byte[first];
  *byte_end = source->shaped->cp_byte[last];
  return *byte_end > *byte_start;
}

static void free_annotation_slice(const GLAYINLINE_Allocator * allocator,
    LI_Annotation * annotations, size_t count) {
  if (!annotations) return;
  for (size_t i = 0; i < count; i++) {
    free_annotation_slice(allocator, (LI_Annotation *)annotations[i].children,
        annotations[i].child_count);
    glayinline_lay_annotation_content_release(allocator, &annotations[i]);
  }
  allocator->free_fn(allocator->ctx, annotations);
}

/** Copy nested annotations that overlap a byte slice of the paragraph that owns them. */
static GLAYINLINE_Result copy_annotation_slice(const LI_Paragraph * paragraph,
    size_t byte_start, size_t byte_end, LI_Annotation ** out, size_t * out_count) {
  const GLAYINLINE_Allocator * allocator = paragraph->allocator;
  size_t count = 0, written = 0;
  LI_Annotation * annotations;
  *out = NULL;
  *out_count = 0;
  for (size_t i = 0; i < paragraph->annotation_count; i++) {
    const LI_Annotation * descriptor = &paragraph->annotations[i].descriptor;
    if (descriptor->base_start < byte_end && descriptor->base_end > byte_start) {
      count += paragraph->annotations[i].part_count ? paragraph->annotations[i].part_count : 1;
    }
  }
  if (!count) return GLAYINLINE_OK;
  annotations = allocator->calloc_fn(allocator->ctx, count, sizeof *annotations);
  if (!annotations) return GLAYINLINE_ERR_OOM;
  for (size_t i = 0; i < paragraph->annotation_count; i++) {
    const PAnnotation * source = &paragraph->annotations[i];
    const LI_Annotation * descriptor = &source->descriptor;
    size_t start = descriptor->base_start > byte_start ? descriptor->base_start : byte_start;
    size_t end = descriptor->base_end < byte_end ? descriptor->base_end : byte_end;
    size_t cp_start, cp_end, text_start = 0, text_end = source->descriptor.text_length;
    LI_Annotation * copy;
    if (start >= end) continue;
    if (!glayinline_lay_annotation_byte_cp(paragraph, start, &cp_start)
        || !glayinline_lay_annotation_byte_cp(paragraph, end, &cp_end)) {
      free_annotation_slice(allocator, annotations, written);
      return GLAYINLINE_ERR_INVALID;
    }
    copy = &annotations[written];
    *copy = *descriptor;
    copy->base_start = start - byte_start;
    copy->base_end = end - byte_start;
    copy->column_origin = descriptor->column_origin - (ptrdiff_t)(start - descriptor->base_start);
    copy->text_origin = descriptor->text_origin;
    copy->merge = false;
    copy->merge_auto = false;
    /* Its own spans keep the container's style apart from its text's; otherwise what its text was shaped in. */
    if (!descriptor->span_count) copy->style = source->shaped->styles[0];
    copy->children = NULL;
    copy->child_count = 0;
    copy->spans = NULL;   // the copy's own, cut to its text below, are freed with it
    copy->span_count = 0;
    copy->boxes = NULL;
    copy->box_count = 0;
    copy->box_from = NULL;
    copy->box_cut = NULL;
    if (copy->kind == GLAYINLINE_ANNOTATION_RUBY) {
      const bool full_base = cp_start == source->cp_start && cp_end == source->cp_end;
      if (!full_base && !ruby_fragment_text_range(source, cp_start, cp_end,
              &text_start, &text_end)) continue;
      copy->text = source->text + text_start;
      copy->text_length = text_end - text_start;
      copy->text_origin += text_start;
      if (descriptor->span_count || descriptor->box_count) {
        LI_AnnotationContent content;
        GLAYINLINE_Result r = glayinline_lay_annotation_content(allocator, descriptor, &copy->style, text_start,
            text_end, &content);
        if (r != GLAYINLINE_OK) {
          glayinline_lay_annotation_content_free(allocator, &content);
          free_annotation_slice(allocator, annotations, written);
          return r;
        }
        if (descriptor->span_count) {
          copy->spans = content.spans;
          copy->span_count = content.span_count;
        }
        copy->boxes = content.boxes;
        copy->box_count = content.box_count;
        copy->box_from = content.from;
        copy->box_cut = content.cut;
        if (!content.box_count) {
          allocator->free_fn(allocator->ctx, content.boxes);
          allocator->free_fn(allocator->ctx, content.from);
          allocator->free_fn(allocator->ctx, content.cut);
          copy->boxes = NULL;
          copy->box_from = NULL;
          copy->box_cut = NULL;
        }
      }
      if (source->part_count) {
        /* Merged siblings: each again, over what of its base and text is in the slice, to be merged again there and
         * keep its part. A sibling with none of the text left is an empty annotation over its base. */
        size_t parts = 0;
        glayinline_lay_annotation_content_release(allocator, copy);   // each sibling gets its own below
        for (size_t k = 0; k < source->part_count; k++) {
          const PMergePart * part = &source->parts[k];
          const size_t b0 = part->base_start > start ? part->base_start : start;
          const size_t b1 = part->base_end < end ? part->base_end : end;
          if (b0 >= b1) continue;
          const size_t t0 = part->text_start > text_start ? part->text_start : text_start;
          const size_t t1 = part->text_end < text_end ? part->text_end : text_end;
          LI_Annotation * sibling = &annotations[written + parts];
          *sibling = *copy;
          sibling->index = part->index;
          sibling->base_box = part->base_box;   // its own, renumbered by the caller's cut with the rest
          sibling->base_start = b0 - byte_start;
          sibling->base_end = b1 - byte_start;
          sibling->text = source->text + (t0 < t1 ? t0 : text_start);
          sibling->text_length = t0 < t1 ? t1 - t0 : 0;
          parts++;
          if (descriptor->span_count || descriptor->box_count) {
            /* Its spans and boxes, cut to what of its text is here, its boxes named among its own. */
            const size_t c0 = t0 < t1 ? t0 : (text_start > part->text_start ? text_start : part->text_start);
            LI_AnnotationContent content;
            GLAYINLINE_Result r = glayinline_lay_annotation_content(allocator, descriptor, &copy->style, c0,
                t0 < t1 ? t1 : c0, &content);
            if (r != GLAYINLINE_OK) {
              glayinline_lay_annotation_content_free(allocator, &content);
              free_annotation_slice(allocator, annotations, written + parts - 1);
              return r;
            }
            /* Only its own: a box of a sibling before or after that is empty here is not its. */
            /* A sibling's boxes are together in the merged order, so its kept ones are too: [lo, lo + kept), and their
             * parents, which are its own, move down by lo. */
            size_t kept = 0, lo = 0;
            for (size_t q = 0; q < content.box_count; q++) {
              const size_t whole = content.from[q];
              if (whole < part->box_first || whole >= part->box_first + part->box_count) continue;
              if (!kept) lo = q;
              content.boxes[kept] = content.boxes[q];
              if (content.boxes[kept].parent) content.boxes[kept].parent -= lo;
              content.cut[kept] = content.cut[q];
              content.from[kept] = source->part_box ? source->part_box[whole] : whole - part->box_first;
              kept++;
            }
            content.box_count = kept;
            sibling->spans = content.spans;
            sibling->span_count = content.span_count;
            sibling->boxes = kept ? content.boxes : NULL;
            sibling->box_count = kept;
            sibling->box_from = kept ? content.from : NULL;
            sibling->box_cut = kept ? content.cut : NULL;
            if (!kept) {
              allocator->free_fn(allocator->ctx, content.boxes);
              allocator->free_fn(allocator->ctx, content.from);
              allocator->free_fn(allocator->ctx, content.cut);
            }
            if (content.spans == &content.one) {
              sibling->spans = NULL;
              sibling->span_count = 0;
            }
          }
        }
        for (size_t k = 0; k < parts; k++) annotations[written + k].merge = parts > 1;
        written += parts;
        continue;
      }
      LI_Annotation * children = NULL;
      size_t child_count = 0;
      GLAYINLINE_Result r = copy_annotation_slice(source->shaped, text_start, text_end,
          &children, &child_count);
      if (r != GLAYINLINE_OK) {
        free_annotation_slice(allocator, annotations, written);
        free_annotation_slice(allocator, children, child_count);
        return r;
      }
      glayinline_lay_annotation_cut_base_boxes(descriptor, text_start, text_end, children, child_count);
      copy->children = children;
      copy->child_count = child_count;
    }
    else {
      copy->text = source->text;
      copy->text_length = source->descriptor.text_length;
    }
    written++;
  }
  *out = annotations;
  *out_count = written;
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result ruby_fragment_cross_extent(const LI_Paragraph * parent,
    const PAnnotation * annotation, size_t cp_start, size_t cp_end,
    double * extent, bool * present, GLAYINLINE_Error * error) {
  size_t byte_start, byte_end;
  LI_ParagraphOptions options = parent->options;
  LI_Annotation * children = NULL;
  size_t child_count = 0;
  LI_Paragraph * fragment = NULL;
  LI_Layout layout = {0};
  GLAYINLINE_Error child_error;
  GLAYINLINE_Result r;
  *extent = 0;
  *present = false;
  if (!ruby_fragment_text_range(annotation, cp_start, cp_end, &byte_start, &byte_end))
    return GLAYINLINE_OK;
  *present = true;
  if (cp_start == annotation->cp_start && cp_end == annotation->cp_end) {
    *extent = annotation->ascent + annotation->descent;
    return GLAYINLINE_OK;
  }
  LI_AnnotationContent content;
  r = glayinline_lay_annotation_content(parent->allocator, &annotation->descriptor, &annotation->shaped->styles[0],
      byte_start, byte_end, &content);
  if (r != GLAYINLINE_OK) {
    glayinline_lay_annotation_content_free(parent->allocator, &content);
    return r;
  }
  options.direction = annotation->direction;
  options.align = GLAYINLINE_ALIGN_START;
  options.max_lines = 0;
  options.line_height_step = 0;   /* a step is of the lines that hold the marks */
  options.ellipsis = NULL;
  options.annotation_text = true;
  options.block_ellipsis_box = 0;   // the base text's mark, not the annotation's
  options.block_ellipsis_line_start = 0;
  options.clamp_end = 0;   // the base text's clamp
  glayinline_lay_annotation_white_space(&annotation->descriptor, &options);
  glayinline_lay_annotation_spread(&annotation->descriptor, &options);
  LI_TextStyle strut_style;
  glayinline_lay_annotation_strut(&annotation->descriptor, &options, &strut_style);
  glayinline_lay_annotation_writing_mode(&annotation->descriptor, &options);
  options.text_indent = 0;
  options.hanging_indent = false;
  r = copy_annotation_slice(annotation->shaped, byte_start, byte_end, &children, &child_count);
  if (r != GLAYINLINE_OK) {
    glayinline_lay_annotation_content_free(parent->allocator, &content);
    return r;
  }
  glayinline_lay_annotation_cut_base_boxes(&annotation->descriptor, byte_start, byte_end, children, child_count);
  options.annotations = children;
  options.annotation_count = child_count;
  options.boxes = content.boxes;
  options.box_count = content.box_count;
  r = glayinline_engine_paragraph_create(annotation->text + byte_start, byte_end - byte_start, content.spans,
      content.span_count, &options, parent->allocator, &fragment, &child_error);
  free_annotation_slice(parent->allocator, children, child_count);
  glayinline_lay_annotation_content_free(parent->allocator, &content);
  if (r != GLAYINLINE_OK) return glayinline_lay_error_nested(error, r, &child_error, cp_start, "could not shape a same-side ruby fragment");
  r = glayinline_engine_paragraph_layout(fragment, LI_LAYOUT_UNBOUNDED, 0, &layout, error);
  if (r == GLAYINLINE_OK && layout.line_count)
    *extent = glayinline_lay_line_over(&layout.lines[0]) + glayinline_lay_line_under(&layout.lines[0]);
  glayinline_engine_layout_free(&layout);
  glayinline_engine_paragraph_free(fragment);
  return r;
}

/** The cross-axis room the same-side ruby tracks on one base take, and the part before this one. */
static GLAYINLINE_Result annotation_same_side_extent(const LI_Paragraph * p, const PAnnotation * source,
    size_t index, size_t base_cp_start, size_t base_cp_end, size_t line_lo, size_t line_hi, double * before,
    GLAYINLINE_Error * error) {
  double same_side_total = 0, same_side_before = 0;
  GLAYINLINE_Result r;

  if (source->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY
      && source->descriptor.position != GLAYINLINE_ANNOTATION_INTER_CHARACTER) {
    for (size_t ai = source->base_head; ai != SIZE_MAX; ai = p->annotations[ai].base_next) {
      const PAnnotation * other = &p->annotations[ai];
      if (other->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER) continue;
      double extent = 0;
      bool fragment_present = false;
      r = ruby_fragment_cross_extent(p, other, base_cp_start, base_cp_end,
          &extent, &fragment_present, error);
      if (r != GLAYINLINE_OK) {
        return r;
      }
      if (!fragment_present) continue;
      if (other->track_ruby) {
        const double track = glayinline_lay_annotation_thickness(p, ai, line_lo, line_hi);
        if (track > extent) extent = track;
      }
      if (other->descriptor.position != source->descriptor.position) continue;
      if (extent < 0) extent = 0;   // a line whose own shifts leave it no height
      if (!glayinline_lay_held(same_side_total + extent)) {
        return GLAYINLINE_ERR_LIMIT;
      }
      same_side_total += extent;
      if (ai < index) same_side_before += extent;
    }
  }
  *before = same_side_before;
  return GLAYINLINE_OK;
}

/** The shifts that put the annotation's line where its base is: along the line and across it. */
static GLAYINLINE_Result annotation_shifts(const LI_Paragraph * p, const PAnnotation * source,
    const LI_Line * base_line, const LI_Line * source_line, bool vertical, GFNT_F26Dot6 lo,
    double outward, double ascent, double descent, GFNT_F26Dot6 * out_along, double * out_across) {
  GFNT_F26Dot6 shift_along;

  if (vertical) {
    const int64_t along = (int64_t)lo - source_line->offset;
    if (along < INT32_MIN || along > INT32_MAX) {
      return GLAYINLINE_ERR_LIMIT;
    }
    shift_along = (GFNT_F26Dot6)along;
  }
  else {
    const int64_t along = (int64_t)lo - source_line->offset;
    if (along < INT32_MIN || along > INT32_MAX) {
      return GLAYINLINE_ERR_LIMIT;
    }
    shift_along = (GFNT_F26Dot6)along;
  }
  {
    /* The annotation's own line, in its level's track (@p ascent, @p descent): the track's baseline is its own. */
    const bool over = glayinline_lay_annotation_over(p, source);
    const double baseline = (double)base_line->baseline;
    double value;
    if (vertical) {
      value = over ? baseline + outward : baseline - outward - (ascent + descent);
    }
    else {
      value = over ? baseline - outward - descent : baseline + outward + ascent;
    }
    if (!glayinline_lay_held(value)) {
      return GLAYINLINE_ERR_LIMIT;
    }
    *out_across = value;
  }
  *out_along = shift_along;
  return GLAYINLINE_OK;
}

/** Copy the shaped annotation's runs and nested tracks into @p out, moved by the shifts. */
static GLAYINLINE_Result annotation_emit(const GLAYINLINE_Allocator * allocator, const PAnnotation * source,
    size_t base_start, size_t base_end, const LI_Line * source_line, bool vertical,
    GFNT_F26Dot6 shift_along, GFNT_F26Dot6 dx, GFNT_F26Dot6 dy,
    LI_LineAnnotation * out) {
  out->base_start = base_start;
  out->base_end = base_end;
  out->kind = source->descriptor.kind;
  out->position = source->descriptor.position;
  out->annotation_index = source->descriptor.index;
  out->vertical = vertical;
  out->rtl = source_line->rtl;
  out->along = source_line->offset + shift_along;
  out->extent = source_line->extent;
  out->run_count = source_line->run_count;
  LI_LineRun * runs = allocator->calloc_fn(allocator->ctx,
      out->run_count ? out->run_count : 1, sizeof *runs);
  if (!runs) {
    return GLAYINLINE_ERR_OOM;
  }
  out->runs = runs;
  for (size_t ri = 0; ri < out->run_count; ri++) {
    const LI_LineRun * in = &source_line->runs[ri];
    runs[ri] = *in;
    LI_PlacedGlyph * glyphs = allocator->calloc_fn(allocator->ctx,
        in->glyph_count ? in->glyph_count : 1, sizeof *glyphs);
    if (!glyphs) {
      free_annotation_runs(allocator, runs, ri);
      out->runs = NULL;
      out->run_count = 0;
      return GLAYINLINE_ERR_OOM;
    }
    runs[ri].glyphs = glyphs;
    for (size_t gi = 0; gi < in->glyph_count; gi++) {
      glyphs[gi] = in->glyphs[gi];
      const int64_t pen_x = vertical ? (int64_t)glyphs[gi].pen_x + dx : (int64_t)glyphs[gi].pen_x + shift_along;
      /* Down by the same shift as the glyph, so a run its own vertical-align moved keeps its baseline. */
      const int64_t pen_y = (int64_t)glyphs[gi].pen_y + (vertical ? shift_along : dy);
      const int64_t glyph_x = vertical
          ? (int64_t)glyphs[gi].x + dx : (int64_t)glyphs[gi].x + shift_along;
      const int64_t glyph_y = vertical
          ? (int64_t)glyphs[gi].y + shift_along : (int64_t)glyphs[gi].y + dy;
      if (pen_x < INT32_MIN || pen_x > INT32_MAX || pen_y < INT32_MIN || pen_y > INT32_MAX
          || glyph_x < INT32_MIN || glyph_x > INT32_MAX
          || glyph_y < INT32_MIN || glyph_y > INT32_MAX) {
        free_annotation_runs(allocator, runs, ri + 1);
        out->runs = NULL;
        out->run_count = 0;
        return GLAYINLINE_ERR_LIMIT;
      }
      glyphs[gi].pen_x = (GFNT_F26Dot6)pen_x;
      glyphs[gi].pen_y = (GFNT_F26Dot6)pen_y;
      glyphs[gi].x = (GFNT_F26Dot6)glyph_x;
      glyphs[gi].y = (GFNT_F26Dot6)glyph_y;
    }
    {
      const int64_t pos = (int64_t)runs[ri].pos + shift_along;
      if (pos < INT32_MIN || pos > INT32_MAX) {
        free_annotation_runs(allocator, runs, ri + 1);
        out->runs = NULL;
        out->run_count = 0;
        return GLAYINLINE_ERR_LIMIT;
      }
      runs[ri].pos = (GFNT_F26Dot6)pos;
    }
  }
  {
    /* The pieces of its own boxes move as its glyphs do. */
    const GLAYINLINE_Result r = copy_pieces(allocator, source_line->boxes, source_line->box_count, shift_along,
        vertical ? dx : dy, out);
    if (r != GLAYINLINE_OK) {
      free_annotation_runs(allocator, runs, out->run_count);
      out->runs = NULL;
      out->run_count = 0;
      return r;
    }
  }
  out->child_count = source_line->annotation_count;
  if (out->child_count) {
    LI_LineAnnotation * children = allocator->calloc_fn(allocator->ctx,
        out->child_count, sizeof *children);
    if (!children) {
      free_annotation_runs(allocator, runs, out->run_count);
      out->runs = NULL;
      out->run_count = 0;
      allocator->free_fn(allocator->ctx, (void *)out->boxes);
      out->boxes = NULL;
      out->box_count = 0;
      return GLAYINLINE_ERR_OOM;
    }
    out->children = children;
    out->child_count = 0;
    for (size_t ci = 0; ci < source_line->annotation_count; ci++) {
      GLAYINLINE_Result child_result = clone_annotation_tree(allocator,
          &source_line->annotations[ci], dx, dy, vertical, &children[ci]);
      if (child_result != GLAYINLINE_OK) {
        free_annotation_runs(allocator, runs, out->run_count);
        out->runs = NULL;
        out->run_count = 0;
        glayinline_lay_free_line_annotation_tree(allocator, children, out->child_count);
        out->children = NULL;
        out->child_count = 0;
        allocator->free_fn(allocator->ctx, (void *)out->boxes);
        out->boxes = NULL;
        out->box_count = 0;
        return child_result;
      }
      out->child_count++;
    }
  }
  return GLAYINLINE_OK;
}

size_t glayinline_lay_inter_character_unit(const LI_Paragraph * p, const PAnnotation * a) {
  const bool rtl = (p->runs[p->units[a->unit_start].run].level & 1) != 0;
  return rtl ? a->unit_start : a->unit_end - 1;
}

/**
 * Place an inter-character annotation (css-ruby-1, "Inter-character Ruby Layout"): its column right of its base, after
 * the columns of the levels before it on that base, in the room the base left for them; its box from the top of the
 * base's content box (`ruby-align: start`) or centered on it, at least as tall; and its text at the box's top, or
 * centered in it. The shifts are those of a column's text.
 */
static GLAYINLINE_Result place_inter_character(const LI_Paragraph * p, const PAnnotation * source, size_t index,
    const LI_Line * base_line, const LineBases * bases, size_t base_start, size_t base_end, const LI_Line * column, GFNT_F26Dot6 * along,
    GFNT_F26Dot6 * across, GFNT_F26Dot6 * dx, GFNT_F26Dot6 * dy, LI_LineAnnotation * out) {
  GFNT_F26Dot6 lo = 0, hi = 0;
  int64_t before = 0, total = 0;
  double top, bottom;
  size_t line_lo = 0, line_hi;

  if (!line_base_extent(p, bases, base_start, base_end, source->descriptor.base_box, 0, 0, &lo, &hi)) hi = base_line->offset;
  for (size_t i = source->base_head; i != SIZE_MAX; i = p->annotations[i].base_next) {
    const PAnnotation * other = &p->annotations[i];
    if (other->descriptor.position != GLAYINLINE_ANNOTATION_INTER_CHARACTER) continue;
    total += glayinline_lay_inter_character_width(other);
    if (i < index) before += glayinline_lay_inter_character_width(other);
  }
  glayinline_lay_units_of(p, base_line->start, base_line->end, &line_lo, &line_hi);
  if (!glayinline_lay_inter_character_span(p, source, line_lo, line_hi, glayinline_lay_aligned_over(base_line),
          glayinline_lay_aligned_under(base_line), &top, &bottom)) return GLAYINLINE_ERR_LIMIT;
  const int64_t left = (int64_t)hi - total + before;
  /* Its under edges are on the column's left (it is vertical-rl, whose line-over side is the right). */
  const int64_t inner = left + glayinline_lay_unit(source->descriptor.edge_under);
  const int64_t width = glayinline_lay_inter_character_width(source), height = glayinline_lay_unit(bottom - top);
  const int64_t box_top = base_line->baseline + glayinline_lay_unit(top);
  const double text_down = source->descriptor.align == GLAYINLINE_ANNOTATION_ALIGN_START ? top
      : top + (bottom - top - (double)column->extent) / 2;
  const int64_t text_top = base_line->baseline + glayinline_lay_unit(text_down);
  /* The column's line box goes where the box is; its glyphs are centered on its axis, its baseline, inside it. */
  const int64_t axis = inner + (int64_t)column->baseline - column->box.x;
  const int64_t shift_along = text_top - column->offset, shift_x = inner - column->box.x;
  if (left < INT32_MIN || left > INT32_MAX - width || box_top < INT32_MIN || box_top > INT32_MAX - height
      || height > INT32_MAX || shift_along < INT32_MIN || shift_along > INT32_MAX
      || shift_x < INT32_MIN || shift_x > INT32_MAX) return GLAYINLINE_ERR_LIMIT;
  out->box = (LI_Rect){(GFNT_F26Dot6)left, (GFNT_F26Dot6)box_top, (GFNT_F26Dot6)width, (GFNT_F26Dot6)height};
  out->box_rest = top - glayinline_lay_f64(glayinline_lay_unit(top));
  out->thickness_rest = bottom - top - glayinline_lay_f64(height);
  out->text_rest = text_down - glayinline_lay_f64(glayinline_lay_unit(text_down));
  *along = (GFNT_F26Dot6)shift_along;
  *across = (GFNT_F26Dot6)axis;
  *dx = (GFNT_F26Dot6)shift_x;
  *dy = (GFNT_F26Dot6)shift_along;
  return GLAYINLINE_OK;
}

/**
 * The parts of a merged annotation on this line: each sibling it was made from whose base is on it, with the box its
 * own text takes in the merged track, across as thick as the track. @p text_offset is where the text laid out on this
 * line begins in the merged text.
 */
static GLAYINLINE_Result merged_parts(const GLAYINLINE_Allocator * allocator, const PAnnotation * source,
    size_t text_offset, size_t base_start, size_t base_end, bool vertical, bool upward, LI_LineAnnotation * out) {
  size_t count = 0;
  for (size_t k = 0; k < source->part_count; k++) {
    if (source->parts[k].base_start < base_end && source->parts[k].base_end > base_start) count++;
  }
  if (!count) return GLAYINLINE_OK;
  LI_AnnotationPart * parts = allocator->calloc_fn(allocator->ctx, count, sizeof *parts);
  if (!parts) return GLAYINLINE_ERR_OOM;
  size_t n = 0;
  for (size_t k = 0; k < source->part_count; k++) {
    const PMergePart * in = &source->parts[k];
    if (in->base_start >= base_end || in->base_end <= base_start) continue;
    LI_AnnotationPart * part = &parts[n++];
    part->annotation_index = in->index;
    part->base_start = in->base_start > base_start ? in->base_start : base_start;
    part->base_end = in->base_end < base_end ? in->base_end : base_end;
    /* Along the track, where its glyphs are; with none on this line, nothing, at the track's start. */
    /* A track read upward starts at its foot. */
    int64_t lo = !vertical ? out->box.x : upward ? (int64_t)out->box.y + out->box.height : out->box.y, hi = lo;
    bool found = false;
    for (size_t r = 0; r < out->run_count; r++) {
      for (size_t g = 0; g < out->runs[r].glyph_count; g++) {
        const LI_PlacedGlyph * glyph = &out->runs[r].glyphs[g];
        const size_t at = (size_t)glyph->cluster + text_offset;
        if (at < in->text_start || at >= in->text_end) continue;
        const int64_t start = !vertical ? glyph->pen_x
            : upward ? (int64_t)glyph->pen_y - glyph->advance : glyph->pen_y;
        const int64_t end = start + glyph->advance;
        if (!found || start < lo) lo = start;
        if (!found || end > hi) hi = end;
        found = true;
      }
    }
    part->box = out->box;
    if (vertical) {
      part->box.y = (GFNT_F26Dot6)lo;
      part->box.height = (GFNT_F26Dot6)(hi - lo);
    }
    else {
      part->box.x = (GFNT_F26Dot6)lo;
      part->box.width = (GFNT_F26Dot6)(hi - lo);
    }
  }
  out->parts = parts;
  out->part_count = n;
  if (source->part_box && out->box_count) {
    /* The pieces of each sibling's boxes together, in its part's order, each naming its box among the sibling's. */
    LI_BoxPiece * pieces = (LI_BoxPiece *)out->boxes;
    LI_BoxPiece * sorted = allocator->calloc_fn(allocator->ctx, out->box_count, sizeof *sorted);
    if (!sorted) return GLAYINLINE_ERR_OOM;
    size_t m = 0, q = 0;
    for (size_t k = 0; k < source->part_count; k++) {
      const PMergePart * in = &source->parts[k];
      const size_t first = m;
      for (size_t b = 0; b < out->box_count; b++) {
        const size_t whole = pieces[b].box;
        if (whole < in->box_first || whole >= in->box_first + in->box_count) continue;
        sorted[m] = pieces[b];
        sorted[m].box = source->part_box[whole];
        m++;
      }
      if (q < n && parts[q].annotation_index == in->index) {
        parts[q].box_first = first;
        parts[q].box_count = m - first;
        q++;
      }
    }
    memcpy(pieces, sorted, m * sizeof *sorted);
    out->box_count = m;
    allocator->free_fn(allocator->ctx, sorted);
  }
  return GLAYINLINE_OK;
}

/**
 * Say where things are in the annotation's whole text, for a piece of it that was laid out on its own from @p origin:
 * its runs' bytes and clusters, and the bases of its children, which are in that text. The children's own runs were
 * rebased when they were made.
 */
static void rebase_annotation_text(LI_LineAnnotation * out, size_t origin) {
  if (!origin) return;
  for (size_t ri = 0; ri < out->run_count; ri++) {
    LI_LineRun * run = (LI_LineRun *)&out->runs[ri];
    run->start += origin;
    run->end += origin;
    for (size_t gi = 0; gi < run->glyph_count; gi++) ((LI_PlacedGlyph *)run->glyphs)[gi].cluster += origin;
  }
  for (size_t c = 0; c < out->child_count; c++) {
    LI_LineAnnotation * child = (LI_LineAnnotation *)&out->children[c];
    child->base_start += origin;
    child->base_end += origin;
  }
}

static GLAYINLINE_Result append_line_annotation(const LI_Paragraph * p, const PAnnotation * source,
    size_t index, LI_Line * base_line, const LineBases * bases, size_t base_start, size_t base_end,
    size_t base_cp_start, size_t base_cp_end,
    LI_LineAnnotation * out, const GFNT_F26Dot6 * reclaim,
    GLAYINLINE_Error * error) {
  LI_Layout shaped = {0};
  LI_Paragraph * fragment_paragraph = NULL;
  LI_AnnotationContent content;
  PAnnotation fragment_source;
  const PAnnotation * placement = source;
  const GLAYINLINE_Allocator * allocator = p->allocator;
  const LI_Line * source_line;
  GFNT_F26Dot6 lo = 0, hi = 0, target, shift_along, shift_across, dx, dy;
  double across = 0;   /* shift_across, not rounded to a step */
  GFNT_F26Dot6 lead = 0, trail = 0;
  double same_side_before = 0;
  bool vertical = p->vertical;
  size_t line_lo = 0, line_hi = 0;   // the units of the base's line
  double track_ascent = 0, track_descent = 0;
  size_t text_offset = 0;   // where the text laid out here begins in the annotation's
  bool rtl = source->unit_start < p->unit_count
      && (p->runs[p->units[source->unit_start].run].level & 1);
  GLAYINLINE_Result r;
  memset(&content, 0, sizeof content);

  const bool inter = source->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY
      && source->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER && !vertical;
  if (source->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY && !inter
      && (base_cp_start != source->cp_start || base_cp_end != source->cp_end)) {
    size_t byte_first, byte_last;
    if (!ruby_fragment_text_range(source, base_cp_start, base_cp_end,
            &byte_first, &byte_last)) return GLAYINLINE_OK;
    text_offset = byte_first;
    LI_ParagraphOptions options = p->options;
    GLAYINLINE_Error child_error;
    LI_Annotation * children = NULL;
    size_t child_count = 0;
    r = glayinline_lay_annotation_content(allocator, &source->descriptor, &source->shaped->styles[0], byte_first,
        byte_last, &content);
    if (r != GLAYINLINE_OK) {
      glayinline_lay_annotation_content_free(allocator, &content);
      return glayinline_error_set(error, r, base_start, GFNT_GLYPH_NONE, "out of memory");
    }
    options.direction = source->direction;
    options.align = GLAYINLINE_ALIGN_START;
    options.max_lines = 0;
    options.line_height_step = 0;   /* a step is of the lines that hold the marks */
    options.ellipsis = NULL;
    options.annotation_text = true;
    options.block_ellipsis_box = 0;   // the base text's mark, not the annotation's
    options.block_ellipsis_line_start = 0;
    options.clamp_end = 0;   // the base text's clamp
    glayinline_lay_annotation_white_space(&source->descriptor, &options);
    glayinline_lay_annotation_spread(&source->descriptor, &options);
    LI_TextStyle strut_style;
    glayinline_lay_annotation_strut(&source->descriptor, &options, &strut_style);
    glayinline_lay_annotation_writing_mode(&source->descriptor, &options);
    options.text_indent = 0;
    options.hanging_indent = false;
    r = copy_annotation_slice(source->shaped, byte_first, byte_last,
        &children, &child_count);
    if (r != GLAYINLINE_OK) {
      glayinline_lay_annotation_content_free(allocator, &content);
      return glayinline_error_set(error, r, base_start, GFNT_GLYPH_NONE,
          "could not copy nested ruby annotations for a line fragment");
    }
    glayinline_lay_annotation_cut_base_boxes(&source->descriptor, byte_first, byte_last, children, child_count);
    options.annotations = children;
    options.annotation_count = child_count;
    options.boxes = content.boxes;
    options.box_count = content.box_count;
    r = glayinline_engine_paragraph_create(source->text + byte_first, byte_last - byte_first, content.spans,
        content.span_count, &options, allocator, &fragment_paragraph, &child_error);
    free_annotation_slice(allocator, children, child_count);
    if (r != GLAYINLINE_OK) {
      glayinline_lay_annotation_content_free(allocator, &content);
      return glayinline_lay_error_nested(error, r, &child_error, base_start, "could not shape a ruby line fragment");
    }
    fragment_source = *source;
    fragment_source.shaped = fragment_paragraph;
    if (glayinline_engine_paragraph_max_content(fragment_paragraph, &fragment_source.advance, NULL) != GLAYINLINE_OK) {
      glayinline_engine_paragraph_free(fragment_paragraph);
      glayinline_lay_annotation_content_free(allocator, &content);
      return GLAYINLINE_ERR_INVALID;
    }
    placement = &fragment_source;
  }
  r = glayinline_engine_paragraph_layout(placement->shaped, LI_LAYOUT_UNBOUNDED, 0, &shaped, error);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  if (!shaped.line_count) {
    r = GLAYINLINE_OK;
    goto done;
  }
  source_line = &shaped.lines[0];
  glayinline_lay_units_of(p, base_line->start, base_line->end, &line_lo, &line_hi);
  track_ascent = glayinline_lay_annotation_side(glayinline_lay_line_over(source_line), source->descriptor.edge_over);
  track_descent = glayinline_lay_annotation_side(glayinline_lay_line_under(source_line), source->descriptor.edge_under);
  if (source->track_ruby) {
    /* Its level's track of its ruby on this line (Issue 4987 (b)). */
    double a, d;
    glayinline_lay_annotation_track(p, index, line_lo, line_hi, &a, &d);
    if (a > track_ascent) track_ascent = a;
    if (d > track_descent) track_descent = d;
  }
  if (inter) {
    r = place_inter_character(p, source, index, base_line, bases, base_start, base_end, source_line, &shift_along,
        &shift_across, &dx, &dy, out);
    if (r != GLAYINLINE_OK) goto done;
    vertical = true;   // its text is a column, moved as one
    goto placed;
  }
  r = annotation_same_side_extent(p, source, index, base_cp_start, base_cp_end, line_lo, line_hi,
      &same_side_before, error);
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  GFNT_F26Dot6 before = 0, after = 0;
  size_t column_end = base_end;
  if (source->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY) {
    const PAnnotation * head = glayinline_lay_ruby_head(p, source);
    const size_t unit_end = glayinline_lay_ruby_piece_end(p, head, line_lo, line_hi);
    glayinline_lay_ruby_overhang(p, head, line_lo, line_hi, reclaim, &before, &after);
    if (unit_end > head->unit_start && unit_end < line_hi) column_end = p->cp_byte[p->units[unit_end - 1].cp_end];
  }
  if (!line_base_extent(p, bases, base_start, column_end > base_start ? column_end : base_end, source->descriptor.base_box, rtl ? after : before, rtl ? before : after,
          &lo, &hi)) {
    lo = base_line->offset - (rtl ? after : before);
    hi = base_line->offset + (rtl ? before : after);
  }
  else if (!vertical) {
    /* An inter-character annotation's column after the base is not the base. */
    size_t u, end;
    glayinline_lay_units_of(p, p->cp_byte[base_cp_start], p->cp_byte[base_cp_end], &u, &end);
    for (; u < end; u++) {
      const Unit * unit = &p->units[u];
      if (unit->rare->inter_after && unit->cp_start >= base_cp_start) hi -= unit->rare->inter_after;
    }
  }
  if (source->descriptor.kind == GLAYINLINE_ANNOTATION_EMPHASIS) {
    /* A mark is centered on its character, not on that and the letter spacing after it. */
    size_t u, end;
    glayinline_lay_units_of(p, p->cp_byte[base_cp_start], p->cp_byte[base_cp_end], &u, &end);
    if (u < end && !p->units[end - 1].combined && !p->units[end - 1].object) {
      const Unit * last = &p->units[end - 1];
      hi -= glayinline_lay_unit_spacing(p->cps, last->cp_start, last->cp_end, p->styles[p->runs[last->run].span].letter_spacing).steps;
    }
  }
  target = hi - lo;
  if (placement->shaped->options.ruby_spread && target > source_line->extent) {
    /* Spread over its base: laid out as wide, justified at its own opportunities (css-ruby-1 ruby-align). */
    LI_Layout wide = {0};
    r = glayinline_engine_paragraph_layout(placement->shaped, target, 0, &wide, error);
    if (r != GLAYINLINE_OK) goto done;
    if (wide.line_count == 1) {
      glayinline_engine_layout_free(&shaped);
      shaped = wide;
      source_line = &shaped.lines[0];
    }
    else {
      glayinline_engine_layout_free(&wide);
    }
  }
  if (placement->descriptor.align == GLAYINLINE_ANNOTATION_ALIGN_START && rtl) {
    lo = hi - source_line->extent;
  }
  else if (placement->descriptor.align == GLAYINLINE_ANNOTATION_ALIGN_CENTER
      || placement->descriptor.align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND
      || placement->descriptor.align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN) {
    lo += (target - source_line->extent) / 2;
  }
  if (placement->descriptor.align == GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND && target > source_line->extent) {
    lead = (target - source_line->extent) / 2;
    trail = target - source_line->extent - lead;
  }
  {
    /* From the baseline, or center, to the annotation's near edge: past its base's content area and
     * whatever stands between. */
    size_t unit_lo, unit_hi;
    double edge;
    glayinline_lay_units_of(p, p->cp_byte[base_cp_start], p->cp_byte[base_cp_end], &unit_lo, &unit_hi);
    if (!glayinline_lay_base_edge(p, source, unit_lo, unit_hi, glayinline_lay_annotation_over(p, source),
            line_lo, line_hi, glayinline_lay_aligned_over(base_line), glayinline_lay_aligned_under(base_line), &edge)) {
      r = GLAYINLINE_ERR_LIMIT;
      goto done;
    }
    edge += source->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY
        ? same_side_before + glayinline_lay_annotation_inside(p, index, unit_lo, unit_hi, line_lo, line_hi, true)
        : glayinline_lay_annotation_inside(p, index, unit_lo, unit_hi, line_lo, line_hi, false);
    if (source->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY) {
      double row;
      if (!glayinline_lay_annotation_edge(p, index, unit_lo, unit_hi, line_lo, line_hi, glayinline_lay_aligned_over(base_line),
              glayinline_lay_aligned_under(base_line), &row)) {
        r = GLAYINLINE_ERR_LIMIT;
        goto done;
      }
      if (row > edge) edge = row;
    }
    r = annotation_shifts(p, source, base_line, source_line, vertical, lo, edge, track_ascent, track_descent,
        &shift_along, &across);
    shift_across = (GFNT_F26Dot6)glayinline_lay_unit(across);
  }
  if (r != GLAYINLINE_OK) {
    goto done;
  }
  {
    /* Across the line each place is the exact one's nearest step, with what that leaves out beside it. */
    const double box_at = vertical ? across : across - track_ascent;
    const int64_t box_across = glayinline_lay_unit(box_at);
    const int64_t cross_extent = glayinline_lay_unit(track_ascent + track_descent);
    const int64_t box_x = vertical ? box_across : lo;
    const int64_t box_y = vertical ? lo : box_across;
    const int64_t box_width = vertical ? cross_extent : source_line->extent;
    const int64_t box_height = vertical ? source_line->extent : cross_extent;
    /* In a column the annotation's line box goes where its box is, so its axis is as far into it as in that line,
     * past what its track has beyond it on the near side. */
    const double axis = p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR ? track_ascent : track_descent;
    const int64_t near = glayinline_lay_unit(axis)
        - (p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR ? source_line->ascent : source_line->descent);
    const int64_t dx64 = vertical ? (int64_t)shift_across + near - source_line->box.x : shift_along;
    const int64_t dy64 = vertical ? shift_along : (int64_t)shift_across - source_line->baseline;
    if (cross_extent < 0 || box_x < INT32_MIN || box_x > INT32_MAX
        || box_y < INT32_MIN || box_y > INT32_MAX || box_width < 0 || box_width > INT32_MAX
        || box_height < 0 || box_height > INT32_MAX || dx64 < INT32_MIN || dx64 > INT32_MAX
        || dy64 < INT32_MIN || dy64 > INT32_MAX
        || box_x + box_width > INT32_MAX || box_y + box_height > INT32_MAX) {
      r = GLAYINLINE_ERR_LIMIT;
      goto done;
    }
    out->box = (LI_Rect){(GFNT_F26Dot6)box_x, (GFNT_F26Dot6)box_y,
        (GFNT_F26Dot6)box_width, (GFNT_F26Dot6)box_height};
    out->box_rest = box_at - glayinline_lay_f64(box_across);
    out->thickness_rest = track_ascent + track_descent - glayinline_lay_f64(cross_extent);
    out->text_rest = across - (double)shift_across + (vertical ? axis - glayinline_lay_f64(glayinline_lay_unit(axis)) : 0);
    dx = (GFNT_F26Dot6)dx64;
    dy = (GFNT_F26Dot6)dy64;
  }
placed:
  if (source_line->ink.width > 0 && source_line->ink.height > 0) {
    LI_Rect ink = source_line->ink;
    const int64_t ink_x = (int64_t)ink.x + dx;
    const int64_t ink_y = (int64_t)ink.y + dy;
    const int64_t ink_right = ink_x + ink.width;
    const int64_t ink_bottom = ink_y + ink.height;
    if (ink_x < INT32_MIN || ink_x > INT32_MAX || ink_y < INT32_MIN || ink_y > INT32_MAX
        || ink_right > INT32_MAX || ink_bottom > INT32_MAX) {
      r = GLAYINLINE_ERR_LIMIT;
      goto done;
    }
    ink.x = (GFNT_F26Dot6)ink_x;
    ink.y = (GFNT_F26Dot6)ink_y;
    if (base_line->ink.width <= 0 || base_line->ink.height <= 0) base_line->ink = ink;
    else {
      const int64_t old_right = (int64_t)base_line->ink.x + base_line->ink.width;
      const int64_t old_bottom = (int64_t)base_line->ink.y + base_line->ink.height;
      const int64_t left = ink.x < base_line->ink.x ? ink.x : base_line->ink.x;
      const int64_t top = ink.y < base_line->ink.y ? ink.y : base_line->ink.y;
      const int64_t right = old_right > ink_right ? old_right : ink_right;
      const int64_t bottom = old_bottom > ink_bottom ? old_bottom : ink_bottom;
      if (old_right > INT32_MAX || old_bottom > INT32_MAX || right > INT32_MAX
          || bottom > INT32_MAX || right - left > INT32_MAX || bottom - top > INT32_MAX) {
        r = GLAYINLINE_ERR_LIMIT;
        goto done;
      }
      base_line->ink.x = (GFNT_F26Dot6)left;
      base_line->ink.y = (GFNT_F26Dot6)top;
      base_line->ink.width = (GFNT_F26Dot6)(right - left);
      base_line->ink.height = (GFNT_F26Dot6)(bottom - top);
    }
  }
  r = annotation_emit(allocator, source, base_start, base_end, source_line, vertical,
      shift_along, dx, dy, out);
  if (r == GLAYINLINE_OK) {
    out->text_hi = placement->shaped->cp_byte[placement->shaped->length];
    out->lead = lead;
    out->trail = trail;
  }
  if (r == GLAYINLINE_OK) {
    /* Its pieces name boxes of the annotation's own: those of the text laid out here, or of the whole it is a piece
     * of. */
    const size_t * from = content.from ? content.from : source->descriptor.box_from;
    const unsigned char * cut = content.from ? content.cut : source->descriptor.box_cut;
    for (size_t k = 0; (from || cut) && k < out->box_count; k++) {
      LI_BoxPiece * piece = &((LI_BoxPiece *)out->boxes)[k];
      /* A box that goes on before or after this piece of the annotation has no edge here on that side. */
      if (cut && (cut[piece->box] & 1)) piece->start_edge = false;
      if (cut && (cut[piece->box] & 2)) piece->end_edge = false;
      if (from) piece->box = from[piece->box];
    }
  }
  if (r == GLAYINLINE_OK && source->part_count) {
    r = merged_parts(allocator, source, text_offset, base_start, base_end, vertical,
        p->mode == GLAYINLINE_WRITING_SIDEWAYS_LR, out);
  }
  if (r == GLAYINLINE_OK) {
    rebase_annotation_text(out, source->descriptor.text_origin + text_offset);
    out->text_lo += source->descriptor.text_origin + text_offset;
    out->text_hi += source->descriptor.text_origin + text_offset;
  }
done:
  glayinline_engine_layout_free(&shaped);
  glayinline_engine_paragraph_free(fragment_paragraph);
  glayinline_lay_annotation_content_free(allocator, &content);
  return r;
}

/**
 * Whether emphasis @p annotation puts a mark on unit @p u of line @p line: one predicate for the pass that counts the
 * line's records and the one that fills them.
 */
static bool emphasis_mark_on(const LI_Paragraph * p, const PAnnotation * annotation, size_t u, const LI_Line * line) {
  const Unit * unit = &p->units[u];
  const size_t start = p->cp_byte[unit->cp_start];

  return unit->cp_end > annotation->cp_start && unit->cp_start < annotation->cp_end
      && start >= line->start && start < line->end
      && !glayinline_lay_is_newline(p->cps[unit->cp_start])
      && glayinline_engine_emphasis_marks_unit(p->cps + unit->cp_start, unit->cp_end - unit->cp_start,
          annotation->descriptor.emphasis_skip);
}

GLAYINLINE_Result glayinline_lay_shape_default_emphasis(const LI_Paragraph * p, const PAnnotation * source,
    uint32_t cp, PAnnotation * shaped, GLAYINLINE_Error * error) {
  const bool open = source->descriptor.mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN;
  static const char dot_filled[] = "•", sesame_filled[] = "﹅", dot_open[] = "◦", sesame_open[] = "﹆";
  const char * dot = open ? dot_open : dot_filled, * sesame = open ? sesame_open : sesame_filled;
  const bool cjk_vertical = p->vertical && glayinline_lay_is_ideographic(cp);
  const char * text = cjk_vertical ? sesame : dot;
  const size_t length = strlen(text);
  LI_TextSpan span = {0};
  LI_ParagraphOptions options = p->options;
  LI_Layout layout = {0};
  GLAYINLINE_Result r;

  span.length = length;
  span.style = source->descriptor.style;
  options.direction = GFNT_BIDI_AUTO;
  options.align = GLAYINLINE_ALIGN_START;
  options.max_lines = 0;
  options.line_height_step = 0;   /* a step is of the lines that hold the marks */
  options.ellipsis = NULL;
  options.annotation_text = true;
  options.block_ellipsis_box = 0;   // the base text's mark, not the annotation's
  options.block_ellipsis_line_start = 0;
  options.clamp_end = 0;   // the base text's clamp
  options.text_indent = 0;
  options.hanging_indent = false;
  options.annotations = NULL;
  options.annotation_count = 0;
  r = glayinline_engine_paragraph_create(text, length, &span, 1, &options, p->allocator,
      &shaped->shaped, error);
  if (r != GLAYINLINE_OK) return r;
  r = glayinline_engine_paragraph_max_content(shaped->shaped, &shaped->advance, NULL);
  if (r == GLAYINLINE_OK) r = glayinline_engine_paragraph_layout(shaped->shaped, LI_LAYOUT_UNBOUNDED, 0,
      &layout, error);
  if (r == GLAYINLINE_OK && layout.line_count) {
    shaped->ascent = glayinline_lay_annotation_side(glayinline_lay_line_over(&layout.lines[0]), shaped->descriptor.edge_over);
    shaped->descent = glayinline_lay_annotation_side(glayinline_lay_line_under(&layout.lines[0]), shaped->descriptor.edge_under);
  }
  glayinline_engine_layout_free(&layout);
  if (r != GLAYINLINE_OK) glayinline_engine_paragraph_free(shaped->shaped);
  return r;
}

static int index_order(const void * x, const void * y) {
  const size_t a = *(const size_t *)x, b = *(const size_t *)y;
  return a < b ? -1 : a > b;
}

/** The annotations that may be on a line of units [@p lo, @p hi), into @p on, in source order; their number. */
static size_t annotations_on(const LI_Paragraph * p, size_t lo, size_t hi, size_t * on) {
  size_t count = 0;
  for (size_t k = 0, i = 0; (k = glayinline_lay_next_annotation(p, k, lo, hi, &i)) != 0;) on[count++] = i;
  if (count > 1) qsort(on, count, sizeof *on, index_order);
  return count;
}

/** Place the annotations @p on a line, whose records are allocated. */
static GLAYINLINE_Result place_annotations_on(const LI_Paragraph * p, LI_Line * line, const LineBases * bases,
    const size_t * on, size_t on_count, size_t line_lo, size_t line_hi, const GFNT_F26Dot6 * reclaim,
    GLAYINLINE_Error * error) {
  for (size_t o = 0; o < on_count; o++) {
    const size_t ai = on[o];
    const PAnnotation * annotation = &p->annotations[ai];
    const size_t first = p->cp_byte[annotation->cp_start];
    const size_t last = p->cp_byte[annotation->cp_end];
    if (annotation->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY) {
      if (line->end > first && line->start < last) {
        size_t cp_start = annotation->cp_start, cp_end = annotation->cp_end;
        while (cp_start < cp_end && p->cp_byte[cp_start + 1] <= line->start) cp_start++;
        while (cp_end > cp_start && p->cp_byte[cp_end - 1] >= line->end) cp_end--;
        size_t fragment_start, fragment_end;
        const bool inter = annotation->descriptor.position == GLAYINLINE_ANNOTATION_INTER_CHARACTER;
        if (inter) {
          /* Whole, on the line that holds the base's rightmost unit, which it is spliced in after. */
          const size_t at = p->cp_byte[p->units[glayinline_lay_inter_character_unit(p, annotation)].cp_start];
          if (at < line->start || at >= line->end) continue;
        }
        const bool full_group = annotation->descriptor.group_break
            || (cp_start == annotation->cp_start && cp_end == annotation->cp_end);
        if (!full_group && !inter && !ruby_fragment_text_range(annotation, cp_start, cp_end,
                &fragment_start, &fragment_end)) continue;
        size_t base_start = full_group ? first : p->cp_byte[cp_start];
        size_t base_end = full_group ? last : p->cp_byte[cp_end];
        GLAYINLINE_Result r = append_line_annotation(p, annotation, ai, line, bases, base_start, base_end,
            full_group ? annotation->cp_start : cp_start,
            full_group ? annotation->cp_end : cp_end,
            &((LI_LineAnnotation *)line->annotations)[line->annotation_count], reclaim, error);
        if (r != GLAYINLINE_OK) return r;
        line->annotation_count++;
      }
    }
    else {
      const size_t to = annotation->unit_end < line_hi ? annotation->unit_end : line_hi;
      for (size_t u = annotation->unit_start > line_lo ? annotation->unit_start : line_lo; u < to; u++) {
        const Unit * unit = &p->units[u];
        size_t start = p->cp_byte[unit->cp_start], end = p->cp_byte[unit->cp_end];
        if (!emphasis_mark_on(p, annotation, u, line)) continue;
        const bool use_default = annotation->descriptor.mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT
            || annotation->descriptor.mark_kind == GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN;
        const bool cjk_vertical = p->vertical && glayinline_lay_is_ideographic(p->cps[unit->cp_start]);
        PAnnotation alternate_mark;
        const PAnnotation * emitted = annotation;
        GLAYINLINE_Result r;
        if (use_default && cjk_vertical != (strcmp(annotation->text, "﹅") == 0)) {
          alternate_mark = *annotation;
          alternate_mark.shaped = annotation->alternate_shaped;
          alternate_mark.advance = annotation->alternate_advance;
          alternate_mark.ascent = annotation->alternate_ascent;
          alternate_mark.descent = annotation->alternate_descent;
          emitted = &alternate_mark;
        }
        r = append_line_annotation(p, emitted, ai, line, bases, start, end,
            unit->cp_start, unit->cp_end, &((LI_LineAnnotation *)line->annotations)[line->annotation_count], reclaim, error);
        if (r != GLAYINLINE_OK) return r;
        line->annotation_count++;
      }
    }
  }
  return GLAYINLINE_OK;
}

static GLAYINLINE_Result add_annotations_on(const LI_Paragraph * p, LI_Line * lines, size_t line_count, size_t * on,
    const GFNT_F26Dot6 * reclaim, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  for (size_t li = 0; li < line_count; li++) {
    LI_Line * line = &lines[li];
    size_t line_lo, line_hi, count = 0;
    glayinline_lay_units_of(p, line->start, line->end, &line_lo, &line_hi);
    const size_t on_count = annotations_on(p, line_lo, line_hi, on);
    for (size_t o = 0; o < on_count; o++) {
      const PAnnotation * annotation = &p->annotations[on[o]];
      size_t first = p->cp_byte[annotation->cp_start];
      size_t last = p->cp_byte[annotation->cp_end];
      if (annotation->descriptor.kind == GLAYINLINE_ANNOTATION_RUBY) {
        if (line->end > first && line->start < last) {
          size_t cp_start = annotation->cp_start, cp_end = annotation->cp_end;
          while (cp_start < cp_end && p->cp_byte[cp_start + 1] <= line->start) cp_start++;
          while (cp_end > cp_start && p->cp_byte[cp_end - 1] >= line->end) cp_end--;
          size_t fragment_start, fragment_end;
          if ((annotation->descriptor.group_break || (cp_start == annotation->cp_start
                      && cp_end == annotation->cp_end))
              || ruby_fragment_text_range(annotation, cp_start, cp_end,
                  &fragment_start, &fragment_end)) count++;
        }
      }
      else {
        const size_t to = annotation->unit_end < line_hi ? annotation->unit_end : line_hi;
        for (size_t u = annotation->unit_start > line_lo ? annotation->unit_start : line_lo; u < to; u++) {
          if (emphasis_mark_on(p, annotation, u, line)) count++;
        }
      }
    }
    if (!count) continue;
    LI_LineAnnotation * records = allocator->calloc_fn(allocator->ctx, count, sizeof *records);
    if (!records) return GLAYINLINE_ERR_OOM;
    line->annotations = records;
    LineBases bases;
    GLAYINLINE_Result r = line_bases_init(p, line, p->vertical, &bases);
    if (r != GLAYINLINE_OK) return r;
    r = place_annotations_on(p, line, &bases, on, on_count, line_lo, line_hi, reclaim, error);
    line_bases_free(allocator, &bases);
    if (r != GLAYINLINE_OK) return r;
  }
  return GLAYINLINE_OK;
}

GLAYINLINE_Result glayinline_lay_add_line_annotations(const LI_Paragraph * p, LI_Line * lines,
    size_t line_count, const GFNT_F26Dot6 * reclaim, GLAYINLINE_Error * error) {
  const GLAYINLINE_Allocator * allocator = p->allocator;
  if (!p->annotation_count) return GLAYINLINE_OK;
  size_t * on = allocator->calloc_fn(allocator->ctx, p->annotation_count, sizeof *on);
  if (!on) return GLAYINLINE_ERR_OOM;
  const GLAYINLINE_Result r = add_annotations_on(p, lines, line_count, on, reclaim, error);
  allocator->free_fn(allocator->ctx, on);
  return r;
}
