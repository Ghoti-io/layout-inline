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
 * The layout engine's own types and entry points: the paragraph layout as it was built, in 26.6 fixed-point
 * pixels at an internal scale. The public header (layout.h) takes and returns the caller's lengths as doubles;
 * src/layout/api.c converts between the two (documentation/design.md section 3). Nothing here is exported.
 */

#ifndef GHOTI_IO_GLAYINLINE_ENGINE_H
#define GHOTI_IO_GLAYINLINE_ENGINE_H

#include <ghoti.io/layout-inline/layout.h>
#include <ghoti.io/layout-inline/macros.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A width with no limit (one line), in the engine's 26.6. */
#define LI_LAYOUT_UNBOUNDED INT32_MAX


/*
 * Between a double and an int64 in exact steps with 32-bit integers only: on 32-bit x86 the plain conversions go through
 * the x87 unit whatever -mfpmath says, and this library's arithmetic stays out of it.
 */
/** @p v toward zero; |v| under 2^63. */
static inline int64_t glayinline_lay_i64(double v) {
  const double a = v < 0 ? -v : v;
  const int32_t high = (int32_t)(a / 4294967296.0);
  const double rest = a - (double)high * 4294967296.0;   // exact, and under 2^32
  const uint32_t low = rest < 2147483648.0 ? (uint32_t)(int32_t)rest
      : (uint32_t)(int32_t)(rest - 2147483648.0) + 0x80000000u;
  const int64_t t = (int64_t)(((uint64_t)(uint32_t)high << 32) | low);
  return v < 0 ? -t : t;
}

/** The nearest whole number to @p v, a half away from zero; |v| under 2^62. */
static inline int64_t glayinline_lay_unit(double v) {
  return glayinline_lay_i64(v + (v < 0 ? -0.5 : 0.5));
}

/** Whether @p v rounds to a coordinate the engine can hold. */
static inline bool glayinline_lay_held(double v) {
  return v > (double)INT32_MIN - 0.5 && v < (double)INT32_MAX + 0.5;
}

/** @p v as a coordinate, at the end of the range where it is past it: for a sum of coordinates each of which is held. */
static inline GFNT_F26Dot6 glayinline_lay_saturated(int64_t v) {
  return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (GFNT_F26Dot6)v;
}

/** @p v as the nearest double: one rounding, of the sum of two exact halves. */
static inline double glayinline_lay_f64(int64_t v) {
  const double low = (double)(int32_t)((uint32_t)v ^ 0x80000000u) + 2147483648.0;   // exact
  return (double)(int32_t)(v >> 32) * 4294967296.0 + low;
}

/** @brief A rectangle in the paragraph's coordinates, 26.6 pixels, y down. */
typedef struct LI_Rect {
  GFNT_F26Dot6 x;       ///< The left edge.
  GFNT_F26Dot6 y;       ///< The top edge.
  GFNT_F26Dot6 width;   ///< The width.
  GFNT_F26Dot6 height;  ///< The height.
} LI_Rect;

/** @brief A tagged line-height value; a zeroed value is normal. */
typedef struct LI_LineHeight {
  GLAYINLINE_LineHeightKind kind;
  int32_t value; ///< 16.16 for MULTIPLE; 26.6 pixels for LENGTH; ignored for NORMAL.
  double exact;  ///< @p value before it was rounded: the multiple, or a length in 26.6 pixels.
  double step;   ///< As ::GLAYINLINE_LineHeight::step, in the engine's unit.
  bool at_most;  ///< The line is the content area where that is less: no leading is added to it.
} LI_LineHeight;

/**
 * @brief What a step of the grid leaves out of a length, in LI_PART_ONE to the step.
 *
 * Text is set on the grid. The advance of an inline object is not of it: a line of them is as long as they are, so
 * a length that meets one is the nearest step and this, from half a step under it to half a step over.
 */
typedef int32_t LI_Part;
#define LI_PART_ONE ((int64_t)1 << 30)

/** A length along the line: the nearest step, and the part of one left out. */
typedef struct LI_Length {
  GFNT_F26Dot6 steps;
  LI_Part part;
} LI_Length;

/** A room along the line: the nearest step, and the part of one left out. */
typedef struct LI_Room {
  GFNT_F26Dot6 width;
  LI_Part part;
} LI_Room;

/**
 * @brief Metrics and caller identity for an atomic U+FFFC inline object, in 26.6 pixels.
 *
 * The descriptor and @p user remain owned by the caller and must outlive the paragraph and its
 * layouts. A true break flag adds a UAX #14 opportunity at that edge; it does not force a break.
 */
typedef struct LI_InlineObject {
  GFNT_F26Dot6 advance; ///< Length along the line; zero is allowed.
  LI_Part advance_part; ///< What @p advance, and its span's letter spacing, leave out.
  GFNT_F26Dot6 ascent;  ///< Distance above the baseline (or half-thickness in vertical text).
  GFNT_F26Dot6 descent; ///< Distance below the baseline (or half-thickness in vertical text).
  GLAYINLINE_Alignment alignment;
  GLAYINLINE_BaselineShift baseline_shift;
  int32_t baseline_shift_value;
  double baseline_shift_exact; ///< @p baseline_shift_value before it was rounded: a length in 26.6 pixels, or a fraction.
  bool break_transparent; ///< The opportunities are those of the text without the object.
  bool break_glue;        ///< The opportunities are those of the text with a no-break space for the object.
  bool break_keeps_glue;  ///< break_before and break_after add none beside a WJ, ZWJ or GL character but U+00A0.
  bool no_line_height;    ///< As ::GLAYINLINE_InlineObject::no_line_height.
  bool leader;            ///< As ::GLAYINLINE_InlineObject::leader.
  bool as_text;           ///< As ::GLAYINLINE_InlineObject::as_text.
  GLAYINLINE_WrapBreak wrap_before; ///< As ::GLAYINLINE_InlineObject::wrap_before.
  GLAYINLINE_WrapBreak wrap_after;  ///< As ::GLAYINLINE_InlineObject::wrap_after.
  bool break_before; ///< Permit a line break immediately before this object.
  bool break_after;  ///< Permit a line break immediately after this object.
  void * user; ///< Caller-owned object identity, returned on its line run.
  double exact_ascent, exact_descent; ///< @p ascent and @p descent in 26.6 pixels, before they were rounded.
} LI_InlineObject;

/**
 * @brief How a stretch of text is set. Nothing here is owned: it all outlives the paragraph.
 *
 * A zeroed style is not valid: @p faces and @p size must be given.
 */
/** @brief font-size-adjust, with the aspect as it was given: text's advances are of the size it makes. */
typedef struct LI_SizeAdjust {
  GLAYINLINE_SizeAdjustMetric metric; ///< Zero is `none`.
  double value;                       ///< The aspect wanted; ignored with from_font.
  bool from_font;                     ///< The first face's own aspect.
} LI_SizeAdjust;

/** The spacing properties a span gives, each with a flag that says it does; the rest are the paragraph's. */
typedef struct LI_SpacingGiven {
  bool autospace_set;
  GLAYINLINE_TextAutospace autospace;
  bool replace;
  bool size_set;
  int32_t size;                   ///< 16.16 of an ic.
  bool trim_set;
  GLAYINLINE_TrimStart trim_start;
  GLAYINLINE_TrimAdjacent trim_adjacent;
  GLAYINLINE_TrimEnd trim_end;
  bool trim_all;
} LI_SpacingGiven;

/** The spacing properties in force at a place: the paragraph's, with a span's own put over them. */
typedef struct LI_Spacing {
  GLAYINLINE_TextAutospace autospace;
  bool replace;
  int32_t size;
  GLAYINLINE_TrimStart trim_start;
  GLAYINLINE_TrimAdjacent trim_adjacent;
  GLAYINLINE_TrimEnd trim_end;
  bool trim_all;
} LI_Spacing;

