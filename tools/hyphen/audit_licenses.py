#!/usr/bin/env python3
"""Classify the licence of every language's TeX hyphenation patterns, at the pinned commit.

Each pattern file's header (the `%` comment lines before the first pattern) names its licence. This fetches them, reads
the header for a known licence, and prints one line per file: the file, a class and the line that decided it. Classes:
`permissive` (MIT, BSD, CC0, public domain, or the notice-preserving "copying and distribution ... permitted"
grant), `lgpl` (compatible with this library's LGPL-3.0-only as a combination), `copyleft` (GPL, MPL, CC-BY-SA: a
decision for a person before the file is shipped) and `unknown` (read it by hand). The library ships none of them; this
is the list to read before one is bundled anywhere.

Usage: audit_licenses.py [--tsv FILE]

Copyright 2026 by Corey Pennycuff
"""
import json
import re
import sys
import urllib.request

COMMIT = "5684c0f51c0b81133db2efbe60a408b4155a3ff5"
API = ("https://api.github.com/repos/hyphenation/tex-hyphen/contents/hyph-utf8/tex/generic/hyph-utf8/patterns/tex"
       "?ref=" + COMMIT)
RULES = [
    ("permissive", r"public domain|CC0|(name|licen[cs]e)\s*:\s*MIT|MIT licen|\bBSD\b|permitted in any medium without royalty|permission is hereby granted"),
    ("lgpl", r"\bLGPL\b|Lesser General Public"),
    ("copyleft", r"\bGPL\b|General Public License|\bMPL\b|Mozilla Public|Creative Commons|CC-BY|LPPL|LaTeX Project"),
]


def get(url):
    with urllib.request.urlopen(url, timeout=60) as r:
        return r.read().decode("utf-8", "replace")


def header(text):
    out = []
    for line in text.splitlines():
        if line.startswith("%") or not line.strip():
            out.append(line)
        else:
            break
    return "\n".join(out)


def classify(head):
    # A permissive grant listed beside a copyleft one is "either": the strictest first would hide it, so the first
    # rule that matches wins and the line printed is the evidence to read.
    for name, pattern in RULES:
        m = re.search(pattern, head, re.I)
        if m:
            line = next(l for l in head.splitlines() if re.search(pattern, l, re.I))
            return name, line.strip("% ").strip()
    return "unknown", ""


def main():
    tsv = sys.argv[sys.argv.index("--tsv") + 1] if "--tsv" in sys.argv else None
    rows = []
    for entry in json.loads(get(API)):
        if not entry["name"].endswith(".tex") or not entry["name"].startswith("hyph-"):
            continue
        cls, line = classify(header(get(entry["download_url"])))
        rows.append((entry["name"], cls, line[:120]))
    for r in rows:
        print("%-28s %-10s %s" % r)
    counts = {}
    for r in rows:
        counts[r[1]] = counts.get(r[1], 0) + 1
    print(counts, file=sys.stderr)
    if tsv:
        with open(tsv, "w") as f:
            for r in rows:
                f.write("\t".join(r) + "\n")


main()
