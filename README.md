# Ghoti.io Layout Inline

Line and paragraph layout: breaking shaped text into lines and placing what is
on each line. It is shared by a box layout engine, by a vector graphics library
that sets text, and by programs that set text with no document tree at all. It
is part of the [Ghoti.io suite](https://github.com/Ghoti-io/suite).

The paragraph layout here was built in
[font](https://github.com/Ghoti-io/font) and moved to this library with its
tests, gates and differentials; the names changed (`gfnt_paragraph_*` is
`glayinline_paragraph_*`) and the behaviour did not. Nothing is released yet.

## What is implemented

`glayinline_paragraph_create()` itemises UTF-8 text by span, script and bidirectional level, shapes it with each span's fallback list of faces, and keeps it; `glayinline_paragraph_layout(width)` breaks it into lines at UAX #14 opportunities, orders each line visually, aligns it and returns positioned glyphs with line metrics, so a resize does not shape again. Lengths in and out are `double`s in the caller's own unit (pixels, user units, points); the library keeps them exact on a grid of its own, `glayinline_paragraph_resolution()` says how fine, and a width it returns, given back, breaks the same way (design §3). `glayinline_paragraph_min_content()`/`_max_content()` give the constraint widths, and `glayinline_layout_hit_test()`, `_caret()` and `_range_rects()` map between points and byte offsets. Beyond that, all built, each with an option whose zero is the older behaviour:
  - **Line box:** `line-height`, `vertical-align`, an optional strut, `text-indent` (first line or hanging), tab stops from the line or the container, `max_lines` with an ellipsis, and the ink box.
  - **Inline objects:** an atomic U+FFFC with a caller-given advance, ascent, descent and alignment; the library places it and returns the caller's pointer, and never paints it.
  - **Flow and columns:** `glayinline_paragraph_layout_flow()` asks a caller's callback for the room on each line, and `GLAYINLINE_Exclusions` supplies it for rectangles, circles and polygons; `glayinline_paragraph_layout_columns()` fills equal columns with orphans, widows and a resume offset.
  - **Ruby and emphasis marks:** nested and double-sided ruby, group breaking, overhang, and dot, circle, double-circle, triangle, sesame or string marks, over, under or (vertical) inter-character.
  - **Decorations:** underline, overline and line-through rectangles for a byte range, with skip-ink; the caller gives the offset and thickness and paints.
  - **Line breaking and spacing:** `white-space-collapse` (all six values) with `text-wrap-mode`, `word-break`, `overflow-wrap`, `line-break`, soft and automatic hyphenation through a caller's dictionary, `text-wrap-style` (`balance`, `stable`, `pretty`, `avoid-short-last-line`), Japanese `auto-phrase` from a first-party model, `text-autospace`, `text-spacing-trim`, `word-spacing`, `letter-spacing`, `text-transform` and `text-align-last`.
  - **Justification:** spaces, ideograph gaps, every character, or Arabic **kashida** by reshaping the word with tatweels.
  - **Vertical writing:** `vertical-rl`, `vertical-lr`, `sideways-rl` and `sideways-lr`, with `text-orientation` mixed, upright or sideways.

  Held to Chromium, Firefox, Pango, ICU and HarfBuzz by `make check-oracle-layout`, `check-oracle-css`, `check-oracle-pango`, `check-oracle-flow` and the `check-layout-l*` gates. The library parses no markup or CSS and paints nothing: it takes resolved values and returns geometry. See [documentation/design.md](documentation/design.md) §2 for the details and what is not built (§2.7), and §4 for the oracle coverage.

**Not built**, stated rather than approximated: lines split into several segments by a box in the middle, `initial-letter`, `text-combine-upright`, `font-optical-sizing`, synthesised bold and oblique, optimal (Knuth–Plass) breaking, reshaping the glyphs at a line break (a kerning pair or Arabic joining form split by a break keeps its unbroken form), ruby beyond the subset `GLAYINLINE_Annotation` documents, decoration offsets derived from a face, and kashida in vertical text (design §2.7).

- Results in the suite's vocabulary, and a diagnostic (`GLAYINLINE_Error`) that keeps
  font's own when a failure began there. A length that is NaN, infinite (other than an unbounded width) or
  negative where a negative has no meaning is `GLAYINLINE_ERR_INVALID`, and one beyond the paragraph's
  range is `GLAYINLINE_ERR_LIMIT`, never a wrapped value.

[documentation/design.md](documentation/design.md) is the design, and
`layout.h` the reference.

## Example

```c
#include <ghoti.io/font/font.h>
#include <ghoti.io/layout-inline/layout-inline.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char ** argv) {
  GFNT_Blob * blob = NULL;
  GFNT_Face * face = NULL;
  GLAYINLINE_Paragraph * paragraph = NULL;
  GLAYINLINE_Layout layout = {0};
  GLAYINLINE_TextSpan span = {0};
  const char * text = "Line layout over shaped text.";

  if (argc < 2 || gfnt_blob_create_file(argv[1], NULL, NULL, &blob, NULL) != GFNT_OK
      || gfnt_face_load(blob, 0, NULL, NULL, &face, NULL) != GFNT_OK) {
    return 1;
  }
  const GFNT_Face * faces[1] = {face};
  span.length = strlen(text);
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 16; /* 16 px: lengths are in whatever unit the caller uses */
  if (glayinline_paragraph_create(text, span.length, &span, 1, NULL, NULL, &paragraph, NULL)
          == GLAYINLINE_OK
      && glayinline_paragraph_layout(paragraph, 120, &layout, NULL) == GLAYINLINE_OK) {
    printf("%zu lines\n", layout.line_count);
    glayinline_layout_free(&layout);
  }
  glayinline_paragraph_free(paragraph);
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  return 0;
}
```

Once the library is installed, pkg-config carries the include path, the
library and its dependencies:

```bash
cc -o lines lines.c $(pkg-config --cflags --libs ghoti.io-layout-inline-0)
```

The module name ends in the major version.

## Building

[cutil](https://github.com/Ghoti-io/cutil),
[unicode](https://github.com/Ghoti-io/unicode) and
[font](https://github.com/Ghoti-io/font), with what font depends on, must
already be installed where pkg-config can see them. A dependency it cannot
find is a hard error naming the fix.

```bash
make
make test
sudo make install
```

Pass `PREFIX=` to every `make` command to build against, and install into, a
prefix of your own.

On Linux the install holds a second archive, which the `.pc` file names in its
variable `work_library`: the same library with a call of
`__sanitizer_cov_trace_pc` in every basic block, for a program that measures
how much work a text takes. Nothing links it unless it asks for it.

| Target | What it does |
| --- | --- |
| `make test` | The unit tests, the unit-layout snapshot, that the phrase model was made from its committed labels and trainer, the committed fuzz seeds, and the symbol and build checks |
| `make test-asan` | The unit tests under AddressSanitizer and UBSan |
| `make test-valgrind` | The unit tests under Valgrind |
| `make coverage` | Line coverage, per file |
| `make examples` | The four drivers in `examples/` (`layout-inline`, `-paragraph`, `-annotation`, `-columns`) |
| `make check-oracle` | Every differential against the pinned references (needs a container engine) |
| `make check-layout` | Each feature stage's mutation check and differentials |
| `make fuzz-run-layout` | The libFuzzer harness (needs clang) |
| `make docs` | The Doxygen manual, into `./docs` |

`make help` lists the rest.

## Dependencies

Found through pkg-config and named in the installed `.pc` file.

- [ghoti.io-cutil](https://github.com/Ghoti-io/cutil): the allocator.
- [ghoti.io-unicode](https://github.com/Ghoti-io/unicode): bidirectional
  levels, line and grapheme breaks, scripts, case mapping and normalisation.
- [ghoti.io-font](https://github.com/Ghoti-io/font): faces, shaping, line
  metrics, outlines for ink, and the fallback provider.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
