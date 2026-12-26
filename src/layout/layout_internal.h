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
 * The shaped paragraph as layout and hit testing see it. Internal.
 */

#ifndef GHOTI_IO_GLAYINLINE_LAYOUT_INTERNAL_H
#define GHOTI_IO_GLAYINLINE_LAYOUT_INTERNAL_H

#include "engine.h"
#include <ghoti.io/layout-inline/macros.h>
#include <ghoti.io/unicode/break.h>

/**
 * font's result as layout-inline's: the same vocabulary, member for member; anything else is
 * ::GLAYINLINE_ERR_INTERNAL.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_lay_result_of_font(GFNT_Result result);

/**
 * Record a failure that a call into font returned: its result mapped, font's diagnostic kept in
 * GLAYINLINE_Error::font (and its glyph), at @p offset in the text, with @p message.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_lay_error_font(GLAYINLINE_Error * error,
    GFNT_Result result, const GFNT_Error * font_error, size_t offset, const char * message);

/**
 * Record a failure of a nested paragraph (a ruby annotation's text): @p result at @p offset in
 * this paragraph's text, with @p message, keeping the child's glyph and font diagnostic.
 */
GLAYINLINE_INTERNAL_API GLAYINLINE_Result glayinline_lay_error_nested(GLAYINLINE_Error * error,
    GLAYINLINE_Result result, const GLAYINLINE_Error * child, size_t offset, const char * message);

/** One shaped glyph, already in 26.6 pixels. */
typedef struct {
  uint32_t glyph;
  uint32_t cluster;   // byte offset
  uint32_t unit;      // owning paragraph unit, or unused for synthetic glyphs
  GFNT_F26Dot6 advance, dx, dy;
  bool expand;        // a justification opportunity: the space this stands for
  bool tab;           // a tab: its advance is the distance to the next stop
  bool leader;        // a leader: its advance is its share of the line's room
  bool has_ink;
  uint8_t synthetic;  // GFNT_SYNTHETIC_*: a synthetic small capital or sub- or superscript
  bool unsafe;        // font's GFNT_GLYPH_UNSAFE_TO_BREAK: a cut just before its cluster changes the shaping
  GFNT_F26Dot6 spacing; // the letter- and word-spacing folded into advance (advance less this is the shaper's)
  GFNT_F26Dot6 ix0, iy0, ix1, iy1;   // the outline's box in pixels from the pen, y up
  LI_Part part;       // what the grid leaves out of advance, the spacing's with it: under two steps
  LI_Part spacing_part; // what it leaves out of spacing
} PGlyph;

/** What a unit's glyphs were shaped with. */
typedef struct {
  const GFNT_Face * face;
  size_t span;
  size_t face_index;
  uint8_t level;
  uint8_t orient;                      // a GLAYINLINE_Orientation: how its glyphs sit
  GFNT_F26Dot6 ascent, descent, gap;   // positive, 26.6
  double exact_ascent, exact_descent, exact_gap;   // the same, not rounded: what places a baseline adds these
  /* The layout bounds over and under its dominant baseline (`kind`, `base` above the alphabetic one): under `auto` the
   * alphabetic one, or in a column of central baselines (glayinline_lay_central()) the middle of the content area, on
   * which the column centers the run's glyphs. */
  double inline_ascent, inline_descent, shift;
  double x_height; // parent baseline to x-height, from OS/2 or half ascent fallback
  double middle;   // twice the height over the dominant baseline at which `middle` puts a child's midpoint
  /* The baselines the face has, above the origin of its glyphs, with css-inline-3 Appendix A.2's stand-ins. */
  double alphabetic, ideographic, central, hanging, math;
  /* The dominant baseline its metrics are measured from (resolved, never auto; alphabetic for an object, whose
   * caller measures it from its parent's), and its height above the alphabetic baseline. */
  uint8_t kind;
  bool middle_central;   // `middle` is its central baseline (text-orientation: upright)
  double base;
  double line_height;
  GLAYINLINE_Alignment alignment;
  GLAYINLINE_BaselineShift baseline_shift;
  const LI_InlineObject * object; // non-NULL for the synthetic U+FFFC run
  GFNT_F2Dot14 small_caps_scale, position_scale; // of its synthetic glyphs, or 0 (font's GFNT_ShapedRun)
  GFNT_F26Dot6 size;   // the size its face is set at: the span's, or font-size-adjust's for this face
  double exact_size;   // the same before it was rounded: what its advances are taken of
  bool combined;       // a text-combine-upright composition (one unit, one em along the line)
  GFNT_F2Dot14 combine_scale; // font's GFNT_ShapedRun::combine_scale for it, or 0
  GFNT_Tag script;     // the script its item was shaped as, for shaping a piece of it again
  size_t shape_id;     // one per shaped face run: units of runs with the same id were shaped together
  size_t box;          // 1 + the innermost inline box its span is in, or 0
} PRun;

/**
 * What few units of a paragraph have: annotations' room, the edges of inline boxes, a tab stop, a point to stretch at. It is
 * apart from the Unit, which is made for every cluster of the text. A unit with none of it points at
 * ::glayinline_lay_no_rare, which is read only; glayinline_lay_unit_rare() gives a unit one of its own to write. They are
 * held in blocks that never move, and are let go with the paragraph.
 */
typedef struct {
  GFNT_F26Dot6 ruby_added;
  /** The part of ruby_added before the unit's content, logically; the rest is after it. */
  GFNT_F26Dot6 ruby_lead;
  GFNT_F26Dot6 inter_after;    // of ruby_added: the inter-character annotations' columns right of it
  GFNT_F26Dot6 half_trim, half_shift; // what a full-width mark set half-width gives up, and how far back its ink goes
  GFNT_F26Dot6 edge_before, edge_after; // an inline box's room before the span's first unit and after its last
  GFNT_F26Dot6 line_lead, line_trail;   // cloned edges and line-padding: the room a line that starts, or ends, at this unit takes besides
  GFNT_F26Dot6 line_pad;                // of line_lead and of line_trail: its span's line-padding
  GFNT_F26Dot6 edge_left, edge_right;   // edge_before and edge_after again, by the side each box's direction puts them on
  GFNT_F26Dot6 empty_before, empty_after;  // the part of edge_before and edge_after that is empty boxes'
  GFNT_F26Dot6 tab_least;      // of a tab: a stop nearer than this is passed for the next one
  uint32_t empty_lo;                       // the first of the empties beside this unit or a later one
  uint32_t going;                          // 1 + the BoxGoing of a line that starts at it, or 0
  uint32_t kashida;            // 1 + the kashida point in the gap after this unit, or 0
} UnitRare;

/** The rare part of a unit that has none: all zeros. */
extern const UnitRare glayinline_lay_no_rare;

/** A block of rare parts (paragraph.c); LI_Paragraph.rare_blocks is the newest. */
typedef struct RareBlock RareBlock;

/**
 * The most bytes, code points, glyphs or inline boxes a paragraph may have, so that an index into any of them is 32 bits in
 * a Unit and in a glyph's cluster. More is ::GLAYINLINE_ERR_LIMIT.
 */
#define LI_INDEX_MAX ((size_t)INT32_MAX)

/** Whether a paragraph may have @p count of something a Unit indexes. */
static inline bool glayinline_lay_index_fits(size_t count) {
  return count <= LI_INDEX_MAX;
}

/** Whether @p count glyphs may be added to the @p have a paragraph has. */
static inline bool glayinline_lay_glyphs_fit(size_t have, size_t count) {
  return glayinline_lay_index_fits(have) && count <= LI_INDEX_MAX - have;
}

/** The glyphs of one cluster. */
typedef struct {
  const UnitRare * rare;       // never NULL
  /* Indices into the paragraph, none past ::LI_INDEX_MAX. Arithmetic on two of them, or less one, is of 32 bits: convert to
   * size_t first where it may come out under zero. */
  uint32_t cp_start, cp_end;   // the code points it stands for
  uint32_t run;                // index into the paragraph's runs
  uint32_t g_lo, g_hi;         // its glyphs in the paragraph's glyph array
  GFNT_F26Dot6 width, base_width;
  LI_Part part;                // what the grid leaves out of width: its glyphs' PGlyph::part, summed
  GFNT_F26Dot6 autospace_after; // CSS inter-script spacing before the next unit, if on this line
  uint32_t avoid;              // the avoid rank of a break after it (`wrap-*: avoid`, `wrap-inside`); 0 is none
  bool space : 1;                  // hangs at the end of a line
  bool replaced : 1;               // a U+0020 that text-autospace: replace has made the autospace gap
  bool opportunity : 1;            // a line may break after it
  bool emergency : 1;              // an overflow-wrap grapheme break may follow it
  bool hyphen : 1;                 // ... and then a hyphen is added to the line
  bool hard : 1;                   // a line must break after it: it is a forced break character
  bool collapsed_away : 1;         // white space that collapsing removed: it is on no line, whatever line has it
  bool box_edge : 1;               // an inline box with a start edge begins at it, or one with an end edge ends
  bool forced : 1;                 // a line must break after it, though it is no break character (`wrap-*: line`)
  bool tab : 1;                    // one tab character
  bool leader : 1;                 // a leader: see GLAYINLINE_InlineObject::leader
  bool object : 1;                 // one synthetic glyph stands for a caller-owned object
  bool combined : 1;               // a text-combine-upright composition: one unit of several glyphs
  /** A line break just before it would change the shaping (the unit before it was shaped with it). */
  bool unsafe_before : 1;
  /** Of the last unit before a space that is removed at the end of the text or before a forced break: the font sets the two by one
   * another, and LI_Paragraph.space_kerns has how. Its width is what it is without the space. */
  bool space_kerned : 1;
} Unit;

/** How the last unit before a removed space differs without the space (Unit.space_kerned). Few units have one, so it is apart. */
typedef struct {
  size_t unit, space;
  LI_Length length;            // what its width has more than its glyphs
  uint32_t glyph;              // which of its glyphs, from g_lo, is longer without the space
  bool forms;                  // without the space the glyphs are others, and not only of another length
} SpaceKern;

/** Whether a line ends after @p u: a forced break character, or a forced break at an edge after it. */
static inline bool glayinline_lay_ends_line(const Unit * u) {
  return u->hard || u->forced;
}

/**
 * Whether a break at boundary @p end is avoided on a line that already has an opportunity of lower rank: @p line_min
 * holds the lowest rank seen on the line so far, and is updated. Call it for each opportunity in increasing order.
 */
static inline bool glayinline_lay_break_avoided(const Unit * units, size_t unit_count, size_t end, uint32_t * line_min) {
  const uint32_t rank = end > 0 && end < unit_count ? units[end - 1].avoid : 0;
  const bool avoided = rank > *line_min;
  if (rank < *line_min) *line_min = rank;
  return avoided;
}

/** One of the siblings a merged annotation was made from: its descriptor, its base, and its text in the joined text. */
typedef struct {
  size_t index;
  size_t base_start, base_end;
  size_t text_start, text_end;
  size_t cp_start, cp_end;       // its base in the paragraph's code points
  size_t cp_content;             // its first that is not white space
  size_t base_box;
  size_t box_first, box_count;   // its boxes among the merged annotation's
} PMergePart;

/**
 * What the units of a divisible base before one of them hold: their widths without the room of its annotations and of those
 * further out, that room, and the edges of the boxes in the base that begin or end before it. And, of the unit itself, the
 * part of that room that is before it.
 */
typedef struct {
  int64_t width, part, room, edges;
  GFNT_F26Dot6 lead;
} LI_BaseSum;

/** One base of a spanning or merged annotation: where it ends, and how it is spread. */
typedef struct {
  size_t cp_end;
  GLAYINLINE_AnnotationAlign align;
} PColumn;

/** A measured annotation; its text is shaped in a child paragraph at creation. */
typedef struct {
  LI_Annotation descriptor;
  PMergePart * parts;   // the siblings merged into it, in order; NULL for one that is not merged
  size_t part_count;
  PColumn * columns;    // its bases, in order, where it has more than one; or NULL
  size_t column_count;
  GLAYINLINE_RubyColumn * given_columns;   // the descriptor's, kept for its pieces
  struct LI_Annotation * merged_children;   // a merged annotation's siblings' children, joined; or NULL
  size_t * part_box;    // for each of a merged annotation's boxes, its index among its own sibling's; or NULL
  char * text;
  LI_Paragraph * shaped;
  LI_Paragraph * alternate_shaped;
  size_t cp_start, cp_end;
  size_t unit_start, unit_end;
  GFNT_F26Dot6 advance, break_extra;
  double ascent, descent;   // of its line and its edges, not rounded to an engine unit
  size_t base_head, base_next;      // the first ruby over the same base, and the next after it or SIZE_MAX; by index
  size_t track_ruby, track_level;   // the ruby box it is over (0 for none) and its level on its side there
  /** The code points of a block ellipsis mark inside its base, which are not the base; equal for none. */
  size_t mark_cp_lo, mark_cp_hi;
  GFNT_BidiDirection direction;     // its text's base direction: its own, else its container's (css-ruby-1 3.5)
  GFNT_F26Dot6 alternate_advance;
  double alternate_ascent, alternate_descent;
  GFNT_F26Dot6 base_edges; ///< The inline-axis edges inside its bases, on the first of the annotations over one base.
  LI_BaseSum * base_sums;  // on that one, where a soft wrap may divide the base: an entry a unit, and one past them
  LI_Length * text_sums;   // over such a base: the advance of its text before each of its units, and of all
  size_t * text_cuts;      // and where that text may be divided, in order: code points of it
  size_t text_cut_count;
} PAnnotation;

