#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Label every break opportunity of Japanese text as a phrase boundary or not, from pinned Chromium.

The texts are in tools/layout/phrase_text/*.txt: first-party sentences, and public-domain and CC0 ones cut by
extract_phrase_corpus.py. Only rendered line ends are read; the browser's
model, source and weights are never read or copied.

How a label is read. With `word-break: auto-phrase` Chromium breaks a line at the last phrase boundary that
fits, and at the last ordinary break opportunity when no phrase boundary fits. So at one width, with the line
starting at 0, let `f` be where `word-break: normal` ends the first line (the last opportunity that fits) and `e`
where `auto-phrase` ends it. (A label is for a boundary *and the line start it was read from*: Chromium's phrase
boundaries are read from the text starting at the line's first character, so the same boundary can differ between
two starts.) If `e < f` then `e` is a phrase boundary and no opportunity in `(e, f]` is. If
`e == f` the line is recorded as `plain`: `f` is a boundary or there was none to choose, and the trainer decides
which it takes it for.
The same reading applies to every later line of a layout, with `f` computed from the characters' own extents
(the last opportunity that fits from that line's start), so one layout at one width labels each of its lines.
A position labeled both ways is recorded as a conflict, which would mean the boundaries depend on more than the
text.
"""
import argparse
import hashlib
import importlib.util
import json
import lzma
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TEXT = ROOT / "tools/layout/phrase_text"
OUTPUT = ROOT / "tools/layout/phrase_labels_ja.json.xz"
ORACLE = ROOT / "tools/oracle/css_layout_diff.py"
BATCH = 10


def load_oracle():
    spec = importlib.util.spec_from_file_location("css_layout_diff", ORACLE)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def line_ends(answer):
    chars = answer["chars"]
    ends = []
    for i in range(len(chars) - 1):
        left, right = chars[i], chars[i + 1]
        if left is not None and right is not None and abs(left[1] - right[1]) > 1:
            ends.append(i + 1)
    return ends


def case(name, text, word_break, width):
    return (name, text, "horizontal", "mixed", width, "start", "ltr", "auto",
            {"wordBreak": word_break, "lang": "ja"})


# Widths in CSS pixels at the oracle's 50px font: from about one character to about eight.
WIDTHS = list(range(45, 480, 9))
TOLERANCE = 0.1


def save_labels(path, content):
    packed = json.dumps(content, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    path.write_bytes(lzma.compress(packed, preset=9))


def label(texts, oracle, save=None):
    results = []
    for first in range(0, len(texts), BATCH):
        batch = texts[first:first + BATCH]
        cases = [case("w", row["text"], "normal", 8000) for row in batch]
        for row in batch:
            for word_break in ("normal", "auto-phrase"):
                for width in WIDTHS:
                    cases.append(case("%s-%s-%d" % (row["id"], word_break, width),
                                      row["text"], word_break, width))
        answers = oracle.chrome_rects(cases)
        wide = answers[:len(batch)]
        at = len(batch)
        for offset, row in enumerate(batch):
            chars = wide[offset]["chars"]
            n = len(chars)
            if n != len(row["text"]):
                # Astral characters or an unusual segmentation: not worth a mislabel.
                print("skipping %r: %d measured characters" % (row["text"], n), flush=True)
                continue
            x0 = [c[0] if c is not None else None for c in chars]
            x1 = [c[0] + c[2] if c is not None else None for c in chars]
            normal = answers[at:at + len(WIDTHS)]
            phrase = answers[at + len(WIDTHS):at + 2 * len(WIDTHS)]
            at += 2 * len(WIDTHS)
            opportunities = set()
            for row_n in normal:
                opportunities.update(line_ends(row_n))
            opportunities = sorted(opportunities)
            positive, negative = set(), set()  # (line start, boundary)
            plain = set()  # (line start, fit): the line ended at the fit itself
            for width, row_p in zip(WIDTHS, phrase):
                ends = line_ends(row_p) + [n]
                start = 0
                for end in ends:
                    if end == n:
                        break
                    # The last opportunity that fits from this start: Chromium's own fit, from the extents.
                    fit = None
                    ambiguous = False
                    for q in opportunities + [n]:
                        if q <= start or x0[start] is None or x1[q - 1] is None:
                            continue
                        room = width - (x1[q - 1] - x0[start])
                        if abs(room) < TOLERANCE:
                            ambiguous = True
                        if room >= 0:
                            fit = q
                    if fit is not None and not ambiguous and fit < n and end < fit:
                        positive.add((start, end))
                        negative.update((start, q) for q in opportunities if end < q <= fit)
                    elif fit is not None and not ambiguous and fit < n and end == fit and fit - start >= 2:
                        plain.add((start, fit))
                    start = end
            conflict = sorted(positive & negative)
            results.append({"id": row["id"], "split": row["split"], "text": row["text"],
                            "opportunities": opportunities,
                            "positive": [list(x) for x in sorted(positive)],
                            "negative": [list(x) for x in sorted(negative - positive)],
                            "plain": [list(x) for x in sorted(plain)],
                            "conflicts": [list(x) for x in conflict]})
        print("labeled %d/%d" % (min(first + BATCH, len(texts)), len(texts)), flush=True)
        if save is not None and (first // BATCH) % 100 == 99:
            save(results)
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("files", nargs="*", help="text files to label (default: all, split by file name)")
    parser.add_argument("--output", default=str(OUTPUT))
    args = parser.parse_args()
    files = [Path(f) for f in args.files] or sorted(TEXT.glob("*.txt"))
    texts = []
    for path in files:
        split = path.stem.split("-")[0]
        if split == "heldout":
            continue  # never labeled, so never trained or tuned on
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if line.strip():
                texts.append({"id": "%s-%04d" % (path.stem, number), "split": split, "text": line.strip()})
    oracle = load_oracle()
    out = Path(args.output)
    done = {}
    if out.exists():
        for row in json.loads(lzma.decompress(out.read_bytes()))["texts"]:
            done[row["text"]] = row
        # A recorded text keeps its place whether or not a file under phrase_text/ still holds it.
        if not args.files:
            listed = {t["text"] for t in texts}
            texts += [{"id": r["id"], "split": r["split"], "text": r["text"]}
                      for r in done.values() if r["text"] not in listed]
    # A row labeled before `plain` existed has to be labeled again.
    todo = [t for t in texts if t["text"] not in done or "plain" not in done[t["text"]]]
    todo.sort(key=lambda t: (t["id"].startswith("train-gen"), t["id"]))
    print("%d texts, %d already labeled" % (len(texts), len(texts) - len(todo)), flush=True)

    def write(rows_done):
        for row in rows_done:
            done[row["text"]] = row
        kept = [dict(done[t["text"]], id=t["id"], split=t["split"]) for t in texts if t["text"] in done]
        save_labels(out, {"format": 1, "widths_px": [WIDTHS[0], WIDTHS[-1], WIDTHS[1] - WIDTHS[0]],
                                   "texts": kept})

    for row in label(todo, oracle, write) if todo else []:
        done[row["text"]] = row
    by_text = {t["text"]: t for t in texts}
    rows = []
    for t in texts:
        if t["text"] not in done:
            continue  # skipped above: it did not measure one box per character
        row = dict(done[t["text"]])
        row["id"], row["split"] = t["id"], t["split"]
        rows.append(row)
    result = {"format": 1, "oracle": oracle.oracle_env.provenance(["chrome"]), "widths_px": [WIDTHS[0], WIDTHS[-1], WIDTHS[1] - WIDTHS[0]],
              "texts": rows}
    save_labels(out, result)
    pos = sum(len(r["positive"]) for r in rows)
    neg = sum(len(r["negative"]) for r in rows)
    opp = sum(len(r["opportunities"]) for r in rows)
    conf = sum(len(r.get("conflicts", [])) for r in rows)
    print("texts %d: %d positive, %d negative, %d conflicts" % (len(rows), pos, neg, conf))


if __name__ == "__main__":
    main()
