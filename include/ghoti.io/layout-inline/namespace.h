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
 * @file namespace.h
 *
 * Maps every public name of this library into its version namespace.
 *
 * Kept in one file rather than beside each declaration: a type rename has to
 * be in effect before any struct tag that uses the name, and an internal
 * header may define such a tag without including the public header that
 * declares the typedef.
 *
 * `make check-symbols` fails if an exported symbol is missing from this list.
 */

#ifndef GHOTI_IO_GLAYINLINE_NAMESPACE_H
#define GHOTI_IO_GLAYINLINE_NAMESPACE_H

#include <ghoti.io/layout-inline/libver.h>

/// @cond HIDDEN_SYMBOLS

/* Public types. */
#define GLAYINLINE_Allocator GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Allocator)
#define GLAYINLINE_Result GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Result)

#define GLAYINLINE_Affinity GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Affinity)
#define GLAYINLINE_Align GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Align)
#define GLAYINLINE_Alignment GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Alignment)
#define GLAYINLINE_BaselineShift GHOTIIO_LAYOUT_INLINE(GLAYINLINE_BaselineShift)
#define GLAYINLINE_AlignLast GHOTIIO_LAYOUT_INLINE(GLAYINLINE_AlignLast)
#define GLAYINLINE_Annotation GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Annotation)
#define GLAYINLINE_AnnotationAlign                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_AnnotationAlign)
#define GLAYINLINE_AnnotationKind                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_AnnotationKind)
#define GLAYINLINE_AnnotationPosition                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_AnnotationPosition)
#define GLAYINLINE_Band GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Band)
#define GLAYINLINE_Caret GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Caret)
#define GLAYINLINE_CaseTailoring GHOTIIO_LAYOUT_INLINE(GLAYINLINE_CaseTailoring)
#define GLAYINLINE_ColumnFill GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ColumnFill)
#define GLAYINLINE_ColumnLayout GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ColumnLayout)
#define GLAYINLINE_ColumnOptions GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ColumnOptions)
#define GLAYINLINE_ColumnOverflow                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ColumnOverflow)
#define GLAYINLINE_ContentLanguage                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ContentLanguage)
#define GLAYINLINE_DecorationLayout                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_DecorationLayout)
#define GLAYINLINE_DecorationLine                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_DecorationLine)
#define GLAYINLINE_DecorationSegment                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_DecorationSegment)
#define GLAYINLINE_DecorationSkipInk                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_DecorationSkipInk)
#define GLAYINLINE_EmphasisMarkKind                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_EmphasisMarkKind)
#define GLAYINLINE_EmphasisSkip GHOTIIO_LAYOUT_INLINE(GLAYINLINE_EmphasisSkip)
#define GLAYINLINE_Error GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Error)
#define GLAYINLINE_Exclusion GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Exclusion)
#define GLAYINLINE_ExclusionShape                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ExclusionShape)
#define GLAYINLINE_ExclusionSide GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ExclusionSide)
#define GLAYINLINE_Exclusions GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Exclusions)
#define GLAYINLINE_FlowPoint GHOTIIO_LAYOUT_INLINE(GLAYINLINE_FlowPoint)
#define GLAYINLINE_Hit GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Hit)
#define GLAYINLINE_Hyphenator GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Hyphenator)
#define GLAYINLINE_Hyphens GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Hyphens)
#define GLAYINLINE_InlineBox GHOTIIO_LAYOUT_INLINE(GLAYINLINE_InlineBox)
#define GLAYINLINE_InlineObject GHOTIIO_LAYOUT_INLINE(GLAYINLINE_InlineObject)
#define GLAYINLINE_Justify GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Justify)
#define GLAYINLINE_Layout GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Layout)
#define GLAYINLINE_Line GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Line)
#define GLAYINLINE_LineAnnotation                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineAnnotation)
#define GLAYINLINE_LineBandFn GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineBandFn)
#define GLAYINLINE_Segment GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Segment)
#define GLAYINLINE_Shape GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Shape)
#define GLAYINLINE_ShapeRegion GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ShapeRegion)
#define GLAYINLINE_ShapeOptions GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ShapeOptions)
#define GLAYINLINE_LineBoxFn GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineBoxFn)
#define GLAYINLINE_FlowPolicy GHOTIIO_LAYOUT_INLINE(GLAYINLINE_FlowPolicy)
#define GLAYINLINE_FlowOptions GHOTIIO_LAYOUT_INLINE(GLAYINLINE_FlowOptions)
#define GLAYINLINE_LineBreak GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineBreak)
#define GLAYINLINE_LineConstraint                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineConstraint)
#define GLAYINLINE_LineHeight GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineHeight)
#define GLAYINLINE_LineHeightKind                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineHeightKind)
#define GLAYINLINE_LineRun GHOTIIO_LAYOUT_INLINE(GLAYINLINE_LineRun)
#define GLAYINLINE_Orientation GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Orientation)
#define GLAYINLINE_OverflowWrap GHOTIIO_LAYOUT_INLINE(GLAYINLINE_OverflowWrap)
#define GLAYINLINE_Paragraph GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Paragraph)
#define GLAYINLINE_ParagraphOptions                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_ParagraphOptions)
#define GLAYINLINE_PlacedGlyph GHOTIIO_LAYOUT_INLINE(GLAYINLINE_PlacedGlyph)
#define GLAYINLINE_Rect GHOTIIO_LAYOUT_INLINE(GLAYINLINE_Rect)
#define GLAYINLINE_RubyOverhang GHOTIIO_LAYOUT_INLINE(GLAYINLINE_RubyOverhang)
#define GLAYINLINE_TextAutospace GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextAutospace)
#define GLAYINLINE_TextOrientation                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextOrientation)
#define GLAYINLINE_TextSpacingTrim                                                                \
  GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextSpacingTrim)
