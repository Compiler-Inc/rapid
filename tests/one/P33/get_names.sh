#!/bin/bash
# get_names.sh: names.txt and names_library.txt, the names that the stock compiler gives to the types and functions of
# names.swift and names_library.swift, and behind the name of a type that of the context it belongs to.
cd "$(dirname "$0")" || exit 1
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
for n in names names_library; do
    xcrun swiftc -target arm64-apple-macos26.0 -swift-version 6 -parse-as-library -module-name M -emit-ir $n.swift -o "$T/ir" || exit 1
    # what this module defines: descriptors of types, and functions
    { sed -nE 's/^@"([^"]*Mn)" = [^@]*@"([^"]*)".*/\1 \2/p' "$T/ir"
      sed -nE 's/^define .*@"([^"]*F)"\(.*/\1/p' "$T/ir"; } | LC_ALL=C sort -u > $n.txt
done