/* A field added here is added to annotation_style_equal() in annotation.c too. */
typedef struct LI_TextStyle {
  const GFNT_Face * const * faces; ///< The fallback list, most preferred first.
  size_t face_count;               ///< How many; at least one.
  GFNT_F26Dot6 size;               ///< Pixels per em, 26.6; more than zero.
  double exact_size;               ///< The same before it was rounded: what a multiple of it is taken of.
  GFNT_Tag language;               ///< The OpenType language system tag, or 0.
  GLAYINLINE_ContentLanguage content_language; ///< Content language, independent of OpenType `language`.
  uint32_t hyphenation_key;        ///< As ::GLAYINLINE_TextStyle::hyphenation_key.
  bool box_bounds;                 ///< As ::GLAYINLINE_TextStyle::box_bounds.
  GLAYINLINE_TextEdge line_fit_over;  ///< As ::GLAYINLINE_TextStyle::line_fit_over.
  GLAYINLINE_TextEdge line_fit_under;
  /** Features; a range counts code points from the start of the span. */
  const GFNT_ShapeFeature * features;
  size_t feature_count;            ///< How many entries @p features has.
  const GFNT_ShapeFeature * const * face_features; ///< One list per face, in place of features, or NULL.
  const size_t * face_feature_counts;
  const GFNT_Variation * variation; ///< The location in the design space, or NULL.
  const GFNT_Variation * const * face_variations; ///< One per face, in place of variation, or NULL.
  /** Whose line metrics a line takes from this span; zero is the font's own. */
  GFNT_LineMetricsPolicy line_metrics;
  double metrics_step; ///< GLAYINLINE_TextStyle::metrics_step, in 26.6 units (not a whole number of them); 0 for none.
  /**
   * Extra space after every character, in 26.6 pixels (negative tightens it).
   * It is added to the advance of the last glyph of each cluster, in reading
   * order. Ligatures are not switched off, as CSS does.
   */
  LI_Length letter_spacing;
  LI_LineHeight line_height; ///< Zero is NORMAL; other kinds use nonnegative 16.16 or 26.6 values.
  GLAYINLINE_Alignment alignment; ///< Zero is BASELINE.
  GLAYINLINE_BaselineShift baseline_shift; ///< Zero is NONE.
  int32_t baseline_shift_value; ///< Signed 26.6 length or signed 16.16 percentage; ignored otherwise.
  double baseline_shift_exact; ///< @p baseline_shift_value before it was rounded: a length in 26.6 pixels, or a fraction.
  /** Optional object descriptor. Non-NULL only for a span of exactly one U+FFFC. */
  const LI_InlineObject * inline_object;
  /** Extra space after U+0020 word separators, in 26.6 pixels (negative tightens it). */
  LI_Length word_spacing;
  bool letter_spacing_scales, word_spacing_scales; ///< As ::GLAYINLINE_TextStyle's.
  /** CSS `text-transform`; zero preserves source text. */
  GLAYINLINE_TextTransform text_transform;
  /** Language-specific casing for text_transform; zero uses default Unicode rules. */
  GLAYINLINE_CaseTailoring case_tailoring;
  GFNT_ShapeCaps caps;         ///< CSS `font-variant-caps`; zero is `normal`.
  GFNT_ShapePosition position; ///< CSS `font-variant-position`; zero is `normal`.
  GLAYINLINE_FontVariantEmoji font_variant_emoji; ///< CSS `font-variant-emoji`; zero is `normal`.
  unsigned word_space_transform; ///< CSS `word-space-transform`, GLAYINLINE_WordSpaceTransform bits.
  GFNT_F26Dot6 line_padding;     ///< As ::GLAYINLINE_TextStyle::line_padding, in 26.6.
  unsigned forbid_synthesis;   ///< GFNT_SYNTHESIS_NO_SMALL_CAPS and GFNT_SYNTHESIS_NO_POSITION, or 0.
  double requested_weight, requested_width, requested_slant;   ///< GLAYINLINE_TextStyle's: only told apart.
  LI_SizeAdjust size_adjust;   ///< CSS `font-size-adjust`; zero is `none`.
  GLAYINLINE_SpanOrientation text_orientation; ///< The span's own; zero is the paragraph's.
  GLAYINLINE_UnicodeBidi unicode_bidi;          ///< Zero is `normal`.
  GLAYINLINE_SpanDirection direction;           ///< Zero is the paragraph's.
  GLAYINLINE_TextCombine text_combine_upright;  ///< Zero is `none`.
  unsigned combine_digits;                      ///< 2 to 4 (0 was 2).
  LI_SpacingGiven spacing;        ///< The span's own text-autospace and text-spacing-trim; the paragraph's where not given.
  LI_SpacingGiven start_boundary; ///< The same, for the boundary at the span's start (the containing element's).
  LI_Spacing own;                 ///< Resolved when the paragraph is made: what applies inside the span.
  LI_Spacing edge;                ///< Resolved: what applies at the boundary at the span's start.
  bool hyphenate_character_given; ///< CSS `hyphenate-character` is a string, not `auto`.
  uint8_t hyphenate_character_count; ///< Its characters, at most 8.
  uint32_t hyphenate_character[8];
  GLAYINLINE_DominantBaseline dominant_baseline;
} LI_TextStyle;

/** @brief A stretch of the text and how it is set. The spans tile the text. */
typedef struct LI_TextSpan {
  size_t length;        ///< Its length in bytes; the spans' lengths sum to the text's.
  LI_TextStyle style; ///< How it is set.
} LI_TextSpan;

/**
 * @brief Whether a typographic character unit takes an emphasis mark (CSS Text
 * Decoration 4, `text-emphasis-style`: "The marks are drawn once for each
 * typographic character unit. However, emphasis marks are not drawn for...").
 *
 * No mark for a separator (Unicode Z*) on its own, though a space that combines
 * with a combining character takes one; for punctuation (P*) that does not
 * NFKD-normalize to one of the symbols the section lists (`#`, `%`, `‰`, `‱`,
 * `٪`, `؉`, `؊`, `&`, `⁊`, `@`, `§`, `¶`, `⁋`, `⁓`, `〽`); or for a control,
 * format or unassigned character (Cc, Cf, Cn). The unit is decided by its first
 * code point, and the rest only say whether a separator combines.
 *
 * @param codepoints The unit's code points, its base first.
 * @param count How many; 0 takes no mark.
 */
GLAYINLINE_INTERNAL_API bool glayinline_engine_emphasis_marks_unit(const uint32_t * codepoints, size_t count,
    unsigned skip);

/**
 * @brief Ruby text or emphasis marks attached to a byte range in the paragraph.
 *
 * Ranges use UTF-8 byte offsets and must end on character boundaries. Siblings must be disjoint
 * or have the same base range; children must be strictly contained in their parent's range.
 * A non-empty UTF-8 @p text and its explicit byte length are required for ruby and STRING emphasis marks;
 * preset emphasis marks use a zero length and NULL text. Text and child descriptors are copied
 * during paragraph creation. The style's faces and feature data follow the same lifetime rules
 * as a text span. Annotation run glyph clusters and byte ranges are relative to annotation text;
 * LI_LineAnnotation maps them back to the source base range.
 */
typedef struct LI_Annotation {
  size_t base_start;
  size_t base_end;
  GLAYINLINE_AnnotationKind kind;
  GLAYINLINE_AnnotationPosition position; ///< INTER_CHARACTER only in horizontal text: the conversion made it OVER in a column.
  LI_TextStyle style;
  const char * text; ///< UTF-8 ruby text or the mark for each eligible emphasis cluster.
  size_t text_length; ///< Explicit UTF-8 byte length; required for ruby and STRING marks.
  GLAYINLINE_AnnotationAlign align;
  bool has_merged_align, has_merged_text_justify;
  GLAYINLINE_AnnotationAlign merged_align;
  GLAYINLINE_Justify merged_text_justify;
  GLAYINLINE_AnnotationAlign base_align;  ///< The base's own ruby-align, when @p base_align_set.
  bool base_align_set;
  bool has_text_justify;  ///< Its own text-justify, as the public fields.
  GLAYINLINE_Justify text_justify;
  bool has_white_space;   ///< Its own white-space-collapse and text-wrap-mode, as the public fields.
  GLAYINLINE_WhiteSpaceCollapse white_space_collapse;
  bool no_wrap;
  bool merge;         ///< Merge compatible adjacent ruby siblings (same style/placement, no children).
  bool merge_auto;    ///< `ruby-merge: auto`; see the public descriptor.
  bool group_break;   ///< Make the ruby base indivisible; false leaves its normal break points.
  GLAYINLINE_RubyOverhang overhang; ///< Whether ruby may hang over plain neighbors; zero disables it.
  const struct LI_Annotation * children;
  size_t child_count;
  GLAYINLINE_EmphasisMarkKind mark_kind;
  unsigned emphasis_skip; ///< As the public descriptor's.
  bool filled; ///< Open circle/triangle/sesame when false; ignored for DOT and STRING.
  bool hidden; ///< `visibility: collapse`; see the public descriptor.
  bool own_text; ///< Never auto-hidden; see the public descriptor.
  bool white_space; ///< Intra-level white space; see the public descriptor.
  size_t index;     ///< Its index in the caller's list, or in its parent's children.
  size_t base_box;  ///< 1 + the index of the inline box that is its base; 0 for none.
  GLAYINLINE_TextEdge content_over, content_under;
  double edge_over, edge_under; ///< As the public struct's, not rounded to a 26.6 pixel.
  const struct LI_TextSpan * spans;   ///< Its own content's spans, or NULL; see the public descriptor.
  size_t span_count;
  const struct LI_InlineBox * boxes;  ///< Inline boxes over its text, or NULL.
  size_t box_count;
  const GLAYINLINE_RubyColumn * columns; ///< As the public struct's.
  size_t column_count;
  ptrdiff_t column_origin;  ///< Internal: where the first column starts from base_start; below 0 for a piece.
  size_t text_origin;       ///< Internal: where this text begins in the caller's; above 0 for a piece.
  const size_t * box_from;  ///< Internal: for a piece of an annotation, the index each box had in the whole; or NULL.
  const unsigned char * box_cut;  ///< Internal: with @p box_from, 1 where a box goes on before the piece, 2 after it.
} LI_Annotation;

