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
 * Paragraph layout: styled UTF-8 text in, lines of positioned glyphs out.
 *
 * documentation/design.md section 2. A paragraph is cut into items by style
 * span, by script and by bidirectional level, and each item is shaped once with
 * its span's fallback list of faces (::gfnt_faces_shape()). Laying it out at a
 * width then breaks the shaped clusters into lines at the opportunities UAX #14
 * gives, in logical order, puts each line's runs in visual order (UAX #9, rule
 * L2) and places them. The paragraph is not shaped again for a new width, which
 * is what makes resizing cheap.
 *
 * Lengths are doubles in the caller's own unit (CSS pixels, SVG user units, anything used
 * consistently), for every input and every result: sizes, widths, spacing, positions. Positions are
 * y down, with the origin at the top left of the
 * paragraph's box, and a glyph's pen position is the same number the painter
 * uses: measuring and painting are one code path.
 *
 * **Vertical text** follows CSS Writing Modes (::GLAYINLINE_WritingMode, ::GLAYINLINE_TextOrientation): the
 * coordinates stay physical, lines are columns, and the width given to
 * ::glayinline_paragraph_layout() is the room *along* the lines, a height. A run says how its glyphs
 * sit (::GLAYINLINE_Orientation); a turned run's glyphs are drawn turned about their origin.
 *
 * **Beyond the paragraph** (design.md 2.8): ::glayinline_paragraph_layout_flow() lays lines out
 * against a caller's per-line band (::GLAYINLINE_LineConstraint), and ::GLAYINLINE_Exclusions supplies a
 * ready band for rectangles, circles and polygons that text keeps to one side of;
 * ::glayinline_paragraph_layout_columns() fills equal columns, with orphans, widows and a resume
 * offset. A caller may describe an atomic U+FFFC inline object with ::GLAYINLINE_InlineObject; the
 * library places its synthetic glyph and returns the caller's identity, but never paints it.
 * ::GLAYINLINE_ParagraphOptions::annotations attaches ruby and emphasis marks to byte ranges (see
 * ::GLAYINLINE_Annotation for the supported subset), and ::glayinline_paragraph_decoration_layout()
 * returns underline, overline and line-through rectangles. Justification can lengthen Arabic
 * words by kashida (::GLAYINLINE_JUSTIFY_KASHIDA).
 *
 * **What it does not do, stated rather than approximated:** parse markup or CSS (the caller
 * resolves styles to the values here), paint anything, hyphenate without a dictionary (a
 * caller supplies one, ::GLAYINLINE_Hyphenator, and ::glayinline_pattern_hyphenator_create() reads TeX patterns), flow text into several segments of one line or
 * around shapes in vertical text with the built-in exclusions, apply the whole of CSS Ruby,
 * or derive decoration offsets from a face. The unbuilt text properties are listed in design.md
 * 2.7.
 * Newline characters (LF, CR, VT, FF, U+0085, U+2028, U+2029) end a line. LF and CR, the segment breaks, do not where
 * ::GLAYINLINE_ParagraphOptions::white_space_collapse collapses them; the others (Unicode line breaking classes BK and
 * NL) always do, so U+2028 is a forced break that no white-space value removes (CSS Text); the text is otherwise one bidirectional paragraph, so a caller with several
 * paragraphs lays out one object per paragraph.
 */

#ifndef GHOTI_IO_GLAYINLINE_LAYOUT_H
#define GHOTI_IO_GLAYINLINE_LAYOUT_H

#include <ghoti.io/font/core.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/layout-inline/allocator.h>
#include <ghoti.io/layout-inline/core.h>
#include <ghoti.io/layout-inline/macros.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/font/variation.h>
#include <ghoti.io/unicode/break.h>
#include <stdbool.h>
#include <stddef.h>
#include <math.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A width that never wraps: the text breaks only at newline characters. */
#define GLAYINLINE_UNBOUNDED INFINITY

/** @brief Which way lines run and stack, after CSS `writing-mode`. */
typedef enum GLAYINLINE_WritingMode {
  GLAYINLINE_WRITING_HORIZONTAL_TB = 0, ///< Lines run left to right (or right to left), stack downward.
  GLAYINLINE_WRITING_VERTICAL_RL,       ///< Lines run downward and stack from the right to the left.
  GLAYINLINE_WRITING_VERTICAL_LR,       ///< Lines run downward and stack from the left to the right.
  /** As ::GLAYINLINE_WRITING_VERTICAL_RL with every character turned a quarter clockwise. */
  GLAYINLINE_WRITING_SIDEWAYS_RL,
  /**
   * Lines run upward (text begins at the bottom edge) and stack from the left to the right, every
   * character turned a quarter counterclockwise: ::GLAYINLINE_WRITING_SIDEWAYS_RL turned half a turn.
   */
  GLAYINLINE_WRITING_SIDEWAYS_LR
} GLAYINLINE_WritingMode;

/** @brief How characters sit in vertical text, after CSS `text-orientation`. */
typedef enum GLAYINLINE_TextOrientation {
  /**
   * Each character by UAX #50 `Vertical_Orientation`: upright for the ideographs and
   * kana and their punctuation, sideways for the rest (Latin, digits, Hebrew, Arabic...). A
   * character that has a vertical form in the font (`vert`) is upright if the font has it.
   */
  GLAYINLINE_ORIENT_MIXED = 0,
  GLAYINLINE_ORIENT_UPRIGHT,  ///< Every character upright, Latin included, on vertical advances.
  GLAYINLINE_ORIENT_SIDEWAYS, ///< Every character sideways, as ::GLAYINLINE_WRITING_SIDEWAYS_RL.
  /**
   * As ::GLAYINLINE_ORIENT_MIXED, but as Pango's "natural" gravity sets text where the two differ
   * (measured over the whole Basic Multilingual Plane, `tools/oracle/orientation_survey.py`):
   * a character UAX #50 calls transformed-rotated (`Tr`: the CJK brackets, fullwidth
   * parentheses, colon, semicolon and the like) is turned even when the face has a vertical
   * form for it, where CSS sets it upright if the face has one; U+2B97, U+2E50 and U+2E51 are
   * turned where UAX #50 sets them upright; a few emoji-like symbols (U+261D, U+2795 to
   * U+2797, U+27B0, U+27BF) are set the way the character before them is, and U+0D4E is
   * upright. Elsewhere the two agree.
   */
  GLAYINLINE_ORIENT_MIXED_PANGO
} GLAYINLINE_TextOrientation;

/** @brief How a run's glyphs sit relative to the page. */
typedef enum GLAYINLINE_Orientation {
  GLAYINLINE_ORIENT_RUN_HORIZONTAL = 0, ///< Drawn as they are, along a horizontal line.
  GLAYINLINE_ORIENT_RUN_UPRIGHT,        ///< Drawn as they are, along a vertical line (vertical advances).
  GLAYINLINE_ORIENT_RUN_CW,             ///< Drawn turned a quarter clockwise about their origin.
  GLAYINLINE_ORIENT_RUN_CCW             ///< Drawn turned a quarter counterclockwise about their origin.
} GLAYINLINE_Orientation;

/** @brief A rectangle in the paragraph's coordinates, in the caller's unit, y down. */
typedef struct GLAYINLINE_Rect {
  double x;       ///< The left edge.
  double y;       ///< The top edge.
  double width;   ///< The width.
  double height;  ///< The height.
} GLAYINLINE_Rect;

/** @brief The source of an inline run's line height. Values are nonnegative. */
typedef enum GLAYINLINE_LineHeightKind {
  GLAYINLINE_LINE_HEIGHT_NORMAL = 0, ///< Use the face's current metrics path.
  GLAYINLINE_LINE_HEIGHT_MULTIPLE,   ///< A multiple of the style's size (1.0 is the size).
  GLAYINLINE_LINE_HEIGHT_LENGTH      ///< A line height, a length in the caller's unit.
} GLAYINLINE_LineHeightKind;

/** @brief A tagged line-height value; a zeroed value is normal. */
typedef struct GLAYINLINE_LineHeight {
  GLAYINLINE_LineHeightKind kind;
  double value; ///< A multiple for MULTIPLE; a length for LENGTH; ignored for NORMAL.
  /**
   * The grid the used height is on, in the caller's unit (glayinline_line_height_used()): a length is put on its nearest step, and a
   * multiple is of the size on its nearest step, rounded down to a step. A caller whose own lengths are whole steps gives that
   * step, so that its boxes are as high as their lines. 0 leaves the height exact, and it is ignored for NORMAL, whose metrics
   * have ::GLAYINLINE_TextStyle::metrics_step. Finite and not negative.
   */
  double step;
} GLAYINLINE_LineHeight;

/**
 * @brief Which of its baselines or edges an inline run is aligned by, after CSS `alignment-baseline` (css-inline-3 4.2).
 * CSS `vertical-align` is this and a ::GLAYINLINE_BaselineShift together, and both apply.
 *
 * A named baseline puts the box's baseline of that kind on its parent's of the same kind, each the face's own as
 * ::GLAYINLINE_DominantBaseline says. An inline object, whose caller gives no baselines, has them where css-inline-3
 * Appendix A.3 puts an atomic inline's: `alphabetic` and `ideographic` at its under edge, `central` and `mathematical`
 * halfway, `hanging` at its over edge.
 */
typedef enum GLAYINLINE_Alignment {
  GLAYINLINE_ALIGNMENT_BASELINE = 0, ///< The parent's dominant baseline.
  GLAYINLINE_ALIGNMENT_TEXT_TOP,     ///< Its top on the parent's text-over edge.
  GLAYINLINE_ALIGNMENT_TEXT_BOTTOM,  ///< Its bottom on the parent's text-under edge.
  GLAYINLINE_ALIGNMENT_MIDDLE,       ///< Its middle on the parent's x-middle baseline (central under upright).
  GLAYINLINE_ALIGNMENT_ALPHABETIC,
  GLAYINLINE_ALIGNMENT_IDEOGRAPHIC,  ///< The ideographic-under baselines.
  GLAYINLINE_ALIGNMENT_CENTRAL,
  GLAYINLINE_ALIGNMENT_MATHEMATICAL,
  GLAYINLINE_ALIGNMENT_HANGING
} GLAYINLINE_Alignment;

/**
 * @brief CSS `dominant-baseline` (css-inline-3 4.1): the baseline a box's text is aligned by, and the one its inline
 * boxes and objects are aligned by unless their ::GLAYINLINE_Alignment says otherwise.
 *
 * Each baseline is the face's own: `ideographic` its BASE `ideo`, else `idtp` less an em, else its descent; `hanging`
 * its BASE `hang`, else .6em; `mathematical` its BASE `math`, else halfway to its x-height; `central` halfway between its
 * ascent and descent; `middle` halfway to its x-height, or `central` under ::GLAYINLINE_ORIENT_UPRIGHT; `text-top` and
 * `text-bottom` its ascent and descent (css-inline-3 Appendix A.2).
 */
typedef enum GLAYINLINE_DominantBaseline {
  GLAYINLINE_DOMINANT_BASELINE_AUTO = 0, ///< `central` in a column of mixed or upright text, else `alphabetic`.
  GLAYINLINE_DOMINANT_BASELINE_ALPHABETIC,
  GLAYINLINE_DOMINANT_BASELINE_IDEOGRAPHIC,
  GLAYINLINE_DOMINANT_BASELINE_MIDDLE,
  GLAYINLINE_DOMINANT_BASELINE_CENTRAL,
  GLAYINLINE_DOMINANT_BASELINE_MATHEMATICAL,
  GLAYINLINE_DOMINANT_BASELINE_HANGING,
  GLAYINLINE_DOMINANT_BASELINE_TEXT_TOP,
  GLAYINLINE_DOMINANT_BASELINE_TEXT_BOTTOM
} GLAYINLINE_DominantBaseline;

/** @brief How far an inline run is moved from where its alignment puts it, after CSS `baseline-shift`. */
typedef enum GLAYINLINE_BaselineShift {
  GLAYINLINE_BASELINE_SHIFT_NONE = 0,
  GLAYINLINE_BASELINE_SHIFT_SUB,
  GLAYINLINE_BASELINE_SHIFT_SUPER,
  GLAYINLINE_BASELINE_SHIFT_LENGTH,     ///< A signed length; positive raises in horizontal text.
  GLAYINLINE_BASELINE_SHIFT_PERCENTAGE, ///< A signed fraction of this style's computed line-height (1.0 is all of it).
  GLAYINLINE_BASELINE_SHIFT_TOP,        ///< Against the line box's top; the alignment is then not used.
  GLAYINLINE_BASELINE_SHIFT_BOTTOM,     ///< Against the line box's bottom; the alignment is then not used.
  /**
   * CSS Inline 3 `center`: the middle of what moves with it on the middle of the line box, after what is aligned to the
   * top or bottom has grown it. One taller than the line grows it on both sides alike. The alignment is then not used.
   */
  GLAYINLINE_BASELINE_SHIFT_CENTER
} GLAYINLINE_BaselineShift;

/**
 * @brief CSS `wrap-before` and `wrap-after` (CSS Text 4 section 5.6) on an inline box or an atomic inline.
 *
 * `line` forces a line break at that edge, though no character is there: the bidi paragraph goes on across it, and
 * collapsible spaces just after it go to the end of the line it ends. A forced break propagates up through the boxes
 * the edge is also an edge of, which is where the break is anyway. At the paragraph's start or end it does nothing.
 * `avoid` and `avoid-line` make the break opportunity at that edge one taken only when the line has no other (see
 * ::GLAYINLINE_WrapInside for the order among such breaks). The flex values do nothing in a line.
 */
typedef enum GLAYINLINE_WrapBreak {
  GLAYINLINE_WRAP_BREAK_AUTO = 0,
  GLAYINLINE_WRAP_BREAK_AVOID,
  GLAYINLINE_WRAP_BREAK_AVOID_LINE,
  GLAYINLINE_WRAP_BREAK_AVOID_FLEX,
  GLAYINLINE_WRAP_BREAK_LINE,
  GLAYINLINE_WRAP_BREAK_FLEX
} GLAYINLINE_WrapBreak;

/**
 * @brief CSS `wrap-inside` (CSS Text 4 section 5.7) on an inline box.
 *
 * `avoid`: a break opportunity inside the box is taken only when the line has no other. Each opportunity is ranked by
 * the number of `avoid` boxes it is inside, plus one where an edge's `wrap-before` or `wrap-after` avoids it; a line
 * breaks at one of the lowest rank it has, so a break in an outer box is used before one in an inner box. A forced
 * break is never avoided.
 */
typedef enum GLAYINLINE_WrapInside {
  GLAYINLINE_WRAP_INSIDE_AUTO = 0,
  GLAYINLINE_WRAP_INSIDE_AVOID
} GLAYINLINE_WrapInside;

/**
 * @brief Metrics and caller identity for an atomic U+FFFC inline object, in the caller's unit.
 *
 * The descriptor and @p user remain owned by the caller and must outlive the paragraph and its
 * layouts. A true break flag adds a UAX #14 opportunity at that edge; it does not force a break.
 */
typedef struct GLAYINLINE_InlineObject {
  double advance; ///< Length along the line, exact on it; zero is allowed. One too long is clamped (::glayinline_paragraph_clamped()); so are the two below.
  double ascent;  ///< Distance above its parent's dominant baseline, which it is aligned by (in a column of central baselines, toward the line's ascent).
  double descent; ///< Distance below it.
  GLAYINLINE_Alignment alignment; ///< As a text style's.
  GLAYINLINE_BaselineShift baseline_shift; ///< As a text style's.
  double baseline_shift_value; ///< As a text style's.
  bool break_before; ///< Permit a line break immediately before this object.
  bool break_after;  ///< Permit a line break immediately after this object.
  /**
   * The object takes no part in line breaking: the opportunities are those of the text with it left out, as if it
   * were not between its neighbours (UAX #14 would otherwise make U+FFFC an object, with a break on each side). So
   * `a<obj>b` has none at the object, and a break there before it (after a space) is still taken, with the object
   * going to the next line with the text that follows it. White space collapses across it, too, unless it
   * is `as_text`: where one begins the text, a collapsible space after it is removed as the text's first would be. For an
   * empty inline box. Added to `break_before` and
   * `break_after`, which still add their opportunities.
   */
  bool break_transparent;
  /**
   * The object is glue: the opportunities are those of the text with a no-break space in its place (UAX #14, class GL).
   * There is none on either side of it, except before it after a space or a zero-width space, and those of the
   * neighbour before it (its `break_after`); the `break_before` of the object after it adds none. For an image in a
   * table cell while its min-content width is measured (the Quirks Mode Standard's table cell width calculation
   * quirk). Not with `break_before`, `break_after` or `break_transparent`, which take precedence.
   */
  bool break_glue;
  /**
   * The opportunities `break_before` and `break_after` add are not added beside a character of UAX #14 class WJ, ZWJ or
   * GL, U+00A0 excepted: CSS Text 3, 5.1, on atomic inlines. False (the default): they are added whatever the neighbor.
   */
  bool break_keeps_glue;
  /**
   * The object takes no part in the height of the line box it is on: its own extent is not counted, and it does not
   * make the struts of the boxes it is in count on that line (another character of theirs still does). It is still
   * placed by its alignment, so it may stand outside the line box. For an empty inline box that the Quirks Mode
   * Standard's line height calculation quirk sets aside (section 3.3).
   */
  bool no_line_height;
  void * user; ///< Caller-owned object identity, returned on its line run.
  GLAYINLINE_WrapBreak wrap_before; ///< CSS `wrap-before` on the object.
  GLAYINLINE_WrapBreak wrap_after;  ///< CSS `wrap-after` on the object.
  /**
   * CSS `leader()` (css-content-3 5): the object is a leader, and `advance` is one copy of its string, which the caller
   * measures (with its newlines left out) and draws. A line it is on, under a bounded width, gives it all the room the
   * line has left (shared where there are several), so the text after it stands at the line's end whatever `text-align`
   * is; the line breaks before it where one copy does not fit, never between it and what follows. The line run that
   * holds it says where the copies go (::GLAYINLINE_LineRun::leader_count). Set `ascent` and `descent` to the string's
   * own metrics: it is text, and takes part in the line's height as such. `break_before` and `break_after` are not read.
   */
  bool leader;
  /**
   * The object stands for text of no advance in its span's font, as an empty ruby base does ("as if it contained a single
   * empty ruby base", css-ruby-1): across the line it is measured as text of its span's first face is, so its baselines are
   * the face's, the span's `line_height` gives it leading, and ruby and emphasis marks keep clear of its em box where
   * GLAYINLINE_ParagraphOptions::ruby_em_leading says so. `ascent` and `descent` are not read. Without it an object is its
   * margin box, which has none of these.
   */
  bool as_text;
} GLAYINLINE_InlineObject;

/** @brief Source-preserving CSS text transformations for a text span. */
/**
 * @brief CSS `font-variant-emoji` (CSS Fonts 4): the presentation an Emoji Presentation Participating Code Point (one
 * that begins a sequence of Unicode's emoji-variation-sequences.txt) is drawn in. No other character is affected.
 *
 * Under `text`, `emoji` and `unicode` such a code point is shaped as if U+FE0E or U+FE0F followed it, so a face's
 * variation sequences (`cmap` format 14) choose its glyph; a selector the text already has wins over the value.
 * A grapheme cluster that begins with such a code point and asks for a presentation, by the value or by its own
 * selector, takes of the span's faces that cover it the first that draws in that presentation: one with color
 * glyphs (`COLR`, `SVG `, `CBDT` or `sbix`) for emoji, one without for text, and the list's order otherwise.
 */
/**
 * @brief CSS `white-space-trim` (CSS Text 4 section 4.3): a bit set; zero is `none`.
 *
 * The white space it takes is removed as `white-space-collapse: discard` removes it, so it adds nothing and is no
 * place to break. CSS's `discard-inner` is ::GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER, both of its halves: a caller
 * laying out only part of an element (one paragraph of a block cut by another block, or a part of an inline box)
 * gives the half for the end the part has.
 */
typedef enum GLAYINLINE_WhiteSpaceTrim {
  GLAYINLINE_WHITE_SPACE_TRIM_NONE = 0,
  /** `discard-before`: the collapsible white space just before the box's start, whatever boxes it is in. */
  GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_BEFORE = 1,
  /** `discard-after`: the collapsible white space just after the box's end. */
  GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_AFTER = 2,
  /**
   * The start half of `discard-inner`. In an inline box, all white space (spaces, tabs, segment breaks, collapsible or
   * not) at the box's start. In the block container (ParagraphOptions), the white space at the start of its content
   * up to and including the last segment break before its first other character.
   */
  GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_START = 4,
  /** The end half of `discard-inner`: at the end, or in the block from the first segment break after its last other character. */
  GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_END = 8,
  GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER = 12 ///< `discard-inner`.
} GLAYINLINE_WhiteSpaceTrim;

/**
 * @brief CSS `word-space-transform` (CSS Text 4 4.4): a bit set; zero is `none`.
 *
 * ::GLAYINLINE_WORD_SPACE_TRANSFORM_SPACE or ::GLAYINLINE_WORD_SPACE_TRANSFORM_IDEOGRAPHIC_SPACE, with
 * ::GLAYINLINE_WORD_SPACE_TRANSFORM_AUTO_PHRASE or without; `auto-phrase` alone, or both spaces, is refused. Each
 * expandable separator of the text, U+200B (a `<wbr>` is given to the paragraph as U+200B), becomes U+0020 or
 * U+3000, except one just before or after a forced line break. As `text-transform`, it changes what is laid out,
 * not the text: clusters still point at the source.
 */
typedef enum GLAYINLINE_WordSpaceTransform {
  GLAYINLINE_WORD_SPACE_TRANSFORM_NONE = 0,
  GLAYINLINE_WORD_SPACE_TRANSFORM_SPACE = 1,             ///< `space`: U+0020.
  GLAYINLINE_WORD_SPACE_TRANSFORM_IDEOGRAPHIC_SPACE = 2, ///< `ideographic-space`: U+3000.
  /**
   * `auto-phrase`: at each phrase boundary of Japanese text (content_language, on both sides) that has no word
   * separator, other space separator or U+200B beside it, a virtual expandable separator, transformed as the others
   * are. The boundaries are the `word-break: auto-phrase` model's, read from the paragraph's start. At a boundary
   * between spans the value is that of the nearest box that holds both (the outermost element at the boundary), or
   * the paragraph's (::GLAYINLINE_ParagraphOptions::word_space_transform); the separator is in that box, outside
   * the boxes that begin or end at the boundary inside it, and takes its style (or, outside every box, the strut's,
   * else the following span's). Its run reports the following span.
   */
  GLAYINLINE_WORD_SPACE_TRANSFORM_AUTO_PHRASE = 4
} GLAYINLINE_WordSpaceTransform;

/** @brief The presentation a ::GLAYINLINE_PresentationProvider is asked for. */
typedef enum GLAYINLINE_Presentation {
  GLAYINLINE_PRESENTATION_TEXT = 1,  ///< A face without color glyphs.
  GLAYINLINE_PRESENTATION_EMOJI = 2  ///< A face with color glyphs (`COLR`, `SVG `, `CBDT` or `sbix`).
} GLAYINLINE_Presentation;

/**
 * @brief A source of faces in a presentation, for `font-variant-emoji` in font fallback (CSS Fonts 4).
 *
 * Asked about the first code point of a grapheme cluster that asks for a presentation (::GLAYINLINE_FontVariantEmoji,
 * or a selector in the text) when no face of its span's list, nor one ::GLAYINLINE_ParagraphOptions::font_provider
 * added, both maps it and draws in that presentation. A face it returns joins the item's list as a font provider's
 * does, and the list's faces in the asked presentation come first for that cluster.
 */
typedef struct GLAYINLINE_PresentationProvider {
  void * ctx; ///< Passed to the callback untouched.
  /**
   * A face that maps @p codepoint in @p presentation, or NULL for none. @p script, @p language and @p primary are as
   * for ::GFNT_FontProvider.
   */
  const GFNT_Face * (*face_for)(void * ctx, uint32_t codepoint, GFNT_Tag script, GFNT_Tag language,
      const GFNT_Face * primary, GLAYINLINE_Presentation presentation);
} GLAYINLINE_PresentationProvider;

typedef enum GLAYINLINE_FontVariantEmoji {
  GLAYINLINE_FONT_VARIANT_EMOJI_NORMAL = 0, ///< As the text says: only a selector in it asks for a presentation.
  GLAYINLINE_FONT_VARIANT_EMOJI_TEXT,       ///< As if U+FE0E followed each one.
  GLAYINLINE_FONT_VARIANT_EMOJI_EMOJI,      ///< As if U+FE0F followed each one.
  /** By UTS #51: emoji where the code point has Emoji_Presentation, text where it does not. */
  GLAYINLINE_FONT_VARIANT_EMOJI_UNICODE
} GLAYINLINE_FontVariantEmoji;

typedef enum GLAYINLINE_TextTransform {
  GLAYINLINE_TEXT_TRANSFORM_NONE = 0, ///< Preserve source casing.
  GLAYINLINE_TEXT_TRANSFORM_CAPITALIZE, ///< Titlecase the first cased character of each word.
  GLAYINLINE_TEXT_TRANSFORM_UPPERCASE, ///< Apply full Unicode uppercase mappings.
  GLAYINLINE_TEXT_TRANSFORM_LOWERCASE, ///< Apply full Unicode lowercase mappings.
  GLAYINLINE_TEXT_TRANSFORM_FULL_WIDTH = 4, ///< Map to full-width forms; may combine with case modes.
  GLAYINLINE_TEXT_TRANSFORM_FULL_SIZE_KANA = 8, ///< Enlarge small Kana; may combine with other modes.
  /**
   * CSS `math-auto` (MathML Core, "The math-auto transform"): a span of a single character that the italic mapping
   * table has is set as that table's mathematical italic character (`x` as U+1D465, `h` as U+210E); any other span is
   * unchanged. The text means a text node of one character, so a caller gives a text node as one span. Combines with
   * nothing else.
   */
  GLAYINLINE_TEXT_TRANSFORM_MATH_AUTO = 16
} GLAYINLINE_TextTransform;

/** @brief Mask for the mutually exclusive casing values in GLAYINLINE_TextTransform. */
#define GLAYINLINE_TEXT_TRANSFORM_CASE_MASK 0x03u