#define GLAYINLINE_TextSpan GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextSpan)
#define GLAYINLINE_TextStyle GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextStyle)
#define GLAYINLINE_TextTransform GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextTransform)
#define GLAYINLINE_TextWrapStyle GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextWrapStyle)
#define GLAYINLINE_WhiteSpaceCollapse GHOTIIO_LAYOUT_INLINE(GLAYINLINE_WhiteSpaceCollapse)
#define GLAYINLINE_WordBreak GHOTIIO_LAYOUT_INLINE(GLAYINLINE_WordBreak)
#define GLAYINLINE_WritingMode GHOTIIO_LAYOUT_INLINE(GLAYINLINE_WritingMode)

/* Public functions. */
#define glayinline_allocator_default                                           \
  GHOTIIO_LAYOUT_INLINE(glayinline_allocator_default)
#define glayinline_face_height GHOTIIO_LAYOUT_INLINE(glayinline_face_height)
#define glayinline_face_size GHOTIIO_LAYOUT_INLINE(glayinline_face_size)
#define glayinline_first_font_size GHOTIIO_LAYOUT_INLINE(glayinline_first_font_size)
#define glayinline_result_string GHOTIIO_LAYOUT_INLINE(glayinline_result_string)
#define glayinline_version_number                                              \
  GHOTIIO_LAYOUT_INLINE(glayinline_version_number)
#define glayinline_version_string                                              \
  GHOTIIO_LAYOUT_INLINE(glayinline_version_string)