/** Where a word can be stretched: the units it is shaped as, and what a tatweel there measures. */
typedef struct {
  size_t unit;                 // the unit after the place (the stroke goes before it)
  size_t win_lo, win_hi;       // the units shaped with the tatweels
  size_t lo, hi;               // the units whose glyphs the stroke replaces
  GFNT_F26Dot6 adv1;           // the advance of one tatweel, to guess how many fit
} KPoint;

/** The most tatweels in a stroke, how far (in units) either way the probe looks, and the most
 * code points it shapes. */
#define KASHIDA_COPIES_MAX 128
#define KASHIDA_REACH 8
#define KASHIDA_PROBE 256

/** One inline box: its strut's metrics, and where its baseline sits. */
typedef struct {
  PRun metrics;
  size_t parent;     // 1 + the box that holds it, or 0
  size_t anchor;     // 1 + the nearest box at or above it aligned to the line's top or bottom, or 0
  double offset;     // its baseline above that box's, or above the paragraph's when there is no anchor
  GFNT_F26Dot6 edge_start, edge_end;
  LI_Part start_part, end_part; // what they leave out
  bool start_edged, end_edged; // whether it has the edge, which may be 0 as a sum of parts that are not
  double edge_over, edge_under;
  double content_over, content_under; // its content area above and below the alphabetic baseline
  double margins_over, margins_under; // the negative block margins of this box and of those that hold it
  size_t first, last; // 1 + the first and last unit of its content, or 0 for a box with none
  size_t start_byte, end_byte; // the bytes of its content, as the caller gave them
  size_t frag_lo, frag_hi; // its entries in LI_Paragraph.box_frag_at: the units at which a new fragment of it begins
  bool clone, rtl;
  bool no_strut;     // its strut is not counted in a line's height
  uint8_t ws;        // its white-space pair, as glayinline_lay_ws_pack() makes it
  /* What a line asks of a box and those around it, gathered once: a line must not walk them. */
  size_t depth;      // how many boxes hold it
  size_t holder;     // 1 + the nearest box holding it that has content, or 0
  size_t end;        // 1 + the index of the last box inside it, or of itself: the boxes inside follow it
  size_t divided;    // 1 + the nearest box at or around it that reordering divides, or 0
  size_t free_up;    // 1 + the nearest box at or around it that moves with no line's top or bottom, or 0
  double strut_ascent, strut_descent; // the furthest the struts reach toward the tops and the feet, its own and those
                                       // around it that move as it does, from the line's baseline or the anchor's
  bool centred_around; // whether it, or a box holding it, moves with one centred in the line
  bool strut;        // whether any of those is counted
  bool strut_range;  // whether one of them, with no anchor, is past the coordinates held
  size_t group_lo, group_hi, group_empty_lo, group_empty_hi; // for an anchor: what moves with it, in
                                       // LI_Paragraph.group_units and group_empties
  size_t children_lo, children_hi;     // for an anchor: the boxes aligned in their own right inside what moves with it,
                                       // in LI_Paragraph.group_children
  size_t unit_lo, unit_hi, empty_unit_lo, empty_unit_hi; // where its units, and the empty boxes in it, are (with any
                                       // box aligned to the line's top or bottom or centred in it)
  size_t base_around;                  // 1 + the nearest ruby base box at or around it, or 0
  bool holds_positioned;               // it is empty, and a positioned box is in it or an empty box in it
  size_t goes_on;                      // 1 + the unit after it that it is on the line of for that, or 0
  bool continues;                      // its text ends before such a box in it: BoxGoing
} PBox;

/** A box with no unit of its own (empty, or holding only empty boxes), kept beside the unit it stays with. */
typedef struct {
  size_t box;        // index into the boxes
  size_t unit;       // the unit it stands beside, or unit_count for the unit-less last line
  bool after;        // after that unit rather than before it
} PEmpty;

/**
 * Boxes whose text ends at a unit, with an empty box in them after it that holds a positioned one. Where the line is broken
 * there they go on to the next: their end edges and those empty boxes are at its start, before its text. On one line with
 * that text all of it stands after the unit, as any end of a box does.
 */
typedef struct {
  size_t unit;               // the last with text of them
  size_t inner, outer;       // 1 + the innermost box that holds the first of the empty ones, and the outermost that ends
  size_t empty_lo, empty_hi; // the empty boxes, of those beside `unit`
  int64_t empty_width, empty_part;
  int64_t width, part;       // all there is at the start of the next line, cloned start edges included
} BoxGoing;

/** What the grid leaves out of the edges of inline boxes at a unit (object_parts.c). */
typedef struct {
  int64_t before, after;             // of Unit.edge_before and Unit.edge_after
  int64_t lead, trail;               // of Unit.line_lead and Unit.line_trail
  int64_t empty_before, empty_after; // of Unit.empty_before and Unit.empty_after
} EdgeParts;

/** What the units before a boundary hold besides their own parts (LI_Paragraph.part_sums): objects, tabs and boxes' edges. */
typedef struct {
  int64_t edges;     // what the grid leaves out of the edges, summed
  int64_t tab_edges; // `edges` where the last tab begins, after its own edge before it
  size_t objects;    // how many objects there are, and units with an edge
  size_t tab;        // one past the last tab, which ends at a stop: what was left out before it is in its width
} ObjectSum;

struct LI_Paragraph {
  /* The units' Unit.part, summed, per unit boundary, unit_count + 1 of them; NULL where the grid holds all of the text, with no
   * object and no edge. Every scan of a line reads two for each unit, so what few texts have is apart. */
  int64_t * part_sums;
  SpaceKern * space_kerns;   // in the order of their units
  size_t space_kern_count;
  bool any_hard;         // whether a unit is a forced break character (Unit.hard)
  ObjectSum * objects;   // per unit boundary too; NULL where part_sums is, or no unit is an object or a tab, or has an edge
  EdgeParts * edge_parts; // per unit; NULL where no edge leaves anything out
  int64_t trail_empty_part; // of trail_empty_width
  PBox * boxes;
  size_t box_count;
  /* Where bidi reordering divides a box on an infinitely long line (CSS Writing Modes 4, 2.4.4): for each box, in
   * PBox.frag_lo..frag_hi, the units at which a new fragment of it begins, in logical order. */
  size_t * box_frag_at;
  size_t box_frag_count;
  size_t * group_units, * group_empties, * group_children; // the units, and the empty boxes, that move with each top- or
                                         // bottom-aligned box, by box
  size_t * span_box; // per span: 1 + its innermost box, or 0
  size_t * span_origin; // per span, where virtual separators have spans of their own: the caller's; else NULL
  PEmpty * empties;  // by unit, and in document order within one
  size_t empty_count;
  bool any_goes_on;                // whether a box has PBox.goes_on
  BoxGoing * going;                // in the order of the text
  size_t going_count;
  size_t trail_empty_lo;           // the first of those on the unit-less last line
  GFNT_F26Dot6 trail_empty_width;  // their edges, summed
  const GLAYINLINE_Allocator * allocator;
  LI_ParagraphOptions options;
  size_t length;               // code points
  size_t * cp_byte;            // length + 1 byte offsets
  uint32_t * cps;
  bool * collapsed; ///< Which characters white-space collapsing removed, or NULL where it removed none.
  /** Where shaping is broken for good (CSS Text 3, "Shaping Across Element Boundaries"): `apart[i]` between characters i - 1 and i, so
   * that a letter on one side does not take its form from the other. NULL where nothing breaks it. */
  bool * apart;
  uint8_t * cp_ws; ///< Each character's white-space pair, as glayinline_lay_ws_pack() makes it.
  /* Text properties by box (::GLAYINLINE_TextRules): entry 0 is the paragraph's and entry i box i's resolved. The two
   * index arrays are NULL when no box has its own: cp_rules by the character's innermost box, bound_rules by the
   * innermost box holding both sides of the boundary before a character. */
  GLAYINLINE_TextRules * rules;
  uint32_t * cp_rules, * bound_rules;
  bool any_phrase; ///< Whether any of the rules is `word-break: auto-phrase`.
  bool negative_edges; ///< Whether an inline box's edge takes room back, so that a line may fit again after it overflowed.
  unsigned any_hanging;    ///< Every `hanging-punctuation` value of any of the rules, ORed.
  unsigned any_justify;    ///< Bit (1 << mode) for each GLAYINLINE_Justify of any of the rules.              // the code points
  LI_TextStyle * styles;     // one per span, copied
  GFNT_F26Dot6 * ideographic_advance; // first shaped Han advance per style span, for punctuation
  GFNT_ShapeFeature ** owned_features; // transformed copies when codepoint counts change
  void ** owned_face_features;         // the same, of a span's per-face lists
  size_t * span_cp;            // span_count + 1: the code point each span starts at
  /* Every isolate initiator and PDI that a span's or box's unicode-bidi stands for, in text order: the code point it
   * goes before and the level it resolved to (UAX #9 X5a-X6a). Reordering a line keeps them between an isolate and
   * its neighbors (BD13); NULL when there are none. */
  size_t * iso_cp;
  uint8_t * iso_level;
  size_t iso_count;
  /* Under a block's `unicode-bidi: plaintext`, each bidi paragraph (one per paragraph separator, and one after the
   * last): the code point it starts at, the level P2 and P3 gave it, and whether its lines read right to left (its own
   * direction, or the paragraph before's when it has no strong character). NULL otherwise: every line is the block's. */
  size_t * bp_cp;
  uint8_t * bp_level;
  bool * bp_rtl;
  size_t bp_count;
  size_t span_count;
  uint8_t para_level;
  bool mixed_baselines;        // some span, box or the root is aligned by a baseline other than auto's
  bool hang_mixed;             // hanging-punctuation is on and some unit is at a level other than the paragraph's
  GLAYINLINE_WritingMode mode;
  bool vertical;               // lines are columns
  uint32_t ell[8];             // the truncation mark
  size_t ell_count;
  GFNT_FontProvider provider;
  GLAYINLINE_PresentationProvider presentation_provider;
  GFNT_F26Dot6 tab_width;      // 0 when the text has no tab
  PRun * runs;
  size_t run_count;
  PGlyph * glyphs;
  size_t glyph_count;
  Unit * units;
  size_t unit_count;
  RareBlock * rare_blocks; // of Unit.rare
  bool rare_oom;           // ... and that it did: the paragraph is not made
  /* The block ellipsis box (ParagraphOptions.block_ellipsis_box): its units [ell_box_lo, ell_box_hi), and the unit its
   * line starts at; ell_box_hi is 0 for none. */
  size_t ell_box_lo, ell_box_hi, ell_line_unit;
  bool ell_balance;   // the lines were `balance` before the block ellipsis made them `stable`: rebalanced after the cut
  size_t clamp_unit;  // ParagraphOptions.clamp_end's unit, the start of the first line not kept; 0 for none
  PAnnotation * annotations;
  size_t annotation_count;
  /* What glayinline_lay_next_annotation() looks in: their indices by where they begin, and over those a binary tree of
   * the furthest end (and 1) below each node, whose leaves begin at annotation_leaves. */
  size_t * annotation_order, * annotation_ends;
  size_t annotation_leaves;
  bool ruby_over_spaces;   // some ruby wider than its base is `ruby-overhang: spaces`
  bool ruby_divisible;     // a soft wrap may divide some ruby base: it has PAnnotation::base_sums
  size_t * hidden_ruby; ///< The indices of the rubies that are not shown.
  size_t hidden_ruby_count;
  LI_Part * hyphen_part;       // per span: what the grid leaves out of hyphen_width
  GFNT_F26Dot6 * hyphen_width; // per span: the hyphen's width, or 0 when no point is in the span
  uint32_t * hyphen_cp;        // per span: the character it is set with
  size_t * hyphen_face;        // per span: the face of its list that has it
  size_t hyphen_glyphs;        // the most glyphs any span's hyphen shapes to
  KPoint * kpoints;            // for ::GLAYINLINE_JUSTIFY_KASHIDA
  size_t kcount;
  GFNT_F26Dot6 kmin_adv;       // the shortest tatweel among the points
  double metrics_step;         // that style's LI_TextStyle::metrics_step
  PRun fallback_metrics;       // the strut style's (the first span's when none) first face, for an empty text
  PRun * mark_metrics;         // per span, its first face's where text is in another, in a paragraph with annotations; `face` NULL elsewhere. NULL: nowhere
  double root_offset;     ///< What LI_ParagraphOptions::root_shift raises every baseline by.
  LI_TextStyle strut_style;    // the strut's own style, when the options gave one
  bool has_strut_style;
};

/**
 * The rare part of @p u to write, its own from now on. Never NULL: with no memory for one, a scratch is given that no unit
 * reads, and LI_Paragraph.rare_oom is set, which fails the paragraph's creation.
 */
GLAYINLINE_INTERNAL_API UnitRare * glayinline_lay_unit_rare(LI_Paragraph * p, Unit * u);

/** Set a field of @p u's rare part, taking none for a zero where it has none yet. */
#define LI_SET_RARE(p, u, field, value) \
  do { \
    const int64_t li_value_ = (int64_t)(value); \
    if (li_value_ || (u)->rare != &glayinline_lay_no_rare) glayinline_lay_unit_rare((p), (u))->field = (__typeof__((u)->rare->field))li_value_; \
  } while (0)

/** The boxes that go on from one line to the next at unit @p at, which starts the next, or NULL. */
static inline const BoxGoing * glayinline_lay_going(const LI_Paragraph * p, size_t at) {
  return at < p->unit_count && p->units[at].rare->going ? &p->going[p->units[at].rare->going - 1] : NULL;
}

/**
 * What the widths of the units [@p start, @p end) hold, past those before @p hang_from and that one's line_trail, of the edges that
 * go on to the next line; @p part receives what the grid leaves out of it.
 */
