# Ghoti.io Layout Inline

Break text into lines and find out where every glyph goes. You give it text, some
fonts and a width. It gives you back lines, with the position of each glyph on
them. It handles mixed fonts and sizes, right-to-left scripts, vertical text,
justification, hyphenation, and text that flows around shapes.

It measures and places text but does not draw it, and it needs no HTML or CSS.

It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

**Contents:** [Which layout library do I want?](#which-layout-library-do-i-want) · [A first look](#a-first-look) · [Get it](#get-it) · [What's in the box](#whats-in-the-box) · [Good to know](#good-to-know) · [Learn more](#learn-more) · [Platforms](#platforms-and-status) · [Working on Layout Inline](#working-on-layout-inline)

## Which layout library do I want?

Three libraries turn text and pages into something you can draw. Each builds on
the one before it, so take only as many as you need:

1. **Layout Inline** (this one) sets paragraphs: text in, positioned glyphs out.
2. [**Layout**](https://github.com/Ghoti-io/layout) arranges whole pages: a styled
   HTML document in, positioned boxes out. It uses this library for the text.
3. [**Layout Paint**](https://github.com/Ghoti-io/layout-paint) turns a page from
   Layout into a list of things to draw.

## A first look

This program, `lines.c`, breaks a sentence into lines at most 120 units wide:

```c
#include <ghoti.io/font/font.h>
#include <ghoti.io/layout-inline/layout-inline.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char ** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: lines FONT-FILE\n");
    return 2;
  }

  GFNT_Blob * blob = NULL;
  GFNT_Face * face = NULL;
  if (gfnt_blob_create_file(argv[1], NULL, NULL, &blob, NULL) != GFNT_OK
      || gfnt_face_load(blob, 0, NULL, NULL, &face, NULL) != GFNT_OK) {
    fprintf(stderr, "could not open the font\n");
    gfnt_blob_destroy(blob);
    return 1;
  }

  // One span: all of the text in one font at one size.
  const char * text = "The quick brown fox jumps over the lazy dog.";
  const GFNT_Face * faces[] = {face};
  GLAYINLINE_TextSpan span = {0};
  span.length = strlen(text);
  span.style.faces = faces;
  span.style.face_count = 1;
  span.style.size = 16;

  int status = 0;
  GLAYINLINE_Error err = {0};
  GLAYINLINE_Paragraph * paragraph = NULL;
  GLAYINLINE_Layout layout = {0};
  if (glayinline_paragraph_create(
          text, strlen(text), &span, 1, NULL, NULL, &paragraph, &err)
          != GLAYINLINE_OK
      || glayinline_paragraph_layout(paragraph, 120, &layout, &err)
          != GLAYINLINE_OK) {
    glayinline_error_dump(&err, stderr);
    status = 1;
  }

  for (size_t i = 0; i < layout.line_count; i++) {
    const GLAYINLINE_Line * line = &layout.lines[i];
    printf("baseline %5.1f: %.*s\n", line->baseline,
        (int)(line->end - line->start), text + line->start);
  }

  glayinline_layout_free(&layout);
  glayinline_paragraph_free(paragraph);
  gfnt_face_free(face);
  gfnt_blob_destroy(blob);
  return status;
}
```

With DejaVu Sans it prints:

```
baseline  14.9: The quick
baseline  33.5: brown fox
baseline  52.1: jumps over
baseline  70.7: the lazy dog.
```

To draw a line, walk its `runs`. Each run names a font and a size, and lists its
glyphs with their `x` and `y`.

## Get it

Layout Inline comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o lines lines.c $(pkg-config --cflags --libs ghoti.io-layout-inline-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

## What's in the box

Everything is in [`layout.h`](include/ghoti.io/layout-inline/layout.h). Results
and errors are in [`core.h`](include/ghoti.io/layout-inline/core.h).

| I want to... | Start with |
| --- | --- |
| Prepare text for layout | `glayinline_paragraph_create()` |
| Break it into lines at a width | `glayinline_paragraph_layout()` |
| Find the narrowest and widest a paragraph can be | `glayinline_paragraph_min_content()`, `glayinline_paragraph_max_content()` |
| Flow text around shapes | `glayinline_paragraph_layout_flow()` with `GLAYINLINE_Exclusions` |
| Fill columns | `glayinline_paragraph_layout_columns()` |
| Find which character was clicked | `glayinline_layout_hit_test()` |
| Place a text cursor | `glayinline_layout_caret()` |
| Highlight a selection | `glayinline_layout_range_rects()` |
| Underline or strike through text | `glayinline_paragraph_decoration_layout()` |
| Hyphenate with TeX patterns | `glayinline_pattern_hyphenator_create()` |

Alignment, justification, vertical writing, line limits with an ellipsis, tabs
and indents are fields of `GLAYINLINE_ParagraphOptions`. Size, spacing, line height and fonts
are fields of `GLAYINLINE_TextStyle`. In both, a field left at zero is the default.

The programs in [`examples/`](examples) show
[a paragraph drawn to an image](examples/layout-inline-paragraph.c),
[columns](examples/layout-inline-columns.c),
[ruby and emphasis marks](examples/layout-inline-annotation.c) and
[hyphenation](examples/layout-inline-hyphenate.c).

## Good to know

- **Resizing is cheap.** The slow part, shaping the text, happens once in
  `glayinline_paragraph_create()`. Lay the same paragraph out again for each new width.
- **Lengths are in your own units.** Pixels, points, anything, as long as you use the
  same one everywhere. Positions run down the page from the top left corner.
- **Text is UTF-8, and offsets are bytes.** The lengths of the spans must add up to
  the length of the text.
- **Keep the fonts alive.** A paragraph uses your fonts without copying them, so free
  them after the paragraph and its layouts.
- **A newline ends a line** unless you ask for white space to be collapsed. Use one
  paragraph object per paragraph of your document.
- **For text that never wraps,** pass `GLAYINLINE_UNBOUNDED` as the width.
- **Threads:** use a paragraph from one thread at a time. Separate paragraphs need
  no lock.

## Learn more

[Design](documentation/design.md) explains how lines are built, the decisions
behind the options, and [what is left out](documentation/design.md#27-deliberately-not-here).
For the full reference, run `make docs` and open `docs/html/index.html`.

## Platforms and status

Layout Inline has not had its first release, so its API can still change.

What it does not do:

- It can balance lines and avoid a short last line, but it does not choose the breaks
  of a whole paragraph at once the way TeX does.
- It carries no hyphenation patterns. You supply them.
- It breaks Thai, Lao, Khmer and Burmese between words only if you set
  `sa_break_provider`. Ghoti.io Unicode has a dictionary you can use
  (`guni_sa_dictionary_create()`).
- It does not make up bold or italic when a font has none.
- For underlines, you choose the offset and the thickness.
- `GLAYINLINE_Exclusions` works for horizontal text only. For vertical text, write your
  own function that says how much room each line has.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested with every change |
| Windows | Built with MinGW and tested under Wine, less often than Linux |
| macOS | Has build support, but no confirmed test results |

## Working on Layout Inline

Layout Inline needs [CUtil](https://github.com/Ghoti-io/cutil) (memory),
[Unicode](https://github.com/Ghoti-io/unicode) (line breaks, text direction and
scripts) and [Font](https://github.com/Ghoti-io/font) (font files and shaping). The
suite installs them for you. The tests also need
[GoogleTest](https://github.com/google/googletest), and the fuzzer needs Clang.

From the directory that holds `suite/` and `libs/`, after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
make -C libs/layout-inline test PREFIX="$PWD/.local"
```

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests |
| `make test-asan` | Runs them with memory and undefined-behavior checks |
| `make examples` | Builds the programs in `examples/` |
| `make check-oracle` | Compares the results with other text engines and with browsers (needs containers) |
| `make fuzz` | Builds and runs the fuzzer |
| `make help` | Lists everything else |

On Linux, `make install` also installs a second archive that counts the basic blocks a
program runs, for measuring how much work a text takes. The `work_library` variable of the
`.pc` file names it. Nothing links it unless you ask.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
