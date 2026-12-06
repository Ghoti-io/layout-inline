#!/bin/sh
#
# Fetch the TeX hyphenation patterns the pattern hyphenator's gate is held to.
#
# The data is the TeX hyphenation project's (hyph-utf8), somebody else's work under its own licence: it is read
# here and never committed or shipped. `make test` never needs the network; `make check-hyphen` fetches it and
# fails, saying how, when it cannot. The files are pinned to one commit of
# https://github.com/hyphenation/tex-hyphen and checked against the SHA-256 in tools/hyphen/MANIFEST, so a changed
# file fails here rather than moving a score.
#
# Usage:  tools/hyphen/fetch.sh
#
# Copyright 2026 by Corey Pennycuff

set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
dest="$root/third_party/hyphen"
commit=5684c0f51c0b81133db2efbe60a408b4155a3ff5
base="https://raw.githubusercontent.com/hyphenation/tex-hyphen/$commit/hyph-utf8/tex/generic/hyph-utf8/patterns/txt"
mkdir -p "$dest"

grep -v '^#' "$root/tools/hyphen/MANIFEST" | while IFS="	" read -r file sha licence; do
  out="$dest/$file"
  if [ -s "$out" ] && [ "$(sha256sum "$out" | cut -d' ' -f1)" = "$sha" ]; then
    printf 'have    %s\n' "$file"
    continue
  fi
  printf 'fetch   %s (%s)\n' "$file" "$licence"
  curl --fail --silent --show-error --location --output "$out.partial" "$base/$file"
  got=$(sha256sum "$out.partial" | cut -d' ' -f1)
  if [ "$got" != "$sha" ]; then
    rm -f "$out.partial"
    echo "$file: sha256 $got, expected $sha" >&2
    exit 1
  fi
  mv "$out.partial" "$out"
done
