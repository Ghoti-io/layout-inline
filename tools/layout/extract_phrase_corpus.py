#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Cut the downloaded real Japanese text into the sentence files the phrase model is labeled and scored on.

    extract_phrase_corpus.py CORPUS_DIR           the first selection
    extract_phrase_corpus.py CORPUS_DIR --more N  N more training sentences, once the first are labeled

CORPUS_DIR holds what was downloaded and nothing else:

- aozora-works/<work id>.zip and aozora-manifest.tsv (id, split, author, title, first_year, url, bytes, sha256):
  Aozora Bunko works in modern spelling, out of copyright, not translations, first published by 1930;
- commonvoice/sentence-collector.txt: Mozilla Common Voice's Japanese sentences, released as CC0.

Writes tools/layout/phrase_text/{train,validation,test,heldout}-{az,cv}-1.txt and, beside them,
phrase_corpus_ja.tsv saying which lines of which file came from each source. Aozora is split by whole author, so no writer is on
both sides. Choices are by hash, so the same downloads always give the same files. Every download is checked
against its recorded SHA-256.

`--more` takes sentences not used before, from every work by a training author (aozora-manifest-2.tsv lists the
further downloads), and keeps those the committed model is least sure of: the most positions, per character,
whose score is near zero. It writes phrase_text/train-az-2.txt and adds those lines' sources.
"""
import collections
import csv
import hashlib
import json
import lzma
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


MARGIN = 4.0  # a score this close to zero, in the model's units, counts as unsure
PER_WORK_MORE = 400


def load_model():
    """The committed header's weights, as {table: {code points: weight}} and its bias."""
    sys.path.insert(0, str(ROOT / "tools/layout"))
    import train_phrase_model as trainer

    source = (ROOT / "src/layout/phrase_model_ja.h").read_text(encoding="utf-8")
    tables = []
    for index, (_, width) in enumerate(trainer.WINDOWS):
        keys = re.search(r"keys_%d\[\] = \{(.*?)\};" % index, source, re.S).group(1)
        weights = re.search(r"weights_%d\[\] = \{(.*?)\};" % index, source, re.S).group(1)
        table = {}
        for key, weight in zip(re.findall(r"0x[0-9A-F]+", keys), re.findall(r"-?\d+", weights)):
            value = int(key, 16)
            table[tuple((value >> shift) & 0x1FFFFF for shift in (42, 21, 0)[:width])] = int(weight) / trainer.SCALE
        tables.append(table)
    bias = int(re.search(r"phrase_model_ja_bias = (-?\d+);", source).group(1)) / trainer.SCALE
    return trainer, tables, bias


def unsureness(sentence, model):
    trainer, tables, bias = model
    points = [ord(c) for c in sentence]
    unsure = 0
    for boundary in range(1, len(points)):
        score = bias + sum(tables[t].get(units, 0) for t, units in trainer.features(points, 0, boundary))
        unsure += abs(score) < MARGIN
    return unsure / len(points)


def work_sentences(corpus, work):
    path = corpus / "aozora-works" / (work["id"] + ".zip")
    if hashlib.sha256(path.read_bytes()).hexdigest() != work["sha256"]:
        raise SystemExit("%s.zip does not match the manifest" % work["id"])
    with zipfile.ZipFile(path) as archive:
        names = [n for n in archive.namelist() if n.lower().endswith(".txt")]
        if len(names) != 1:
            return set()
        return {s for s in aozora_sentences(archive.read(names[0])) if usable(s)}


def read_manifest(path):
    with open(path, encoding="utf-8") as handle:
        return list(csv.DictReader(handle, delimiter="\t", quoting=csv.QUOTE_NONE))


def more(corpus, count):
    labels = ROOT / "tools/layout/phrase_labels_ja.json.xz"
    taken = {row["text"] for row in json.loads(lzma.decompress(labels.read_bytes()))["texts"]}
    for path in TEXT.glob("*.txt"):
        if path.name != "train-az-2.txt":
            taken.update(path.read_text(encoding="utf-8").split())
    model = load_model()
    candidates = []
    works = read_manifest(corpus / "aozora-manifest.tsv") + read_manifest(corpus / "aozora-manifest-2.tsv")
    for work in sorted(works, key=lambda w: digest(w["id"])):
        if work["split"] != "train" or int(digest("slice:" + work["author"]), 16) % 12 in (0, 1):
            continue  # held-out, validation and test authors are never trained on
        found = sorted(work_sentences(corpus, work) - taken, key=digest)[:PER_WORK_MORE]
        taken.update(found)
        source = "\t".join((work["url"], work["sha256"], work["author"], work["title"]))
        candidates += [(unsureness(s, model), digest(s), s, source) for s in found]
    chosen = sorted(sorted(candidates, key=lambda c: (-c[0], c[1]))[:count], key=lambda c: c[1])
    name = "train-az-2.txt"
    (TEXT / name).write_text("".join(c[2] + "\n" for c in chosen), encoding="utf-8", newline="\n")
    numbers = collections.defaultdict(list)
    for number, c in enumerate(chosen, 1):
        numbers[c[3]].append(str(number))
    rows = SOURCES.read_text(encoding="utf-8").splitlines()
    by_source = {}
    for row in rows[1:]:
        source, lines = row.rsplit("\t", 1)
        by_source[source] = [part for part in lines.split(";") if not part.startswith(name + ":")]
    for source, at in numbers.items():
        by_source.setdefault(source, []).append("%s:%s" % (name, ",".join(at)))
    rows = rows[:1] + ["%s\t%s" % (source, ";".join(by_source[source])) for source in sorted(by_source)
                       if by_source[source]]
    SOURCES.write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")
    print("%d candidates, %d taken from %d works" % (len(candidates), len(chosen), len(numbers)))


def main():
    corpus = Path(sys.argv[1])
    if sys.argv[2:3] == ["--more"]:
        more(corpus, int(sys.argv[3]))
        return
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