/** @brief Language-specific Unicode case rules, supplied from the content language. */
typedef enum GLAYINLINE_CaseTailoring {
  GLAYINLINE_CASE_TAILORING_NONE = 0,
  GLAYINLINE_CASE_TAILORING_TURKIC,
  GLAYINLINE_CASE_TAILORING_LITHUANIAN,
  /** Dutch: `capitalize` titlecases both letters of a word's first `ij`. */
  GLAYINLINE_CASE_TAILORING_DUTCH,
  /**
   * Modern Greek: uppercase has no accents or breathing marks. A dialytika stays, and an accented vowel before an iota or
   * an upsilon puts one on that letter; the accented eta that is a word of its own ("or") keeps its accent.
   */
  GLAYINLINE_CASE_TAILORING_GREEK
} GLAYINLINE_CaseTailoring;

/** @brief Content language used by language-sensitive CSS text behavior. */
typedef enum GLAYINLINE_ContentLanguage {
  GLAYINLINE_CONTENT_LANGUAGE_UNSPECIFIED = 0,
  GLAYINLINE_CONTENT_LANGUAGE_JAPANESE,
  GLAYINLINE_CONTENT_LANGUAGE_KOREAN,
  GLAYINLINE_CONTENT_LANGUAGE_CHINESE_SIMPLIFIED,
  GLAYINLINE_CONTENT_LANGUAGE_CHINESE_TRADITIONAL
} GLAYINLINE_ContentLanguage;

/**
 * @brief A span's own `text-orientation`, over the paragraph's ::GLAYINLINE_ParagraphOptions::text_orientation.
 *
 * SVG's legacy `glyph-orientation-vertical` is an alias (CSS Writing Modes 3, 9.2): `auto` is mixed, `0deg`
 * upright and `90deg` sideways.
 */
typedef enum GLAYINLINE_SpanOrientation {
  GLAYINLINE_SPAN_ORIENT_PARAGRAPH = 0, ///< The paragraph's.
  GLAYINLINE_SPAN_ORIENT_MIXED,         ///< As ::GLAYINLINE_ORIENT_MIXED, for this span.
  /**
   * As ::GLAYINLINE_ORIENT_UPRIGHT, for this span: its characters stand upright and count as strong left to
   * right in the bidirectional algorithm, so they read top to bottom whatever their script.
   */
  GLAYINLINE_SPAN_ORIENT_UPRIGHT,
  GLAYINLINE_SPAN_ORIENT_SIDEWAYS       ///< As ::GLAYINLINE_ORIENT_SIDEWAYS, for this span.
} GLAYINLINE_SpanOrientation;

/**
 * @brief A span's `unicode-bidi` (CSS Writing Modes 3, 2.2), which says what its text does to the bidirectional algorithm.
 *
 * It is carried out as CSS defines it, with the Unicode bidirectional formatting characters put round the span's
 * text for the algorithm only: the text, the clusters and the byte offsets the caller sees are unchanged. The
 * direction in the formatting characters is the span's ::GLAYINLINE_TextStyle::direction.
 */
typedef enum GLAYINLINE_UnicodeBidi {
  GLAYINLINE_UNICODE_BIDI_NORMAL = 0,       ///< `normal`: the span opens no embedding; its `direction` has no effect.
  GLAYINLINE_UNICODE_BIDI_EMBED,            ///< `embed`: LRE or RLE before the text, PDF after.
  GLAYINLINE_UNICODE_BIDI_ISOLATE,          ///< `isolate`: LRI or RLI before the text, PDI after.
  GLAYINLINE_UNICODE_BIDI_OVERRIDE,         ///< `bidi-override`: LRO or RLO before the text, PDF after.
  GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE, ///< `isolate-override`: an isolate round an override.
  GLAYINLINE_UNICODE_BIDI_PLAINTEXT         ///< `plaintext`: FSI before the text, PDI after; the first strong character decides.
} GLAYINLINE_UnicodeBidi;

/** @brief A span's `direction`: the direction of the embedding, isolate or override its ::GLAYINLINE_UnicodeBidi opens. */
typedef enum GLAYINLINE_SpanDirection {
  GLAYINLINE_SPAN_DIRECTION_PARAGRAPH = 0, ///< The paragraph's base direction.
  GLAYINLINE_SPAN_DIRECTION_LTR,
  GLAYINLINE_SPAN_DIRECTION_RTL
} GLAYINLINE_SpanDirection;

/**
 * @brief A span's `text-combine-upright` (CSS Writing Modes 4, 9.1): in vertical text, text composed into the
 * space of one upright character.
 *
 * The composition is one unit of the layout: one em along the line, no line break and no letter- or
 * word-spacing inside or after it, its glyphs side by side across the column and squeezed to fit
 * (::GLAYINLINE_LineRun::combined). It has no effect in horizontal text or in the sideways writing modes.
 */
typedef enum GLAYINLINE_TextCombine {
  GLAYINLINE_TEXT_COMBINE_NONE = 0, ///< `none`.
  GLAYINLINE_TEXT_COMBINE_ALL,      ///< `all`: the span's whole text.
  /**
   * `digits <n>`: each sequence of ASCII digits (U+0030 to U+0039) of at most ::GLAYINLINE_TextStyle::combine_digits
   * (2 to 4) that lies wholly in the span and is not part of a longer one beyond its edge.
   */
  GLAYINLINE_TEXT_COMBINE_DIGITS
} GLAYINLINE_TextCombine;

/** @brief The metric CSS `font-size-adjust` holds constant across a span's faces. */
typedef enum GLAYINLINE_SizeAdjustMetric {
  GLAYINLINE_SIZE_ADJUST_NONE = 0,   ///< `none`: every face at the span's size.
  GLAYINLINE_SIZE_ADJUST_EX_HEIGHT,  ///< `ex-height`: the x-height, at the face's location (glayinline_face_height()).
  GLAYINLINE_SIZE_ADJUST_CAP_HEIGHT, ///< `cap-height`: the cap height (glayinline_face_height()).
  GLAYINLINE_SIZE_ADJUST_CH_WIDTH,   ///< `ch-width`: the advance of "0" (0.5 em when the face has no "0").
  GLAYINLINE_SIZE_ADJUST_IC_WIDTH,   ///< `ic-width`: the advance of U+6C34 (1 em when the face has none).
  GLAYINLINE_SIZE_ADJUST_IC_HEIGHT   ///< `ic-height`: its vertical advance (1 em when the face has none).
} GLAYINLINE_SizeAdjustMetric;

/**
 * @brief CSS Fonts 5 `font-size-adjust`: each face's size chosen so its metric is @p value of the span's size.
 *
 * A face described with a `size-adjust` (font's `gfnt_face_load_described()`) is set at the span's size times that, whatever this
 * says; with a metric here the two together leave the metric where this wants it.
 *
 * A face's used size is the span's size times @p value over the face's own aspect (its metric over its em),
 * each face on its own, at its own location (documentation/design.md section 2.8). Line heights given as a
 * multiple, and the span's other lengths, stay with the span's size, as CSS has it.
 */
typedef struct GLAYINLINE_SizeAdjust {
  GLAYINLINE_SizeAdjustMetric metric; ///< Zero is `none`.
  double value;    ///< The aspect wanted, finite and not negative (0 sets the text at size 0); ignored with @p from_font.
  bool from_font;  ///< `from-font`: the first face's own aspect (at its location), which every face then takes.
} GLAYINLINE_SizeAdjust;

/** @brief Automatic spacing at boundaries between ideographs and Latin characters/numbers. */
typedef enum GLAYINLINE_TextAutospace {
  GLAYINLINE_TEXT_AUTOSPACE_NORMAL = 0, ///< CSS `normal`: ideograph-alpha and ideograph-numeric.
  GLAYINLINE_TEXT_AUTOSPACE_NONE,       ///< CSS `no-autospace`.
  GLAYINLINE_TEXT_AUTOSPACE_ALPHA,      ///< CSS `ideograph-alpha` only.
  GLAYINLINE_TEXT_AUTOSPACE_NUMERIC     ///< CSS `ideograph-numeric` only.
} GLAYINLINE_TextAutospace;

/** @brief CJK punctuation spacing policy, after CSS `text-spacing-trim`. */
typedef enum GLAYINLINE_TextSpacingTrim {
  GLAYINLINE_TEXT_SPACING_TRIM_NORMAL = 0, ///< Collapse adjacent punctuation; trim a closing mark at line end only to fit.
  GLAYINLINE_TEXT_SPACING_TRIM_SPACE_ALL, ///< Keep full-width punctuation full-width everywhere.
  GLAYINLINE_TEXT_SPACING_TRIM_SPACE_FIRST, ///< Keep opening punctuation full-width on the first and forced-break lines.
  GLAYINLINE_TEXT_SPACING_TRIM_TRIM_START, ///< Trim full-width opening punctuation at every line start.
  GLAYINLINE_TEXT_SPACING_TRIM_TRIM_BOTH, ///< As `trim-start`, and trim a closing mark at the end of every line.
  GLAYINLINE_TEXT_SPACING_TRIM_TRIM_ALL, ///< Trim every opening, closing and middle-dot mark, wherever it is.
  /**
   * The three controlled positions are given by `text_spacing_trim_start`, `_adjacent` and `_end`: the CSS
   * `<spacing-trim>` form with a keyword for each position. The other values are the single-keyword forms
   * (`normal` is space-start, trim-adjacent, allow-end), and ignore those three fields.
   */
  GLAYINLINE_TEXT_SPACING_TRIM_POSITIONS
} GLAYINLINE_TextSpacingTrim;

/** @brief The line-start position of `text-spacing-trim`. */
typedef enum GLAYINLINE_TrimStart {
  GLAYINLINE_TRIM_START_SPACE = 0, ///< `space-start`: opening punctuation full-width at every line start.
  GLAYINLINE_TRIM_START_TRIM,      ///< `trim-start`: half-width at every line start.
  GLAYINLINE_TRIM_START_SPACE_FIRST ///< `space-first`: full-width on the first line and after a forced break.
} GLAYINLINE_TrimStart;

/** @brief The between-pairs position of `text-spacing-trim`. */
typedef enum GLAYINLINE_TrimAdjacent {
  GLAYINLINE_TRIM_ADJACENT_TRIM = 0, ///< `trim-adjacent`: adjacent punctuation collapses.
  GLAYINLINE_TRIM_ADJACENT_SPACE     ///< `space-adjacent`: it does not.
} GLAYINLINE_TrimAdjacent;

/** @brief The line-end position of `text-spacing-trim`. */
typedef enum GLAYINLINE_TrimEnd {
  GLAYINLINE_TRIM_END_ALLOW = 0, ///< `allow-end`: a closing mark is trimmed only if the line needs it to fit.
  GLAYINLINE_TRIM_END_TRIM,      ///< `trim-end`: trimmed at the end of every line.
  GLAYINLINE_TRIM_END_SPACE      ///< `space-end`: never trimmed there.
} GLAYINLINE_TrimEnd;

/**
 * @brief A span's `text-autospace`, `text-autospace-size` and `text-spacing-trim` (CSS Text 4), each of which a flag
 * says is given; one that is not takes the paragraph's value from ::GLAYINLINE_ParagraphOptions.
 *
 * The properties apply to text and are inherited, so the caller gives each span the computed value of its element.
 * The fields read as the ::GLAYINLINE_ParagraphOptions ones of the same names do.
 */
typedef struct GLAYINLINE_TextSpacingValues {
  bool text_autospace_set;       ///< `text_autospace` and `text_autospace_replace` are given.
  GLAYINLINE_TextAutospace text_autospace;
  bool text_autospace_replace;
  bool text_autospace_size_set;  ///< `text_autospace_size` is given.
  double text_autospace_size;
  bool text_spacing_trim_set;    ///< `text_spacing_trim` (and its positions) is given.
  GLAYINLINE_TextSpacingTrim text_spacing_trim;
  GLAYINLINE_TrimStart text_spacing_trim_start;       ///< Read with ::GLAYINLINE_TEXT_SPACING_TRIM_POSITIONS.
  GLAYINLINE_TrimAdjacent text_spacing_trim_adjacent;
  GLAYINLINE_TrimEnd text_spacing_trim_end;
} GLAYINLINE_TextSpacingValues;

/**
 * @brief An edge of the text box for CSS `text-box-edge`, which `text-box-trim` trims the first and last line boxes to.
 *
 * The over edge may be ::GLAYINLINE_TEXT_EDGE_TEXT, CAP, EX, IDEOGRAPHIC, IDEOGRAPHIC_INK or LEADING; the under edge TEXT,
 * ALPHABETIC, IDEOGRAPHIC, IDEOGRAPHIC_INK or LEADING.
 * ::GLAYINLINE_TEXT_EDGE_AUTO is `auto`, which Chromium 156 treats as `text`.
 */
typedef enum GLAYINLINE_TextEdge {
  GLAYINLINE_TEXT_EDGE_AUTO = 0,
  GLAYINLINE_TEXT_EDGE_LEADING,    ///< The line box's own edge: nothing is trimmed on that side.
  GLAYINLINE_TEXT_EDGE_TEXT,       ///< The font's ascent (over) or descent (under), by the style's `line_metrics`.
  GLAYINLINE_TEXT_EDGE_CAP,        ///< The cap height above the baseline (over only).
  GLAYINLINE_TEXT_EDGE_EX,         ///< The x-height above the baseline (over only).
  GLAYINLINE_TEXT_EDGE_ALPHABETIC, ///< The baseline (under only).
  /**
   * The ideographic em box's edge: the face's BASE `idtp` (over) or `ideo` (under) baseline. A face without one has the
   * ascent or descent stand in, as CSS Inline 3 (Appendix A) allows and Firefox 158.0.1 does (it ignores BASE).
   */
  GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC,
  /** The ideographic character face's edge: BASE `icft` or `icfb`, else as ::GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC. */
  GLAYINLINE_TEXT_EDGE_IDEOGRAPHIC_INK
} GLAYINLINE_TextEdge;

/**
 * @brief How a stretch of text is set. Nothing here is owned: it all outlives the paragraph.
 *
 * A zeroed style is not valid: @p faces and @p size must be given.
 */
typedef struct GLAYINLINE_TextStyle {
  const GFNT_Face * const * faces; ///< The fallback list, most preferred first.
  size_t face_count;               ///< How many; at least one.
  /**
   * The font size (an em) in the caller's unit; finite and not negative. Text at size 0 draws nothing and takes no
   * room, but its letter-spacing and word-spacing still add, and a line height given as a length still counts, as in CSS.
   */
  double size;
  GFNT_Tag language;               ///< The OpenType language system tag, or 0.
  /**
   * Content language, independent of OpenType `language`: the writing system the text is in, so not Japanese for
   * Japanese written in Latin letters. Chinese and Japanese have line breaks of their own (css-text-3 5.3), and where a
   * line may break between two characters is by the innermost ::GLAYINLINE_InlineBox that holds both, or outside every
   * box by ::GLAYINLINE_ParagraphOptions::strut_style (without one, by the first character's span).
   */
  GLAYINLINE_ContentLanguage content_language;
  /**
   * When not 0, what ::GLAYINLINE_Hyphenator::points is given as this span's language, in place of @p language: a
   * caller with several dictionaries that one OpenType language system stands for (two languages, or
   * `font-language-override`) tells them apart by it. Its values are the caller's.
   */
  uint32_t hyphenation_key;
  /**
   * The span's layout bounds, what it adds to its line's height, are its inline box's (the innermost
   * ::GLAYINLINE_InlineBox it is in, or the root's strut style) in place of its own: for the text of a
   * `display: contents` element, which is placed by its box's bounds (CSS Inline 3 section 4.6) whatever its own
   * font and size. Its glyphs stay where its own metrics put them. No effect outside every box with no
   * ::GLAYINLINE_ParagraphOptions::strut.
   */
  bool box_bounds;
  /**
   * CSS `line-fit-edge` (css-inline-3 4.1): the metrics an inline box's layout bounds are made from, over and under,
   * and so for the spans in one. ::GLAYINLINE_TEXT_EDGE_AUTO (0) and ::GLAYINLINE_TEXT_EDGE_LEADING are the initial
   * `leading`, which takes the ascent and descent with the whole half-leading and ignores the box's margin, border and
   * padding. Any other edge gives the over edge its metric (TEXT, CAP, EX or IDEOGRAPHIC, IDEOGRAPHIC_INK) and the
   * under edge its (TEXT, ALPHABETIC or IDEOGRAPHIC, IDEOGRAPHIC_INK); a positive half-leading is not added; and the
   * box's ::GLAYINLINE_InlineBox::edge_over and `edge_under` are part of the bounds. Both must be leading or neither.
   * The root's strut and text outside every box are always `leading`.
   */
  GLAYINLINE_TextEdge line_fit_over;
  GLAYINLINE_TextEdge line_fit_under; ///< As @p line_fit_over, on the under side.
  /** Features; a range counts code points from the start of the span. */
  const GFNT_ShapeFeature * features;
  size_t feature_count;            ///< How many entries @p features has.
  /**
   * Each face's own features, one list per face of @p faces in place of @p features, with each list's length in
   * @p face_feature_counts: CSS `@font-feature-values` names a `font-variant-alternates` value per family, so the
   * faces of one list may take different ones. Ranges are as in @p features. NULL to apply @p features to every
   * face; a face with a count of 0 gets none, and its list may be NULL. A face the font provider adds beyond the
   * list takes @p features.
   */
  const GFNT_ShapeFeature * const * face_features;
  const size_t * face_feature_counts; ///< How many entries each list of @p face_features has.
  /**
   * The location in the design space, or NULL: normalized coordinates of a face, so it suits only faces with
   * those axes; font refuses it for a face with fewer (::GLAYINLINE_ERR_INVALID, with font's diagnostic).
   * A list mixing faces gives @p face_variations.
   */
  const GFNT_Variation * variation;
  /**
   * Each face's own location, one entry per face of @p faces (NULL for that face's default), in place of
   * @p variation: CSS clamps the weight, width and slant to each face's own range, so the faces of one list
   * are located apart. Every use of a face (shaping, ink, line metrics, ligature carets) reads its entry. A
   * face the font provider adds beyond the list is at @p variation. NULL to put every face at @p variation.
   */
  const GFNT_Variation * const * face_variations;
  /** Whose line metrics a line takes from this span; zero is the font's own. */
  GFNT_LineMetricsPolicy line_metrics;
  /**
   * The grid each face's ascent, descent and line gap at its size are put on, in the caller's unit, each at its nearest
   * step (glayinline_metric_on_grid()). Browsers put them on whole device pixels, so a caller laying out as they do
   * gives one (1 where the unit is the CSS pixel and the display's ratio is 1, 0.5 at a ratio of 2). Everything measured
   * from the three follows: the content area, `line-height: normal`, the half-leading, `text-top`, `text-bottom`, and
   * the baselines the ascent and descent stand in for where the face's BASE table has none (the central one, halfway
   * between them, is on the step at or below that). The x-height, the cap height and the BASE table's baselines stay
   * exact. 0 leaves them all exact. Finite and not negative.
   */
  double metrics_step;
  /**
   * Extra space after every character (negative tightens it, and past a glyph's
   * advance takes the pen back; documentation/design.md section 2.8).
   * It is added to the advance of the rightmost glyph of each cluster, so that
   * marks stay on their base in both directions. Ligatures are not switched off, as CSS does.
   */
  double letter_spacing;
  GLAYINLINE_LineHeight line_height; ///< Zero is NORMAL; other kinds take a nonnegative value.
  GLAYINLINE_Alignment alignment; ///< Zero is BASELINE.
  GLAYINLINE_BaselineShift baseline_shift; ///< Zero is NONE; applied after the alignment.
  double baseline_shift_value; ///< A signed length or a signed fraction for a percentage; ignored otherwise.
  /** Optional object descriptor. Non-NULL only for a span of exactly one U+FFFC. */
  const GLAYINLINE_InlineObject * inline_object;
  /** Extra space after U+0020 word separators (negative tightens it, as letter_spacing). */
  double word_spacing;
  /** CSS `text-transform`; zero preserves source text. */
  GLAYINLINE_TextTransform text_transform;
  /** Language-specific casing for text_transform; zero uses default Unicode rules. */
  GLAYINLINE_CaseTailoring case_tailoring;
  /**
   * CSS `font-variant-caps`; zero is `normal`. A face without small capitals gets synthetic ones
   * (font's ::GFNT_ShapeOptions::caps), unless @p forbid_synthesis says otherwise; a synthetic glyph
   * says so in ::GLAYINLINE_PlacedGlyph::synthetic and its run gives the scale to draw it at.
   */
  GFNT_ShapeCaps caps;
  /** CSS `font-variant-position`; zero is `normal`. Synthesized as @p caps is, when the face lacks it. */
  GFNT_ShapePosition position;
  /** CSS `font-variant-emoji`; zero is `normal`. */
  GLAYINLINE_FontVariantEmoji font_variant_emoji;
  /** CSS `word-space-transform`: GLAYINLINE_WordSpaceTransform bits; zero is `none`. */
  unsigned word_space_transform;
  /**
   * CSS `line-padding` (CSS Text 4 section 8.4) of the innermost inline box this span is in, or of the block where it
   * is in none: a length, in the caller's unit. Where a line starts or ends with this span's content, that much room
   * is inserted between the content and the box's content edge (inside the box, so its piece covers it). It is not a
   * justification opportunity.
   */
  double line_padding;
  /**
   * CSS `font-synthesis-small-caps: none` and `font-synthesis-position: none`:
   * ::GFNT_SYNTHESIS_NO_SMALL_CAPS and ::GFNT_SYNTHESIS_NO_POSITION, or 0.
   */
  unsigned forbid_synthesis;
  GLAYINLINE_SizeAdjust size_adjust; ///< CSS `font-size-adjust`; zero is `none`.
  /**
   * CSS `text-orientation` for this span, in vertical text; zero is the paragraph's. In `sideways-rl` and
   * `sideways-lr` every character is sideways, whatever this says.
   */
  GLAYINLINE_SpanOrientation text_orientation;
  /**
   * CSS `dominant-baseline`, its computed value. A span's text is aligned by it: each face's run puts that baseline of
   * its own where the span's sits, and the span, where it is aligned on its own (outside any box), is aligned by the
   * baseline of its parent's kind, the paragraph's ::GLAYINLINE_ParagraphOptions::dominant_baseline. A box's is
   * what the boxes, objects and text inside it are aligned by; the box itself is aligned by its parent's kind (the
   * parent box's, or the paragraph's), so each of its baselines lines up with the same one of its parent's.
   */
  GLAYINLINE_DominantBaseline dominant_baseline;
  /**
   * CSS `unicode-bidi` for this span; zero is `normal`. A paragraph whose direction is ::GFNT_BIDI_AUTO finds
   * its direction from the text without any span's formatting characters, which the spans whose direction is
   * ::GLAYINLINE_SPAN_DIRECTION_PARAGRAPH then follow.
   */
  GLAYINLINE_UnicodeBidi unicode_bidi;
  /** CSS `direction` for this span; it matters only with a `unicode_bidi` other than `normal` and `plaintext`. */
  GLAYINLINE_SpanDirection direction;
  /** CSS `text-combine-upright` for this span; zero is `none`. */
  GLAYINLINE_TextCombine text_combine_upright;
  /** The integer of `text-combine-upright: digits`: 2 to 4, or 0 for 2. Anything else is refused. */
  unsigned combine_digits;
  /**
   * `text-autospace`, `text-autospace-size` and `text-spacing-trim` of this span's element: what applies between two
   * characters of its text, and at the start and end of a line at one of its characters.
   */
  GLAYINLINE_TextSpacingValues spacing;
  /**
   * The values of the element that contains the boundary at the START of this span, which decides the spacing
   * between the last character of the span before and the first of this one. CSS Text 4 gives the spacing at an
   * element boundary to "the innermost element that contains the boundary": for two sibling spans that is their
   * nearest common ancestor, which the caller finds, and for a parent's text beside a child span it is the parent. A
   * value not given is the paragraph's. The first span's start is the paragraph's start, where there is no boundary,
   * so it is ignored there.
   */
  GLAYINLINE_TextSpacingValues start_boundary;
  /**
   * CSS `hyphenate-character`: what a line broken at a hyphenation opportunity in this span's text shows at its end,
   * as UTF-8 ending in a NUL, at most 8 characters, copied when the paragraph is made, and shaped in this span's style
   * with the first face of the list that has every one of its characters (else the first). NULL is `auto`: U+2010
   * from the first face that has it, else U+002D. "" shows nothing, and the line still breaks there. Ill-formed UTF-8
   * or more than 8 characters is refused.
   */
  const char * hyphenate_character;
  /**
   * Whether `letter_spacing`, and `word_spacing`, are proportional to the font size, as a percentage is: `text-fit`
   * then counts that spacing with the parts it scales (glayinline_layout_text_fit()), and the caller that lays a line
   * again at its factor scales it with the size. False for a length, `em` among them.
   */
  bool letter_spacing_scales, word_spacing_scales;
  /**
   * The CSS `font-weight`, `font-width` and `font-style` angle asked for, where the faces of two spans do not tell them
   * apart: a face made bold or oblique, or one face that stands for several weights. The layout reads nothing from them
   * but whether two spans have the same ones: text is not shaped across an edge where one of them changes, as it is not
   * across a change of face (CSS Text 3, 7.3 asks for shaping across such an edge only "if it is reasonable"; both
   * browsers break it). 0 for a caller that asks for none. Finite.
   */
  double requested_weight, requested_width, requested_slant;
} GLAYINLINE_TextStyle;


/** @brief A stretch of the text and how it is set. The spans tile the text. */
typedef struct GLAYINLINE_TextSpan {
  size_t length;        ///< Its length in bytes; the spans' lengths sum to the text's.
  GLAYINLINE_TextStyle style; ///< How it is set.
} GLAYINLINE_TextSpan;

/**
 * @brief What becomes of white space, after CSS `white-space-collapse`. Whether lines wrap is a separate choice
 * (::GLAYINLINE_ParagraphOptions::no_wrap, CSS `text-wrap-mode: nowrap`), and any value goes with either.
 */
typedef enum GLAYINLINE_WhiteSpaceCollapse {
  /** Spaces, tabs and segment breaks are kept; a segment break forces a line. The zero value. */
  GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE = 0,
  /** Runs of white space, segment breaks among them, become one space or none. */
  GLAYINLINE_WHITE_SPACE_COLLAPSE_COLLAPSE,
  /** Every space, tab and segment break is dropped, and the text breaks as if they were not there. */
  GLAYINLINE_WHITE_SPACE_COLLAPSE_DISCARD,
  /** Spaces and tabs collapse; a segment break forces a line. */
  GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_BREAKS,
  /** Every tab and segment break becomes a space, and all spaces are kept. */
  GLAYINLINE_WHITE_SPACE_COLLAPSE_PRESERVE_SPACES,
  /** As PRESERVE, but spaces take room at a line's end too, and a line may break after each. */
  GLAYINLINE_WHITE_SPACE_COLLAPSE_BREAK_SPACES
} GLAYINLINE_WhiteSpaceCollapse;