int64_t glayinline_lay_going_after(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, int64_t * part);
/**
 * What the edges of boxes at what hangs, the units [@p hang_from, @p end), take of a line that starts at @p start and ends at @p end:
 * the space takes no room there and they do, but for what goes on to the next line, and for the end edge of a cloned box with
 * text before it, which that text's line_trail has. @p part receives what the grid leaves out.
 */
int64_t glayinline_lay_hung_edges(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, int64_t * part);

int32_t glayinline_phrase_japanese_boundary_score(const uint32_t * cps, size_t cp_count,
    size_t line_start, size_t boundary);

/* ----- Shared by the layout files (moved out of layout.c) ----- */

#define ALLOC(p, n) (allocator->calloc_fn(allocator->ctx, (n) ? (n) : 1, sizeof *(p)))

#define PROVIDER_MAX 8
#define ELL_GLYPHS 16

typedef enum TextSpacingPunctuation {
  TEXT_SPACING_NONE,
  TEXT_SPACING_OPEN,
  TEXT_SPACING_CLOSE,
  TEXT_SPACING_MIDDLE
} TextSpacingPunctuation;

/** What drawing a stroke of some tatweels at a point makes of the glyphs around it. */
typedef struct {
  size_t g_lo, g_hi;           // the paragraph's glyphs the new ones replace
  size_t count;                // how many new ones
  size_t first;                // where they are in the layout's pool
  GFNT_F26Dot6 growth;         // their advance less that of the glyphs they replace
  GFNT_F26Dot6 adv1;           // the advance a tatweel adds: for guessing how many fit
} KReshape;

/* ------------------------------------------------------------ vertical orientation */

#define ORI_NONE 0
#define ORI_UPRIGHT 1
#define ORI_SIDEWAYS 2

/**
 * A stretch of a line's units, of one run, shaped again as text of its own, because a line break beside it changes what the
 * font makes of it (a joining form, a kern pair, a contextual alternate).
 */
typedef struct {
  size_t first, last;          // the units [first, last] it replaces
  PGlyph * glyphs;             // what they are now
  size_t count;
} ReshapeWindow;

/** What reshaping the edges of one line made: a stretch at its start and one at its end, each a window for every run it is of. */
typedef struct {
  ReshapeWindow * w;
  size_t count, capacity;
  size_t growth;               // how many more glyphs the stretches are than the paragraph has for them, where they are more
  GFNT_F26Dot6 delta;          // the line's width now, less what it was
} LineReshape;

/** A slice of a line: units of one run, at one level. */
typedef struct {
  const PRun * pr;
  const PGlyph * src;
  uint8_t level;
  bool hang;
  bool gone;           // it hangs and takes no room: a removed space, or a forced break
  bool past;           // it is gone, and outside the end edges of the boxes that hold it
  bool ellipsis;
  bool hyphen;
  size_t g_lo, g_hi;
  size_t b_lo, b_hi;   // the bytes of text it stands for
  GFNT_F26Dot6 advance;
  GFNT_F26Dot6 edge_left, edge_right; // the room of inline boxes beside the slice, on the line's left and right
  int64_t left_part, right_part;      // what the grid leaves out of them
  size_t u_lo, u_hi;                  // its first and last unit, or SIZE_MAX for a hyphen or an ellipsis
} Slice;

/**
 * Cut the units into lines. Fills @p starts with where each line begins and @p hyphened with
 * whether it ends at a hyphenation point, so that a hyphen is added. Returns how many lines.
 *
 * @p cand_at and @p cand_fit are scratch for the places a line could break so far, each as many
 * as there are units.
 */
typedef struct {
  size_t end;
  bool hyphen;
} BreakResult;

/** Marks a glyph a stroke's new glyphs replace, other than the first of them. */
#define KASHIDA_SKIP 0xFFFFFFFFu

/** Per-line measurements and inputs shared by placement and alignment. */
typedef struct {
  size_t unit_start, unit_end, hang_from;
  size_t solid_end;      /* where the spaces at the line's end begin, whether or not they hang: none of them is widened */
  GFNT_F26Dot6 held;     /* the part of the spaces that hang which fits, and so counts in `natural` */
  size_t end_hang;   /* 1 + the unit whose glyph hangs off the end edge; 0 when none */
  size_t start_hang; /* 1 + the unit whose glyph hangs off the start edge; 0 when none */
  GFNT_F26Dot6 start_hung, end_hung; /* how far each of them is past its edge */
  GFNT_F26Dot6 start_offset, available_width, top_y, thickness;
  GFNT_F26Dot6 natural, ascent, descent, gap;
  double over_growth, under_growth; /* upright vertical lines: what marks add on the right and the left */
  double marks_over, marks_under; /* what ruby and emphasis marks add to exact_ascent and exact_descent, in every mode */
  GFNT_F26Dot6 text_ascent, text_descent; /* ascent and descent before annotations grow them */
  double exact_ascent, exact_descent, exact_gap; /* ascent, descent and gap, not rounded */
  double exact_thickness; /* thickness, not rounded */
  GFNT_F26Dot6 plain_thickness; /* thickness before line_height_step */
  double loose_ascent, loose_descent; /* how far what stands at an edge of the line box reaches past all a baseline aligns */
  double step_over, step_under; /* what LI_ParagraphOptions::line_height_step added, in the ascent and descent */
  bool invalid;
} LayoutLineState;

typedef struct {
  const LI_Paragraph * paragraph;
  Slice * slices;
  size_t * order;
  LI_LineRun * runs;
  size_t * run_used;
  LI_PlacedGlyph * placed;
  size_t * glyph_used;
  uint8_t * gjf;
  uint32_t * gk;
  KReshape * kres;
  PGlyph * spool;
  GFNT_F26Dot6 * tabadv;
  GFNT_F26Dot6 * ruby_reclaim;
  GFNT_F26Dot6 * spacing_trim;
  GFNT_F26Dot6 extra, extra_rem, cursor, lead;
  size_t unit_start, unit_end;
  size_t end_hang;   /* as in LayoutLineState */
  size_t text_end;   /* where the line's text ends: the first unit that hangs or is removed there, or its end */
  size_t start_hang;
  size_t expanded;
  bool vertical, seen_text, ink_set;
  bool failed;
  double line_ascent, line_descent;   /* not rounded */
  bool inline_mode;
  GFNT_F26Dot6 ink_l, ink_t, ink_r, ink_b;
} PlacementState;

typedef struct {
  const LI_Paragraph * paragraph;
  const GLAYINLINE_Allocator * allocator;
  uint8_t * gjf;
  uint32_t * gk;
  KReshape * kres;
  PGlyph ** spool;
  size_t * spool_len, * spool_cap;
} JustificationState;

/** Where a piece begins and ends, as its things are taken. */
typedef struct {
  int64_t lo, hi;
  LI_PieceEnd low, high;
} Extent;

/** Where one inline box's pieces are on the line being built. */
typedef struct {
  size_t left, right;   // slices
  bool used, hung;      // hung: it has only what hangs
  bool start, end;      // which of its edges this line draws
  /* While edges are placed: 1 + the places along the line of its outermost slices that hang and that do not, 1 + its
   * latest slice that does not hang, and that slice's reordering fragment. */
  size_t solid_left, solid_right, hang_left, hang_right, frag_slice, frag;
  size_t solid_up;      // 1 + the nearest box at or around it with text on the line that does not hang, or 0
  /* While the pieces are made. */
  size_t piece;         // 1 + its latest piece
  size_t piece_frag;    // the reordering fragment its latest slice is in
  Extent has;           // what it has taken and not yet given its piece and the box around it
  int64_t over_left, over_right; // how far its piece reaches past the slice at hand
  size_t over_next;     // 1 + the next box with such a reach, or 0
  bool broken;          // its next thing begins a new piece
} BoxOnLine;

/** An edge of a box drawn beside a slice. */
typedef struct {
  size_t slice, box;
  bool left;
} SideEdge;

/** An edge a cloned box has where one of its reordering fragments meets another on a line. */
typedef struct {
  size_t slice, box;
  bool left;            // on the slice's left, else its right
} FragEdge;

/** One forced-break group of a flow whose lines are balanced as they are laid (glayinline_lay_flow_boxes()). */
typedef struct FlowGroup {
  size_t end;           ///< One past its last unit.
  GFNT_F26Dot6 narrow;  ///< What its lines are broken short of their room.
  size_t lines;         ///< Of the flow laid last: how many lines it has,
  GFNT_F26Dot6 widest;  ///< the most room one of them has,
  int64_t left;         ///< and the sums of the room they leave, in eighths of a pixel, and of its squares.
  uint64_t squares;
  int64_t low, high;    ///< The search's: the most narrowing found to keep the lines as many, and what may yet be.
  size_t greedy_lines;
  uint64_t greedy_spread;
} FlowGroup;

/** Storage and bounded scratch for one complete paragraph layout operation. */
typedef struct {
  const GLAYINLINE_Allocator * allocator;
  size_t * starts, * order, * cand_at;
  size_t * aug_slice;                // per line: the reorder's entries, a slice or SIZE_MAX for an isolate's mark
  size_t * box_of, * seg_of;         // per line: its line box and its segment's index in it (a flow's)
  BoxOnLine * boxes_on_line;         // per inline box, scratch for one line at a time
  size_t * boxes_found;
  size_t * box_chain;                // scratch: a slice's boxes, outermost first
  size_t * box_open;                 // scratch: the boxes whose pieces are being made, outermost first
  SideEdge * side_edges;             // scratch: the edges a line draws, by the slice and side they are beside
  size_t * box_tokens;               // scratch: the empty boxes beside a slice, as openings and closings
  FragEdge * frag_edges;             // scratch: a line's edges between reordering fragments of cloned boxes
  size_t next_unit;                   // where the text goes on after the lines
  bool * allowed;                     // a flow's: per unit boundary 0..unit_count, whether a line may end there; or NULL (any)
  bool * no_hyphen;                   // a flow's: per line, that hyphenate-limit-last forbids it a hyphenation point; or NULL
  size_t hyphen_run;                  // a flow's: successive lines placed so far that ended at hyphenation points
  size_t hyphen_run_before;           // a flow's: ::GLAYINLINE_FlowOptions::hyphenated_lines_before
  bool fragment_last;                 // a flow's: it stopped at a break hyphenate-limit-last reaches, so its last line may not end at a point
  bool stopped_by_budget;
  bool clamped;                       // a line would lie past LI_BLOCK_END and was put there (glayinline_lay_line_place())
  bool list_left;                // a flow's: a line did not end where ::GLAYINLINE_FlowOptions::line_ends says; the rest of it is not followed
  bool stopped_by_caller;        // a flow's: ::GLAYINLINE_FlowAnswer::stop
  size_t line_base;              // a flow's: the lines that calls before this one placed
  bool keep_lines;               // the flow has an anchor after some text: `text-wrap` does not move its breaks afterwards
  FlowGroup * groups;            // a flow's that is balanced as it is laid: its forced-break groups in order; or NULL
  size_t group_count;
  GFNT_F26Dot6 * band_starts, * band_widths, * line_tops;
  GFNT_F26Dot6 container;        // the measure tab stops are counted across; 0 for not known
  double * top_rests;   /* what the grid leaves out of line_tops */
  LI_Part * start_parts, * width_parts;  // what those of the bands leave out
  Slice * slices;
  uint8_t * slice_levels, * gjf;
  GFNT_F26Dot6 * ew, * tabadv, * cand_fit;
  GFNT_F26Dot6 * ruby_reclaim, * spacing_trim;
  uint32_t * gk;
  KReshape * kres;
  PGlyph * spool;
  size_t spool_len, spool_cap;
  bool * hyphened;
  LI_Line * lines;
  uint8_t * storage;
  LI_LineRun * runs;
  LI_PlacedGlyph * placed;
  size_t line_count, total_lines, runs_bytes, total_bytes, stroke_room;
  size_t growth_room;             // glyphs `placed` still holds beyond the paragraph's own, for stretches shaped again into more
  size_t run_used, glyph_used;
  bool more, any_truncated;
  GFNT_F26Dot6 y, widest;
  LI_Rect ink;
} LayoutState;

/** How far across the lines the last of them may end, in steps: what the glyphs of a line may be below it stays in the range. */
#define LI_BLOCK_END ((double)(INT32_MAX - (1 << 24)))

/** Where a line goes that is @p height high and begins at @p top: no lower than where it ends at LI_BLOCK_END. */
static inline double glayinline_lay_line_place(LayoutState * state, double top, double height) {
  if (!(top + height > LI_BLOCK_END)) {
    return top;
  }
  state->clamped = true;
  return height < LI_BLOCK_END ? LI_BLOCK_END - height : 0;
}

/* textrules.c */
bool glayinline_lay_is_newline(uint32_t cp);
bool glayinline_lay_css_segment_break(uint32_t cp);
bool glayinline_lay_css_collapsible_space(uint32_t cp);
/** Which of box @p box's reordering fragments unit @p unit is in, counting from 0 (glayinline_lay_box_fragments). */
size_t glayinline_lay_box_fragment(const LI_Paragraph * p, size_t box, size_t unit);
/** The embedding level of the bidi paragraph code point @p cp is in: the block's, but under `plaintext` its own. */
uint8_t glayinline_lay_level_at(const LI_Paragraph * p, size_t cp);
/** Whether the line holding code point @p cp reads right to left: its inline base direction (CSS Text 3, 7.3). */
bool glayinline_lay_rtl_at(const LI_Paragraph * p, size_t cp);
/** As glayinline_lay_rtl_at, for the line that starts at unit @p unit (or the end of the text). */
bool glayinline_lay_unit_rtl(const LI_Paragraph * p, size_t unit);
bool glayinline_lay_hard_break(GLAYINLINE_WhiteSpaceCollapse collapse, uint32_t cp);
bool glayinline_lay_word_break_letter(uint32_t cp, GUNI_LineBreakTailoring tailoring);
bool glayinline_lay_keep_all_pair(uint32_t left, uint32_t right, GUNI_LineBreakTailoring tailoring);
bool glayinline_lay_hangs(uint32_t cp);
bool glayinline_lay_is_ideographic(uint32_t cp);