#define glayinline_column_layout_free                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_column_layout_free)
#define glayinline_decoration_layout_free                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_decoration_layout_free)
#define glayinline_emphasis_marks_unit                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_emphasis_marks_unit)
#define glayinline_emphasis_marks_unit_skipping GHOTIIO_LAYOUT_INLINE(glayinline_emphasis_marks_unit_skipping)
#define glayinline_segment_break_removed GHOTIIO_LAYOUT_INLINE(glayinline_segment_break_removed)
#define glayinline_space_discarding GHOTIIO_LAYOUT_INLINE(glayinline_space_discarding)
#define glayinline_first_letter GHOTIIO_LAYOUT_INLINE(glayinline_first_letter)
#define glayinline_error_clear GHOTIIO_LAYOUT_INLINE(glayinline_error_clear)
#define glayinline_error_dump GHOTIIO_LAYOUT_INLINE(glayinline_error_dump)
#define glayinline_error_set GHOTIIO_LAYOUT_INLINE(glayinline_error_set)
#define glayinline_exclusions_band                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_exclusions_band)
#define glayinline_lay_add_line_annotations                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_add_line_annotations)
#define glayinline_lay_align_lines                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_align_lines)
#define glayinline_lay_annotation_byte_cp                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_annotation_byte_cp)
#define glayinline_lay_annotation_tree_valid                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_annotation_tree_valid)
#define glayinline_lay_autospace_base_cp                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_autospace_base_cp)
#define glayinline_lay_autospace_boundary                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_autospace_boundary)
#define glayinline_lay_break_lines_balanced                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_break_lines_balanced)
#define glayinline_lay_break_one_line                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_break_one_line)
#define glayinline_lay_break_one_line_to                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_break_one_line_to)
#define glayinline_lay_char_orientation                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_char_orientation)
#define glayinline_lay_create_annotations                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_create_annotations)
#define glayinline_lay_css_collapsible_space                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_css_collapsible_space)
#define glayinline_lay_css_segment_break                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_css_segment_break)
#define glayinline_lay_eff_width GHOTIIO_LAYOUT_INLINE(glayinline_lay_eff_width)
#define glayinline_lay_eff_width_at                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_eff_width_at)
#define glayinline_lay_emoji_participates                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_emoji_participates)
#define glayinline_lay_emoji_selector                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_emoji_selector)
#define glayinline_lay_error_font                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_error_font)
#define glayinline_lay_error_nested                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_error_nested)
#define glayinline_lay_face_is_color                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_face_is_color)
#define glayinline_lay_face_maps GHOTIIO_LAYOUT_INLINE(glayinline_lay_face_maps)
#define glayinline_lay_faces_mixed                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_faces_mixed)
#define glayinline_lay_find_kashida                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_find_kashida)
#define glayinline_lay_flow_avoid_short_last_line                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_flow_avoid_short_last_line)
#define glayinline_lay_flow_wrap_optimize                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_flow_wrap_optimize)
#define glayinline_lay_free_line_annotation_tree                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_free_line_annotation_tree)
#define glayinline_lay_glyph_ink GHOTIIO_LAYOUT_INLINE(glayinline_lay_glyph_ink)
#define glayinline_lay_hangs GHOTIIO_LAYOUT_INLINE(glayinline_lay_hangs)
#define glayinline_lay_hyphen_orientation                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_hyphen_orientation)
#define glayinline_lay_indent_band                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_indent_band)
#define glayinline_lay_inherits_orientation                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_inherits_orientation)
#define glayinline_lay_inline_shift                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_inline_shift)
#define glayinline_lay_is_ideographic                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_is_ideographic)
#define glayinline_lay_is_newline                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_is_newline)
#define glayinline_lay_justify_line                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_justify_line)
#define glayinline_lay_kashida_fit                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_kashida_fit)
#define glayinline_lay_keep_all_pair                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_keep_all_pair)
#define glayinline_lay_layout_union_rect                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_layout_union_rect)
#define glayinline_lay_mark_hyphens                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_mark_hyphens)
#define glayinline_lay_measure_line                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_measure_line)
#define glayinline_lay_hard_break                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_hard_break)
#define glayinline_lay_phrase_score_at                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_phrase_score_at)
#define glayinline_lay_place_line                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_place_line)
#define glayinline_lay_result_of_font                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_result_of_font)
#define glayinline_lay_ruby_giveback                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_ruby_giveback)
#define glayinline_lay_ruby_head                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_ruby_head)
#define glayinline_lay_ruby_overhang                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_ruby_overhang)
#define glayinline_lay_ruby_unit_space                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_ruby_unit_space)
#define glayinline_lay_scale_metrics                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_scale_metrics)
#define glayinline_lay_set_inline_metrics                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_set_inline_metrics)
#define glayinline_lay_shape_default_emphasis                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_shape_default_emphasis)
#define glayinline_lay_shape_presented                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_shape_presented)
#define glayinline_lay_shape_string                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_shape_string)
#define glayinline_lay_shape_string_dir                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_shape_string_dir)
#define glayinline_lay_string_orientation                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_string_orientation)
#define glayinline_lay_text_spacing_half_ic                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_half_ic)
#define glayinline_lay_text_spacing_ideograph                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_ideograph)
#define glayinline_lay_text_spacing_open_at_start                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_open_at_start)
#define glayinline_lay_text_spacing_punctuation                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_punctuation)
#define glayinline_lay_autospace_replace GHOTIIO_LAYOUT_INLINE(glayinline_lay_autospace_replace)
#define glayinline_lay_text_spacing_end_always_trim GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_end_always_trim)
#define glayinline_lay_text_spacing_end_fit_trim GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_end_fit_trim)
#define glayinline_lay_text_spacing_trims GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_trims)
#define glayinline_lay_text_spacing_trim_close_pair                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_trim_close_pair)
#define glayinline_lay_text_spacing_trim_open_pair                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_text_spacing_trim_open_pair)
#define glayinline_lay_transform_case                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_transform_case)
#define glayinline_lay_word_break_letter                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_lay_word_break_letter)
#define glayinline_layout_caret GHOTIIO_LAYOUT_INLINE(glayinline_layout_caret)
#define glayinline_layout_anchor GHOTIIO_LAYOUT_INLINE(glayinline_layout_anchor)
#define glayinline_layout_anchors GHOTIIO_LAYOUT_INLINE(glayinline_layout_anchors)
#define glayinline_engine_layout_anchors GHOTIIO_LAYOUT_INLINE(glayinline_engine_layout_anchors)
#define glayinline_layout_annotation_anchor GHOTIIO_LAYOUT_INLINE(glayinline_layout_annotation_anchor)
#define glayinline_engine_layout_annotation_anchor GHOTIIO_LAYOUT_INLINE(glayinline_engine_layout_annotation_anchor)
#define glayinline_layout_free GHOTIIO_LAYOUT_INLINE(glayinline_layout_free)
#define glayinline_layout_hit_test                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_layout_hit_test)
#define glayinline_initial_letter_box_aligned GHOTIIO_LAYOUT_INLINE(glayinline_initial_letter_box_aligned)
#define glayinline_initial_letter_alignment_points GHOTIIO_LAYOUT_INLINE(glayinline_initial_letter_alignment_points)
#define glayinline_initial_letter_alignment_points_framed GHOTIIO_LAYOUT_INLINE(glayinline_initial_letter_alignment_points_framed)
#define glayinline_initial_letter_box_framed GHOTIIO_LAYOUT_INLINE(glayinline_initial_letter_box_framed)
#define GLAYINLINE_InitialLetterFrame GHOTIIO_LAYOUT_INLINE(GLAYINLINE_InitialLetterFrame)
#define GLAYINLINE_DominantBaseline GHOTIIO_LAYOUT_INLINE(GLAYINLINE_DominantBaseline)
#define GLAYINLINE_HyphenateLimitLast GHOTIIO_LAYOUT_INLINE(GLAYINLINE_HyphenateLimitLast)
#define GLAYINLINE_FragmentBreak GHOTIIO_LAYOUT_INLINE(GLAYINLINE_FragmentBreak)
#define glayinline_lay_ideographic_baseline GHOTIIO_LAYOUT_INLINE(glayinline_lay_ideographic_baseline)
#define glayinline_initial_letter_exclusion GHOTIIO_LAYOUT_INLINE(glayinline_initial_letter_exclusion)
#define glayinline_pattern_hyphenator_create GHOTIIO_LAYOUT_INLINE(glayinline_pattern_hyphenator_create)
#define glayinline_pattern_hyphenator_free GHOTIIO_LAYOUT_INLINE(glayinline_pattern_hyphenator_free)
#define glayinline_pattern_hyphenator_points GHOTIIO_LAYOUT_INLINE(glayinline_pattern_hyphenator_points)
#define glayinline_pattern_hyphenator_callback GHOTIIO_LAYOUT_INLINE(glayinline_pattern_hyphenator_callback)
#define GLAYINLINE_PatternHyphenator GHOTIIO_LAYOUT_INLINE(GLAYINLINE_PatternHyphenator)
#define glayinline_layout_text_fit GHOTIIO_LAYOUT_INLINE(glayinline_layout_text_fit)
#define glayinline_layout_text_overflow GHOTIIO_LAYOUT_INLINE(glayinline_layout_text_overflow)
#define glayinline_layout_block_ellipsis_cut GHOTIIO_LAYOUT_INLINE(glayinline_layout_block_ellipsis_cut)
#define glayinline_engine_text_fit GHOTIIO_LAYOUT_INLINE(glayinline_engine_text_fit)
#define glayinline_layout_inline_box_rects \
  GHOTIIO_LAYOUT_INLINE(glayinline_layout_inline_box_rects)