typedef struct GLAYINLINE_TextRules GLAYINLINE_TextRules;

/**
 * @brief One inline box (an inline element) of a paragraph's tree. ::GLAYINLINE_ParagraphOptions::boxes holds
 * them flat, in document order, a parent before its children.
 *
 * A box covers the bytes [start, end) of the text. Both are span boundaries, so a span lies wholly inside or
 * outside every box and belongs to the innermost one that holds it. The spans style their own glyphs; the box
 * gives its strut, which counts on every line that holds some of its content, and its alignment and baseline
 * shift, measured from its parent's baseline and carried by everything inside it. A span inside a box therefore
 * has no alignment or shift of its own (an inline object keeps its object's, measured against its box).
 */
typedef struct GLAYINLINE_InlineBox {
  size_t parent; ///< 1 + the index of the box that holds this one, which is earlier in the array; 0 for none.
  size_t start;  ///< The first byte of its content.
  size_t end;    ///< One past the last; equal to @p start for an empty box.
  /**
   * Its faces, size, line height, line-metrics policy, locations, alignment and baseline shift; and its
   * `unicode-bidi` and `direction` (::GLAYINLINE_TextStyle::unicode_bidi, `direction`), which open one embedding,
   * isolate or override round all its content, nested boxes and spans included, as a span's do round its text.
   */
  GLAYINLINE_TextStyle style;
  /**
   * The box's own `direction`, which says what side its start and end edges are on, whatever way its text reads:
   * ::GFNT_BIDI_LTR (0, CSS's initial value), ::GFNT_BIDI_RTL, or ::GFNT_BIDI_AUTO for the paragraph's. It does
   * not affect how the text is ordered (the style's `unicode_bidi` and `direction` do).
   */
  GFNT_BidiDirection direction;
  /**
   * The room the box takes at its inline start (the left of a left-to-right box, the right of a right-to-left
   * one): its margin, border and padding, summed. A length, finite and
   * signed (a negative margin takes room back); 0 for none. It takes room on its line, and no line break falls
   * between it and the first character of the content. A box with no text takes both edges where it stands. They are on the line the content
   * begins on; where bidirectional reordering breaks the box into pieces, it is outside the one furthest to the
   * start side. It is as long as it is given, not rounded to the paragraph's grid, as an inline object is.
   */
  double edge_start;
  /** As @p edge_start, at its inline end: on the line the content ends on, outside the piece furthest to that side. */
  double edge_end;
  /**
   * True where @p edge_start is 0 as the sum of a margin, a border and a padding that are not all 0 (a negative margin
   * takes back what a border adds). Such an edge takes no room, and is an edge all the same: the line it is on exists
   * (CSS 2 section 9.4.2), with the box's strut in its height. Ignored where @p edge_start is not 0.
   */
  bool edge_start_cancels;
  /** As @p edge_start_cancels, of @p edge_end. */
  bool edge_end_cancels;
  /**
   * `box-decoration-break: clone`: both edges are repeated on every line the box is broken over, and on each
   * fragment bidirectional reordering divides it into (the parts that text outside it would come between on an
   * infinitely long line, CSS Writing Modes 4 2.4.4), where they are measured as well as drawn. Otherwise
   * (`slice`) the start edge is on the line its content begins on and the end edge on the line it ends on. A part
   * of a box that has no edge on one side (one split around a block, or the rest of a `::first-line` twin) gives
   * 0 for that side.
   */
  bool clone;
  /**
   * True for a box with its own CSS `white-space-collapse` and `text-wrap-mode`, in @p white_space_collapse and
   * @p no_wrap; false for one that has its parent's (the paragraph options' for a box with no parent). White space is
   * treated as the box that holds it says, and collapses across box boundaries (CSS Text 3 section 4.1.1). A line may
   * break after a space only if the box that holds the space wraps; between two other characters, only if their nearest
   * common ancestor box wraps (section 5.1).
   */
  bool has_white_space;
  GLAYINLINE_WhiteSpaceCollapse white_space_collapse; ///< Read only with @p has_white_space.
  bool no_wrap;                                       ///< Read only with @p has_white_space.
  /**
   * The box's strut is not counted in the height of any line (its content's own characters, and its nested boxes'
   * struts, still are). Its alignment and baseline shift are kept, placed by its style's metrics as for any box, and
   * carried by its content. Aligned to the line's top or bottom, it is aligned by its content alone (by its baseline
   * where it has none on the line). For an inline box that the Quirks Mode Standard's line height calculation quirk
   * sets aside (section 3.3) but whose `vertical-align` moves it.
   */
  bool no_strut;
  /**
   * The box holds an absolutely positioned box, which is no part of the paragraph (::glayinline_layout_anchor() says where
   * it stands). An empty box where a line may wrap is on the line before, but for one that holds such a box, directly or in
   * an empty box inside it: that one, all the empty boxes in it and those after it there are on the line of the text that
   * follows. A box they are in that ends before that text has a piece there for them, with its end edge. Ignored on a box
   * with text.
   */
  bool holds_positioned;
  /** CSS `white-space-trim` on the box: GLAYINLINE_WhiteSpaceTrim bits; zero is `none`. */
  unsigned white_space_trim;
  /**
   * The box's margin, border and padding on its over side (up in horizontal text), summed: signed, in the caller's
   * unit, 0 for none. Part of its layout bounds unless its style's line-fit-edge is `leading`. A ruby on a base box
   * is not moved by it.
   */
  double edge_over;
  double edge_under; ///< As @p edge_over, on the under side.
  /**
   * The margins alone on the same sides. Only a negative one counts: it is also added to the layout bounds of the
   * boxes and text inside (css-inline-3 4.1), where line-fit-edge is not `leading`.
   */
  double margin_over;
  double margin_under;
  /** The box's own text properties, or NULL for its parent's (the paragraph's). Read at creation. */
  const GLAYINLINE_TextRules * text_rules;
  GLAYINLINE_WrapBreak wrap_before;  ///< CSS `wrap-before` on the box.
  GLAYINLINE_WrapBreak wrap_after;   ///< CSS `wrap-after` on the box.
  GLAYINLINE_WrapInside wrap_inside; ///< CSS `wrap-inside` on the box.
  /**
   * The edges its content area (::GLAYINLINE_BoxPiece::ascent and `descent`) is trimmed to, after CSS `text-box-trim` on
   * an inline box with its `text-box-edge`: ::GLAYINLINE_TEXT_EDGE_AUTO (0) leaves a side as it is, as TEXT and LEADING
   * do. The line's height is not changed. The over side takes CAP, EX or an ideographic edge; the under side
   * ALPHABETIC or an ideographic one.
   */
  GLAYINLINE_TextEdge content_over, content_under;
} GLAYINLINE_InlineBox;

/** @brief Kind of annotation attached to a source-text range. */
typedef enum GLAYINLINE_AnnotationKind {
  GLAYINLINE_ANNOTATION_RUBY = 0,
  GLAYINLINE_ANNOTATION_EMPHASIS
} GLAYINLINE_AnnotationKind;

/** @brief Side of the base range on which an annotation is placed. */
typedef enum GLAYINLINE_AnnotationPosition {
  GLAYINLINE_ANNOTATION_OVER = 0,
  GLAYINLINE_ANNOTATION_UNDER,
  GLAYINLINE_ANNOTATION_INTER_CHARACTER,
  /**
   * CSS `ruby-position: alternate` (alone, or with `over`): the levels of ruby on one base (siblings with the same
   * base range, in order) alternate between over and under. The first interlinear level, or one after only
   * inter-character levels, is over; a later one is the other side from the previous interlinear level, whatever that
   * level's own position was. Only for ruby.
   */
  GLAYINLINE_ANNOTATION_ALTERNATE,
  /** `ruby-position: alternate under`: as ::GLAYINLINE_ANNOTATION_ALTERNATE, but the first interlinear level is under. */
  GLAYINLINE_ANNOTATION_ALTERNATE_UNDER
} GLAYINLINE_AnnotationPosition;

/**
 * @brief CSS `ruby-align`: where the annotation sits over its base, and where the room a base narrower than its
 * annotation takes is put: after the base (START), half on each side (CENTER), between its units (SPACE_BETWEEN; as
 * CENTER for a base of one), or around each unit (SPACE_AROUND).
 */
typedef enum GLAYINLINE_AnnotationAlign {
  GLAYINLINE_ANNOTATION_ALIGN_START = 0,
  GLAYINLINE_ANNOTATION_ALIGN_CENTER,
  GLAYINLINE_ANNOTATION_ALIGN_SPACE_BETWEEN,
  GLAYINLINE_ANNOTATION_ALIGN_SPACE_AROUND
} GLAYINLINE_AnnotationAlign;

/**
 * @brief Where the slack of a justified line goes, after CSS `text-justify`.
 *
 * Every opportunity gets the same share. The last character of a line has none after it, and a
 * line that ends a paragraph or a newline, a truncated line and any line of an unbounded layout
 * are not justified.
 */
typedef enum GLAYINLINE_Justify {
  /**
   * Spaces, and the gap after every CJK ideograph, kana, bopomofo, CJK symbol or punctuation, or
   * full- or half-width form (not Hangul, which is justified by its spaces, and not the em dash
   * or ellipsis), and before one that follows something other than a space. A space is one
   * opportunity, whatever stands beside it. This is what Chromium does, and for text with no
   * ideographs it is the same as ::GLAYINLINE_JUSTIFY_INTER_WORD.
   */
  GLAYINLINE_JUSTIFY_AUTO = 0,
  GLAYINLINE_JUSTIFY_INTER_WORD,       ///< Spaces only: a gap in a script written without them stays closed.
  GLAYINLINE_JUSTIFY_INTER_CHARACTER,  ///< After every character (every cluster), spaces included; a run of objects counts as one.
  /**
   * Arabic-script words are lengthened inside, by whole tatweels (U+0640) drawn where the word is
   * stretched, and the rest of the slack goes to the spaces. One place per word is chosen by the
   * connection-priority scheme of Internet Explorer 6 (an author's own tatweel, after a seen or
   * sad, before a final letter by class, ...), from Unicode's joining data; ligatures a font
   * must draw whole (lam-alef) are never pulled apart. The word is reshaped with the tatweels in
   * it, so the glyphs are the ones the font makes of the longer word (Amiri's own long tatweel
   * glyphs, and the letters' forms beside them), and the paragraph's glyphs for those letters are
   * replaced. A face with no tatweel, a pair the font ligates and a place whose letters cannot
   * be reproduced fall to the next best place. A stroke is whole tatweels, so a word with room
   * for less than one is left to the spaces and a line with no spaces may fall short by less
   * than one. How the slack is divided is ::GLAYINLINE_ParagraphOptions::space_share. Horizontal text
   * only; a vertical paragraph is justified as by ::GLAYINLINE_JUSTIFY_INTER_WORD. Chromium's patch for
   * `text-justify: kashida` is the model, and `make check-oracle-kashida` holds this to its
   * published screenshots.
   */
  GLAYINLINE_JUSTIFY_KASHIDA,
  GLAYINLINE_JUSTIFY_NONE,             ///< Not at all: the line is set as if aligned to its start.
  /**
   * CSS `text-justify: ruby`: as ::GLAYINLINE_JUSTIFY_AUTO but for spaces and other word separators, which take
   * none, and the gap between two Bopomofo characters, which takes none (CSS Text 4). Meant for ruby annotations,
   * whose own text a ruby container spreads at these opportunities. CSS's `no-compress` needs no value: no
   * justification here ever reduces spacing.
   */
  GLAYINLINE_JUSTIFY_RUBY
} GLAYINLINE_Justify;

/**
 * @brief CSS `ruby-overhang`. AUTO lets a ruby wider than its base hang over the characters beside it on the line, on
 * each side by at most half a character of the annotation or half the neighbor, and never over text that reaches further
 * toward the ruby than the base does. SPACES lets it hang over the blank room next to its base and nothing else: white
 * space that is kept, U+00A0 and the other space separators, the blank half of a full-width opening or closing mark, and
 * the blank quarter of a full-width middle dot, except what `text-spacing-trim` took. It does not hang over spaces at the
 * end of a line.
 */
typedef enum GLAYINLINE_RubyOverhang {
  GLAYINLINE_RUBY_OVERHANG_NONE = 0,
  GLAYINLINE_RUBY_OVERHANG_AUTO,
  GLAYINLINE_RUBY_OVERHANG_SPACES
} GLAYINLINE_RubyOverhang;

/** @brief Mark shape used when an emphasis annotation has no literal text. */
typedef enum GLAYINLINE_EmphasisMarkKind {
  GLAYINLINE_EMPHASIS_MARK_DEFAULT = 0, ///< Filled dot for Latin; filled sesame for CJK.
  GLAYINLINE_EMPHASIS_MARK_DOT,
  GLAYINLINE_EMPHASIS_MARK_CIRCLE,
  GLAYINLINE_EMPHASIS_MARK_DOUBLE_CIRCLE,
  GLAYINLINE_EMPHASIS_MARK_TRIANGLE,
  GLAYINLINE_EMPHASIS_MARK_SESAME,
  GLAYINLINE_EMPHASIS_MARK_STRING,
  /**
   * The open form of the default shape, which `text-emphasis-style: open` alone asks for (css-text-decor-4,
   * text-emphasis-style-property): a hollow circle for Latin and a hollow sesame for CJK in vertical text, chosen as
   * ::GLAYINLINE_EMPHASIS_MARK_DEFAULT chooses. An emphasis mark only; a ruby takes ::GLAYINLINE_EMPHASIS_MARK_DEFAULT.
   */
  GLAYINLINE_EMPHASIS_MARK_DEFAULT_OPEN
} GLAYINLINE_EmphasisMarkKind;

/**
 * @brief CSS `text-emphasis-skip`: the characters that take no emphasis mark, as bits that combine. 0 is the
 * initial value, `spaces punctuation`. Control, format and unassigned characters (Cc, Cf, Cn) never take one.
 */
typedef enum GLAYINLINE_EmphasisSkip {
  /** Separators (Z*), but not a space that combines with a combining character. */
  GLAYINLINE_EMPHASIS_SKIP_SPACES = 1,
  /** Punctuation (P*) but for what ::GLAYINLINE_EMPHASIS_SKIP_SYMBOLS counts as a symbol. */
  GLAYINLINE_EMPHASIS_SKIP_PUNCTUATION = 2,
  /** Symbols (S*), and the Po characters NFKD-equivalent to `#`, `%`, `‰`, `‱`, `٪`, `؉`, `؊`, `&`, `⁊`, `@`, `§`,
   *  `¶`, `⁋`, `⁓` or `〽`. */
  GLAYINLINE_EMPHASIS_SKIP_SYMBOLS = 4,
  /** Characters whose East_Asian_Width is not F or W. */
  GLAYINLINE_EMPHASIS_SKIP_NARROW = 8
} GLAYINLINE_EmphasisSkip;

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
GLAYINLINE_API bool glayinline_emphasis_marks_unit(const uint32_t * codepoints, size_t count);

/**
 * @brief As glayinline_emphasis_marks_unit(), under `text-emphasis-skip` @p skip (::GLAYINLINE_EmphasisSkip bits; 0
 * for the initial value, which glayinline_emphasis_marks_unit() has).
 */
GLAYINLINE_API bool glayinline_emphasis_marks_unit_skipping(const uint32_t * codepoints, size_t count, unsigned skip);

/**
 * @brief Whether a collapsible segment break between @p before and @p after is removed rather than made a space.
 *
 * The pinned css-text-4 leaves this to the user agent; this is the rule its editors proposed (kept in the draft's
 * source, cut from the published text), which the library takes as its own and applies in every paragraph and every
 * annotation, so that a caller (a block ellipsis, a ruby container's white space) can apply the same one. In order:
 * removed when either side is U+200B ZERO WIDTH SPACE (which stays); when both sides are in the space-discarding
 * character set (css-text-4 Appendix F, with the blocks its rule adds after Unicode 13.0); when both sides have an East
 * Asian Width of Fullwidth, Wide or Halfwidth and neither is Hangul; and, for Chinese or Japanese content, when one
 * side is punctuation or a symbol (P*, S*) of Ambiguous width and the other is Fullwidth, Wide or Halfwidth and not
 * Hangul. An emoji of Wide or Neutral width counts as Ambiguous. Otherwise the break becomes a space. @p before and
 * @p after are the characters on either side once the white space around the break is collapsed away (a paragraph
 * passes over default ignorable characters other than U+200B to find them); @p language
 * is the content language of the text the break is in.
 */
GLAYINLINE_API bool glayinline_segment_break_removed(uint32_t before, uint32_t after, GLAYINLINE_ContentLanguage language);

/**
 * @brief Whether @p cp is in css-text-4's space-discarding character set (Appendix F): the blocks it lists for Unicode
 * 13.0, and those added since whose initial contents are at least half Han, Hiragana, Katakana or Yi (under the pinned
 * Unicode 17.0: Kana Extended-B and CJK Unified Ideographs Extensions H, I and J).
 */
GLAYINLINE_API bool glayinline_space_discarding(uint32_t cp);

/** @brief What a text begins with, for a CSS `::first-letter` that waits for its text (glayinline_first_letter()). */
typedef enum GLAYINLINE_FirstLetter {
  GLAYINLINE_FIRST_LETTER_BLANK = 0,    ///< White space alone, or nothing: the letter may be in the text after it.
  GLAYINLINE_FIRST_LETTER_PUNCTUATION,  ///< Punctuation to its end: a letter in the text after it may follow.
  GLAYINLINE_FIRST_LETTER_TEXT,         ///< The first-letter text.
  GLAYINLINE_FIRST_LETTER_NONE          ///< Something else, or the end of the line: there is no first-letter text.
} GLAYINLINE_FirstLetter;

/**
 * @brief Find the first-letter text at the start of @p text (css-pseudo-4, "Finding the First Letter").
 *
 * It is the first letter, number or symbol, a typographic character unit, with the punctuation before it and the
 * spaces among that, and with the punctuation after it, but for opening punctuation and dashes, and the spaces among
 * that, but for word separators (U+0020, U+00A0). U+3000 is no space of either. Two things go beyond the text:
 * spaces before any punctuation are taken in where they do not collapse away, as Chromium and Firefox do
 * (csswg-drafts issue 9413), and a preserved tab among those spaces.
 *
 * White space is as @p white_space leaves it: what collapses is a space, a preserved segment break before the letter
 * ends the first line without one, and where spaces alone are preserved a tab or a segment break is a space. A
 * carriage return is a space (css-text-4, 3).
 *
 * @param text One text node's text, or the part of it that is left, in UTF-8. NULL only with a zero @p length.
 * @param after_punctuation Whether ::GLAYINLINE_FIRST_LETTER_PUNCTUATION was found just before @p text and waits.
 * @param dutch Whether the content language is Dutch, whose "ij" is one letter, with an acute accent too.
 * @param start Receives the first byte of the text found, or of the punctuation; what is before it is passed over.
 * @param end Receives one past its last byte. Both are 0 for the other two results.
 * @return What was found. Ill-formed UTF-8 before the letter is ::GLAYINLINE_FIRST_LETTER_NONE.
 */
GLAYINLINE_API GLAYINLINE_FirstLetter glayinline_first_letter(const char * text, size_t length,
    GLAYINLINE_WhiteSpaceCollapse white_space, bool after_punctuation, bool dutch, size_t * start, size_t * end);

/** One base that a spanning ruby annotation is over (::GLAYINLINE_Annotation::columns). */
typedef struct GLAYINLINE_RubyColumn {
  size_t length;                     ///< Its base text in bytes, more than 0.
  GLAYINLINE_AnnotationAlign align;  ///< That base box's own `ruby-align`.
} GLAYINLINE_RubyColumn;

/**
 * @brief Ruby text or emphasis marks attached to a byte range in the paragraph.
 *
 * Ranges use UTF-8 byte offsets and must end on character boundaries. Siblings must be disjoint
 * or have the same base range; children must be strictly contained in their parent's range.
 * A non-empty UTF-8 @p text and its explicit byte length are required for ruby and STRING emphasis marks;
 * preset emphasis marks use a zero length and NULL text. Text and child descriptors are copied
 * during paragraph creation. The style's faces and feature data follow the same lifetime rules
 * as a text span. Annotation run glyph clusters and byte ranges are relative to annotation text;
 * GLAYINLINE_LineAnnotation maps them back to the source base range.
 */
typedef struct GLAYINLINE_Annotation {
  size_t base_start;
  size_t base_end;
  GLAYINLINE_AnnotationKind kind;
  /**
   * Its side. ::GLAYINLINE_ANNOTATION_INTER_CHARACTER is for ruby only (css-ruby-1): in a vertical paragraph, or in
   * an inter-character annotation's own text, it has the effect of `over` and is reported as that; in horizontal text
   * the annotation is set `vertical-rl` in a column of its own spliced in right of its base (after the columns of the
   * inter-character levels before it there), which the line's measure counts and no line break comes between. The
   * column is as tall as the base's content box, or as its text if that is longer: from the content box's top under
   * ::GLAYINLINE_ANNOTATION_ALIGN_START, else centered on it, the text at the column's top or centered in it alike.
   * ::GLAYINLINE_LineAnnotation::box is the column, and its runs are a column's (::GLAYINLINE_LineAnnotation::vertical).
   */
  GLAYINLINE_AnnotationPosition position;
  /**
   * How the text is set. A ruby's text is laid out in its container's direction (css-ruby-1 3.5): @p style.direction
   * where it is not ::GLAYINLINE_SPAN_DIRECTION_PARAGRAPH, else that of the ruby box (the parent of @p base_box) or
   * of the nearest box round the base that has one, else the paragraph's. An emphasis mark's is its first strong
   * letter's.
   */
  GLAYINLINE_TextStyle style;
  const char * text; ///< UTF-8 ruby text or the mark for each eligible emphasis cluster.
  /**
   * Explicit UTF-8 byte length; required for STRING marks. A ruby of length 0 (and @p text NULL or not) is an empty
   * annotation, which is also what an empty annotation container is: nothing along the line, with its track over the
   * base as for any annotation (css-ruby-1 "Block-axis Interlinear Layout"). An empty base is not a range: give an
   * inline object of no advance with `break_transparent` as the base.
   */
  size_t text_length;
  GLAYINLINE_AnnotationAlign align;   ///< The annotation's `ruby-align`, and the base's unless @p base_align_set.
  /**
   * The base's own `ruby-align` (on its `rb`), where it is not the annotation's: how the base is spread when the
   * annotation is longer. space-between and space-around spread at the base's justification opportunities (the
   * paragraph's `text-justify`; Han, Kana and Hangul inter-character under auto), and with none center it.
   */
  GLAYINLINE_AnnotationAlign base_align;
  bool base_align_set;
  /**
   * For a spanning annotation, the bases it is over, in order, their lengths adding up to the base range; NULL for one
   * base. Where the annotation is longer than the bases, each column gets an equal share of the difference and places
   * it by its own `align`, not by @p base_align (css-ruby-1 "Column sizing"). Ruby only, and not with @p merge or
   * @p merge_auto, whose bases are the siblings', each placed by its own base's `ruby-align`.
   * A ruby given no columns whose base the bases of other rubies strictly inside it cover, two or more without gap, spans
   * those (css-ruby-1 "Nested pairing"), each with its own ruby's @p base_align.
   */
  const GLAYINLINE_RubyColumn * columns;
  size_t column_count;
  bool merge;         ///< Merge compatible adjacent ruby siblings (same style/placement): `ruby-merge: merge`; their children are joined. Bases with only white space between them are adjacent where both have a @p base_box and the two boxes have one parent (one ruby).
  /**
   * `ruby-merge: auto` for compatible adjacent ruby siblings (as for @p merge, with @p merge_auto set on each): they
   * are laid out as separate, each in the columns of its own base, when every annotation fits within the advance of
   * its base, and as merged when any is wider (the specification's simplest conforming rule). Not with @p merge.
   */
  bool merge_auto;
  /**
   * The annotation container's `ruby-align` and `text-justify`, where they are not this annotation's: a merged run is
   * aligned by them (css-ruby-1 3.1.1), and one that stays separate by its own. Every sibling of a run must give the
   * same, and with them given its own `align` and `text-justify` may differ from its neighbours'. Ignored for an
   * annotation that is not merged.
   */
  bool has_merged_align;
  GLAYINLINE_AnnotationAlign merged_align; ///< Read only with @p has_merged_align.
  bool has_merged_text_justify;
  GLAYINLINE_Justify merged_text_justify;  ///< Read only with @p has_merged_text_justify.
  /**
   * The annotation's own `text-justify`, where it is not the sheet's `ruby`: the opportunities at which
   * space-around and space-between spread a ruby text narrower than its column; with none it is centered.
   */
  bool has_text_justify;
  GLAYINLINE_Justify text_justify; ///< Read only with @p has_text_justify.
  bool group_break;   ///< Make the ruby base indivisible; false leaves its normal break points.
  GLAYINLINE_RubyOverhang overhang; ///< Whether ruby may hang over plain neighbors; zero disables it.
  const struct GLAYINLINE_Annotation * children;
  size_t child_count;
  GLAYINLINE_EmphasisMarkKind mark_kind;
  /** For emphasis: ::GLAYINLINE_EmphasisSkip bits, or 0 for the initial `spaces punctuation`. Ignored for ruby. */
  unsigned emphasis_skip;
  bool filled; ///< Open circle/triangle/sesame when false; ignored for DOT and STRING.
  /**
   * A hidden ruby annotation (css-ruby-1 "Hiding Annotations": `visibility: collapse`). It is not laid out and has no
   * effect but to separate what is on either side: its base is set as plain text, a ruby beside it may hang over it,
   * and ruby merging does not join across it. A ruby whose text is byte for byte its base's is hidden without this
   * (auto-hidden), except
   * with @p merge, under which css-ruby-1 disables hiding. Its children are hidden with it. Ignored for emphasis.
   */
  bool hidden;
  /**
   * A ruby that is not auto-hidden though @p text is its base's: the caller compared their text contents and found them
   * different. The two ranges of bytes compared here hold no text of an annotation nested in the base (another item over
   * part of it) or in the annotation (its @p children), which is text of what it is nested in. Without effect on @p hidden.
   */
  bool own_text;
  /**
   * 1 + the index in GLAYINLINE_ParagraphOptions::boxes of the inline box that is this ruby's base (its `rb`; an
   * anonymous base is given a box of its own, without edges, whose parent is the ruby's box); 0 for none. Its
   * content must cover the base range. The annotation stands
   * against the box's content area, where `vertical-align` puts the box, as well as against the base's text: text in
   * the base moved toward the annotation takes it with it, and text moved away leaves it against the box. The box's own
   * edge_over and edge_under do not move the annotation, as in browsers, where css-ruby-1 "Block-axis Interlinear
   * Layout" has the base container hold its bases' margin boxes. Annotations of one
   * level whose base boxes have one parent (one ruby) share one track, as thick as the union of theirs, each moved
   * off its baseline by the alignment and baseline shift of its own style. The margins, borders and paddings of the box, and of boxes inside it, are
   * part of the column: a wider annotation spreads the base less by them, and a narrower one is placed over them too.
   * Ruby only. In a child annotation,
   * whose base is in its parent's text, the index is into the parent's @p boxes.
   */
  size_t base_box;
  /**
   * The annotation's margin, border and padding on its over and under sides, each summed, signed, in the caller's
   * unit; 0 for none. Its annotation container holds its margin box (css-ruby-1 "Block-axis Interlinear Layout"), so
   * its track is that much thicker on each side. A negative one takes no more from a side than the annotation's line has
   * there, as in browsers. An inter-character annotation's column has `edge_under` on its left
   * and `edge_over` on its right. Ruby only.
   */
  double edge_over;
  double edge_under; ///< As @p edge_over, on the under side.
  /**
   * The annotation's own content, where it is more than text in @p style (`<rt>a<b>b</b><img></rt>`): spans over
   * @p text, as a paragraph's (styles, inline objects), their lengths summing to @p text_length; NULL and 0 for
   * @p style throughout. @p style stays the annotation container's: its strut, its own `vertical-align`, and what
   * merging compares. Copied during creation. Ruby only.
   */
  const struct GLAYINLINE_TextSpan * spans;
  size_t span_count;
  /**
   * Inline boxes over @p text, as ::GLAYINLINE_ParagraphOptions::boxes over a paragraph's text (edges, struts,
   * decoration); their pieces are in ::GLAYINLINE_LineAnnotation::boxes. Where an annotation is broken across lines,
   * a box cut by the break has no edge at the cut unless it is a clone. Copied during creation. Ruby only.
   */
  const struct GLAYINLINE_InlineBox * boxes;
  size_t box_count;
  /**
   * Inter-annotation white space (css-ruby-1 2.2): the white space between two annotations of a level, as in
   * `<rt>World</rt> <rt>Wide</rt>`, paired in a column of its own with the base range it is over: the inter-base
   * white space between the two bases, or where there is none, an empty base (a zero-advance `break_transparent`
   * inline object; see @p text_length). Its text is only white space (space, tab, line feed, carriage return), or
   * none where the caller removed the line breaks it was (css-text-3 4.1.3), which is a column of no width; and
   * it has no children. It is never auto-hidden, since it is not an annotation, and it is set as white space inside
   * a line of annotations: where the paragraph's white space collapses, it is one space, not the nothing a space at
   * the end of a line is. RUBY only.
   */
  bool white_space;
  /**
   * True for an annotation with its own CSS `white-space-collapse` and `text-wrap-mode` (its `rt`'s, where they are not
   * the block's), in @p white_space_collapse and @p no_wrap; false for one that has the paragraph's. Its text's white
   * space is collapsed as its own says. An annotation that does not wrap is never divided where a forced break
   * divides its base (css-ruby-1 "Breaking Within Bases"): it stays whole, over the first piece. RUBY only.
   */
  bool has_white_space;
  GLAYINLINE_WhiteSpaceCollapse white_space_collapse; ///< Read only with @p has_white_space.
  bool no_wrap;                                       ///< Read only with @p has_white_space.
} GLAYINLINE_Annotation;

