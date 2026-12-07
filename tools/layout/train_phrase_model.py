#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Train the Japanese phrase-boundary weights from recorded browser labels.

The labels (tools/layout/phrase_labels_ja.json.xz) say, for Japanese text and for a line starting at `s`:

- `positive` (s, q): pinned Chromium ended the line at q although more fit, so q is a phrase boundary;
- `negative` (s, q): a later opportunity q that still fit and was not taken, so q is not one;
- `plain` (s, f): the line ended at its fit f. If f is not itself a boundary then nothing inside the line is.

The model is a linear score over the characters around the boundary - single characters at -3..+2, pairs at -2..0
and triples at -3..0 - read from the line's first character on, with whatever lies before it or after the end of
the text standing for a pad. A boundary is a phrase boundary when the score is above zero. Training is logistic
regression with AdaGrad and L1 and L2 penalties, in two passes: the first uses positive and negative only, the
second adds as non-boundaries the inside of every `plain` line whose fit the first pass says is not a boundary.
The tables are learned data; no third-party model, source or weights are read or used. Needs numpy.

    train_phrase_model.py            write src/layout/phrase_model_ja.h
    train_phrase_model.py --check    fail if the committed header was made from other labels or another trainer
    train_phrase_model.py --metrics  also print agreement on each split
"""
import argparse
import hashlib
from array import array
import json
import lzma
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LABELS = ROOT / "tools/layout/phrase_labels_ja.json.xz"
OUTPUT = ROOT / "src/layout/phrase_model_ja.h"

# (offset from the boundary, width): the same windows the C scorer reads.
WINDOWS = [(-3, 1), (-2, 1), (-1, 1), (0, 1), (1, 1), (2, 1),
           (-2, 2), (-1, 2), (0, 2), (-3, 3), (-2, 3), (-1, 3), (0, 3)]
PAD = 0x110000
SCALE = 256
EPOCHS = 12
BATCH = 1024
LEARNING_RATE = 0.2
L1 = 0.003
L2 = 1e-4
PRUNE = 0.5  # smaller weights are dropped: it costs a little agreement and makes the tables a third the size
SEED = 7
HAND = ("train-a-", "train-b-", "train-c-", "train-css-", "train-quote-")
HAND_WEIGHT = 1  # an input seen in one of those sentences, written by hand for the model, counts this much
SPLITS = ("train", "validation", "test")


def features(points, start, boundary):
    """The model's inputs for `boundary` on a line that starts at `start`."""
    count = len(points)
    result = []
    for table, (offset, width) in enumerate(WINDOWS):
        first = boundary + offset
        result.append((table, tuple(points[j] if start <= j < count else PAD
                                    for j in range(first, first + width))))
    return tuple(result)


def build(np, rows):
    """Per split: the distinct inputs and what the labels say about them. Feature 0 means "not seen"."""
    ids = {}  # (table, code points) -> feature number
    sets = {}
    for split in SPLITS:  # train first: only it adds features
        # Every window lies in [boundary - 3, boundary + 2], so those six code points name an input. The corpus is
        # large: inputs and observations are held in arrays, not lists of objects.
        keys, matrix = {}, array("i")
        data = {"pos": array("i"), "neg": array("i"), "plain": [], "lines": [], "hand": array("i")}
        for row in rows:
            if row["split"] != split:
                continue
            points = [ord(c) for c in row["text"]]

            def sample(start, boundary):
                key = 0
                for j in range(boundary - 3, boundary + 3):
                    key = (key << 21) | (points[j] if start <= j < len(points) else PAD)
                at = keys.get(key)
                if at is None:
                    at = keys[key] = len(keys)
                    found = features(points, start, boundary)
                    if split == "train":
                        matrix.extend(ids.setdefault(f, len(ids) + 1) for f in found)
                    else:
                        matrix.extend(ids.get(f, 0) for f in found)
                if by_hand:
                    data["hand"].append(at)
                return at

            by_hand = row["id"].startswith(HAND)
            later = {}
            for start, boundary in row["positive"]:
                data["pos"].append(sample(start, boundary))
            for start, boundary in row["negative"]:
                data["neg"].append(sample(start, boundary))
                later.setdefault(start, []).append(boundary)
            for start, end in row["positive"]:
                data["lines"].append((sample(start, end),
                                      array("i", [sample(start, q) for q in later.get(start, []) if q > end])))
            for start, fit in row.get("plain", []):
                data["plain"].append((array("i", [sample(start, q) for q in row["opportunities"] if start < q < fit]),
                                      sample(start, fit)))
        data["x"] = np.frombuffer(matrix, dtype=np.int32).reshape(-1, len(WINDOWS))
        sets[split] = data
    return ids, sets


def fit(np, matrix, positive, negative, importance, size):
    """Each distinct input counts once, with the share of its observations that were boundaries as the target."""
    weights = np.zeros(size)
    squares = np.full(size, 1e-8)
    bias, bias_squares = 0.0, 1e-8
    used = np.nonzero(positive + negative)[0]
    target = positive[used] / (positive[used] + negative[used])
    rng = np.random.default_rng(SEED)
    for _ in range(EPOCHS):
        order = rng.permutation(len(used))
        for first in range(0, len(order), BATCH):
            chosen = order[first:first + BATCH]
            x = matrix[used[chosen]]
            score = bias + weights[x].sum(1)
            gradient = ((1.0 / (1.0 + np.exp(-np.clip(score, -30, 30))) - target[chosen])
                        * importance[used[chosen]])
            touched, inverse = np.unique(x.ravel(), return_inverse=True)
            g = np.bincount(inverse, weights=np.repeat(gradient, len(WINDOWS))) + L2 * weights[touched]
            squares[touched] += g * g
            rate = LEARNING_RATE / np.sqrt(squares[touched])
            value = weights[touched] - rate * g
            weights[touched] = np.sign(value) * np.maximum(np.abs(value) - rate * L1, 0)
            total = gradient.sum()
            bias_squares += total * total
            bias -= LEARNING_RATE * total / np.sqrt(bias_squares)
        weights[0] = 0
    return weights, float(bias)


