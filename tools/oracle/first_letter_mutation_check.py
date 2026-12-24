#!/usr/bin/env python3
"""Ensure each rule of the first-letter pattern is held by a unit case."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mutants import check

PATTERN = "FirstLetter.PunctuationAndSpaces"
KEPT = "FirstLetter.WhiteSpaceThatIsKept"

MUTANTS = tuple((old, new, "testFirst_letter", test, "Expected equality of these values") for old, new, test in (
    ("GUNI_GC_MASK(GUNI_GC_OPEN_PUNCTUATION) | GUNI_GC_MASK(GUNI_GC_DASH_PUNCTUATION)", "0u", PATTERN),
    ("|| cp == 0x20 || cp == 0xA0) {", ") {", PATTERN),
    ("return cp != 0x3000 && (guni", "return (guni", PATTERN),
    ("cp == 0x3000 || cp == '\\f' || (collapses(cp, white_space) && from == at)", "cp == '\\f'", PATTERN),
    ("while (valid && end < length && !guni_break_at(", "while (false && valid && !guni_break_at(", PATTERN),
    ("if (*cp == '\\r' || (ws ==", "if ((ws ==", KEPT),
    ("(*cp == '\\t' || *cp == '\\n'))", "*cp == '\\t')", KEPT),
    ("if (cp == '\\n' && !collapses(cp, white_space)) return", "if (false) return", KEPT),
    ("(typographic_space(cp) || collapses(cp, white_space))", "(typographic_space(cp) || cp == '\\t')", KEPT),
    ("bool punctuation = after_punctuation;", "bool punctuation = after_punctuation && false;",
     "FirstLetter.AfterPunctuationThatWaits"),
    ("if (dutch && at < length", "if (dutch && at > length", "FirstLetter.DutchIj"),
))

if __name__ == "__main__":
    raise SystemExit(check("first_letter", MUTANTS, "each rule of the first-letter pattern is held by its case"))