/** @brief Where a line's slack goes. START and END follow the paragraph's direction. */
typedef enum GLAYINLINE_Align {
  GLAYINLINE_ALIGN_START = 0, ///< The side the paragraph begins on.
  GLAYINLINE_ALIGN_END,       ///< The other side.
  GLAYINLINE_ALIGN_LEFT,
  GLAYINLINE_ALIGN_RIGHT,
  GLAYINLINE_ALIGN_CENTER,
  /**
   * Both edges: the opportunities of ::GLAYINLINE_ParagraphOptions::justify on a line grow so it fills
   * the room. A line that ends a paragraph or a newline, a truncated line, a line with no
   * opportunity on it and any line of an unbounded layout is aligned to the start instead.
   */
  GLAYINLINE_ALIGN_JUSTIFY
} GLAYINLINE_Align;

/** @brief How the last line, or a line ended by a hard break, is aligned. */
typedef enum GLAYINLINE_AlignLast {
  GLAYINLINE_ALIGN_LAST_AUTO = 0, ///< Follow align; justified text starts unless justify_last is set.
  GLAYINLINE_ALIGN_LAST_START,
  GLAYINLINE_ALIGN_LAST_END,
  GLAYINLINE_ALIGN_LAST_LEFT,
  GLAYINLINE_ALIGN_LAST_RIGHT,
  GLAYINLINE_ALIGN_LAST_CENTER,
  GLAYINLINE_ALIGN_LAST_JUSTIFY
} GLAYINLINE_AlignLast;

/**
 * @brief CSS `text-group-align` (CSS Text 4 section 7.3): to which side the lines are aligned as a group.
 *
 * Group alignment pads each line box by the shortest remaining space of all the line boxes it is over, on the side
 * or sides the value names, and text-align (and justification) then works within the room left. The lines it is
 * over are all those of the block formatting context, which may be many paragraphs. So the caller finds that
 * shortest space, from ::GLAYINLINE_Line::remaining of a layout without group alignment, and gives it as
 * ::GLAYINLINE_ParagraphOptions::text_group_space. Line breaking does not change: no line is padded by more than its
 * own remaining space.
 */
typedef enum GLAYINLINE_TextGroupAlign {
  GLAYINLINE_TEXT_GROUP_ALIGN_NONE = 0,
  GLAYINLINE_TEXT_GROUP_ALIGN_START,   ///< Pads each line's inline end side.
  GLAYINLINE_TEXT_GROUP_ALIGN_END,     ///< Pads each line's inline start side.
  GLAYINLINE_TEXT_GROUP_ALIGN_LEFT,    ///< Pads each line's line-right side.
  GLAYINLINE_TEXT_GROUP_ALIGN_RIGHT,   ///< Pads each line's line-left side.
  GLAYINLINE_TEXT_GROUP_ALIGN_CENTER   ///< Pads each side by half.
} GLAYINLINE_TextGroupAlign;

/** @brief How eagerly a line breaks, after CSS `line-break`. */
typedef enum GLAYINLINE_LineBreak {
  GLAYINLINE_LINE_BREAK_NORMAL = 0, ///< UAX #14 with the conventional tailoring.
  GLAYINLINE_LINE_BREAK_STRICT,     ///< Also keeps small kana and the like with what precedes.
  GLAYINLINE_LINE_BREAK_LOOSE,      ///< Allows breaks before small kana and the like.
  GLAYINLINE_LINE_BREAK_ANYWHERE    ///< Breaks between any two characters.
} GLAYINLINE_LineBreak;

/** @brief Emergency word wrapping, after CSS `overflow-wrap`. */
typedef enum GLAYINLINE_OverflowWrap {
  GLAYINLINE_OVERFLOW_WRAP_NORMAL = 0, ///< Only the ordinary line-break and hyphenation opportunities.
  GLAYINLINE_OVERFLOW_WRAP_ANYWHERE,   ///< Emergency grapheme breaks reduce min-content width.
  GLAYINLINE_OVERFLOW_WRAP_BREAK_WORD  ///< Emergency grapheme breaks do not reduce min-content width.
} GLAYINLINE_OverflowWrap;

/** @brief How words may break, after CSS `word-break`. */
typedef enum GLAYINLINE_WordBreak {
  GLAYINLINE_WORD_BREAK_NORMAL = 0,
  GLAYINLINE_WORD_BREAK_BREAK_ALL, ///< Emergency breaks between typographic units are ordinary breaks.
  GLAYINLINE_WORD_BREAK_KEEP_ALL,  ///< Suppress implicit breaks between adjacent CJK letter units.
  GLAYINLINE_WORD_BREAK_BREAK_WORD, ///< Legacy CSS alias for normal plus overflow-wrap:anywhere.
  GLAYINLINE_WORD_BREAK_AUTO_PHRASE, ///< Prefer Japanese phrase boundaries when available.
  /**
   * CSS `manual`: as ::GLAYINLINE_WORD_BREAK_NORMAL, but without lexical breaking: text of Line_Break class SA (Thai,
   * Lao, Khmer, Myanmar, ...) is broken as AL, so ::GLAYINLINE_ParagraphOptions::sa_break_provider is not asked and
   * such a run breaks only where the author put a break (a space, U+200B). Syllable-based breaks in other scripts
   * are kept.
   */
  GLAYINLINE_WORD_BREAK_MANUAL,
  /**
   * CSS `keep-hangul`: as ::GLAYINLINE_WORD_BREAK_NORMAL, but every character of the Hangul script has Line_Break
   * class AL, so a line does not end between two syllables and ends at spaces as in Latin text. Ideographs are as in
   * `normal`.
   */
  GLAYINLINE_WORD_BREAK_KEEP_HANGUL
} GLAYINLINE_WordBreak;

/**
 * @brief Which punctuation hangs at the edges of a line, after CSS `hanging-punctuation` (CSS Text 4): a bit set.
 *
 * A glyph that hangs is not counted in measuring the line for fit, alignment or justification and is drawn outside
 * the line's edge, as if its advance were a negative margin; it is ink overflow. At most one character hangs at each edge. Padding or a
 * border between the glyph and the edge keeps it from hanging, and a mark that is not a single code point does not hang.
 * ::GLAYINLINE_HANGING_FORCE_END and ::GLAYINLINE_HANGING_ALLOW_END are alternatives. The default, zero, is `none`.
 */
typedef enum GLAYINLINE_HangingPunctuation {
  GLAYINLINE_HANGING_NONE = 0,
  /** An opening bracket or quote (Ps, Pf, Pi, the ASCII quotes) or an ideographic space at the start of the paragraph's first line. */
  GLAYINLINE_HANGING_FIRST = 1,
  /** A closing bracket or quote (Pe, Pf, Pi, the ASCII quotes) at the end of the paragraph's last line. */
  GLAYINLINE_HANGING_LAST = 2,
  /** A stop or comma (the table of the specification) at the end of every line hangs. */
  GLAYINLINE_HANGING_FORCE_END = 4,
  /** A stop or comma at the end of a line hangs only as far as it does not fit, so one that fits is justified with the line. */
  GLAYINLINE_HANGING_ALLOW_END = 8
} GLAYINLINE_HangingPunctuation;

/** @brief How soft wrap opportunities are selected, after CSS `text-wrap-style`. */
typedef enum GLAYINLINE_TextWrapStyle {
  GLAYINLINE_TEXT_WRAP_AUTO = 0, ///< Use the ordinary greedy line breaker.
  /** Balance line lengths within short forced-break groups. Under a clamp (::GLAYINLINE_ParagraphOptions::max_lines
   *  cutting text off) the lines are broken stably, cut, and then what is kept is balanced, as css-overflow-4 says. */
  GLAYINLINE_TEXT_WRAP_BALANCE,
  GLAYINLINE_TEXT_WRAP_STABLE,   ///< Keep the greedy break decisions independent of later lines.
  GLAYINLINE_TEXT_WRAP_PRETTY,   ///< Prefer balanced line lengths in short groups (Ghoti policy).
  GLAYINLINE_TEXT_WRAP_AVOID_SHORT_LAST_LINE ///< Move a trailing word to a short final line when it fits.
} GLAYINLINE_TextWrapStyle;


/** @brief What hyphenation a paragraph does, after CSS `hyphens`. */
typedef enum GLAYINLINE_Hyphens {
  /**
   * Only where the text says: a soft hyphen (U+00AD) is a place a line may break, and a line
   * that does break there shows a hyphen at its end. Anywhere else a word is not split.
   */
  GLAYINLINE_HYPHENS_MANUAL = 0,
  GLAYINLINE_HYPHENS_NONE,  ///< A soft hyphen is not a place to break either; it is invisible.
  /** Soft hyphens, and the places ::GLAYINLINE_Hyphenator names in the words it is asked about. */
  GLAYINLINE_HYPHENS_AUTO,
  /**
   * As ::GLAYINLINE_HYPHENS_MANUAL, but a soft hyphen after an ideograph is a place to break (with no
   * hyphen shown), as Pango has it. With ::GLAYINLINE_HYPHENS_MANUAL, Chromium's way, a soft hyphen
   * after an ideograph is no place to break and is invisible: the break falls where it would
   * have without it.
   */
  GLAYINLINE_HYPHENS_MANUAL_PANGO
} GLAYINLINE_Hyphens;

/**
 * The CSS text properties that apply to text, for the text in an inline box: what
 * ::GLAYINLINE_ParagraphOptions says for the whole paragraph, and each member means what the field of the same name
 * means there. A zeroed one is every initial value with no hyphenation limits.
 *
 * A soft wrap opportunity after a space that goes at the break is the space's own box's; one between two characters,
 * which css-text-4 leaves undefined where the two differ, is the nearest box's that holds both (as `white-space` is).
 * Hyphenation is asked of the box that holds the character before the hyphen, and `hyphenate_limit_word` of the box
 * that holds the word's first.
 */
struct GLAYINLINE_TextRules {
  GLAYINLINE_LineBreak line_break;
  GLAYINLINE_WordBreak word_break;
  GLAYINLINE_OverflowWrap overflow_wrap;
  GLAYINLINE_Hyphens hyphens;
  size_t hyphenate_limit_word;
  size_t hyphenate_limit_before;
  size_t hyphenate_limit_after;
  /** CSS `tab-size` as a length, in the caller's unit: the stops of the tabs in this text; 0 for the paragraph's. */
  double tab_width;
  unsigned hanging_punctuation; ///< Of the characters in this text, as the paragraph's field says.
  GLAYINLINE_Justify justify;   ///< Where this text takes justification space, by the unit's first character.
};

/**
 * @brief Where a word may be hyphenated. The library has no hyphenation data (patterns are a
 * dictionary per language, each with its own licence); a caller supplies the dictionary, and
 * ::glayinline_pattern_hyphenator_create() turns TeX's pattern files into this.
 *
 * Asked once for every word of two or more letters that holds no soft hyphen (a word is a stretch
 * of letters and combining marks within one span), when the paragraph is made, and only for
 * ::GLAYINLINE_HYPHENS_AUTO. A point it names is a place a line may break, with a hyphen added at the
 * end of the line it breaks.
 */
typedef struct GLAYINLINE_Hyphenator {
  void * ctx; ///< Passed to the callback untouched.
  /**
   * @brief Mark where a hyphen may stand in a word.
   *
   * @param word The word, UTF-8, not terminated.
   * @param length Its length in bytes.
   * @param language The span's ::GLAYINLINE_TextStyle::hyphenation_key if not 0, else its language system tag, or 0.
   * @param allowed @p length + 1 bytes, all zero: set `allowed[k]` to 1 where a hyphen may stand
   *   before the byte at offset @p k. Entries 0 and @p length, and any that is not on a
   *   character boundary, are ignored.
   * @return ::GLAYINLINE_OK, or an error, which ends ::glayinline_paragraph_create() with that error.
   */
  GLAYINLINE_Result (*points)(void * ctx, const char * word, size_t length, GFNT_Tag language,
      uint8_t * allowed);
} GLAYINLINE_Hyphenator;

/** @brief A hyphenator built from a language's TeX hyphenation patterns; see ::glayinline_pattern_hyphenator_create(). */
typedef struct GLAYINLINE_PatternHyphenator GLAYINLINE_PatternHyphenator;

/**
 * @brief Build a hyphenator from Liang's patterns, the data of TeX's hyphenation, in the plain-text form of the TeX
 *   hyphenation project (`hyph-xx.pat.txt` and `hyph-xx.hyp.txt`).
 *
 * @p patterns is a file of whitespace-separated patterns, each letters with a digit between or around them (`.ach4`; `.`
 * is the edge of a word; `%` starts a comment to the end of the line). @p exceptions, which may be empty, is a file of
 * words with `-` where each may break: a word listed is hyphenated at those places and no others, as TeX does. Both
 * are UTF-8; patterns are matched against the word lowercased, character by character (a simple case mapping, which is
 * what the pattern files are written in). A later pattern or exception with the same letters replaces an earlier. The
 * library carries no patterns of its own: they are a dictionary per language, each file under its own licence, and
 * the caller supplies them.
 *
 * Every place TeX would break is marked, including those close to a word's ends: that is the caller's
 * ::GLAYINLINE_ParagraphOptions::hyphenate_limit_before and `_after` (TeX's `\lefthyphenmin` and `\righthyphenmin`).
 * A word of more than 4096 characters has no points. One hyphenator is for one language; it reads its @p language
 * argument not at all, so a caller with several languages keeps one per language and chooses in its own callback.
 *
 * @param allocator What the hyphenator is made with, or NULL for the default.
 * @param out Receives it, free with ::glayinline_pattern_hyphenator_free(). Written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a missing argument, a token that is not valid UTF-8 or has no letters)
 *   or ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_pattern_hyphenator_create(const char * patterns, size_t patterns_length,
    const char * exceptions, size_t exceptions_length, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_PatternHyphenator ** out, GLAYINLINE_Error * error);

/** @brief Free a pattern hyphenator, and make nothing of NULL. The paragraphs made with it have finished with it already. */
GLAYINLINE_API void glayinline_pattern_hyphenator_free(GLAYINLINE_PatternHyphenator * hyphenator);

/** @brief The ::GLAYINLINE_Hyphenator callback for a pattern hyphenator (pass the hyphenator as its @p ctx), for a caller that wraps it. */
GLAYINLINE_API GLAYINLINE_Result glayinline_pattern_hyphenator_points(void * ctx, const char * word, size_t length,
    GFNT_Tag language, uint8_t * allowed);

/** @brief The ::GLAYINLINE_Hyphenator that uses @p hyphenator, to set as ::GLAYINLINE_ParagraphOptions::hyphenator. It must outlive the paragraph's creation. */
GLAYINLINE_API GLAYINLINE_Hyphenator glayinline_pattern_hyphenator_callback(const GLAYINLINE_PatternHyphenator * hyphenator);

/**
 * @brief CSS `hyphenate-limit-last` (css-text-4 6.4): which last lines may not end at a hyphenation point.
 *
 * A paragraph laid out whole ends in no column, page or spread, so for it only ::GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS
 * does anything: the last full line, the one before the paragraph's last, does not end at a hyphenation point. In a
 * flow (::glayinline_paragraph_layout_boxes()) the other values act at the break that ::GLAYINLINE_FlowOptions::fragment
 * says follows the flow's last line.
 */
typedef enum GLAYINLINE_HyphenateLimitLast {
  GLAYINLINE_HYPHENATE_LIMIT_LAST_NONE = 0, ///< No restriction: the initial value.
  GLAYINLINE_HYPHENATE_LIMIT_LAST_ALWAYS,   ///< The last full line, and the last line before any column, page or spread break.
  GLAYINLINE_HYPHENATE_LIMIT_LAST_COLUMN,   ///< The last line before any column, page or spread break.
  GLAYINLINE_HYPHENATE_LIMIT_LAST_PAGE,     ///< The last line before a page or spread break.
  GLAYINLINE_HYPHENATE_LIMIT_LAST_SPREAD    ///< The last line before a spread break.
} GLAYINLINE_HyphenateLimitLast;

