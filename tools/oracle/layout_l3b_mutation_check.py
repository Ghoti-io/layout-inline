#!/usr/bin/env python3
"""Ensure the column widow rule changes a real break decision."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mutants import check

MUTANTS = (
    # `orphans` stays referenced, which -Werror asks for; only the widow condition is off.
    ("while (layout->line_count - at < widows && at > begin\n          && at - begin > orphans) {",
     "while (false && layout->line_count - at < widows && at > begin\n          && at - begin > orphans) {",
     "testLayout", "LayoutColumns.AutoHonorsWidowsWhenAWholeLineCanMove", "columns.column_line_starts[1]"),
)

if __name__ == "__main__":
    raise SystemExit(check("l3b", MUTANTS, "disabling widow adjustment triggers the expected assertion"))
