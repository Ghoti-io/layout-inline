#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Layout Inline.
#
# Ghoti.io Layout Inline is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""The model of layout_diff.py, held to lines worked out by hand.

The differential needs three reference images, so `make test` does not run it, and its model of a line can fall behind the
library and the specification unseen. This asks the model alone, without an image: every character is 10 wide and a line
breaks after a run of spaces. The expected places are CSS Text 3 sections 4.1.3 and 8.1 worked by hand, and what Chromium
159 and Firefox 162 gave for the same strings in Ahem at 10px under `white-space: pre-wrap`.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout_diff as model

WORDS = "  leading and  double   spaces  trailing  "

# text, max-content, min-content
CONTENT = [
    ("ab  ", 40, 20),               # the spaces at the text's end count in the first and not in the second
    ("  ab  ", 60, 20),
    ("ab  \ncd", 40, 20),           # and those before a forced break
    ("  ", 20, 0),
    ("ab  cd  ", 80, 20),
    (WORDS, 420, 80),
]
# text, width, align, right to left, [(line box's start, its width, the first character's place), ...]
LINES = [
    ("ab  ", 15, "right", False, [(0, 20, 0)]),        # the text alone does not fit
    ("ab  ", 25, "right", False, [(0, 25, 0)]),        # half a space fits, and the rest hangs
    ("ab  ", 40, "right", False, [(0, 40, 0)]),
    ("ab  ", 60, "right", False, [(20, 40, 20)]),      # all fit, so the text is two spaces from the edge
    ("ab  ", 60, "center", False, [(10, 40, 10)]),
    ("ab  ", None, "start", False, [(0, 40, 0)]),
    ("ab  \ncd", 45, "right", False, [(5, 40, 5), (25, 20, 25)]),
    # A line that the width ends: its spaces hang, though there is room, and a line of nothing else is not before its start.
    ("  abcd ef  ", 30, "left", False, [(0, 0, 0), (0, 40, 0), (0, 30, 0)]),
    ("  abcd ef  ", 45, "right", False, [(45, 0, 45), (5, 40, 5), (5, 40, 5)]),
    (WORDS, 84, "start", False, [(0, 0, 0), (0, 70, 0), (0, 30, 0), (0, 60, 0), (0, 60, 0), (0, 84, 0)]),
    # Right to left the spaces are on the text's left; the first character of the line is its leftmost.
    ("ab  ", 25, "start", True, [(0, 25, -15)]),
    ("ab  ", 60, "start", True, [(20, 40, 20)]),
    ("ab  ", 60, "left", True, [(0, 40, 0)]),
    ("ab  cd", 30, "start", True, [(10, 20, -10), (10, 20, 10)]),
]


def units_of(text):
    units = []
    for i, ch in enumerate(text):
        u = model.Unit()
        u.a, u.b, u.level = i, i + 1, 0
        u.hard = ch == "\n"
        u.width = 0 if u.hard else 10
        u.glyphs = [] if u.hard else [(ord(ch), 10)]
        u.space = ch in " \n"
        u.opp = ch == " " and i + 1 < len(text) and text[i + 1] not in " \n"
        units.append(u)
    return units


def main():
    wrong = 0
    for text, most, least in CONTENT:
        got = model.content_widths(units_of(text))
        if got != (least, most):
            print("layout model: %r: content widths %s, expected %s" % (text, got, (least, most)))
            wrong += 1
    for text, width, align, rtl, want in LINES:
        lines, _, _ = model.reference_layout([ord(c) for c in text], {"pl": int(rtl)}, units_of(text), width, align,
            lambda k, a, b: [(a, b - a, rtl)], 1000)
        got = [(line["x"], line["w"], line["glyphs"][0][2]) for line in lines]
        if got != want:
            print("layout model: %r in %s, %s%s: %s, expected %s" % (text, width, align, ", rtl" if rtl else "", got, want))
            wrong += 1
    print("layout model: %d of %d answers wrong" % (wrong, len(CONTENT) + len(LINES)) if wrong
          else "layout model: %d answers as worked by hand" % (len(CONTENT) + len(LINES)))
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