/** @brief What a paragraph is, apart from its text and styles. A zeroed one is valid. */
typedef struct GLAYINLINE_ParagraphOptions {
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
   * The distance between tab stops, from the start of each line, in the caller's unit
   * pixels; 0 for eight spaces of the first span's first face. A tab nearer to its stop than half the advance of the
   * zero of its own text goes to the next one (CSS Text 3, 4.1.2). For a CSS `tab-size` of 0 give the least positive
   * length: the tab then takes no more than two steps of the grid.
   */
  double tab_width;
  GFNT_FontProvider font_provider; ///< Or zeroed for none.
  GLAYINLINE_PresentationProvider presentation_provider; ///< Or zeroed for none.
  /**
   * Where a line may break inside a run of the scripts UAX #14 cannot segment (Thai, Lao, Khmer, Myanmar: the `SA`
   * class), which only a dictionary can say. Or zeroed for none, under which such a run breaks only at the places the
   * standard gives it (none inside the run). The callback is `unicode`'s: asked about one position strictly inside one
   * run, it answers whether a break is allowed there, and offsets are codepoints of the paragraph's text. It is read
   * while the paragraph is created and not after, so it need not outlive the call. The library carries no
   * dictionary: ICU's, `libthai`, or a word list are the caller's to supply.
   */
  GUNI_BreakProvider sa_break_provider;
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
   * For ::GLAYINLINE_JUSTIFY_KASHIDA, the part of the slack that goes to the spaces, from 0
   * (all of it to the strokes: the default) to 1 (all of it to the spaces, which is
   * ::GLAYINLINE_JUSTIFY_INTER_WORD). CSS `text-kashida-space` is one minus this. What the strokes
   * cannot take (no word with a place on the line, or a stroke at its longest) goes to the spaces,
   * and what the spaces cannot take (none on the line) to the strokes.
   */
  double space_share;
  /**
   * Justify the last line of the paragraph, and a line that ends at a newline, as the others
   * (CSS `text-align-last: justify`). Only with ::GLAYINLINE_ALIGN_JUSTIFY.
   */
  bool justify_last;
  GLAYINLINE_WritingMode writing_mode;   ///< Which way lines run and stack.
  /** How characters sit in a vertical mode; ignored for ::GLAYINLINE_WRITING_HORIZONTAL_TB. */
  GLAYINLINE_TextOrientation text_orientation;
  /**
   * The block's CSS `dominant-baseline`: what the spans and boxes outside any box are aligned by, the root inline box's
   * (and the strut's) baseline, and the one each line's ::GLAYINLINE_Line::baseline is. ::GLAYINLINE_TextStyle has the
   * spans' and boxes' own.
   */
  GLAYINLINE_DominantBaseline dominant_baseline;
  /** Include the first span's inline box as a paragraph strut on every line; off by default. */
  bool strut;
  /**
   * Collapsible white space removed at a line's start or end (CSS Text 3 section 4.1.2: `white-space-collapse` of
   * `collapse` or `preserve-breaks`), or removed anywhere by collapsing (4.1.1: the second space of two, a segment
   * break that is discarded), adds nothing to the line's height: neither its own line height nor, through it,
   * the strut of a box it is in. A line with nothing else on it has only what @p strut and its empty boxes give it.
   * Off by default, where such a space is measured as any character. For the Quirks Mode Standard's line height
   * calculation quirk (section 3.3), under which only characters that stay on a line count toward its height.
   */
  bool removed_space_no_height;
  /**
   * CSS `line-height-step` (css-rhythm-1, "Adjusting Line Box Heights"), in the caller's units; 0 for none. The height of
   * each line box, its annotations included, is rounded up to the next multiple of it, and what that adds is shared
   * equally between the line's over and under sides. What `vertical-align` puts at the line's top or bottom goes to the
   * edges of the taller line; everything else keeps its place. Lines beside one another in one line box are rounded
   * as one. A line without height keeps none. Heights are exact multiples of the step; a line less than half a step
   * of the paragraph's grid higher than a multiple is put at that multiple, and not at the next. Finite and not
   * negative.
   */
  double line_height_step;
  /**
   * The style the strut takes (its faces, size, line height, alignment, baseline shift, line-metrics policy and
   * locations) in place of the first span's, or NULL for the first span's: a root element's own style, when the
   * first span is not the root's, or has no characters. Its faces and variations outlive the paragraph as a span's
   * do. Copied during creation.
   */
  const GLAYINLINE_TextStyle * strut_style;
  /**
   * The inline boxes of the text, or NULL. The paragraph itself is the root that a box with no parent stands in:
   * its strut is @p strut_style. Copied during creation; the faces and variations of a box's style outlive the
   * paragraph as a span's do.
   */
  const GLAYINLINE_InlineBox * boxes;
  size_t box_count; ///< How many.
  /**
   * CSS Overflow 4's block overflow ellipsis as content: 1 + the index in @p boxes of the box that holds the mark's
   * text, or 0 for none. The caller lays the paragraph out without the mark (as `text-wrap-style: stable`), finds
   * where the mark goes on the line it clamps at with ::glayinline_layout_block_ellipsis_cut(), inserts the mark's text
   * there as this box (isolated for bidi, in the direction of the bidi paragraph whatever the box's style says, in the root's style, its line height 0), and lays out again. Then the lines
   * before end where they did, the line that starts at @p block_ellipsis_line_start ends after the box and the spaces
   * after it that hang (those the cut put after the mark, which hanging removes) (a break that is not a forced one: the line is still justified, and is not the last for `text-align-last`), and
   * the text after the box (what the mark displaced, then the rest) is wrapped on the lines after it and reported, as
   * `continue: collapse` needs. Lines are broken as `stable`; with `balance` the kept lines are rebalanced after the
   * mark goes in, as css-overflow-4 says. With the box at the line's start (not one
   * character fits beside the mark), the line holds the mark and the strut alone.
   */
  size_t block_ellipsis_box;
  /** With @p block_ellipsis_box: the first byte of the line the mark is on, as the layout without the mark gave it. */
  size_t block_ellipsis_line_start;
  /**
   * A line clamp with no mark (CSS Overflow 4 `block-ellipsis: no-ellipsis`): the byte the clamp cuts at, the end of
   * the last line kept as the layout without it gave it, or 0 for none. Lines are broken as `stable`, the lines before
   * end by it and one ends at it, and with `text-wrap-style: balance` the lines kept are rebalanced as a set, as
   * css-overflow-4 says; the text after it is wrapped on the lines after and reported, as `continue: collapse` needs.
   * Not with @p block_ellipsis_box, whose line is the clamp's.
   */
  size_t clamp_end;
  /**
   * Indent the first line from its start edge (CSS `text-indent`: the right edge in a right-to-left
   * paragraph); negative outdents. With hanging_indent, indent every later line instead. One too long is clamped
   * (::glayinline_paragraph_clamped()).
   */
  double text_indent;
  bool hanging_indent;
  /**
   * CSS `text-indent: each-line`: the indent applies to the first line and to every line that follows a forced
   * break (a newline), not only the first. With @p hanging_indent, it is the other lines that are indented.
   */
  bool indent_each_line;
  /** CSS `hanging-punctuation`: a ::GLAYINLINE_HangingPunctuation bit set; anything else is ::GLAYINLINE_ERR_INVALID. */
  unsigned hanging_punctuation;
  /**
   * Count tab stops from the start edge of the container instead of from each line's start, as CSS Text 3 has them (they are
   * multiples of the tab size "from the starting content edge" of the block container): a float beside the line, or its indent, moves the text and not
   * the stops. The start edge is 0 in a left-to-right line, and the far end of the measure in a right-to-left one
   * (::GLAYINLINE_FlowOptions::container_width in a flow of boxes).
   */
  bool tabs_from_container;
  const GLAYINLINE_Annotation * annotations; ///< Optional nested ruby and emphasis descriptors.
  size_t annotation_count;
  GLAYINLINE_AlignLast align_last; ///< CSS `text-align-last`; zero preserves the default `auto` behavior.
  GLAYINLINE_TextGroupAlign text_group_align; ///< CSS `text-group-align`; zero is `none`.
  /** With @p text_group_align: the shortest remaining space of the lines grouped, nonnegative, in the caller's unit. */
  double text_group_space;
  GLAYINLINE_OverflowWrap overflow_wrap; ///< CSS `overflow-wrap`; zero preserves `normal`.
  GLAYINLINE_WordBreak word_break; ///< CSS `word-break`; zero preserves `normal`.
  GLAYINLINE_WhiteSpaceCollapse white_space_collapse; ///< CSS `white-space-collapse`; zero is `preserve`.
  bool no_wrap; ///< CSS `text-wrap-mode: nowrap`: no soft wrapping. Forced breaks still end lines.
  /**
   * CSS `white-space-trim` on the block container: ::GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_START and
   * ::GLAYINLINE_WHITE_SPACE_TRIM_DISCARD_INNER_END, or zero. `discard-before` and `discard-after` act on the text
   * around the block, which is not in its paragraph: they are refused here.
   */
  unsigned white_space_trim;
  /** CSS `word-space-transform` on the block container, for a phrase boundary between spans no box holds both of. */
  unsigned word_space_transform;
  GLAYINLINE_TextWrapStyle text_wrap_style; ///< CSS `text-wrap-style`; zero selects `auto`.
  GLAYINLINE_TextAutospace text_autospace; ///< CSS `text-autospace`; zero selects spec `normal`.
  GLAYINLINE_TextSpacingTrim text_spacing_trim; ///< CSS `text-spacing-trim`; zero selects `normal`.
  /**
   * CSS `text-autospace: replace`: a U+0020 between an ideograph and a letter or number that
   * `text_autospace` spaces is replaced by the autospace gap, not kept beside it. False is `insert`, the
   * default, which adds the gap only where there is no space of any kind.
   */
  bool text_autospace_replace;
  /** The three positions, read only when `text_spacing_trim` is ::GLAYINLINE_TEXT_SPACING_TRIM_POSITIONS. */
  GLAYINLINE_TrimStart text_spacing_trim_start;
  GLAYINLINE_TrimAdjacent text_spacing_trim_adjacent;
  GLAYINLINE_TrimEnd text_spacing_trim_end;
  /**
   * CSS `text-autospace-size`: the gap `text-autospace` inserts, as a multiple of 1ic. Read only when
   * `text_autospace_size_set`; otherwise the initial value 0.125.
   */
  double text_autospace_size;
  bool text_autospace_size_set;
  /**
   * How many CSS pixels one of the caller's units is; 0 means 1, the caller's unit being the CSS pixel.
   * Three things read it, each defined in CSS pixels whatever the unit: half-leading, rounded down to
   * whole pixels as Chromium does (::GLAYINLINE_LINE_HEIGHT_MULTIPLE and ::GLAYINLINE_LINE_HEIGHT_LENGTH);
   * the skip-ink clearance of a decoration, at least one pixel; and the Japanese phrase model
   * (::GLAYINLINE_WORD_BREAK_AUTO_PHRASE), trained on line widths in CSS pixels. A caller laying out in SVG
   * user units under a transform, or in fractions of a pixel, says how many pixels its unit is. Finite and
   * more than zero when given.
   */
  double css_px_per_unit;
  /**
   * How many device pixels one CSS pixel is on the display the paragraph will be drawn on; 0 means 1. A browser rounds
   * the half-leading that centers a font in its line to whole device pixels, not whole CSS pixels, so at a ratio of 2
   * a 13px font in a 30px line has 8.5px of it above the text, not 8: the baseline falls on a different device row.
   * With this set the half-leading is rounded down to a whole number of device pixels (one CSS pixel at 0
   * and 1). The line's own height, its other metrics and everything else stay in CSS pixels. Finite and more than
   * zero when given.
   */
  double device_pixel_ratio;
  /**
   * Set ruby annotations as browsers do: an annotation's `line-height` does not apply (css-ruby-1, "Styling Ruby
   * Boxes"), and its line, and the base it stands over, are each the face's content area held to the em box. Where the
   * face's ascent and descent add up to more than the font size, what is over is taken half from each, so an annotation
   * of the same face and size stands one em from its base's baseline, over or under; where they add up to less, nothing is
   * added. Without it the two reach the face's whole content area, which for a face whose ascent and
   * descent exceed the em box (Lato's are 1.2 em) puts the annotation about a sixth of an em further out, and the
   * annotation's own `line_height` is used. Emphasis marks are set the same way (CSS Text Decoration 4 sets them as if
   * they were ruby). Off by default.
   */
  bool ruby_em_leading;
  /**
   * The block container's own CSS `unicode-bidi` (CSS Writing Modes 4, 2.2), with @p direction as its `direction`.
   * On a block only two values do anything, and they apply to each of its bidi paragraphs (the text between
   * paragraph separators: a preserved newline, a forced break):
   *
   * - ::GLAYINLINE_UNICODE_BIDI_OVERRIDE and ::GLAYINLINE_UNICODE_BIDI_ISOLATE_OVERRIDE override the order of every
   *   character in it, as an LRO or RLO at its start would.
   * - ::GLAYINLINE_UNICODE_BIDI_PLAINTEXT gives it the direction of its own first strong character (UAX #9 P2 and
   *   P3, without HL1), and a line takes that paragraph's direction for its alignment, `text-indent` and hanging
   *   punctuation (CSS Text 3, 7.3); one in a paragraph with no strong character takes the line before's, or
   *   @p direction's for the first line. ::GLAYINLINE_Line::rtl says which.
   *
   * `normal`, `embed` and `isolate` change nothing. The block's `direction` stays @p direction everywhere else
   * (the side multiple columns start from, and a box's `direction` of ::GFNT_BIDI_AUTO).
   */
  GLAYINLINE_UnicodeBidi unicode_bidi;
  /**
   * CSS `hyphenate-limit-zone` (css-text-4 6.4): how much room, in the caller's unit, a line may leave unfilled
   * (before justification) and still not be ended at a hyphenation point to pull part of the next word back up. A
   * line may end at a hyphenation point only where its last break that is not one would leave more room unfilled
   * than the zone, under every `text-wrap-style`: a greedy line ends at that break instead, and `balance` and `pretty`
   * choose among the lines the zone allows. The zone is this length plus @p hyphenate_limit_zone_fraction of the line's
   * width (a percentage as a fraction, so `calc()` of both can be given). 0 and 0, the initial value, hyphenate wherever
   * a line is fullest. Finite and not negative.
   */
  double hyphenate_limit_zone;
  double hyphenate_limit_zone_fraction; ///< See ::GLAYINLINE_ParagraphOptions::hyphenate_limit_zone; less than 32767.
  /**
   * For a zone that no length plus a fraction gives, such as `min(8px, 10%)`: when not NULL, the zone of a line of
   * width @p width, both in the caller's unit, in place of @p hyphenate_limit_zone and its fraction. A result that is
   * not finite or not positive is 0. Called while lines are broken, so it and @p hyphenate_limit_zone_ctx must last as
   * long as the paragraph.
   */
  double (*hyphenate_limit_zone_of)(void * ctx, double width);
  void * hyphenate_limit_zone_ctx; ///< Passed to @p hyphenate_limit_zone_of.
  /**
   * CSS `hyphenate-limit-lines`: with @p hyphenate_limit_lines_given, the most successive lines that may end at a
   * hyphenation point (0: none may); without it, `no-limit`, the initial value. A line that ends at a soft hyphen counts
   * as one that ends at a point the hyphenator names; a line ending after a visible hyphen (U+002D, U+2010) does not.
   * A line that cannot end anywhere else overflows rather than end at a point the limit forbids. `balance` and `pretty`
   * choose the most even lines among those that keep the limit (and `hyphenate_limit_last`).
   */
  size_t hyphenate_limit_lines;
  bool hyphenate_limit_lines_given; ///< See ::GLAYINLINE_ParagraphOptions::hyphenate_limit_lines.
  /** CSS `hyphenate-limit-last`; see ::GLAYINLINE_HyphenateLimitLast. */
  GLAYINLINE_HyphenateLimitLast hyphenate_limit_last;
  /**
   * A paragraph whose unit this one is laid out in, or NULL (the default) for one of its own. Lengths are kept as whole
   * numbers of a unit chosen for the paragraph's fonts, so the same text can be a small part of a pixel longer in one
   * paragraph than in another. Text of its own that stands on a line of that paragraph (a `text-overflow` mark) takes that
   * paragraph's, and its glyphs are then as far apart as they would be there. Not used where a size in this paragraph is
   * too large for it. Read during creation only.
   */
  const struct GLAYINLINE_Paragraph * unit_of;
  /**
   * How much longer than its room a line may be and still fit, that much itself not included. 0 (the default): not at all. It is for a
   * caller that keeps its widths as whole steps of a unit: a room as wide as some text comes to it up to a step too narrow, and
   * with that step here the text still fits it. Whatever a line is held to its room by goes by it; nothing is moved or aligned
   * by it. Finite, not negative.
   */
  double fit_tolerance;
  /**
   * The paragraph's first line is not the first formatted line of its element, as that of an anonymous block box after a block
   * is not: `text_indent` treats it as a later line (CSS Text 3, 8.1). With @p indent_each_line it still counts as a
   * first one, since that indents the first line of each block container. False, the default: it is the element's first.
   */
  bool first_line_is_later;
  /**
   * The paragraph's last line is not the last formatted line of its element, as first_line_is_later says of its first: more
   * of the element's lines follow, in a later paragraph. `hanging-punctuation: last` then hangs nothing in it, and with
   * first_line_is_later `first` hangs nothing (CSS Text 3, 8.2). The block ellipsis's line is the last one shown whatever
   * follows, and `force-end` and `allow-end` are every line's. False, the default: it is the element's last.
   */
  bool last_line_is_earlier;
  /**
   * A forced break adds to its line's height, by its own style and through the struts of the boxes it is in, only where the inline box
   * it is directly in holds nothing else on the line that does. Off by default, where a break is measured as any character. Both
   * browsers measure `<br>` so under the Quirks Mode Standard's line height calculation quirk (section 3.3).
   */
  bool lone_break_height;
} GLAYINLINE_ParagraphOptions;

/** @brief The one inline band available to a line at a given block position. */
typedef struct GLAYINLINE_Band {
  double start;    ///< Start along the line (x in horizontal text, y in vertical text; may be negative).
  double width;    ///< Available length along the line; zero means no room at this position.
  double next_top; ///< Next block position with room, or <= top when there is none.
} GLAYINLINE_Band;

/**
 * @brief Repeat-safe callback that returns the intersection band over a line's block-axis interval.
 *
 * Layout may query the same or hypothetical positions and heights more than once, in any order,
 * while selecting line breaks. The callback must return the same result and band for the same
 * arguments and must not base its output on invocation count or order. The context and any data it
 * reads must remain valid and unchanged for the duration of layout.
 */
typedef GLAYINLINE_Result (*GLAYINLINE_LineBandFn)(void * ctx, double top,
    double height, GLAYINLINE_Band * out);

/** @brief Per-line constraint callback and context. */
typedef struct GLAYINLINE_LineConstraint {
  void * ctx;
  GLAYINLINE_LineBandFn band;
} GLAYINLINE_LineConstraint;

/** @brief A point in paragraph coordinates, in the caller's unit, y down. */
typedef struct GLAYINLINE_FlowPoint {
  double x;
  double y;
} GLAYINLINE_FlowPoint;

/** @brief The geometry used by the built-in exclusion constraint. */
typedef enum GLAYINLINE_ExclusionShape {
  GLAYINLINE_EXCLUSION_RECTANGLE = 0,
  GLAYINLINE_EXCLUSION_CIRCLE,
  GLAYINLINE_EXCLUSION_POLYGON
} GLAYINLINE_ExclusionShape;

/** @brief Which side of an exclusion remains available to text. */
typedef enum GLAYINLINE_ExclusionSide {
  GLAYINLINE_EXCLUSION_TEXT_RIGHT = 0, ///< Exclusion occupies the left side of the band.
  GLAYINLINE_EXCLUSION_TEXT_LEFT       ///< Exclusion occupies the right side of the band.
} GLAYINLINE_ExclusionSide;

/** @brief One caller-owned exclusion; polygon points remain caller-owned. */
typedef struct GLAYINLINE_Exclusion {
  GLAYINLINE_ExclusionShape shape;
  GLAYINLINE_ExclusionSide side;
  double margin; ///< Nonnegative expansion around the shape.
  union {
    GLAYINLINE_Rect rectangle;
    struct { GLAYINLINE_FlowPoint center; double radius; } circle;
    struct { const GLAYINLINE_FlowPoint * points; size_t count; } polygon;
  } geometry;
} GLAYINLINE_Exclusion;

/**
 * @brief A caller-owned collection and containing inline interval for horizontal writing.
 *
 * The built-in exclusion callback interprets top/height as y coordinates and start/width as x
 * coordinates. Vertical writing modes should use a custom ::GLAYINLINE_LineBandFn that maps their
 * physical exclusion geometry to the paragraph's inline and block axes.
 */
typedef struct GLAYINLINE_Exclusions {
  const GLAYINLINE_Exclusion * items;
  size_t count;
  double start;
  double width;
} GLAYINLINE_Exclusions;

/** @brief A shaped, itemised paragraph. Opaque; free with ::glayinline_paragraph_free(). */
typedef struct GLAYINLINE_Paragraph GLAYINLINE_Paragraph;

/**
 * @brief One glyph, placed.
 *
 * @p x and @p y are where to draw the glyph's origin (turned about it, for a turned run); the
 * pen is at (@p pen_x, @p pen_y) and moves @p advance after it along the line (the difference is
 * the shaper's offset and, in vertical text, the centring on the line's axis).
 */
typedef struct GLAYINLINE_PlacedGlyph {
  /**
   * The glyph ID in the run's face, or ::GFNT_GLYPH_NONE for one that draws nothing. A preserved tab, a forced line break and a
   * character that white space processing removed draw nothing: they have the face's space, or that where it has none or
   * its space has an outline.
   */
  uint32_t glyph;
  uint32_t cluster;      ///< The byte offset in the text of the first character it stands for.
  double pen_x;    ///< The pen position before the glyph: along a horizontal line, else on its axis.
  double pen_y;    ///< The pen position's y: its run's alphabetic baseline on a horizontal line, the place along a vertical one.
  double x;        ///< The glyph origin's x.
  double y;        ///< The glyph origin's y; on its run's alphabetic baseline when the font has no offset.
  double advance;  ///< How far the pen moves along the line (right, or down); negative for a kern, or spacing past it.
  /**
   * ::GFNT_SYNTHETIC_SMALL_CAP and ::GFNT_SYNTHETIC_POSITION, or 0: a synthetic form, drawn at its run's
   * ::GLAYINLINE_LineRun::small_caps_scale or ::GLAYINLINE_LineRun::position_scale (both, when both are
   * set) of the size. Its advance and offset are already scaled, and its ink box is.
   */
  uint8_t synthetic;
  /**
   * The glyph's own advance: the shaper's, at its face's size (kerning and a synthetic glyph's scale
   * included), or for a tab the distance to its stop, and 0 for a space collapsed at a line's end. It
   * leaves out what the layout adds around it: @p advance is @p space_before + this + @p space_after.
   */
  double natural_advance;
  double space_before; ///< The room justification, ruby or, in right-to-left text, `text-autospace` puts before the glyph (its pen is before that room).
  /**
   * What the layout adds after the glyph: letter- and word-spacing, `text-autospace`, a
   * `text-spacing-trim` reduction or a ruby overhang's (both negative), and justification's room.
   */
  double space_after;
} GLAYINLINE_PlacedGlyph;

/** @brief Glyphs of one face, one style and one direction, side by side on a line. */
typedef struct GLAYINLINE_LineRun {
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
   * space is removed, as collapsible spaces are; U+3000 is not) and left out of the line's extent. A caller that
   * anchors text at its end adds their advances back.
   *
   * Before a forced break, or at the end of the text, preserved spaces that wrap (`pre-wrap`) hang only as far as they do
   * not fit (CSS Text 3 8.1): where they all fit they do not hang and this is false, and where they do not it is true
   * and the line's extent is its whole room.
   */
  bool hanging;
  uint8_t level;                ///< The bidirectional level; odd reads right to left.
  GLAYINLINE_Orientation orientation; ///< How its glyphs sit; horizontal in a horizontal paragraph.
  size_t start;                 ///< The first byte of the text it stands for.
  size_t end;                   ///< One past the last.
  const GLAYINLINE_PlacedGlyph * glyphs; ///< In visual order along the line (see ::GLAYINLINE_Line::runs).
  size_t glyph_count;           ///< How many.
  /**
   * Where the run's advance begins along the line, in the paragraph: its left edge, or in
   * vertical text its top edge (the edge with the smaller coordinate, whichever way the line
   * reads).
   */
  double pos;
  double advance;         ///< The run's length along the line: its width, or its height.
  /**
   * The room an inline box takes just before this run (toward the line's start side, in visual order) and just
   * after it: the edges of the ::GLAYINLINE_InlineBox boxes whose first or last
   * character on this line the run holds (a right-to-left run has its start edge on the right, so after it). It lies outside
   * `pos` and `advance`, so the run's own extent is still the glyphs'; a decoration covers the text and not
   * the edges. The line's `extent` counts them. Both 0 for a run that has none.
   */
  double edge_before;
  double edge_after;
  /**
   * Caller identity for an inline object; NULL for text. Object pixels are not ink. An object is at its glyph's
   * ::GLAYINLINE_PlacedGlyph::x (and @c y), not at the run's `pos`: justification and ruby can put room before it,
   * which the run's advance holds.
   */
  void * object;
  double small_caps_scale; ///< The scale of the run's synthetic small capitals, or 0 when it has none.
  double position_scale;   ///< The scale of its synthetic sub- and superscripts, or 0 when it has none.
  /** The location its face was shaped at (the style's, borrowed), or NULL for the face's default. */
  const GFNT_Variation * variation;
  double size; ///< The size its face is set at: the span's, or the one `size_adjust` gives this face.
  /**
   * Its face's ascent and descent at @p size and @p variation, by its span's `line_metrics` policy, both
   * positive (an inline object's own, for an object's run): the box a decoration or a cell of this run
   * stands in, apart from the line's.
   */
  double ascent;
  double descent; ///< See @p ascent.
  /**
   * True for a `text-combine-upright` composition: one unit, one em long, its glyphs laid side by side across
   * the column, every glyph at the same place along the line: the advance of all but the last is 0, and the
   * last carries the em.
   */
  bool combined;
  /** For a composition: the scale to draw each glyph's outline at across the column, about its origin, or 0 when they fit as they are. */
  double combine_scale;
  /**
   * For a leader (::GLAYINLINE_InlineObject::leader): how many whole copies of its string to draw, and the position
   * along the line (as ::GLAYINLINE_LineRun::pos) where the first starts; copy k starts `advance of the object * k`
   * past it. The copies stand on a grid from the line's end edge (the left one of a right-to-left line, the top one of a `sideways-lr` line), so leaders on
   * several lines line up; where no grid copy lies wholly in the leader, one is placed at its end. 0 otherwise.
   */
  size_t leader_count;
  double leader_pos;
} GLAYINLINE_LineRun;

/** @brief One positioned annotation on a line, with ordinary runs for painting. */
/**
 * @brief One of the sibling annotations a merged one was made from (`ruby-merge`), on one line.
 *
 * A merged annotation is one text and one track over all of their bases; its parts say whose text is where in it.
 */
typedef struct GLAYINLINE_AnnotationPart {
  size_t annotation_index;  ///< The sibling's index in the descriptor list, as ::GLAYINLINE_LineAnnotation's.
  size_t base_start;        ///< Its base's byte range, as much of it as is on this line.
  size_t base_end;
  /**
   * The box its text takes in the track: along it, from the start of its first glyph to the end of its last (empty,
   * at the track's start, where none of its text is on this line); across, the track's whole thickness.
   */
  GLAYINLINE_Rect box;
  /**
   * Its own inline boxes' pieces on this line: ::GLAYINLINE_LineAnnotation::boxes [box_first, box_first + box_count),
   * whose ::GLAYINLINE_BoxPiece::box is an index into this sibling's own GLAYINLINE_Annotation::boxes.
   */
  size_t box_first;
  size_t box_count;
} GLAYINLINE_AnnotationPart;

typedef struct GLAYINLINE_LineAnnotation {
  size_t base_start; ///< Base byte range; for children, offsets are in the parent annotation text.
  size_t base_end;
  GLAYINLINE_Rect box; ///< Physical bounds of the ruby text or emphasis mark.
  const GLAYINLINE_LineRun * runs;
  size_t run_count;
  GLAYINLINE_AnnotationKind kind;
  GLAYINLINE_AnnotationPosition position;
  /**
   * Its index in the descriptor list for this paragraph (or in its parent's children): the caller's, whatever was
   * left out (hidden) or merged before it. A merged annotation has its first sibling's, and its ::parts.
   */
  size_t annotation_index;
  /** Its text is set in a column: any annotation of vertical text, and an inter-character one in horizontal text. */
  bool vertical;
  const struct GLAYINLINE_LineAnnotation * children; ///< Nested annotation tracks, in descriptor order.
  size_t child_count;
  /** For a merged annotation, the siblings it was made from whose bases are on this line, in order; else none. */
  const GLAYINLINE_AnnotationPart * parts;
  size_t part_count;
  /**
   * The pieces of the annotation's own inline boxes (GLAYINLINE_Annotation::boxes) on this line, as a line's, with
   * ::GLAYINLINE_BoxPiece::box an index into those boxes. A merged annotation's are its parts' in their order, each
   * part's an index into its own sibling's boxes (GLAYINLINE_AnnotationPart::box_first).
   */
  const struct GLAYINLINE_BoxPiece * boxes;
  size_t box_count;
  /**
   * Under `ruby-align: space-around`, the room its column has along the line before the text and after it, toward the
   * smaller coordinate and the greater: the half share of the text's own spread at each end (CSS Ruby 1, 4.3), outside `box`
   * and the runs. A decoration of the text covers it. Both 0 under any other alignment, where what is left of the column is no part of
   * the text, and where the text fills it.
   */
  double room_before;
  double room_after; ///< See @p room_before.
} GLAYINLINE_LineAnnotation;

/**
 * @brief One piece of an inline box on a line, for painting its background and border.
 *
 * A box has a piece on each line that holds some of its content, or the box itself where it has none, and more than
 * one on a line where bidirectional reordering puts other content between two parts of it.
 */
typedef struct GLAYINLINE_BoxPiece {
  size_t box;       ///< Its index in ::GLAYINLINE_ParagraphOptions::boxes.
  double pos;       ///< Where it begins along the line, as ::GLAYINLINE_LineRun::pos: outside the edges drawn here.
  double size;      ///< Its length along the line, those edges and everything inside it included.
  bool start_edge;  ///< Whether the box's `edge_start` is in this piece.
  bool end_edge;    ///< Whether its `edge_end` is.
  double baseline;  ///< The box's baseline, as ::GLAYINLINE_Line::baseline.
  double ascent;    ///< Its content area above that (its own dominant baseline), from its first face at its size; in a column, toward the line's ascent.
  double descent;   ///< Below it, positive; in a column, toward the line's descent.
  /**
   * How much of it, at `pos` and at its other end, is a punctuation mark of its own that hangs past the line's edge
   * (::GLAYINLINE_ParagraphOptions::hanging_punctuation), and so counts nowhere else in the line: 0 where none does.
   */
  double hung_low;
  double hung_high; ///< @copydoc hung_low
} GLAYINLINE_BoxPiece;

/**
 * @brief One line of a laid-out paragraph: a row, or in vertical text a column.
 *
 * Positions are physical. "Along the line" is x for a row and y for a column; the line box is
 * the rectangle of the line's whole thickness, which is as long as the paragraph is.
 */