/** @brief One inline box, as ::GLAYINLINE_InlineBox. */
typedef struct LI_InlineBox {
  size_t parent, start, end;
  LI_TextStyle style;
  GFNT_BidiDirection direction;      ///< Whose start edge_start is; AUTO is the paragraph's.
  GFNT_F26Dot6 edge_start, edge_end; ///< 26.6, signed.
  LI_Part start_part, end_part;      ///< What they leave out.
  bool edge_start_cancels, edge_end_cancels;
  GLAYINLINE_TextEdge content_over, content_under;
  double edge_over, edge_under, margin_over, margin_under; ///< Not rounded to a 26.6 pixel.
  bool has_text_rules;               ///< Whether the next is the box's own; else its parent's.
  GLAYINLINE_TextRules text_rules;
  bool clone;
  bool has_white_space;              ///< Whether the next two are the box's own; else its parent's.
  GLAYINLINE_WhiteSpaceCollapse white_space_collapse;
  bool no_wrap;
  bool no_strut;                     ///< As ::GLAYINLINE_InlineBox::no_strut.
  bool holds_positioned;             ///< As ::GLAYINLINE_InlineBox::holds_positioned.
  unsigned white_space_trim;         ///< As ::GLAYINLINE_InlineBox::white_space_trim.
  GLAYINLINE_WrapBreak wrap_before;  ///< As ::GLAYINLINE_InlineBox::wrap_before.
  GLAYINLINE_WrapBreak wrap_after;   ///< As ::GLAYINLINE_InlineBox::wrap_after.
  GLAYINLINE_WrapInside wrap_inside; ///< As ::GLAYINLINE_InlineBox::wrap_inside.
} LI_InlineBox;

/** @brief What a paragraph is, apart from its text and styles. A zeroed one is valid. */
typedef struct LI_ParagraphOptions {
  GFNT_BidiDirection direction; ///< The base direction, or ::GFNT_BIDI_AUTO.
  GLAYINLINE_Align align;             ///< Where the slack of a short line goes.
  GLAYINLINE_LineBreak line_break;    ///< How eagerly lines break.
  /** The most lines to lay out, or 0 for all of them. Text past them is dropped. */
  size_t max_lines;
  /**
   * UTF-8 (at most 8 characters, copied) set at the end of a line that
   * @p max_lines cut short or that overflows its width, in the style of the text
   * it follows and with that span's first face. NULL puts no mark: the lines are
   * simply cut. It is read only when @p max_lines is not 0.
   */
  const char * ellipsis;
  /**
   * CSS `text-overflow: ellipsis`: every line whose text is wider than its room (a line that cannot break, in `white-space:
   * pre` or `nowrap` or a long word) is cut and ends in the mark, with @p ellipsis as the mark and not only the last line of
   * a @p max_lines. The mark is shaped as for @p max_lines. With no mark, or an unbounded width, nothing is cut. A cut line
   * ends where its visible text does, so its ::GLAYINLINE_Line::end is short of where the next line starts, and the text
   * between is not on any line (CSS hides it as well).
   */
  bool overflow_ellipsis;
  /**
   * The distance between tab stops, from the start of each line, in 26.6
   * pixels; 0 for eight spaces of the first span's first face.
   */
  GFNT_F26Dot6 tab_width;
  GFNT_FontProvider font_provider; ///< Or zeroed for none.
  GLAYINLINE_PresentationProvider presentation_provider; ///< Or zeroed for none.
  GUNI_BreakProvider sa_break_provider;  ///< Or zeroed for none.
  GLAYINLINE_Hyphens hyphens;            ///< What hyphenation is done.
  GLAYINLINE_Hyphenator hyphenator;      ///< Or zeroed for none; read only for ::GLAYINLINE_HYPHENS_AUTO.
  /**
   * CSS `hyphenate-limit-chars`, which limits the points the ::GLAYINLINE_Hyphenator names (soft hyphens are not limited):
   * the fewest characters (grapheme clusters) in a word that may be hyphenated, in front of the hyphen and after it. 0 is no
   * limit, which is how the library behaved before it had them; CSS's `auto` is the user agent's, and a caller that wants
   * Chromium's passes 5, 2 and 2.
   */
  size_t hyphenate_limit_word;
  size_t hyphenate_limit_before; ///< See ::GLAYINLINE_ParagraphOptions::hyphenate_limit_word.
  size_t hyphenate_limit_after;  ///< See ::GLAYINLINE_ParagraphOptions::hyphenate_limit_word.
  GLAYINLINE_Justify justify;            ///< Where a justified line's slack goes.
  /**
   * For ::GLAYINLINE_JUSTIFY_KASHIDA, the part of the slack that goes to the spaces, as 16.16 from 0
   * (all of it to the strokes: the default) to 0x10000 (all of it to the spaces, which is
   * ::GLAYINLINE_JUSTIFY_INTER_WORD). CSS `text-kashida-space` is one minus this. What the strokes
   * cannot take (no word with a place on the line, or a stroke at its longest) goes to the spaces,
   * and what the spaces cannot take (none on the line) to the strokes.
   */
  GFNT_F16Dot16 space_share;
  /**
   * Justify the last line of the paragraph, and a line that ends at a newline, as the others
   * (CSS `text-align-last: justify`). Only with ::GLAYINLINE_ALIGN_JUSTIFY.
   */
  bool justify_last;
  GLAYINLINE_WritingMode writing_mode;   ///< Which way lines run and stack.
  /** How characters sit in a vertical mode; ignored for ::GLAYINLINE_WRITING_HORIZONTAL_TB. */
  GLAYINLINE_TextOrientation text_orientation;
  GLAYINLINE_DominantBaseline dominant_baseline; ///< The block's; ::GLAYINLINE_ParagraphOptions::dominant_baseline.
  /** Include the first span's inline box as a paragraph strut on every line; off by default. */
  bool strut;
  bool removed_space_no_height; ///< As ::GLAYINLINE_ParagraphOptions::removed_space_no_height.
  bool lone_break_height;       ///< As ::GLAYINLINE_ParagraphOptions::lone_break_height.
  double line_height_step; ///< As ::GLAYINLINE_ParagraphOptions::line_height_step, in 26.6 pixels, not rounded.
  /** The strut's own style in place of the first span's, or NULL; copied during creation. */
  const LI_TextStyle * strut_style;
  /** A shift of all the content from the strut: an annotation's own, over spans that carry their own styles. */
  GLAYINLINE_BaselineShift root_shift;
  int32_t root_shift_value;
  double root_shift_exact; ///< As LI_TextStyle::baseline_shift_exact.
  const LI_InlineBox * boxes; ///< Copied during creation.
  size_t box_count;
  size_t block_ellipsis_box;        ///< As the public option.
  size_t block_ellipsis_line_start; ///< As the public option.
  size_t clamp_end;                 ///< As the public option.
  /** Indent the first line in 26.6 pixels; with hanging_indent, indent every later line instead. */
  LI_Part text_indent_part; ///< What @p text_indent leaves out.
  GFNT_F26Dot6 text_indent;
  bool hanging_indent;
  /** The indent applies to the first line and to each line after a forced break, not only the first. */
  bool indent_each_line;
  bool first_line_is_later; ///< As the public option.
  bool last_line_is_earlier; ///< As the public option.
  /** A ::GLAYINLINE_HangingPunctuation bit set, checked. */
  unsigned hanging_punctuation;
  /** Measure tab stops from the container's start edge instead of each line's start. */
  bool tabs_from_container;
  int64_t fit_tolerance; ///< As the public option, in LI_PART_ONE to the step.
  const LI_Annotation * annotations; ///< Optional nested ruby and emphasis descriptors.
  size_t annotation_count;
  GLAYINLINE_AlignLast align_last; ///< CSS `text-align-last`; zero preserves the default `auto` behavior.
  GLAYINLINE_TextGroupAlign text_group_align; ///< As ::GLAYINLINE_ParagraphOptions::text_group_align.
  GFNT_F26Dot6 text_group_space;              ///< As ::GLAYINLINE_ParagraphOptions::text_group_space, in 26.6.
  GLAYINLINE_OverflowWrap overflow_wrap; ///< CSS `overflow-wrap`; zero preserves `normal`.
  GLAYINLINE_WordBreak word_break; ///< CSS `word-break`; zero preserves `normal`.
  GLAYINLINE_WhiteSpaceCollapse white_space_collapse; ///< CSS `white-space-collapse`.
  bool no_wrap; ///< CSS `text-wrap-mode: nowrap`.
  unsigned white_space_trim; ///< As ::GLAYINLINE_ParagraphOptions::white_space_trim.
  unsigned word_space_transform; ///< As ::GLAYINLINE_ParagraphOptions::word_space_transform.
  GLAYINLINE_TextWrapStyle text_wrap_style; ///< CSS `text-wrap-style`; zero selects `auto`.
  GLAYINLINE_TextAutospace text_autospace; ///< CSS `text-autospace`; zero selects spec `normal`.
  GLAYINLINE_TrimStart trim_start;       ///< `text-spacing-trim`, the line-start position.
  GLAYINLINE_TrimAdjacent trim_adjacent; ///< ... the between-pairs position.
  GLAYINLINE_TrimEnd trim_end;           ///< ... the line-end position.
  bool trim_all;                         ///< ... `trim-all`, which takes no position.
  bool text_autospace_replace; ///< CSS `text-autospace: replace`.
  int32_t text_autospace_size; ///< CSS `text-autospace-size` in 16.16 of an ic.
  /**
   * 26.6 units per CSS pixel of the caller's (the public API's scale over the caller's
   * css_px_per_unit; documentation/design.md section 3). What the engine defines in CSS pixels reads it:
   * whole-pixel half-leading, the one-pixel skip-ink clearance, and the Japanese phrase model's 10 px
   * line-width buckets. 0 is 64: the engine's own pixels.
   */
  double caller_scale;
  /**
   * The device pixels in one CSS pixel (GLAYINLINE_ParagraphOptions::device_pixel_ratio), 1 when not given: the grid
   * half-leading is rounded to.
   */
  double device_pixel_ratio;
  /** GLAYINLINE_ParagraphOptions::ruby_em_leading. */
  bool ruby_em_leading;
  /**
   * Internal: the paragraph is a ruby annotation's text, whose forced line breaks are made collapsible segment
   * breaks whatever its white-space (css-ruby-1 "Suppress line breaks"). Never set by a caller.
   */
  bool annotation_text;
  /**
   * Internal: a ruby annotation's text under ruby-align space-between (1) or space-around (2), laid out justified
   * where it is narrower than its base, at `text-justify: ruby` opportunities (::GLAYINLINE_JUSTIFY_RUBY);
   * under space-around one more share is left over, for its container to split between its ends. Never set by a
   * caller.
   */
  unsigned char ruby_spread;
  GLAYINLINE_UnicodeBidi unicode_bidi; ///< As the public option.
  GFNT_F26Dot6 hyphenate_limit_zone;           ///< As the public option, in 26.6.
  GFNT_F16Dot16 hyphenate_limit_zone_fraction; ///< As the public option, in 16.16.
  double (*hyphenate_limit_zone_of)(void * ctx, double width); ///< As the public option.
  void * hyphenate_limit_zone_ctx;
  double units_per_caller; ///< 26.6 units in one caller unit, for @p hyphenate_limit_zone_of.
  size_t hyphenate_limit_lines;                ///< As the public option.
  bool hyphenate_limit_lines_given;            ///< As the public option.
  GLAYINLINE_HyphenateLimitLast hyphenate_limit_last; ///< As the public option.
} LI_ParagraphOptions;

