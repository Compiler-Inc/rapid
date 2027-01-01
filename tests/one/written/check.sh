#!/usr/bin/env bash
# check.sh <compiler> <SDK table> <SDK image> [mode 6 or 5]: each item of wrong.swift, which begins with
# `// ---- name line:column`, has to be refused as a mistake of the program, by a stage or by the checker, at the place
# where the stock compiler 6.4.4 has its first error. The items of right.swift are programs that it takes: none may be called wrong.
# With "stock" as the compiler the places are compared with those of the stock compiler.
set -uo pipefail
[ $# -ge 3 ] || [ "${1:-}" = stock ] || { sed -n 2,5p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd) || exit 1
export compiler=$1 table=${2:-} image=${3:-} mode=${4:-6}
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; cd "$work" || exit 1
awk '/^\/\/ ---- /{if (f) close(f); f=$3 ".swift"; print $3, $4 > "places"; next} {print > f}' "$here/wrong.swift" "$here/right.swift"
one() {
    if [ "$compiler" = stock ]; then
        xcrun swiftc -emit-sil -o /dev/null -parse-as-library -swift-version "$mode" "$1.swift" > "$1.log" 2>&1
    else
        printf '%s\t%s\n' "$PWD/$1.swift" "$PWD/$1.o" > "$1.tsv"
        perl -e 'alarm 60; exec @ARGV' "$compiler" --batch "$1.tsv" --target macos --minos 26.0 --sdk 27.3 --module-name M \
            -swift-version "$mode" -parse-as-library --sdk-table "$table" --sdk-image "$image" --one=only --one-open=all \
            --one-report="$PWD/$1.report" > "$1.log" 2>&1 < /dev/null
        [ $? -lt 128 ] || echo "died" > "$1.died"
    fi
}
export -f one
cut -d' ' -f1 places | xargs -P 4 -n 1 bash -c 'one "$0"'
bad=0 all=0
while read -r name place; do
    all=$((all + 1))
    if [ "$compiler" = stock ]; then got=$(sed -n 's/^[^:]*:\([0-9]*:[0-9]*\): error:.*/\1/p' "$name.log" | head -1)
    else got=$(awk -F'\t' '$3 == "source" || $8 ~ /the checker reports an error/ { print $5 ":" $6; exit }' "$name.report" 2> /dev/null); fi
    [ -f "$name.died" ] && got=died
    [ "$got" = "$place" ] && continue
    bad=$((bad + 1)); echo "$name: expected ${place:-no error}, got ${got:-none}"
done < places
echo "written: $((all - bad)) of $all"
[ $bad = 0 ]
