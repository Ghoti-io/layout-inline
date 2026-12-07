#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Generate first-party Japanese training text from word lists and sentence patterns.

The words and patterns are authored here; nothing is taken from any corpus, phrase list or model. The sentences are
not meant to be good Japanese, only to put common words next to common particles and inflections in many
combinations, so that the browser's labels (tools/layout/collect_phrase_labels.py) cover the character n-grams that
real text contains. Output is deterministic for a seed. Run: gen_phrase_text.py [count] [seed] > train-gen.txt
"""
import random
import sys

import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import phrase_vocab_ja as V

NOUNS = V.NOUNS
KATAKANA = V.KATAKANA
TIME = ["朝", "昼", "夕方", "夜", "今朝", "今晩", "毎日", "毎週", "毎年", "去年", "来年", "来週", "先月", "昨日", "明日",
        "三年前", "二日後", "今月末", "来月の初め", "先週の土曜日", "午前九時", "午後三時半", "正午", "夜中", "子供のころ",
        "学生時代", "休みの日", "雨の日", "春になると", "冬の間", "その後", "しばらくして", "数年前", "最近", "今年の夏"]
PLACE = ["家の近く", "駅の前", "学校の中", "会社の入り口", "公園の奥", "町の中心", "海の近く", "山の上", "川のそば", "店の外",
         "図書館の二階", "病院の裏", "空港の出口", "広場の真ん中", "道の向こう側", "隣の部屋", "遠い国", "小さな村", "大きな街"]
ENDINGS = ["です", "でした", "でしょう", "ではありません", "だった", "である", "だと思います", "かもしれません", "ようです",
           "そうです", "らしい", "はずです", "ことになりました", "ことがあります", "ことができます", "ようにしています",
           "ことにしました", "つもりです", "予定です", "必要があります", "と言われています", "と考えられます",
           "ではないでしょうか", "のではないかと思います", "わけではありません", "に違いありません"]
PARTICLES = ["は", "が", "を", "に", "で", "と", "も", "の", "へ", "から", "まで", "より", "だけ", "しか", "ほど", "など", "ばかり"]

GODAN = {"く": "かきいけこ", "ぐ": "がぎいげご", "す": "さしせそ", "つ": "たちってと", "ぬ": "なにんねの", "ぶ": "ばびんべぼ",
         "む": "まみんめも", "る": "らりっれろ", "う": "わいっえお"}
ROWS = {"く": "かきけこ", "ぐ": "がぎげご", "す": "さしせそ", "つ": "たちてと", "ぬ": "なにねの", "ぶ": "ばびべぼ", "む": "まみめも",
        "る": "らりれろ", "う": "わいえお"}


def conj(entry, rng):
    word, kind = entry.split(":")
    if kind == "s":
        tails = ["する", "した", "して", "します", "しない", "している", "された", "させる", "できる", "しました", "しています",
                 "しなければならない", "するために", "することにした", "したい", "しなかった", "しようと思う"]
        return word + rng.choice(tails)
    if kind == "i":
        stem = word[:-1]
        tails = ["る", "ない", "ます", "た", "て", "れば", "よう", "られる", "させる", "ている", "ていた", "なかった", "ませんでした",
                 "たい", "ました", "ている", "ながら", "たり", "たら", "ずに", "られた", "ようとした", "なければならない"]
        return stem + rng.choice(tails)
    stem, last = word[:-1], word[-1]
    a, i, e, o = ROWS[last]
    t_form = {"く": ("いて", "いた"), "ぐ": ("いで", "いだ"), "す": ("して", "した"), "つ": ("って", "った"), "る": ("って", "った"),
              "う": ("って", "った"), "ぬ": ("んで", "んだ"), "ぶ": ("んで", "んだ"), "む": ("んで", "んだ")}[last]
    if word == "行く":
        t_form = ("って", "った")
    options = [word, stem + a + "ない", stem + i + "ます", stem + i + "ました", stem + t_form[0], stem + t_form[1],
               stem + e + "ば", stem + o + "う", stem + i + "たい", stem + a + "れる", stem + a + "せる",
               stem + t_form[0] + "いる", stem + t_form[0] + "いた", stem + a + "なかった", stem + i + "ながら",
               stem + t_form[1] + "り", stem + t_form[1] + "ら", stem + a + "ずに", stem + i + "ません"]
    return rng.choice(options)


def verb_plain(rng):
    """A verb in a form that can modify a noun (plain past or non-past)."""
    entry = rng.choice(V.VERBS)
    word, kind = entry.split(":")
    if kind == "s":
        return word + rng.choice(["する", "した", "している"])
    stem, last = word[:-1], word[-1]
    if kind == "i":
        return stem + rng.choice(["る", "た", "ている", "ない"])
    t_form = {"く": "いた", "ぐ": "いだ", "す": "した", "つ": "った", "る": "った", "う": "った", "ぬ": "んだ", "ぶ": "んだ", "む": "んだ"}[last]
    if word == "行く":
        t_form = "った"
    return rng.choice([word, stem + t_form, stem + ROWS[last][0] + "ない"])


def iadj(rng, form):
    word = rng.choice(V.IADJ)
    stem = word[:-1]
    return {"attr": word, "adv": stem + "く", "past": stem + "かった", "neg": stem + "くない", "te": stem + "くて",
            "ba": stem + "ければ", "sa": stem + "さ", "sugi": stem + "すぎる", "sou": stem + "そう"}[form]


def nadj(rng, form):
    word = rng.choice(V.NADJ)
    return {"attr": word + "な", "adv": word + "に", "end": word + rng.choice(["だ", "です", "でした", "だった"]),
            "te": word + "で"}[form]


def noun(rng):
    r = rng.random()
    if r < 0.12:
        return rng.choice(KATAKANA)
    return rng.choice(NOUNS)


LATIN = ["API", "PC", "USB", "CPU", "AI", "Wi-Fi", "SNS", "PDF", "URL", "ID", "OK", "TV", "GPS", "IT", "DVD", "LED", "NHK",
         "Windows", "Linux", "Python", "Google", "iPhone", "Excel", "Word", "Tokyo", "Paris", "London", "New York",
         "COVID-19", "A4", "B5", "T字路", "X線", "Eメール", "Web", "HTTP", "SQL", "JR", "UFO", "CD"]
UNITS = ["年", "月", "日", "時", "分", "秒", "円", "パーセント", "キロ", "キログラム", "メートル", "センチ", "人", "回", "個", "台",
         "件", "点", "歳", "度", "倍", "階", "号", "番", "週間", "時間", "か月", "万円", "億円", "平方メートル", "リットル", "ページ"]
FW = "０１２３４５６７８９"


def number(rng):
    r = rng.random()
    if r < 0.5:
        n = str(rng.choice([1, 2, 3, 5, 8, 10, 12, 15, 20, 24, 30, 45, 50, 100, 120, 365, 1000, 2025, 2026, 1998, 7, 9, 11, 4, 6]))
    elif r < 0.8:
        n = str(rng.randint(1, 99999))
    elif r < 0.9:
        n = "%d.%d" % (rng.randint(0, 99), rng.randint(0, 9))
    else:
        n = "".join(FW[int(d)] for d in str(rng.randint(1, 9999)))
    return n


def numeric_np(rng):
    r = rng.random()
    if r < 0.4:
        return number(rng) + rng.choice(UNITS)
    if r < 0.55:
        return "%s年%s月%s日" % (rng.randint(1990, 2030), rng.randint(1, 12), rng.randint(1, 28))
    if r < 0.7:
        return rng.choice(["午前", "午後", "毎週", "毎月", "約", "およそ", "全体の", "前年比", "合計"]) + number(rng) + rng.choice(UNITS)
    if r < 0.85:
        return rng.choice(LATIN)
    return rng.choice(LATIN) + rng.choice(["の", "を", "で", "は", "が", "に"]) + noun(rng)


def np_simple(rng):
    r = rng.random()
    if r < 0.10:
        return numeric_np(rng) + ("" if rng.random() < 0.5 else "の" + noun(rng))
    n = noun(rng)
    if r < 0.45:
        return n
    if r < 0.60:
        return noun(rng) + "の" + n
    if r < 0.72:
        return iadj(rng, "attr") + n
    if r < 0.80:
        return nadj(rng, "attr") + n
    if r < 0.90:
        return verb_plain(rng) + n
    if r < 0.95:
        return rng.choice(V.COUNTERS) + "の" + n
    return rng.choice(TIME) + "の" + n


def pred(rng):
    r = rng.random()
    if r < 0.62:
        return conj(rng.choice(V.VERBS), rng) + rng.choice(["。", "。", "。", ""])
    if r < 0.72:
        return iadj(rng, "past") + "。" if rng.random() < 0.5 else iadj(rng, "attr") + rng.choice(["です。", "と思います。"])
    if r < 0.80:
        return nadj(rng, "end") + "。"
    return rng.choice(ENDINGS) + "。"


def clause(rng):
    """A clause that ends in a verb form and can be followed by a connective."""
    subj = np_simple(rng) + rng.choice(["が", "は", "も"])
    obj = np_simple(rng) + rng.choice(["を", "に", "で", "と", "から", "へ"])
    v = conj(rng.choice(V.VERBS), rng)
    return rng.choice([subj + v, obj + v, subj + obj + v, rng.choice(TIME) + "、" + obj + v,
                       rng.choice(ADVERBS) + v])


ADVERBS = V.ADVERBS
CONNECT = ["ので、", "が、", "けれど、", "ため、", "から、", "と、", "ば、", "のに、", "ながら、", "て、", "ても、", "たら、", "ところ、"]


def sentence(rng):
    r = rng.random()
    if r < 0.30:
        return clause(rng) + "。" if False else rng.choice(TIME) + "、" + np_simple(rng) + rng.choice(PARTICLES[:4]) + np_simple(rng) \
            + rng.choice(["を", "に", "で"]) + pred(rng)
    if r < 0.50:
        return clause(rng) + rng.choice(["ので、", "が、", "けれど、", "ため、", "から、", "のに、", "ところ、"]) + np_simple(rng) \
            + rng.choice(["が", "は", "を"]) + pred(rng)
    if r < 0.62:
        return np_simple(rng) + "は" + iadj(rng, "adv") + conj(rng.choice(V.VERBS), rng) + rng.choice(["。", "という。"])
    if r < 0.72:
        return "「" + clause(rng) + "」と" + np_simple(rng) + rng.choice(["は", "が"]) + rng.choice(["言った", "言いました", "答えた", "思った"]) + "。"
    if r < 0.82:
        return np_simple(rng) + "の" + noun(rng) + "について、" + rng.choice(TIME) + "に" + np_simple(rng) + "が" \
            + conj(rng.choice(V.VERBS), rng) + rng.choice(ENDINGS[:8]) + "。"
    if r < 0.90:
        return rng.choice(PLACE) + "で" + np_simple(rng) + "を" + conj(rng.choice(V.VERBS), rng) + rng.choice(["、", "。", "ことが大切です。"]) \
            + ("" if rng.random() < 0.5 else clause(rng) + "。")
    if r < 0.96:
        return np_simple(rng) + "と" + np_simple(rng) + "の間に、" + rng.choice(ADVERBS) + iadj(rng, "attr") + noun(rng) + "が" \
            + conj(rng.choice(V.VERBS), rng) + "。"
    return clause(rng) + "、" + clause(rng) + rng.choice(["、", "。"]) + (pred(rng) if rng.random() < 0.3 else "")


def main():
    count = int(sys.argv[1]) if len(sys.argv) > 1 else 3000
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    rng = random.Random(seed)
    seen = set()
    while len(seen) < count:
        seen.add(sentence(rng))
    for line in sorted(seen):
        print(line)


if __name__ == "__main__":
    main()