typedef struct GLAYINLINE_Line {
  size_t start;           ///< The first byte of the text on it.
  size_t end;             ///< One past the last, including a newline that ended it.
  /**
   * In visual order from the side the line begins on: left to right in a row, top to bottom in a
   * column (bottom to top for ::GLAYINLINE_WRITING_SIDEWAYS_LR, whose lines read upward).
   */
  const GLAYINLINE_LineRun * runs;
  size_t run_count;       ///< How many.
  /**
   * Where the line's text begins along the line (its left edge, or its top edge), after
   * alignment.
   */
  double offset;
  /**
   * The text's length along the line, not counting spaces that hang off the end (::GLAYINLINE_LineRun::hanging); 0, not less, when
   * negative spacing has taken the pen back past the line's start.
   */
  double extent;
  GLAYINLINE_Rect box;          ///< The line box.
  /**
   * The baseline: the y of a row's, the x of a column's, of the paragraph's dominant baseline
   * (::GLAYINLINE_Layout::dominant_baseline), as the root inline box's face has it. With `auto` that is a row's
   * alphabetic baseline; a column's central axis, on which its upright glyphs are centred; and the alphabetic baseline
   * of a column of the sideways modes or ::GLAYINLINE_ORIENT_SIDEWAYS.
   */
  double baseline;
  /**
   * Above the baseline, the greatest of its runs' faces; in a column, from the central axis to the
   * column's right edge (::GLAYINLINE_Line::descent is to its left), half the thickness unless a box
   * moved off the axis or a mark grew one side.
   */
  double ascent;
  double descent;   ///< Below it, positive.
  bool truncated;         ///< True when text was cut from its end and a mark may follow.
  bool justified;         ///< True when its spaces were widened to fill the room.
  size_t box_index;       ///< In a flow: the line box it is in. Lines in one box share a block position and thickness; 0 outside a flow.
  size_t segment;         ///< In a flow: its segment's index in the box, in the order the segments lie along the line.
  bool last;              ///< The paragraph's last line, or one that ends at a forced break: what `text-align-last` applies to.
  /**
   * The room left on the line before alignment, justification and group alignment: its room less its content's
   * length (without what hangs). What ::GLAYINLINE_ParagraphOptions::text_group_space is the least of; negative where
   * the content overflows. For an unbounded width, against the widest line.
   */
  double remaining;
  /**
   * Its inline base direction is right to left: what its `start` and `end` alignment, `text-indent` and hanging
   * punctuation are measured from (CSS Text 3, 7.3). The paragraph's direction, except under a block's
   * ::GLAYINLINE_UNICODE_BIDI_PLAINTEXT (::GLAYINLINE_ParagraphOptions::unicode_bidi).
   */
  bool rtl;
  GLAYINLINE_Rect ink;          ///< The box of the glyphs' outlines; all zero for a line with no ink.
  const GLAYINLINE_LineAnnotation * annotations; ///< Ruby and emphasis tracks, in source order.
  size_t annotation_count;
  /** The pieces of inline boxes on the line, by where they begin along it, a box before those inside it. */
  const GLAYINLINE_BoxPiece * boxes;
  size_t box_count;
  /**
   * How much of the line box ruby and emphasis marks made: what they need over the line's content past the ascent it
   * has without them, 0 where they stand in room the line has. On the side ::GLAYINLINE_Line::ascent is measured to.
   * What is placed by the line without its marks (an initial letter) is placed from here.
   */
  double annotation_over;
  double annotation_under; ///< The same on the side of ::GLAYINLINE_Line::descent.
} GLAYINLINE_Line;

/** @brief A paragraph laid out at one width. Free with ::glayinline_layout_free(). */
typedef struct GLAYINLINE_Layout {
  GLAYINLINE_Line * lines;     ///< The lines in reading order: top to bottom, or by writing mode.
  size_t line_count;     ///< How many; at least one.
  GLAYINLINE_WritingMode writing_mode; ///< What the paragraph was made with.
  /**
   * What the paragraph was made with. With the writing mode it says which baseline a column is aligned by: the
   * alphabetic one in the sideways modes and under ::GLAYINLINE_ORIENT_SIDEWAYS, else the central one.
   */
  GLAYINLINE_TextOrientation text_orientation;
  /**
   * The paragraph's ::GLAYINLINE_ParagraphOptions::dominant_baseline, `auto` resolved: the baseline each line's
   * ::GLAYINLINE_Line::baseline is.
   */
  GLAYINLINE_DominantBaseline dominant_baseline;
  /**
   * How far that baseline is above the origin of the glyphs of the root inline box's face (negative below it): the
   * origin, which its ascent and descent and a decoration's offset are measured from, is this far from each line's baseline
   * toward its glyphs' feet (down in a row). It is the alphabetic baseline of all but a face whose `BASE` table moves that one
   * (`romn`), and there this is not 0 under an alphabetic dominant baseline.
   */
  double dominant_baseline_height;
  /**
   * The typographic box. For a row layout the width is the room laid out to (or the widest line
   * when unbounded) and the height the lines stacked. For a column layout the height is the room
   * (or the longest line) and the width the columns side by side.
   */
  double width;
  double height;
  bool truncated;        ///< True when text was dropped by the line limit or the width.
  /**
   * Where the text goes on after the last line, as a byte offset: the text's length when all of it was laid out.
   * In ::glayinline_paragraph_layout_boxes() with ::GLAYINLINE_FLOW_STOP, the rest did not fit.
   */
  size_t next_byte;
  /**
   * The search for room ran out of its budget before the text was placed. It is not the same as `next_byte` being short of
   * the text (the shape's end: the rest does not fit); a caller that would otherwise draw less than its author wrote
   * must treat it as a limit failure.
   */
  bool stopped_by_budget;
  /**
   * The lines are together higher than the paragraph's grid holds (2^31 steps, ::glayinline_paragraph_resolution()): those
   * past its end are put at it, on one another. Or the measure, or a place or a width a flow's boxes gave, is past the grid's
   * range (2^30 steps), and was taken as its end. ::glayinline_paragraph_clamped() says it of the paragraph's own lengths.
   */
  bool clamped;
  /**
   * The ink box: the union of the lines' ink, from the glyphs' outline bounds at
   * their placed positions. It differs from the typographic box (width by
   * height) for nearly every text. All zero when nothing has ink.
   */
  GLAYINLINE_Rect ink;
  const GLAYINLINE_Allocator * allocator; ///< What the arrays came from.
  void * storage_;       ///< Internal: what the queries read besides the lines, which hold the only copy of the glyphs.
  const void * paragraph_; ///< Internal identity used by paragraph-bound geometry helpers.
} GLAYINLINE_Layout;

/** @brief Which CSS text-decoration line to return as geometry. */
typedef enum GLAYINLINE_DecorationLine {
  GLAYINLINE_DECORATION_UNDERLINE = 0,
  GLAYINLINE_DECORATION_OVERLINE,
  GLAYINLINE_DECORATION_LINE_THROUGH
} GLAYINLINE_DecorationLine;

/** @brief Glyph-ink interruption policy for underline and overline geometry. */
typedef enum GLAYINLINE_DecorationSkipInk {
  GLAYINLINE_DECORATION_SKIP_INK_NONE = 0,
  GLAYINLINE_DECORATION_SKIP_INK_AUTO,
  GLAYINLINE_DECORATION_SKIP_INK_ALL
} GLAYINLINE_DecorationSkipInk;

/** @brief One continuous visible piece of a text-decoration line. */
typedef struct GLAYINLINE_DecorationSegment {
  size_t line; ///< Index in the source layout.
  GLAYINLINE_Rect box; ///< Physical rectangle.
} GLAYINLINE_DecorationSegment;

/** @brief Result of ::glayinline_paragraph_decoration_layout(). */
typedef struct GLAYINLINE_DecorationLayout {
  const GLAYINLINE_DecorationSegment * segments;
  size_t segment_count;
  const GLAYINLINE_Allocator * allocator;
  const void * storage_;
} GLAYINLINE_DecorationLayout;

/** @brief How a fixed set of columns is filled. */
typedef enum GLAYINLINE_ColumnFill {
  GLAYINLINE_COLUMN_FILL_BALANCE = 0, ///< Balance all columns as evenly as possible; CSS initial value.
  GLAYINLINE_COLUMN_FILL_AUTO         ///< Fill each column sequentially to its block extent.
} GLAYINLINE_ColumnFill;

/** @brief Policy for a line taller than an otherwise empty column. */
typedef enum GLAYINLINE_ColumnOverflow {
  GLAYINLINE_COLUMN_OVERFLOW_PROGRESS = 0, ///< Place the line and overflow so content always advances.
  GLAYINLINE_COLUMN_OVERFLOW_ERROR         ///< Return ::GLAYINLINE_ERR_LIMIT instead of overflowing the line.
} GLAYINLINE_ColumnOverflow;

/** @brief Constraints for laying a paragraph into a fixed set of equal columns. */
typedef struct GLAYINLINE_ColumnOptions {
  double inline_size; ///< Width in horizontal writing; height in vertical writing.
  double inline_gap; ///< Gap between columns, zero when omitted.
  double block_extent; ///< Height in horizontal writing; width in vertical writing.
  size_t count; ///< Number of columns.
  GLAYINLINE_ColumnFill fill; ///< Zero selects balanced filling, the CSS initial value.
  GLAYINLINE_ColumnOverflow overflow; ///< Zero guarantees progress through over-tall lines.
  uint32_t orphans; ///< Minimum lines before a break; zero selects the CSS initial value, 2.
  uint32_t widows; ///< Minimum lines after a break; zero selects the CSS initial value, 2.
} GLAYINLINE_ColumnOptions;

/** @brief A paragraph placed into columns. Free with ::glayinline_column_layout_free(). */
typedef struct GLAYINLINE_ColumnLayout {
  GLAYINLINE_Layout layout; ///< All placed lines in reading order, in physical column positions.
  size_t column_count;
  /** `column_count + 1` indexes into layout.lines; horizontal RTL starts at the rightmost column. */
  const size_t * column_line_starts;
  size_t next_byte; ///< Resume offset, or the paragraph length when complete.
  bool complete; ///< True when all paragraph text fits in the requested columns.
  void * storage_; ///< Internal: column_line_starts allocation.
} GLAYINLINE_ColumnLayout;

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
 *   the text or end inside a character, a style with no face, or a length (a size among them)
 *   that is NaN, infinite, or negative where it may not be; the errors of
 *   ::gfnt_faces_shape() and of reading a face's metrics (::GLAYINLINE_ERR_CORRUPT, or
 *   ::GLAYINLINE_ERR_UNSUPPORTED for a `line_metrics` policy whose table the face lacks), with font's
 *   diagnostic in GLAYINLINE_Error::font; ::GLAYINLINE_ERR_LIMIT for a text longer than the bidirectional
 *   algorithm takes, for more than 2^31 - 1 bytes, glyphs or inline boxes (before or after `text-transform`), or a multiple or share of 32767 and more (a length is shortened instead,
 *   ::glayinline_paragraph_clamped()); ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_create(const char * text, size_t length,
    const GLAYINLINE_TextSpan * spans, size_t span_count,
    const GLAYINLINE_ParagraphOptions * options, const GLAYINLINE_Allocator * allocator,
    GLAYINLINE_Paragraph ** out, GLAYINLINE_Error * error);

/** @brief Release a paragraph. NULL is harmless. */
GLAYINLINE_API void glayinline_paragraph_free(GLAYINLINE_Paragraph * paragraph);

/**
 * @brief The smallest step between two lengths the paragraph tells apart, in the caller's unit.
 *
 * A paragraph is laid out on a grid of its own (documentation/design.md section 3): a length the caller
 * gives is rounded to it on the way in, and every length that comes out is on it, but for the advances of glyphs with their
 * letter and word spacing, the extents and advances of inline objects and the edges of inline boxes, which are exact, and what
 * they are added into. It is at most 1/1024 of
 * the em of the paragraph's smallest span (annotations included) when the paragraph's ems are within a
 * factor of 16 of each other, and otherwise at most 1/8192 of the largest span's em. A length that comes out (a line's
 * width, the max-content width), given back, is the same length.
 *
 * @param paragraph The paragraph, or NULL.
 * @return The step, more than zero; 0 for NULL.
 */
GLAYINLINE_API double glayinline_paragraph_resolution(const GLAYINLINE_Paragraph * paragraph);

/**
 * @brief Whether a length of the paragraph was longer than the paragraph's grid holds, and was made shorter.
 *
 * No length is too long for a paragraph. ::GLAYINLINE_ParagraphOptions::text_indent is held to 2^29 grid steps
 * (::glayinline_paragraph_resolution()) either way, and every other length (an object's, a box's edge, a letter or word
 * spacing, a tab stop, a baseline shift, a line height) to 2^30. Those over 2^20 steps are together held to three quarters of
 * that along a line and seven quarters across it, the earlier ones first, and a spacing to what the text's longest line holds
 * of it. The runs and lines that come out have the lengths used. It is also said of a font size that is nothing beside the
 * paragraph's largest, and is then 0.
 *
 * @param paragraph The paragraph, or NULL.
 * @return True if one was; false for NULL.
 */
GLAYINLINE_API bool glayinline_paragraph_clamped(const GLAYINLINE_Paragraph * paragraph);

/**
 * @brief The paragraph's used first-line indent: ::GLAYINLINE_ParagraphOptions::text_indent as it was given, or as much
 * of it as a paragraph is indented by (::glayinline_paragraph_clamped()).
 *
 * A caller that adds the indent to a line's extent, or takes it from a line's box, does it with this one.
 *
 * @param paragraph The paragraph, or NULL.
 * @return The indent; 0 for NULL.
 */
GLAYINLINE_API double glayinline_paragraph_text_indent(const GLAYINLINE_Paragraph * paragraph);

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
 * @param width The room along the lines (their width; their height in vertical text), or
 *   ::GLAYINLINE_UNBOUNDED.
 * @param out Receives the layout; written only on success.
 * @return ::GLAYINLINE_OK; ::GLAYINLINE_ERR_INVALID for a width that is NaN, negative or -infinity;
 *   ::GLAYINLINE_ERR_OOM. A finite width beyond the paragraph's range is laid out as it is where the lines only move with
 *   it, and else as the range's end (GLAYINLINE_Layout::clamped).
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_layout(const GLAYINLINE_Paragraph * paragraph,
    double width, GLAYINLINE_Layout * out, GLAYINLINE_Error * error);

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
 * @param thickness Positive line thickness.
 * @param skip_ink Glyph interruption policy.
 * @param out Receives owned geometry; it must be zero-initialised or previously freed, then freed
 *   with ::glayinline_decoration_layout_free().
 * @param error Receives a diagnostic on failure, or NULL.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID for mismatched inputs or bad values,
 *   ::GLAYINLINE_ERR_LIMIT for an offset or thickness beyond the paragraph's range, ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_decoration_layout(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t start, size_t end, GLAYINLINE_DecorationLine line,
    double offset, double thickness, GLAYINLINE_DecorationSkipInk skip_ink,
    GLAYINLINE_DecorationLayout * out, GLAYINLINE_Error * error);

/** @brief Free decoration geometry. NULL or a zeroed result is harmless. */
GLAYINLINE_API void glayinline_decoration_layout_free(GLAYINLINE_DecorationLayout * layout);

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
 *   ::GLAYINLINE_ERR_LIMIT for an over-tall placed line under the ERROR policy or a length beyond
 *   the paragraph's range, or ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_layout_columns(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_ColumnOptions * options, GLAYINLINE_ColumnLayout * out, GLAYINLINE_Error * error);

/** @brief Release a column layout; a zeroed one, or one already freed, is harmless. */
GLAYINLINE_API void glayinline_column_layout_free(GLAYINLINE_ColumnLayout * layout);

/**
 * @brief Lay out a paragraph against a callback-provided band for each line.
 *
 * The callback is called first with height 0, then with the measured line height. If the
 * intersection changes, the line is broken and measured again. The callback must meet the
 * repeat-safe contract of ::GLAYINLINE_LineBandFn. The initial forward pass has a total budget of
 * 2 * unit_count + 16 callback queries to stabilize measured line bands. Text-wrap optimization
 * can make additional speculative queries for hypothetical ranges and heights; its candidate
 * search is bounded and falls back to the greedy breaks when that budget is exhausted. When the
 * first unbreakable stretch does not fit, a later next_top moves the line down; without a later
 * position it overflows, matching
 * ::glayinline_paragraph_layout(). A zero-width band with no next_top also overflows one stretch to
 * ensure progress. Errors from the initial forward-pass queries propagate; errors or invalid bands
 * from hypothetical optimization queries make those candidates unavailable. Negative starts are
 * allowed; widths must be nonnegative and finite. The callback is asked and answers in the caller's
 * unit; a band beyond the paragraph's range is ::GLAYINLINE_ERR_LIMIT.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_layout_flow(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_LineConstraint * constraint, GLAYINLINE_Layout * out, GLAYINLINE_Error * error);

/** @brief The most segments a line box may have (::GLAYINLINE_FlowOptions::max_segments). */
#define GLAYINLINE_SEGMENTS_MAX 4096

/**
 * @brief One free stretch of a line box along the line, in the caller's unit: x in horizontal text, y in vertical, downward
 * whichever way the line reads. Text goes on from the segment where its line begins: the last one for right-to-left text,
 * and in ::GLAYINLINE_WRITING_SIDEWAYS_LR, whose lines read upward, for left-to-right text.
 */
typedef struct GLAYINLINE_Segment {
  double start;  ///< Where it begins; may be negative.
  double width;  ///< How long it is; not negative, finite.
} GLAYINLINE_Segment;

/**
 * @brief Callback that says where a line box can lie: the free segments of the block-axis interval [top, top + height).
 *
 * The segments go in @p segments, at most @p capacity of them (::GLAYINLINE_FlowOptions::max_segments), in increasing
 * @p start, not overlapping, each with a width that is finite and not negative. One of no width holds only what takes
 * none, as a forced break alone; where no segment is returned not even that fits. A callback with more than @p capacity
 * returns ::GLAYINLINE_ERR_LIMIT, never a part of them: a box silently shorter than its shape would draw less text than
 * was written. @p count says how many.
 *
 * @p next_top is a hint about this height: the answer is the same for every top in [top, *next_top) at this height,
 * so nothing between is worth asking about. A hint that is not greater than @p top, is not a number, or lies past the
 * caller's block limit or range is no hint at all, and the layout goes on by its own step; it is never an error. A hint
 * that is wrong can only make the layout take longer or place a line somewhere else than the best place, never make it
 * loop without a bound (the callbacks are counted, ::GLAYINLINE_FlowOptions::max_queries) or read or write what it
 * should not. Repeat-safe, as ::GLAYINLINE_LineBandFn is: the same answer for the same arguments, whatever the
 * order or number of calls.
 */
typedef GLAYINLINE_Result (*GLAYINLINE_LineBoxFn)(void * ctx, double top, double height, GLAYINLINE_Segment * segments,
    size_t capacity, size_t * count, double * next_top);

/** @brief What a flow does with text that does not fit. */
typedef enum GLAYINLINE_FlowPolicy {
  /** A box that has no room takes one piece anyway, so that the layout always ends: what ::glayinline_paragraph_layout_flow() does. */
  GLAYINLINE_FLOW_PROGRESS = 0,
  /** Text that does not fit is not laid out: the layout ends where there is no more room and says where the text goes on. */
  GLAYINLINE_FLOW_STOP
} GLAYINLINE_FlowPolicy;

/** @brief Where and how a paragraph flows: see ::glayinline_paragraph_layout_boxes(). */
/** @brief The break a flow's region ends in, as css-break-3 names them (::GLAYINLINE_FlowOptions::fragment). */
typedef enum GLAYINLINE_FragmentBreak {
  GLAYINLINE_FRAGMENT_NONE = 0, ///< None the paragraph knows of.
  GLAYINLINE_FRAGMENT_COLUMN,   ///< A column break.
  GLAYINLINE_FRAGMENT_PAGE,     ///< A page break (which is a column break too).
  GLAYINLINE_FRAGMENT_SPREAD    ///< A spread break (which is a page and a column break too).
} GLAYINLINE_FragmentBreak;

/** @brief A place in the text that takes part in a flow, such as a float's: named as ::glayinline_layout_anchor() names one. */
typedef struct GLAYINLINE_FlowAnchor {
  size_t offset;       ///< A byte offset on a character boundary.
  size_t box;          ///< 1 + the index of the innermost box that holds it, or 0.
  size_t boxes_before; ///< How many of the paragraph's boxes begin before it in the document, those that hold it among them.
} GLAYINLINE_FlowAnchor;

/** @brief What a flow tells its caller of its anchors (::GLAYINLINE_FlowOptions::on_event). */
typedef enum GLAYINLINE_FlowEventKind {
  /**
   * The line box at `top` has reached the anchor. The caller says in ::GLAYINLINE_FlowAnswer::placed whether it put
   * something there that belongs beside this line: the box is then asked for again, and the line laid again in the room
   * that is left. If not, the anchor and every later one on the line wait for ::GLAYINLINE_FLOW_EVENT_BELOW.
   */
  GLAYINLINE_FLOW_EVENT_MET = 0,
  /** The line is done, and this anchor waited: `top` is the block position below the line. */
  GLAYINLINE_FLOW_EVENT_BELOW,
  /**
   * This anchor and all after it have no place: the line laid again no longer reaches them, or the flow begins, which it
   * does more than once where it lays the text again (`hyphenate-limit-last`). The boxes are from here on to be answered as if they
   * had never been met. They will be met again.
   */
  GLAYINLINE_FLOW_EVENT_DROPPED,
  /**
   * The line box is done, with everything that waited for its end. `top` is the block position below it, `end` the
   * byte its text ends at and `box` its number in this flow. ::GLAYINLINE_FlowAnswer::next_top may move the next one
   * down, and ::GLAYINLINE_FlowAnswer::stop may end the flow here. A flow that is laid again says its boxes again, from
   * the first.
   */
  GLAYINLINE_FLOW_EVENT_LINE_END
} GLAYINLINE_FlowEventKind;

/** @brief One such event. A member the kind does not name is zero. */
typedef struct GLAYINLINE_FlowEvent {
  GLAYINLINE_FlowEventKind kind;
  size_t anchor;  ///< Its index among ::GLAYINLINE_FlowOptions::anchors; for DROPPED it may be their number.
  double top;
  double height;  ///< MET: the line box's height so far; 0 for a leading one.
  /**
   * MET: the room along the line that what is before the anchor takes: its text without the collapsible white space at
   * its end, and the edges of the inline boxes that begin or end before the anchor. The end edge of a box that holds the
   * anchor comes after it. White space that hangs takes no room beyond `room`.
   */
  double used;
  double room;    ///< MET: the line's room, less its indent; 0 for a leading one.
  bool leading;   ///< MET: nothing is before it on the line, which has not been asked for yet: it is always placed.
  size_t end;     ///< LINE_END.
  size_t box;     ///< LINE_END: how many line boxes the flow has laid, this one with them.
} GLAYINLINE_FlowEvent;

/** @brief The caller's answer, which comes in as "not placed, no lower". */
typedef struct GLAYINLINE_FlowAnswer {
  bool placed;     ///< MET.
  double next_top; ///< LINE_END: where the next line box is asked for; one above `top` is `top`.
  /**
   * LINE_END: the flow ends after this line box, wherever its text is: ::GLAYINLINE_Layout::next_byte says where the text
   * goes on. It is how a caller fills a column, page or other fragmentainer: it counts the boxes that fit, and as many
   * after them as a rule of its own reads (`widows`). Under ::GLAYINLINE_FlowOptions::fragment the box is the last before
   * that break, under either policy.
   */
  bool stop;
} GLAYINLINE_FlowAnswer;

/**
 * @brief Told of the anchors of a flow in the order they are met. What it places changes the answers of
 * ::GLAYINLINE_FlowOptions::boxes, which is otherwise repeat-safe. Any result but ::GLAYINLINE_OK ends the layout with it.
 */
typedef GLAYINLINE_Result (*GLAYINLINE_FlowEventFn)(void * ctx, const GLAYINLINE_FlowEvent * event,
    GLAYINLINE_FlowAnswer * answer);

/**
 * @brief Where to go on when nothing fits the line box [@p top, @p top + @p height): its widest free stretch takes less than
 * the @p width the next piece of text needs (its indent included; at least one unit of the layout's grid).
 *
 * Unlike the hint of ::GLAYINLINE_LineBoxFn it is told what is wanted, so that a caller whose room changes at every height,
 * as beside a curve, can look for the place itself instead of being asked at each. *next_top comes in as @p top; a
 * position below it is where the line box is asked for next, at which the text may still not fit (then this is asked
 * again), and one not below it says that there is none.
 */
typedef GLAYINLINE_Result (*GLAYINLINE_LowerFn)(void * ctx, double top, double height, double width, double * next_top);

/**
 * @brief Where a line box may stand (CSS Line Grid 1, `line-snap`): asked of each once its text is broken, with the block position
 * @p top it would have, its @p height, and the distance @p baseline from its block-start edge to its ::GLAYINLINE_Line::baseline.
 *
 * *next_top comes in as @p top, and stays that where the line box may stand there. A position below it is where it goes: what
 * follows is laid out from there, and the line itself is broken again in the room it has there, and asked about again, since
 * other text can put its baseline elsewhere. So a caller answers a position it has given before with no other, however the
 * layout's units have rounded it. A float the line was already beside is placed again too.
 */
typedef GLAYINLINE_Result (*GLAYINLINE_SnapFn)(void * ctx, double top, double height, double baseline, double * next_top);