def train(np, ids, sets):
    data = sets["train"]
    size = len(ids) + 1
    positive = np.bincount(data["pos"], minlength=len(data["x"])).astype(np.float64)
    negative = np.bincount(data["neg"], minlength=len(data["x"])).astype(np.float64)
    importance = np.ones(len(data["x"]))
    importance[data["hand"]] = HAND_WEIGHT
    weights, bias = fit(np, data["x"], positive, negative, importance, size)
    score = bias + weights[data["x"]].sum(1)
    # An input Chromium was seen to take as a boundary is never made weaker by an inference.
    weak = [i for inside, last in data["plain"] if score[last] <= 0 for i in inside if not positive[i]]
    weights, bias = fit(np, data["x"], positive,
                        negative + np.bincount(weak, minlength=len(data["x"])), importance, size)
    weights[np.abs(weights) < PRUNE] = 0
    return weights, bias


def report(np, sets, weights, bias):
    for split in SPLITS:
        data = sets[split]
        if not len(data["x"]):
            continue
        boundary = bias + weights[data["x"]].sum(1) > 0
        right = boundary[data["pos"]].sum() + (~boundary[data["neg"]]).sum()
        taken = sum(1 for end, later in data["lines"] if boundary[end] and not any(boundary[i] for i in later))
        kept = sum(1 for inside, last in data["plain"] if boundary[last] or not any(boundary[i] for i in inside))
        lines = len(data["lines"]) + len(data["plain"])
        print("%-10s boundaries %.4f, line ends %.4f over %d lines"
              % (split, right / (len(data["pos"]) + len(data["neg"])), (taken + kept) / lines, lines))
    print("features %d" % np.count_nonzero(weights))


def source_digests():
    return (hashlib.sha256(LABELS.read_bytes()).hexdigest(),
            hashlib.sha256(Path(__file__).read_bytes().replace(b"\r\n", b"\n")).hexdigest())


def render(ids, weights, bias, digests):
    tables = [[] for _ in WINDOWS]
    for (table, units), at in ids.items():
        quantized = max(-32767, min(32767, int(round(float(weights[at]) * SCALE))))
        if quantized:
            padded = units + (0,) * (3 - len(units))
            tables[table].append(((padded[0] << 42) | (padded[1] << 21) | padded[2], quantized))
    for table in tables:
        table.sort()
    lines = [
        "/*",
        " * SPDX-License-Identifier: LGPL-3.0-only",
        " * Copyright (C) 2026 Corey Pennycuff",
        " *",
        " * This file is part of Ghoti.io Layout Inline.",
        " *",
        " * Ghoti.io Layout Inline is free software: you can redistribute it and/or modify it",
        " * under the terms of the GNU Lesser General Public License version 3 as",
        " * published by the Free Software Foundation.",
        " */",
        "",
        "#include <ghoti.io/layout-inline/macros.h>",
        "",
        "/* Generated from first-party text and pinned Chromium break labels by tools/layout/train_phrase_model.py.",
        " * labels  SHA-256 %s" % digests[0],
        " * trainer SHA-256 %s" % digests[1],
        " * A key is up to three code points, 21 bits each, the first highest; a weight is in 1/%d." % SCALE,
        " * No third-party model source or weights are used. */",
    ]
    for index, table in enumerate(tables):
        entries = table or [(0, 0)]
        lines.append("static const uint64_t phrase_model_ja_keys_%d[] = {" % index)
        for first in range(0, len(entries), 6):
            lines.append("  " + " ".join("0x%Xu," % key for key, _ in entries[first:first + 6]))
        lines.append("};")
        lines.append("static const int16_t phrase_model_ja_weights_%d[] = {" % index)
        for first in range(0, len(entries), 16):
            lines.append("  " + " ".join("%d," % weight for _, weight in entries[first:first + 16]))
        lines.append("};")
    count = len(tables)
    for name, kind in (("keys", "uint64_t"), ("weights", "int16_t")):
        lines.append("static const %s * const phrase_model_ja_%s[%d] = {%s};" % (
            kind, name, count, ", ".join("phrase_model_ja_%s_%d" % (name, i) for i in range(count))))
    lines.append("static const size_t phrase_model_ja_counts[%d] = {%s};" % (
        count, ", ".join(str(max(1, len(t))) for t in tables)))
    lines.append("static const int32_t phrase_model_ja_bias = %d;" % int(round(bias * SCALE)))
    lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--metrics", action="store_true")
    args = parser.parse_args()
    digests = source_digests()
    if args.check:
        committed = OUTPUT.read_text(encoding="utf-8") if OUTPUT.exists() else ""
        if any(digest not in committed for digest in digests):
            raise SystemExit("phrase_model_ja.h is stale; run tools/layout/train_phrase_model.py")
        return
    import numpy as np

    rows = json.loads(lzma.decompress(LABELS.read_bytes()))["texts"]
    ids, sets = build(np, rows)
    weights, bias = train(np, ids, sets)
    if args.metrics:
        report(np, sets, weights, bias)
    OUTPUT.write_text(render(ids, weights, bias, digests), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
