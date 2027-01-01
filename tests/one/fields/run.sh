#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [folder]: each function of uses.swift in a file of its own, compiled by the
# compiler under test, linked with stock's types.swift and main.swift, must do what stock's functions do.
# SUITE: the folder with these three files, if it is not this one. A folder with a file `system` is for that version of the
# system; what older systems lack must then be the same weak imports as stock's.
set -uo pipefail
here=$(cd "${SUITE:-$(dirname "$0")}" && pwd) || exit 1
[ $# -ge 3 ] || { sed -n 2,5p "$0"; exit 2; }
compiler=$1 table=$2 image=$3
if [ $# -ge 4 ]; then work=$4; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
cd "$work" || exit 1
system=$(cat "$here/system" 2>/dev/null || echo 26.0)
target="-target arm64-apple-macos$system"
stock="$here/types.swift $here/uses.swift $here/main.swift"
if [ -n "$(find $stock -newer expected.txt 2>&1)" ]; then
    rm -f ./*.swift ./*.o
    cp "$here/types.swift" "$here/main.swift" .
    awk '/^(func|extension)/{n++; split($2, h, /[<(]/); f="use_" n "_" h[1] ".swift"; print "import Foundation\n" $0 > f; close(f)}' "$here/uses.swift"
    xcrun swiftc -swift-version 6 $target -module-name M -c ./*.swift > stock.log 2>&1 || { grep error: stock.log; exit 1; }
    xcrun swiftc $target ./*.o -o stock && ./stock > expected.txt < /dev/null || { rm -f expected.txt; exit 1; }
fi
rm -rf mine report; mkdir mine
for f in *.swift; do printf '%s\t%s\n' "$PWD/$f" "$PWD/mine/${f%.swift}.o"; done > batch.tsv
"$compiler" --batch batch.tsv --target macos --minos "$system" --sdk 27.3 -sdk "$(xcrun --sdk macosx --show-sdk-path)" --module-name M -swift-version 6 --sdk-table "$table" \
    --sdk-image "$image" --one=only --one-open=all --one-report="$PWD/report" > compile.log 2>&1 < /dev/null
rm -f mine/types.o mine/main.o
written=0 all=0 objects=()
for f in *.swift; do
    o=${f%.swift}.o
    case $f in use_*) all=$((all + 1)); [ -s "mine/$o" ] && { written=$((written + 1)); o=mine/$o; } ;; esac
    objects+=("$o")
done
echo "written $written of $all"
missing() { nm -m "$1" | awk '/undefined\) weak external/ && !/FORCE_LOAD/ {print $NF}' | sort -u; }
for f in use_*.swift; do
    o=${f%.swift}.o
    [ -s "mine/$o" ] && [ -f "$here/system" ] || continue
    diff <(missing "$o") <(missing "mine/$o") > weak.diff || { echo "OTHER WEAK IMPORTS $f"; head -6 weak.diff; }
done
xcrun swiftc $target "${objects[@]}" -o mixed > link.log 2>&1 || { head -12 link.log; exit 1; }
perl -e 'alarm 10; exec @ARGV' ./mixed > got.txt 2> errors.txt < /dev/null
echo "exit $?"
if cmp -s expected.txt got.txt; then echo "SAME: $(wc -l < got.txt | tr -d ' ') lines"; else diff expected.txt got.txt | head -20; exit 1; fi
awk -F'\t' 'FNR == NR {n = split($1, p, "/"); name[FNR - 1] = p[n]; next} name[$1] ~ /^use/ && $2 != "module" && $2 != "file" {print name[$1] " " $2 " " $3 ": " substr($8, 1, 150)}' batch.tsv report | sort | uniq -c | sort -rn | head -40