/** @brief The one inline band available to a line at a given block position. */
typedef struct LI_Band {
  GFNT_F26Dot6 start;    ///< Start along the line (x in horizontal text, y in vertical text; may be negative).
  GFNT_F26Dot6 width;    ///< Available length along the line; zero means no room at this position.
  GFNT_F26Dot6 next_top; ///< Next block position with room, or <= top when there is none.
  LI_Part start_part, width_part; ///< What @p start and @p width leave out of the caller's lengths.
} LI_Band;

/**
 * @brief Repeat-safe callback that returns the intersection band over a line's block-axis interval.
 *
 * Layout may query the same or hypothetical positions and heights more than once, in any order,
 * while selecting line breaks. The callback must return the same result and band for the same
 * arguments and must not base its output on invocation count or order. The context and any data it
 * reads must remain valid and unchanged for the duration of layout.
 */
typedef GLAYINLINE_Result (*LI_LineBandFn)(void * ctx, GFNT_F26Dot6 top,
    GFNT_F26Dot6 height, LI_Band * out);

/** @brief Per-line constraint callback and context. */
typedef struct LI_LineConstraint {
  void * ctx;
  LI_LineBandFn band;
} LI_LineConstraint;

/** @brief One free stretch of a line box along the line, in 26.6 pixels (see ::GLAYINLINE_Segment). */
typedef struct LI_Segment {
  GFNT_F26Dot6 start;
  GFNT_F26Dot6 width;
  LI_Part start_part, width_part; ///< As in ::LI_Band.
} LI_Segment;

/** The most segments a line box may have; a flow's own limit is at most this. */
#define LI_SEGMENTS_MAX 4096

/**
 * @brief The free segments of the line box [top, top + height); see ::GLAYINLINE_LineBoxFn.
 *
 * Places and heights across the lines are in steps here and not rounded to them: they are the exact sums of what the
 * caller gave, who compares them with its own.
 */
typedef GLAYINLINE_Result (*LI_BoxFn)(void * ctx, double top, double height, LI_Segment * segments,
    size_t capacity, size_t * count, double * next_top);

/** The engine's form of ::GLAYINLINE_LowerFn. */
typedef GLAYINLINE_Result (*LI_LowerFn)(void * ctx, double top, double height, LI_Room width, double * next_top);

/** The engine's form of ::GLAYINLINE_SnapFn. */
typedef GLAYINLINE_Result (*LI_SnapFn)(void * ctx, double top, double height, double baseline, double * next_top);

/** The engine's form of ::GLAYINLINE_FlowEvent, and of its answer. */
typedef struct LI_FlowEvent {
  GLAYINLINE_FlowEventKind kind;
  size_t anchor;
  double top, height;    ///< Exact, as for ::LI_BoxFn.
  GFNT_F26Dot6 used, room;
  LI_Part used_part, room_part; ///< What they leave out.
  bool leading;
  size_t end;
  size_t box;            ///< LINE_END: how many line boxes the flow has laid.
  bool stop;             ///< Answer: the flow ends after this box.
  bool placed;           ///< Answer.
  double next_top;       ///< Answer; comes in as `top`.
} LI_FlowEvent;

typedef GLAYINLINE_Result (*LI_FlowEventFn)(void * ctx, LI_FlowEvent * event);

/** Where the text flows: the engine's form of ::GLAYINLINE_FlowOptions. */
typedef struct LI_FlowSpec {
  LI_BoxFn boxes;
  LI_LowerFn lower;               ///< Or NULL: ::GLAYINLINE_FlowOptions::lower.
  LI_SnapFn snap;                 ///< Or NULL: ::GLAYINLINE_FlowOptions::snap.
  void * ctx;
  const LI_LineConstraint * band; ///< The one-band callback these boxes come from, or NULL: only then is text-wrap optimised.
  double top;                     ///< The first box's block position, exact.
  size_t start_byte;              ///< The byte the text starts at: 0, the text's length, or the first byte of a unit.
  size_t start_unit;              ///< Resolved from start_byte by the engine.
  size_t end_byte;                ///< The byte the text stops at, 0 for none: the first byte of a unit after the start.
  size_t end_unit;                ///< Resolved from end_byte by the engine: the unit the text stops before, or the unit count.
  const struct LI_Paragraph * compatible; ///< Or NULL: lines end only at bytes that are the start of a unit of this paragraph too.
  size_t line_base;               ///< Lines the calls that this one continues have placed.
  bool stop;                      ///< Text that does not fit is not laid out (else one piece overflows to make progress).
  GFNT_F26Dot6 block_limit;       ///< Stop: no box is tried below this; INT32_MAX for none.
  GFNT_F26Dot6 step;              ///< The search's step; 0 is a quarter of the line box's height.
  uint64_t max_queries;           ///< The callback budget; 0 is the default.
  size_t max_segments;            ///< How many segments a box may have, at most LI_SEGMENTS_MAX.
  GLAYINLINE_FragmentBreak fragment; ///< The break after the region; ::GLAYINLINE_FlowOptions::fragment.
  size_t hyphenated_before;       ///< ::GLAYINLINE_FlowOptions::hyphenated_lines_before.
  const GLAYINLINE_FlowAnchor * anchors; ///< In document order.
  size_t anchor_count;
  LI_FlowEventFn event;           ///< Or NULL; its context is `ctx`.
  const size_t * line_ends;       ///< Or NULL: ::GLAYINLINE_FlowOptions::line_ends.
  size_t line_end_count;
  bool balance_heights;
  GFNT_F26Dot6 container;         ///< ::GLAYINLINE_FlowOptions::container_width; 0 for not given.
} LI_FlowSpec;