typedef struct GLAYINLINE_FlowOptions {
  GLAYINLINE_LineBoxFn boxes; ///< Required.
  GLAYINLINE_LowerFn lower;   ///< Or NULL: asked, instead of the hint of @p boxes, when text does not fit. What it takes is not counted against @p max_queries: a caller that names place after place bounds that itself.
  /**
   * Or NULL: asked where each line box may stand. A flow with it keeps its greedy lines under `text-wrap: pretty`, and under `balance` is
   * laid a number of times.
   */
  GLAYINLINE_SnapFn snap;
  void * ctx;                 ///< Its context, which must stay valid and unchanged for the layout.
  double top;                 ///< The first box's block position; may be negative.
  /** Where the text starts: 0, the first byte of a unit (a cluster), or the text's length, else ::GLAYINLINE_ERR_INVALID. At
      the length of a text that a forced break ends, the flow lays the empty line after that break; of another, no line. */
  size_t start_byte;
  /**
   * Where the text stops: 0 for the text's end, or the first byte of a unit (a cluster) after @p start_byte, else
   * ::GLAYINLINE_ERR_INVALID; the text's length is the same as 0. The flow lays the text from @p start_byte up to this byte
   * as if it ended there, except that the paragraph does not end there: the last line is not the paragraph's last (it is
   * justified, and `text-align-last` does not reach it), no trailing empty line follows a forced break, and
   * ::GLAYINLINE_Layout::next_byte is this byte. A stop at a hyphenation point ends its line with the hyphen, which has to
   * fit like any other. It is how a caller lays a part of a paragraph in one style and the rest in another.
   */
  size_t end_byte;
  /**
   * Or NULL: a paragraph of the same text (its source bytes, so it may be set in other styles), whose units the lines
   * of this one have to respect: a line ends only at a byte where a unit of that paragraph starts too. The ordinary
   * paragraph of a `::first-line` is resumed at this paragraph's `next_byte`, and a first-line style that changes how the
   * text divides into units (a different font, a ligature, a script run) would put that byte inside one of the ordinary
   * paragraph's units, which refuses the resume with ::GLAYINLINE_ERR_INVALID. With this, no line ends where the other
   * would be cut open. A line that cannot end anywhere else runs on to the next allowed byte, as an unbreakable word
   * does. The text-wrap optimisation (`balance`, `pretty`) is not done for such a flow. A paragraph of other text is
   * ::GLAYINLINE_ERR_INVALID.
   */
  const GLAYINLINE_Paragraph * stop_compatible;
  /**
   * How many lines of the paragraph have already been placed, by calls this one continues (0 for the first). The
   * paragraph does not keep a count between calls, and what depends on a line's number does not know whether this is
   * the first line without it: the first-line `text_indent` (and the hanging one: every line but the first),
   * and later `::first-line` and `initial-letter`. A call that continues one gives the lines the earlier calls placed,
   * and the first line it lays out is line number @p line_base. It is what the caller says: a @p start_byte after the
   * text's start with no line placed (a float that took the room first) is line 0, a first line. (An earlier version
   * counted any call that started after the text's start as one line placed.)
   */
  size_t line_base;
  GLAYINLINE_FlowPolicy policy;
  /**
   * With ::GLAYINLINE_FLOW_STOP: no box is tried below this block position. Finite, or infinite only when the
   * callback gives hints that lead past the end of its shape. Ignored by ::GLAYINLINE_FLOW_PROGRESS.
   */
  double block_limit;
  double search_step;         ///< The step the search for room goes by; 0 is a quarter of the line box's height. Finite, not negative.
  /**
   * How many times the callback may be called; 0 is `16 * (units + 1) + 4096`, and with a stop and a finite
   * block limit also four for every step of the search from the top to the limit (at most 2^24), so that a tall
   * shape with little text does not run out for want of text.
   */
  uint64_t max_queries;
  size_t max_segments;        ///< Segments a box may have: 0 is 64, at most ::GLAYINLINE_SEGMENTS_MAX, else ::GLAYINLINE_ERR_INVALID.
  /**
   * The break that follows the region, for `hyphenate-limit-last`: with ::GLAYINLINE_FLOW_STOP or
   * ::GLAYINLINE_FlowAnswer::stop, a flow that stops with text left over (not for a spent budget) ends its region with this break, and its last line does not end at a
   * hyphenation point where ::GLAYINLINE_ParagraphOptions::hyphenate_limit_last says so. ::GLAYINLINE_FRAGMENT_NONE (the
   * default: a shape that is not a column, page or spread) restricts nothing.
   */
  GLAYINLINE_FragmentBreak fragment;
  /**
   * How many successive lines, the last that the calls this one continues placed and those before it, ended at
   * hyphenation points: where ::GLAYINLINE_ParagraphOptions::hyphenate_limit_lines starts counting from. 0 for the first
   * call. (::GLAYINLINE_LineRun::hyphen says which lines did.)
   */
  size_t hyphenated_lines_before;
  /**
   * The anchors of the text, in document order, or NULL: places that make no line break opportunity and take none away,
   * at which the caller puts something that lines go beside (a float). The flow reports them through @p on_event, in one
   * pass: a line that something is put beside is laid again, and where it then ends before an anchor, that anchor is dropped
   * and met on a later line. Such a line does not move down to where there is more room: the piece of text the anchor is
   * in overflows. A flow that resumes the text considers the anchors after @p start_byte that the lines before it
   * did not have. An anchor is on the line of the text and the white space before it, except after a forced break, inside a box
   * that begins there, and after an empty box that is on the next line. A flow whose text has something
   * before an anchor keeps its greedy lines under `text-wrap: pretty`, and under `balance` is laid a number of times, each
   * beginning with the drop of its first anchor.
   */
  const GLAYINLINE_FlowAnchor * anchors;
  size_t anchor_count;
  GLAYINLINE_FlowEventFn on_event; ///< Required with anchors; without them it receives the ends of lines. Its context is @p ctx.
  /**
   * Or NULL: where the lines from @p start_byte on end, each the first byte of a unit after the one before it, as an
   * earlier flow of the same paragraph found them. `text-wrap: balance` and `pretty` choose the lines of a stretch of
   * text together, so what is left of it by itself is broken in another way; a flow that continues one is given the
   * lines that one chose. Each line ends where it is said to while that much text fits its room (or as much overflows as
   * did); the first that does not reach its byte is broken as any line is, and so is every line after it, which the
   * caller finds by comparing ::GLAYINLINE_Line::end. Such a flow is not optimised again: a caller whose room has
   * changed gives no list, and `text-wrap` applies to what is left.
   */
  const size_t * line_ends;
  size_t line_end_count;
  /**
   * The width of the container the boxes' segments are in, which begins at 0: where a right-to-left line with
   * ::GLAYINLINE_ParagraphOptions::tabs_from_container has the first of its tab stops counted from. 0 for not given, and the stops of such a
   * line are counted from its own start. Finite, not negative.
   */
  double container_width;
  /**
   * With `text-wrap: balance`, also where the paragraph's lines may differ in height (text of more than one height, or an
   * object): the flow is laid a number of times, asking @p boxes again, so that a taller piece may move to another line.
   * Without it a flow keeps every box the height its greedy lines gave it, and asks for no box again. It also lets what a
   * line clamp keeps be rebalanced where that changes a line's height, laying the flow again with the balanced ends.
   */
  bool balance_heights;
} GLAYINLINE_FlowOptions;

/**
 * @brief Lay a paragraph out into line boxes of segments.
 *
 * A line box is asked for at a block position and its free segments are filled with the text in the paragraph's direction
 * (the last segment first in a right-to-left paragraph). **Each segment is a line** for everything: its own line
 * breaking under every `line-break`, `word-break`, `overflow-wrap` and `hyphens` rule, its own bidirectional order,
 * alignment, justification (::GLAYINLINE_Line::last decides `text-align-last`), tab stops (from its start) and hyphen.
 * `text-indent` is the first line's of the paragraph, when the text starts at byte 0, and after a forced break with
 * `each-line`. A segment the next piece of text does not fit in (even broken, where `overflow-wrap` or `break-all` lets
 * it be) takes nothing and the text tries the next one; a forced break ends the box and its later segments stay empty.
 * The lines of a box share a baseline and a height, which are those one line of all their text would have, and the box is
 * asked for again at that height until it gives the same segments. Where a tall piece of text makes the box too narrow for
 * that piece, the piece goes on, and the box is asked for at the height of what stays; where nothing stays,
 * the layout goes on below as for any box nothing fits in. If the piece would fit again in the room
 * it has at that height, no height gives the same segments: the line then keeps the room the box had at the greatest
 * height it was asked for at that position (what browsers do beside floats).
 *
 * When no segment of the box takes the next piece: the layout goes to the callback's `next_top` (or to what
 * ::GLAYINLINE_FlowOptions::lower answers, where there is that callback), and without one
 * ::GLAYINLINE_FLOW_PROGRESS lays one overflowing piece where it is, while ::GLAYINLINE_FLOW_STOP searches the block axis
 * below for the lowest position where one does (probes at the hints, else at ::GLAYINLINE_FlowOptions::search_step,
 * then 14 bisections), up to the block limit. If there is none the layout ends: the lines placed are the result, which may
 * be none, ::GLAYINLINE_Layout::next_byte says where the text goes on, and a caller can lay the rest out in another
 * region with ::GLAYINLINE_FlowOptions::start_byte.
 *
 * **A stop has two causes, and they are different.** The rest of the text did not fit in the shape (`next_byte` is
 * short of the text and ::GLAYINLINE_Layout::stopped_by_budget is clear), or the callback's budget ran out before the
 * search could finish (the flag is set). A caller that would otherwise draw less text than its author wrote must
 * treat the flag as a limit failure, not as the end of the shape. Without a stop, a spent budget is
 * ::GLAYINLINE_ERR_LIMIT.
 *
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a missing callback or output, a value not finite where one is
 *   required, a start byte inside a cluster, too many segments asked for, a segment out of order or with a negative width),
 *   ::GLAYINLINE_ERR_LIMIT (a box with more segments than allowed, a
 *   budget spent without a stop, a box that never gave the same answer twice), ::GLAYINLINE_ERR_OOM, or what the
 *   callback returned.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_layout_boxes(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_FlowOptions * options, GLAYINLINE_Layout * out, GLAYINLINE_Error * error);

/**
 * @brief Where the first line of a paragraph whose first line is set in another style should stop.
 *
 * A `::first-line` is two paragraphs of the same text: @p first, in the first line's style, laid for one line, and
 * @p ordinary, resumed where the first stopped (::GLAYINLINE_FlowOptions::start_byte and ::GLAYINLINE_FlowOptions::line_base
 * of 1). The first stops where its greedy line does (where its line box does, one of several segments), and that is right until `text-wrap` is `balance` or `pretty`
 * on @p ordinary: the lines are then to be even across both. This function chooses the stop.
 *
 * It lays @p first with @p boxes (with ::GLAYINLINE_FlowOptions::stop_compatible set to @p ordinary) for the greedy stop,
 * then, for each break opportunity before it that @p ordinary can be resumed at (the sixty-four nearest), lays the first line
 * to that stop and the rest of @p ordinary from there, in the same boxes, and keeps the stop whose lines, the first
 * line's included, are the most even (the narrowest widest line, as the browsers choose) without being more in number than the
 * greedy ones; equal scores keep the later stop. The greedy stop is the answer, and *stop_byte is it, when
 * @p ordinary is not balanced, when the greedy stop ends the text, when the lines of the
 * greedy layout are more than ten (the wrap optimisation keeps greedy lines beyond that),
 * when the callback's budget is spent (::GLAYINLINE_ERR_LIMIT from a layout), and when no candidate does better.
 * It is the same stop, with the same inputs, each time.
 *
 * @param first The paragraph in the first line's style.
 * @param ordinary A paragraph of the same text in the ordinary style, whose `text_wrap_style` decides whether to balance.
 * @param boxes The boxes of the flow, as for ::glayinline_paragraph_layout_boxes(); `start_byte` is the text's start,
 *   `end_byte` and `stop_compatible` are ignored, and `top` is where the first line's box is asked for.
 * @param stop_byte Receives the byte the first line stops at: the `end_byte` for @p first and the `start_byte` for
 *   @p ordinary. Written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a missing argument or paragraphs of different text), or what a layout
 *   returned other than ::GLAYINLINE_ERR_LIMIT.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_first_line_stop(const GLAYINLINE_Paragraph * first,
    const GLAYINLINE_Paragraph * ordinary, const GLAYINLINE_FlowOptions * boxes, size_t * stop_byte,
    GLAYINLINE_Error * error);

/** @brief A shape that text flows into, made by ::glayinline_shape_create(). Opaque. */
typedef struct GLAYINLINE_Shape GLAYINLINE_Shape;

/**
 * @brief One region of a shape, as polygons the caller has already flattened and put in the layout's frame.
 *
 * The points are x, y pairs in the caller's unit; the contours are runs of them, @p contour_ends[k] being the index
 * (in points, not numbers) one past the last of contour k; each is closed. A contour of fewer than three points has no
 * inside and is dropped. The fill rule says what is inside where contours overlap or nest: even-odd, or non-zero
 * winding (so the direction of each contour counts).
 */
typedef struct GLAYINLINE_ShapeRegion {
  const double * points;
  size_t point_count;
  const size_t * contour_ends;
  size_t contour_count;
  bool even_odd;
} GLAYINLINE_ShapeRegion;

/** @brief What a shape is: a region text flows into, regions it keeps out of, and the distances CSS Shapes 2 puts round them. */
typedef struct GLAYINLINE_ShapeOptions {
  const GLAYINLINE_ShapeRegion * inside;     ///< Required: `shape-inside`.
  const GLAYINLINE_ShapeRegion * subtract;   ///< `shape-subtract`, @p subtract_count of them.
  size_t subtract_count;
  double padding;                            ///< `shape-padding`: the inside is inset by it. Not negative, finite.
  double margin;                             ///< `shape-margin`: each subtracted region is outset by it. Not negative, finite.
  const GLAYINLINE_Allocator * allocator;    ///< Or NULL for the default.
} GLAYINLINE_ShapeOptions;

/**
 * @brief Make a shape from polygons.
 *
 * Every region together may have at most 65,536 points; more is ::GLAYINLINE_ERR_LIMIT before any work is done. The
 * subtracted regions have no count of their own. The shape is held on a power-of-two grid of its own, 1/64 of a unit or
 * finer when the shape is large (see ::glayinline_shape_grid()); the arithmetic on it is exact integers, with no
 * floating-point square root or library function, so the answer is the same on every platform.
 *
 * **Padding and margin** are the distance a disc is moved along the line box: a stretch is kept if the box rounded by the
 * distance lies inside the shape (or clear of the subtracted region). The rounded ends of the box are sampled at eight
 * regular heights on each side, rounded the way that takes a stretch out and never adds one.
 *
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (no inside, a point that is not finite, a negative padding or
 *   margin, contours out of order), ::GLAYINLINE_ERR_LIMIT (too many points; a shape larger than the grid can hold),
 *   ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_shape_create(const GLAYINLINE_ShapeOptions * options,
    GLAYINLINE_Shape ** out, GLAYINLINE_Error * error);

/** @brief Release a shape; NULL is harmless. */
GLAYINLINE_API void glayinline_shape_free(GLAYINLINE_Shape * shape);

/**
 * @brief A shape's grid step, in the caller's unit.
 *
 * Every point is rounded to it, and so is every stretch edge the shape gives. A stretch edge differs from the exact
 * cross-section of the exact polygons (what a double-precision implementation gives) by at most
 * `grid * (2 + s / 2)` where `s` is the steepest |dx / dy| of the edges that stretch edge lies on (a vertical edge has
 * 0), plus the rounding of the disc's width, at most one grid step more, for a padded or margined box; the disc itself is
 * sampled at the same eight heights a double-precision version of this method would use. This is the tolerance a
 * differential against another implementation of CSS Shapes should allow. The shape's answer, in the layout's own grid,
 * is rounded again by that (up to half a step of it).
 */
GLAYINLINE_API double glayinline_shape_grid(const GLAYINLINE_Shape * shape);

/**
 * @brief The block extent text can go in: the inside's top and bottom, less the padding at each.
 *
 * A flow with ::GLAYINLINE_FLOW_STOP uses the bottom as its block limit; there is no box above the top.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_shape_extent(const GLAYINLINE_Shape * shape, double * top, double * bottom);

/**
 * @brief A shape as a ::GLAYINLINE_LineBoxFn: pass the shape as the context and this as `boxes`.
 *
 * The segments are those of the line box [top, top + height) that lie inside the shape at every height of the box and
 * clear of every subtracted region at every height of it, and they are the answer for that box, not the whole shape: a
 * stretch that is narrower at some height of the box is narrower. A box above the shape gets `next_top`, the first
 * position at which it could reach it, and a box elsewhere none (the answer changes continuously with the position, so
 * the layout's search goes by its step). More segments than @p capacity is ::GLAYINLINE_ERR_LIMIT. Cost: the edges
 * of the regions are visited a few times for each of the (at most 8 + 8 + vertices between) heights of the box, so one call
 * is bounded by the number of points times those heights, and a layout by its query budget times that. A shape is used by
 * one layout at a time (it keeps scratch).
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_shape_boxes(void * shape, double top, double height, GLAYINLINE_Segment * segments,
    size_t capacity, size_t * count, double * next_top);

/**
 * @brief Callback for a ::GLAYINLINE_Exclusions value, usable in a line constraint.
 *
 * Its geometry is in the caller's unit, as @p top and @p height are. Inside
 * ::glayinline_paragraph_layout_flow() it is resolved on the paragraph's grid; called on its own, on a
 * power-of-two grid of its own chosen from the geometry's extent. ::GLAYINLINE_ERR_INVALID for a NULL
 * argument, a NaN or infinite value, or a negative height, width, radius or margin.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_exclusions_band(void * ctx, double top,
    double height, GLAYINLINE_Band * out);

/** @brief Release a layout. A zeroed one, or one already freed, is harmless. */
GLAYINLINE_API void glayinline_layout_free(GLAYINLINE_Layout * layout);

/**
 * @brief The narrowest width the paragraph can be laid out to without a line
 *   being wider than the width: its widest unbreakable stretch.
 *
 * Spaces that would hang at a break are not counted. It is what CSS calls the
 * min-content width, and no line of any layout is wider than it unless the
 * line holds one such stretch.
 *
 * @param out Receives the width. Written only on success.
 * @return ::GLAYINLINE_OK or ::GLAYINLINE_ERR_INVALID.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_min_content(const GLAYINLINE_Paragraph * paragraph,
    double * out);

/**
 * @brief Whether the character that byte @p offset of the text is in is white space that was removed: collapsed into a space
 *   before it, or discarded (`white-space-collapse: discard`, `white-space-trim`).
 *
 * Such a character is in a line's byte range, and is nothing on the line. White space that hangs or that a line's end removes
 * was not removed from the text: the answer for it is false.
 *
 * @return False, too, for an @p offset at or past the text's end, or a NULL paragraph.
 */
GLAYINLINE_API bool glayinline_paragraph_space_removed(const GLAYINLINE_Paragraph * paragraph, size_t offset);

/**
 * @brief A font metric on the grid ::GLAYINLINE_TextStyle::metrics_step gives: the multiple of @p step nearest to @p metric,
 *   the greater of two as near.
 *
 * For a caller that measures a face's ascent or descent itself and must agree with a paragraph set in it.
 *
 * @param metric An ascent, descent or line gap at its size. @param step The grid; 0 for none.
 * @return The metric on the grid; @p metric itself where the step is not more than zero or either is not finite.
 */
GLAYINLINE_API double glayinline_metric_on_grid(double metric, double step);

/**
 * @brief The height a line height of kind MULTIPLE or LENGTH comes to at a font size, on its grid (::GLAYINLINE_LineHeight::step).
 *
 * For a caller that needs the height itself and must agree with a paragraph set in it.
 *
 * @param line_height The line height. @param size The font size, in the same unit.
 * @return The height, in the caller's unit; 0 for NORMAL, whose height is a face's. Not finite where a value given is not.
 */
GLAYINLINE_API double glayinline_line_height_used(GLAYINLINE_LineHeight line_height, double size);

/**
 * @brief How much `text-box-trim` takes from the first line box's over side and the last line box's under side, in the
 *   caller's unit.
 *
 * The trim at the start is the distance from the top of the first line box to its baseline, less the distance from the
 * baseline to the over edge of the root inline box's font; at the end the distance from the last line's baseline to the
 * bottom of its box, less the under edge's. It is the root's font, not the line's tallest: taller content on the line
 * trims more, as in the browsers (measured: Chromium 156). A trim is negative where the line height is smaller than the font's
 * own, and the block then grows (as there). The caller moves its box by `trim_start` and shortens it by both. The edges
 * are measured from the face's cap height and x-height (glayinline_face_height()).
 *
 * In vertical text the layout's lines are columns and the trim is the width taken from the first and the last, on the side
 * of the block the first column is on: the over side (the right) for `vertical-rl` and the two `sideways` modes, with the
 * under side for the first column of `vertical-lr`. A root style with `size_adjust` is measured at its adjusted size.
 *
 * @param layout The layout of the block's text: its first line is the first formatted line, its last the last.
 * @param root The style of the block's root inline box: its first face, size, variation and `line_metrics`.
 * @param over The over edge. @param under The under edge.
 * @param trim_start Receives the trim at the over side of the first line. @param trim_end The under side of the last.
 *   Written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a missing argument or no lines, an edge that side cannot have, a root
 *   with no face or a negative size; at a size of 0 every edge is the baseline), ::GLAYINLINE_ERR_UNSUPPORTED, or the font's error.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_text_box_trim(const GLAYINLINE_Layout * layout,
    const GLAYINLINE_TextStyle * root, GLAYINLINE_TextEdge over, GLAYINLINE_TextEdge under, double * trim_start,
    double * trim_end, GLAYINLINE_Error * error);

/**
 * @brief A face's x-height or cap height over its em, at its location: the one number that `font-size-adjust`,
 *   `vertical-align: middle`, `text-box-edge`, `line-fit-edge` and an initial letter read here, for a caller's `ex` and `cap` to agree with.
 *
 * It is the OS/2 table's, varied by `MVAR`. For a face whose table has none, or zero or less, it is the top of the "x", or
 * the "H" for the cap height; without an "x", the top of the "o" less how far it goes below the baseline. For a face that
 * has none of these it is what CSS Values 4 has: half an em for the x-height, the ascent for the cap height. It is the
 * face's own, before the multiple a face was described with (CSS Fonts 5, `size-adjust`), which is in the size it is set at.
 *
 * @param face The face. @param variation Its location, or NULL. @param cap The cap height, else the x-height.
 * @param allocator For the glyph it may have to read; NULL for the default.
 * @param em Receives the height, in ems. @param found Whether the face shows it, false where `em` is what stands in for it;
 *   may be NULL. Both written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a missing argument, or a face with no units per em),
 *   ::GLAYINLINE_ERR_OOM, or the font's error.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_face_height(const GFNT_Face * face, const GFNT_Variation * variation, bool cap,
    const GLAYINLINE_Allocator * allocator, double * em, bool * found, GLAYINLINE_Error * error);

/**
 * @brief The size one face of a style is set at: the style's `size`, by the factor its `size_adjust` gives that face at its
 *   location (CSS Fonts 4, `font-size-adjust`) and the multiple the face was described with (CSS Fonts 5, `size-adjust`). Not rounded, where a paragraph sets text at the nearest 1/64 of its unit.
 *
 * For a caller that reads metrics of a face itself, as those of a formula, and must agree with text in it.
 *
 * @param style Its faces, size, variations and `size_adjust` are read.
 * @param face The index of the face.
 * @param size Receives the size, in the style's unit: 0 for a factor or a size of 0. Written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a missing argument, no face, a size that is negative or not finite, a
 *   `size_adjust` that a paragraph refuses, or an adjusted size that is not finite), or the font's error.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_face_size(const GLAYINLINE_TextStyle * style, size_t face, double * size,
    GLAYINLINE_Error * error);

/** @brief ::glayinline_face_size() of the style's first available font (`gfnt_first_available_face()`). */
GLAYINLINE_API GLAYINLINE_Result glayinline_first_font_size(const GLAYINLINE_TextStyle * style, double * size,
    GLAYINLINE_Error * error);

/** @brief Where an initial letter (CSS `initial-letter`) goes; see ::glayinline_initial_letter_box(). */
typedef struct GLAYINLINE_InitialLetterBox {
  double size;     ///< The font size to set the letter at.
  double baseline; ///< Where its baseline sits, down from the top of the first line box.
  double extent;   ///< How far down from the top of the first line box the text beside it is kept clear of it.
} GLAYINLINE_InitialLetterBox;

/**
 * @brief The size and place of an initial letter (CSS Inline 3 `initial-letter`, alphabetic alignment), in the caller's
 *   unit.
 *
 * The letter is set at the size at which its cap height spans @p lines lines: `(lines - 1) * pitch` plus the body's cap
 * height, over the letter face's cap height per em (a face without one has its ascent in its place). Its baseline is the
 * baseline of line @p sink, which is `first_baseline + (sink - 1) * pitch` below the top of the first line box, and the text
 * beside it is kept clear for `sink * pitch`. The cap heights are OS/2's at each face's location, from the first face of
 * the style.
 *
 * The letter itself is an ordinary paragraph that the caller makes at ::GLAYINLINE_InitialLetterBox::size, lays out as wide
 * as it is, and puts with its baseline at ::GLAYINLINE_InitialLetterBox::baseline; the caller answers the body's band or
 * box callback with the letter's width (and its margin) over `[0, extent)`. The body's @p pitch and @p first_baseline are
 * the distance between the baselines of its lines and the distance from the top of its first line box to the first baseline,
 * read from a layout of the body itself.
 *
 * @param body The style of the body text, with its size and first face. The size may be 0: the letter then stands between the
 *   first and last baselines alone, and has no size itself where @p lines is 1.
 * @param letter The style of the letter, with its first face; its size is not read.
 * @param pitch The distance between the body's baselines; more than zero.
 * @param first_baseline The distance from the top of the first line box to its baseline; not negative.
 * @param lines How many lines the letter spans, at least 1 and finite; it need not be whole (`initial-letter: 2.5`),
 *   and the letter is then as tall as the cap height and the pitches that fraction reaches.
 * @param sink The line whose baseline the letter sits on, at least 1; 0 is @p lines rounded down. A letter sunk further than it spans
 *   (more than @p lines) is placed by its over point on the first line's instead (css-inline-3 7.4.1), and the text
 *   beside it is still kept clear for `sink * pitch`.
 * @param out Receives the result; written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a missing argument, a number that is not finite or is out of range, a
 *   style with no face or a negative size), ::GLAYINLINE_ERR_LIMIT (a result too large to be a number), or the font's error reading a
 *   face.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_initial_letter_box(const GLAYINLINE_TextStyle * body,
    const GLAYINLINE_TextStyle * letter, double pitch, double first_baseline, double lines, size_t sink,
    GLAYINLINE_InitialLetterBox * out, GLAYINLINE_Error * error);

/** @brief CSS Inline 3's `initial-letter-align` (the keywords without `border-box`): the alignment points of the letter and the body. */
typedef enum GLAYINLINE_InitialLetterAlign {
  GLAYINLINE_INITIAL_LETTER_ALIGN_ALPHABETIC = 0, ///< The cap height and the alphabetic baseline.
  GLAYINLINE_INITIAL_LETTER_ALIGN_IDEOGRAPHIC,    ///< The ideographic character face's edges (BASE `icft` and `icfb`, else the ascent and descent).
  GLAYINLINE_INITIAL_LETTER_ALIGN_HANGING,        ///< The hanging baseline (BASE `hang`, else .6em) and the alphabetic baseline.
  GLAYINLINE_INITIAL_LETTER_ALIGN_LEADING         ///< The letter's ascent and descent, against the body's half-leading edges.
} GLAYINLINE_InitialLetterAlign;

/**
 * @brief As ::glayinline_initial_letter_box() with an alignment: the letter's over and under alignment points are put on the
 *   body's, over the span of @p lines lines.
 *
 * The size is `((lines - 1) * pitch + the body's over-to-under distance) / the letter's over-to-under distance per em`, and
 * the letter's baseline is where its under point meets the body's on line @p sink. The points are those of
 * ::GLAYINLINE_InitialLetterAlign. For `leading` the body's are its ascent and descent each widened by half the pitch's
 * excess over them. `border-box` is not built: it takes the letter's box edges, which are the caller's.
 *
 * @return ::GLAYINLINE_OK, or ::GLAYINLINE_ERR_INVALID as for ::glayinline_initial_letter_box() (also an unknown
 *   @p align, or a face with no distance between its points), or the font's error.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_initial_letter_box_aligned(const GLAYINLINE_TextStyle * body,
    const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline,
    double lines, size_t sink, GLAYINLINE_InitialLetterBox * out, GLAYINLINE_Error * error);

/**
 * @brief The writing mode an initial letter and its body are laid out in, and their paragraphs' dominant baselines, for
 *   ::glayinline_initial_letter_box_framed() and ::glayinline_initial_letter_alignment_points_framed().
 *
 * Distances are then along the block axis from the block-start edge of the first line box (the right edge in
 * `vertical-rl` and `sideways-rl`, the left in `vertical-lr` and `sideways-lr`), and baselines are the paragraphs'
 * dominant ones: the body's @p first_baseline is its first line's ::GLAYINLINE_Line::baseline that far from the edge,
 * and the letter's ::GLAYINLINE_InitialLetterBox::baseline is where the letter's own line's baseline goes. Each
 * alignment point is measured from its paragraph's dominant baseline in its face. In `vertical-lr` the line-over side
 * faces the block end, so the letter's over point meets the body's on line `sink` and its under point is the one put
 * on the first line's: css-inline-3 7.4.1 places it by its under point and then sinks it toward the block end, which
 * read with `under` as the line-under side would set a drop cap beyond the lines it sinks into.
 */