#define glayinline_layout_range_rects                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_layout_range_rects)
#define glayinline_paragraph_create                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_create)
#define glayinline_paragraph_decoration_layout                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_decoration_layout)
#define glayinline_paragraph_free                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_free)
#define glayinline_paragraph_layout                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_layout)
#define glayinline_paragraph_layout_columns                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_layout_columns)
#define glayinline_paragraph_layout_flow                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_layout_flow)
#define glayinline_paragraph_layout_boxes                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_layout_boxes)
#define glayinline_shape_create GHOTIIO_LAYOUT_INLINE(glayinline_shape_create)
#define glayinline_shape_free GHOTIIO_LAYOUT_INLINE(glayinline_shape_free)
#define glayinline_shape_grid GHOTIIO_LAYOUT_INLINE(glayinline_shape_grid)
#define glayinline_shape_extent GHOTIIO_LAYOUT_INLINE(glayinline_shape_extent)
#define glayinline_shape_boxes GHOTIIO_LAYOUT_INLINE(glayinline_shape_boxes)
#define GLAYINLINE_RubyColumn GHOTIIO_LAYOUT_INLINE(GLAYINLINE_RubyColumn)
#define glayinline_line_height_used GHOTIIO_LAYOUT_INLINE(glayinline_line_height_used)
#define glayinline_metric_on_grid GHOTIIO_LAYOUT_INLINE(glayinline_metric_on_grid)
#define glayinline_lay_half_leading GHOTIIO_LAYOUT_INLINE(glayinline_lay_half_leading)
#define glayinline_lay_metric_below GHOTIIO_LAYOUT_INLINE(glayinline_lay_metric_below)
#define glayinline_text_box_trim GHOTIIO_LAYOUT_INLINE(glayinline_text_box_trim)
#define GLAYINLINE_TextEdge GHOTIIO_LAYOUT_INLINE(GLAYINLINE_TextEdge)
#define glayinline_initial_letter_box GHOTIIO_LAYOUT_INLINE(glayinline_initial_letter_box)
#define GLAYINLINE_InitialLetterBox GHOTIIO_LAYOUT_INLINE(GLAYINLINE_InitialLetterBox)
#define glayinline_paragraph_max_content                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_max_content)
#define glayinline_paragraph_min_content                                                                \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_min_content)
#define glayinline_paragraph_space_removed GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_space_removed)
#define glayinline_engine_column_layout_free \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_column_layout_free)
#define glayinline_engine_decoration_layout_free \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_decoration_layout_free)
#define glayinline_engine_emphasis_marks_unit \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_emphasis_marks_unit)
#define glayinline_engine_exclusions_band \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_exclusions_band)
#define glayinline_engine_layout_caret \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_layout_caret)
#define glayinline_engine_layout_free \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_layout_free)
#define glayinline_engine_layout_hit_test \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_layout_hit_test)
#define glayinline_engine_layout_box_rects \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_layout_box_rects)
#define glayinline_engine_layout_range_rects \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_layout_range_rects)
#define glayinline_engine_paragraph_create \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_create)
#define glayinline_engine_paragraph_decoration_layout \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_decoration_layout)
#define glayinline_engine_paragraph_free \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_free)
#define glayinline_engine_paragraph_layout \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_layout)
#define glayinline_engine_paragraph_layout_columns \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_layout_columns)
#define glayinline_engine_paragraph_layout_flow \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_layout_flow)
#define glayinline_engine_paragraph_max_content \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_max_content)
#define glayinline_engine_paragraph_min_content \
  GHOTIIO_LAYOUT_INLINE(glayinline_engine_paragraph_min_content)
#define glayinline_paragraph_clamped GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_clamped)
#define glayinline_paragraph_text_indent \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_text_indent)
#define glayinline_paragraph_resolution \
  GHOTIIO_LAYOUT_INLINE(glayinline_paragraph_resolution)
#define glayinline_engine_of GHOTIIO_LAYOUT_INLINE(glayinline_engine_of)
#define glayinline_engine_first_line_candidates GHOTIIO_LAYOUT_INLINE(glayinline_engine_first_line_candidates)
#define glayinline_first_line_stop GHOTIIO_LAYOUT_INLINE(glayinline_first_line_stop)
/// @endcond

#endif // GHOTI_IO_GLAYINLINE_NAMESPACE_H