/** @brief A point in paragraph coordinates, 26.6 pixels, y down. */
typedef struct LI_FlowPoint {
  GFNT_F26Dot6 x;
  GFNT_F26Dot6 y;
} LI_FlowPoint;

/** @brief One caller-owned exclusion; polygon points remain caller-owned. */
typedef struct LI_Exclusion {
  GLAYINLINE_ExclusionShape shape;
  GLAYINLINE_ExclusionSide side;
  GFNT_F26Dot6 margin; ///< Nonnegative expansion around the shape.
  union {
    LI_Rect rectangle;
    struct { LI_FlowPoint center; GFNT_F26Dot6 radius; } circle;
    struct { const LI_FlowPoint * points; size_t count; } polygon;
  } geometry;
} LI_Exclusion;

/**
 * @brief A caller-owned collection and containing inline interval for horizontal writing.
 *
 * The built-in exclusion callback interprets top/height as y coordinates and start/width as x
 * coordinates. Vertical writing modes should use a custom ::LI_LineBandFn that maps their
 * physical exclusion geometry to the paragraph's inline and block axes.
 */
typedef struct LI_Exclusions {
  const LI_Exclusion * items;
  size_t count;
  GFNT_F26Dot6 start;
  GFNT_F26Dot6 width;
  LI_Part start_part;   ///< What the interval's start leaves out. The shapes themselves are on the grid.
  LI_Part width_part;   ///< And its width.
} LI_Exclusions;

/** @brief A shaped, itemised paragraph. Opaque; free with ::glayinline_engine_paragraph_free(). */
typedef struct LI_Paragraph LI_Paragraph;

#define LI_GLYPH_EXPANDS_BEFORE 1 ///< Justification put a share of the line's room before the glyph.
#define LI_GLYPH_EXPANDS_AFTER 2  ///< It put one after it.

/**
 * @brief One glyph, placed.
 *
 * @p x and @p y are where to draw the glyph's origin (turned about it, for a turned run); the
 * pen is at (@p pen_x, @p pen_y) and moves @p advance after it along the line (the difference is
 * the shaper's offset and, in vertical text, the centring on the line's axis).
 */
typedef struct LI_PlacedGlyph {
  uint32_t glyph;        ///< The glyph ID in the run's face.
  uint32_t cluster;      ///< The byte offset in the text of the first character it stands for.
  GFNT_F26Dot6 pen_x;    ///< The pen position before the glyph: along a horizontal line, else on its axis.
  GFNT_F26Dot6 pen_y;    ///< The pen position's y: the baseline for a horizontal line, the place along a vertical one.
  GFNT_F26Dot6 x;        ///< The glyph origin's x.
  GFNT_F26Dot6 y;        ///< The glyph origin's y; the line's baseline when the font has no offset.
  GFNT_F26Dot6 advance;  ///< How far the pen moves along the line (right, or down); negative for a kern, or spacing past it.
  uint8_t synthetic;     ///< GFNT_SYNTHETIC_SMALL_CAP and GFNT_SYNTHETIC_POSITION, or 0.
  uint8_t marks;         ///< LI_GLYPH_* flags.
  GFNT_F26Dot6 natural_advance; ///< The shaper's advance (a tab's distance to its stop), before any spacing.
  GFNT_F26Dot6 space_before;    ///< Room justification put before it; advance = before + natural + after.
  GFNT_F26Dot6 space_after;     ///< Everything else spacing, trimming and justification added after it.
  LI_Part spacing_part;         ///< How much of @p part is letter and word spacing's, which @p space_after has and not @p natural_advance.
  int64_t part;                 ///< What the grid leaves out of @p advance, in LI_PART_ONE to the step.
} LI_PlacedGlyph;

/** @brief What a glyph of a run whose glyphs were dropped differs from its public one by, in steps (kept_glyphs.c). */
typedef struct LI_GlyphSteps {
  int8_t by[8];
} LI_GlyphSteps;

/** @brief Glyphs of one face, one style and one direction, side by side on a line. */
typedef struct LI_LineRun {
  const GFNT_Face * face;       ///< The face that shaped the glyphs.
  size_t span;                  ///< The index of the span whose style it is.
  size_t face_index;            ///< The face's index in the span's list.
  bool fallback;                ///< True when it is not the span's first face (M8).
  bool ellipsis;                ///< True for the truncation mark, which stands for no text.
  /**
   * True for the hyphen a line that breaks inside a word ends with, which stands for no text. It
   * is U+2010 if the span's first face has it and U+002D if not, set in that face.
   */
  bool hyphen;
  /**
   * True for spaces at the end of the line that hang: they are placed (with no advance where the white
   * space is removed, as collapsible spaces are; U+3000 is not) and left out of the line's extent. A caller that anchors
   * text at its end adds their advances back.
   */
  bool hanging;
  uint8_t level;                ///< The bidirectional level; odd reads right to left.
  GLAYINLINE_Orientation orientation; ///< How its glyphs sit; horizontal in a horizontal paragraph.
  size_t start;                 ///< The first byte of the text it stands for.
  size_t end;                   ///< One past the last.
  const LI_PlacedGlyph * glyphs; ///< In visual order along the line (see ::LI_Line::runs).
  size_t glyph_count;           ///< How many.
  /**
   * Where the run's advance begins along the line, in the paragraph: its left edge, or in
   * vertical text its top edge (the edge with the smaller coordinate, whichever way the line
   * reads).
   */
  GFNT_F26Dot6 pos;
  GFNT_F26Dot6 advance;         ///< The run's length along the line: its width, or its height.
  double exact_ascent, exact_descent; ///< What it reaches over and under its baseline, not rounded.
  double raised_rest;           ///< How much further over its line's baseline it is than its glyphs' pens are placed.
  int64_t part;                 ///< What @p advance leaves out: its glyphs' LI_PlacedGlyph::part, summed.
  bool parted;                  ///< One of them has one.
  GFNT_F26Dot6 edge_before, edge_after; ///< An inline box's room just before and after the run, outside pos and advance.
  int64_t before_part, after_part; ///< What they leave out, in LI_PART_ONE to the step.
  void * object; ///< Caller identity for an inline object; NULL for text. Object pixels are not ink.
  const LI_InlineObject * placed; ///< The object itself, borrowed; NULL for text.
  GFNT_F26Dot6 leader_width; ///< A leader's one copy, or 0.
  GFNT_F26Dot6 leader_pos;
  size_t leader_count;
  GFNT_F2Dot14 small_caps_scale; ///< The scale of the run's synthetic small capitals, or 0.
  GFNT_F2Dot14 position_scale;   ///< The scale of its synthetic sub- and superscripts, or 0.
  const GFNT_Variation * variation; ///< The location its face was shaped at, or NULL.
  GFNT_F26Dot6 size;             ///< The size its face is set at (font-size-adjust's, or the span's).
  GFNT_F26Dot6 ascent, descent;  ///< Its face's at that size, positive (an object's own).
  bool combined;                 ///< A `text-combine-upright` composition.
  GFNT_F2Dot14 combine_scale;    ///< Its glyphs' horizontal scale, or 0.
  /* Once the public layout is made, @p glyphs is NULL where @p kept is not, and these say how to have them back
   * (glayinline_lay_run_glyphs()). Only `marks`, `part` and `spacing_part` are not had back: they are read in making
   * the public layout and by nothing after. */
  const GLAYINLINE_PlacedGlyph * kept; ///< The public layout's glyphs for this run, or NULL.
  double shift_x, shift_y;       ///< How far the public places are from the grid.
  const LI_GlyphSteps * steps;   ///< For each glyph, or NULL when none differs.
} LI_LineRun;

/**
 * @brief An end of a piece of an inline box, by the run it is beside: exact places are known of the runs (object_parts.c).
 */
typedef struct LI_PieceEnd {
  size_t run;      ///< The run's index on the line, or SIZE_MAX on a line of none.
  bool after;      ///< It is told from the run's far end, in the direction the line is laid out in, not from its near one.
  int64_t part;    ///< What the grid leaves out of the edges between that and the end, in LI_PART_ONE to the step.
} LI_PieceEnd;

