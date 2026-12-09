#!/bin/sh
#
# Fetch the Editors' Drafts this library follows (CSS Text 4, CSS Ruby 1, CSS Overflow 4 and CSS Text
# Decoration 4)
# and verify it by its SHA-256. It is the Bikeshed source (Overview.bs) of
# w3c/csswg-drafts at one commit: an Editors' Draft page changes, a commit does
# not. Nothing is built from it; the tests and design.md quote it, so that a
# reader can check a rule against the text this library cites.
#
# The source is a W3C document under the W3C Software and Document License;
# it is fetched, never copied into this repository.
#
# Usage:  tools/css-text/fetch.sh [DIR]     (default third_party/css-text)
#
# Raising the pin is a deliberate edit of COMMIT and the hash below, in one
# commit that says what the new text changed for this library.
#
# Copyright 2026 by Corey Pennycuff

set -eu
dir=${1:-third_party/css-text}
mkdir -p "$dir"
COMMIT=0dd8e5bd9128c2779631822ed8645c07ad9b2ee4
base=https://raw.githubusercontent.com/w3c/csswg-drafts/$COMMIT

fetch() {
  module=$1
  want=$2
  out="$dir/$module.bs"
  if [ ! -f "$out" ]; then
    curl -sSfL -o "$out.part" "$base/$module/Overview.bs"
    mv "$out.part" "$out"
  fi
  got=$(sha256sum "$out" | awk '{print $1}')
  if [ "$got" != "$want" ]; then
    rm -f "$out"
    printf 'css-text: %s has SHA-256 %s, pinned %s; removed\n' "$module" "$got" "$want" >&2
    exit 1
  fi
  printf 'css-text: %s ok\n' "$module"
}

fetch css-text-4 9be828d156e80cabd0e1a8be8efee1282b531581480f6168e364c8022ab9b715
fetch css-ruby-1 fdafe93b5fb3758f0bbbef8eadeb6e0ce2b43b05dc733b41b81ff1bd8bf215b6
fetch css-overflow-4 a0d0dbb6c9e9697cef9adf91c5deb68e6481f2f46e1109c0df5cf13c66bae857
fetch css-text-decor-4 db3f0c5f70d39229833dbee04c3d09a4df422c321350a87311dbc5bdf0761a8f
