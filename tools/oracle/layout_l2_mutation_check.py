#!/usr/bin/env python3
"""Prove the focused layout tests reject loss of inline-object run creation."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mutants import check

MUTANTS = (
    ("if (end == start + 1 && cs->cps[start] == 0xFFFC && style->inline_object) {",
     "if (end == start + 1 && cs->cps[start] == 0xFFFC && !style->inline_object) {",
     "testLayout", "LayoutInlineObject.OneReplacementCharacterBecomesAnAtomicCallerOwnedRun"),
)

if __name__ == "__main__":
    raise SystemExit(check("l2", MUTANTS, "missing synthetic object run rejected"))