typedef struct GLAYINLINE_InitialLetterFrame {
  GLAYINLINE_WritingMode writing_mode;
  GLAYINLINE_TextOrientation text_orientation;  ///< The body's; `auto` baselines are resolved by it and the mode.
  GLAYINLINE_DominantBaseline body_baseline;   ///< The body paragraph's ::GLAYINLINE_ParagraphOptions::dominant_baseline.
  GLAYINLINE_DominantBaseline letter_baseline; ///< The letter paragraph's.
} GLAYINLINE_InitialLetterFrame;

/**
 * @brief As ::glayinline_initial_letter_box_aligned() in @p frame; a null frame is horizontal text on alphabetic baselines,
 *   which is what ::glayinline_initial_letter_box_aligned() is.
 * @return As ::glayinline_initial_letter_box_aligned(); also ::GLAYINLINE_ERR_INVALID for a frame value that is not known.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_initial_letter_box_framed(const GLAYINLINE_InitialLetterFrame * frame,
    const GLAYINLINE_TextStyle * body, const GLAYINLINE_TextStyle * letter, GLAYINLINE_InitialLetterAlign align,
    double pitch, double first_baseline, double lines, size_t sink, GLAYINLINE_InitialLetterBox * out,
    GLAYINLINE_Error * error);

/**
 * @brief As ::glayinline_initial_letter_alignment_points() in @p frame: @p over is then the body's point on the first line's
 *   block-start side and @p under its point on line @p lines's block-end side, the over and under points the other way
 *   round in `vertical-lr`; a null frame is horizontal text on alphabetic baselines.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_initial_letter_alignment_points_framed(const GLAYINLINE_InitialLetterFrame * frame,
    const GLAYINLINE_TextStyle * body, GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline,
    double lines, double * over, double * under, GLAYINLINE_Error * error);

/**
 * @brief Where the root inline box's alignment points for @p align lie, for an initial letter the caller aligns itself
 *   (an atomic one: an inline-block or an image, whose box edges are the letter's points).
 *
 * The points are those ::glayinline_initial_letter_box_aligned() puts the letter's on: @p over is the body's over point on
 * the first line and @p under its under point on line @p lines, each down from the top of the first line box. For `leading`
 * they are the half-leading edges. An atomic letter spanning @p lines lines is `under - over` tall and its top is at
 * @p over; one that sinks fewer lines has its bottom on the under point of line `sink`, `(lines - sink) * pitch` above.
 *
 * @param pitch, first_baseline, lines As for ::glayinline_initial_letter_box().
 * @return ::GLAYINLINE_OK, or ::GLAYINLINE_ERR_INVALID (a missing argument, an unknown @p align, a number that is not
 *   finite or is out of range, a style with no face), or the font's error reading a face.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_initial_letter_alignment_points(const GLAYINLINE_TextStyle * body,
    GLAYINLINE_InitialLetterAlign align, double pitch, double first_baseline, double lines, double * over, double * under,
    GLAYINLINE_Error * error);

/** @brief CSS Inline 3's `initial-letter-wrap`. */
typedef enum GLAYINLINE_InitialLetterWrap {
  GLAYINLINE_INITIAL_LETTER_WRAP_NONE = 0, ///< The margin box's whole width beside every line.
  GLAYINLINE_INITIAL_LETTER_WRAP_FIRST,    ///< The outline's contour on the first line, unless a space follows the letter; the box on the rest.
  GLAYINLINE_INITIAL_LETTER_WRAP_ALL,      ///< The outline's contour (and its `shape-margin`) beside every line it touches.
  GLAYINLINE_INITIAL_LETTER_WRAP_GRID,     ///< The box's width up to a multiple of the character grid.
  GLAYINLINE_INITIAL_LETTER_WRAP_LENGTH    ///< The first line's start moved by an explicit length, as `first` does by the outline.
} GLAYINLINE_InitialLetterWrap;

/** @brief What ::glayinline_initial_letter_exclusion() needs besides the letter's layout. */
typedef struct GLAYINLINE_InitialLetterWrapOptions {
  GLAYINLINE_InitialLetterWrap wrap;
  /** Where the letter's baseline is, down from the top of the body's first line box: ::GLAYINLINE_InitialLetterBox::baseline. */
  double letter_baseline;
  double margin_start;   ///< The letter's inline margin before it and after it (the exclusion is the margin box's).
  double margin_end;
  double shape_margin;   ///< `shape-margin`, which expands the outline for FIRST and ALL; not negative.
  double grid;           ///< For GRID: `1ic` plus the `letter-spacing` of the containing block, more than zero.
  double adjust;         ///< For LENGTH: how far the first line moves; negative pulls it in under the letter.
  bool followed_by_space; ///< For FIRST and LENGTH (which behave as NONE then): the first typographic character unit after the letter has general category Zs.
} GLAYINLINE_InitialLetterWrapOptions;

/**
 * @brief How wide an initial letter's exclusion is beside a band of the body's lines, from the letter's own layout.
 *
 * The letter is an ordinary one-line paragraph laid out as wide as it is, whose baseline is put at
 * @p options->letter_baseline; the body's band is [@p top, @p top + @p height) below the top of the body's first line box.
 * `none` is the margin box's width, `grid` that width up to a multiple of @p options->grid, and `length` the width plus
 * @p options->adjust on the first line. `all` (and `first` on the first line, unless a space follows the letter) is the
 * start-most place that does not overlap the letter's outline: the rightmost reach of the outline into the band, with
 * @p options->shape_margin added round it as a disc and @p options->margin_start before it, clipped to the margin box; a band
 * the outline does not touch has 0, so a caller asks of every band the glyphs can reach, including those past the letter's
 * sink (a descender). It follows a letter in a row or in a column (a turned, upright, combined or synthetic glyph is
 * put where its ink is); in a column the band is measured from the body's block start, which is the right for the
 * right-to-left modes and the left for the others, and the width is along the column. Outlines are the face's own, flattened in sixteen steps a curve. The kerned inset of CSS
 * Inline 3 is not taken: pass it in @p options->margin_start.
 *
 * @param first_line True for the body's first line, which `first` and `length` change.
 * @param width Receives the width, from the start edge of the line.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID, ::GLAYINLINE_ERR_UNSUPPORTED, ::GLAYINLINE_ERR_OOM or the font's error.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_initial_letter_exclusion(const GLAYINLINE_Layout * layout,
    const GLAYINLINE_InitialLetterWrapOptions * options, double top, double height, bool first_line, double * width,
    GLAYINLINE_Error * error);

/**
 * @brief The width of the widest line when only newline characters break: the
 *   max-content width. A layout to any narrower width is no wider than this.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_paragraph_max_content(const GLAYINLINE_Paragraph * paragraph,
    double * out);

/**
 * @brief Which side of a boundary between two characters a caret belongs to.
 *
 * It matters where one logical offset has two visual places: at a soft line
 * break (the end of one line and the start of the next) and between a
 * left-to-right and a right-to-left run.
 */
typedef enum GLAYINLINE_Affinity {
  GLAYINLINE_AFFINITY_DOWNSTREAM = 0, ///< Attached to the character after the offset.
  GLAYINLINE_AFFINITY_UPSTREAM        ///< Attached to the character before it.
} GLAYINLINE_Affinity;

/** @brief What a point in a laid-out paragraph is on. */
typedef struct GLAYINLINE_Hit {
  size_t offset;          ///< A byte offset on a character boundary, in the text.
  size_t line;            ///< The line.
  GLAYINLINE_Affinity affinity; ///< The caret's side, so ::glayinline_layout_caret() returns the point.
} GLAYINLINE_Hit;

/**
 * @brief Where a caret is drawn: a bar across the line's thickness.
 *
 * In a row it is a vertical bar at @p x from @p y down @p length; in a column it is a horizontal
 * bar at @p y from @p x across @p length.
 */
typedef struct GLAYINLINE_Caret {
  size_t line;          ///< The line.
  double x;       ///< The bar's x (its left end, for a horizontal bar).
  double y;       ///< The bar's y (its top end, for a vertical bar).
  double length;  ///< The line's thickness.
  bool horizontal;      ///< True in a column layout.
} GLAYINLINE_Caret;

/** @brief Where an out-of-flow box at a place in the text stands (::glayinline_layout_anchor()). */
typedef struct GLAYINLINE_Anchor {
  /**
   * The line it is on. Equal to ::GLAYINLINE_Layout::line_count where it follows a forced break that ends the last
   * line: it then stands on a line after them all, which nothing else is on.
   */
  size_t line;
  /** Where it stands along the line: an x in a row, a y in a column. The line's block position is that line's box. */
  double position;
  bool rtl;   ///< The direction there: true where what follows it would run right to left (or upward in a column).
  bool shown; ///< False where the text there was cut off by a line limit or a clamp; the other fields are then zero.
  /**
   * The box of the line it is on, or in an annotation of the track (::GLAYINLINE_LineAnnotation::box). Zero where the
   * line is after them all.
   */
  GLAYINLINE_Rect box;
  bool vertical; ///< True where @p position is a y: a column, and an inter-character annotation's.
} GLAYINLINE_Anchor;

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
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a NaN or infinite point among them), ::GLAYINLINE_ERR_LIMIT
 *   for a point beyond the paragraph's range, ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_hit_test(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, double x, double y, GLAYINLINE_Hit * out);

/**
 * @brief Where the caret for a byte offset is.
 *
 * @param offset A byte offset; one past the end gives the end of the text, and
 *   one inside a character the character's start.
 * @param affinity Which side of the offset the caret is attached to, where it
 *   has two places.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_caret(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t offset, GLAYINLINE_Affinity affinity,
    GLAYINLINE_Caret * out);

/**
 * @brief Where an out-of-flow box stands: the CSS static position of an absolutely positioned box that was inline-level,
 * and of anything else that takes no room on its line.
 *
 * The box is named by where it is in the text and is no part of the paragraph: it has no effect on white-space
 * collapsing, line breaking, bidirectional reordering, shaping, justification or any line's height. The answer is what
 * the pinned engines' inline box of no width would have:
 *
 * - it is on the line of the text before it, a line broken there included (collapsible white space removed at the
 *   line's end too), except that it is on the next line after a forced break, after preserved white space, and where it
 *   is inside a box that begins there or one on the next line (GLAYINLINE_InlineBox::holds_positioned);
 * - between characters of one direction it is where they meet, and where the directions differ it takes the line's;
 * - at an inline box's edge it is inside the edge for a box that holds it, and outside for one that does not;
 * - an empty inline box's edges lie before it or after it as the box does in the document.
 *
 * A float takes room on the line it is met on: give the flow its anchor (::GLAYINLINE_FlowOptions::anchors) instead.
 *
 * @param paragraph The paragraph @p layout was made from.
 * @param layout The layout.
 * @param offset Where it is, a byte offset on a character boundary (the text's length for the end).
 * @param box 1 + the index of the innermost box that holds it, in the array the paragraph was made with, or 0. The box
 * must reach @p offset.
 * @param boxes_before How many of the paragraph's boxes begin before it in the document, those that hold it among
 * them: the boxes are in document order, so it is between @p box and their number. It places the empty boxes at
 * @p offset.
 * @param out Receives the answer. Written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID, ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_anchor(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t offset, size_t box, size_t boxes_before, GLAYINLINE_Anchor * out);

/**
 * @brief Where each of several out-of-flow boxes stands: ::glayinline_layout_anchor() of each.
 *
 * A line is read once for the anchors in a row that are on it, where the other function reads it for each: use this for
 * many, in the order of the document. Any order gives the same answers.
 *
 * @param paragraph The paragraph @p layout was made from.
 * @param layout The layout.
 * @param anchors The places, @p count of them.
 * @param count How many; 0 is allowed.
 * @param out Receives @p count answers, in the order of @p anchors. After a failure what it holds is unspecified.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (one of @p anchors is not a place), ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_anchors(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, const GLAYINLINE_FlowAnchor * anchors, size_t count, GLAYINLINE_Anchor * out);

/**
 * @brief Where an out-of-flow box in a ruby annotation's text stands: as ::glayinline_layout_anchor(), in the text of
 * an annotation.
 *
 * The position is along the annotation's text as `ruby-align` set it, and ::GLAYINLINE_Anchor::box is the track that
 * text is in. An annotation broken across lines is answered on the piece that has the place.
 *
 * @param paragraph The paragraph @p layout was made from.
 * @param layout The layout.
 * @param path Which annotation: its index in the paragraph's annotations, then for a nested one its index among that
 * one's children, and so on, as ::GLAYINLINE_LineAnnotation::annotation_index reports them. A merged sibling is named
 * by its own index.
 * @param depth How many indices @p path has, at least 1.
 * @param offset Where it is in that annotation's text.
 * @param box As ::glayinline_layout_anchor(), in that annotation's boxes.
 * @param boxes_before As ::glayinline_layout_anchor(), of that annotation's boxes.
 * @param out Receives the answer. ::GLAYINLINE_Anchor::shown is false where no line has the annotation, and for a ruby
 * that is not shown (auto-hidden or hidden), whose text is not looked into further. Written only on success.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (an emphasis mark among them), ::GLAYINLINE_ERR_OOM.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_annotation_anchor(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, const size_t * path, size_t depth, size_t offset, size_t box,
    size_t boxes_before, GLAYINLINE_Anchor * out);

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
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_range_rects(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t start, size_t end, GLAYINLINE_Rect * out,
    size_t capacity, size_t * count);

/** @brief CSS Inline 3's `inline-sizing`: how the content area of an inline box is sized. */
typedef enum GLAYINLINE_InlineSizing {
  GLAYINLINE_INLINE_SIZING_NORMAL = 0, ///< The text's own ascent and descent, as ::glayinline_layout_range_rects().
  GLAYINLINE_INLINE_SIZING_STRETCH     ///< The box's outer height fills its line box.
} GLAYINLINE_InlineSizing;

/**
 * @brief The content-area rectangles of an inline box over a range of the text, as `inline-sizing` sizes them.
 *
 * With ::GLAYINLINE_INLINE_SIZING_NORMAL this is ::glayinline_layout_range_rects(). With STRETCH the box's over and
 * under margin edges coincide with its line box's, so its content area is the line box less what the caller says lies
 * between each margin edge and the content area (the block-axis margin, border and padding on that side, which the
 * caller owns): @p over_extent on the line-over side (the top of a row; the right of a column, the left for
 * ::GLAYINLINE_WRITING_SIDEWAYS_LR) and @p under_extent on the other. The contents and the line box are not affected. One
 * rectangle per piece on a line, as for a selection; a content area that the extents leave nothing of is zero thick.
 * The extents are ignored for NORMAL, and must be finite and not negative for STRETCH.
 *
 * @param start The first byte of the range. @param end One past the last; not after @p start is empty.
 * @param out Receives the rectangles, or is NULL to count only. @param capacity How many @p out holds.
 * @param count Receives how many there are, which may be more than @p capacity.
 * @return ::GLAYINLINE_OK, ::GLAYINLINE_ERR_INVALID (a bad sizing, an extent not finite or negative, mismatched
 *   inputs) or ::GLAYINLINE_ERR_LIMIT.
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_inline_box_rects(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t start, size_t end, GLAYINLINE_InlineSizing sizing, double over_extent,
    double under_extent, GLAYINLINE_Rect * out, size_t capacity, size_t * count);

/** @brief CSS Text 5's `text-fit` keyword: whether lines are scaled up, down or not. */
typedef enum GLAYINLINE_TextFitMode {
  GLAYINLINE_TEXT_FIT_NONE = 0, ///< No line is scaled: every factor is 1.
  GLAYINLINE_TEXT_FIT_GROW,     ///< Lines are scaled up to the room, never down.
  GLAYINLINE_TEXT_FIT_SHRINK    ///< Lines are scaled down to the room, never up.
} GLAYINLINE_TextFitMode;

/** @brief CSS Text 5's `text-fit` scope keyword. */
typedef enum GLAYINLINE_TextFitScope {
  GLAYINLINE_TEXT_FIT_CONSISTENT = 0, ///< `consistent`, which is also what an omitted keyword means: one factor for every line.
  GLAYINLINE_TEXT_FIT_PER_LINE,       ///< Each line has its own, except the last line and a line that ends at a forced break.
  GLAYINLINE_TEXT_FIT_PER_LINE_ALL    ///< Each line has its own, those two included.
} GLAYINLINE_TextFitScope;

/**
 * @brief The factors CSS Text 5's `text-fit` scales each line's text by, from a layout made without scaling.
 *
 * A line's factor is the ratio that makes its scalable parts exactly fill its line box's inline size: (A + B) / A, where A
 * is the inline size of the scalable parts (the text, but not a space that hangs at the line's end and not an inline
 * object, the `text-autospace` gaps, which are proportional to the font size, and the `letter-spacing` and
 * `word-spacing` a span says are (GLAYINLINE_TextStyle::letter_spacing_scales); other spacing, `text-indent`, and an
 * inline box's padding, border and margin are lengths, and are not) and B the room left in the line,
 * the hanging spaces counted as room, negative where the text overflows. A line with nothing to scale has 1; a line whose
 * fixed parts overflow by more than the scalable ones is scaled to 0. With `consistent` every line has the smallest of those
 * (a blank line or one of only objects is 1, so it keeps the others from growing; the line with no text after a last forced
 * break is no line box, and does not). @p mode then keeps `grow` from
 * shrinking and `shrink` from growing, and @p limit clamps: `grow` to at most it when it is 1 or more, `shrink` to at least it
 * when it is between 0 and 1 (any other value is no limit; 0 is an omitted percentage).
 *
 * This measures; it does not scale. Text fitting comes after wrapping, so the lines stay where they broke: a caller that
 * paints scaled text lays each line of the unscaled layout again at the paragraph's sizes times its factor, as a flow of
 * one line from its start byte to its end byte (::GLAYINLINE_FlowOptions), with `text-align: justify` of that line
 * applied after. The computed `font-size` and so every length in `em` stay as they were, as the specification says, and
 * scaling is off where the room depends on the block position (a float, an initial letter), which is the caller's to know.
 * Measure a layout whose lines are not justified: a justified line has used its room already, and its factor is 1.
 *
 * @param factors Receives one factor per line, or is NULL to count only. @param capacity How many @p factors holds.
 * @param count Receives the number of lines, which may be more than @p capacity.
 * @return ::GLAYINLINE_OK, or ::GLAYINLINE_ERR_INVALID (a bad mode or scope, a limit negative, not a number or infinite,
 *   mismatched inputs).
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_text_fit(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, GLAYINLINE_TextFitMode mode, GLAYINLINE_TextFitScope scope, double limit,
    double * factors, size_t capacity, size_t * count);

/** @brief Where one cluster of a line is seen to be, where that is not where the line put it. */
typedef struct GLAYINLINE_ClusterExtent {
  size_t start;  ///< The cluster's first byte (::GLAYINLINE_PlacedGlyph::cluster): an inline object's, its own.
  double low;    ///< Its smaller coordinate along the line, as ::GLAYINLINE_TextOverflowOptions::low.
  double high;   ///< Its larger: not less than @p low.
} GLAYINLINE_ClusterExtent;

/**
 * @brief The edges of a line's visible area for CSS Overflow 4's `text-overflow`, and the marks asked for there.
 *
 * Coordinates are along the line in the paragraph, as ::GLAYINLINE_LineRun::pos: x in a row, y in a column. @p low is
 * the edge with the smaller coordinate (the left of a row, the top of a column), @p high the other; a caller that
 * scrolls moves them. Which edge a mark goes on is the caller's to say: one `text-overflow` value is the end edge
 * (the high edge of a left-to-right row, the low edge of a right-to-left one), two are line-left and line-right.
 */
typedef struct GLAYINLINE_TextOverflowOptions {
  double low;           ///< The visible area's edge at the smaller coordinate.
  double high;          ///< At the larger: not less than @p low.
  /** Whether content past @p low is marked (`ellipsis` or a string) rather than clipped: false for `clip` and `fade`. */
  bool low_mark;
  /**
   * The mark's length along the line, from laying it out as its own paragraph in the block's style, with the
   * paragraph's direction and `white-space-collapse: collapse` (a forced break in a string collapses whatever the
   * white-space). Finite and not negative; read only with @p low_mark.
   */
  double low_advance;
  bool high_mark;       ///< As @p low_mark, for the high edge.
  double high_advance;  ///< As @p low_advance.
  /**
   * The clusters that are seen somewhere else than the line laid them: a transformed inline object, by its
   * transformed bounds along the line, since CSS Overflow 4 ellipses after graphical transformations. Each replaces
   * that cluster's extent in all of this: whether the content passes an edge, what is hidden, and where a mark
   * goes. NULL and 0 for none.
   */
  const GLAYINLINE_ClusterExtent * extents;
  size_t extent_count;
} GLAYINLINE_TextOverflowOptions;

/** @brief What `text-overflow` does at one edge of a line. */
typedef struct GLAYINLINE_TextOverflowEdge {
  bool overflows;  ///< Whether the line's content passes the edge (a hanging space does not count).
  bool marked;     ///< Whether a mark goes there: the content overflows and a mark was asked for.
  /**
   * With @p marked, where the mark begins along the line (its smaller coordinate): immediately beside the content
   * left visible, on the edge's side. It can lie partly past the edge when there is not room for it, and the caller
   * clips it there, as `text-overflow` says.
   */
  double mark_pos;
} GLAYINLINE_TextOverflowEdge;

/** @brief One cluster `text-overflow` hides: its glyphs in one run of the line. */
typedef struct GLAYINLINE_HiddenCluster {
  size_t run;          ///< The run's index in ::GLAYINLINE_Line::runs.
  size_t first_glyph;  ///< Its first glyph in the run, in visual order.
  /** How many glyphs; 0 for an inline object's run, which is hidden whole. */
  size_t glyph_count;
  size_t start;        ///< The first byte of the text it stands for.
  size_t end;          ///< One past the last.
} GLAYINLINE_HiddenCluster;

/**
 * @brief Where CSS Overflow 4's `text-overflow` marks go on one line, and which clusters it hides, without moving anything.
 *
 * `text-overflow` affects rendering only, so the layout stays as it is: the caller paints the line without the hidden
 * clusters and with each mark at its place, and clips to the edges. A mark is laid out by the caller (see
 * ::GLAYINLINE_TextOverflowOptions::low_advance), and is isolated from the line for bidi, so it is placed as one piece.
 *
 * At an edge with a mark, content that overflows it hides whole clusters, from the edge inward, until what is left fits
 * with the mark: every cluster any part of which lies within the mark's length of the edge, on its inside, or beyond.
 * An inline object is one cluster. The line's first character or object, which is the one at its start edge whatever the order of
 * the text (the specification's example hides the first letter of a Hebrew word that begins a left-to-right line), is clipped
 * rather than hidden. Clusters
 * are the shaper's, which never divide a grapheme cluster and may join a ligature's. The clusters are taken in visual
 * order, so with bidi the text hidden at an edge may be several byte ranges, one entry per cluster. An annotation
 * track or decoration over hidden text is the caller's to leave out, by its byte range.
 *
 * @param line The line's index in @p layout.
 * @param low_edge Receives what happens at the low edge; may be NULL. @param high_edge The high edge; may be NULL.
 * @param hidden Receives the hidden clusters, in run order and then visual order, or is NULL to count only.
 * @param capacity How many @p hidden holds. @param count Receives how many there are, which may be more than @p capacity.
 * @return ::GLAYINLINE_OK, or ::GLAYINLINE_ERR_INVALID (a line not in @p layout, an edge or advance not finite, @p high
 *   below @p low, an advance negative, mismatched inputs).
 */
/**
 * @brief Where CSS Overflow 4's block overflow ellipsis goes on a line: the first step of
 *   ::GLAYINLINE_ParagraphOptions::block_ellipsis_box.
 *
 * On @p line of a layout made without the mark, gives the byte to insert the mark at: at the last soft wrap opportunity
 * at which the line's text from its start and a mark of @p mark_advance together fit the line's room. The spaces
 * before the opportunity that would hang at a line's end are removed before the mark goes in (css-overflow-4), so they
 * are not measured and the byte is before them; in the layout with the mark they hang after it at the line's end.
 * Opportunities that `overflow-wrap` adds and those `nowrap` takes away are not used, nor hyphenation points, and no glyph is cut.
 * When no such opportunity leaves room, what is before the first may be cut between any two typographic character units,
 * whatever forbids a break there (`nowrap`, `word-break`, no-break spaces and joiners), and no hyphen is added; a ligature is one unit.
 * When not one of them fits beside the mark it is the line's start: the
 * mark then stands alone with the strut and every character of the line is displaced. The width is the one the
 * layout with the mark gives that text (the same measure), so its line ends at the same place.
 *
 * @param mark_advance The mark's length along the line, from laying it out on its own; finite and not negative.
 * @param byte Receives the byte to insert the mark at.
 * @return ::GLAYINLINE_OK, or ::GLAYINLINE_ERR_INVALID (a line not in @p layout, a bad advance, mismatched inputs).
 */
GLAYINLINE_API GLAYINLINE_Result glayinline_layout_block_ellipsis_cut(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t line, double mark_advance, size_t * byte);

GLAYINLINE_API GLAYINLINE_Result glayinline_layout_text_overflow(const GLAYINLINE_Paragraph * paragraph,
    const GLAYINLINE_Layout * layout, size_t line, const GLAYINLINE_TextOverflowOptions * options,
    GLAYINLINE_TextOverflowEdge * low_edge, GLAYINLINE_TextOverflowEdge * high_edge, GLAYINLINE_HiddenCluster * hidden,
    size_t capacity, size_t * count);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLAYINLINE_LAYOUT_H