/** Whether `word-spacing` applies to the character (CSS Text 3 word-separator characters). */
bool glayinline_lay_is_word_separator(uint32_t cp);

/** The letter-spacing a character takes: @p spacing, or 0 for a letter that joins its neighbours (cursive scripts). */
LI_Length glayinline_lay_letter_spacing_for(uint32_t cp, LI_Length spacing);

/**
 * Whether the gap between units @p j and @p j + 1 is set at the start of the second, and not at the end of the first. Spacing is put in
 * after the bidirectional reordering, and where the first is in a deeper embedding the second stands beside the other end of that text.
 */
bool glayinline_lay_gap_is_of_next(const LI_Paragraph * p, size_t j);

/** Whether unit @p u is formatting characters (Cf) with no width and nothing to see, which justification takes as not there. */
bool glayinline_lay_passed_over(const LI_Paragraph * p, const Unit * u);

/** The first unit after @p j and before @p end that glayinline_lay_passed_over() does not name; @p end with none. */
size_t glayinline_lay_next_seen(const LI_Paragraph * p, size_t j, size_t end);

/** The unit that unit @p j directly adjoins, the last before it that white-space collapsing left there; SIZE_MAX for none. */
size_t glayinline_lay_adjoins(const LI_Paragraph * p, size_t j);
/**
 * The letter-spacing after the characters [@p lo, @p hi), which are one: its first that is no formatting character (Cf) says it,
 * and there is none where all are, "as if those characters did not exist in the document" (CSS Text 3, 8.2).
 */
LI_Length glayinline_lay_unit_spacing(const uint32_t * cps, size_t lo, size_t hi, LI_Length spacing);
/** Put @p spacing after @p glyph. False where its advance would overflow. */
bool glayinline_lay_space_glyph(PGlyph * glyph, LI_Length spacing);
/**
 * Put @p spacing after each capital of the @p count glyphs, which are a character's but its last: a character whose synthetic
 * small capitals are several (U+FB03 has three) is that many letters. False where an advance would overflow.
 */
bool glayinline_lay_space_capitals(PGlyph * glyphs, size_t count, LI_Length spacing);
uint32_t glayinline_lay_autospace_base_cp(const LI_Paragraph * p, const Unit * unit);
GFNT_F26Dot6 glayinline_lay_autospace_boundary(const LI_Paragraph * p,
    const Unit * left, const Unit * right);
bool glayinline_lay_text_spacing_ideograph(uint32_t cp);
TextSpacingPunctuation glayinline_lay_text_spacing_punctuation(const LI_Paragraph * p,
    const Unit * unit);
int64_t glayinline_lay_text_spacing_half_ic(const LI_Paragraph * p, size_t index);
/** The character of unit @p unit that `text-spacing-trim` classes it by. */
uint32_t glayinline_lay_text_spacing_cp(const LI_Paragraph * p, const Unit * unit);
/** Whether @p unit is a mark `text-spacing-trim` can set half-width: of one of its classes, and as wide as an ideograph. */
bool glayinline_lay_text_spacing_fullwidth(const LI_Paragraph * p, const Unit * unit);
/** Whether `text-spacing-trim: trim-all` sets unit @p unit half-width wherever it is. */
bool glayinline_lay_text_spacing_trims_all(const LI_Paragraph * p, size_t unit);
bool glayinline_lay_text_spacing_open_at_start(const LI_Paragraph * p, size_t start);
bool glayinline_lay_text_spacing_trim_open_pair(const LI_Paragraph * p, size_t left, size_t right);
bool glayinline_lay_text_spacing_trim_close_pair(const LI_Paragraph * p, size_t left, size_t right);
GFNT_F26Dot6 glayinline_lay_autospace_replace(const LI_Paragraph * p, const Unit * left, const Unit * space,
    const Unit * right);
/** Whether unit @p j, the first of the paragraph, is an opening mark that `hanging-punctuation: first` hangs. */
/** What a trim reports for a glyph that hangs whole; the callers clamp a trim to the width of the unit. */
#define GLAYINLINE_HANG_ALL ((int64_t)1 << 40)
/**
 * True when `hanging-punctuation` is on and some unit is at a level other than the paragraph's, so that the unit at a
 * line's visual edge is found from the line's visual order and not from the logical order. Set once, at creation.
 */
bool glayinline_lay_hang_is_mixed(const LI_Paragraph * p);
bool glayinline_lay_hang_start(const LI_Paragraph * p, size_t j);
/**
 * A trim of unit @p j, as ::glayinline_lay_text_spacing_trims() reports it, held to what the unit can give up: at most
 * @p width, and a mark that hangs whole (::GLAYINLINE_HANG_ALL) gives up all but the padding and border on its far side.
 */
int64_t glayinline_lay_trim_clamp(const LI_Paragraph * p, size_t j, int64_t trim, int64_t width);
/** The last unit of a line [start, end) that is not a hanging space or a forced break; false when there is none. */
bool glayinline_lay_hang_end_unit(const LI_Paragraph * p, size_t start, size_t end, size_t * last);
/**
 * How much of unit @p last's advance (@p effective) hangs at the end of its line, which ends before unit @p line_end
 * and whose width is @p fit in a room of @p width: all of it for `force-end` and for `last` on the last line, as much as
 * does not fit for `allow-end`, and none where padding or a border is between it and the edge.
 */
int64_t glayinline_lay_hang_end(const LI_Paragraph * p, size_t last, size_t line_end, int64_t effective, int64_t fit,
    int64_t width);
/**
 * What hangs at both edges of the line [@p start, @p end) of a paragraph with units at several levels, and the sum:
 * the unit at the visual start edge for `first` on the first line, and the one at the visual end edge, whichever
 * units those are once the line is reordered. @p effective, indexed by unit, gives the advances a measurement has
 * already adjusted; NULL uses the units' own. The out parameters, any of which may be NULL, give the unit (SIZE_MAX
 * for none) and the amount at each edge.
 */
int64_t glayinline_lay_hang_line(const LI_Paragraph * p, size_t start, size_t end, int64_t fit, int64_t width,
    const GFNT_F26Dot6 * effective, size_t * start_unit, int64_t * start_amount, size_t * end_unit,
    int64_t * end_amount);
bool glayinline_lay_text_spacing_end_fit_trim(const LI_Paragraph * p, size_t last);
bool glayinline_lay_text_spacing_end_always_trim(const LI_Paragraph * p, size_t last);
void glayinline_lay_text_spacing_trims(const LI_Paragraph * p, size_t j, bool line_start, bool pair_allowed,
    int64_t * current, int64_t * previous);

/* object_parts.c: what the grid leaves out of advances and of the edges of inline boxes */
/** Sum the parts, when the units are made. Returns false when memory runs out. */
bool glayinline_lay_index_objects(LI_Paragraph * p);
/** The stops a tab goes to, apart by this; 0 for what is no tab, or has none. */
int64_t glayinline_lay_tab_stop(const LI_Paragraph * p, const Unit * u);
/**
 * Round the advances of @p count glyphs beside each other so that they add up to the nearest step of their exact sum: where the
 * parts left out have added up to one, the glyph at hand takes it. Returns what the sum leaves out.
 */
LI_Part glayinline_lay_spread_parts(PGlyph * glyphs, size_t count);
/** What the grid leaves out of the advances of @p count glyphs, summed. */
static inline int64_t glayinline_lay_glyphs_part(const PGlyph * glyphs, size_t count) {
  int64_t part = 0;
  for (size_t g = 0; g < count; g++) part += glyphs[g].part;
  return part;
}
/** What the units [start, end) of a line that starts at @p start leave out after the last tab among them. */
static inline int64_t glayinline_lay_line_part(const LI_Paragraph * p, size_t start, size_t end) {
  if (!p->part_sums || end <= start) return 0;
  const size_t from = p->objects && p->objects[end].tab > start ? p->objects[end].tab : start;
  return p->part_sums[end] - p->part_sums[from];
}
/** The whole steps in @p part, rounded down on both sides of 0. */
static inline int64_t glayinline_lay_part_floor(int64_t part) {
  /* From the least int64_t up, so that the division is a shift, without a branch. */
  const uint64_t low = (uint64_t)1 << 63;
  return (int64_t)(((uint64_t)part + low) / (uint64_t)LI_PART_ONE) - (int64_t)(low / (uint64_t)LI_PART_ONE);
}
/** The whole steps nearest to @p part, halves up. */
static inline int64_t glayinline_lay_part_steps(int64_t part) {
  return glayinline_lay_part_floor(part + LI_PART_ONE / 2);
}
/** What an exact length may be off by, the caller's having come through a product of doubles. */
#define LI_PART_SLIP (LI_PART_ONE / 1024)
/** The least number of steps that a line which leaves @p rest out is too long by in a room that leaves @p width_part out, both on the grid. */
static inline int64_t glayinline_lay_past_steps(int64_t rest, LI_Part width_part, int64_t tolerance) {
  /* What is too long by the whole tolerance does not fit, and what is off by a slip is not too long. */
  const int64_t past = rest - width_part - (tolerance > LI_PART_SLIP ? tolerance - LI_PART_SLIP : LI_PART_SLIP);
  return glayinline_lay_part_floor(past + LI_PART_ONE - 1);
}
/**
 * What the grid's width of the units [start, end) of a line that starts at @p start is short of their exact one, in LI_PART_ONE to
 * the step: more than a step either way where edges add up, each being its own nearest step. A cloned end edge is not in it.
 */
int64_t glayinline_lay_line_rest(const LI_Paragraph * p, size_t start, size_t end);
/** That of a whole line, whose units from @p hang_from on hang: with its cloned end edge, and the edges that do not hang. */
int64_t glayinline_lay_whole_rest(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end);
/** That of what is before the tab @p j's own glyph. */
int64_t glayinline_lay_tab_rest(const LI_Paragraph * p, size_t start, size_t j);
/**
 * The steps unit @p j takes beyond its width on a line that starts at @p start, where the parts add up to them. Every scan of
 * a line's units asks it of each.
 */
static inline int64_t glayinline_lay_unit_steps(const LI_Paragraph * p, size_t start, size_t j) {
  if (!p->part_sums) return 0;
  return glayinline_lay_part_steps(glayinline_lay_line_part(p, start, j + 1))
      - glayinline_lay_part_steps(glayinline_lay_line_part(p, start, j));
}
/**
 * glayinline_lay_over() and glayinline_lay_room_over() where the grid leaves something out or there is a tolerance: @p with is what it
 * leaves out of what stands on the line besides, a hyphen or a mark.
 */
int64_t glayinline_lay_objects_over(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, LI_Part width_part,
    int64_t with);
/** glayinline_lay_room_over() for what a line fills of its room, and not for whether it fits: the tolerance is no part of it. */
int64_t glayinline_lay_filled_over(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, LI_Part width_part);
/**
 * What the width of the units [start, end) with the cloned end edge after them, summed on the grid, is short of when it is held to a
 * room that leaves @p width_part out: the least number of steps with which one is no wider than the other exactly when their
 * lengths are. 0 for a line without an object and without an edge, whose text and whose room are on the grid. Less by what a line may
 * be too long (::GLAYINLINE_ParagraphOptions::fit_tolerance).
 */
static inline int64_t glayinline_lay_over(const LI_Paragraph * p, size_t start, size_t end, LI_Part width_part) {
  if (p->part_sums && !p->objects && end > start) {
    /* Text alone, which the breaker asks of after each unit: the same as below without the edges. */
    const int64_t part = glayinline_lay_line_part(p, start, end);
    const int64_t rest = part - glayinline_lay_part_steps(part) * LI_PART_ONE;
    return rest || p->options.fit_tolerance ? glayinline_lay_past_steps(rest, width_part, p->options.fit_tolerance) : 0;
  }
  return p->part_sums || p->options.fit_tolerance ? glayinline_lay_objects_over(p, start, end, end, width_part, 0) : 0;
}
/** The same with something on the line besides, of which the grid leaves @p with out. */
static inline int64_t glayinline_lay_over_with(const LI_Paragraph * p, size_t start, size_t end, LI_Part width_part,
    int64_t with) {
  return p->part_sums || with || p->options.fit_tolerance ? glayinline_lay_objects_over(p, start, end, end, width_part, with) : 0;
}
/** The same of a whole line, of which what is from @p hang_from on hangs, but for its edges. */
static inline int64_t glayinline_lay_room_over(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end,
    LI_Part width_part) {
  return p->part_sums || p->options.fit_tolerance ? glayinline_lay_objects_over(p, start, hang_from, end, width_part, 0) : 0;
}
/** Past the white space at @p at that a block ellipsis put before it takes away (css-overflow-4). */
size_t glayinline_lay_past_ellipsis_spaces(const LI_Paragraph * p, size_t at);
/** Whether line @p line, which starts at unit @p start_unit, takes the paragraph's indent. */
bool glayinline_lay_line_indented(const LI_Paragraph * p, size_t line, size_t start_unit);
/** Move annotations, and all that is in them, by @p d along the line. */
void glayinline_lay_shift_annotations(GLAYINLINE_LineAnnotation * items, size_t count, double d, bool vertical);
/** Put back what the grid left out along the lines of @p engine in @p out, made from it at @p scale. */
void glayinline_lay_along_exact(const LI_Paragraph * p, const LI_Layout * engine, GLAYINLINE_Layout * out, double scale);