/** @brief One piece of an inline box on a line, as ::GLAYINLINE_BoxPiece. */
typedef struct LI_BoxPiece {
  size_t box;
  GFNT_F26Dot6 pos, size;
  LI_PieceEnd low, high;   ///< Its two ends in the direction the line is laid out in.
  bool start_edge, end_edge;
  GFNT_F26Dot6 hung_low, hung_high;   ///< How much of it at either end is a mark that hangs.
  GFNT_F26Dot6 baseline;
  double raised_rest;      ///< As ::LI_LineRun::raised_rest.
  double ascent, descent;  ///< Its content area over and under its baseline, not rounded.
} LI_BoxPiece;

/** @brief One positioned annotation on a line, with ordinary runs for painting. */
/** @brief One of the annotations a merged one was made from, as ::GLAYINLINE_AnnotationPart. */
typedef struct LI_AnnotationPart {
  size_t annotation_index;
  size_t base_start, base_end;
  LI_Rect box;
  size_t box_first, box_count;
} LI_AnnotationPart;

typedef struct LI_LineAnnotation {
  size_t base_start; ///< Base byte range; for children, offsets are in the parent annotation text.
  size_t base_end;
  LI_Rect box; ///< Physical bounds of the ruby text or emphasis mark.
  const LI_LineRun * runs;
  size_t run_count;
  GLAYINLINE_AnnotationKind kind;
  GLAYINLINE_AnnotationPosition position;
  size_t annotation_index; ///< Index in the descriptor list for this paragraph (or parent track).
  bool vertical;           ///< As the public field.
  const struct LI_LineAnnotation * children; ///< Nested annotation tracks, in descriptor order.
  size_t child_count;
  const LI_AnnotationPart * parts; ///< As the public field.
  size_t part_count;
  const LI_BoxPiece * boxes; ///< Pieces of the annotation's own inline boxes, as the public field.
  size_t box_count;
  /* Internal, for ::glayinline_layout_annotation_anchor(): the bytes of the annotation's text laid out here, where
   * that text runs along the line (an x, or a y in a column), and its direction. */
  size_t text_lo, text_hi;
  GFNT_F26Dot6 along, extent;
  /* Across the line, toward the greater coordinate, what the grid leaves out: of where @p box begins, of its thickness, and
   * of where the text stands. An inter-character column's are those down its base. */
  double box_rest, thickness_rest, text_rest;
  /* Under ruby-align: space-around, the room its column has before and after that text along the line. */
  GFNT_F26Dot6 lead, trail;
  bool rtl;
} LI_LineAnnotation;

/**
 * @brief One line of a laid-out paragraph: a row, or in vertical text a column.
 *
 * Positions are physical. "Along the line" is x for a row and y for a column; the line box is
 * the rectangle of the line's whole thickness, which is as long as the paragraph is.
 */
typedef struct LI_Line {
  size_t start;           ///< The first byte of the text on it.
  size_t end;             ///< One past the last, including a newline that ended it.
  /**
   * In visual order from the side the line begins on: left to right in a row, top to bottom in a
   * column (bottom to top for ::GLAYINLINE_WRITING_SIDEWAYS_LR, whose lines read upward).
   */
  const LI_LineRun * runs;
  size_t run_count;       ///< How many.
  /**
   * Where the line's text begins along the line (its left edge, or its top edge), after
   * alignment.
   */
  GFNT_F26Dot6 offset;
  GFNT_F26Dot6 extent;    ///< The text's length along the line, not counting spaces that hang off the end.
  LI_Rect box;          ///< The line box.
  /**
   * The baseline: the y of the alphabetic baseline of a row; the x of the central axis of a
   * column, on which its upright glyphs are centred.
   */
  GFNT_F26Dot6 baseline;
  /**
   * Above the baseline, the greatest of its runs' faces; in a column half the thickness, on
   * either side of the central axis.
   */
  GFNT_F26Dot6 ascent;
  GFNT_F26Dot6 descent;   ///< Below it, positive.
  /** The ascent and descent without what annotations add to them: the text's own, for selection. */
  GFNT_F26Dot6 text_ascent, text_descent;
  /**
   * What the line box's edges are further from its baseline than the grid has them: @p ascent and @p descent, and with
   * the line gap's halves the whole box.
   */
  double ascent_rest, descent_rest, over_rest, under_rest;
  double annotation_over, annotation_under; ///< As ::GLAYINLINE_Line::annotation_over, not rounded.
  double top_rest;        ///< How much further than the grid has it the line box begins.
  bool truncated;         ///< True when text was cut from its end and a mark may follow.
  bool justified;         ///< True when its spaces were widened to fill the room.
  size_t box_index;       ///< The line box it is in (lines in one box share a block position and thickness).
  size_t segment;         ///< Its segment's index in the box, in the order the segments lie along the line.
  bool last;              ///< The paragraph's last line, or one that ends at a forced break.
  GFNT_F26Dot6 remaining; ///< As ::GLAYINLINE_Line::remaining.
  GFNT_F26Dot6 natural;   ///< Its content's length before justification, without what hangs.
  bool filled;            ///< Spaces before a forced break fill the rest of its room, and hang beyond it.
  GFNT_F26Dot6 group_pad; ///< The group alignment's padding it takes in all, set where it is justified.
  bool rtl;               ///< Its inline base direction is right to left.
  GFNT_F26Dot6 tab_origin; ///< Where its tab stops are counted from, before its start.
  LI_Rect ink;          ///< The box of the glyphs' outlines; all zero for a line with no ink.
  const LI_LineAnnotation * annotations; ///< Ruby and emphasis tracks, in source order.
  size_t annotation_count;
  const LI_BoxPiece * boxes; ///< Pieces of inline boxes; allocated per line.
  size_t box_count;
  /* Internal, for what the grid leaves out along a line with an inline object. */
  int64_t empty_part;                 ///< What @p extent does, on a line of nothing but empty boxes.
  int64_t column_part;                ///< What the place of the line's column leaves out.
  LI_Part start_part;                 ///< What the start of the line's band does.
  LI_Part width_part;                 ///< What its width does.
  LI_Part indent_part;                ///< What the indent taken off that band does.
  uint8_t align_halves;               ///< The halves of the line's spare room that are before it: 0, 1 or 2.
  bool unbounded;                     ///< The room is that of the widest line.
  GFNT_F26Dot6 share, share_rest;     ///< Justification's share for each expansion, and how many take a step more.
  size_t share_count;                 ///< The shares the room was divided into.
} LI_Line;

/** What @p line reaches over its baseline, not rounded. */
static inline double glayinline_lay_line_over(const LI_Line * line) {
  return (double)line->ascent + line->ascent_rest;
}

/** What it reaches under it. */
static inline double glayinline_lay_line_under(const LI_Line * line) {
  return (double)line->descent + line->descent_rest;
}

/**
 * What it reaches over its baseline without what annotations add: what `vertical-align` puts at an edge of the line is at the edge
 * of this, for "any alignment ... and line-height calculations are performed using only the ruby base container" (CSS Ruby 1, 3.6).
 */
static inline double glayinline_lay_aligned_over(const LI_Line * line) {
  return glayinline_lay_line_over(line) - line->annotation_over;
}

/** What it reaches under it without them. */
static inline double glayinline_lay_aligned_under(const LI_Line * line) {
  return glayinline_lay_line_under(line) - line->annotation_under;
}

/** @brief A paragraph laid out at one width. Free with ::glayinline_engine_layout_free(). */
typedef struct LI_Layout {
  LI_Line * lines;     ///< The lines in reading order: top to bottom, or by writing mode.
  size_t line_count;     ///< How many; at least one.
  GLAYINLINE_WritingMode writing_mode; ///< What the paragraph was made with.
  GLAYINLINE_TextOrientation text_orientation; ///< What the paragraph was made with.
  GLAYINLINE_DominantBaseline dominant_baseline; ///< The paragraph's, resolved.
  double dominant_baseline_height; ///< Its height above the origin of the root's glyphs.
  /**
   * The typographic box. For a row layout the width is the room laid out to (or the widest line
   * when unbounded) and the height the lines stacked. For a column layout the height is the room
   * (or the longest line) and the width the columns side by side.
   */
  GFNT_F26Dot6 width;
  GFNT_F26Dot6 height;
  int64_t width_part;    ///< What the room leaves out: of the width, or of the height where lines are columns.
  bool truncated;        ///< True when text was dropped by the line limit or the width.
  size_t next_byte;      ///< Where the text goes on after the last line; its length when all of it was laid out.
  bool stopped_by_budget; ///< The search for room used its whole budget before the text was placed.
  bool clamped;          ///< Lines past the end of the range across them were put at it.
  /**
   * The ink box: the union of the lines' ink, from the glyphs' outline bounds at
   * their placed positions. It differs from the typographic box (width by
   * height) for nearly every text. All zero when nothing has ink.
   */
  LI_Rect ink;
  const GLAYINLINE_Allocator * allocator; ///< What the arrays came from.
  void * storage_;       ///< Internal: the runs and glyphs.
  const void * paragraph_; ///< Internal identity used by paragraph-bound geometry helpers.
  double glyph_scale;    ///< Grid steps to one of the public layout's units, for runs with LI_LineRun::kept.
} LI_Layout;

