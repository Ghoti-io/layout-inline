#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Cut the downloaded real Japanese text into the sentence files the phrase model is labeled and scored on.

    extract_phrase_corpus.py CORPUS_DIR

CORPUS_DIR holds what was downloaded and nothing else:

- aozora-works/<work id>.zip and aozora-manifest.tsv (id, split, author, title, first_year, url, bytes, sha256):
  Aozora Bunko works in modern spelling, out of copyright, not translations, first published by 1930;
- commonvoice/sentence-collector.txt: Mozilla Common Voice's Japanese sentences, released as CC0.

Writes tools/layout/phrase_text/{train,validation,test,heldout}-{az,cv}-1.txt and, beside them,
phrase_corpus_ja.tsv saying which lines of which file came from each source. Aozora is split by whole author, so no writer is on
both sides. Choices are by hash, so the same downloads always give the same files. Every download is checked
against its recorded SHA-256.
"""
import collections
import csv
import hashlib
import re
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TEXT = ROOT / "tools/layout/phrase_text"
SOURCES = ROOT / "tools/layout/phrase_corpus_ja.tsv"
CV_COMMIT = "f7f266927a264bdaa0b4c9e495f8ab0bb4aba4b8"
CV_SHA256 = "964acfaa4c6ed0f968fbeb152300ab800bb30fce5b2e4c234201ffb3a971598b"
CV_URL = ("https://raw.githubusercontent.com/common-voice/common-voice/%s/server/data/ja/sentence-collector.txt"
          % CV_COMMIT)
SHORTEST, LONGEST = 12, 60
PER_WORK = {"train": 60, "validation": 8, "test": 8, "heldout": 10}
LIMIT = {"train": 40000, "validation": 400, "test": 400, "heldout": 1000}

# Kana, the ideographs, and the punctuation Japanese prose is set with. A sentence holding anything else (Latin
# text, an unrepresentable character marked with a reference sign, an old repeat mark) is left out whole.
ALLOWED = re.compile("[、-〃々-】〔〕〜ぁ-ゖゝゞァ-ヾ"
                     "㐀-䶿一-鿿—―‥…！（），．０-９"
                     "：？・]+")
SENTENCE = re.compile("[^。！？]+[。！？]+[」』）]*")


def digest(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def usable(sentence):
    if not SHORTEST <= len(sentence) <= LONGEST or not ALLOWED.fullmatch(sentence):
        return False
    if not re.search("[ぁ-ゖ]", sentence):
        return False
    return all(sentence.count(a) == sentence.count(b) for a, b in ("「」", "『』", "（）"))


def aozora_sentences(data):
    """The body of one work: no header, colophon, ruby readings or editors' annotations."""
    lines = data.decode("cp932", errors="replace").split("\r\n")
    rules = [i for i, line in enumerate(lines) if line.startswith("-----")]
    first = rules[1] + 1 if len(rules) >= 2 else 1
    for line in lines[first:]:
        if line.startswith(("底本：", "底本:")):
            break
        line = re.sub("［＃[^］]*］", "", line)
        line = re.sub("《[^》]*》", "", line).replace("｜", "").strip(" 　")
        for match in SENTENCE.finditer(line):
            yield match.group().strip(" 　")


def main():
    corpus = Path(sys.argv[1])
    taken = set()  # one sentence is in one split only
    for path in TEXT.glob("*.txt"):
        if not re.search("-(az|cv)-", path.name):
            taken.update(path.read_text(encoding="utf-8").split())
    chosen = collections.defaultdict(list)  # (split, kind) -> [(sentence, source)]

    with open(corpus / "aozora-manifest.tsv", encoding="utf-8") as handle:
        works = list(csv.DictReader(handle, delimiter="\t", quoting=csv.QUOTE_NONE))
    for work in sorted(works, key=lambda w: digest(w["id"])):
        data = (corpus / "aozora-works" / (work["id"] + ".zip")).read_bytes()
        if hashlib.sha256(data).hexdigest() != work["sha256"]:
            raise SystemExit("%s.zip does not match the manifest" % work["id"])
        split = work["split"]
        if split == "train":  # two further author-level slices to measure on
            split = {0: "validation", 1: "test"}.get(int(digest("slice:" + work["author"]), 16) % 12, "train")
        with zipfile.ZipFile(corpus / "aozora-works" / (work["id"] + ".zip")) as archive:
            names = [n for n in archive.namelist() if n.lower().endswith(".txt")]
            if len(names) != 1:
                continue
            body = archive.read(names[0])
        found = sorted({s for s in aozora_sentences(body) if usable(s)} - taken, key=digest)[:PER_WORK[split]]
        taken.update(found)
        source = "\t".join((work["url"], work["sha256"], work["author"], work["title"]))
        chosen[split, "az"] += [(s, source) for s in found]

    data = (corpus / "commonvoice/sentence-collector.txt").read_bytes()
    if hashlib.sha256(data).hexdigest() != CV_SHA256:
        raise SystemExit("sentence-collector.txt does not match its recorded digest")
    for sentence in sorted({line.strip() for line in data.decode("utf-8").splitlines()}, key=digest):
        if not usable(sentence) or sentence in taken:
            continue
        taken.add(sentence)
        split = {0: "validation", 1: "test", 2: "heldout"}.get(int(digest("cv:" + sentence), 16) % 20, "train")
        chosen[split, "cv"].append((sentence, "\t".join((CV_URL, CV_SHA256, "Common Voice contributors", ""))))

    sources = collections.defaultdict(list)  # source -> ["file:line,line"]
    for (split, kind), found in sorted(chosen.items()):
        found = sorted(found, key=lambda pair: digest(pair[0]))[:LIMIT[split]]
        name = "%s-%s-1.txt" % (split, kind)
        (TEXT / name).write_text("".join(s + "\n" for s, _ in found), encoding="utf-8", newline="\n")
        numbers = collections.defaultdict(list)
        for number, (_, source) in enumerate(found, 1):
            numbers[source].append(str(number))
        for source, at in numbers.items():
            sources[source].append("%s:%s" % (name, ",".join(at)))
        print("%-22s %6d sentences" % (name, len(found)))
    rows = ["url\tsha256\tauthor\ttitle\tlines"]
    rows += ["%s\t%s" % (source, ";".join(sources[source])) for source in sorted(sources)]
    SOURCES.write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