/* break.c */
/** The width of the tab @p j, @p pos from @p origin. */
int64_t glayinline_lay_tab_width_at(const LI_Paragraph * p, size_t j, int64_t pos, int64_t origin);
/** glayinline_lay_eff_width_at() of a tab. */
int64_t glayinline_lay_tab_eff_width(const LI_Paragraph * p, size_t start, size_t j, int64_t pos, int64_t origin);
/** The width of unit @p j on a line that starts at unit @p start, @p pos from @p origin: a tab goes to the next stop. */
static inline int64_t glayinline_lay_eff_width_at(const LI_Paragraph * p, size_t start, size_t j, int64_t pos,
    int64_t origin) {
  const Unit * u = &p->units[j];
  if (u->tab) return glayinline_lay_tab_eff_width(p, start, j, pos, origin);
  return (int64_t)u->width + u->rare->edge_before + u->rare->edge_after + (p->part_sums ? glayinline_lay_unit_steps(p, start, j) : 0);
}
int32_t glayinline_lay_phrase_score_at(const LI_Paragraph * p, size_t line_start, size_t boundary);
/** Whether a line that began at unit @p line_start would end inside a phrase at the opportunity before unit @p boundary, under `auto-phrase`. */
bool glayinline_lay_within_phrase(const LI_Paragraph * p, size_t line_start, size_t boundary);
/** Whether a line after @p run successive lines ended at hyphenation points may end at one (hyphenate-limit-lines). */
bool glayinline_lay_hyphenate_ok(const LI_Paragraph * p, size_t run);
/** Break one line; with @p hyphenate clear, no hyphenation point ends it (hyphenate-limit-lines and -last). */
BreakResult glayinline_lay_break_one_line(const LI_Paragraph * p, size_t start,
    LI_Room room, GFNT_F26Dot6 tab_origin, bool hyphenate, size_t * cand_at,
    GFNT_F26Dot6 * cand_fit);
BreakResult glayinline_lay_break_one_line_to(const LI_Paragraph * p, size_t start, size_t limit, const bool * allowed,
    LI_Room room, GFNT_F26Dot6 tab_origin, bool hyphenate, size_t * cand_at, GFNT_F26Dot6 * cand_fit);
/** Whether lines [first, first + count) keep hyphenate-limit-lines and `hyphenate-limit-last: always` (when @p
 *  ends_paragraph, the last of them is the paragraph's last). */
bool glayinline_lay_hyphen_limits_hold(const LI_Paragraph * p, const size_t * starts, const bool * hyphened,
    size_t first, size_t count, size_t run_before, bool ends_paragraph);
GFNT_F26Dot6 glayinline_lay_line_indent(const LI_Paragraph * p, size_t line, size_t start_unit);
/**
 * How far from its container's start edge a line that starts at @p unit begins, which is where its tab stops are counted
 * from (0 without `tabs_from_container`). A right-to-left line begins at the far end of its room, @p start and @p width,
 * and its container's start edge is the far end of @p container (0 or unbounded: the room is taken to reach it).
 */
GFNT_F26Dot6 glayinline_lay_tab_origin(const LI_Paragraph * p, size_t unit, GFNT_F26Dot6 start, GFNT_F26Dot6 width,
    GFNT_F26Dot6 container);
bool glayinline_lay_indent_band(const LI_Paragraph * p, size_t line, size_t start_unit, LI_Band * band);
/** A candidate line against its place: it fits, it is too wide (so is any longer one), or it is unusable for another reason. */
typedef enum { BALANCE_FITS = 1, BALANCE_TOO_WIDE = 0, BALANCE_UNUSABLE = -1 } BalanceVerdict;
/** Judge the line `[start, end)` as line `slot` of a group, and give its width. */
typedef BalanceVerdict (*BalanceFits)(void * ctx, size_t slot, size_t start, size_t end, bool hyphenated, int64_t * width);
/** The best balance of a group in @p line_count lines that keeps hyphenate-limit-lines after @p run_before successive
 *  hyphenated lines and, where the group @p ends_paragraph, `hyphenate-limit-last: always`. */
bool glayinline_lay_balance_optimum(const LI_Paragraph * p, size_t group_start, size_t group_end, size_t line_count,
    size_t run_before, bool ends_paragraph, BalanceFits fits, void * ctx, size_t * starts, bool * hyphened);
/** Whether line @p index of a group's @p count, after @p run successive hyphenated lines, may end at a hyphenation point:
 *  hyphenate-limit-lines, and `hyphenate-limit-last: always` on the last full line of a group that @p ends_paragraph. */
bool glayinline_lay_hyphen_line_ok(const LI_Paragraph * p, size_t run, size_t index, size_t count, bool ends_paragraph);
/** Whether hyphenate-limit-zone refuses the line [start, end) its hyphenation point in @p room: its last break that is not
 *  one leaves no more than the zone unfilled. */
bool glayinline_lay_zone_refuses(const LI_Paragraph * p, size_t start, size_t end, LI_Room room, int64_t tab_origin);
size_t glayinline_lay_break_lines_balanced(const LI_Paragraph * p, LI_Room room,
    size_t * starts, bool * hyphened, size_t * cand_at, GFNT_F26Dot6 * cand_fit,
    GFNT_F26Dot6 * band_starts, GFNT_F26Dot6 * band_widths);
size_t glayinline_lay_ellipsis_cut(const LI_Paragraph * p, size_t start, size_t end, int64_t tab_origin,
    LI_Room room, LI_Length reserve);
void glayinline_lay_rebalance_kept(const LI_Paragraph * p, LI_Room room, size_t kept, size_t limit,
    LI_Length reserve, size_t * starts, bool * hyphened);
size_t glayinline_lay_clamp_cut(const LI_Paragraph * p, size_t line, size_t start, size_t end, LI_Room room,
    LI_Length reserve);

/* paragraph.c */
GLAYINLINE_Result glayinline_lay_glyph_ink(PGlyph * pg, const GFNT_Face * face, const GFNT_Variation * variation,
    GFNT_F16Dot16 scale,
    const GLAYINLINE_Allocator * allocator);
bool glayinline_lay_face_maps(const GFNT_Face * face, uint32_t cp);
/*
 * A run's ascent, descent, line gap and x-height from its face at the style's size, and the face's units
 * per em in @p upem (NULL when not wanted). A face whose metrics cannot be read (a table missing or
 * corrupt) is font's error, reported at @p offset; only the x-height has a fallback
 * (glayinline_lay_face_height_ratio()), because OS/2 is optional.
 */
GLAYINLINE_Result glayinline_lay_scale_metrics(const GLAYINLINE_Allocator * allocator, const GFNT_Face * face,
    const LI_TextStyle * style, PRun * run, uint16_t * upem, size_t offset, GLAYINLINE_Error * error);
/*
 * Fill a run's inline box from its style. @p p supplies the size of a CSS pixel in the engine's units
 * (LI_ParagraphOptions.caller_scale): half-leading is rounded down to whole CSS pixels, as
 * Chromium does, and a CSS pixel is not 64 of the engine's units once the public API has scaled.
 */
/** The multiple of @p step at or below @p metric; @p metric where the step is not more than zero (glayinline_metric_on_grid()). */
double glayinline_lay_metric_below(double metric, double step);
/**
 * A face's BASE baselines in font units above the origin of its glyphs, for @p script (0 for none) or the usual one. The
 * alphabetic one is the origin itself where the table does not say (`romn`).
 */
typedef struct {
  bool have_ideographic, have_central, have_hanging, have_math;
  int32_t alphabetic, ideographic, central, hanging, math;
} LI_FaceBaselines;
void glayinline_lay_face_baselines(const GFNT_Face * face, const GFNT_Variation * variation, GFNT_Tag script,
    uint16_t upem, LI_FaceBaselines * out);
/** What of a line's @p leading is over its text, in engine units: its half on a whole device pixel, not rounded to a unit. */
double glayinline_lay_half_leading(const LI_Paragraph * p, double leading);
/** Whether a run is measured across the line as its margin box: an inline object, unless it stands for text. */
static inline bool glayinline_lay_atomic(const PRun * run) {
  return run->object && !run->object->as_text;
}
bool glayinline_lay_set_inline_metrics(const LI_Paragraph * p, PRun * run, const LI_TextStyle * style);

/** Give a run of a fallback face the layout bounds of its style's first available font, where its `line-height` is not `normal`. */
GLAYINLINE_Result glayinline_lay_take_first_bounds(const LI_Paragraph * p, PRun * run, const LI_TextStyle * style,
    size_t offset, GLAYINLINE_Error * error);

/*
 * The shaping inputs a style gives font: language, variation, capitals, position and their synthesis, and
 * the size in CSS pixels that a synthetic sub- or superscript's scale depends on (the style's size at the
 * paragraph's caller_scale, not at its internal one). Direction and features are the caller's.
 */
void glayinline_lay_shape_options(const LI_Paragraph * p, const LI_TextStyle * style, GFNT_ShapeOptions * so);

/**
 * Give @p so the text beside characters [@p lo, @p hi) of the @p n of @p cps, so that letters that join keep the forms they have in
 * the whole text: across a line's end inside a word (CSS Text 3, #word-break-shaping), and across a change of
 * size, face or anything else that divides the text (its 7.3). @p collapsed and @p apart are the paragraph's.
 */
void glayinline_lay_shape_beside(const uint32_t * cps, const bool * collapsed, const bool * apart, size_t n, size_t lo, size_t hi,
    GFNT_ShapeOptions * so);

/* The location face @p face of @p style's list (or a provider's face after it) is used at. */
const GFNT_Variation * glayinline_lay_face_variation(const LI_TextStyle * style, size_t face);

/** The index of the style's first available font, whose metrics are the line's and the boxes' (CSS Fonts 4, "font style matching"). */
size_t glayinline_lay_first_face(const LI_TextStyle * style);

/** The same of a caller's style, and in @p variation its location. NULL (and no location) for a style without faces. */
const GFNT_Face * glayinline_lay_first_font(const GLAYINLINE_TextStyle * style, const GFNT_Variation ** variation);

/*
 * The size face @p face_index of @p style's list (@p face; a provider's face after the list counts too) is
 * set at: the span's, or with font-size-adjust the span's times the aspect wanted over the face's own, read
 * at the face's location (documentation/design.md section 2.8). A failure to read the face is reported at
 * @p offset; a size the layout cannot hold is GLAYINLINE_ERR_LIMIT. @p exact, which may be NULL, has it before it is rounded.
 */
GLAYINLINE_Result glayinline_lay_face_size(const LI_Paragraph * p, const LI_TextStyle * style, size_t face_index,
    const GFNT_Face * face, size_t offset, GFNT_F26Dot6 * out, double * exact, GLAYINLINE_Error * error);

/*
 * What a span's size is multiplied by for @p face under font-size-adjust: the aspect @p wanted (or, with @p from_font,
 * the first face's own) over the face's own, 1 for none, 0 for `font-size-adjust: 0`. Needs no paragraph, only an
 * allocator for the shaping it measures with.
 */
GLAYINLINE_Result glayinline_lay_size_adjust_factor(const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_SizeAdjustMetric metric, bool from_font, double wanted, const GFNT_Face * first_face,
    const GFNT_Variation * first_variation, const GFNT_Face * face, const GFNT_Variation * variation, size_t offset,
    double * out, GLAYINLINE_Error * error);

/**
 * An ideographic baseline from the face's BASE table, in font units above the alphabetic baseline: `idtp` or `ideo` for
 * @p edge IDEOGRAPHIC, and `icft` or `icfb` first for IDEOGRAPHIC_INK. False where the face has none.
 */
GLAYINLINE_Result glayinline_lay_text_edge(const GFNT_Face * face, const GFNT_Variation * variation,
    GLAYINLINE_TextEdge edge, bool over, double size, uint16_t upem, double * height, GLAYINLINE_Error * error);
bool glayinline_lay_ideographic_baseline(const GFNT_Face * face, const GFNT_Variation * variation, GLAYINLINE_TextEdge edge,
    bool over, double * out);

/**
 * A face's x-height (@p ex) or cap height over its em, at its location (documentation/design.md section 2.8), the one
 * number for everything that reads either. @p found: the face shows it; false: @p out is what stands in for it.
 */
GLAYINLINE_Result glayinline_lay_face_height_ratio(const GLAYINLINE_Allocator * allocator, const GFNT_Face * face,
    const GFNT_Variation * variation, bool ex, size_t offset, double * out, bool * found, GLAYINLINE_Error * error);

/*
 * A shaped glyph into @p pg: glyph, advance and offsets at @p scale (16.16 pixels per font unit), its synthetic
 * flag, and its ink box, drawn at @p run's synthetic scale when it is synthetic. @p upright takes the vertical
 * advance. Only an OOM is an error.
 */
/* emoji_presentation.c */
/** Whether @p cp is an Emoji Presentation Participating Code Point (CSS Fonts 4, `font-variant-emoji`). */
bool glayinline_lay_emoji_participates(uint32_t cp);
/**
 * The selector the code point at @p i is presented with under @p value: U+FE0E, U+FE0F, or 0 when it asks for
 * none. @p in_text says whether the text has it, as the next code point.
 */
uint32_t glayinline_lay_emoji_selector(const uint32_t * cps, size_t n, size_t i, GLAYINLINE_FontVariantEmoji value,
    bool * in_text);
/** Whether @p face draws in color: it has `COLR`, `SVG `, `CBDT` or `sbix`. */
bool glayinline_lay_face_is_color(const GFNT_Face * face);
/** Whether the list has faces that draw in color and faces that do not. */
bool glayinline_lay_faces_mixed(const GFNT_Face * const * faces, size_t count);
/**
 * gfnt_faces_shape() with `font-variant-emoji`: each participating code point is shaped followed by the selector
 * @p value implies, where the text has none, and the glyphs, clusters and stretches that come back are in the
 * text's own indices. A nonzero @p prefer (U+FE0E or U+FE0F) puts the faces that draw in that presentation first;
 * each stretch's face is still the index into @p faces.
 */
