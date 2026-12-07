#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Compare held-out Japanese auto-phrase line breaks with pinned Chromium.

The sentences are the first-party files tools/layout/phrase_text/<split>-*.txt (default split: test), which the
model was never trained on; every sentence is laid out at ten widths and its line breaks compared exactly.

The score is taken with Chromium given `line-break: strict`, which is the rule this engine's default (CSS
`normal`) applies to small kana: pinned Chromium's own `auto` also breaks before them, which CSS Text 3 forbids
for `normal`. `--line-break auto` leaves Chromium at that value, to record how far the divergence reaches. The
target is 95% of layouts identical.
"""
import argparse
import importlib.util
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TEXT = ROOT / "tools/layout/phrase_text"
ORACLE = ROOT / "tools/oracle/css_layout_diff.py"
WIDTHS = (60, 80, 100, 120, 140, 160, 180, 200, 240, 300)


def load_oracle():
    spec = importlib.util.spec_from_file_location("css_layout_diff", ORACLE)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def own_line_ends(chars):
    result = []
    for i in range(len(chars) - 1):
        left, right = chars[i], chars[i + 1]
        if left is not None and right is not None:
            if abs(left[1] / 64.0 - right[1] / 64.0) > 1:
                result.append(i + 1)
    return result


def oracle_line_ends(answer):
    result = []
    chars = answer["chars"]
    for i in range(len(chars) - 1):
        left, right = chars[i], chars[i + 1]
        if left is not None and right is not None and abs(left[1] - right[1]) > 1:
            result.append(i + 1)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--split", default="test")
    parser.add_argument("--show", type=int, default=12)
    parser.add_argument("--line-break", choices=("strict", "auto"), default="strict", help="Chromium's line-break")
    args = parser.parse_args()
    chromium = {"lineBreak": args.line_break}
    sentences = []
    for path in sorted(TEXT.glob(args.split + "-*.txt")):
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if line.strip():
                sentences.append({"id": "%s-%04d" % (path.stem, number), "text": line.strip()})
    cases = []
    for sentence in sentences:
        for width in WIDTHS:
            name = "%s-%d" % (sentence["id"], width)
            cases.append((name, sentence["text"], "horizontal", "mixed", width,
                          "start", "ltr", "auto",
                          {**chromium, "wordBreak": "auto-phrase", "lang": "ja",
                           "driver": ("--word-break", "auto-phrase",
                                      "--content-language", "ja")}))

    oracle = load_oracle()
    expected = oracle.chrome_rects(cases)
    mismatches = 0
    compared = 0
    true_positive = false_positive = false_negative = 0
    samples = []
    for case, answer in zip(cases, expected):
        actual = oracle.ours(case)
        expected_ends = oracle_line_ends(answer)
        actual_ends = own_line_ends(actual["chars"])
        expected_set, actual_set = set(expected_ends), set(actual_ends)
        true_positive += len(expected_set & actual_set)
        false_positive += len(actual_set - expected_set)
        false_negative += len(expected_set - actual_set)
        compared += 1
        if actual_ends != expected_ends:
            mismatches += 1
            if len(samples) < args.show:
                samples.append((case[0], expected_ends, actual_ends))
    print("Japanese auto-phrase %s oracle (Chromium line-break: %s): %d sentences, %d/%d line-break layouts match (%d differ, %.1f%% match)" %
          (args.split, args.line_break, len(sentences), compared - mismatches, compared, mismatches,
           100.0 * (compared - mismatches) / compared))
    for name, expected_ends, actual_ends in samples:
        print("%s differs: Chromium %s, this %s" %
              (name, expected_ends, actual_ends))
    precision = true_positive / (true_positive + false_positive) if true_positive + false_positive else 0
    recall = true_positive / (true_positive + false_negative) if true_positive + false_negative else 0
    f1 = 2 * precision * recall / (precision + recall) if precision + recall else 0
    print("held-out break endpoint agreement: precision %.3f, recall %.3f, F1 %.3f" %
          (precision, recall, f1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
