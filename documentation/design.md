# Design

Line and paragraph layout over shaped text: breaking a paragraph into lines, placing what is on each line, and
the geometry a caller needs to draw it, hit-test it and fit it into something that is not text. This document is
normative for the library; the header `layout.h` is its reference.

## 1. What the library is

The paragraph layout of this library was built inside `font` (its design's section 10) and moved here unchanged in
behaviour when line layout became a library of its own, so that a box layout engine, a vector graphics library that
sets text and a program with no document tree at all share one implementation. Every name was changed with it:
`gfnt_paragraph_*` is `glayinline_paragraph_*`, `GFNT_Paragraph` is `GLAYINLINE_Paragraph`, and so on, with nothing
forwarding from the old names.

It depends on `cutil` (the allocator), `unicode` (bidirectional levels, line and grapheme breaks, scripts, case and
normalisation) and `font`, from which it takes faces and nothing internal: shaping (`gfnt_faces_shape`), a face's
line metrics, units per em, cmap, outlines (for ink) and ligature carets. A fallback face for a character a span's
faces lack comes from a `GFNT_FontProvider`, a type `font` defines (`shape.h`) and answers from a scanned set
(`provider.h`); a caller with its own policy supplies its own.

### 1.1 Mistakes this library exists not to repeat

The numbers are those of `font`'s list, where these began, so that the citations below read the same in both.

| # | The mistake | What it cost | The answer here |
| --- | --- | --- | --- |
| M4 | Line height from whichever metrics table the first platform used | Windows using `usWinAscent`/`usWinDescent`, macOS `hhea`, browsers a compromise; the same font a different height on each | `GFNT_LineMetrics` policy (§2.3), with the documented default following `OS/2` `fsSelection` bit 7 (`USE_TYPO_METRICS`) as the font's own request |
| M5 | Measuring with fractional advances and painting with rounded ones | Every text box whose last glyph is clipped | Measure and paint are one code path, on one grid per paragraph (§2.2, §3). Nothing is rounded between them |
| M8 | Silent substitution: a glyph drawn from a font the caller did not name, with no way to find out | Every fallback chain that "just works" until the wrong glyph ships | Fallback is a provider the caller supplies, and every glyph records the face that answered it (§2.5) |

## 2. Layout

Text layout is in this library: the paragraph, and the mechanisms that let a
line be shared with something that is not text. A constraint-based layout
system needs **min-content and max-content** widths from every piece of text,
both of which require break analysis over shaped runs, so either this library
exposes them or the GUI toolkit grows a second shaper. And the cluster map does
not survive a line boundary someone else drew; that is why inline objects,
per-line constraints and ruby are here as well (decided 2026-10-13, when this was still part of `font`). The
rule is that this library owns what can be computed from text, styles, faces and
geometry the caller passes in, so that a program with no GUI can use it; what
needs a widget tree, a window, markup or the CSS cascade is the caller's.

### 2.1 What is here and what is `cjelly`'s

| # | Thing | Where |
| --- | --- | --- |
| 1 | Shaping | `font`'s shaping, including its script shapers (its design, §9.6) |
| 2 | Run measurement: advance sum, ink extents | `font`'s shaping and this library |
| 3 | Itemisation: by script, direction, style span, and by which face has the glyph | this library, with a caller-supplied fallback provider (§2.8) |
| 4 | Break opportunities: UAX #14 lines, UAX #29 graphemes and words | `unicode`, applied here |
| 5 | Paragraph layout: wrap, stack, justify, align, truncate, tabs | this library; see §2.8 |
| 6 | Inline layout: inline objects, per-line constraints (flow around boxes), ruby and emphasis tracks | this library returns text and geometry; application-specific painting remains with the caller. Resolved text-decoration geometry is available through the paragraph decoration API. |
| 6a | List markers, and what an inline object contains and how it is painted | `cjelly` |
| 7 | Box model: margins, padding, where a float sits, flex, grid, constraints | `cjelly` (its Task 3.1); a float's band reaches this library as a per-line constraint |

### 2.2 The promises

- **Two boxes, always.** The *typographic* box (line count × line height,
  width from advances) answers "how much room do I reserve"; the *ink* box
  (the union of positioned glyph bounds) answers "which pixels get touched".
  They differ for nearly every string. Both are returned, both are named.
- **Measurement without rasterisation.** Layout never touches the scan
  converter. Ink bounds come from outline bounds and strike metrics.
- **Measure and paint are one code path** (M5): the positions layout hands
  the painter are the positions it measured with, on the paragraph's grid
  (§3), unrounded; a painter that snaps to device pixels snaps the positions it
  was given, and measures nothing again.
- **Shape once, break many.** Each item is shaped once, whole, when the
  paragraph is made; a layout at any width cuts lines out of those glyphs and
  never calls the shaper again (hyphens and ellipses aside), which is what makes
  re-breaking at a new width cheap. Where a line break would change the shaping
  (the font's `GFNT_GLYPH_UNSAFE_TO_BREAK` flag on the glyph that begins the next
  line's first unit, `Unit::unsafe_before`), the stretch of units on either side
  of the cut that were shaped together, up to a cut the font calls safe or the
  line's edge, is shaped again as text of its own, in its item's script,
  direction, face, location and features, and the line takes those glyphs and
  their width: an Arabic letter at an emergency break is isolated or final, not
  medial, and a contextual alternate or kerning pair that the break separates is
  not applied (§2.9).

### 2.3 Line metrics

`GFNT_LineMetrics`:

```c
typedef enum {
  GLAYINLINE_LINE_METRICS_DEFAULT = 0, /* OS/2 typo metrics if fsSelection bit 7,
                                    else hhea; the font's own request      */
  GFNT_LINE_METRICS_HHEA,
  GFNT_LINE_METRICS_TYPO,        /* OS/2 sTypoAscender/Descender/LineGap    */
  GFNT_LINE_METRICS_WIN          /* OS/2 usWinAscent/usWinDescent, gap 0    */
} GFNT_LineMetrics;
```

M4. The zero value is the one the font asked for, which is the only default
that is not "whichever platform was written first". A paragraph with runs from
several faces takes the maximum ascent and descent across them per line,
which is CSS's rule and the one users expect.

### 2.4 The paragraph

`GLAYINLINE_Paragraph` is built from UTF-8 text plus a list of style spans (face,
size, variation, features, language, letter-spacing) and paragraph properties
(base direction or `AUTO`, alignment, justification, tab stops, line-break
tailoring per `unicode`'s `GUNI_LineBreakTailoring`, the `GUNI_BreakProvider`
for `SA` scripts, a hyphenation provider). It is itemised and shaped once.
`glayinline_paragraph_layout(width)` produces `GLAYINLINE_Line`s - each a list of
positioned run slices with its own metrics, both boxes, and its logical range.
`glayinline_paragraph_min_content()` and `_max_content()` answer the constraint
system without producing lines.

Justification widens spaces and ideograph gaps, or lengthens Arabic words by
kashida (§2.8), with `JSTF` as a later option; alignment is
start/end/left/right/center with bidi-aware start/end; truncation is an
ellipsis string shaped in the paragraph's own style; tabs are stops or a default
interval.

**The surface at a glance.** Where each capability is described, and what holds it.
Every option is zero-valid, and a zeroed value is the behaviour the library had before
the option was added (`make check-layout-unit-snapshot` compares the unit layouts
field by field with their recorded baseline).

| Capability | API (`layout.h`) | Held to |
| --- | --- | --- |
| Lines, bidi, fallback, ink box, hit testing | `glayinline_paragraph_create()`, `_layout()`, `_min_content()`, `_max_content()`, `glayinline_layout_hit_test()`, `_caret()`, `_range_rects()` | ICU, HarfBuzz, fontTools (`check-oracle-layout`) |
| Vertical writing modes | `writing_mode`, `text_orientation`, a span's own `GLAYINLINE_TextStyle.text_orientation` | Chromium, Pango (`check-oracle-css`, `-pango`, `-orientation`) |
| Line height, baseline shift, strut | `GLAYINLINE_TextStyle.line_height`, `alignment`, `baseline_shift`, `GLAYINLINE_ParagraphOptions.strut` | Chromium (`check-layout-l1`) |
| Indent | `text_indent`, `hanging_indent`, `indent_each_line`, `first_line_is_later` | Chromium, either direction (`check-oracle-css`) |
| Inline objects | a one-character U+FFFC span with `GLAYINLINE_InlineObject` | Chromium, Pango, Firefox (`check-layout-l2`) |
| Flow around boxes | `glayinline_paragraph_layout_flow()`, `GLAYINLINE_LineConstraint`, `GLAYINLINE_Exclusions` | Chromium (`check-layout-l3`, `check-oracle-flow`) |
| Columns | `glayinline_paragraph_layout_columns()` | Chromium (`check-layout-l3b`) |
| Ruby and emphasis marks | `GLAYINLINE_ParagraphOptions.annotations`, `GLAYINLINE_Annotation` | Chromium, Firefox (`check-layout-l4`) |
| Decoration geometry | `glayinline_paragraph_decoration_layout()` | Chromium (`check-oracle-css`) |
| `font-size-adjust`, per face | `GLAYINLINE_TextStyle.size_adjust`; `GLAYINLINE_LineRun.size` | Chromium and Firefox, one face (`check-oracle-css`); per face, the specification and Firefox (unit tests, §2.8) |
| Locations of variable faces, per face | `GLAYINLINE_TextStyle.variation`, `face_variations`; `GLAYINLINE_LineRun.variation` | `font`'s shaping and metrics at the same locations (unit tests, §2.8) |
| Shaping features, per face | `GLAYINLINE_TextStyle.face_features`, `face_feature_counts` | the specification (`@font-feature-values` is per family); unit tests |
| Capitals and positions, and their synthesis | `GLAYINLINE_TextStyle.caps`, `position`, `forbid_synthesis` | `font`'s shaping of the same text (unit tests; the synthesis is `font`'s, §2.8) |
| Text properties | `white_space_collapse`, `no_wrap`, `word_break`, `overflow_wrap`, `line_break`, `text_align_last`, `text_wrap_style`, `text_autospace`, `text_spacing_trim`, `GLAYINLINE_TextStyle.word_spacing`, `letter_spacing` (negative ones too), `text_transform` | Chromium and Firefox (`check-oracle-css`) |
| Justification, kashida | `justify`, `space_share`, `justify_last` | Chromium; the Chromium patch's screenshots (`check-oracle-kashida`) |
| Japanese phrase breaking | `GLAYINLINE_WORD_BREAK_AUTO_PHRASE`, `content_language` | Chromium, with a first-party model; a partial match (below) |

### 2.5 Itemisation and fallback

A paragraph is split by style span, then by script (`unicode`'s script runs,
with `Common` and `Inherited` merged into their neighbours; Hiragana and Katakana are one script here, as the shaper has it,
and a character of no script that carries marks takes the marks' script), then by bidi level
(`unicode`'s UAX #9), then by **face**: for each glyph the span's face cannot
map, the `GFNT_FontProvider` (`font`'s `shape.h`) is asked for one that can, given the
codepoint, script, language and the span's first face (whose style a fallback
matches), and the run is split at face boundaries. The
provider is a vtable the caller supplies; discovery, when it exists, ships one over a `GFNT_FontSet`
(`font`'s design, §11), and a caller with its own policy supplies its own. **Every glyph records
its face**, and a run whose face is not the span's is flagged - M8 - so that
"why did that glyph look wrong" has an answer.

### 2.6 Hit testing

Both directions, which is what the cluster map is for: a logical byte range to
a **list** of rectangles (several, once bidi puts one logical range in two
visual places); and a point to a byte offset plus a caret affinity (which side
of a direction boundary the caret belongs on). Caret positions inside a
ligature use `GDEF`'s ligature caret list when the font has one and even
division when it does not.

A layout holds each glyph once, in the caller's units (`GLAYINLINE_Layout::lines`). The queries work on the engine's
26.6 grid, so a call gets the glyphs of the runs it reads back from the public ones, into memory of its own: a run keeps how far the public
places are from the grid, and, where a glyph differs by whole steps (a justified or a parted line), those steps
(`src/layout/kept_glyphs.c`). A query can therefore answer `GLAYINLINE_ERR_OOM`.

### 2.8 What is built

`layout.h`, tier 3 over the shaper. `glayinline_paragraph_create()` decodes the UTF-8
(an ill-formed sequence is one U+FFFD), runs UAX #9 over it once, and cuts it
into items at script edges (`guni_script_items`), level changes and the edges of spans
that differ in an input of the shaper (the face list and its locations, the size,
`font-size-adjust`, language, capitals, position, features that cover a span only in part,
the weight, width and slant asked of them (`requested_weight` and its two fellows: a face made bold or oblique, or one face for several weights, is shaped apart as two faces are, as both browsers do),
and an inline object) or in `vertical-align`, and at the inline box edges CSS Text 3 names
(#boundary-shaping: one with a margin, border or padding that is not zero, and both of a box whose
`vertical-align` is not the initial value); each item is shaped with its span's face list by
`gfnt_faces_shape()`, which is given the text beside the item (`glayinline_lay_shape_beside()`): letters that join keep
their forms across a change of size, face or anything else that only divides the text, and not across an edge where
CSS Text 3 breaks shaping (`LI_Paragraph::apart`: the box edges above, an isolate's, and a change of orientation). Spans that differ only in what the shaper does not read
(letter-spacing, word-spacing, line-height, the line-metrics policy) are
shaped together, so kerning, ligatures and joining carry across the edge, as CSS Text 3
asks; the shaped runs are then cut at the span edges, each part taking its own span's
metrics and spacing. A glyph that covers characters of two spans (a ligature) stays with
the span it starts in. The result is kept as *units* - the glyphs of one cluster
with the code points they stand for, in logical order, already scaled to the paragraph's grid (§3) -
so `glayinline_paragraph_layout(width)` is a pass over units and never calls the
shaper again. It breaks greedily at the UAX #14 opportunities (`unicode`'s
`guni_break_all_codepoints`) and at newline characters; a stretch with no
opportunity overflows. Trailing spaces hang (U+0020 and U+3000, as Chromium 154 and Firefox 153.4 do; an em, en or thin space does not, nor a no-break one; `GLAYINLINE_LineRun::hanging` marks the run): they are placed, and not counted in
the line's width. A collapsible space there is removed, and placed with no advance; U+3000 is not collapsible and keeps its own. Before a forced
break, and at the text's end, which is one, `pre-wrap` spaces hang conditionally (CSS Text 3 8.1): only as far as they do not
fit. Those that fit count in the line's extent and alignment and in the max-content width, not in the min-content width,
and justification does not widen them (Chromium and Firefox agree on each). An annotation's text is set apart from
the line it belongs to, and its end is no such break. Each line's units are cut into slices of one face and one
level, ordered by rule L2, and placed; the trailing spaces take the paragraph's
level (rule L1). Alignment is start/end/left/right/centre; a line wider than its
box overflows toward the end side. A line's ascent and descent are the greatest
of its faces' (per-span metrics policy), its height adds the greatest line gap,
split half above and half below the glyphs. Every placed glyph carries its byte
offset in the text, the pen position and the draw position, and its advance in three parts: its own
(`natural_advance`, the shaper's, or a tab's way to its stop, and 0 for a space collapsed at a line's
end), and what the layout added before it (`space_before`, justification's room) and after it
(`space_after`: letter- and word-spacing, `text-autospace`, a `text-spacing-trim` or ruby reduction,
justification's room), so a caller that places glyphs itself, along a path or by its own spacing, has
each glyph's own width apart from the line's. Each run likewise says what it was set with: its face and
that face's place in the list, its location (`variation`), its size (`size`, the span's or
`font-size-adjust`'s), its face's `ascent` and `descent` at that size (an inline object's own), and
its synthetic scales, so the box a decoration or a cell of the run stands in is the run's, not the
line's. Each run records
which face of the span's list shaped it, and flags a fallback face (M8).

No line breaks before a forced break (UAX #14, LB6), whatever `white-space: break-spaces`, `overflow-wrap`, a soft hyphen or an
object before it would allow: the break ends the line of what is before it, also where that overflows. Chromium 159 and Firefox 162
agree.

**Line-height and baseline alignment (L1).** `GLAYINLINE_TextStyle.line_height` is
zero-default `normal` (the legacy metrics path), a nonnegative multiple
of the style's font size, or a nonnegative length. The used height is exact, or on
the grid of `GLAYINLINE_LineHeight.step`: a length at its nearest step, and a
multiple of the size at its nearest step, rounded down to one
(`glayinline_line_height_used()`; Chromium's, in steps of 1/64 device px). Explicit
values form a per-run inline box centered around its baseline; half-leading is
split above and below, including negative half-leading when the requested
height is below the face metrics. The over half is the whole CSS pixels at or
below it (§3), a negative one too, to match Chromium; the rest of the leading is below the box. A face's ascent,
descent and line gap are exact, or each at its nearest step of
`GLAYINLINE_TextStyle.metrics_step` (§3). CSS `vertical-align` is two fields that
both apply: `alignment` (baseline, text-top, text-bottom or middle) places the
box, and `baseline_shift` (none, sub, super, a signed length, a signed
percentage of that style's computed line-height, top or bottom) moves it from
there. `top` and `bottom` are against the line box, and the alignment is then not
used. Positive lengths and percentages raise horizontal text. The line box is the union of shifted inline boxes;
top/bottom runs align to the final line-box edges. `GLAYINLINE_ParagraphOptions.strut`
is off by default. When enabled, the root style contributes its inline box to every
line, including empty lines: `GLAYINLINE_ParagraphOptions.strut_style` when given (a root
element whose own text is not the first span, or has none), else the first span's. In vertical
writing the same shifts affect the cross axis and line thickness. This API takes
resolved values and does not parse CSS or perform cascade. Sub/super and
font-relative alignment follow Chromium measurements for the bundled oracle
font; other fonts may differ because those offsets are not fully specified by
CSS 2.1.

`glayinline_paragraph_min_content()` is the widest unbreakable stretch and
`_max_content()` the widest line when only newlines break; no line of any layout
is wider than the larger of the width and the min-content, or than the max. Hit
testing is built from the *boxes* of a line, one per grapheme in visual order:
`glayinline_layout_hit_test()` gives the nearer edge of the character under a point as
a byte offset with an affinity, `glayinline_layout_caret()` returns the point for an
offset and affinity (a soft break and a direction boundary each have two places
for one offset), and `glayinline_layout_range_rects()` gives the selection rectangles,
merging those that touch, so right-to-left text inside left-to-right gives
several. A cluster of several graphemes (a ligature) is divided at the font's
`GDEF` carets when it lists one fewer than the graphemes, and evenly otherwise.
A newline is not a box, so nothing lands after one.

**Out-of-flow boxes.** `glayinline_layout_anchor()` says where an absolutely positioned box, or a float, is met: its
line, the point along it and the direction there. The box is named by a byte offset and the inline box holding it,
and is not put in the text, so nothing a paragraph does to its text sees it. An inline object could not serve: two
spaces around one stay two, and its U+FFFC takes part in bidirectional resolution and cuts shaping. The rules are
what Chromium 156 does, and what its inline box of no width and Firefox 158's do. Firefox 158 differs in one case:
it moves an out-of-flow box that follows a space down with a next word that does not fit, though not its own empty
inline box. Floats, which take room on the line they are met on, are placed in one pass while the lines are laid (2.11,
"Anchors").

An empty inline box is no text's, so a byte offset does not say whether its edges come before the box or after it:
the caller also says how many of the paragraph's boxes begin before the box in the document. In a ruby annotation's
text the question is `glayinline_layout_annotation_anchor()`, asked of the text as `ruby-align` set it, so it is
answered from the line's annotation record. Under `space-around` a box at either end of the text is at that end of the
column, as in Chromium 156 and Firefox 158. Under the other values the browsers differ there and Firefox is followed:
the box stays with the text, where Chromium puts it at the end of the column. A box that follows an empty box at a
space where a line is broken begins the next line.

An empty box where a line may wrap is on the line before, in Chromium 159 and Firefox 162 both; one that holds an
absolutely positioned box is on the next, with the empty boxes in it and after it there (`holds_positioned`). CSS Text 3
says only that neither makes a wrap opportunity (5.1), not which side of one they are on, so the browsers are followed.
At a break inside a word Firefox keeps it on the line before, and Chromium's one rule is used. A box around the empty one
that ends before the text that follows goes on with it, as in both browsers (`BoxGoing`): it has no end edge on the
line its text ends on, and at the start of the next a piece of its own with the empty box and that edge, and with
`clone` its start edge too. On one line with that text nothing of this shows. Its end is so in two places, and the
widths say which: a unit's `line_trail` takes off what a line that ends there is without, and its `line_lead` has what
a line that starts there gets. Where a space follows the empty box, or the box around it, the browsers differ, and
Chromium is followed: the box goes on.

A paragraph can have as many out-of-flow boxes on a line as it has characters, so `glayinline_layout_anchors()` answers
for many at once: the line's characters are put in the order they end in and its empty boxes in the document's, with
running sums of their edges, once a line, and each box is then found by bisection.

**Inline objects (L2).** A span may carry `GLAYINLINE_TextStyle.inline_object` only
when it covers exactly one U+FFFC. The descriptor is caller-owned for the life
of the paragraph and supplies an along-line advance, ascent, descent, alignment,
optional break opportunities, and a caller identity. Layout treats the marker
as one unbreakable unit and emits one `GFNT_GLYPH_NONE` placed glyph in a run
with a NULL face; `GLAYINLINE_LineRun.object` returns the identity. The object's
pixels are caller-painted and do not contribute to `GLAYINLINE_Layout.ink`. Its
advance participates in wrapping, content sizing and selection geometry. A
marker without a descriptor keeps the ordinary character path. Negative
dimensions, an invalid alignment, or a descriptor on any other span range is
rejected when the paragraph is created. Descriptor storage and identity remain
owned by the caller and must outlive the paragraph and layouts.

**Per-line flow constraints (L3).** `glayinline_paragraph_layout_flow()` asks a caller
for one along-line band at each line's block position. It first asks with a
zero height, breaks and measures the line, then asks again with that height;
when the band changes it rebreaks until the band is stable or the bounded
callback budget returns `GLAYINLINE_ERR_LIMIT`. A later `next_top` lets a caller move
an unbreakable stretch below an exclusion; with no later band the stretch
overflows to guarantee progress. In `glayinline_paragraph_layout_boxes()` a caller whose room is another at every
position gives `GLAYINLINE_FlowOptions::lower` instead of a hint: it is told what the piece needs and
answers where that fits, so that a search costs one call. There a piece that makes the box taller and then has no
room leaves it, and the box is asked for at the height of what stays; where the piece would come back for ever, the
line keeps the room of the greatest height asked for. `GLAYINLINE_FlowOptions::snap` moves the box on once its room is settled: it is told the
box's height and where its dominant baseline is, and a place below the one it was told is asked for as any other, with the
line broken again in the room there, until it answers with the place it is given. CSS Line Grid's snapped lines are laid
out so. Each line retains its own start and width for
alignment, justification, boxes and hit testing. A whole-width callback keeps
the legacy geometry. `text_indent` and `hanging_indent` adjust, from the start edge (the right one
in a right-to-left paragraph), the first line or
the later lines (with `indent_each_line`, CSS's `each-line`: the first line and each line after a forced
break, or the others with `hanging_indent`; Chromium 154 and Firefox 153.4 agree on all four
combinations), and `tabs_from_container` chooses the tab-stop origin. Negative
band starts are allowed, widths are nonnegative, and the band end must fit the
paragraph's range (§3). The callback owns its geometry and remains independent
of any GUI or markup system.

`GLAYINLINE_Exclusions` supplies a ready callback context for one-sided rectangular,
circular and polygonal exclusions. Its caller-owned array describes paragraph
coordinates, nonnegative margins and whether text stays to the left or right;
polygon points and the array must remain alive during layout. The band is the
intersection across the complete line height, and `next_top` moves an
unbreakable line past the active exclusions. Polygon margins conservatively
expand the clipped horizontal extent. The arithmetic is exact integer arithmetic,
the same on every target and with nothing from libm (the shape family's AD-22): a
circle's edge at a line is the ceiling of an integer square root (computed with
no division and no float), and a polygon edge's crossing of a scan line is the
floor and the ceiling of a rational whose numerator is under 2^64, taken by an
unsigned division. Until the change that made it so, the code used `long double`
(a 64-bit mantissa on x87, 113 bits on aarch64 Linux, 53 on MSVC) and `sqrtl`,
`floorl` and `ceill`; every answer on x86-64 was unchanged by the move (the 59
boundary cases of `tests/exclusion_cases.h` and 400,000 random ones were
compared), and a boundary that a `long double` of 53 bits could round the other
way is now exact.

When several active exclusions narrow a band, `next_top` is the nearest block
edge at which the returned band can change; layout asks again there and can
continue clearing until the line fits.

`glayinline_paragraph_layout_columns()` lays out one multicol row. It uses complete
line boxes as break points, applies the CSS initial `orphans` and `widows`
values of two, and defaults to balanced filling (`column-fill: balance`);
`GLAYINLINE_COLUMN_FILL_AUTO` fills the supplied columns in order. A line taller
than an empty column overflows by default to guarantee progress, as CSS
Fragmentation requires when no lower break point can make progress. Callers
may select `GLAYINLINE_COLUMN_OVERFLOW_ERROR` to reject an over-tall line only when
that line would be placed. If a break cannot satisfy both configured orphan
and widow counts, the layout preserves the orphan count and lets the widow
count yield, matching Chromium's 3/1 split for four lines with `orphans: 3` and
`widows: 2`. The result identifies each column's line range and
the byte offset where any remaining text can resume. A `max_lines` paragraph
is accepted unless layout actually truncates it; a truncated paragraph cannot
provide an unambiguous continuation offset.
In vertical writing, fragment columns progress down the inline axis. Each
fragment restarts its block-axis line positions at the right edge for
`vertical-rl` or at the left edge for `vertical-lr`. Horizontal RTL changes
the direction in which columns advance across x; vertical writing keeps column
advancement down y and uses the writing mode to place each fragment's lines.
The L3b Chromium oracle checks forced line positions in both vertical modes,
including the block-axis reset at each fragment boundary. Its balance cases
include unequal 10px and 30px lines and a discriminating 40/10/10/10px case.
The latter requires a 1/3 partition (40px and 30px column extents), distinguishing
minimax balancing from a 2/2 split by line count.

Justification (`GLAYINLINE_ALIGN_JUSTIFY`) widens the spaces of a line, sharing the
slack out in whole steps of the paragraph's grid (§3); a line that ends a paragraph or a newline, a
truncated one, one with no space but a hanging one, and every line of an
unbounded layout are start-aligned instead. Truncation is `max_lines` plus an
`ellipsis` string (at most 8 characters, copied): when text is left over past the
last line, or that line overflows a bounded width, units are dropped from its
end until the mark, shaped in the style of the text it follows with that span's
first face, fits; with no string the lines are only counted. `overflow_ellipsis` (`text-overflow: ellipsis`) does the same to every
line that overflows a bounded width, not only the last one allowed; a cut line's `end` is then short of the next
line's `start`, the bytes between being the ones that were cut. It needs a width and a mark, and combines with `max_lines`. The mark is a
`GLAYINLINE_LineRun` with `ellipsis` set, stands for no bytes and is not a box for hit
testing.

CSS Overflow 4's block overflow ellipsis (`block-ellipsis` under `line-clamp`) is content, "an anonymous inline whose
parent is the block container's root inline box", so it is laid out as content in two steps. The caller lays the
paragraph out without it, as `stable`; `glayinline_layout_block_ellipsis_cut()` gives the byte on the clamp line where
the mark goes: at the last soft wrap opportunity (not one `overflow-wrap` adds or `nowrap` removes, not a hyphenation
point), or before the forced break that ends the line (the end of its content), at which the text from the line's
start and the mark fit the line's room. When none leaves room, what is before the first is cut between any two
grapheme clusters, whatever forbids a break there (`nowrap`, `word-break`, no-break spaces, word joiners), with no
hyphen; a ligature is not divided. The line's start is the cut only when not one character fits beside the mark. The text before a mark inside a word is shaped with the letters
the mark displaced after it, up to 32 of them, whose glyphs are then left out ("shaping characters are still shaped as if the word were
not broken"): a letter keeps its joined form and its kerning, and so the width the cut measured. The displaced letters are shaped on their own.
The spaces before the opportunity that would hang are removed before insertion (the specification applies white space
phase II first, and removes the spaces "at the end of the line that would hang"), so they are not measured and the mark
goes before them; laid out again they follow the mark and hang at the line's end, which is how they are removed (a
`break-spaces` space does not hang, so it is content, measured, and before the mark). The caller inserts the mark's text there as an isolated
box in the root's style (its isolate is put at the paragraph's embedding level, so the mark ends the line's text in the
paragraph's direction even inside a word or an embedding of the other) and lays out again with `block_ellipsis_box` and `block_ellipsis_line_start`: lines before end
where they did (a line with room for the mark does not take it), the clamp line ends after the box and the hanging
spaces after it, and after the forced break that ended it if there was one (otherwise not a forced break: it is
justified, and is not the last line for `text-align-last`), and what the mark displaced and the rest follow as ordinary
lines, reported, for `continue: collapse`. The mark may land inside a ruby base, whose range the caller then gives
round it: the mark is not of the base. It takes none of the base's width or ruby-align room and no share of its
annotations' division, which is as without the mark, and on its line the annotation stands over the base's text
before it; the annotation's pieces after it are on the lines the clamp drops. White space, hanging, justification, initial letters
and `text-fit` then treat the mark as the content it is. The cut measures the text as the breaker does, so the marked
line holds what the cut measured (`LayoutBlockEllipsis`). Lines under a block ellipsis are broken as `stable`; with
`balance`, the kept lines through the one that holds the mark are then rebalanced, as css-overflow-4 says, each
forced-break group on its own (at most ten lines, as balance is), the mark measured as content of the last; the line
that holds the mark ends where it did, and a balance that would move the mark's line start past the mark is not
taken. The number of lines does not change. Lines of mixed sizes can make a line box taller than it was;
such a balance is taken only in a flow of boxes with `balance_heights` and nothing anchored in its text, which is laid
a second time with the balanced line ends, so that what follows is placed from the new heights and the caller's search
for the clamp point sees them, as the specification asks where rebalancing makes the content taller. A clamp with no mark
(`block-ellipsis: no-ellipsis`) is `clamp_end`, the byte it cuts at: the lines are broken as `stable` and end by it,
one at it, and with `balance` the lines kept are rebalanced the same way, the text after wrapping on the lines after
(`LayoutClamp`).

`overflow_ellipsis` cuts the line, so it changes layout. CSS Overflow 4 says `text-overflow` affects rendering only,
and `glayinline_layout_text_overflow()` is that form: on a finished layout, given a line, the visible area's two edges
along it (which a scroller moves) and, for each edge, whether a mark goes there and its length (the caller lays the
mark out as its own isolated paragraph in the block's style), it reports whether the content overflows each edge,
where each mark begins, and the clusters hidden to make room, as run and glyph ranges with their bytes. Whole clusters
are hidden from the edge inward, an inline object counting as one; the line's first character or object, which is the one at
its start edge and not the first of the text (the specification's bidi example, and both pinned browsers), is clipped
rather than hidden; a mark with no room still goes beside what is left, and the caller clips it. A cluster seen elsewhere than the line laid it, as a transformed inline object is, is judged by the extent the caller gives it (`extents`). Nothing moves, so hit
testing, carets and selection are the unelided line's, as the specification asks (`LayoutTextOverflow`).

**Inline boxes.** `GLAYINLINE_ParagraphOptions.boxes` is the tree of inline elements, flat in document order, each over
whole spans. The spans style their glyphs; a box gives its strut, counted on every line that holds some of its content
(or of a descendant's), and its alignment and baseline shift, measured against its parent's strut and carried by all
inside it. A box shifted to `top` or `bottom` moves as one with its subtree, against the line box, by what of that subtree
the line holds, a box in it that holds only another `top` or `bottom` box included. A box also has the inline edges,
sliced or cloned. A box with no text counts too (below).

**Depth.** The library takes any depth of boxes, and its cost grows with the number of boxes plus the text, not with
their product: what a unit or a line needs of the boxes around it is gathered when the paragraph is made, and a line's
pieces and edges are made by walking only the boxes that differ from one thing along it to the next. Three cases still
walk every box, per stretch of text: a box centered in the line that is taller than the rest of it, boxes that bidi
reordering divides, and what hangs at a line's end, each at most once for each place where the walk changes. A caller
that takes untrusted documents should still bound the number of boxes.

**The line height quirks.** Four switches let a caller give the Quirks Mode Standard's line height calculation quirk
(section 3.3), in rows and in columns alike; which boxes it applies to is the caller's to decide.
`GLAYINLINE_ParagraphOptions.removed_space_no_height` makes collapsible white space removed at a line's start or end
(before a forced break included) add nothing to the line's height, neither its own nor its boxes' struts, so only
characters that stay on the line count. `GLAYINLINE_InlineObject.no_line_height` is an object that is placed but takes
no part in the height of its line, nor makes its boxes' struts count there (an empty inline box the quirk sets aside).
`GLAYINLINE_InlineBox.no_strut` is a box whose strut never counts but whose alignment and shift are kept for what it
holds: one the quirk sets aside but `vertical-align` moves, which leaving out of the tree would lose. Aligned to the
line's top or bottom, such a box is aligned by its content alone, or by its baseline where it holds nothing on the line.
`GLAYINLINE_ParagraphOptions.lone_break_height` counts a forced break only where the inline box it is directly in holds
nothing else on the line that counts, so that a `<br>` after a word does not stretch the line by its own line height, and one
alone on a line gives the line its height.
A line on which nothing has a height has none (and only what `strut` and its empty boxes give it).

**Lines in multiples of a step.** `GLAYINLINE_ParagraphOptions.line_height_step` is CSS Rhythmic Sizing 1's
`line-height-step`: a line box's height, with its ruby and emphasis marks, is rounded up to a multiple of it. The text has
the added space "assuming that there is an inline-level box that has adjusted A' and D' in the line box", so it is put half
over and half under before anything is aligned to the line box, and what `vertical-align` puts at the line's top or bottom
is at the edges of the taller line, less what marks add. The rounding comes last in measuring a line, so line breaking, a flow's question for
room and the stacking of lines all see the rounded height. Lines that share a line box, in segments beside one another,
are rounded once, over the tallest of them. Annotations are lines of their own that the step does not reach. A line of no
height is a multiple already.

**White space per box.** A box with `has_white_space` has its own `white-space-collapse` and `text-wrap-mode`; the
others inherit, from the paragraph options at the root. Each character is collapsed, converted, kept or hung as its own
box says. A run of collapsible white space crosses box boundaries and leaves one space, the first (CSS Text 3 section
4.1.1); none is left after a break that any box kept. Where lines may break follows section 5.1: after a space, the box
that holds the space decides whether to wrap; between two other characters, their nearest common ancestor does.
Whether a word may be cut, by `word-break: break-all` or to stop an overflow, is asked of the box holding the
character before the cut (CSS Text leaves it undefined at a box's edge; as Chromium). `break-all` alone adds no
break where no two letters meet, even to stop an overflow.
A segment break that is kept ends its line and has no advance, in the glyph, the run and any box piece. Firefox 153 does as the section says. Chromium 154 differs where a `nowrap` paragraph holds a box that wraps: it also
breaks at the space after the box. Annotation text takes the paragraph options' pair, not its base's.

**Collapsed white space and shaping.** White space is collapsed before the text is shaped, as CSS Text 3 section 4.1.1
orders it: the font is given the text without the removed characters, so the space that stays of several kerns with the
letter after them, two ideographs that a removed segment break stood between are neighbours, for `text-autospace` and `text-spacing-trim`
as well, and a ligature forms across discarded white space. Offsets stay the source text's. Each removed character is a cluster of its own, with the space
glyph of the run around it and no advance, so it can be named by an offset, selected and hit as before; one inside a
ligature is part of it and takes no share of its width. Where a line ends at a removed character, the edge of the line is
shaped again as it is between the two characters it stood between. A removed character does not end a run of upright or
sideways text, and is no justification opportunity. The cost is one more pass over an item that has a removed character.
Two bounds: an item whose removed character would fall to a face with no U+0020, in a list where another face has one,
is shaped with its white space in place; and a removed character still separates what `text-spacing-trim` and the
bidirectional algorithm see as adjacent.

**Annotation tracks (L4, implemented subset).** `GLAYINLINE_ParagraphOptions.annotations` accepts
UTF-8 byte ranges for ruby text and emphasis marks. Ruby text is shaped once in
its own style, can keep its base range indivisible with `group_break`, and is
placed against the rendered line. A mark stands against the content area of the
text it marks: ruby tracks on one base stack outward in the order given, and an
emphasis mark stands outside any ruby on the same side. Emphasis may cross a ruby's base edges (marks over four
characters, ruby over two of them); annotations of one kind still nest only by coinciding. As css-text-decor-4 says,
the marks stand outside an empty or hidden ruby too: a hidden one under marks on its side is kept as an empty ruby,
which takes no room along the line and joins nothing (`LayoutRubyEmphasis`). A line grows by the furthest any
mark needs on each side; marked ranges beside each other do not add up. Ruby follows CSS Ruby 1 section 3.6: the line
grows only when it is shorter than the distance from the far side of the ruby over a base
to the far side of the ruby under it (or of the base, on a side without), so that lines
with equal ruby do not overlap. What the ruby may stand in on its own side is what the line leaves past all of its
content on the other: text beside the base (a base moved by `vertical-align`, ruby under another base) fills what the
base leaves there, and a ruby standing in that room would cross the line beside it. Emphasis marks follow the same rule, as CSS Text Decoration 4
says their effect on line height is that of ruby text. Where the line height is below the content area, the base
stands past the line on the other side too, and lines alike would overlap by that as well: the line grows by it, so
that it is as tall as the base and its marks together (a mark of height R over a half-leading h grows the line by
R - 2h, h negative included). The leading is added on the marks' side, which the text leaves as "the appropriate
side(s)"; on both sides when there are marks on both. A ruby can therefore stand outside its own line box, in
the spare half-leading of the line before or after, and above the first line of a
paragraph. What the marks added to a line is reported (`GLAYINLINE_Line::annotation_over`, `annotation_under`), for a caller
that places something by the line as it is without them, as CSS Inline 3 places an initial letter (`LayoutRubyLine`). With ruby on one side this agrees with Firefox 153; with ruby on both sides
Firefox lets each use the whole of the leading, so that equal lines overlap, and Chromium
154 grows the line earlier than either. Over/under tracks contribute to line metrics and
emit `GLAYINLINE_LineAnnotation` runs and boxes in the paragraph coordinate frame.

How far a ruby stands from its base depends on which box each is measured by. By default the base reaches the edge of its
face's content area (its ascent and descent) and the annotation's line is that content area plus the leading of its own
`line-height`. In CSS Ruby 1 `line-height` "does not apply" to ruby annotations or their containers (so the `line-height: 1`
its sample style sheet gives `rt` and `rtc` does nothing), and the containers hold their contents' margin boxes and are stacked
"without any intervening space". How high a font makes those boxes is left open (CSS Inline 3, `inline-sizing: normal`: "this
specification does not specify how"), and both browsers hold a ruby's to the em box.
`GLAYINLINE_ParagraphOptions::ruby_em_leading` does the same, for the annotation and for its base: where a face's ascent and
descent add up to more than the font size, what is over is taken half from each; where they add up to less, nothing is
added. An annotation of one face and size then stands one em from its base's baseline, over or under, or nearer where the
face is shorter than the em; with Lato, whose hhea ascent and descent are 1.2 em, the default puts it about a sixth of an em
further out. Firefox 162 does exactly this on every face measured (Lato, Liberation Sans and Mono, and three test faces, one
half an em high and one with no descent, at sizes from 30 to 120 and with the base's and the annotation's sizes unlike),
the face's metrics being its typographic ones where it sets USE_TYPO_METRICS and its hhea ones where it does not. (Firefox 158
raised a shorter face to the em as well.) Chromium 159 agrees on the faces that add up to the em or less, and on a taller one
its two distances, over and under, add up to the em too, but it divides what is over in another way (at 120 px Lato's
annotation of a quarter the size stands 103 over, where Firefox's stands 110); there the option follows Firefox.
Nested descriptors are copied and emitted recursively, including on breakable
ruby. A forced break inside a base breaks the ruby there whether or not the base is otherwise kept
whole (`group_break`): css-ruby-1 lets ruby break within a base wherever the base text allows, with its annotations in
parallel, and a forced break always allows it. A forced break inside annotation text is, whatever its white-space, made
a collapsible segment break on its own (css-ruby-1 "Suppress line breaks"): a second one straight after it is removed
and the first is a space or nothing by `glayinline_segment_break_removed()`; the white space around it is kept or
collapsed as its white-space says (`LayoutRubyBreak`). css-ruby-1 "Breaking Within Bases" allows a line to break
within a base only where each annotation over it has a soft wrap opportunity within it (none in an inter-character
one), so a base whose annotations cannot be broken is broken only at its forced breaks. Where a base is broken, each
annotation over it is divided at the soft wrap opportunity in it, or its start or end, nearest to the same share of its
text as the base's code points before the break, the later of two as near: the pieces are about in proportion, as the
specification recommends, and annotation text with no opportunity stays whole, on the first piece. An annotation
may have its own `white-space-collapse` and `text-wrap-mode` (`has_white_space`, its `rt`'s): its text is collapsed as
its own says, and one that does not wrap has no soft wrap opportunity, so it is never divided. Each piece of a base
is on a line of its own, a ruby by itself (`ruby_pieces.c`, `RubyPieces`): it is widened to its widest piece of the
annotations, by their `ruby-align` over that piece, as a whole base is to its widest annotation; it hangs over nothing
beside it, though a whole base may (layout's case: `<rb>XX<br>YY</rb><rt>pppppppp</rt>`). The spaces that
hang at the line's end are in neither the piece of the base nor the pieces of the annotations; an annotation is over the
rest. The room of a whole base is in its units'
widths from the start, and the room of a piece is known only with both ends of its line, so where a line is broken or
measured the units' own rooms are taken off and the piece's put on; min-content is that of the pieces, as it is of words.
The breaker cannot stop at the first place in a base that does not fit, since the base may fit whole where a piece of it
with a long word over it does not: it takes the last place that fits, until the base alone is too wide. In a base an
overflow-wrap break is never before a space, whose share of the annotation would go to the next line. The repeated edges
of a box with cloned decorations that a line divides are not counted in the width of the piece they are in. A fragment assigned no annotation text has no ruby track. Nested
ranges are clipped to the fragment and a nested ruby whose reading text maps to
no codepoints on that fragment is also omitted. A point hit on a
top-level track maps to an edge of its base range; range rectangles cover selected
base text and exclude annotation text, matching DOM Range selection geometry.
Ruby and emphasis marks stand by the first face of their base's style, whatever face a character falls to, so that the marks of one
text are in one row (`LayoutAnnotation`); no text says it, and both browsers do so.
A mark is centered on its character without the letter spacing after it, as in both browsers; the room that justification adds between
characters counts (Chromium has the mark over half of it, Firefox over none).
Preset emphasis marks
are emitted per eligible cluster, with defaults selected from each cluster's
script and writing mode. A cluster is eligible as CSS Text Decoration 4's
`text-emphasis-style` says (`glayinline_emphasis_marks_unit`, public so that a caller
that draws its own marks decides the same way): not a separator on its own,
not punctuation that does not NFKD-normalize to one of the symbols the section
lists, not a control, format or unassigned character. That is the initial
`text-emphasis-skip`; an annotation's `emphasis_skip` gives any other
(`spaces`, `punctuation`, `symbols`, `narrow`, combined;
`glayinline_emphasis_marks_unit_skipping`). The line's mark records are counted
by the same predicate that places them.
`merge=true` concatenates consecutive adjacent ruby siblings when both records
request merging and have identical style, position, alignment,
overhang, and group-breaking descriptors. One with no such neighbor merges with nothing and is shown, hiding being disabled. A merged run is aligned by the annotation container's `ruby-align` and `text-justify` (`has_merged_align`,
`has_merged_text_justify`) where a sibling gives its own, which css-ruby-1 3.1.1 says are ignored when merged. The nested rubies and emphasis marks of merged siblings stay over the same text, and on the same boxes, of the joined one.
Where a forced break divides a base, that base's own text alone is divided with it, or stays whole with its first piece
where it cannot be; each other sibling's goes to the line its base is on.
`merge_auto` is `ruby-merge: auto`, by the specification's simplest
conforming rule: a run of such siblings is laid out as separate (identical to `separate`, as the specification
requires) when every annotation's text fits within the advance of its base, and as merged when any is wider; the
choice is made once at creation, from the annotation's advance on one line. A merged annotation is one text and one
track; its `parts` say which sibling's text is where in it (its descriptor index, the part of its base on the line, and
the box its glyphs take along the track, as thick as the track), so each `rt` can still be drawn and hit as itself. A
line annotation's `annotation_index` is always the caller's, whatever was hidden or merged before it. An annotation
given its `base_box` (the `rb`) stands against that box's content area where `vertical-align` puts it, as well as
against the base's text: base text moved toward the annotation takes it along and text moved away leaves it against the
box. The box's margin, border and padding across the line do not move the annotation. This is a departure: the base
container holds its bases' margin boxes (css-ruby-1 "Block-axis Interlinear Layout"), and Chromium 159 and Firefox 162
stand the annotation on the content area. A
merged track clears each sibling's box. What is aligned to the line's top, bottom or middle, a box or an object, is aligned
to the line as it is without what ruby and emphasis marks add to it, and the room for them is outside that: "any alignment
(see `vertical-align`) and line-height calculations are performed using only the ruby base container, exactly as if it were
a normal inline" (CSS Ruby 1, "Line Spacing"). So the ruby on such a box is in the line. Chromium 159 does this; Firefox 162
stands a ruby on its base's text alone, whatever object is in it, and makes no room for one over a box at the line's top.
`ruby-position: alternate`
(`GLAYINLINE_ANNOTATION_ALTERNATE`, `_ALTERNATE_UNDER`) is resolved at creation for each level, the siblings with one
base range in order: the first interlinear level is over (under for `alternate under`), a later one is the opposite
of the interlinear level before it, and inter-character levels are skipped; after that everything sees over or
under. Neither is for emphasis marks. `ruby-position: alternate` has an oracle in Firefox 158.0.1 and none in Chromium
156 (it drops the declaration: `CSS.supports` is false and the computed value stays `over`). Firefox lays out
`alternate` as over, under, over for three levels; `alternate under` as under, over, under; and an `alternate` level
after an `under` one as over. The library gives the same sides for those cases, which its tests hold. That inter-character levels are skipped has no oracle: Firefox 158.0.1 rejects `inter-character` too (in a vertical paragraph `CSS.supports('ruby-position','inter-character')` is false and the computed value stays `alternate`), so the case rests on the specification's sentence alone. `inter-character` (css-ruby-1, "Inter-character Ruby
Layout") is ruby's only. In a vertical paragraph, and in an inter-character annotation's own text, it has the effect of
`over` and is made `over` at conversion, so it is an interlinear level `alternate` goes on from. In horizontal text the
annotation is set `vertical-rl` and spliced into the base level as an inline block right of its base's rightmost unit
(its logical first in right-to-left text): its column's thickness is room after that unit's last glyph, which the
breaker measures and no break comes between, and the levels on one base stack rightward. Its box is as tall as the
base's content box, or as its text where that is longer, from the box's top under `ruby-align: start` and centered on
it otherwise, the text at the column's top or centered in it alike; the line grows to hold it. An interlinear level on
the same base is placed over the base without the columns. A base narrower
than its ruby takes the whole difference as room around its content, placed as `ruby-align` says (CSS Ruby 1 section
4.3): after it for `start`; half before and half after for `center`; at the base's justification opportunities for
`space-between`; and for `space-around` the same with one more share, split half before the first unit and half after
the last. The opportunities are the paragraph's `text-justify` ones, with Han, Kana and Hangul inter-character under
`auto` (CSS Ruby 1): a space or word separator under `inter-word`, every unit under `inter-character`, none under
`none`; a base with none (a Latin word under `auto`) is centered, as browsers do. The base is spread by its own
`ruby-align` where the caller gives one (`base_align`, the `rb`'s), else by its annotation's. A spanning annotation
given its `columns`, and a merged one over its siblings' bases, gives each column an equal share of what it is longer by,
and each base places its share by its own `ruby-align` (CSS Ruby 1, column sizing). That room is reported in the base glyphs' `space_before` and `space_after`,
not in their natural advance. An annotation narrower than its base is spread the same way over the base's width, at the
opportunities of `text-justify: ruby`, which the UA style sheet gives annotations, whatever the paragraph's
`text-justify`: those of `auto`, but none at a space or other word separator and none between two Bopomofo characters
(CSS Text 4), so Latin or Bopomofo annotation text has none and is centered. A paragraph may be justified the same way
(`GLAYINLINE_JUSTIFY_RUBY`). CSS's `no-compress` needs no value of its own: no justification here ever reduces
spacing, `text-spacing-trim`'s and `text-autospace`'s included, so every value already does not compress.
A ruby in another ruby's base has a column inside the outer base box: that box's margins, borders and paddings,
and those of the boxes round it, are not part of it.

With AUTO overhang the ruby may hang over the character before its base and the one after, each side by no more than
the room that side has, half a character of the annotation (JIS X 4051), or half the neighbor, so that ruby on both
sides of a character cannot meet. It does not hang past a line's start or end, over a space, object, tab or annotated
text, across a change of bidirectional level, or over a neighbor whose content area reaches further toward the ruby
than the base's does (CSS Ruby 1 section 5.1 allows no collision). The base gives back the room it hung, in line
breaking and in placement alike, and the annotation stays aligned over its base. Chromium 154 limits overhang the same
way; Firefox 153 does not overhang. The min-content and max-content widths
count the line the same way, so that a box of its max-content width holds the
line and has no room left over.

With SPACES overhang (`ruby-overhang: spaces`) the ruby hangs over all the blank room next to its base, as much of it as
it needs, and over nothing else: white space that is kept, tabs, U+00A0 and the other space separators, and where
these end, or at once, the blank half of a full-width opening or closing mark or the blank quarter of a middle dot, but
not what `text-spacing-trim` has taken of a mark. A box's edge, a change of bidirectional level, an object or another
annotated text ends the room. Two rubies with spaces between them take what each needs, and half each where both need
more. Spaces that end a line are not hung over: they hang themselves, and the line would end inside the ruby. What
follows the spaces therefore decides, and a tab is as wide as its place on the line makes it, so the room is gathered
while the line is broken and measured (`ruby_spaces.c`) and kept for the placement of its annotations.

A hidden annotation (`hidden`, `visibility: collapse`, or a ruby whose text is its base's,
auto-hidden, which `ruby-merge: merge` turns off, and `own_text` where the caller knows the two to differ by the text of a nested ruby's annotation) is left out before anything is measured: its base is plain text, a ruby beside it may hang over it, and
merging does not join across it, which is css-ruby-1's "as if ... an intervening inline" (`LayoutRubyHidden`). An empty annotation (a ruby with no text) is nothing along the line and keeps its track
across it, which is also how an empty annotation container is given (css-ruby-1 sizes either as if it held one empty
annotation). An empty base is an inline object of no advance with `break_transparent` and `as_text`, which measures it across the line as text of its span, since a base range cannot be
empty (`LayoutRubyEmpty`). Inter-annotation white space (css-ruby-1 2.2, the space in `<rt>World</rt> <rt>Wide</rt>`)
is a ruby with `white_space` over the inter-base white space it pairs with, or over an empty base where the bases
have none. It is never auto-hidden, and it is set as white space in the middle of a line of annotations: where the
paragraph's white space collapses it is one space, not removed as a line's end; otherwise it is kept as given. With
no text, which a caller gives where it removed the line breaks the white space was, it is a column of no width
(`LayoutRubyWhiteSpace`). A base moved by `vertical-align` (an alignment or a baseline shift on its style) takes
its annotation with it: the annotation is placed against its base's glyphs where they are, which is one answer to
css-ruby-1 3.3's open issue on how far `vertical-align` moves ruby boxes (`LayoutRubyShifted`). The line holds it
where it goes; a box aligned to the line's top or bottom is so without the room for the marks on its text, which is past
that, so its ruby is in the line. An annotation's own `vertical-align` (on its style) moves it from
the baseline of its annotation container's strut, the annotation's style unmoved. The annotations of one level of
one ruby (the bases' `base_box`es have one parent; a level is an annotation's place outward on its side over its
base) are one row, past the tallest of the ruby's bases and of what is nested in any of them, and share one track as
thick as the union of theirs, each on the track's baseline and moved by its own shift
(`LayoutRubyTrack`): the annotation container holds its annotations' margin boxes and stands against the base
container (css-ruby-1 "Block-axis Interlinear Layout"). A negative edge takes no more from a side than the line has
there, so a track never ends before its baseline, as in browsers. The union is each line's: a ruby broken across lines has
annotation containers on each line, as thick as the annotations on that line, so a tall annotation on one line
neither thickens the track nor grows the line of another. An annotation's own content may be more than text in one style
(`<rt>a<b>b</b><img></rt>`): `spans` over its text, with their styles and inline objects, and `boxes` over it, as a
paragraph's, whose pieces are in the line annotation's `boxes` (`LayoutRubyContent`). Its `style` stays its
container's: the strut its content stands on, its own `vertical-align`, and what merging compares. Merged siblings
bring their spans and boxes into the joined text, and the merged line annotation's box pieces are its parts', each
part's (`box_first`, `box_count`) naming boxes among its own sibling's; `ruby-merge: auto` measures each sibling with
its own content, and one that falls back keeps its own. Where an annotation is broken across lines each piece is laid out with its
spans and boxes cut to it: a box cut by the break has no edge at the cut (unless it is a clone), and a piece names
its box by its index among the annotation's, through every level of nesting.
An annotation over a base of no width (a character with no advance) hangs
over nothing: it takes the room it needs, not half of it from each neighbor, as Chromium does. A box that begins or
ends with a ruby base spans that base's column, which the overhanging annotation widens (css-ruby-1 §3.1.1, §5.1): its
piece reaches as far as the annotation does on that side, whether the box holds one base, several, or text beside
them. Tabs include ruby reservation in their position-dependent stop advance.
In vertical writing, `over` ruby is on the right and `under` ruby is on the left
in both `vertical-rl` and `vertical-lr`, following CSS Ruby. A base can carry
several tracks on either side; tracks on each side stack outward in descriptor
order.

Letter-spacing (`GLAYINLINE_TextStyle.letter_spacing`) is added to the advance of the
rightmost glyph of every cluster, in right-to-left text too (as Chromium), so that a mark
stays on its base, and before any line is broken, so it counts in the widths. The hyphen a line ends in has the space
between it and its letter too: in left-to-right text it is the letter's, and in right-to-left text, where the hyphen is on
the left, the hyphen's own ("between adjacent typographic character units", "applied after bidi reordering"; Firefox has it so
and Chromium leaves none). Ligatures are not switched off, as CSS does. A cluster that begins
with a character that joins its neighbours (Joining_Type D, R, L or C: the letters, the
tatweel, the joiner) or that is of a script with such letters (Arabic, Syriac, N'Ko and
the like, so Arabic-Indic digits too) takes none: CSS Text 3, 7.2.1, says a user agent that
cannot lengthen the joins must not space a cursive script's letters, and a gap breaks
them. Chromium 154 and Firefox 153.4 add none between Arabic letters or to Arabic-Indic
digits; they differ on the tatweel (Chromium none, Firefox spaced) and on common
punctuation inside the text (Chromium none, Firefox spaced), where this library follows
the specification (the tatweel connects, punctuation does not). The space between words
does take it, in both.
A formatting character (Cf) takes none, and one that begins a cluster does not decide for it: the text is spaced as if it
were not there (8.2).
Word-spacing (`GLAYINLINE_TextStyle.word_spacing`) adds a signed amount after each
word-separator character before line breaking; it affects wrapping and content-size
measurements. The characters are CSS Text 3's list (4.3): U+0020, U+00A0, the Ethiopic word
space U+1361 and the Aegean and Phoenician separators U+10100, U+10101, U+1039F and
U+1091F. Chromium 154 and Firefox 153.4 agree on the first two and on giving none to the
others tried (U+3000, U+2003, U+202F, U+200B), and neither spaces U+1361 or the Aegean
separators; the specification is followed for those, where it is explicit.
The CSS oracle covers positive and negative values, wrapping and vertical writing.

Negative spacing has no lower bound (CSS Text 3 leaves the limit to the implementation),
and past a glyph's advance it takes the pen back, as Chromium draws it; Firefox stops the
pen at the line's start instead, so the two browsers disagree and this library follows
Chromium. A glyph that went back has its pen on the right of its range rectangle, and a
caret before it is at its pen. Lines break where the running width at a unit passes the
room, so text whose running width never passes it never wraps; max-content is the largest
running width (the least room in which nothing wraps, which can be less than Chromium
reports, since Chromium starts its count again at each break opportunity), and neither it
nor min-content is less than 0. A line whose text measures less than nothing has an
extent of 0 and is aligned as an empty line, its glyphs before its start; a space that
hangs at a line's end is zero wide rather than negative. The CSS oracle holds six cases
(both properties, three alignments, right-to-left, wrapping and not).
A tab advances to the next multiple of `tab_width`
from the start of its line (0 means
eight spaces of the first span's first face), or to the one after it when that is nearer
than 0.5ch of the tab's own text ("then the subsequent tab stop is used instead", CSS Text 3,
4.1.2: one stop is passed and no more, where Firefox 162 passes stops until one is far enough); stops restart on each line, a tab
is a break opportunity, and `min_content` measures from the start of the
unbreakable stretch, which is an approximation. A right-to-left line's stops are counted from its container's right edge
(`GLAYINLINE_FlowOptions::container_width`, where the line's own is narrower). A tab at a line's end hangs with the spaces there
(CSS Text 3, 4.1.3, and Chromium; Firefox breaks before one that does not fit), and white space that does not hang
(`pre`, `break-spaces`) is held to the line's room as a letter is. Only what is after a line's last tab is justified: what is
before it is placed by the stop.
A line that is longer than its room by no more than `GLAYINLINE_ParagraphOptions::fit_tolerance` fits; nothing else
reads the tolerance.
White space that would hang between a line's text and a block ellipsis is removed (CSS Overflow 4, 4.2): it stays in the
text, takes no room and draws nothing. A `GFNT_FontProvider` is asked
once per character of an item that none of the span's faces maps (spaces and
controls excepted) and a face it returns is appended to that item's list, so the
run is flagged as a fallback and the item is split at face boundaries by the
fallback shaping already there. The **ink box** (`GLAYINLINE_Line.ink`,
`GLAYINLINE_Layout.ink`) is the union of the main-text and annotation glyphs' exact outline bounds
(`gfnt_outline_bounds`) at their placed positions, read once per glyph when the
paragraph is made and never by rasterising; a glyph with no outline (a space, a
bitmap strike) has none.

**Hyphenation.** `GLAYINLINE_ParagraphOptions::hyphens` is CSS's `hyphens`: by default (`MANUAL`) a soft
hyphen (U+00AD) is a place a line may break and a line that does break there ends in a hyphen; `NONE`
makes it no place at all; `AUTO` adds the points a caller's `GLAYINLINE_Hyphenator` names in each word of
two or more letters (a stretch of letters and marks in one language, across the edges of spans, so of inline
boxes), asked once when the paragraph is made. The hyphen is U+2010 from the first face of the span's list that maps it, else
U+002D (2.10), or the span's own `hyphenate-character` string (`GLAYINLINE_TextStyle::hyphenate_character`, up to 8
characters, from the first face that maps all of them; an empty string shows nothing and still breaks), set in that
face and level; it is a run of its own (`GLAYINLINE_LineRun::hyphen`) that
stands for no text, as the ellipsis does, and it counts in the line's width: of the places a line
could end, the last whose text and hyphen fit is taken, and when none does the first (the
overflow is the least). `min_content` ends a stretch at a point with its hyphen on it. A last line
cut by `max_lines` shows the ellipsis and no hyphen. `hyphenate_limit_word`, `hyphenate_limit_before` and
`hyphenate_limit_after` are CSS's `hyphenate-limit-chars`: of the points the hyphenator names, a word of fewer
characters than the first is not hyphenated (and the hyphenator is not asked about it), and a point with fewer than
the second before it or the third after it is dropped. A character is a grapheme cluster. Soft hyphens are not
limited. Zero is no limit, which is how the library behaved before it had them; CSS's `auto` is the user agent's, so a
caller that wants Chromium's passes 5, 2 and 2.
The other three `hyphenate-limit-*` properties of css-text-4 6.4 limit the lines, not the points. A line ends at a
point (a soft hyphen or one the hyphenator names) as a *hyphenated line*; a line after a visible hyphen is not one.
- `hyphenate_limit_zone` (a length plus `hyphenate_limit_zone_fraction` of the line's width, so a `calc()` of both):
  a line may end at a point only where its last break that is not one would leave more than this unfilled. The text
  names no line breaker, so the rule holds under every `text-wrap-style`: a greedy line ends at that break instead,
  and balance and `pretty` (paragraph and flow optimisers alike) choose among the lines it allows.
- `hyphenate_limit_lines` (with `hyphenate_limit_lines_given`; without, `no-limit`): past that many successive
  hyphenated lines no point ends a line, which runs on to the next place it may end, overflowing if it must (the spec
  allows that "user agents may not be able to honor the specified value"). A flow counts across the lines of a box,
  across its boxes, and from `GLAYINLINE_FlowOptions::hyphenated_lines_before` across calls. The text names no line
  breaker here either: balance and `pretty` choose the most even lines among those that keep the limit and
  `hyphenate_limit_last` (their searches carry the run of hyphenated lines as part of their state), and the greedy
  lines are kept only where no such lines are found.
- `hyphenate_limit_last`: `always` keeps the last full line, the one before the paragraph's last, from ending at a
  point. Whether a line is the last full one is asked of the rest of the text *without* points: a rest that only
  points divide would come back to one line once its own last full line gave its point up, so it counts as one line
  already ("ABC-DEF-GHI" in four letters keeps none of its points). `column`, `page` and `spread` (and `always`) act
  at the break a flow stops at, which the caller names as `GLAYINLINE_FlowOptions::fragment` (none, column, page,
  spread, each one also the ones before it): a flow that stops there with text left lays its last line again without
  its point, and everything from it, until no such line is left. A paragraph laid out whole ends in no column.
These three follow the text; no browser was probed for them.
The library carries no hyphenation data: patterns are a dictionary per language, each file under its own licence, so
the caller supplies them. What it does carry is the engine that reads them, `glayinline_pattern_hyphenator_create`:
Liang's algorithm (TeX's), over the plain-text `hyph-xx.pat.txt` and `hyph-xx.hyp.txt` files of the TeX hyphenation
project. It marks every place TeX would, including near a word's ends (those are `hyphenate_limit_*`), and
`make check-hyphen` fetches the pinned US-English files and compares it with `tex` itself over a sample of a system
word list. The other tests use a callback that names offsets.

**Vertical text** (`GLAYINLINE_ParagraphOptions::writing_mode` and `text_orientation`, CSS Writing
Modes). The coordinates stay
physical: lines are columns that stack from the right (`VERTICAL_RL`, `SIDEWAYS_RL`) or the left
(`VERTICAL_LR`), the room given to `glayinline_paragraph_layout()` is a height, and a line reports its
`box`, where its text begins (`offset`) and how long it is (`extent`). Each run says how its
glyphs sit (`GLAYINLINE_Orientation`): upright runs are shaped top to bottom, on the font's vertical
advances and vertical forms (`vert`), and a glyph is centred on the column's axis by the shaper's
own vertical origin (for a face with neither `VORG` nor `vmtx`, the ascender, so the glyphs share a baseline whatever their
own boxes are, as browsers set them: `GFNT_ShapeOptions::vertical_origin_ascender`); turned runs are shaped as a row, take horizontal advances, and have their
glyphs drawn turned a quarter clockwise about the placed origin, the alphabetic baseline lying
half of (ascent - descent) before the axis so the em box is centred on it. `MIXED` orients each
character by UAX #50 (`Tr` upright only when the face has a vertical form for it; `MIXED_PANGO` instead
turns every `Tr` character and the few others Pango sets differently, 0 disagreements with Pango 1.56 over the
54,174 non-mark BMP characters alone and between ideographs, `make check-oracle-orientation`) and lets marks,
joiners and variation selectors follow their base; `UPRIGHT` turns Mongolian and Phags-pa all the same, whose intrinsic orientation that is (Writing Modes 4, 5.1); a run is a stretch of one script, one bidi level
and one orientation. A span can set its own (`GLAYINLINE_TextStyle::text_orientation`, zero for the
paragraph's; SVG's `glyph-orientation-vertical` maps onto it): an upright span's characters count as
strong left to right in the bidirectional algorithm, as CSS Writing Modes 4 5.1 says of upright text,
so Hebrew in it reads top to bottom as written, and a hyphen at a line's end is set as its span orients
it. A column is as thick as its thickest box, every box being centred on the same
axis. Where a line has line-height, alignment or a box of its own, a column of upright or mixed text is the line box
CSS Inline 3 makes about central baselines (its `dominant-baseline: auto`): each box's layout bounds are measured
about its face's central baseline (below), on which its upright glyphs are centred, `text-top` and `text-bottom` align those bounds, and `middle` takes the x-middle
baseline, or under `text-orientation: upright` the central one. A shift then moves a box off the axis and the column
grows on that side alone, so the line's `ascent` (toward its right) and `descent` need not be equal. The sideways
modes, and `text-orientation: sideways`, have an alphabetic dominant baseline: their column is a row's line box
turned, its runs on one alphabetic baseline, which is then the line's `baseline`, with the line gap shared out as in
a row and an upright glyph centred halfway between its run's ascent and descent from it. `sideways-lr` lays its lines
out as `sideways-rl` and turns them half a turn, so its `ascent`, still to the right, is the side of the glyphs' feet.
The layout's `text_orientation` says which baseline a column has.

`dominant-baseline` (`GLAYINLINE_ParagraphOptions::dominant_baseline` for the block,
`GLAYINLINE_TextStyle::dominant_baseline` for a span or box) takes every value CSS Inline 3 4.1 defines, in rows and
columns alike; `auto` is the choice above, made by a span's or box's own `text-orientation` where it has one, so a
sideways span in a column of mixed text is aligned by its alphabetic baseline. Every run's metrics are measured from
its face's baseline of its span's kind, and every box's from its own; a run or box is aligned by the baseline of its
parent's kind (the box's, or the block's), so corresponding baselines meet (section 4), and `text-top`,
`text-bottom`, `middle` and the line-relative shifts align edges as before. Each face's baselines are its own:
`ideographic` is BASE `ideo`, else `idtp` less an em, else the descent; `hanging` BASE `hang` (for the run's script,
else Devanagari, Bengali, Gurmukhi or Tibetan), else .6em; `mathematical` BASE `math`, else halfway to the x-height (the Appendix suggests no number for the math baseline and
leaves the stand-in to the UA: this is the chosen one, as the axis maths is set on lies about there); `central` halfway between the ideographic-under and -over baselines (4.1), BASE `ideo` and `idtp`,
one an em from the other where only one is given, and the ascent and descent where neither is (A.2's third rule).
Chromium instead centres a column's upright glyphs between the ascent and descent whatever the BASE table says, which
differs where a face's ideographic box is not centred on its ascent and descent; the text's definition is followed, and
upright glyphs are centred on that central baseline.
The alphabetic baseline is BASE `romn`, to which A.2 assigns it, and the glyphs' origin where the table has none: in a face whose
`romn` is not 0 the runs are aligned by it, as in Firefox, and every baseline is held as its height above the origin. Chromium
takes the origin for it whatever the table says.
An inline object's ascent and descent are the caller's, measured from its parent's dominant baseline (Appendix A.3
says where for one with no baselines of its own). A line's `baseline` is the block's dominant baseline, and the
layout's `dominant_baseline_height` says how far that is above the origin of the root face's glyphs, which decorations are
offset from; a glyph's `pen_y` and `y` are at the origin of its own run's glyphs.

`alignment-baseline` (`GLAYINLINE_Alignment`, 4.2) takes every value too: `baseline` is the parent's dominant baseline,
and `alphabetic`, `ideographic`, `central`, `mathematical` and `hanging` put the box's baseline of that kind on the
parent's of the same kind, each the face's own as above. `text-top`, `text-bottom` and `middle` keep CSS 2's edge
alignment (the box's top on the parent's text-over edge, its bottom on the text-under edge, its middle on the x-middle
baseline). An inline object has no baselines of its caller's, so it takes Appendix A.3's for an atomic inline:
`alphabetic` and `ideographic` at its under edge, `central` and `mathematical` halfway, `hanging` at its over edge. The
browsers were not held to here: Chromium 154 applies `alignment-baseline` on an SVG `tspan` and Firefox 153.4 does not
(measured with the probe that read each character's start position), and neither was probed on HTML inline boxes, so
the values are built from the text. `SIDEWAYS_LR` (text reads upward, columns stack from the left, glyphs turned the other way)
is `SIDEWAYS_RL` turned half a turn about the paragraph box, and hit testing turns the point back.
`text-combine-upright` (`GLAYINLINE_TextStyle::text_combine_upright`, `combine_digits`) composes text into the space
of one upright character, in the vertical writing modes (not the sideways ones, nor horizontal text, where it has
no effect in either browser). A composition is one unit and one run (`GLAYINLINE_LineRun::combined`): one em long
(the last glyph's advance carries it), strong left to right and upright for the bidirectional algorithm of the text round
it. Its own text is isolated and has levels of its own, in the direction of the innermost box round it, or the
paragraph's, and as the innermost `unicode-bidi` has it. Its glyphs are shaped by `font`, in the one direction of its
text, or right to left and then put in visual order where it has both, with `combine_upright`, which fits them into the em with the face's width variants or,
failing those, a squeeze (`combine_scale`, the factor the outlines are drawn at about their origins, which `font`
has applied to the advances and offsets). The glyphs sit side by side across the column, centred on its axis, with
their em box centred along the line, as in `vector`. The line may break before and after it as the characters it
holds would allow, never inside, a preserved line feed or tab in an `all` one being a space. Its white space collapses by itself, as in the
inline block the text likens it to: what is at its two ends is removed, what is beside it outside is not its concern, and one of nothing but
spaces is an em all the same, at the end of a line too. Hit testing and selection see one character; an emphasis mark is one mark; for
justification it counts as an ideograph. Measured in Chromium 154 and Firefox 153.4 (`repro/layout-combine/`):
`all` makes the span one em tall however long it is; two adjacent `all` spans are each composed; neither
`letter-spacing` nor `word-spacing` reaches it, inside or after; the sideways modes and horizontal text are
unaffected; neither browser applies `digits` at all, in any form, so it follows CSS Writing Modes 4: each
maximal run of ASCII digits of at most the count, lying wholly in the span and not part of a longer run beyond its
edge. A composition is one face run: it is set in the first of the span's faces that has every character, or else in the
provider's face for its first one if that has them all. Where no one face has, or the text has a tab or segment break, the
text is set as it would be without it (a composition of two faces is not made). The tab and segment-break guard
is not exercised by the fixture font, which maps neither.

A span's `unicode-bidi` and `direction` (`GLAYINLINE_TextStyle::unicode_bidi`, `direction`) are carried out as
CSS Writing Modes 3 2.2 defines them, by wrapping the span's text in the formatting characters it stands for
(`embed`: LRE or RLE and PDF; `isolate`: LRI or RLI and PDI; `bidi-override`: LRO or RLO and PDF;
`isolate-override`: an isolate round an override; `plaintext`: FSI and PDI) in the text the bidirectional
algorithm is given; the characters are never in the text the caller sees and the levels returned are those
of the span's own text. A span with no `direction` of its own takes the paragraph's, and in a paragraph of
automatic direction that is the direction the text has alone. An inline box's style carries the same two
properties for the whole element: its characters go round all its content, nested boxes and spans inside it, so
`<span dir=rtl>a<b>b</b>c</span>` is one embedding, not three. Where several meet at one place, closers come
before openers, an inner box's closer before its parent's and a parent's opener before its child's, and a span's
own inside its boxes'. An isolate's initiator and PDI also stay in the line when it is reordered, at the level
they resolved to (the paragraph's among the white space that ends a line, L1): they keep an isolate apart from
higher-level text beside it (BD13), which reversing the text's levels alone would not, and an isolate's edge cuts
a run even between text at one level, so that they have a place between two runs to go. `direction` with `normal`
has no effect.

Ruby is isolated as css-ruby-1 section 3.5 forces it, so that a base's text stays together and moves with its
annotations: the boxes the caller names as a ruby's base boxes (`base_box`) and their parent, the ruby box, are
isolated whatever their `unicode-bidi` (`normal` and `embed` as `isolate`, `bidi-override` as `isolate-override`), so
the bases are ordered in the ruby box's direction; a ruby with no base box is isolated over its base's range, in the
direction of the innermost box round it that has one, or the paragraph's. Where the text alone is all at one level and no
such isolate, nor any box or span with a `unicode-bidi` of its own, is in the other direction, isolating changes no
order, and none is made (runs are not cut at bases for nothing). An annotation's text is laid out in its container's direction: its own `style.direction` where it has
one, else that of the ruby box or the nearest box round its base that has one, else the paragraph's; siblings whose
own directions differ are not merged. Emphasis marks keep the direction of their own first strong letter
(`LayoutRubyBidi`). The block's own `unicode-bidi` (`GLAYINLINE_ParagraphOptions::unicode_bidi`) applies to each of its
bidi paragraphs: `bidi-override` and `isolate-override` override them all, as an LRO or RLO opened again after every
separator would; `plaintext` gives each its own base level from its first strong character (P2 and P3, without HL1),
and each line takes its paragraph's direction for `start` and `end` alignment, `text-indent` and hanging punctuation
(CSS Text 3, 7.3), or the line before's where its paragraph has no strong character (`GLAYINLINE_Line::rtl`);
`embed` and `isolate` do nothing on a block. Which runs result is the algorithm's; the unit tests
pin the order and the levels of each value. Breaking, hanging, tabs, truncation and the bidirectional algorithm are the horizontal rules along
the other axis. The hyphen a line ends in is set as the character it is
would be in the text: turned in a column of mixed orientation, upright in an upright one (CSS Writing Modes 4 5.1; Firefox
162 and Chromium 159 both; the pinned Chromium 154 stands a `-` or a string of `hyphenate-character` upright in mixed text,
but not U+2010). Soft hyphens otherwise follow Chromium (measured, `make check-oracle-css`): after an ideograph a soft hyphen is invisible and no place
to break (`GLAYINLINE_HYPHENS_MANUAL_PANGO`: a place to break, as Pango has it). A caret is a horizontal bar, and a range's rectangles are
as thick as the text they cover (its ascent and descent, as a DOM Range's are), not the column. `make check-oracle-css` holds the layout to Chromium (the `chrome` image,
CSS Writing Modes): the rectangle of every character in 218 cases (5,957 characters), and the ink
of 124 glyphs in 14 cases read from screenshots, agree to 0.05 and 1.6 pixels; a wrong orientation
or direction fails both.

**Held to Pango too** (`make check-oracle-pango`, the pinned `pango` image): with
`GLAYINLINE_ORIENT_MIXED_PANGO` and `GLAYINLINE_HYPHENS_MANUAL_PANGO` the line each character lies on and where
along it, in rows and in columns, for wrapping, mixed orientation, digits, punctuation, soft hyphens
(Latin and ideographic) and newlines: 127 characters in 13 cases, 0 differences; Chromium's rules
against Pango's differ in 2 of them.

**Justification** (`GLAYINLINE_ParagraphOptions::justify`, CSS `text-justify`): `AUTO` (the default) widens
the spaces of a line and the gaps next to ideographs, `INTER_WORD` the spaces only, `INTER_CHARACTER`
every gap but one between two objects or between two letters of a cursive script, `NONE` nothing. `AUTO` is Chromium's rule, measured on a font made for the purpose: a space
is one opportunity, whatever stands beside it; the gap after an ideograph, kana, bopomofo, CJK
symbol or punctuation, or full- or half-width form is one, and so is the gap before one that follows
something other than a space; there is none after the last character of the line; the slack is shared
equally. A formatting character (Cf) with no width is passed over under every value: the characters on its two sides
are neighbors, with the one gap they have without it. Firefox 153.4 gives U+200B a gap of its own; Chromium does not. Hangul, the em dash and the ellipsis are not ideographs here (as in Chromium), and the
katakana phonetic extensions and Yi are not either. The space a gap adds goes *before* the glyph
of the character it is attributed to when that is the character after the gap, so the placed glyph
and the character's rectangle both include it (`PlacedGlyph::advance` is then the gap, the advance
and the gap after). The same rule holds along a column. In a right-to-left paragraph holding
left-to-right runs of mixed Latin, spaces and ideographs Chromium fills some lines short and counts
one more opportunity on others, so it is no reference there; this library fills the line.

**Kashida** (`GLAYINLINE_JUSTIFY_KASHIDA`) lengthens the stroke inside Arabic-script words instead of
widening the gaps between them. No released engine does it (Chromium 154 has no
`text-justify: kashida`; Pango 1.56 widens only the spaces), so the model is the unmerged Chromium
patch (CL 7957320) as its published page describes it, and the IE6 connection-priority scheme that
patch follows. One place per word, chosen from Unicode's joining data (`kashida.c`): an author's
own tatweel; after a seen or sad; before a final letter, by class (heh and dal, then alef, tah,
lam, kaf and gaf, then waw, ain, qaf and feh, then any other); before a medial beh followed by a
reh or yeh; and last, before any medial letter. "Final" is last in a joined group, not in the
word. Ties go to the place nearest the word's end; a lam-alef and the lam-lam-heh of Allah are
never cut.

The word is reshaped, locally, as the patch does. A place is a candidate if shaping the units
of the word around it (the whole word, or eight units either side) with a tatweel in it and
without gives, without, the paragraph's own glyphs and, with, a tatweel the face has and some
growth. When a line is justified each place on it is shaped with as many tatweels as fit
(Amiri draws a run of up to seven as one longer glyph and longer ones as a flat glyph of its
own, so one probed glyph repeated would be wrong, and the letters beside the stroke take the
forms the font gives them there: a jeem before an alef is not the jeem before a tatweel), and
those glyphs replace the paragraph's for the units they cover. A face with no tatweel, a place
inside a ligature the font makes of two letters, and a place whose units the probe cannot
reproduce fall to the next best place; a word with none is left to its spaces. A line's slack is
divided by `space_share`: that part to the spaces, the rest equally to the words that have a
place, each stroke as many whole tatweels as fit (at most 128, never shortened: a flat stroke
would hide the overlap, Amiri's does not) with what a word cannot use carried to the next, and
whatever the strokes cannot take left to the spaces; if the line has none it falls short by less
than a tatweel, as the patch's own screenshots do. A stroke's glyphs carry the cluster of the
letter before them, so hit testing and carets land on it. Not done: vertical text (set as
inter-word), a face the shaper proves cannot take a tatweel (Nastaliq; the probe skips what it
can see), line breaks chosen with the stretch in mind, and the font's own `JSTF` preferences,
which the patch does not read either. `make check-oracle-kashida` holds all this to the
screenshots of the patch's published page (23 words and phrases in Amiri, and the three
`text-kashida-space` settings), which agree to within one tatweel at every stroke.

Nested ruby survives fragmentation with its containing ruby text. Ruby text is
divided among line fragments at its own soft wrap opportunities, about in proportion to the base; CSS Ruby
recommends proportional balancing but permits user-agent choice. The Chromium
oracle compares nested track cross-axis placement and size; for the outer nested
track it also compares inline center. The nested child inline geometry is not
compared: Chromium lays it out inside an outer `rt` box expanded to the base width,
while this API reports paragraph-frame coordinates for the shaped child track.
For wrapped ruby it compares base-fragment inline start and advance, and reading
fragment inline center plus cross-axis placement and size. Reading-fragment width
is not compared because Chromium distributes the reading over the allocated base
track while this API reports its shaped glyph advance. These comparisons use a
1.5px tolerance. For AUTO overhang, the oracle compares the annotation box to
1.5px and checks that both the library and Chromium pull the following text
toward the ruby; CSS leaves the amount of overhang to the user agent, so the
amount is not compared. A constrained-width case also compares the line-break
decision: AUTO reclaims reserved ruby advance so the first following ideograph
stays on the base line, while `none` wraps it. Chromium checks count and inline
placement for fixtures using filled circle, shape-omitted default, dot, open
circle, double circle, triangle, open sesame and literal-string emphasis marks
in horizontal, vertical-rl and vertical-lr writing; that geometry comparison
does not infer the emitted mark shape from ink. The unit test checks the API's
default glyph choice for Latin and vertical CJK text. The filled-circle control compares both
axes within 8px horizontally and 12px vertically; the style matrix compares
inline placement because browser ink bounds and font-glyph boxes have different
cross-axis metrics. Firefox checks the same emphasis-style matrix and reports a
style as unsupported when its CSS support probe fails. Double-sided ruby and
vertical annotation sides are checked in Chromium and Firefox; Chromium supplies
comparable track geometry, while the Firefox screenshot oracle checks that the
tracks remain separate on the correct sides. Both pinned browser oracles report `ruby-merge` and
`ruby-position:inter-character` unsupported, so those behaviors are covered by
library unit tests rather than browser comparison.

**CSS oracle gaps are explicit.** The pinned oracle set is Chromium 154 and
Firefox 153.4; it does not include Safari/WebKit. The browser oracles cannot
currently verify `ruby-merge` or `ruby-position: inter-character`, because both
pinned engines report those values unsupported. Safari supports the latter, but
we have no pinned Safari runner, so this implementation's inter-character
geometry is unit-tested only. No browser comparison currently covers CSS ruby
annotation selection geometry inside nested `rt` boxes, the browser-dependent
width of wrapped ruby readings, or the exact amount of `ruby-overhang: auto`;
those are either compared only through the narrower measurements above or
explicitly excluded. These limits identify missing oracle evidence.

`text-align-last` now has an explicit paragraph option and six Chromium 154
cases for start, end, left, right, center and justify; all six agree in the
218-case CSS matrix. Chromium also checks `line-break: anywhere` breaking
before closing punctuation and its precedence over `word-break: keep-all`, and compares
`line-break: strict` and `loose` for small-kana wrapping. `overflow-wrap:
anywhere` and `break-word` now have
emergency grapheme-boundary wrapping at shaped-unit boundaries. Chromium
checks their line geometry and intrinsic min-content width; only `anywhere`
reduces that width. The cases cover Latin text whose emergency boundaries
coincide with shaped-unit boundaries. Breaks inside an indivisible shaping
cluster or ligature are not currently compared and remain a known gap.
`word-break: break-all`, `break-word`, and `keep-all` are also covered: Chromium checks
break-all geometry and min-content width, Korean and CJK keep-all line boundaries,
and CJK `break-word` geometry and intrinsic width. The legacy `word-break: break-word` value is implemented as
`normal` plus `overflow-wrap: anywhere`, including min-content sizing; Chromium
checks its geometry and intrinsic width even with `overflow-wrap: break-word`
specified. Japanese `auto-phrase` uses a first-party model learned from pinned Chromium's
line breaks of Japanese text.

**The rule.** A line ends at the last phrase boundary among the ordinary break
opportunities that fit, and at the last of those when none is a phrase boundary.

**The model.** A linear score over the characters around a boundary - single
characters at -3..+2, pairs at -2..0, triples at -3..0 - read from the line's
first character on: what lies before the line start or after the text is a pad.
Chromium's choices could not be fitted without that clipping, so the same
position can be a boundary for one line start and not for another. A score above
zero is a boundary (`src/layout/phrase.c`).

**The labels.** `tools/layout/collect_phrase_labels.py` lays each text out in
pinned Chromium at many widths, with `word-break: normal` and `auto-phrase`, and
reads only where lines end. A line that ends before the last opportunity that
fits names a boundary and rules out the later ones; a line that ends at its fit
is recorded as such, and the trainer takes its inside as non-boundaries only
where a first pass says the fit itself is not one, and never against a position
Chromium was seen to take. The labels, with their texts, are
`tools/layout/phrase_labels_ja.json.xz`. No phrase list, model, source or weight
of anyone else's is read.

**The text.** Three kinds, about 160,000 sentences:

- written for this, by hand or by `gen_phrase_text.py` from a vocabulary of its
  own;
- from [Aozora Bunko](https://www.aozora.gr.jp/), works in modern spelling that
  are out of copyright, not translations, and first published by 1930;
- Mozilla Common Voice's Japanese `sentence-collector.txt`, released as CC0.

`tools/layout/extract_phrase_corpus.py` cuts the sentences from the downloads.
Half of the Aozora sentences were a second selection (`--more`): of those not yet
used, the ones the model then committed was least sure of.
`phrase_corpus_ja.tsv` records the source, checksum, author and title of
every line it took. Each Aozora file at that address also names the volunteers
who typed and proofread the work.

**Regenerating.** `python3 tools/layout/train_phrase_model.py` (needs numpy)
writes `src/layout/phrase_model_ja.h`, about 328,000 weights, from the labels;
`make check-phrase-model` fails if the header was made from other labels or
another version of the trainer. It does not retrain. Weights below half a unit
are dropped: keeping them agrees slightly better at several times the table size. New
labels need the browser:
`python3 tools/oracle/oracle_run.py chrome -- python3 tools/layout/collect_phrase_labels.py`.

**How well it matches.** `tools/layout/evaluate_phrase_oracle.py` lays held-out
sentences out at ten widths and compares every line end with Chromium 154 given
`line-break: strict`. A layout counts only if all its line ends agree. The target
is 95% of layouts, and **it is not met**:

| Held-out set | Sentences | Layouts identical | Line ends in common (F1) |
| --- | ---: | ---: | ---: |
| Aozora Bunko | 1000 | 90.5% | 0.986 |
| Common Voice | 404 | 94.8% | 0.990 |

**A recorded divergence.** Chromium is given `strict` because its own initial
value, `auto`, also breaks before small kana and the prolonged sound mark, which
CSS Text 3 forbids for `normal`, this engine's default, and leaves to the user
agent for `auto`. Against Chromium left at `auto` (`--line-break auto`) the same
sets give 84.1% and 86.6%.

The held-out files (`phrase_text/heldout-*.txt`) are never labeled, trained or
tuned on, and their differences are not read; the labeler skips them. Aozora
text is split by whole author, so no held-out writer is in the training text.
Aozora works are early twentieth-century prose and Common Voice sentences are
short: neither says how the model does on current web or technical writing.

The Japanese sentences of the Chromium geometry cases (`check-oracle-css`) are
among the training texts. Those cases guard against regression; they say nothing
about new text. One of them differs and is recorded as such: the model takes a
boundary after a quotation's particle, on a line starting there, where Chromium
does not.

The content language is an explicit
`GLAYINLINE_ContentLanguage` on each text style; when it is unspecified, normal
breaking is used. Chromium 154 compares 23 Japanese cases across narrow and
wide widths, including punctuation, halfwidth kana, voiced kana, fullwidth
Latin and mixed Latin/digit text. The mixed-script cases compare line membership
only: in this fixture Chromium reports a 31.8px advance for the digit `3`, while
the library's character range reports 30px, so comparing inline geometry would
conflate line breaking with the separate range-advance discrepancy.
Other languages do not yet have phrase rules and
therefore use normal line breaking; the pinned Firefox rejects `auto-phrase`.
The min-content width does not break inside a Japanese phrase. In any language
`auto-phrase` suppresses hyphenation, soft hyphens included: a line ends with a
hyphen only where it could not end otherwise, which css-text-4 allows to stop an
overflow, and the min-content width has no hyphenation break.
White space is two choices, as in CSS Text 4: `white_space_collapse`
(`preserve`, the zero value, `collapse`, `discard`, `preserve-breaks`,
`preserve-spaces`, `break-spaces`) and `no_wrap` (`text-wrap-mode: nowrap`).
Any pair is accepted. The draft leaves two points open, decided here:
`discard` removes the characters from break analysis too, so no line breaks
where they were, and `preserve-spaces` treats the spaces at a line's end as
`preserve` does. Pinned Chromium implements neither value.
`text-group-align` (CSS Text 4 7.3) pads every line of a block formatting context by the shortest remaining
space among them. Those lines may be many paragraphs', so the minimum is the caller's to find. Each line reports
`remaining` (its room less its content, before alignment and justification), and the caller gives the least as
`text_group_space` with the value. Each line is padded on the side or sides the value names, by that much or by its
own remaining space if less, so no line is ever too narrow for what it holds and line breaking does not change.
Justification and `text-align` then work within the room left.

The same language decides the breaks css-text-3 5.3 gives to Chinese and Japanese alone: before U+301C and U+30A0
under `line-break: normal` and `loose`, before centered punctuation and around the prefix and postfix symbols under
`loose`. `unicode` has the rules; what is passed to it for the boundary between two characters is the writing system
of the innermost inline box that holds both, as `line-break` itself is taken, and of the root outside every box. The
two pinned browsers agree on the pages of `line-break-normal` and `line-break-loose`; for a language with a stated
script only one of them follows the text's Appendix F on each page, and the text is followed.

`line-padding` (CSS Text 4 8.4) is a span's: the computed value of the innermost inline box it is in, or of the
block. It is room a line takes where it starts or ends at that span's content. So it joins a unit's `line_lead` and
`line_trail` (the room cloned edges take), and every breaker and measure counts it as it counts those. The greedy
breaker now also counts the end room where a line ends at the text's end or at a forced break, which no cloned edge
ever needed. A line takes its first unit's padding on its start side and its last non-hanging unit's on its end
side, the amounts it was measured with. Placement puts each inside the innermost box of the outermost slice on that
side, so the box's piece covers it and its edges lie outside it. Where those two boxes' values differ in a line whose
visual ends are not its logical ends (bidi), the amount on a side can be the other end's box's. That is exact
whenever the boxes at a line's ends share one value, as an inherited property usually does. It is not a box edge:
spaces beside it are still removed for height, and punctuation still hangs.

`wrap-before` and `wrap-after` (CSS Text 4 5.6) are on an inline box and an atomic inline; `wrap-inside`
(5.7) is on an inline box. `line` makes the unit before the edge one a line must end after, past the collapsible
spaces that follow it, which end that line as they would at any break. No character is inserted, so the bidi
paragraph goes on across the break: only a type B character ends one (CSS Writing Modes 4, 2.4). Every place that
ends a line, a group of lines or a stretch of content at a forced break reads both kinds. `avoid` ranks
opportunities: each gets the number of `wrap-inside: avoid` boxes it is inside, plus one where an `avoid` or
`avoid-line` edge is at it (again past the spaces after the edge). The greedy breaker takes the last opportunity of
the lowest rank that fits, and the other breakers (balance, pretty, a flow's search and its dynamic program) do not
end a line at an opportunity ranked above one earlier on that line. So a break in an outer avoid box is used before
one in an inner box, as 5.7 asks. The flex values do nothing in a line.

`word-space-transform` (CSS Text 4 4.4) is a bit set on a span's style, a box's
style and the block. It runs in the text-transform pass, so it changes what is laid
out, never the text, and clusters still point at the source. Each U+200B becomes
U+0020 or U+3000 (a `<wbr>` is given as U+200B), except one beside a forced line
break or at the start or end of the paragraph. `auto-phrase` inserts a virtual separator at each phrase boundary of
Japanese text that has no word separator, other space separator or U+200B beside it, no WJ, ZWJ or GL character, and no
punctuation that holds on to the word there (closing punctuation and nonstarters before it, opening before it). The
boundaries are those of the `word-break: auto-phrase` model, read from the
paragraph's start. At a boundary between spans the value is that of the outermost
element there: the nearest box that holds both spans, or the block's, and the
separator is in that element, with its style, not in either span. Separately, a box
whose start is removed white space and that holds a positioned box begins before the break that space
leaves (css-text-4 4.3.1), though Chromium begins it after the break unless the positioned box comes first. No browser implements the property, so
unit cases hold it, the auto-phrase case on the spec's own wakachigaki sentence.
`white-space-trim` (CSS Text 4 4.3) is a bit set on an inline box
(`GLAYINLINE_InlineBox.white_space_trim`) and on the block
(`ParagraphOptions.white_space_trim`). `discard-inner` is two bits, one for each
end, so a caller laying out part of an element can give only the end that part
has. The white space a trim takes is removed as `discard` removes it. That makes it
no place to break, as the draft's note expects. `discard-before` and `discard-after`
take the collapsible white space next to the box, read before any trim changes it,
across whatever boxes it is in. A box's `discard-inner` takes every space, tab and
segment break at its edges, preserved or not ("all whitespace"). The block's takes
the white space only through the segment break nearest its content, so a
preformatted block keeps its contents' indentation. The block refuses
`discard-before` and `discard-after`: the text they act on is outside its paragraph.
No browser implements the property, so unit cases hold it.
`white-space: pre` prohibits soft wraps while preserving explicit breaks and spaces.
The added `break-spaces` value preserves each space, includes line-end spaces in line and intrinsic
widths, and allows a break after each preserved space; Chromium compares line geometry and
min-content width for both. `normal` and `nowrap` collapse whitespace sequences and segment breaks,
across the bidi formatting characters among them (`Bidi_Control`), which the text has ignored "as if they were not there": Firefox does so,
and Chromium keeps a space on each side of one;
A collapsible segment break is removed, not made a space, by one rule, `glayinline_segment_break_removed()`, in
every paragraph and every annotation: the pinned css-text-4 leaves it to the user agent, and the library takes the
rule its editors proposed (kept in the draft's source and cut from the published text): either side U+200B; both sides
in the space-discarding set (Appendix F, with the blocks its own rule adds after Unicode 13.0, exported as
`glayinline_space_discarding()` and held to the UCD by `SpaceDiscardingSetFollowsItsRuleForEveryBlock`); both East
Asian Width F, W or H and neither Hangul; or, in Chinese or Japanese content (the span's `content_language`),
Ambiguous P* or S* beside F, W or H that is not Hangul. An emoji of W or N width counts as Ambiguous. `pre-line` collapses spaces while
preserving segment breaks. Chromium compares repeated spaces across a span boundary, tabs, LF/CRLF
segment breaks, Latin and ideographic segment breaks, `nowrap` overflow, `pre-line` empty lines,
min-content widths and vertical layout. The CRLF `pre-line` case compares which line each visible
character occupies; it does not compare the carriage return's zero-width range rectangle. A CSS
Text spec case for `text-align-last: justify` on a
forced-break `pre` line is unit-tested, because Chromium 154 leaves those
preserved-space lines start-aligned instead of justifying them. `pre-wrap`
remains the default. Source-preserving `text-transform` implements
`capitalize`, `uppercase`, and `lowercase` with full Unicode mappings and an
explicit case-tailoring option. Two tailorings are not in `SpecialCasing.txt`
and both pinned browsers have them: Dutch `capitalize` titlecases both letters
of a word's first `ij`, and Greek `uppercase` leaves out accents and breathing
marks, keeps a dialytika, puts one on an iota or upsilon after an accented
vowel, and keeps the accent of the eta that is a word of its own. An atomic
inline with `break_keeps_glue` has no break opportunity beside a WJ, ZWJ or GL
character other than U+00A0 (CSS Text 3, 5.1). The browser differential covers those three
values; expansion and contextual mappings are covered by unit cases because
the oracle font lacks the required glyphs. `full-width` and `full-size-kana`
now use Unicode compatibility mappings and the CSS Text full-size Kana mapping
table, and can combine with the case modes. Unit cases verify representative
Latin and Kana mappings. Firefox compares full-width, combined case/full-width,
and full-size-kana inline positions and range sizes using the shared fixture
font, which has the needed glyphs. Firefox's Range boxes have a 5px line-box
offset for this fixture, so the comparison excludes that vertical coordinate;
inline positions, advances and range-box sizes agree. Chromium does not support
these values, so its unchanged text is not used as an oracle for them.
`math-auto` (MathML Core, "The math-auto transform") sets a text node of a
single character as the italic mapping table's mathematical italic, and leaves
any other unchanged; a span stands for the text node. The table is MathML
Core's `tables/mathvariants-italic.html` at w3c/mathml-core
41fc7bb115190397debcdfe00512759cf9c354b2 (SHA-256 58de02cc1b4d2600fd6f54900fd2e672d494b3430e50432240087d70d1ee0597),
the commit the MathML Core text is pinned at elsewhere in the suite, carried as
eighteen runs in `transform.c`. No browser was probed for it.
`GLAYINLINE_TEXT_WRAP_BALANCE` implements CSS `text-wrap-style: balance` for
static-width paragraphs. It preserves the greedy line count for groups of up to
ten resulting lines, balances each forced-break group independently, and uses
the ordinary greedy breaker for longer groups. Under a line clamp (`max_lines` cutting text off) it follows
css-overflow-4: the lines are broken as `stable`, the text is cut after the last line kept and room is made for the
truncation mark on that line, and only then is what is kept balanced, each forced-break group as its own set with the
mark counted on the last line. The kept lines stay as many, so the clamp point does not move; balancing everything
first and then cutting would keep less text (`LayoutBalanceClamp`).
The Ghoti `pretty` policy uses the same bounded optimizer;
`avoid-short-last-line` is a separate final-line adjustment: if the last line
uses less than one third of its available measure, the breaker moves the
smallest trailing word sequence from the previous line that reaches the
threshold while both lines still fit. Moves are considered only after
whitespace break opportunities; if there is no whitespace boundary or no move
that fits, the greedy breaks remain. That one-third threshold is Ghoti's
deterministic user-agent policy. These two
styles therefore have documented Ghoti behavior even though CSS leaves their
optimization details to the user agent. The adjustment preserves the greedy
line count and never moves text across a forced break. Static-width balancing
and last-line adjustment include position-dependent tab stops, ruby-reserved
advance and AUTO ruby overhang, autospace, and text-spacing trims when scoring
candidate lines. Callback-constrained flow supports the same balance and
pretty policies. Its callback contract requires repeat-safe output for identical
arguments and allows hypothetical ranges and heights to be queried in any
order. The flow planner retains the greedy line count within each forced-break
group and commits a candidate only when it preserves the next group's block
position. It searches groups of at most ten lines under a bounded candidate
budget; longer groups, exhausted searches, and groups without a better valid
candidate retain their greedy breaks. `avoid-short-last-line` also considers
whitespace moves in callback-constrained flow and commits only when the moved
lines fit and the following group keeps its original block position. Candidate
callback errors or invalid bands make that candidate unavailable; errors from
the initial committed greedy layout still fail the layout. Unit cases cover
short text, unbounded width, each added value, line counts, forced-break groups,
tabs, annotations, callback-provided bands, clear-position retries, and bounded
speculative callback work for `avoid-short-last-line`.
The Chromium oracle compares balance geometry at multiple measures and for
different paragraph lengths, and checks CSS parse support for all values. It
does not claim a geometry match for `pretty`, whose optimization
is user-agent-defined. Chromium 154 accepts `pretty`; its geometry is reported
as non-comparable. Chromium 154 rejects `avoid-short-last-line`; the oracle
reports that fact and checks local validity without presenting it as a browser
match. The forced-break group case is also unit-tested because Chromium 154
does not balance a later group after a forced break in the corresponding
probe.
`GLAYINLINE_TEXT_WRAP_STABLE` uses the ordinary greedy breaker, which already makes
each break without considering later lines; Chromium compares that equivalence
in the CSS matrix.
**The CSS Text 4 text.** What this library takes from CSS Text Module Level 4 is the Editor's Draft in the
w3c/csswg-drafts repository at commit 0dd8e5bd9128c2779631822ed8645c07ad9b2ee4, `css-text-4/Overview.bs`
(`tools/css-text/fetch.sh` fetches it and checks its SHA-256; sections below are cited by their headings in it).
An earlier draft of this section was written against the 14 August 2026 Working Draft, which differs: it has
neither `text-autospace-size` nor the per-position `text-spacing-trim` keywords.
The autospace gap is the number of "Inter-script Spacing Amount: the `text-autospace-size` property" times 1ic,
0.125 until `text_autospace_size_set` says otherwise (a size of 0 is a legal value, so it has its own flag; a
negative one is refused). `ic` is the CJK advance measure: the advance of U+6C34
(水) in the first face of the span's list that maps it, set upright in a vertical paragraph, and the span's
size (1em) when no face does (the pinned text's own note says to use 水's advance; it also says a font whose
水, 卜 and 一 differ in advance has proportional ideographs and no reliable fullwidth width, which this does
not check). It is measured once per span, from the face and not from the ideograph beside
the gap. The text says nothing about which side of the boundary the space goes, and this puts it after the
left character, as Chromium does. The half-ideographic trim of `text-spacing-trim` uses the same `ic`.
`text-autospace` implements the spec-default `normal` (ideograph-alpha plus
ideograph-numeric) and `no-autospace`, with spacing at direct same-line
boundaries and in intrinsic sizing. Where the two characters are at different bidirectional levels the pair that counts,
and the place of the gap, are those of the reordered line: the text of the deeper level is taken whole, as if no
line broke in it. Chromium 154 compares normal, disabled,
both boundary directions, numeric boundaries, and suppression by a space or
fullwidth Latin. `ideograph-alpha` and `ideograph-numeric` are available as
options too, but Chromium 154 rejects those keywords, so those individual
modes currently have no browser differential. `replace` (`text_autospace_replace`) is built, with no
browser differential either: one U+0020 between an ideograph and a letter or number that the mode spaces
becomes the gap, with no word spacing and no justification of its own; a space of any other kind, or two,
leaves the pair as under `insert`, the default. `math-auto` is not in the pinned text and is not built.
**`punctuation` is not built.** The pinned text gives it only "in this level, if the element's content language
is French, narrow no-break space (U+202F) and no-break space (U+00A0) is inserted where required by French
typographic guidelines", and the guidelines are a link to an archived page that is not part of the pin and could not
be read; building it would mean writing those rules from memory.
`text-spacing-trim` takes the pinned text's grammar: a keyword for each of three positions, line start
(`space-start`, `trim-start`, `space-first`), between pairs (`trim-adjacent`, `space-adjacent`) and line end
(`trim-end`, `space-end`, `allow-end`), and the single keywords `normal` (`space-start trim-adjacent
allow-end`), `space-all`, `trim-both` and `trim-all`. `text_spacing_trim` is one of the single keywords, or
`GLAYINLINE_TEXT_SPACING_TRIM_POSITIONS`, which reads `text_spacing_trim_start`, `_adjacent` and `_end` (their zero
values are the initial value's; the caller supplies the keywords the CSS omitted-value rule fills in).
The positions behave as "CJK Punctuation Spacing: the `text-spacing-trim` property" and its subsections say:
adjacent opening and closing marks collapse by the pair rules in "Fullwidth Punctuation Collapsing" under
`trim-adjacent` and not under `space-adjacent`; an opening mark at a line start is half-width under `trim-start`,
and under `space-first` on every line but the first and those after a forced break (the keyword's own text says
"otherwise as space-start" while the summary table says "trim others", and the table is followed, as Chromium
does); a closing mark at a line end is half-width always under `trim-end`, only if the line does not otherwise fit
under `allow-end`, and never under `space-end`; `trim-all` trims every opening, closing and middle-dot mark
wherever it is, and takes no end trim on top.
The classes are "Text Spacing Trim Character Classes". Colon and dot marks (U+FF1A, U+FF1B, U+3001, U+3002, U+FF0C,
U+FF0E) are closing or middle-dot by the table there: Simplified Chinese closing and closing, Traditional Chinese
middle dot and middle dot, Korean and Japanese middle dot for the colon and closing for the dot; no content language
reads as Simplified Chinese. `content_language` has values for these (the text lets the UA also use the font, which
this does not). What the text leaves open, and what is chosen: it gives no amount for a middle dot under
`trim-all`, so it is what the face's half-width form gives, as for the other marks; for a face whose fullwidth punctuation is
proportional it says "the UA must not add or remove space to these glyphs", which is how a mark whose advance is not
within an eighth of the ic is left alone under every value. **What a mark gives up is what its face says is blank**: the
difference its `halt` feature makes, or `vhal` where it is upright in a column, to its advance and to the place of its
ink, so that an opening mark's ink moves back over the half that goes and a closing one's stays. A mark its face has no
half-width form of stays full-width. The text only permits the features ("may use"), and leaves open what is done
without them; the CSS Working Group resolved (csswg-drafts issue 8293, 2024-01-10) to use the feature where there is one
and to go on discussing a synthesis, and neither pinned browser trims such a mark.
**Per span.** The three properties apply to text and are inherited (the pinned property tables), so each
`GLAYINLINE_TextStyle` carries the computed values of its element in `spacing`, each group with a flag that says it is
given, the paragraph's `ParagraphOptions` values being what is not given. The pinned text gives the spacing at an element
boundary to "the innermost element that contains the boundary" (under `text-autospace`); it states no such rule for
`text-spacing-trim`, so the same rule is used for it by analogy. A boundary between two sibling spans lies in their
nearest common ancestor, and one between a parent's text and a child span lies in the parent; neither is "inside" the span
a flat list would put it in. The caller, who has the element tree, therefore gives each span `start_boundary`: the values
of the element that contains the boundary at the span's start (not given: the paragraph's), which decides the autospace gap
and the adjacent-pair trim between the previous span's last character and this span's first. The span's own `spacing`
decides everything inside its text, and the line-start and line-end positions at its characters. The first span's start is
the paragraph's start, with no boundary. A gap across one space (`replace`) takes the rule for the two characters it lies
between. Tests: `ABoundaryBetweenSiblingsTakesTheValuesOfTheirAncestor`,
`ABoundaryBesideAChildSpanTakesTheParentAndTheChildKeepsItsOwnInside`,
`ASpacingValueNotGivenIsTheParagraphsAndTheStartBoundaryDefaultsToIt`, `TextSpacingTrimAtABoundaryFollowsTheSameRule`.
Unit cases cover each position separately, the single keywords as their positions, the language table, and
`text-autospace-size`; the Chromium CSS probe confirms the accepted and computed values it accepts. Chromium
accepts `normal`, `space-all`, `space-first` and `trim-start` and Firefox 153.4 none, so `trim-both`, `trim-all`
and the per-position keywords have unit tests and no browser differential. Its `vertical-text.ttf` fixture
includes same-shape `halt` and `vhal` alternates, and Chromium produces the same geometry for
`normal`/`trim-start` as for `space-all` in the trim-sensitive cases; the probe checks that no-op against explicit
baselines and labels those measurements inconclusive; it does not count them as browser matches.

Adding `text_spacing_trim` changes the public `GLAYINLINE_ParagraphOptions` layout.
The package, SONAME and symbol namespace therefore move to ABI major 7; callers
must rebuild against the matching `ghoti.io-font-0` headers and library.

Resolved decoration geometry is implemented for underline, overline and
line-through, including byte-range selection and glyph-ink gaps. The caller
supplies the resolved offset and thickness and paints the returned rectangles;
CSS cascade, decoration style/color, font-derived offset/thickness and text
decoration propagation are outside this API. A pinned Chromium comparison
covers horizontal underlines with `text-decoration-skip-ink: none`, `auto` and
`all` for the bundled fixture font. The `auto` result is browser-specific and
the library currently follows this pinned Chromium behavior. Unit tests cover
overline, line-through and selected ranges, but browser comparisons do not yet
cover those lines, vertical writing, multiple decorated inline boxes, or
line-edge behavior. Those remain explicit oracle coverage gaps.

Chromium and Firefox 153.4 reject the tested `hanging-punctuation` values, so
that behavior has no pinned browser oracle; CSS Text 4's text and its tests are the oracle
(see **Hanging punctuation**, below). Shaping-facing CSS such as
`font-optical-sizing`, plus `initial-letter`, also remains outside the current
oracle matrix. `text-combine-upright` is held to both browsers by probe (below) and to unit tests.

**Hanging punctuation.** `GLAYINLINE_ParagraphOptions.hanging_punctuation` is CSS Text 4's `hanging-punctuation`. A
glyph that hangs has its advance taken as a negative margin: it takes no room in the fit, the line's extent,
alignment or justification, and is drawn outside the edge (ink overflow). The piece of the inline box the mark is in
reaches out over it, and those of the boxes around that one do not: the negative margin is that box's
(`GLAYINLINE_BoxPiece::hung_low` and `hung_high` say how much of a piece it is). At the start it is a trim of the whole
unit, so it rides on the text-spacing trim and is clamped like it; at the end it is taken off the last non-space unit
of the line, ahead of any text-spacing end trim, which it replaces. `first` hangs an opening bracket or quote (Ps, Pf,
Pi, the ASCII quotes) or U+3000 at the start of the first line; `last` hangs a closing one (Pe, Pf, Pi, the ASCII
quotes) at the end of the last line (one that only spaces and forced breaks follow); `force-end` hangs the table's
stops and commas at the end of every line; `allow-end` hangs one only by what does not fit. At most one character
hangs at an edge, a mark that is more than one code point does not, and an inline box's edge, or a cloned edge,
between the glyph and the line edge keeps it in place. Both intrinsic sizes leave out what hangs without condition
(`first`, `last`, `force-end`); what hangs only on need (`allow-end`) is in the max-content size and not in the
min-content one (CSS Text 3, 8.1). `first` and `last` are the lines of an element, not of a paragraph: with
`first_line_is_later` the paragraph hangs no opening mark, and with `last_line_is_earlier` no closing one, which a
caller sets on the anonymous blocks of an element that do not hold its first or last formatted line. A hanging glyph is drawn to the left
of a left-to-right line's start and of a right-to-left line's end. **The edge is the visual one.** The mark that hangs is the one the line's visual order puts at the start or end
edge, whatever level it is at: a stop after right-to-left text in a left-to-right paragraph, or a span's override
over the first or last mark, hangs where it is drawn (the start edge is the left in a left-to-right paragraph, the
right in a right-to-left one). A paragraph whose units are all at the paragraph's level takes the logical first and
last unit, as before; one with units at other levels finds the edges for each candidate line by UAX #9 L2, without
allocating (reversal happens at each level from the lowest odd one on the line up). Padding or a border between the
mark and the edge keeps it in place, the one on its far side does not: a box's far-side edge stays in the line. A
line's advances come from the units' own widths in the break scan and from the measured ones in placement, which
differ only where `text-spacing-trim` has also trimmed that mark. Balance scores the lines with
their hanging glyphs left out, so it agrees with the fit.

**Locations in the design space.** `GLAYINLINE_TextStyle.variation` puts every
face of the span's list at one location, and `face_variations` puts each at its
own (one entry per face; a face the font provider adds is at `variation`). A
location is in one face's normalized coordinates, and CSS clamps the weight,
width and slant to each face's own range, so a list of several variable faces, or
of variable and static ones, needs the second: font refuses a location with more
coordinates than a face has axes. Every use of a face reads its own entry: the
shaping (`font`'s `face_variations`, which also reads a borrowed mark's base at
the base's location), the ink, the line metrics (`MVAR`) and the ligature carets.
Each `GLAYINLINE_LineRun.variation` says where its face was used. The unit tests
hold it with `variable-hvar.ttf`, whose weight moves advances, outlines and the
ascent; the ligature carets have no fixture with a caret list and are read
through the same lookup.

**`font-size-adjust`.** `GLAYINLINE_TextStyle.size_adjust` is CSS Fonts 5's
property: each face of the span's list is set at the span's size times the aspect
wanted over the face's own (its x-height, cap height, "0" advance, or U+6C34
advance across or down, over its em), read at the face's location (an `MVAR`
x-height or cap height moves with it), and `from-font` wants the first face's
own. Each run says the size its face is set at (`GLAYINLINE_LineRun.size`), and
its glyphs, line metrics and carets are at that size; a line height given as a
multiple and the span's other lengths stay with the span's size, as the
specification has it. Two things were decided by measurement, in the pinned
oracle images (Chromium 154 and Firefox 153.4):

- *Each face by its own metric.* The specification normalizes each font's used
  size by its own metric, and Firefox does: a fallback face (DejaVu Sans, x-height
  0.547) under `font-size-adjust: 0.26` is reduced to 0.52 of its size, and
  `from-font` changes it. Chromium applies the first face's ratio to every face
  (the fallback is halved, as the first face is, and `from-font` leaves it
  alone). This library follows the specification and Firefox; with one face the
  three agree, and the CSS differential holds the six one-face cases to Chromium.
- *A metric the face does not have.* The specification leaves it open (its issue
  6384). This library takes what CSS Values 4 has for the matching units. An x-height
  or cap height the OS/2 table does not give is the top of the "x" or the "H", as in
  both browsers (Chromium 159, Firefox 162); without an "x" it is the "o" less its
  overshoot, the heuristic of that section. Where no letter shows it either, it is
  0.5 em for ex and ch, the ascent for cap, 1 em for ic. Both browsers take the
  ascent for cap and 1 em for ic; for ex Firefox has 0.5 em, and Chromium the ascent.
- *One x-height.* `glayinline_face_height()` is the number for `font-size-adjust`,
  `vertical-align: middle` (half of it above the baseline), `text-box-edge`,
  `line-fit-edge` and an initial letter, and the one a caller's `ex` should have: in both browsers `middle`
  is half an `ex` for every face measured, whatever stands in for the metric.

**`size-adjust`.** A face that a style sheet describes may have a multiplier of its own
(`gfnt_face_size_adjust()`): it is applied where the face's size is decided, so everything that comes of the size
(advances, line metrics, decorations, an initial letter's height) has it. Under `font-size-adjust` it is part of the
metric that is matched and of the size alike and so cancels, except that `from-font` wants the first face's metric with
its multiplier (CSS Fonts 5).

**Size 0.** A span at `size` 0, or with a `font-size-adjust` aspect of 0, is valid: its
glyphs have no advance and draw nothing, its run reports size 0 and has no ascent or
descent. Its `letter_spacing` and `word_spacing` still add, and a line height given as
a length still counts while `normal` adds nothing. Chromium 154 and Firefox 153.4 agree
on each of these (a box of `AB`, a size-0 `XY`, `CD` is as wide as `ABCD`; with
`letter-spacing: 5px` on the `XY`, 10px wider; with `line-height: 60px` on it, a 60px
line; and `font-size-adjust: 0` is the same as `font-size: 0`). A negative size, or a
non-finite one, is refused. The scale the API chooses (section 3) takes its reference
size and its smallest and largest em from the spans that have a size, and a paragraph
with none has no em to scale for.

**Features per face.** `features` is one list for every face of the span's;
`face_features` gives each face its own, which `font-variant-alternates` needs
where `@font-feature-values` names a value differently per family. A face the
font provider adds takes `features`. Ranges are the span's in both, and follow
the text through `text-transform` and the selectors `font-variant-emoji` adds.

**Emoji presentation.** `GLAYINLINE_TextStyle.font_variant_emoji` is CSS Fonts 4's
`font-variant-emoji`. It touches only the Emoji Presentation Participating Code
Points, the code points that begin a sequence of Unicode 17.0.0's
`emoji-variation-sequences.txt`, carried as runs in `emoji_presentation.c` with the
file's SHA-256. Under `text`, `emoji` and `unicode` such a code point is shaped as if
U+FE0E or U+FE0F followed it, and a selector in the text wins over the value. The
selector is added only where the face that will draw the character has a sequence
for it in `cmap` format 14. Font's shaper takes such a selector into the character's
glyph. One the face has no sequence for would be drawn as the face's space, and its
cluster merged with the character's, where the text has no selector to own it.
Clusters, stretches and feature ranges come back in the text's own indices. The
spec leaves the interaction with font fallback unspecified. Here a grapheme cluster
asks for a presentation by its first code point, through the value or a selector of
its own. It takes the first face in the span's list that covers it and draws in that
presentation: a face with `COLR`, `SVG `, `CBDT` or `sbix` for emoji, a face without
them for text, and the list's order when none does. Where a span's faces include both
kinds, such a cluster is shaped as an item of its own, so text beside it keeps the
list's order. Font's `GFNT_FontProvider` has no presentation to go on. So the
paragraph takes a provider of its own, `ParagraphOptions.presentation_provider`. It is
asked about the first code point of a cluster that asks for a presentation, when no
face in the list maps it and draws in that presentation. The face it returns joins
the list and is ordered with the rest. A paragraph with such a provider is cut at
presentation changes whatever its spans' faces are, since the provider may add a face
of either kind. No browser comparison holds this.

**Capitals and positions.** `GLAYINLINE_TextStyle.caps`, `position` and
`forbid_synthesis` are CSS Fonts 4's `font-variant-caps`, `font-variant-position`
and `font-synthesis-small-caps`/`-position`, handed to `font`'s shaper, which
decides what stands in for a feature the face lacks (`font`'s design 9.5.1): a
synthetic small capital or sub- or superscript, its advance and offset already
scaled. The layout carries each glyph's `synthetic` flag and each run's
`small_caps_scale` and `position_scale` out (`GLAYINLINE_PlacedGlyph`,
`GLAYINLINE_LineRun`) for the painter, draws a synthetic glyph's ink box at that
scale, and tells the shaper the span's size in CSS pixels (through
`css_px_per_unit`, §3), which a synthetic position's scale depends on: 0.82 up
to 20 px, two thirds from 45. Hyphens and ellipses are shaped with the same
style. No browser comparison holds these: the numbers are `font`'s (Chromium
draws synthetic small capitals at 0.7 and synthesizes no positions, Firefox
draws capitals at 0.8; `font` draws them at the face's x-height over its cap
height), so the unit tests hold the layout to `font`'s own shaping of the same
text. Each should be added only with named CSS cases and an explicit
comparison boundary. Optimal (Knuth–Plass) line breaking has no CSS browser
behavior to match, so it is documented separately from this list.

**Inline box edges.** An inline box (`<span>` with margin, border or padding) takes room at the start and end of its
content: `GLAYINLINE_InlineBox.edge_start` and `edge_end`, each the sum of the three, an inline-axis length, signed.

- **What they do.** The first unit of the box's content is `edge_start` wider before it and the last `edge_end` wider after,
  nested boxes adding up, in the widths every consumer uses (breaking, balancing, min- and max-content, the line's measure,
  justification's room), so a break cannot fall between an edge and its text, the start edge goes to the next line with its
  text, and the end edge stays on the line the text ends on. Nothing else about breaking changes: the opportunities are the
  text's.
- **What a run reports.** `edge_before` and `edge_after` are outside `pos` and `advance` (the run is still the glyphs), in
  visual order. A decoration therefore covers the text and not the
  edges, as CSS draws it. `Line::extent` counts them. A caller paints an element's background and border from the
  runs of its spans: it knows its own nesting, and each run says how much room of the edges there is on each side.
- **Which side.** The box's own `direction` says (CSS 2 section 8.6), not the way its text reads: the start edge of a
  left-to-right box is on its left, over Hebrew too. It is drawn on the line the content begins on, and the end edge on
  the line it ends on, so a right-to-left box wrapped in a left-to-right paragraph has its right edge on the first of the
  two. Where reordering breaks a box into pieces on a line, the left edge is outside the leftmost and the right edge
  outside the rightmost. Chromium 154 and Firefox 153 do the same; CSS Writing Modes 4 section 2.4.5 words this by the
  parent's direction, which neither follows.
- **Reordering fragments** (CSS Writing Modes 4, 2.4.4). A box is in fragments where text outside it would come between
  parts of it on an infinitely long line: each bidi paragraph's units are put in UAX #9 L2 order once, at creation, with
  the isolate controls at their levels and the white space before the paragraph's end at its level (L1), and each box
  keeps the units at which a new fragment of it begins. Each fragment is a `BoxPiece` of its own, even on a line where
  breaking puts two side by side. Under `box-decoration-break: clone` each fragment also has both edges, as the
  property's definition says (CSS Break 3): the units on either side of a fragment boundary carry the end and start
  edge in measuring, and the line draws them where the two fragments meet. Under `slice` a fragment boundary has no
  edge.
- **After a space that hangs.** A box's end edge after a collapsible space at a line's end stays against the text before
  it (the space is removed and the edge is not), and is part of the line's extent, but it does not count in whether the
  line fits: it hangs as the space does, so the line can be as much wider than the room as the edge. In the middle of a line
  the edge follows the space and counts. An end edge after text that a break follows (a hyphen, say) counts. Both are
  what Chromium 156 does, measured with a monospace font by sweeping the container's width across the threshold.
- **A forced break ends the bidirectional paragraph** (UAX #9, rule P1), as in Chromium: neutrals and inline objects
  before a preserved newline resolve against the end of their own line, not the next line's text. Every paragraph keeps the
  first one's direction (under a block's `plaintext`, its own), and a span's or box's `unicode-bidi` is opened again after
  the break.
- **A start edge at what hangs.** A box that begins with a forced break, or with the space a line wraps at, has its start
  edge on that line, on the run of the break or the space itself (Chromium 154). An end edge after what hangs stays
  against the text before it, unless its box starts in what hangs.
- **A tab** goes to its stop from where the start edge ends.
- **Cloned edges** (`box-decoration-break: clone`: the edges repeat on each line a box is broken over). Each unit of a
  cloned box's content knows what a line that starts, or ends, at it takes besides: the start edge for a unit after the
  box's first, the end edge for one before its last. A line's first unit has that room before it, and its last (that does
  not hang) has the other after it, in the line's extent, in every width consumer, and as a candidate end in breaking (a
  break is only taken where the cloned end edge fits too). A line that ends at a hyphen has the end edge after the hyphen.
  min-content counts what each word's line would repeat; max-content, the one line's.
- **Empty boxes.** A box with no text of its own (`start` equal to `end`, or holding only such boxes or white space that
  collapsed away) keeps its place:
  both edges take room there and its strut counts on that line. It goes with the text that follows it, except where a
  line may wrap between it and the text before, or it is inside a box that ends there: then it stays with the text
  before. Where a box holding it starts its text at that point, it goes with that text. Chromium does the same
  (probed with `XX <span></span>YYY` and its variants).
  At the end of the text it follows the last character; after a final forced break it is on the last line, which holds
  nothing else.
- **Lines with no height** (CSS 2 section 9.4.2). In a paragraph with boxes, a line that holds only boxes without edges
  and white space that collapses away has no height, and no strut counts on it. An edge of 0 counts as none, so a
  border that a negative margin cancels exactly does not keep a line. A paragraph with no boxes is unchanged: an empty
  one is a line of its font's height.
- **Box pieces.** `GLAYINLINE_Line::boxes` says where each box is on a line, so a caller need not work it out from the
  runs: its start and length along the line (the edges drawn there and everything inside included, margins too, since
  an edge is one sum), which edges are there, and its content area from its own first face. A box has more than one
  piece where other content comes between its parts after reordering; parts that end up side by side are one, although
  CSS Writing Modes 4 section 2.4.5.1 counts them as two when only line breaking brought them together. A space that
  hangs is inside its box's piece, whose end edge follows it (CSS Text 3 8.1: it "is still enclosed inside its parent inline
  box"); a removed space or a forced break is outside the piece of a box that has other text on the line. A truncated line's ellipsis is in no box.
- **Not covered.** An annotation's own text (ruby) has no
  boxes. A reshaped stretch at a line's edge (§2.9) is not reshaped when an edge lies inside it. Ruby over a base that spans
  an edge is placed from the base's glyphs, so it ignores the room between them (not yet pinned by a test). A truncated line's
  ellipsis does not get the end edge after it.

### 2.9 Reshaping at a line break

`font` flags, per glyph, a cut of the text just before its cluster that would change the shaping (its design, 9.3.1).
At creation each unit that begins at such a cut, in a run shaped together with the unit before it, is marked
`Unit::unsafe_before`, and each run keeps the script its item was shaped as (a stretch of Common characters would be
itemised as another script on its own) and an id for the shaped face run it came from.

A line [a, b) is reshaped at its first unit if that is marked, and at its end if unit b is. The stretch is the chain of
units that follow the first (or precede b) that are marked in turn, to the line's other edge, and the two meet in one
stretch when they touch. The text beside the stretch goes with it, so that a letter at the line's edge keeps its joining form (the
characters are shaped "as if the word were still whole": CSS Text 3, #word-break-shaping); a ligature
or a context of the font across the cut is gone. Each is shaped again with the item's script, its direction, the one face of its run at its
own location, and the span's features cut to the stretch; the glyphs replace those units in a slice of their own
(`ReshapeWindow`), or in one for each run where the stretch is text that several spans were shaped together for (each draws its
own, as in the paragraph), letter-spacing is added once to each cluster, and the line's natural width changes by the
difference, so that alignment, justification and truncation see it. Hit testing, ink and the output's clusters come
from the new glyphs.

A stretch can be more glyphs alone than it was in the paragraph, any number more (a font may write a letter in one glyph
beside another and in many alone), so the layout's block of glyphs, made for the paragraph's, grows where one is
(`make_growth_room()`).

A collapsible space at the end of a line is removed (CSS Text 3, 4.1.2), and what is not there sets nothing: a letter
is not kerned with it, nor has it the form a font gives it before a space. That holds at the end of the text and before a forced
break, where Chromium does so and Firefox keeps the kerning in the fonts it kerns with spaces. The text before such a space is
shaped without it at creation (`glayinline_lay_measure_without_spaces()`), the stretch being the one above, and the letter's unit
takes the difference (`Unit::space_kern`): the break search, the content sizes and the balancing add up units and need no rule of
their own. Placement gives the letter its own length; where the glyphs are others without the space, the
line's end is a stretch as above.

Where a line wraps at the space, the letter keeps its kerning, and the line fits by it. Both browsers do so in a line aligned to
its start, and both have it in the min-content width, wherever they kern with spaces at all. In a line aligned otherwise
Chromium drops it with some fonts, so that such a line can break elsewhere; Firefox does not, and here `text-align` has no part in where
a line breaks. A space that is kept (`pre-wrap`) keeps its kerning too, and text in upright vertical runs is not measured so.

A stretch is left as the paragraph shaped it when it holds anything the line adds to a unit afterwards that the new
glyphs would lose: a space (it hangs, collapses or takes justification), a tab, an inline object, a composition, ruby
or `text-spacing-trim` room, a unit of an upright vertical run, text that was not shaped together
or more than 512 code points; and in a justified paragraph, when the justification is between every character, there
are kashida points, or the stretch holds an ideograph. That is today's behaviour for those lines, never worse.

Held to by `LayoutReshape` in the unit tests, against the font shaping the line's own text directly (with the rest of the
word beside it, for letters that join): a context
that the cut breaks (`ss03` of the ligature fixture), the joining forms of an Arabic word broken between its letters
(one letter to a line, three to a line, a stretch at the start with units after it), a stretch of Common characters,
a truncated line, letter-spacing, a word of two spans in both directions, and a justified line whose reshaped edge changes the width. Not exercised by any
fixture, so the code is there without a test that fails without it: the span's features reaching the stretch (every
feature of the fixtures that alters a glyph also stops the context that flags the cut), a stretch with a hanging
space, a tab, or an upright run, a ligature made over the edge of two spans, and right-to-left letter-spacing (Arabic takes none).

### 2.10 Breaking and spacing decisions, from the browsers

Each was measured in Chromium 154 and Firefox 153.4 (`repro/layout-trailing/`, the pixel-strip harness for Firefox)
before it was written down; where they differ the specification, or one browser's reading, is named.

- **Spacing after a line's last character counts.** `letter-spacing` and `word-spacing` after the last character are
  part of the line's width for fitting, alignment and the box (a right-aligned "AB" at `letter-spacing: 10px` ends
  10px short of the edge, and "A A" does not fit where the spacing before the last letter alone would). Both
  browsers agree; the layout already did so, and keeps it.
- **A cluster that does not fit still gets a line of its own** under `overflow-wrap: anywhere` and `break-word`:
  "ABCD" in half a letter's width is four lines, one cluster each, with the spaces after a cluster hanging off it
  (both browsers). Without those properties the word overflows whole. `word-break: break-all` and
  `line-break: anywhere` already broke between every pair they allow.
- **`word-break: break-all` judges a cluster by its base character**, so a letter with a combining mark after it
  still breaks from the next letter. It also has every letter, numeral and dictionary-broken character as an ideograph
  (CSS Text 3, 5.2), so a line ends before the backslash of "X\" and after the closing bracket of ")X"; **`keep-all`** keeps letters, numerals, ideographs and Hangul syllables and
  jamo together, so Hangul next to Latin is not broken. Held to the 36 texts of `repro/layout-trailing/g22.json`
  on which the two browsers agree (the ones where they differ, such as break-all between punctuation, are left out
  of the test). Thai under `keep-all` is not: the browsers break between its words, and the layout has a dictionary only when
  the caller gives one (`sa_break_provider`).
  **`manual`** (`GLAYINLINE_WORD_BREAK_MANUAL`) is `normal` without lexical breaking (CSS Text 4): class SA is broken
  as AL, so the provider is not asked and an SA run breaks only at a space or U+200B the author put there.
- **Justification widens every word separator**, no-break space included (both browsers); a space and the
  ideographic space (Chromium widens U+3000, Firefox does not) as before. **Ideographs:** Chromium widens after each
  ideograph, Firefox none at all under `text-justify: auto`, so there is no common behaviour; the layout keeps
  Chromium's (`AUTO`), and its extra gap before an ideograph that follows a non-space, which Chromium does not make,
  stays until measured to cause a difference.
- **Soft hyphen after an ideograph:** Chromium keeps "日\u00ad本" on one line in a column that holds one of them
  (the soft hyphen takes away the ordinary break), Firefox breaks it there. No common behaviour: `MANUAL` follows
  Chromium and `MANUAL_PANGO` the other, as before.
- **The hyphen's face.** The pinned CSS Text 4 ("Hyphens: the `hyphenate-character` property") says `auto` should "find an appropriate string
  based on the content language's typographic conventions", and its hyphenation section says a soft
  hyphen's hyphen is "styled according to the properties applied to it"; neither names a font or says what happens when
  the font lacks the glyph. With the text silent the whole family list is looked through (as `vector` does): the hyphen
  is U+2010 from the first face of the span's list that has it, else U+002D from the first that has that, else U+002D
  in the first face; the run says which face (`face_index`, `fallback`). Untested: that the hyphen's measured width is
  the chosen face's (the fixtures' faces all have one width).

### 2.11 Line boxes of segments, resuming and stopping

`glayinline_paragraph_layout_boxes()` lays a paragraph into line boxes whose free room is a list of segments
(`GLAYINLINE_LineBoxFn`); `glayinline_paragraph_layout_flow()` is the same loop with one segment per box, so there is one
filling loop (`src/layout/boxes.c`) and the one-band flow, held to what it gave before by its tests and the gates, is a
case of it. The full contract is in the header; what is decided here:

- **Each segment is a line** for breaking, bidi, alignment, justification, tab stops, hyphen and indent; a box's lines share
  a block position, a thickness (the tallest line's) and a baseline. The text goes into the segments in the paragraph's
  direction. A segment the next piece does not fit in is skipped and the text tries the next; a forced break ends the box.
- **Resuming** starts at a byte that begins a unit. The paragraph keeps no count of lines between calls, so the caller gives
  `line_base`, the lines the calls before this one placed: the first line this call lays out is that line, and the first-line
  indent (or the hanging one, which is every line but the first) goes by it. A resume with no line placed is line 0, a first
  line. **Stopping** ends where no box has room below the block limit: the lines placed are the result
  (possibly none), `next_byte` is where the text goes on.
- **Anchors** (`GLAYINLINE_FlowOptions::anchors`) are places in the text where the caller puts something that lines go
  beside: floats (CSS 2 9.5.1). A paragraph knows nothing of floats, so the flow reports events and the caller answers: an
  anchor is *met* on a line, or, having waited, is *below* it; a *line's end* may move the next one down (`clear` on a
  `br`). `src/layout/flow_anchors.c` says which line an anchor is on and what is before it.
  - *One pass.* A line that something is put beside is asked for again; if it then ends before an anchor that was met,
    that one is *dropped*, the line gets its room back and still ends where it did, and the anchor is met again on the next.
    What the caller held is undone by one event that says "this one and all after it", which begins every flow too, so a
    flow that lays its text more than once needs nothing else. The cost is a line laid again for each float beside it.
  - *A line with a float of its own stays where it is.* A line that nothing fits on goes down past the floats that were
    there before it, but the word that a float was met in overflows beside that float. Chromium 159 and Firefox 162
    both do so.
  - *What is before an anchor* is the text without the collapsible space at its end, and the edges of the boxes that begin or
    end before it. Two edges are where the browsers differ, and both follow Chromium: the start edge of a box that
    begins on this line and holds the anchor counts, and the end edge of a box that holds it does not. A preserved space
    counts as far as there is room and hangs beyond it (CSS Text 3 4.1.2), as in Firefox; Chromium 159 counts it whole.
  - *Which line* is that of the text before it, a preserved space included, unless a forced break is there, a box that holds
    the anchor begins there, or an empty box before it goes to the next line. An absolutely positioned box after a preserved
    space is on the next line; a float is not, in both browsers.
    A box begins at the first of its text that did not collapse away. Where white space collapses across its start, `A <b> B`,
    the space in it "retains its soft wrap opportunity" (CSS Text 3 4.1.1) beside that of the one before it, and nothing
    ranks the two (5.1), so a line may end before the box or in it. It ends before it here, as in Chromium 159, and
    then "at its margin edge" (5.1): the box's start edge and every anchor in it are on the next line, which is the
    "current line" of CSS 2 9.5. Firefox 162 ends the line in the box, and leaves both on it.
  - *`text-wrap: balance`* where an anchor has something before it: lines moved by the optimiser would move the floats, which
    move the lines. CSS Text 4 balances the space that "remains after placing floats", so each forced-break group of two to ten
    lines is broken short of its room by the most that leaves it as many lines, found by laying the whole flow for each
    trial, every group's at once: about twenty flows, whatever the number of groups. Lines not more even than the greedy
    ones are not taken. Firefox balances these too; Chromium 159 keeps the greedy lines, against the text. Floats before
    all the text are around the lines, whose room is known, and those the optimiser balances.
  - *`text-wrap: pretty`* keeps the greedy lines there, as Chromium does; what it improves is the user agent's to choose.
- **A first line in another style** (CSS `::first-line`) is two calls on two paragraphs of the same text: one made with the
  first-line styles and options (its strut style, line height and sizes included), laid out one line with a stopping flow;
  and the ordinary one, resumed at that line's `next_byte` with `line_base` 1. There is no merged layout: hit tests,
  carets and range rectangles go to the layout that holds the line. The minimum and maximum content widths are the first-line
  paragraph's, which is what Chromium 156 does (it sets the whole text in the first-line style for both). The stop must
  be a unit start of the ordinary paragraph, or the resume is `ERR_INVALID`; units are shaping clusters, so a style can
  break it only by changing what the shaper reads or the text itself:
  - *Safe*: size, letter and word spacing, line height, vertical alignment, color, decoration (the shaper does not read
    them; pinned for spacing, height and alignment by the span-shaping tests). A break opportunity is always at a unit start.
  - *Can break it*: another face, `font-feature-settings`, `font-variant-*` and `font-kerning` (a ligature or cluster forms in
    one paragraph and not the other), and the language where it selects features. It matters only when the first line ends
    inside such a cluster, which only an emergency break (`overflow-wrap`, `word-break: break-all`) can do. Pinned with
    ligatures: a stop inside `fi` is `ERR_INVALID`, a stop after it is fine.
  - *Changes the text*: `text-transform` with a case mapping that changes the length (a sharp s) composes: lines report
    bytes of the source text, which both paragraphs share, and the expansion is one source character, so no stop falls inside
    it (pinned: a first line in uppercase stops after the sharp s, and the ordinary paragraph resumes there).
    `text-combine-upright` (vertical text) makes a composition one unit.
  - *Not units*: `text-autospace` and `text-spacing-trim` change gaps and trims, not clusters.
  - *The ordinary paragraph's `text-wrap`*: `glayinline_first_line_stop()` chooses the first line's stop when the ordinary
    paragraph is `balance` or `pretty`, so that the lines are even with line 0 counted in its own style. It lays the first
    line to the greedy stop and to each earlier break opportunity (the sixty-four nearest) that the ordinary paragraph can be
    resumed at, lays the rest of the ordinary paragraph from there, and keeps the stop whose lines, the first line's included, have the
    narrowest widest line, among those with no more lines than the greedy composition (equal scores keep the later
    stop). **The fallback is always the greedy stop**, which is the answer when the ordinary paragraph is not balanced, when the
    greedy stop ends the text, when the greedy composition is more than ten lines (the optimiser keeps
    greedy lines beyond that), and when a layout in the search runs out of the callback's budget or room
    (`ERR_LIMIT`: the best stop found so far is kept, which is the greedy one until a better is found). Vertical text is
    searched as a row is, the rest laid from the block position past the first column. Only a budget that the
    greedy layouts themselves overrun is an error. `avoid-short-last-line` needs nothing here: it acts on the ordinary
    paragraph, which is the rest of the text.
  - *Balance against the browsers*, measured 2026-12-06 with the pinned images (Chromium 156.0.8078.47, Firefox 158.0.1), a
    monospace face, four-letter words and `text-wrap: balance`. With `::first-line { font-size: 2em }` over 15 combinations of
    word count and width the two browsers agree on all fifteen, and this gives their lines for all fifteen (the unit test
    holds them). Both browsers break what follows the first line at the narrowest measure that keeps its line count, then
    greedily (22 words at 39 letters: 3/7/7/5, where the same paragraph with no first-line style is 8/7/7), so a flow resumed
    inside a forced-break group is broken so here, and the stop is the one whose composition has the narrowest widest line.
  - *Plain balance against the browsers*, the same measurements without `::first-line`. **The two browsers differ.**
    Chromium gives the variance optimum, with the earlier lines the longer where breakings are equally even (26 words at 39
    letters: 7/7/6/6); over 575 random paragraphs of two to six greedy lines it is the optimum in 565, and the narrowest
    measure that keeps the line count, broken greedily, in 416. Firefox gives that narrowest-measure breaking (7/7/7/5),
    differing from Chromium in seven of fifteen combinations. **Ruling: Chromium's.** Firefox's narrowest-measure-then-greedy
    breaking is a declared difference, not a defect (26 words at 39 letters: Chromium 7/7/6/6, Firefox 7/7/7/5). The reading of the
    specification's "balance the remaining space in each line box" that does not leave a nearly empty last line while the
    others could give it text is the one this implementation takes. A group of lines is broken by dynamic programming over its break points (`balance.c`), in
    the one-band flow and in a flow of boxes (where a box must come to the height it had, or the search of the other
    optimiser takes over), with no node budget to run out of; before this a flow of boxes with 26 words kept its greedy
    8/8/8/2 because its search spent its budget, and the one-band flow chose its breaks one at a time and got the order of
    equal lines wrong. `pretty`, a flow with a callback for its bands, and `word-break: auto-phrase` keep the earlier
    optimiser: an exact depth-first search over the breakings, scored by the variance of the line widths (of the space left,
    for balance). It has a node budget, and a paragraph that spends it is searched again by a dynamic program over the same
    objective instead of keeping its greedy lines: each place (a line's start, which line it is, how far down the flow it is,
    which is what a callback's bands depend on) is solved once, a line is scored by the square of its measure (the same order
    as the variance while the lines' total is constant), and the result is taken only if its exact variance beats the greedy
    lines'. Its own budget grows with the paragraph (eight measures per unit and line, at most 400000, then the greedy lines
    stay); in a flow of boxes the chosen lines are kept only if every box comes to the height it had. The 26 words in 39
    letters that the exact search left at 8/8/8/2 in boxes are 6/6/7/7 under `pretty` (the earlier lines the shorter on a
    tie) and 7/7/6/6 in a callback flow under `balance`. A word wider than the line keeps its own line, and a line narrower than
    any letter takes one word each, as the greedy breaking makes them; tests hold both.
  - **The line cap** also differs: the browsers cap the lines they balance, Chromium 156 at six (a paragraph of seven lines
    keeps its greedy lines; measured over 3 to 12 lines) and Firefox 158.0.1 at ten (eleven keeps greedy), and this
    implementation caps at ten, as Firefox does.
- **An initial letter** (CSS `initial-letter`, `::first-letter`) is built the same way, as ordinary paragraphs the caller
  puts together; the library answers the questions that need a face and the Unicode data.
  Which text is the letter is the caller's to say (CSS `::first-letter` is a selector over its boxes);
  `glayinline_first_letter()` finds it in one text node's text, by the pattern of css-pseudo-4.
  `glayinline_initial_letter_box()` gives the size to set the letter at, so its cap height spans `lines`
  lines, where its baseline sits and how far down the text beside it is kept clear (alphabetic alignment; the cap heights
  are OS/2's at each face's location, the ascent for a face without one). The caller makes the letter paragraph at that
  size, answers the body's band or box callback with its width over `[0, extent)`, and places it. Other alignments are
  `glayinline_initial_letter_box_aligned()`, and `initial-letter-wrap` is `glayinline_initial_letter_exclusion()` (both below).
- **`text-box-trim`** is a measurement on a finished layout: `glayinline_text_box_trim()` gives the amount to take from the
  first line box's over side and the last line box's under side. At the start it is the distance from the top of the first
  line box to its baseline, less the distance from the baseline to the over edge of the root inline box's font; at the end
  the last line's bottom less its baseline, less the under edge's. Chromium 156 was measured: `text` trims the half-leading
  (8 for a 20px face of ascent 19 and descent 5 at line height 40), `cap` and `ex` add the ascent less the cap height or
  x-height on the over side, `alphabetic` adds the descent on the under side, the trim is negative when the line height is
  below the face's own (-2 at 20px), a taller span on the first line trims more (15 where 8, by the 7px it adds above the
  baseline), `auto` is `text`, and `leading` was not accepted at all. The over edge may be `text`, `cap`, `ex` or an ideographic
  edge, the under edge `text`, `alphabetic` or an ideographic edge (the grammar's other combinations are refused); `leading`
  is accepted and trims nothing, which is what the specification says it is. The ideographic edges are the face's BASE
  baselines in the horizontal axis (script `hani`, then the table's default): `idtp` and `ideo` for `ideographic`, `icft` and
  `icfb` for `ideographic-ink`, which takes the em-box entry where the table lacks its own. Where the face has no entry the
  ascent and descent stand in, which CSS Inline 3 (Appendix A) permits for a CJK face. **Ruling (Corey, 2026-12-05)**, with the measurements of the pinned browsers (a face with and without a BASE table carrying idtp
  900, ideo -100, icft 750, icfb -50, text in a CJK character): Chromium 156.0.8078.47 does not parse `ideographic` or
  `ideographic-ink` in `text-box-edge` (`CSS.supports` is false; an earlier reading of it as `text` was a dropped
  declaration). Firefox 158.0.1 implements `text-box-trim`, and trims `ideographic` as `text` with or without BASE, and
  `ideographic-ink` as an edge box 0.8 times the ascent-plus-descent box about its centre line (a 1.0 em content area trims
  0.1 em more each side, a 1.2 em one 0.12), also with or without BASE: neither browser reads the BASE table, so the BASE
  reading here follows the specification alone. Without BASE, `ideographic-ink` here is the ascent and descent, which
  differs from Firefox's 0.8 box: a recorded divergence, since that box comes from an undocumented constant fitted from
  only two sets of font metrics. The Appendix's synthesis from the em box is a heuristic the user agent
  "may" use and is not done.
  A root style with `font-size-adjust` is measured at its adjusted size (the same factor the layout gives the face).
  **Vertical text** was measured too (Latin and CJK faces, all four modes): the first column's side is the over side
  (the right) in `vertical-rl` and the two `sideways` modes, and the under side in `vertical-lr`, the values are those of
  horizontal text, and a larger span on the line changes nothing, so the trim there is computed from the column's thickness
  with the root's content area centred in it (a column's baseline is its central axis, which cannot say more). The edge
  distances are the face's own in the caller's unit, not rounded to the paragraph's grid. The first and last lines are the
  layout's, so a flow of boxes that is laid out in pieces needs the caller to pass the piece that holds the line.
- **The search for room** is for a callback that gives no hints: it goes down by `search_step` (a quarter of the line
  box's height) and then bisects 14 times to the lowest position where the next piece fits, asking at the line's height and
  comparing each segment's room with the piece's width, measured once. A hint ("the answer is the same at this height for
  every top before it") is followed, and then the first position that works is exact.
- **Budget:** the callback is called at most `max_queries` times, by default `16 * (units + 1) + 4096` plus, with a stop and
  a finite block limit, four per step from the top to the limit (at most 2^24), so a tall shape with short text does not
  fail on the text. A spent budget with a stop ends the layout with `stopped_by_budget` set (distinct from the shape's end,
  where `next_byte` is short and the flag clear: a caller that would draw less than was written treats the flag as a
  limit failure); without a stop it is `ERR_LIMIT`.
- **A hint that lies** (not greater than the top, not a number, outside the range, or past a stopping flow's limit) is no
  hint; the layout goes on by its step, and every call is counted, so it costs time at most.
- **Limits:** a box has at most `max_segments` segments (64 by default, at most 4096); a callback that has more says so
  with `ERR_LIMIT` and is never cut short. Lines never outnumber units plus two.
- **A flow that stops at a byte** (`FlowOptions::end_byte`) lays the text from the start byte up to that byte as though the
  text ended there, and says it did not: the last line is not the paragraph's last (it is justified, as a line before the
  end is), a forced break at the stop leaves no empty line, and `next_byte` is the stop. It must be the first byte of a
  unit after the start, else `ERR_INVALID`; the text's length is no stop. A stop at a hyphenation point ends its line with
  the hyphen, whose width is counted like any other break's, so a line that would overflow with it breaks earlier. The
  justification rule changed with it: the last line a flow laid was always treated as the paragraph's last, and is now
  only where the text ended, so a flow that ran out of room justifies its last line too. It is the stop that composes a
  paragraph from parts in different styles.
- **A paragraph laid in pieces**, one for each column or page. A piece is a flow that starts at `next_byte` of the one
  before, and all of them together have the lines of one flow over the whole text, where every line has the room it had
  there. What the bytes alone cannot say:
  - *Where to stop* is asked at the end of each line box: a `LINE_END` event says how many boxes the flow has laid
    (`FlowEvent::box`), and an answer with `stop` ends the flow after that box. How many lines a column holds, and
    `orphans` and `widows`, are the caller's. With `FlowOptions::fragment` the box is the last before that break, and
    `hyphenate-limit-last` applies to it as to one the room ran out after.
  - *Where a box, a float or an empty box at the break is* needs no more than the byte: which side of a break each is on
    is decided by the text (`flow_anchors.c`), so what is on the line before is never laid again, and what is not is
    laid once. A test cuts random text everywhere and compares.
    The empty line after a forced break that ends the text is a line box of its own: a flow stopped before it gives the
    text's length as `next_byte`, and the flow that starts there lays it.
  - *`text-wrap: balance` and `pretty`* choose the lines of the whole, which a piece cannot find again. The caller lays
    the whole once and gives its line ends to each piece (`FlowOptions::line_ends`). They are followed while they fit;
    from the first that does not, the text is broken as it comes, and the flow is not optimised again. A caller whose
    next column has another width gives none, and what is left is optimised anew from its first line.
- **A flow that respects another paragraph's units** (`FlowOptions::stop_compatible`): a paragraph of the same source text,
  set in other styles, whose unit starts the lines of this one may end at, and only those. It is what lets a `::first-line`
  style that changes how the text divides (ligatures off, another font) stop where the ordinary paragraph can be resumed:
  that paragraph's units are its shaping clusters, and a resume inside one is `ERR_INVALID`. A line that has no allowed end
  within the room runs on to the next allowed byte, so a stopping flow places nothing where that does not fit, as for any
  text that does not fit. The text-wrap optimisation is not done for such a flow, whose candidate breaks are the allowed
  ones only.
- **Text-wrap optimisation** (`balance`, `pretty`) runs in both flows. In the one-band flow it searches candidate breaks and
  asks the band at each line's own height. In a flow of boxes it searches the same candidates but keeps every line in the
  segment, and every box at the block position and the height, the greedy layout gave it, so the boxes are never asked
  again: a candidate is taken only when each line fits its segment (a hyphen and a tab stop counted where the segment
  lies) and each box comes to the height it had. With `FlowOptions::balance_heights`, a flow under `balance` whose lines may differ
  in height is instead laid a number of times, its boxes asked again, as one with a snap or an anchor after text is. A call resumed at a unit balances the rest of that group of lines, a
  group of more than ten lines or one the flow stopped inside keeps its greedy lines, and equal scores keep the greedy
  lines. A paragraph whose first line is in another style is not covered, as above.
- **`initial-letter-align`** (`ideographic`, `hanging`, `leading`) is `glayinline_initial_letter_box_aligned()`: the letter's over
  and under points are put on the body's, so the size is `((lines - 1) * pitch + the body's over-to-under distance) / the letter's
  distance per em` and the baseline is where the letter's under point meets the body's on the sink line. The points are, per
  face: `alphabetic` the cap height and the baseline; `ideographic` the ideographic character face's edges (BASE `icft` and
  `icfb`; the ascent and descent without them, as CSS Inline 3's Appendix A allows and as `text-box-trim` does); `hanging` the
  BASE `hang` baseline (read for the Indic scripts' entries, .6 em without one, as the Appendix suggests) and the alphabetic
  baseline; `leading` the letter's ascent and descent against the body's half-leading edges. The specification's own formula is
  marked as not yet generic across writing systems (its ISSUE); this is its generalisation, and the Appendix's fallback
  values are used where a face has no table. `border-box` is not built: it takes the letter box's border edges, which the
  caller owns. No pinned browser ships these, so the cases are written from the text. Which alignment a script wants is the
  UA stylesheet's (`ideographic` for zh, ja, ko; `hanging` for the Indic languages), and so the caller's. An atomic initial
  letter (an inline-block or an image) is sized and placed by its caller, whose box edges are its alignment points:
  `glayinline_initial_letter_alignment_points()` gives the body's over point on the first line and under point on the
  last, down from the first line box's top, computed by the same code that sizes a text letter, so the two cannot disagree.
  A letter sunk further than it spans (`initial-letter: 2 4`) is placed by its over point on the first line's instead
  (7.4.1), the text beside it kept clear for the sink's lines. In vertical text the `_framed` forms take the writing
  mode, orientation and the two paragraphs' dominant baselines (`GLAYINLINE_InitialLetterFrame`): distances are then
  along the block axis from the block-start edge, the baselines given and returned are the paragraphs' dominant ones
  (a column's central axis under `auto`), and each point is measured from its paragraph's dominant baseline in its
  face. 7.4.1 places a letter by its under point and sinks it toward the block end, which presumes the line-under side
  faces the block end. In `vertical-lr` it faces the block start, and that reading would set a drop cap beyond the lines
  it sinks into. The letter's block-end point (its over point there) is put on the sink line's instead, so a drop cap
  covers the lines it sinks into as in every other mode.
- **`initial-letter-wrap`** is `glayinline_initial_letter_exclusion()`, from the letter's own layout: how wide the exclusion
  is beside a band of the body. `none` is the margin box's width; `grid` that width up to a multiple of the caller's
  `1ic + letter-spacing`; `length` the width plus an explicit adjustment on the first line (none when a space follows the
  letter, since a length "behaves the same as first"); `all`, and `first` on the first
  line unless a space (Zs) follows the letter, the start-most place clear of the letter's outline: the rightmost reach of
  the face's outline into the band (flattened in sixteen steps a curve and sampled in sixteen along a segment, so a margin's kink where an edge enters the band is found to a sixteenth of the segment), `shape-margin` added round it as a disc, the
  letter's start margin before it, clipped by the margin box. A band the outline does not touch is 0, so the caller asks of
  every band the glyphs reach, past the sink included (the descender case the text gives). It follows a letter in a row or a column: each
  glyph's outline is put in layout space as its ink is (turned a quarter either way in a column, upright, narrowed by a
  composition's squeeze, or at a synthetic small capital's or superscript's scale), the band is measured in the body's
  block direction (leftward across a column in the right-to-left modes) and the reach is along the line; `shape-outside`
  in place of the outline is the caller's (it passes its own widths to the band callback), and the kerned inset is passed in
  as the start margin. The property is at risk in the specification.
- **`inline-sizing`** (css-inline-3) is a measurement on a finished layout, as `text-box-trim` is:
  `glayinline_layout_inline_box_rects()` gives the content-area rectangles of an inline box over a byte range. `normal`
  is what a selection covers (`glayinline_layout_range_rects()`). `stretch` makes the box's over and under margin edges
  coincide with its line box's, so the content area is the line box less the block-axis margin, border and padding
  the caller says lie between each margin edge and the content area (`over_extent`, `under_extent`; the over side is the
  top of a row, the right of a column, the left of a `sideways-lr` one), clamped to zero thick. The contents and the line
  box are not changed, as the text says. No pinned browser ships `stretch`, so the cases are written from the text.
- **`text-fit`** (css-text-5) is a measurement on a finished layout: `glayinline_layout_text_fit()` gives each line's
  scaling factor, (A + B) / A, where A is the inline size of the scalable parts (the text, but not a hanging space or an
  inline object, the `text-autospace` gaps, and the `letter-spacing` and `word-spacing` a span says are proportional to
  the font size, as percentages are) and B the room left in the line box with the hanging spaces counted as room.
  `consistent` takes the smallest factor of every line (a line with nothing to scale is 1, so it holds the rest down:
  the text says the smallest and gives such a line 1; what follows a last forced break has no text and is no line box, so
  it holds nothing down); `per-line` leaves out the last line and any that ends at a forced
  break, which is the `last` flag; `grow` and `shrink` clamp at 1 on the side they do not move, and the percentage clamps on
  the side they do (a limit on the other side of 100% is no limit, as the text says). A line whose fixed parts overflow by
  more than the scalable ones is 0. It measures and does not scale: text fitting comes after wrapping, so the lines keep
  their breaks, and a caller that paints scaled text lays each line again at the paragraph's sizes times its factor, as a
  one-line flow from its start byte to its end byte, with justification of that line after. Where the room depends on the
  block position (a float, an initial letter) scaling is off, which only the caller knows. Linear scaling is what the
  measurement assumes: the layout has no optical sizing, so a face's advances are proportional to its size, and the
  note's other case (a face that varies with `font-optical-sizing`) arrives with it. The cases are written from the text.
- **`line-clamp`'s block-level form** (clamping by a count of lines across several paragraphs) is the caller's: it passes
  each paragraph its share as `max_lines`. `text-overflow: ellipsis` on every line is built (`overflow_ellipsis`,
  above); `text-overflow` with a custom string is the same option with that string as `ellipsis`. The rendering-only form that keeps the
  geometry is `glayinline_layout_text_overflow()`.

### 2.12 The shape cross-section

`GLAYINLINE_Shape` (`src/layout/shape.c`) answers `GLAYINLINE_LineBoxFn` for CSS Shapes 2's `shape-inside`,
`shape-subtract`, `shape-padding` and `shape-margin`: for a line box between two block positions, the segments that lie
inside the shape at every height of the box and clear of every subtracted region at every height of it. The caller
keeps reference resolution, parsing, flattening, the element's transform and the quarter turn of vertical text, and
passes polygons in the layout's frame; `glayinline_shape_boxes` is the callback and the shape is its context,
so `glayinline_paragraph_layout_boxes` and the shape are the whole of a text flowing into a shape.

- **Fill rules and holes.** Each region has a fill rule: non-zero winding (the directions of the contours count) or
  even-odd; contours may nest and overlap, each is closed, and one of fewer than three points has no inside and is dropped.
- **Padding and margin** are a disc moved along the line box: a stretch is kept when the box rounded by the distance lies
  inside the shape (or clear of the subtracted region). Between two vertex heights the edges are straight, so the narrowest
  and widest sections of a range are at its ends; the rounded ends of the box are sampled at eight regular heights on each
  side, with the disc's half-width rounded **up**, so a stretch is taken out and never added (a one-step difference, held
  by `TheDiscsWidthIsRoundedUpSoAStretchIsLeftOutNeverAdded`).
- **Exact arithmetic, no libm.** The shape holds its polygons on a power-of-two grid: 1/64 of a caller's unit, or
  finer (down to 2^-20) for a large shape, so that every coordinate stays within 2^29 steps (`glayinline_shape_grid`);
  one larger than the coarsest grid holds is `ERR_LIMIT`. The section at a height is by integer crossings (rounded to
  the nearest step), the disc's width by an integer square root, so the answer is the same on every platform. **The grid step
  and the error:** a stretch edge differs from the exact cross-section of the exact polygons by at most
  `grid * (2 + s / 2)`, `s` being the steepest |dx/dy| of the edge it lies on (0 for a vertical edge), plus one step more
  from the disc's width when there is a padding or margin; layout then rounds the answer once more to its own grid. That is the
  tolerance a differential against a double-precision cross-section should allow.
- **Limits and work.** All the regions together may have 65,536 points (more is `ERR_LIMIT` at creation), with no count of
  subtracted regions of their own; a box has at most the flow's `max_segments` (more is `ERR_LIMIT`, never a cut-off
  answer). One call visits the edges of each region for each of at most `8 + 8 + (vertices between the ends)` heights,
  so it is bounded by the number of points times those heights, and a layout by its callback budget times that; the scratch
  is sized once at creation, so a call allocates nothing and has no unbounded loop.
- **Edges.** The inside is a closed region and a subtracted region is open, so a boundary belongs to the text: a box
  that starts on the shape's top edge or ends on its bottom edge is inside it, and one that starts at the bottom of a
  subtracted region, or ends at its top, is clear of it. A box of no height is the line at that one height and follows
  the same rule, at the top and the bottom of the shape and at the top and the bottom of a subtracted region
  (`ABoxOfNoHeightOnAnEdgeOfTheShapeIsInsideItAsAnyHeightIs`,
  `ABoxOfNoHeightOnTheEdgeOfASubtractedRegionIsClearOfIt`). A flow's first probe at a position has no height, so a line
  that starts on the shape's top is not pushed down a step.
- **Hints.** Above the shape, where no box can have room until it (and the disc round it) reaches the inside's top, the
  callback gives that position as `next_top`. Anywhere else the answer changes continuously with the position (a slanted
  edge moves its stretch), so there is none and the layout's search goes by its step.

### 2.7 Deliberately not here

Hyphenation data (the seam and the pattern engine are built; the files are the caller's), the dictionary itself for word breaking in the `SA` scripts (the caller's `sa_break_provider`
is built and reaches `unicode`'s line breaker; no dictionary is carried),
Knuth-Plass optimal breaking, and the behaviours below are not built. Inline
objects, columns, ruby, emphasis marks, decoration geometry and vertical
writing modes are built and described in §2.8; flow, with lines split into
segments by a box, in §2.11 and §2.12. This is what is left.

- **Flow.** Lines split into several segments by a box in the middle are built
  (§2.11) but have no browser oracle, since no browser does it. Not built: the `GLAYINLINE_Exclusions` helper
  in vertical writing modes (a vertical paragraph takes a custom
  `GLAYINLINE_LineBandFn`); exclusions that leave text on both sides.
- **Ruby.** The subset `GLAYINLINE_Annotation` documents. There is no browser
  oracle for `ruby-merge` or `inter-character` (both pinned browsers reject them), or for the exact amount of
  `ruby-overhang: auto` (§2.8). The library takes ruby as data and parses no
  `<ruby>` markup.
- **Decorations.** The caller supplies the offset and thickness; deriving them from
  the face (`post` underline position, `OS/2` strikeout) is not done, nor are
  decoration style, colour or propagation across inline boxes.
- **Line breaking and spacing.** An optimal (Knuth–Plass) `text-wrap-style`;
  `text-autospace` `punctuation` and `math-auto`.
- **Properties that touch shaping or the style:** `font-optical-sizing`,
  `initial-letter` beyond the size and place above, and synthetic bold and oblique.
- **Kashida** in vertical text, and the `JSTF` table.
- **Reshaping at a line break, in full** (§2.9 says what is done). The break is chosen from the unit widths as the
  paragraph shaped them, and the edge stretches are reshaped after; a line whose reshaped edges are wider than
  the room is not backed off to the previous opportunity, and the break algorithms (balanced, avoid-short-last,
  the flow and column breakers, hyphenation) do not see the widths the edges will have.

---


## 3. The API contract

- **The readouts a painter reads are fixed.** `GLAYINLINE_Line`, `GLAYINLINE_LineRun`, `GLAYINLINE_PlacedGlyph`,
  `GLAYINLINE_LineAnnotation`, `GLAYINLINE_BoxPiece`, `GLAYINLINE_HiddenCluster` and the geometry of
  `glayinline_paragraph_decoration_layout()` are what a painter draws from, and each field's meaning is given where
  it is declared. A change to one is a change of contract, made with the painter's owner and never as a side
  effect. `skip-ink: auto` is read as `all`, as the pinned browsers' conservative gaps are; a painter's pixel
  gate that finds the two split reports it back as a request.
- **Advances never include a synthetic bold or oblique.** They are the face's own (`font`'s design §11.5): the
  painter draws the stroke and the skew over the glyphs the lines place.
- **Results.** Every function that can fail returns `GLAYINLINE_Result`, the suite's fixed vocabulary
  (`GLAYINLINE_OK`, `GLAYINLINE_ERR_INVALID`, `GLAYINLINE_ERR_LIMIT`, `GLAYINLINE_ERR_OOM`, ...), and
  `glayinline_result_string()` names each. A failure that began in `font` is reported in this vocabulary, member
  for member.
- **Diagnostics.** A function that takes a `GLAYINLINE_Error *` writes it on failure and leaves it alone on
  success; NULL records nothing. It carries the result, the byte offset in the paragraph's text the failure
  concerns, the glyph involved (or `GFNT_GLYPH_NONE`), a static message, and, when the failure came from a call into
  `font` (shaping, an outline, a face's metrics), `font`'s own `GFNT_Error` with its table, offset and glyph. A
  ruby annotation's text is a paragraph of its own; its failure is reported at the annotation's place in the
  base text, with the nested glyph and `font` diagnostic kept. `glayinline_error_dump()` writes one line.
- **Allocation.** `GLAYINLINE_Allocator` is cutil's `GCU_Allocator`; NULL means the default. A paragraph and a
  layout are freed with the allocator they were made with (`glayinline_paragraph_free()`,
  `glayinline_layout_free()`).
- **Units.** Every length is a `double` in the caller's own unit, whatever that is (CSS pixels, 1/64 pixel,
  SVG user units, points), and so is every result: `style.size` is the em in that unit, and a width, an indent,
  an object's advance or a decoration's offset is in the same one. Ratios are plain numbers: a line-height
  multiple, a `vertical-align` percentage as a fraction (0.5 is 50%), `space_share` from 0 to 1.
  `GLAYINLINE_UNBOUNDED` is `INFINITY`, a width that never wraps. The section below is how that is kept
  exact; a caller needs none of it except `glayinline_paragraph_resolution()` and `css_px_per_unit`.
- **The internal scale.** The layout code works in 26.6 fixed point, at one scale per paragraph,
  *s* = upem × 2^*j* / *size* 26.6 units per caller unit, where *size* and upem are the first span's and its
  first face's. Every advance of that face is then a whole number of 26.6 units, so the sums that decide where
  a line breaks do not round: the result in the caller's unit is the same whatever the unit, and a line given
  exactly the width of its advances fits. *j* = min(max(*j*₀, 0), *j*_cap): *j*₀ is the smallest power that puts
  the paragraph's smallest em (spans and ruby annotations) at 16 px (1024 units) or more, and *j*_cap the
  largest that keeps its largest em at 256 px (16384 units) or less. So a paragraph whose ems are within a
  factor of 16 of each other has its smallest em at 1024 to 2048 units; one with a span far smaller than the
  rest (0.001 beside 16) keeps the large ems' range, and the small span's places are rounded on its grid. *j* is
  negative only for a face of more than 16,384 units per em at 256 px, which then is not exact.
  Text of its own that stands on another paragraph's line, as a `text-overflow` mark does, can take that paragraph's
  scale (`unit_of`), so that its glyphs are as far apart as the same text would be there.
  **A whole number of units to the caller's unit.** *s* is as above when upem × 2^*j* / *size* is whole already
  (every power-of-two size on a 1000 or 2048 face). Otherwise (a 30 px em on 1000 units is 66.67 to the pixel, so a
  2 px spacing would be 133 and five of them 0.025 px short of 10) the scale is upem × *k* / *size* for the first
  whole *k* above 2^*j* that makes it a whole number, provided the largest em stays within four times the 256 px
  limit; every advance is still a whole number of units (it is a multiple of *k*). A length of whole caller units is
  then exact, which is what a CSS pixel length needs. When no such *k* is near (an em of 127 px on a 1000-unit face
  would need 127,000 units), the power of two stands and a length rounds to the grid as before.
  **The exact condition.** With *u* the first face's units per em, *size* the first span's em, *H* the largest em in the
  paragraph, and *k*₀ = 2^*j*: the scale is *u*·*k* / *size* for the first whole *k* with *k*₀ < *k* ≤ *k*₀ + 4096 such
  that *u*·*k* / *size* is a whole number in IEEE double arithmetic and *H*·*u*·*k* / *size* ≤ 65,536 (four times
  16,384, 256 px at 64 units to the pixel); if *k*₀ itself gives a whole scale it is used, and if no *k* qualifies
  *k*₀ stands. For a whole-pixel size *n* on a face of *u* units, with *d* = *n* / gcd(*n*, *u*), that is a *k* that is
  a multiple of *d*, so it exists when the first multiple of *d* above *k*₀ gives an em of at most 65,536 units
  (*n* = 127 on 1000: *d* = 127, em ≥ 127,000, so it does not; *n* = 30: *d* = 3, *k* = 3 or a multiple, em 3000 to
  the cap, so it does). A size that is not a finite binary fraction of a pixel (0.1) is not whole in double
  arithmetic for any *k* and keeps the power of two. **What stays inexact is bounded:** a length given in caller units
  is rounded to the nearest step, an error of at most half a step, which is at most 1/2048 of the paragraph's
  smallest em (the scale puts that em at 1024 steps or more); results lie on the same grid and a result given back
  is the same *n* (the grid statement above). This is a documented precision limit and not a planned change: a
  wider unit would raise every range limit in this section (2^30 steps, 31-bit sums) with it, and the caller
  can make a length exact at such a size by giving it as a multiple of the step `glayinline_paragraph_resolution()`
  returns.
- **The grid.** A length goes in as *n* = round-half-away(*v* × *s*) and comes out as *n* / *s*: results lie on
  a grid of step 1/*s*, which `glayinline_paragraph_resolution()` returns, at most 1/1024 of the smallest em
  for ems within a factor of 16. A length that came out (a line's width, the max-content width), given back,
  is the same *n*, so it breaks nowhere new. Ratios are held to 1/65536.
- **Across the line nothing is rounded to the grid.** A baseline is where its line box begins plus the ascent and
  half-leading over it, less what it is raised by. Browsers have the ascent, the descent and the half-leading on whole
  device pixels, the line height and the shifts on their own 1/64 px, and round the sum once, when they draw. A device
  pixel is seldom a whole number of the engine's steps, so rounding each length to one would leave a baseline that
  belongs on half a device pixel a little under the half, and drawn a whole pixel higher. The engine therefore keeps
  each of these lengths, and their sums, as it is given (`PRun`, `PBox`, `LayoutLineState`): ascent, descent, half-leading,
  line height, baseline shifts, an inline object's extents, the edges of boxes and annotations, the strut, what a line
  box aligns to its edges, and what marks add to it. A line is placed at the nearest steps, for which the
  coordinates of the engine are made, and what each step leaves out is put back when the lines come out (`block_exact()`
  in `api.c`). Boxes, baselines, pens, ruby and the pieces of inline boxes come out so; what went in as whole 1/64 of the caller's unit
  comes out as their sum to the last bit, and the difference of two places is exact, for what comes out is on a power of two at
  most 2^-28 of a step (`block_grain()`, which says why no finer). Any other length comes out within half of that
  (`ABaselineIsTheExactSumOfWhatIsOverIt`, `ARubyStandsOnItsBaseExactly`, `ExtentsBetweenTheStepsOfTheGridAreExactAcrossTheLine`,
  `ALengthThatIsNoWholeSixtyFourthComesOutAsItWentIn`).
  A line box is exactly as high as what makes it so. In a flow of boxes (`glayinline_paragraph_layout_boxes()`) it also begins
  exactly where the heights over it and the caller's own places add up to, and so do the tops and heights the callbacks are
  told: the caller compares them with lengths of its own, and rounded to a step they can fall on the wrong side of one
  (`AFlowTellsItsCallerExactPlaces`). The engine adds the heights in its own steps, so far down a flow the sum may be off by
  the last bits: a hundred lines are held to be exact (`APlaceFarDownAFlowIsStillTheExactSum`). Elsewhere, and where a flow has one band, it begins on the grid, so it may reach
  less than two steps into the next: a caller that wants no such error stacks the lines by their thickness. Hit tests, carets,
  range rectangles, decorations and ink are on the grid.
- **So is its advance along the line.** A glyph is as long as its face's units say at the size its run is set at, neither
  rounded, and its letter and word spacing as they were given: whole steps for the first face at the first span's size, and
  seldom for another (a fallback face, another size, `font-size-adjust`). Objects are as long as they were given, and
  so are the edges of inline boxes, so twelve of a third of a pixel more than a whole one take exactly four pixels more, and
  10px of padding are as long as an object of 10px. The engine's widths stay whole
  steps: from a line's start to any place in it they add up to the nearest step of the exact sum, a character or object taking the
  step where the parts left out have added up to one, and a tab ending at its stop whatever came before it. Where a line
  with one of these on it is held to its room (breaking, `balance` and `pretty`, the truncation mark, punctuation that hangs
  when it does not fit), what both leave out decides, so a row fits a room of its own length and not one 1/64 px less.
  When the lines come out, what was left out is put back into every run, glyph, box piece and annotation after it, the
  alignment is in the exact room, a leader takes what is left, and the min- and
  max-content widths, the rooms a flow is given and what a flow event says is used are exact too. (`object_parts.c`;
  the `LayoutObjectAdvance` and `LayoutTextAdvance` tests.) A length within 1/1024 of a step of the room fits it: a caller's sums are of doubles.
  An edge is its nearest step wherever a line or a fragment has it, for a cloned one is on many; what that leaves out is
  counted for each line, and is no less exact (the `LayoutBoxEdges` tests, which put objects in the place of edges).
  A line of text whose advances are all whole steps is held to its room on the grid, as ever, but a justified one is spread as any other is: every
  opportunity takes the same share of the exact room, with no steps left over for the first of them, so the same words
  stand alike with and without a box round them (`ALineOfTextAloneIsSpreadByEqualShares`), as in Chromium and Firefox. Still on the grid, within a step: line padding,
  autospace and trims, the offsets of marks, the room ruby adds, the inside
  of an annotation, the shapes of `glayinline_exclusions_band()`, hit tests, carets and range rectangles.
- **A length out of range is made shorter, not refused**, as a style sheet may give any (`text-indent: -1000000em` is how
  one hides text), and past the range every such length puts what follows in the same place, far outside its box.
  `glayinline_paragraph_clamped()` says that one was. What no length does is end a paragraph in an error
  (`Units.NoLengthIsTooLongForAParagraph` gives each of them at the range's end and far past it).
  - *Along the line*, no length is over 2^30 steps, the first-line indent not over 2^29, and the ones over 2^20 steps are
    together not over 3/4 of 2^30, so that the text has room and no line's sum passes what the engine holds: the indent
    first, then the spacing, then the objects, the boxes' edges, the tab stops and the line padding in the order they are
    read. An object may be left nothing; an edge keeps 2^20 steps.
    `glayinline_paragraph_text_indent()` gives the indent used.
  - *Letter and word spacing* are used as often as the text has letters and spaces, where `text-transform` or small capitals
    may make three letters of each character. The longest are held to the greatest
    length with which the longest line between forced breaks is in the range: all of it, 2^31 steps and the text's own, where
    the text wraps and none is over 2^20 steps, since a paragraph's max-content width has that; else what is left of the 3/4.
  - *Across the line*, the ones over 2^20 steps (an object's ascent and descent, baseline shifts, edges and margins over and
    under, the line height, `line_height_step`) are together not over 7/4 of 2^30, which is one line. Of the line heights,
    the steps, the tab stops and the line paddings the longest counts, since a line has that one and not their sum.
  - *Lines one under the other* that pass the range are put at its end, on one another, and `GLAYINLINE_Layout::clamped`
    says so: how many lines there are is not known before.
  - *A font size* too small to be told from nothing beside the paragraph's largest is 0.
- **Range.** A number that is not a length (a multiple, a share) is under 32767, and beyond it is `GLAYINLINE_ERR_LIMIT`; so is
  a text whose own advances the layout cannot hold in 31 bits, never a wrapped value. **One exception, the width of `glayinline_paragraph_layout()`:** a finite width
  beyond the range, up to 2^52 grid steps, is accepted when the paragraph's max-content is within the range (a line then never wraps for width
  as it would not at any width that wide). The text is laid out at the end of the range and again a step inside it, each
  line is moved along the line by what the real width adds to its alignment (nothing for start, half of the difference for
  center, all of it for end, read off the two layouts), and the layout's width and each line box are the real width.
  What that cannot give (a line that justification has widened, which would move every glyph by a different share,
  `sideways-lr`, whose lines read upward, and a width past 2^52 steps) is laid out at the end of the range, and
  `GLAYINLINE_Layout::clamped` says so (`AWidthWhoseLinesCannotBeMovedIsTakenAsTheEndOfTheRange`). **So is a flow's geometry**: a
  segment's start and width, the top and the search's step past the range are taken as its end, the lines aligned in what is
  left of the segment and the layout flagged (`Units.ABoxPastTheRangeIsTakenAsItsEnd`). The range is the paragraph's, not the unit's: the same text at
  1/64 px or at 1000 px to the unit has the same range in ems. A span whose em is under half a grid step,
  which takes one 16,384 to 32,768 times smaller than the paragraph's largest (where in that span depends on
  the face's units per em), cannot be told from nothing and is `GLAYINLINE_ERR_LIMIT` too. Stated exactly: when
  *j* = *j*_cap, the largest em *L* is *sL* grid steps with 8192 < *sL* ≤ 16384, and a span of em *e* is kept
  while *se* ≥ 0.5, so the greatest ratio *L*/*e* accepted is 2*sL*, between 16,384 and 32,768 depending on
  where *L* falls in its octave (32,768 when *sL* is exactly 16384, 16,384 when it is just over 8192). A smaller
  ratio is always accepted and a larger one never is. When *j* < *j*_cap the smallest em is at least 1024
  steps, so nothing is refused.
- **Refused.** NaN, an infinity other than `GLAYINLINE_UNBOUNDED` as a width, a negative value where none is
  meaningful (a size, a width, a thickness, a line height, an object's advance), and a size of zero, are
  `GLAYINLINE_ERR_INVALID`.
- **CSS pixels.** Two things are defined in CSS pixels whatever the unit: half-leading is rounded down
  to whole pixels, as Chromium does (§2.4) (to whole device pixels where `device_pixel_ratio` says the display's ratio: at 2 a
  13 px font in a 30 px line keeps 8.5 px above it, as Chromium and Firefox do), once it is cut toward zero to whole 1/64 of
  a pixel: a line 1/64 px lower than its text does not move it, and one 2/64 px lower does, by a pixel
  (`HalfLeadingIsCutToWholeSixtyFourthsBeforeItIsRoundedDown`), and a skip-ink decoration clears ink by at least one
  pixel.
  `GLAYINLINE_ParagraphOptions.css_px_per_unit`
  says how many CSS pixels one of the caller's units is (0 means 1). Everything else that depends on the font
  size (a sub- or superscript shift, a tab width, a ruby or emphasis track) is linear in it, so the scale
  carries it exactly; nothing is asked of `font` at a pixel size (no ppem, point size or hinting), so shaping at
  the internal scale is shaping at the caller's size.
- **Metrics on device pixels.** CSS gives the ascent and descent of a font at a size as plain products (CSS Inline 3,
  3.2.1) and leaves the precision of numbers to the implementation (CSS Values 4, 5). Chromium 156 and 159 and Firefox
  158 and 162 put them on whole device pixels, measured on 17 faces at 80 sizes and four ratios: Chromium each of the
  ascent, the descent and the line gap at its nearest, halves up; Firefox the same where `@font-face` overrides give
  them or the face asks for its OS/2 metrics, and rounded up for the rest, with the line gap exact. A caller asks for
  Chromium's with `GLAYINLINE_TextStyle.metrics_step`, a device pixel in its unit. One function rounds
  (`glayinline_metric_on_grid()`), for a paragraph's runs, `text-box-trim`, an initial letter's body and a caller's own
  measuring. The halves of a ruby base's em box (`ruby_em_leading`) are taken as a line's half-leading is when the style gives a step, and are equal without one. A central baseline that stands halfway between the two is on the step at or below that, where
  Chromium has it. The default is exact metrics.
- **Exclusions.** `glayinline_exclusions_band()` called on its own, outside a paragraph, takes its geometry in
  the caller's unit too, at a power-of-two scale of its own chosen from the geometry's extent.
- **The same answer everywhere.** The library calls no `libm` (`check-libm`): the conversions are exact
  arithmetic (halving and doubling, a truncation and a comparison), not library rounding whose last bit
  differs by platform. It is compiled with `-ffp-contract=off` (`check-fp-contract`), so no compiler fuses a
  multiply and an add on one target and not another, and with no x87 instruction (`check-no-x87`), so no
  intermediate is held at 80 bits.
- **Ownership and threads.** A style and everything it points at (its faces, features and variation) are
  borrowed and outlive the paragraph and its layouts, as are an inline object's descriptor and its user pointer;
  an annotation's text and child descriptors are copied (`layout.h` says which for each). A paragraph is used from
  one thread at a time; the layout code keeps no mutable state of its own outside the objects it makes, so
  separate paragraphs need no lock.
- **Names.** Every exported symbol carries the version namespace (`namespace.h`, checked by `check-symbols`).

## 4. Correctness: oracles and tests

`make test` runs the unit suites (`testLayout`, `testLayout_vertical`, `testKashida`, `testExclusions`,
`testProvider`), the unit snapshot (`check-layout-unit-snapshot`: every unit case's layout, field by field, against
`tests/data/golden/unit-layout-snapshot.jsonl`), that the phrase model matches its labels and trainer (`check-phrase-model`), that the
line model of `check-oracle-layout` gives the lines worked out by hand (`check-oracle-model`), the
committed fuzz seeds (`fuzz-replay`, seen to fail first on a planted crash, and `check-seeds`), and the symbol,
aliasing and flag-stamp checks. It needs no container.

The differentials run in pinned containers (`tools/oracle/containers/IMAGES`; Chromium and Firefox are built here,
fontTools, HarfBuzz and Pango by `font`, ICU by `unicode`) and are separate targets, so that a contributor without a
container engine can still run the suite:

| Target | Holds the layout to |
| --- | --- |
| `check-oracle-layout` | ICU (levels, breaks, scripts), HarfBuzz (every item's shaping) and fontTools (metrics, ink, cmap) over every font of the corpus, and a committed snapshot |
| `check-oracle-css`, `-css-l1`, `-flow` | Chromium and Firefox: CSS Text and Writing Modes geometry, mixed sizes and alignment, float-constrained lines |
| `check-oracle-pango`, `-orientation` | Pango: paragraphs and vertical gravity, and every BMP character's orientation in vertical text |
| `check-oracle-layout-l2`, `-l3b`, `-l4` | Chromium, Pango and Firefox: inline objects, columns, annotations |
| `check-oracle-kashida` | Screenshots of the Chromium kashida patch (fetched; not in `check-oracle`) |
| `check-layout-l1` to `-l4`, `-l3b` | Each feature stage: its mutation check (defects planted in `src/layout`, each of which a test or a differential must refuse) and its differentials |

`documentation/examples/text-wrap-style-comparison.html` sets one paragraph in each `text-wrap-style`
beside the browser's rendering of the same CSS, generated by `generate-text-wrap-style-comparison.py` from the
`layout-inline` example driver.

`fuzz_layout` (`make fuzz-run-layout`, clang) takes two option bytes, a room and a text, and asks the layout every
question it answers.

## 5. Code layout

| Path | What |
| --- | --- |
| `include/ghoti.io/layout-inline/layout.h` | The whole layout API |
| `include/ghoti.io/layout-inline/core.h` | Results, `GLAYINLINE_Error`, version |
| `src/layout/paragraph.c` | Itemisation, fallback, shaping, the paragraph object |
| `src/layout/break.c`, `layout.c`, `line_measure.c`, `line_place.c` | Line breaking, stacking, measuring and placing |
| `src/layout/justify.c`, `kashida*.c`, `textrules.c`, `transform.c` | Justification, kashida, CSS Text spacing rules, text-transform |
| `src/layout/annotation*.c`, `emphasis.c`, `decoration.c` | Ruby and emphasis tracks, decoration geometry |
| `src/layout/columns.c`, `exclusions.c`, `flow_wrap.c`, `content.c` | Columns, exclusions and per-line constraints, min- and max-content |
| `src/layout/orientation.c`, `hit.c`, `hyphenate.c`, `phrase.c` | Vertical orientation, hit testing, hyphenation, Japanese phrases (`phrase_model_ja.h`, generated by `tools/layout/train_phrase_model.py`) |
| `src/core/` | Results, diagnostics, the allocator |
| `tools/oracle/` | The differentials and their containers |
| `tests/` | Unit suites, fixtures, the fuzz harness and its seeds |
