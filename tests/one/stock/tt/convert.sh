#!/bin/bash
# Makes the trees in this folder again: dumps every file of the feature corpus with the stock compiler and converts it.
#
#     convert.sh <ast_to_tt> <tests/features> <out> [feature ...]
#
# Writes <out>/<feature>/<case>/<File>.tt and <out>/refused.tsv: body, reason, file. The dumps are kept in <out>.dumps and
# are used again; delete that folder after a change of the compiler. SWIFT_VERSION is the language mode, 6 if not set.
# The folder tricky holds small sources that once came out wrong: it is a corpus of its own, with its trees beside it.
# A file that the stock compiler cannot dump is named on stderr, and its case is left out.
set -uo pipefail
[ $# -ge 3 ] || { sed -n 2,4p "$0" >&2; exit 2; }
full() { echo "$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"; }
BIN=$(full "$1") CORPUS=$(full "$2") OUT=$(full "$3"); shift 3
DEV=$(xcode-select -p)
SDK=$(xcrun --sdk iphonesimulator --show-sdk-path) FE=$(xcrun -f swift-frontend)
PLUGINS=$DEV/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/host/plugins
SERVED=$DEV/Platforms/iPhoneOS.platform/Developer/usr
export BIN CORPUS OUT SDK FE PLUGINS SERVED MODE=${SWIFT_VERSION:-6}
rm -rf "$OUT"; mkdir -p "$OUT" "$OUT.dumps"

# What the libraries say about protocols: see --protocols in ast_to_tt.c.
if [ ! -s "$OUT.dumps/library.symbols" ]; then
    cat "$SDK"/usr/lib/swift/*.tbd "$SDK"/System/Library/Frameworks/{Foundation,SwiftUI,SwiftUICore,Combine,Observation}.framework/*.tbd \
        2> /dev/null | tr -d "'\"" | tr ', ' '\n\n' | grep -E '^_\$s.*T[lb]$' | sort -u > "$OUT.dumps/library.symbols"
fi

dump() {            # case, file, form, target
    local others=() f fresh=1
    for f in *.swift; do
        [ "$4" -nt "$f" ] || fresh=0
        [ "$f" = "$2" ] || others+=("$f")
    done
    [ -s "$4" ] && [ $fresh = 1 ] && return
    "$FE" -dump-ast -dump-ast-format "$3" -target arm64-apple-ios26.0-simulator -sdk "$SDK" -module-name M \
        -swift-version "$MODE" -enable-testing -enable-objc-interop -plugin-path "$PLUGINS" \
        -external-plugin-path "$SERVED/lib/swift/host/plugins#$SERVED/bin/swift-plugin-server" \
        -primary-file "$2" ${others[@]+"${others[@]}"} -o "$4.part" 2> /dev/null && mv "$4.part" "$4" || { rm -f "$4.part"; echo "no dump: $1/$2" >&2; return 1; }
}
convert() {
    local c=$1 d=$OUT.dumps/$1 args=() f n
    mkdir -p "$d"; cd "$CORPUS/$c" || return
    for f in *.swift; do
        n=${f%.swift}
        dump "$c" "$f" json "$d/$n.json" && dump "$c" "$f" default "$d/$n.txt" || return
        args+=("$f" "$d/$n.json" "$d/$n.txt")
    done
    mkdir -p "$OUT/$c"
    "$BIN" --module M --swift-version "$MODE" --protocols "$OUT.dumps/library.symbols" --out "$OUT/$c" --stats "$d/stats" "${args[@]}" ||
        { echo "not converted: $c" >&2; rm -rf "${OUT:?}/$c" "$d/stats"; }
}
export -f dump convert
cd "$CORPUS" || exit 1
[ $# -gt 0 ] || set -- *
find "$OUT.dumps/" -name stats -delete
for f in "$@"; do find "$f" -name main.swift; done | sed 's,/main.swift$,,' | sort | xargs -P 10 -I{} bash -c 'convert {}'
cd "$OUT.dumps" && awk -F'\t' '$1 == "ok" { ok++ }
    $1 == "refused" { no++; sub("/stats$", "", FILENAME); print $3 "\t" $2 "\t" FILENAME > out }
    END { printf "%d bodies converted, %d refused\n", ok, no }' out="$OUT/refused.tsv" $(find . -name stats | sed 's,^\./,,' | sort)
