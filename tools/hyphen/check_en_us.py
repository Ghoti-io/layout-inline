#!/usr/bin/env python3
"""Hold the pattern hyphenator to TeX itself, over a sample of a system word list.

TeX is the reference: the same patterns and exceptions are loaded into `tex -ini` (not plain, which loads US patterns of its own), each word goes through
a \\showhyphens, and the places it shows a hyphen are compared with the library's. The population is every Nth
lowercase ASCII word of /usr/share/dict/words (or $GHOTI_HYPHEN_WORDS) of four to twenty-four letters, which is a
sample of real words and not of the hard cases the patterns were written for; the exceptions file's own words are added,
because TeX answers those by a different path (a list, not the patterns). The check fails if it cannot run (no TeX, no
data), and prints every disagreement.

Usage: check_en_us.py PATH_TO_layout-inline-hyphenate [--every N]

Copyright 2026 by Corey Pennycuff
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DATA = os.path.join(ROOT, "third_party", "hyphen")


def sample(every):
    path = os.environ.get("GHOTI_HYPHEN_WORDS", "/usr/share/dict/words")
    words = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            w = line.strip()
            if re.fullmatch(r"[a-z]{4,24}", w):
                words.append(w)
    words = words[::every]
    with open(os.path.join(DATA, "hyph-en-us.hyp.txt"), encoding="utf-8") as f:
        words += [l.strip().replace("-", "") for l in f if l.strip()]
    return sorted(set(words))


def tex_reference(words):
    pat = open(os.path.join(DATA, "hyph-en-us.pat.txt"), encoding="utf-8").read()
    hyp = open(os.path.join(DATA, "hyph-en-us.hyp.txt"), encoding="utf-8").read()
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "ref.tex")
        with open(src, "w") as f:
            # Not plain TeX: loading it in INITEX loads the US patterns too. Just a font, the letters' lowercase codes and
            # plain's \showhyphens, which shows every hyphen the patterns give (no hyphenmin) in an underfull box.
            f.write("\\catcode`\\{=1 \\catcode`\\}=2 \\catcode`\\#=6\n")
            f.write("".join("\\lccode`%s=`%s " % (c, c) for c in "abcdefghijklmnopqrstuvwxyz") + "\n")
            f.write("\\patterns{%s}\n\\hyphenation{%s}\n" % (pat, hyp))
            f.write("\\font\\f=cmr10 \\hyphenchar\\f=`\\- \\lefthyphenmin=1 \\righthyphenmin=1\n")
            f.write("\\def\\showhyphens#1{\\setbox0\\vbox{\\parfillskip=0pt \\hsize=16383pt \\f \\pretolerance=-1 \\tolerance=-1 "
                    "\\hbadness=0 \\showboxdepth=0 \\ #1}}\n")
            for w in words:
                f.write("\\showhyphens{%s}\n" % w)
            f.write("\\end\n")
        env = dict(os.environ, max_print_line="10000")
        subprocess.run(["tex", "-ini", "-interaction=nonstopmode", "-halt-on-error", "ref.tex"],
                       cwd=tmp, env=env, stdout=subprocess.DEVNULL, check=False)
        log = open(os.path.join(tmp, "ref.log"), encoding="utf-8", errors="replace").read()
    # Each \showhyphens leaves "[] \f word" with its hyphens, in the order they were asked.
    shown = re.findall(r"^\[\] \\f (\S+)$", log, re.M)
    return shown


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    binary = sys.argv[1]
    every = 40
    if "--every" in sys.argv:
        every = int(sys.argv[sys.argv.index("--every") + 1])
    for need in ("hyph-en-us.pat.txt", "hyph-en-us.hyp.txt"):
        if not os.path.exists(os.path.join(DATA, need)):
            print("missing %s: run tools/hyphen/fetch.sh" % need, file=sys.stderr)
            return 1
    words = sample(every)
    ref = tex_reference(words)
    if len(ref) != len(words):
        print("TeX showed %d of %d words" % (len(ref), len(words)), file=sys.stderr)
        return 1
    mine = subprocess.run([binary, os.path.join(DATA, "hyph-en-us.pat.txt"), os.path.join(DATA, "hyph-en-us.hyp.txt")],
                          input="\n".join(words) + "\n", capture_output=True, text=True, check=True).stdout.split("\n")[:-1]
    bad = [(w, r, m) for w, r, m in zip(words, ref, mine) if r != m]
    print("hyphen: %d words, %d breaks in TeX, %d disagreements" % (len(words), sum(r.count("-") for r in ref), len(bad)))
    for w, r, m in bad[:40]:
        print("  %-24s tex %-30s lib %s" % (w, r, m))
    # The reference must have had something to disagree about.
    if not sum(r.count("-") for r in ref):
        print("TeX hyphenated nothing: the reference is not working", file=sys.stderr)
        return 1
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
