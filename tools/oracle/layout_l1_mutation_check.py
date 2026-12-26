#!/usr/bin/env python3
"""Prove the focused layout tests reject missing L1 shift and strut behavior."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mutants import check

MUTANTS = (
    ("placed->y = glayinline_lay_saturated((int64_t)line->baseline - shift - pg->dy);",
     "placed->y = glayinline_lay_saturated((int64_t)line->baseline - pg->dy);",
     "testLayout", "LayoutLineBox.BaselineShiftMovesGlyphsAcrossTheLineAxisInEveryWritingMode"),
    ("if (inline_mode && (p->options.strut || span.displaced)) {",
     "if (inline_mode && (false || span.displaced)) {",
     "testLayout", "LayoutLineBox.StrutContributesToSmallAndEmptyLines"),
)

if __name__ == "__main__":
    raise SystemExit(check("l1", MUTANTS, "shift and strut mutants rejected"))
