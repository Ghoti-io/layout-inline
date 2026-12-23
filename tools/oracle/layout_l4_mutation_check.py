#!/usr/bin/env python3
"""Ensure annotation metrics affect vertical line boxes."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mutants import check

MUTANTS = (
    ("if (past > *growth) *growth = past;", "(void)growth;",
     "testLayout_vertical", "LayoutVertical.RubyAndEmphasisTracksUseTheColumnCrossAxis"),
    ("const uint64_t at = (uint64_t)before * (hi - lo);",
     "const uint64_t at = (uint64_t)(before + 1) * (hi - lo);",
     "testLayout", "LayoutAnnotation.RubyGroupBreakingIsControlledByTheDescriptor"),
)

if __name__ == "__main__":
    raise SystemExit(check("l4", MUTANTS, "omitted annotation metrics and fragment partitioning rejected"))