GFNT_Result glayinline_lay_shape_presented(const GFNT_Face * const * faces, size_t face_count, const uint32_t * cps,
    size_t n, const GFNT_ShapeOptions * options, GLAYINLINE_FontVariantEmoji value, uint32_t prefer,
    const GLAYINLINE_Allocator * allocator, GFNT_FaceRuns * out, GFNT_Error * error);

/* collapsed_shape.c */
/**
 * glayinline_lay_shape_presented() of the text without the characters @p removed marks (n flags, or NULL for none).
 * What comes back is in the whole text's indices, and each removed character has a glyph of its own, the space of the
 * face around it with no advance, except one inside another's cluster. Text that is all removed is shaped as it is, and
 * so is text a face with no space sets where another of @p faces has one.
 */
GFNT_Result glayinline_lay_shape_collapsed(const GFNT_Face * const * faces, size_t face_count, const uint32_t * cps,
    const bool * removed, size_t n, const GFNT_ShapeOptions * options, GLAYINLINE_FontVariantEmoji value,
    uint32_t prefer, const GLAYINLINE_Allocator * allocator, GFNT_FaceRuns * out, GFNT_Error * error);

/* reshape.c */
/** Shape the edges of the line of units [ua, ub) again, whose text ends before unit @p text_end (PlacementState::text_end). */
GLAYINLINE_Result glayinline_lay_reshape_line(const LI_Paragraph * p, size_t ua, size_t ub, size_t text_end,
    const GFNT_F26Dot6 * spacing_trim, const GFNT_F26Dot6 * ruby_reclaim, LineReshape * out,
    GLAYINLINE_Error * error);
void glayinline_lay_reshape_free(const LI_Paragraph * p, LineReshape * reshape);

/** Measure the text before each space removed at the end of the text or before a forced break without it (LI_Paragraph.space_kerns). */
GLAYINLINE_Result glayinline_lay_measure_without_spaces(LI_Paragraph * p, GLAYINLINE_Error * error);

/** What the space after unit @p j had done to it, where a line whose text ends before unit @p text_end has removed that space; else NULL. */
const SpaceKern * glayinline_lay_space_kern(const LI_Paragraph * p, size_t j, size_t text_end);

/** Change one feature of a list, or return false to leave it out. */
typedef bool (*FeatureMap)(const void * ctx, GFNT_ShapeFeature * feature);

/**
 * Copies of @p n feature lists, each feature passed through @p map, in one block the caller frees; NULL on no
 * memory. A list with a count of 0 comes out empty.
 */
void * glayinline_lay_map_feature_lists(const GLAYINLINE_Allocator * allocator,
    const GFNT_ShapeFeature * const * lists, const size_t * counts, size_t n, FeatureMap map, const void * ctx,
    const GFNT_ShapeFeature * const ** out_lists, const size_t ** out_counts);

/** The features face @p face of @p style's list takes. */
const GFNT_ShapeFeature * glayinline_lay_face_feature_list(const LI_TextStyle * style, size_t face, size_t * count);

/** A list of a span's features, cut to [from, to) of the whole text and rebased; NULL for none, or on no memory. */
GFNT_ShapeFeature * glayinline_lay_cut_features(const GLAYINLINE_Allocator * allocator,
    const GFNT_ShapeFeature * features, size_t feature_count, size_t span_start, size_t from, size_t to,
    size_t * count);

/**
 * One of font's glyphs of @p run, whose face has @p upem units to the em: its advance at the run's exact size, as the nearest step
 * and the part left out; its offsets and its ink at @p scale.
 */
GLAYINLINE_Result glayinline_lay_take_glyph(PGlyph * pg, const GFNT_ShapedGlyph * sg, const PRun * run,
    const LI_TextStyle * style, uint16_t upem, GFNT_F16Dot16 scale, bool upright, const GLAYINLINE_Allocator * allocator);

/* annotation.c */
bool glayinline_lay_annotation_tree_valid(const LI_Annotation * items, size_t count, size_t text_length, size_t parent_start, size_t parent_end, size_t depth);
bool glayinline_lay_annotation_byte_cp(const LI_Paragraph * p, size_t byte, size_t * cp);
/**
 * What a slice of an annotation's text is shaped with: its own spans and boxes cut to the slice (@p from giving each
 * box's index in the annotation's, NULL where every box is kept as it is), or one span of the style given.
 */
typedef struct {
  LI_TextSpan one;
  LI_TextSpan * spans;   // @p one, or allocated
  size_t span_count;
  LI_InlineBox * boxes;
  size_t box_count;
  size_t * from;
  unsigned char * cut;   // 1 where a box goes on before the slice, 2 after it, as LI_Annotation::box_cut
} LI_AnnotationContent;

/** Cut annotation @p a's spans and boxes to its text bytes [@p start, @p end) (see LI_AnnotationContent). */
GLAYINLINE_Result glayinline_lay_annotation_content(const GLAYINLINE_Allocator * allocator, const LI_Annotation * a,
    const LI_TextStyle * style, size_t start, size_t end, LI_AnnotationContent * out);

/** The bytes of the nearest ruby base box at or around box @p b (1-based); false where it is in none, or has no units. */
bool glayinline_lay_box_base(const LI_Paragraph * p, size_t b, size_t * start, size_t * end);
/** Whether box @p b holds, or is, an outer ruby's base box that holds @p base_box: its edges are not that column's. */
bool glayinline_lay_box_outside_base(const LI_Paragraph * p, size_t b, size_t base_box);

/** Point the @p children of annotation @p a at its boxes as cut to [@p start, @p end) of its text. */
void glayinline_lay_annotation_cut_base_boxes(const LI_Annotation * a, size_t start, size_t end,
    LI_Annotation * children, size_t child_count);

/** Free what glayinline_lay_annotation_content() made, which may have failed partway. */
void glayinline_lay_annotation_content_free(const GLAYINLINE_Allocator * allocator, LI_AnnotationContent * content);

/** Copy annotation @p a's own spans, boxes and box map into @p out, which is a copy of it; on failure none is kept. */
GLAYINLINE_Result glayinline_lay_annotation_content_copy(const GLAYINLINE_Allocator * allocator,
    const LI_Annotation * a, LI_Annotation * out);

/** Free what glayinline_lay_annotation_content_copy() made. */
void glayinline_lay_annotation_content_release(const GLAYINLINE_Allocator * allocator, LI_Annotation * a);

/**
 * Give the line of annotation @p a the strut of its annotation container where the annotation is moved by its own
 * `vertical-align`, so that it is moved from that strut's baseline (in @p storage, which must outlive the call that
 * creates the paragraph); else leave @p options as they are.
 */
void glayinline_lay_annotation_strut(const LI_Annotation * a, LI_ParagraphOptions * options, LI_TextStyle * storage);

/** Whether unit @p u is the block ellipsis mark's (ParagraphOptions.block_ellipsis_box), which is no ruby's base. */
static inline bool glayinline_lay_in_mark(const LI_Paragraph * p, size_t u) {
  return p->ell_box_hi && u >= p->ell_box_lo && u < p->ell_box_hi;
}

/**
 * The base direction of annotation @p a's text in paragraph @p p, read at creation: its own `direction` where it has
 * one, else the nearest of its ruby box (its base box's parent) and the boxes round its base that has one, else the
 * paragraph's (css-ruby-1 3.5: an annotation inherits its container's direction). Emphasis marks are first-strong.
 */
GFNT_BidiDirection glayinline_lay_annotation_direction(const LI_Paragraph * p, const LI_Annotation * a);

/** Set @p options to spread an annotation's text as its ruby-align says, where it is narrower than its base. */
void glayinline_lay_annotation_spread(const LI_Annotation * a, LI_ParagraphOptions * options);

void glayinline_lay_annotation_white_space(const LI_Annotation * a, LI_ParagraphOptions * options);
/**
 * Where inter-character annotation @p annotation's box lies across a line of units [start, end), from the baseline
 * (negative above it): from the top of its base's content box there, or centered on it, and as tall as that box or its
 * own column if that is longer (css-ruby-1, "Inter-character Ruby Layout").
 */
bool glayinline_lay_inter_character_span(const LI_Paragraph * p, const PAnnotation * annotation, size_t start,
    size_t end, double line_ascent, double line_descent, double * top, double * bottom);
/** The unit an inter-character annotation is spliced in after: its base's rightmost. */
size_t glayinline_lay_inter_character_unit(const LI_Paragraph * p, const PAnnotation * a);
/** The thickness of an inter-character annotation's column: the room it takes along the base's line. */
GFNT_F26Dot6 glayinline_lay_inter_character_width(const PAnnotation * a);
/** Set an inter-character annotation's text in a `vertical-rl` column. */
void glayinline_lay_annotation_writing_mode(const LI_Annotation * a, LI_ParagraphOptions * options);
GLAYINLINE_Result glayinline_lay_create_annotations(LI_Paragraph * p, const char * text, const LI_Annotation * items,
    size_t count, GLAYINLINE_Error * error);
/** The room one unit of a ruby base takes before and after its content of the base's @p extra, by `ruby-align`. */
/**
 * Where the text of ruby annotation @p a is divided where its base is divided at code point @p base_cp: at the soft wrap
 * opportunity in it (or its start or end) nearest to the same share of its text, the later of two as near; so text
 * with no opportunity in it stays whole, on the first piece (css-ruby-1, "Breaking Within Bases"). A code point of the
 * annotation's own text.
 */
size_t glayinline_lay_annotation_split(const PAnnotation * a, size_t base_cp);
void glayinline_lay_ruby_unit_space(const LI_Paragraph * p, const PAnnotation * annotation, size_t unit,
    GFNT_F26Dot6 extra, GFNT_F26Dot6 * lead, GFNT_F26Dot6 * trail);
/** The same of the piece [@p lo, @p hi) of the base, by itself. */
void glayinline_lay_ruby_unit_space_in(const LI_Paragraph * p, const PAnnotation * annotation, size_t lo, size_t hi,
    size_t unit, GFNT_F26Dot6 extra, GFNT_F26Dot6 * lead, GFNT_F26Dot6 * trail);

/** Note where the text of @p a, over a base that a soft wrap may divide, is divided itself, and its advance up to each unit. */
GLAYINLINE_Result glayinline_lay_ruby_note_text(const GLAYINLINE_Allocator * allocator, PAnnotation * a);
/** Whether the line of units [@p start, @p end) holds a piece of the base of @p head that a soft wrap made. */
bool glayinline_lay_ruby_divided(const LI_Paragraph * p, const PAnnotation * head, size_t start, size_t end);
/** Of such a line, the unit its piece of the base ends before where that ends the line: past it are spaces that hang. Else SIZE_MAX. */
size_t glayinline_lay_ruby_piece_end(const LI_Paragraph * p, const PAnnotation * head, size_t start, size_t end);
/**
 * By how much the line of units [@p start, @p end) is wider than its units add up to, for the bases it divides: each piece
 * is as wide as the wider of itself and its piece of the annotations, not as its share of the whole base. With
 * @p narrower and @p reclaim, what each unit gives back for that is added to them, less than nothing where it takes more:
 * by unit, and by glyph as glayinline_lay_measure_line() has it.
 */
int64_t glayinline_lay_ruby_pieces(const LI_Paragraph * p, size_t start, size_t end, GFNT_F26Dot6 * narrower,
    GFNT_F26Dot6 * reclaim);
/** Where the outermost divisible base that goes on after unit @p unit ends, or 0 where none does. */
size_t glayinline_lay_ruby_inside(const LI_Paragraph * p, size_t unit);
/** Where the outermost base ends that a soft wrap before unit @p start divides, or 0 where it divides none. */
size_t glayinline_lay_ruby_goes_on(const LI_Paragraph * p, size_t start);

/**
 * Whether there is a justification opportunity between unit @p j of @p p and the next before @p hi that is not passed over
 * (glayinline_lay_passed_over(); false for one that is, and with none after it) by text-justify @p mode, for
 * ruby-align (Han, Kana and Hangul inter-character under auto) and for ::GLAYINLINE_JUSTIFY_RUBY, which a ruby
 * annotation's own text has.
 */
bool glayinline_lay_ruby_opportunity(const LI_Paragraph * p, size_t j, size_t hi, GLAYINLINE_Justify mode);

/** The ruby-align a base takes: its own where it was given one, else its annotation's. */
GLAYINLINE_AnnotationAlign glayinline_lay_base_align(const PAnnotation * annotation);
/** The units that hold any of bytes [@p start, @p end) of the paragraph's text, into [@p lo, @p hi). */
void glayinline_lay_units_of(const LI_Paragraph * p, size_t start, size_t end, size_t * lo, size_t * hi);

/** Make the index of the paragraph's annotations, whose units are known: PAnnotation::base_head and base_next too. */
GLAYINLINE_Result glayinline_lay_index_annotations(LI_Paragraph * p);
/**
 * The next annotation that begins at or before unit @p hi and ends at or after unit @p lo, those that only touch the
 * range included, in the order they begin. @p at is 0 for the first and then what the call before returned.
 *
 * @return 0 when there is none, and then @p index is not set.
 */
size_t glayinline_lay_next_annotation(const LI_Paragraph * p, size_t at, size_t lo, size_t hi, size_t * index);