/** Let go of the glyphs of @p engine that @p out, the public layout made from it at @p scale, holds (kept_glyphs.c).
 *  False when there is no memory, and then nothing has changed. */
bool glayinline_lay_drop_glyphs(LI_Layout * engine, const GLAYINLINE_Layout * out, double scale);

/** Memory for one run's glyphs at a time, starting zeroed. */
typedef struct LI_GlyphBuffer {
  LI_PlacedGlyph * glyphs;
  size_t capacity;
} LI_GlyphBuffer;

/** @p run's glyphs in @p glyphs: its own, or had back into @p buffer, where the next call replaces them. False when there
 *  is no memory. */
bool glayinline_lay_run_glyphs(const LI_Layout * engine, const LI_LineRun * run, LI_GlyphBuffer * buffer,
    const LI_PlacedGlyph ** glyphs);
void glayinline_lay_glyph_buffer_free(const LI_Layout * engine, LI_GlyphBuffer * buffer);

/** @brief One continuous visible piece of a text-decoration line. */
typedef struct LI_DecorationSegment {
  size_t line; ///< Index in the source layout.
  LI_Rect box; ///< Physical rectangle in 26.6 pixels.
} LI_DecorationSegment;

/** @brief Result of ::glayinline_engine_paragraph_decoration_layout(). */
typedef struct LI_DecorationLayout {
  const LI_DecorationSegment * segments;
  size_t segment_count;
  const GLAYINLINE_Allocator * allocator;
  const void * storage_;
} LI_DecorationLayout;

/** @brief Constraints for laying a paragraph into a fixed set of equal columns. */
typedef struct LI_ColumnOptions {
  GFNT_F26Dot6 inline_size; ///< Width in horizontal writing; height in vertical writing.
  GFNT_F26Dot6 inline_gap; ///< Gap between columns, zero when omitted.
  LI_Part inline_size_part, inline_gap_part; ///< What they leave out.
  GFNT_F26Dot6 block_extent; ///< Height in horizontal writing; width in vertical writing.
  size_t count; ///< Number of columns.
  GLAYINLINE_ColumnFill fill; ///< Zero selects balanced filling, the CSS initial value.
  GLAYINLINE_ColumnOverflow overflow; ///< Zero guarantees progress through over-tall lines.
  uint32_t orphans; ///< Minimum lines before a break; zero selects the CSS initial value, 2.
  uint32_t widows; ///< Minimum lines after a break; zero selects the CSS initial value, 2.
} LI_ColumnOptions;

/** @brief A paragraph placed into columns. Free with ::glayinline_engine_column_layout_free(). */
typedef struct LI_ColumnLayout {
  LI_Layout layout; ///< All placed lines in reading order, in physical column positions.
  size_t column_count;
  /** `column_count + 1` indexes into layout.lines; horizontal RTL starts at the rightmost column. */
  const size_t * column_line_starts;
  size_t next_byte; ///< Resume offset, or the paragraph length when complete.
  bool complete; ///< True when all paragraph text fits in the requested columns.
  void * storage_; ///< Internal: column_line_starts allocation.
} LI_ColumnLayout;

/**
 * @brief Itemise and shape a paragraph.
 *
 * @param text UTF-8. An ill-formed sequence is one U+FFFD.
 * @param length Its length in bytes.
 * @param spans The spans, which tile the text; at least one, whatever the length.
 * @param span_count How many.
 * @param options Or NULL for a zeroed one.
 * @param allocator Or NULL for the default. The paragraph keeps the pointer.
 * @param out Receives the paragraph; written only on success.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GLAYINLINE_OK; ::GLAYINLINE_ERR_INVALID for a NULL argument, spans that do not tile
 *   the text or end inside a character, or a style with no face or no size; the
 *   errors of ::gfnt_faces_shape(); ::GLAYINLINE_ERR_LIMIT for a text longer than
 *   the bidirectional algorithm takes; ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_create(const char * text, size_t length,
    const LI_TextSpan * spans, size_t span_count,
    const LI_ParagraphOptions * options, const GLAYINLINE_Allocator * allocator,
    LI_Paragraph ** out, GLAYINLINE_Error * error);

/** @brief Release a paragraph. NULL is harmless. */
GLAYINLINE_INTERNAL_API void glayinline_engine_paragraph_free(LI_Paragraph * paragraph);

/**
 * @brief Break the paragraph into lines no wider than a width, and place them.
 *
 * Lines break at UAX #14 opportunities, greedily, and at the hyphenation points the paragraph
 * has (soft hyphens, and a ::GLAYINLINE_Hyphenator's), where the hyphen counts toward the width. A line
 * whose first unbreakable stretch is wider than the width overflows rather than splitting a word
 * where it has no point to split it at.
 * Spaces at the end of a line hang: they are placed but not counted in the
 * line's width. The paragraph is not changed and can be laid out again.
 *
 * @param width The room along the lines in 26.6 pixels (their width; their height in vertical
 *   text), or ::LI_LAYOUT_UNBOUNDED.
 * @param width_part What @p width leaves out; lines with an inline object are held to it.
 * @param out Receives the layout; written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID, ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_layout(const LI_Paragraph * paragraph,
    GFNT_F26Dot6 width, LI_Part width_part, LI_Layout * out, GLAYINLINE_Error * error);

/**
 * @brief Resolve one CSS text-decoration line to physical rectangles over an existing layout.
 *
 * The byte range identifies the decorating inline's contents. The caller supplies the already
 * resolved cross-axis offset and positive thickness; CSS cascade, style/color painting and
 * automatic offset selection remain with the caller. Leading and trailing line spaces are not
 * decorated. `auto` and `all` interrupt underlines and overlines at glyph ink; line-through is
 * always continuous as specified by CSS. In this API, `auto` follows the pinned browser behavior
 * and uses the same conservative ink gaps as `all`.
 * Any overlap with a typographic character unit decorates the whole shaped unit. Spaces between
 * visible text units are included when selected; leading and trailing line spaces are omitted.
 *
 * @param paragraph Paragraph that produced @p layout.
 * @param layout Its completed line layout, including a column or flow layout if applicable.
 * @param start First decorated text byte; must be a UTF-8 boundary.
 * @param end One past the last decorated text byte; must be a UTF-8 boundary.
 * @param line Decoration kind.
 * @param offset Signed physical cross-axis offset from the line baseline (y in horizontal text,
 *   x in vertical text).
 * @param thickness Positive line thickness in 26.6 pixels.
 * @param skip_ink Glyph interruption policy.
 * @param out Receives owned geometry; it must be zero-initialised or previously freed, then freed
 *   with ::glayinline_engine_decoration_layout_free().
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID for mismatched inputs or bad values, ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_decoration_layout(const LI_Paragraph * paragraph,
    const LI_Layout * layout, size_t start, size_t end, GLAYINLINE_DecorationLine line,
    GFNT_F26Dot6 offset, GFNT_F26Dot6 thickness, GLAYINLINE_DecorationSkipInk skip_ink,
    LI_DecorationLayout * out, GLAYINLINE_Error * error);

/** @brief Free decoration geometry. NULL or a zeroed result is harmless. */
GLAYINLINE_INTERNAL_API void glayinline_engine_decoration_layout_free(LI_DecorationLayout * layout);

/**
 * @brief Lay out a paragraph across a fixed set of equal columns.
 *
 * Lines are first broken at @p inline_size, then assigned to columns whose block extent is
 * @p block_extent and separated by @p inline_gap (zero by default). In vertical writing, line
 * boxes keep their block-axis progression and are aligned to the requested block extent.
 * BALANCE (the zero/default
 * value) minimizes the maximum column height when all text fits; AUTO fills columns sequentially.
 * `orphans` and `widows` default to two. If a line is taller than an empty column and would be
 * placed in the result, the default places it and overflows to guarantee progress; the ERROR
 * policy returns ::GLAYINLINE_ERR_LIMIT. The output layout uses physical coordinates and reports each
 * column's line range in `column_line_starts`; `next_byte` resumes incomplete output. A
 * `max_lines` paragraph is accepted if it is not truncated; a truncated layout is rejected
 * because it cannot provide a continuation offset.
 * @param out Receives the result; written only on success.
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID for invalid options or truncated input,
 *   ::GLAYINLINE_ERR_LIMIT for an over-tall placed line under the ERROR policy, or
 *   ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_layout_columns(const LI_Paragraph * paragraph,
    const LI_ColumnOptions * options, LI_ColumnLayout * out, GLAYINLINE_Error * error);

/** @brief Release a column layout; a zeroed one, or one already freed, is harmless. */
GLAYINLINE_INTERNAL_API void glayinline_engine_column_layout_free(LI_ColumnLayout * layout);

