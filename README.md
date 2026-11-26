# Ghoti.io Layout Inline

Line and paragraph layout: breaking text that has already been shaped into
lines, and placing what is on each line. It is meant to be shared by a box
layout engine, by a vector graphics library that sets text, and by programs
that set text with no document tree at all. It is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

**This library is a stub. No layout is implemented.** It builds, installs and
reports its version. Do not depend on it for anything else yet.

## What it is to hold

None of the following exists here yet.

- The paragraph layout that is in
  [font](https://github.com/Ghoti-io/font) today, which is to move here:
  CSS Text line breaking and spacing over shaped runs, with the Unicode
  bidirectional (UAX #9) and line breaking (UAX #14) algorithms.
- Lines made of several separate stretches, for text set around or inside
  shapes.
- Layout that proceeds line by line and resumes from a byte offset, so that a
  caller can place a float between lines or continue a paragraph in another
  width.
- Inline box edges (margin, border and padding along the line), span-level
  `unicode-bidi`, `::first-line`, `::first-letter` and `initial-letter`.

Which unit lengths are measured in has not been decided.

## What is implemented

- `glayinline_version_string()` and `glayinline_version_number()`.
- `GLAYINLINE_Result` and `glayinline_result_string()`. No function returns a
  result yet.
- `GLAYINLINE_Allocator` (cutil's `GCU_Allocator`) and
  `glayinline_allocator_default()`.

There is no parser, no limits structure and no fuzzer, because nothing here
reads input.

## Example

```c
#include <ghoti.io/layout-inline/layout-inline.h>
#include <stdio.h>

int main(void) {
  printf("%s\n", glayinline_version_string());
  return 0;
}
```

Once the library is installed, pkg-config carries the include path, the
library and its dependencies:

```bash
cc -o show show.c $(pkg-config --cflags --libs ghoti.io-layout-inline-0)
```

The module name ends in the major version.

## Building

[cutil](https://github.com/Ghoti-io/cutil) and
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

| Target | What it does |
| --- | --- |
| `make test` | The unit tests, the symbol and build checks, and the example |
| `make test-asan` | The unit tests under AddressSanitizer and UBSan |
| `make test-valgrind` | The unit tests under Valgrind |
| `make coverage` | Line coverage, per file |
| `make examples` | `examples/version.c` |
| `make docs` | The Doxygen manual, into `./docs` |

`make help` lists the rest.

## Dependencies

Found through pkg-config and named in the installed `.pc` file.

- [ghoti.io-cutil](https://github.com/Ghoti-io/cutil): the allocator.
- [ghoti.io-font](https://github.com/Ghoti-io/font): the fonts and shaping the
  layout will work on. No source file uses it yet, so the shared library does
  not link it.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