/** The first ruby on the same base as @p annotation, which sets how the base is spaced. */
const PAnnotation * glayinline_lay_ruby_head(const LI_Paragraph * p, const PAnnotation * annotation);
/** The blank room beside ruby bases, gathered along a line; all zero before the line's first unit. */
typedef struct {
  size_t cursor;
  int phase;            // of the gives at one unit: what hangs over one neighbor, over spaces after, over spaces before
  size_t after;         // the unit after a base that hangs over the spaces which began there, or 0
  int64_t blank;        // the blank room that ends before the unit at hand, to the nearest step
  int64_t blank_part;   // what the grid leaves out of it
  int64_t given;        // how much of it the base before it hangs over
  size_t ends;          // @c after, for the gives at this unit
  int64_t given_now, before, sum;
  size_t line_start;
  size_t line_end;      // the unit the line ends before, where that is known, or 0: a base it divides hangs over nothing
  /* What the divisible bases begun on the line hang over what is before them, which a line that ends inside one takes back. */
  struct {
    size_t unit_end;
    GFNT_F26Dot6 amount;
  } hung[4];
} LI_RubyReach;
/** Room a base gives back: unit @c base is @c amount narrower, on its logical end where @c at_end. */
typedef struct {
  size_t head, base;
  GFNT_F26Dot6 amount;
  bool at_end;
} LI_RubyGive;
/** Note a give of the line, for glayinline_lay_ruby_hung(). */
void glayinline_lay_ruby_note_give(const LI_Paragraph * p, LI_RubyReach * at, const LI_RubyGive * give);
/** What bases that go on after a line that ends before unit @p end were let hang over, which such a line takes back. */
int64_t glayinline_lay_ruby_hung(const LI_RubyReach * at, size_t end);
/** Go to unit @p unit of a line from @p line_start: before its gives, and before glayinline_lay_ruby_past() of it. */
void glayinline_lay_ruby_reach(const LI_Paragraph * p, size_t line_start, size_t unit, LI_RubyReach * at);
/** Go past unit @p unit, which takes @p advance on the line. */
void glayinline_lay_ruby_past(const LI_Paragraph * p, size_t unit, int64_t advance, LI_RubyReach * at);
/** The part of glayinline_lay_ruby_giveback() for ruby over spaces. */
bool glayinline_lay_ruby_give_spaces(const LI_Paragraph * p, size_t unit, LI_RubyReach * at, LI_RubyGive * give);
/** Whether the widest ruby over the base of @p head is wider than it and hangs over spaces, as `ruby-overhang: spaces`. */
bool glayinline_lay_ruby_over_spaces(const LI_Paragraph * p, const PAnnotation * head);
/**
 * What ruby gives back of its base's room at the start of unit @p unit of a line from @p line_start, because it hangs
 * over what is there: a base that ends before @p unit hangs over it, and one that begins at @p unit hangs over the unit
 * before. Ruby over spaces hangs over all of them, and what it hangs over after its base can change with each unit that
 * follows: a give can then be negative, and the sum counts. Call it until it returns false, after
 * glayinline_lay_ruby_reach().
 */
bool glayinline_lay_ruby_giveback(const LI_Paragraph * p, size_t line_start, size_t unit, LI_RubyReach * at,
    LI_RubyGive * give);
/**
 * How far the ruby on one base hangs over the neighbors of units [@p line_start, @p line_end): @p before over the unit
 * logically before the base and @p after over the one logically after it. @p head is from glayinline_lay_ruby_head().
 * Ruby over spaces is in @p reclaim, which glayinline_lay_measure_line() filled for the line; NULL leaves it out.
 */
void glayinline_lay_ruby_overhang(const LI_Paragraph * p, const PAnnotation * head, size_t line_start,
    size_t line_end, const GFNT_F26Dot6 * reclaim, GFNT_F26Dot6 * before, GFNT_F26Dot6 * after);

/* kashida_layout.c */
GLAYINLINE_Result glayinline_lay_kashida_fit(const LI_Paragraph * p, const KPoint * pt, GFNT_F26Dot6 share,
    PGlyph * out, KReshape * k, bool * fits, GLAYINLINE_Error * error);
GLAYINLINE_Result glayinline_lay_find_kashida(LI_Paragraph * p, GLAYINLINE_Error * error);

/* hyphenate.c */
GLAYINLINE_Result glayinline_lay_mark_hyphens(LI_Paragraph * p, const char * text, const size_t * span_cp,
    GLAYINLINE_Error * error);

/* orientation.c */
bool glayinline_lay_inherits_orientation(uint32_t cp);

/**
 * Whether @p cp is of a vertical script whose horizontal form is turned a quarter: `text-orientation: upright` sets one "with their intrinsic
 * orientation" (CSS Writing Modes 4, 5.1), which is that of a line of it turned clockwise. The two are of the table in Appendix A of that text;
 * the others there stand upright, or go up the line, which nothing sets.
 */
bool glayinline_lay_turned_script(uint32_t cp);
/*
 * How @p cp sits in vertical text (ORI_UPRIGHT or ORI_SIDEWAYS), in @p out. A transformed-rotated character
 * is shaped both ways to see whether the face has a vertical form; a failure of that shaping (OOM
 * included) is returned, never taken for "no vertical form".
 */
GLAYINLINE_Result glayinline_lay_char_orientation(const LI_Paragraph * p, const LI_TextStyle * style,
    uint32_t cp, size_t offset, uint8_t * out, GLAYINLINE_Error * error);
/* The run orientation (GLAYINLINE_ORIENT_RUN_*) of text that begins with @p cp, in @p out; @p offset is
 * where a failure is reported. */
GLAYINLINE_Result glayinline_lay_string_orientation(const LI_Paragraph * p, size_t span, uint32_t cp,
    size_t offset, uint8_t * out, GLAYINLINE_Error * error);
/* A span's text-orientation: its own, or the paragraph's. */
GLAYINLINE_TextOrientation glayinline_lay_orientation_of(const LI_Paragraph * p, const LI_TextStyle * style);

/* transform.c */
/** Whether @p value is a `word-space-transform` value: none, or one space with auto-phrase or without. */
bool glayinline_lay_word_space_transform_valid(unsigned value);
/**
 * The text transforms of each span (`text-transform`, `word-space-transform`). @p edge_word_space, when not NULL, has
 * the `word-space-transform` that holds at each span edge (span_count + 1 entries; entry s for the edge before span s).
 */
GLAYINLINE_Result glayinline_lay_transform_case(const uint32_t * source, size_t source_length,
    const size_t * source_bytes, const LI_TextSpan * spans, size_t span_count,
    const size_t * source_span_cp, const uint8_t * span_ws, const unsigned * edge_word_space,
    const size_t * separator_box,
    const GLAYINLINE_Allocator * allocator,
    uint32_t ** result_cps, size_t ** result_bytes, size_t * result_length,
    size_t ** result_span_cp, size_t ** result_source_to_layout);

/* annotation_line.c */
void glayinline_lay_free_line_annotation_tree(const GLAYINLINE_Allocator * allocator,
    LI_LineAnnotation * annotations, size_t count);
GLAYINLINE_Result glayinline_lay_shape_default_emphasis(const LI_Paragraph * p, const PAnnotation * source,
    uint32_t cp, PAnnotation * shaped, GLAYINLINE_Error * error);
/** Place the annotations of @p lines; @p reclaim is glayinline_lay_measure_line()'s, as it left it for all of them. */
GLAYINLINE_Result glayinline_lay_add_line_annotations(const LI_Paragraph * p, LI_Line * lines,
    size_t line_count, const GFNT_F26Dot6 * reclaim, GLAYINLINE_Error * error);

/* line_measure.c */
GLAYINLINE_Result glayinline_lay_shape_string(const LI_Paragraph * p, size_t span,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force,
    GLAYINLINE_Error * error);
GLAYINLINE_Result glayinline_lay_shape_string_dir(const LI_Paragraph * p, size_t span,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force, int rtl,
    size_t cap, GLAYINLINE_Error * error);
GLAYINLINE_Result glayinline_lay_shape_string_face(const LI_Paragraph * p, size_t span, size_t face, GFNT_Tag feature,
    const uint32_t * text, size_t text_count,
    PGlyph * glyphs, size_t * count, GFNT_F26Dot6 * total, PRun * run, int force, int rtl,
    size_t cap, GLAYINLINE_Error * error);
/** Whether @p annotation stands on the line-over side: the right side of a vertical line. */
bool glayinline_lay_annotation_over(const LI_Paragraph * p, const PAnnotation * annotation);
/**
 * Whether the paragraph's dominant baseline is central (css-inline-3, dominant-baseline: auto): a vertical writing
 * mode whose text-orientation is not sideways. Its lines are then measured about the central baselines of what is on
 * them, not the alphabetic ones.
 */
bool glayinline_lay_central(const LI_Paragraph * p);
/** @p kind with `auto` resolved for the paragraph: central in a column of glayinline_lay_central(), else alphabetic. */
GLAYINLINE_DominantBaseline glayinline_lay_resolve_baseline(const LI_Paragraph * p, GLAYINLINE_DominantBaseline kind);
/** @p style's dominant baseline, `auto` resolved by its own text-orientation in a column. */
GLAYINLINE_DominantBaseline glayinline_lay_style_baseline(const LI_Paragraph * p, const LI_TextStyle * style);
/** The height of @p run's face's baseline @p kind above its alphabetic baseline. */
double glayinline_lay_baseline_height(const LI_Paragraph * p, const PRun * run, GLAYINLINE_DominantBaseline kind);
/** The characters a line broken at a hyphenation opportunity in span @p span shows: its hyphenate-character. */
const uint32_t * glayinline_lay_hyphen_text(const LI_Paragraph * p, size_t span, size_t * count);
/**
 * The letter-spacing between the hyphen after unit @p last and that unit. A unit's spacing is on its right: in left-to-right
 * text it is there already, and in right-to-left text, where the hyphen is on the left, it is the hyphen's own.
 */
LI_Length glayinline_lay_hyphen_spacing(const LI_Paragraph * p, const Unit * last);
/** What the hyphen after unit @p last takes of a line, its letter-spacing with it, and in @p part what the grid leaves out. */
int64_t glayinline_lay_hyphen_room(const LI_Paragraph * p, const Unit * last, int64_t * part);
/**
 * The room the hyphen after unit @p last adds to the line [@p start, @p end), of which what is from @p hang_from on hangs, where
 * that is held to a room that leaves @p width_part out: with glayinline_lay_room_over() of the line without it.
 */
int64_t glayinline_lay_hyphen_over(const LI_Paragraph * p, size_t start, size_t hang_from, size_t end, const Unit * last,
    LI_Part width_part);

/**
 * How far from the line's baseline (its center, in a vertical line) the content area of units
 * [@p unit_lo, @p unit_hi) reaches on one side. A mark stands against it.
 */
bool glayinline_lay_content_edge(const LI_Paragraph * p, size_t unit_lo, size_t unit_hi, bool over,
    size_t line_lo, size_t line_hi,
    double line_ascent, double line_descent, double * out);

/**
 * As glayinline_lay_content_edge, for the base of @p annotation on units [@p unit_lo, @p unit_hi): its text, and the
 * content area of each of its base boxes over them, where the line puts the box.
 */
bool glayinline_lay_base_edge(const LI_Paragraph * p, const PAnnotation * annotation, size_t unit_lo,
    size_t unit_hi, bool over, size_t line_lo, size_t line_hi,
    double line_ascent, double line_descent, double * out);

/**
 * The distance from the baseline or center to the near edge of annotation @p index over units [@p unit_lo,
 * @p unit_hi): past its base and what stands between. The annotations of one level of one ruby are one row, so theirs
 * is past the tallest of the ruby's bases and of what its other columns hold (css-ruby-1 "Block-axis Interlinear
 * Layout").
 */
bool glayinline_lay_annotation_edge(const LI_Paragraph * p, size_t index, size_t unit_lo, size_t unit_hi,
    size_t line_lo, size_t line_hi, double line_ascent, double line_descent, double * out);
/**
 * The thickness of the marks on the same side that stand between the content and annotation @p index:
 * for an emphasis mark every ruby over its units, and for any annotation the earlier ones of its kind.
 */
double glayinline_lay_annotation_inside(const LI_Paragraph * p, size_t index, size_t unit_lo, size_t unit_hi,
    size_t line_lo, size_t line_hi, bool nested_only);

/**
 * The ascent and descent of the track annotation @p index is in on the line of units [@p line_lo, @p line_hi): its
 * own, or where it shares its level of one ruby's track, the most of those of the level on that line, for each line
 * of a ruby broken across lines holds its own annotation containers (css-ruby-1 "Block-axis Interlinear Layout").
 */
void glayinline_lay_annotation_track(const LI_Paragraph * p, size_t index, size_t line_lo, size_t line_hi,
    double * ascent, double * descent);

/**
 * How far one side of an annotation's track reaches from its baseline: its line's @p reach and the annotation's @p edge there.
 * A negative edge takes no more than the line has, so the track never ends before the baseline.
 */
static inline double glayinline_lay_annotation_side(double reach, double edge) {
  const double side = reach + edge;
  return side >= 0 ? side : edge >= 0 ? side : reach < 0 ? reach : 0;
}

/** As glayinline_lay_annotation_track(), its ascent and descent added. */
double glayinline_lay_annotation_thickness(const LI_Paragraph * p, size_t index, size_t line_lo, size_t line_hi);

/** A run's or box's alignment and shift against @p parent, the strut of what holds it. */
double glayinline_lay_own_shift(const PRun * run, const PRun * parent);

/** Whether a run is placed against the line's top or bottom, itself or with a box that holds it. */
bool glayinline_lay_run_anchored(const LI_Paragraph * p, const PRun * run);

/** The empties of the line [lo, hi), as a range of indices. */
void glayinline_lay_line_empties(const LI_Paragraph * p, size_t lo, size_t hi, size_t * first, size_t * end);