/**
 * @brief Lay out a paragraph against a callback-provided band for each line.
 *
 * The callback is called first with height 0, then with the measured line height. If the
 * intersection changes, the line is broken and measured again. The callback must meet the
 * repeat-safe contract of ::LI_LineBandFn. The initial forward pass has a total budget of
 * 2 * unit_count + 16 callback queries to stabilize measured line bands. Text-wrap optimization
 * can make additional speculative queries for hypothetical ranges and heights; its candidate
 * search is bounded and falls back to the greedy breaks when that budget is exhausted. When the
 * first unbreakable stretch does not fit, a later next_top moves the line down; without a later
 * position it overflows, matching
 * ::glayinline_engine_paragraph_layout(). A zero-width band with no next_top also overflows one stretch to
 * ensure progress. Errors from the initial forward-pass queries propagate; errors or invalid bands
 * from hypothetical optimization queries make those candidates unavailable. Negative starts are
 * allowed; widths must be nonnegative and the band end must fit in the 26.6 coordinate range.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_layout_flow(const LI_Paragraph * paragraph,
    const LI_LineConstraint * constraint, LI_Layout * out, GLAYINLINE_Error * error);

/** @brief Lay a paragraph out into line boxes of segments, from a unit, stopping where the text does not fit. */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_layout_boxes(const LI_Paragraph * paragraph,
    const LI_FlowSpec * spec, LI_Layout * out, GLAYINLINE_Error * error);

/** @brief Whether nothing is before any of the anchors on the paragraph's first line. */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_flow_anchors_lead(const LI_Paragraph * paragraph,
    const GLAYINLINE_FlowAnchor * anchors, size_t count, bool * lead, GLAYINLINE_Error * error);

/** @brief Callback for a ::LI_Exclusions value, usable in a line constraint. */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_exclusions_band(void * ctx, GFNT_F26Dot6 top,
    GFNT_F26Dot6 height, LI_Band * out);

/** @brief Release a layout. A zeroed one, or one already freed, is harmless. */
GLAYINLINE_INTERNAL_API void glayinline_engine_layout_free(LI_Layout * layout);

/**
 * @brief The narrowest width the paragraph can be laid out to without a line
 *   being wider than the width: its widest unbreakable stretch.
 *
 * Spaces that would hang at a break are not counted. It is what CSS calls the
 * min-content width, and no line of any layout is wider than it unless the
 * line holds one such stretch.
 *
 * @param out Receives the width in 26.6 pixels. Written only on success.
 * @param part Receives what the width leaves out, or NULL.
 * @return ::GLAYINLINE_OK or ::GLAYINLINE_ERR_INVALID.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_min_content(const LI_Paragraph * paragraph,
    GFNT_F26Dot6 * out, LI_Part * part);

/**
 * @brief The width of the widest line when only newline characters break: the
 *   max-content width. A layout to any narrower width is no wider than this.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_paragraph_max_content(const LI_Paragraph * paragraph,
    GFNT_F26Dot6 * out, LI_Part * part);

/**
 * @brief Where a caret is drawn: a bar across the line's thickness.
 *
 * In a row it is a vertical bar at @p x from @p y down @p length; in a column it is a horizontal
 * bar at @p y from @p x across @p length.
 */
typedef struct LI_Caret {
  size_t line;          ///< The line.
  GFNT_F26Dot6 x;       ///< The bar's x (its left end, for a horizontal bar).
  GFNT_F26Dot6 y;       ///< The bar's y (its top end, for a vertical bar).
  GFNT_F26Dot6 length;  ///< The line's thickness.
  bool horizontal;      ///< True in a column layout.
} LI_Caret;

/**
 * @brief The byte offset nearest a point.
 *
 * The line is the one whose box holds @p y (the first or last for a point above
 * or below them); in it the offset is the nearer edge of the character under
 * @p x, or the end of the line for a point past it. Characters inside a ligature
 * are told apart: the glyph is divided at the font's `GDEF` ligature carets when
 * it has one per component, and evenly when not. A newline is never a place to
 * land after.
 *
 * @param paragraph The paragraph @p layout was made from.
 * @param layout The layout.
 * @param out Receives the result. Written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID, ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_layout_hit_test(const LI_Paragraph * paragraph,
    const LI_Layout * layout, GFNT_F26Dot6 x, GFNT_F26Dot6 y, GLAYINLINE_Hit * out);

/**
 * @brief Where the caret for a byte offset is.
 *
 * @param offset A byte offset; one past the end gives the end of the text, and
 *   one inside a character the character's start.
 * @param affinity Which side of the offset the caret is attached to, where it
 *   has two places.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_layout_caret(const LI_Paragraph * paragraph,
    const LI_Layout * layout, size_t offset, GLAYINLINE_Affinity affinity,
    LI_Caret * out);

/** @brief Where an out-of-flow box at a place in the text stands. */
typedef struct LI_Anchor {
  size_t line;
  GFNT_F26Dot6 position; ///< Along the line: x in a row, y in a column.
  bool rtl;
  bool shown;
  LI_Rect box;   ///< The line's box, or the annotation track's.
  bool vertical; ///< @p position is a y.
} LI_Anchor;

/** As ::glayinline_layout_anchors(): @p give is called with the answer of each, in their order. */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_layout_anchors(const LI_Paragraph * paragraph,
    const LI_Layout * layout, const GLAYINLINE_FlowAnchor * anchors, size_t count,
    void (*give)(void * ctx, size_t index, const LI_Anchor * anchor), void * ctx);

/** As ::glayinline_layout_annotation_anchor(). */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_layout_annotation_anchor(const LI_Paragraph * paragraph,
    const LI_Layout * layout, const size_t * path, size_t depth, size_t offset, size_t box, size_t boxes_before,
    LI_Anchor * out);

/**
 * @brief The rectangles that cover a range of the text, for a selection.
 *
 * One range gives several rectangles when it spans lines, and also when
 * right-to-left text puts part of it on one side of a left-to-right run and part
 * on the other. Rectangles that touch are merged. Each is as thick as the text it
 * covers, as a DOM Range's is: the ascent and descent of the line's text, without the
 * line gap and without ruby or emphasis tracks, so it sits inside the line box and is
 * usually thinner than it.
 *
 * @param start The first byte of the range.
 * @param end One past the last; a range with @p end not after @p start is empty.
 * @param out Receives the rectangles, or is NULL to count only.
 * @param capacity How many @p out holds.
 * @param count Receives how many there are, which may be more than @p capacity.
 */
/** The `text-fit` line scaling factors of a layout; see ::glayinline_layout_text_fit(). Mode and scope are the public enums' values. */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_text_fit(const LI_Paragraph * paragraph, const LI_Layout * layout,
    unsigned mode, unsigned scope, double limit, double * out, size_t capacity, size_t * count);
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_layout_box_rects(const LI_Paragraph * paragraph,
    const LI_Layout * layout, size_t start, size_t end, bool stretch, GFNT_F26Dot6 over, GFNT_F26Dot6 under,
    LI_Rect * out, size_t capacity, size_t * count);
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_layout_range_rects(const LI_Paragraph * paragraph,
    const LI_Layout * layout, size_t start, size_t end, LI_Rect * out,
    size_t capacity, size_t * count);
/**
 * The engine's paragraph behind a public one, and the scale it was laid out at (26.6 units per caller
 * unit), for the tests that hold the conversion to what the engine does.
 */
GLAYINLINE_INTERNAL_API const LI_Paragraph * glayinline_engine_of(const GLAYINLINE_Paragraph * paragraph,
    double * scale);
/**
 * The bytes a first line may stop at when the text is balanced: the break opportunities of @p first up to @p greedy_stop
 * that @p ordinary starts a unit at, the @p capacity nearest to it, ascending. *decided is true when there is no
 * choice to make (the ordinary paragraph is not balanced, the greedy stop ends the text, or only
 * one byte is possible).
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_engine_first_line_candidates(const LI_Paragraph * first,
    const LI_Paragraph * ordinary, size_t greedy_stop, size_t * out, size_t capacity, size_t * count, bool * decided,
    GLAYINLINE_Error * error);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLAYINLINE_ENGINE_H
