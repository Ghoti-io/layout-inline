#!/usr/bin/env python3
"""Ensure focused flow tests reject lost offsets, height retries, and clearing."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mutants import check

MUTANTS = (
    ("band_starts[li], available, block_extent,",
     "0 * band_starts[li], available, block_extent,",
     "testLayout", "LayoutFlow.BandOffsetMovesLineBoxAndGlyphs"),
    ("ask(&meter, top, asked, act, capacity, &act_count, &act_hint, error)",
     "ask(&meter, top, 0, act, capacity, &act_count, &act_hint, error)",
     "testLayout", "LayoutFlow.RebreaksWhenMeasuredHeightChangesTheBand"),
    ("      if (act_hint > top) {\n        top = act_hint;   // a hint is never past a stopping flow's limit",
     "      if (false && act_hint > top) {\n        top = act_hint;   // a hint is never past a stopping flow's limit",
     "testLayout", "LayoutFlow.ClearsAnUnbreakableStretchToTheNextBand"),
)

if __name__ == "__main__":
    raise SystemExit(check("l3", MUTANTS, "offset, retry, and clearing mutants rejected"))