/** What moves with a top- or bottom-aligned box on one line, kept between calls for that line; zero for none. */
typedef struct {
  size_t anchor;
  double top, bottom;
} AnchorExtent;

/** Gather what lines ask of the inline boxes, when they are made. Returns false when memory runs out. */
bool glayinline_lay_index_boxes(LI_Paragraph * p);

/** Where box @p index (1 + its place) has its baseline above that of the line [lo, hi). */
double glayinline_lay_box_shift(const LI_Paragraph * p, size_t index, size_t lo, size_t hi,
    double line_ascent, double line_descent, AnchorExtent * kept);

/** How far a run's baseline is above the line's, for the line of units [@p line_lo, @p line_hi). */
bool glayinline_lay_inline_shift(const LI_Paragraph * p, const PRun * run, size_t line_lo, size_t line_hi,
    double line_ascent, double line_descent, AnchorExtent * kept, double * out);
/** Round the height of @p line, which has not been, up to the paragraph's step (LI_ParagraphOptions::line_height_step). */
void glayinline_lay_step_line(const LI_Paragraph * p, LayoutLineState * line);

/** What the lines beside one another in a line box need of it. It begins as zeros. */
typedef struct {
  double ascent, descent;                   // the greatest about the baseline, steps left out, not rounded
  double level_ascent, level_descent;       // the same without what stands at an edge of the line box
  double bare_ascent, bare_descent;         // the first two without what ruby and emphasis marks add
  double level_bare_ascent, level_bare_descent; // and the next two without it
  double loose_ascent, loose_descent;       // whether anything does, and grows a line there
  double tallest, gap, over_growth, under_growth;
  GFNT_F26Dot6 plain_thickness;             // the greatest height of a run
  bool any, inline_mode, invalid;
} LI_SharedBox;

void glayinline_lay_share_box(LI_SharedBox * box, const LayoutLineState * line);

/** Give @p line the ascent, descent, growths and thickness of @p box: what one line of all the text in it would have, rounded to a step. */
void glayinline_lay_shared_box(const LI_Paragraph * p, const LI_SharedBox * box, LayoutLineState * line);

LayoutLineState glayinline_lay_measure_line(const LI_Paragraph * p, size_t start, size_t end,
    LI_Room room, GFNT_F26Dot6 top_y, GFNT_F26Dot6 tab_origin, GFNT_F26Dot6 * ew,
    GFNT_F26Dot6 * tabadv, GFNT_F26Dot6 * ruby_reclaim, GFNT_F26Dot6 * spacing_trim);

/* justify.c */
GLAYINLINE_Result glayinline_lay_justify_line(JustificationState * state, LI_Line * line,
    size_t ua, size_t ub, size_t hang_from, GFNT_F26Dot6 natural, GFNT_F26Dot6 width,
    size_t li, size_t total_lines, bool bounded, bool truncated,
    GFNT_F26Dot6 * extra, GFNT_F26Dot6 * extra_rem, GLAYINLINE_Error * error);

/* line_place.c */
void glayinline_lay_place_line(PlacementState * state, LI_Line * line, size_t slice_count);
LI_Rect glayinline_lay_align_lines(const LI_Paragraph * p, LI_Line * lines, size_t line_count,
    const size_t * starts, size_t line_base,
    const GFNT_F26Dot6 * band_starts, const GFNT_F26Dot6 * band_widths,
    GFNT_F26Dot6 default_width, GFNT_F26Dot6 widest, GFNT_F26Dot6 block_extent, bool vertical);

/* flow_wrap.c */
void glayinline_lay_flow_wrap_optimize(const LI_Paragraph * p,
    const LI_LineConstraint * constraint, LayoutState * state);
size_t glayinline_lay_boxes_wrap_optimize(const LI_Paragraph * p, LayoutState * state, size_t * ends);
void glayinline_lay_flow_avoid_short_last_line(const LI_Paragraph * p,
    const LI_LineConstraint * constraint, LayoutState * state);

/* flow_anchors.c */
/** Where a flow's anchor stands among the units. */
typedef struct {
  size_t unit;     // the first unit at or after it
  size_t live;     // 1 + the last unit before it that did not collapse away, or 0
  size_t empty_lo, empty_split, empty_hi; // the empty boxes between those two units: [empty_lo, empty_split) are before it
  bool stays;      // it goes with the text before it where a line ends between the two
} FlowAnchorAt;

/** The anchors of one flow. */
typedef struct {
  const LI_Paragraph * paragraph;
  const GLAYINLINE_FlowAnchor * anchors;
  FlowAnchorAt * at;
  size_t count;
  size_t first;          // the first that the lines before the flow did not have
  int64_t * empty_sum;   // the edges of the empty boxes before each
  int64_t * empty_part;  // and what the grid leaves out of them
} FlowAnchors;

/** The room of a line's units, added up from anchor to anchor. */
typedef struct {
  size_t from, at;          // the line's first unit, and the one the sums stop before
  int64_t width;            // of [from, at)
  int64_t hangs, removed;   // of that, white space at its end that would hang there, and the collapsible of it
  int64_t hangs_part, removed_part; // what the grid leaves out of those, in LI_PART_ONE to the step
} FlowAnchorSum;

GLAYINLINE_Result glayinline_lay_flow_anchors_init(FlowAnchors * out, const LI_Paragraph * p, const LI_FlowSpec * spec,
    GLAYINLINE_Error * error);
void glayinline_lay_flow_anchors_free(FlowAnchors * a);
/** Whether anchor @p i, on no line before it, is on the line of units [from, to). True of all before one it is true of. */
bool glayinline_lay_flow_anchor_on(const FlowAnchors * a, size_t i, size_t from, size_t to);
/** Whether nothing is before anchor @p i on a line that begins at unit @p from. */
bool glayinline_lay_flow_anchor_leads(const FlowAnchors * a, size_t i, size_t from);
/** Whether that is so of every anchor, on the paragraph's first line. */
bool glayinline_lay_flow_anchors_lead(const FlowAnchors * a);
/** ::GLAYINLINE_FlowEvent::used for anchor @p i: @p ew are the line's measured widths, @p sum goes on from the anchor before.
 *  @p used_part receives what it leaves out. */
GFNT_F26Dot6 glayinline_lay_flow_anchor_used(const FlowAnchors * a, size_t i, FlowAnchorSum * sum, const GFNT_F26Dot6 * ew,
    size_t hang_from, LI_Room room, LI_Part * used_part);

/* hit.c */
/** Whether an anchor is a place in the text. */
bool glayinline_lay_anchor_valid(const LI_Paragraph * p, const GLAYINLINE_FlowAnchor * anchor);
/** Whether an anchor where a line ends goes with what follows: after a forced break, or in a box that begins there. */
bool glayinline_lay_anchor_goes_on(const LI_Paragraph * p, const GLAYINLINE_FlowAnchor * anchor);

/* boxes.c */
/** The line `hyphenate-limit-last` forbids the hyphenation point the flow ended it at, or SIZE_MAX. */
size_t glayinline_lay_flow_last_hyphen(const LI_Paragraph * p, const LI_FlowSpec * spec, const LayoutState * state);
/** The first unit that begins at or after @p byte, or the unit count. */
size_t glayinline_lay_unit_at(const LI_Paragraph * p, size_t byte);

GLAYINLINE_Result glayinline_lay_flow_boxes(const LI_Paragraph * p, const LI_FlowSpec * spec, LayoutState * state,
    GLAYINLINE_Error * error);

/* columns.c */
bool glayinline_lay_layout_union_rect(LI_Rect * bounds, const LI_Rect * rect);

/**
 * What a public function leaves in its caller's error: nothing on success, and on failure a record of @p result,
 * the one @p found holds when it is of that failure, else a plain one. Every public function with an error ends
 * here, so a path inside that returns a code alone is still recorded.
 */
static inline GLAYINLINE_Result glayinline_lay_recorded(GLAYINLINE_Error * error, GLAYINLINE_Result result,
    const GLAYINLINE_Error * found) {
  if (result != GLAYINLINE_OK && error) {
    if (found->result == result && found->message) {
      *error = *found;
    }
    else {
      glayinline_error_set(error, result, 0, GFNT_GLYPH_NONE,
          result == GLAYINLINE_ERR_OOM ? "out of memory" : glayinline_result_string(result));
    }
  }
  return result;
}

/** The text properties of character @p cp: its innermost box's. */
static inline const GLAYINLINE_TextRules * glayinline_lay_cp_rules(const LI_Paragraph * p, size_t cp) {
  return &p->rules[p->cp_rules ? p->cp_rules[cp] : 0];
}

/**
 * The text properties that decide the soft wrap opportunity after unit @p u (css-text-4 5.1): a space's own box's, and
 * else those of the innermost box holding both sides.
 */
static inline const GLAYINLINE_TextRules * glayinline_lay_unit_rules(const LI_Paragraph * p, const Unit * u) {
  if (!p->cp_rules) return &p->rules[0];
  return u->space ? &p->rules[p->cp_rules[u->cp_start]] : &p->rules[p->bound_rules[u->cp_end]];
}

/**
 * The rules that say whether a word may be cut at the end of @p u, by `word-break: break-all` or to stop an overflow:
 * those of the box holding the character before the cut. CSS Text 3, 5.1 leaves it undefined which box says so at a
 * box's edge; Chromium asks the character before, so a box's break-all reaches past its last character and not before
 * its first.
 */
static inline const GLAYINLINE_TextRules * glayinline_lay_cut_rules(const LI_Paragraph * p, const Unit * u) {
  return !p->cp_rules ? &p->rules[0] : &p->rules[p->cp_rules[u->space ? u->cp_start : u->cp_end - 1]];
}

/** Whether the rules allow a break at a cluster boundary that nothing else gives. */
static inline bool glayinline_lay_rules_emergency(const GLAYINLINE_TextRules * r) {
  return r->overflow_wrap != GLAYINLINE_OVERFLOW_WRAP_NORMAL || r->word_break == GLAYINLINE_WORD_BREAK_BREAK_ALL
      || r->word_break == GLAYINLINE_WORD_BREAK_BREAK_WORD;
}

/** Whether runs of white space collapse (CSS "collapsible"), so that none stands at a line's end. */
static inline bool glayinline_lay_spaces_collapse(GLAYINLINE_WhiteSpaceCollapse collapse) {
  return collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE
      || collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS
      || collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD;
}

/*
 * The white-space pair of one character is a byte: its `white-space-collapse` value, with GLAYINLINE_WS_NO_WRAP set for
 * `text-wrap-mode: nowrap`.
 */
#define GLAYINLINE_WS_NO_WRAP 0x80u

static inline uint8_t glayinline_lay_ws_pack(GLAYINLINE_WhiteSpaceCollapse collapse, bool no_wrap) {
  return (uint8_t)((unsigned)collapse | (no_wrap ? GLAYINLINE_WS_NO_WRAP : 0u));
}

static inline GLAYINLINE_WhiteSpaceCollapse glayinline_lay_ws_collapse(uint8_t ws) {
  return (GLAYINLINE_WhiteSpaceCollapse)(ws & ~GLAYINLINE_WS_NO_WRAP);
}

static inline GLAYINLINE_WhiteSpaceCollapse glayinline_lay_unit_collapse(const LI_Paragraph * p, const Unit * u) {
  return glayinline_lay_ws_collapse(p->cp_ws[u->cp_start]);
}

/** Whether a unit's spaces are kept and its text does not wrap (CSS `pre`): they do not hang. */
static inline bool glayinline_lay_preformatted(const LI_Paragraph * p, const Unit * u) {
  const GLAYINLINE_WhiteSpaceCollapse collapse = glayinline_lay_unit_collapse(p, u);

  return (p->cp_ws[u->cp_start] & GLAYINLINE_WS_NO_WRAP) && (collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE
      || collapse == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES);
}

/** Whether a space unit at a line's end takes no room: all but `break-spaces` and preformatted text. */
static inline bool glayinline_lay_spaces_hang(const LI_Paragraph * p, const Unit * u) {
  return glayinline_lay_unit_collapse(p, u) != GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES
      && !glayinline_lay_preformatted(p, u);
}

/** Whether a space that ends a line is removed there (css-text-3 4.1.2, phase II): a collapsible one, which U+3000 is not. */
static inline bool glayinline_lay_space_goes(const LI_Paragraph * p, const Unit * u) {
  return u->space && !u->hard && glayinline_lay_spaces_collapse(glayinline_lay_unit_collapse(p, u))
      && p->cps[u->cp_start] != 0x3000;
}

/** Whether a unit is white space that justification widens: not an Ogham space mark, a space only in that a line's end removes it. */
static inline bool glayinline_lay_space_widens(const LI_Paragraph * p, const Unit * u) {
  return u->space && p->cps[u->cp_start] != 0x1680;
}

/** Whether a unit is the CR of a CR LF that breaks the line, or any other kept segment break: no text, and takes no room. */
static inline bool glayinline_lay_unit_of_break(const LI_Paragraph * p, const Unit * u) {
  return u->hard || (u->space && u < p->units + p->unit_count - 1 && u[1].hard && p->cps[u->cp_end - 1] == 0x0D
      && p->cps[u[1].cp_start] == 0x0A);
}

/** Whether a space hangs before a forced break only as far as it does not fit (css-text-3, "conditionally hang"): `pre-wrap`. */
static inline bool glayinline_lay_space_may_fit(const LI_Paragraph * p, const Unit * u) {
  return u->space && !glayinline_lay_unit_of_break(p, u) && glayinline_lay_spaces_hang(p, u)
      && glayinline_lay_unit_collapse(p, u) == GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE;
}

#endif // GHOTI_IO_GLAYINLINE_LAYOUT_INTERNAL_H
