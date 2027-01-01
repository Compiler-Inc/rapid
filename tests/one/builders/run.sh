#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [mode 6 or 5] [folder]: each item of uses.swift in a file of its own, compiled
# by the compiler under test, linked with stock's types.swift and main.swift, must print what stock's items do.
# With "stock" as the compiler it only makes and prints what stock gives; the table and the image are not read then.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd) || exit 1
[ $# -ge 3 ] || [ "${1:-}" = stock ] || { sed -n 2,4p "$0"; exit 2; }
compiler=$1 table=${2:-} image=${3:-} mode=${4:-6}
case $mode in 5|6) ;; *) echo "the mode is 6 or 5, not $mode"; exit 2 ;; esac
if [ $# -ge 5 ]; then work=$5/mode$mode; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
cd "$work" || exit 1
target="-target arm64-apple-macos26.0"
stock="$here/types.swift $here/uses.swift $here/main.swift"
if [ -n "$(find $stock -newer expected.txt 2>&1)" ]; then
    rm -f ./*.swift ./*.o expected.txt
    cp "$here/types.swift" "$here/main.swift" .
    awk '/^\/\/ ---- /{if (f) close(f); n++; f="use_" n "_" $3 ".swift"; print "import Foundation" > f; next} f{print > f}' "$here/uses.swift"
    xcrun swiftc -swift-version "$mode" $target -module-name M -c ./*.swift > stock.log 2>&1 || { grep error: stock.log; exit 1; }
    xcrun swiftc $target ./*.o -o stock || exit 1
    perl -e 'alarm 20; exec @ARGV' ./stock > made.txt < /dev/null || { echo "stock's program failed"; exit 1; }
    mv made.txt expected.txt
fi
[ "$compiler" = stock ] && { cat expected.txt; exit 0; }
rm -rf mine report; mkdir mine
for f in *.swift; do printf '%s\t%s\n' "$PWD/$f" "$PWD/mine/${f%.swift}.o"; done > batch.tsv
"$compiler" --batch batch.tsv --target macos --minos 26.0 --sdk 27.3 --module-name M -swift-version "$mode" --sdk-table "$table" \
    --sdk-image "$image" --one=only --one-open=all --one-report="$PWD/report" > compile.log 2>&1 < /dev/null
written=0 all=0 objects=()
for f in *.swift; do
    o=${f%.swift}.o
    case $f in use_*) all=$((all + 1)); [ -s "mine/$o" ] && { written=$((written + 1)); o=mine/$o; } ;; esac
    objects+=("$o")
done
echo "written $written of $all"
xcrun swiftc $target "${objects[@]}" -o mixed > link.log 2>&1 || { head -12 link.log; exit 1; }
perl -e 'alarm 20; exec @ARGV' ./mixed > got.txt 2> errors.txt < /dev/null
echo "exit $?"
if cmp -s expected.txt got.txt; then echo "SAME: $(wc -l < got.txt | tr -d ' ') lines"; else diff expected.txt got.txt | head -20; exit 1; fi
# Once more with the types and the main file of the module from the compiler too, as far as it wrote them.
own=()
for o in types.o main.o; do [ -s "mine/$o" ] && own+=("$o"); done
if [ ${#own[@]} -gt 0 ]; then
    for i in "${!objects[@]}"; do [ -s "mine/${objects[$i]}" ] && objects[$i]=mine/${objects[$i]}; done
    xcrun swiftc $target "${objects[@]}" -o whole > link.log 2>&1 || { head -12 link.log; exit 1; }
    perl -e 'alarm 20; exec @ARGV' ./whole > whole.txt 2> errors.txt < /dev/null
    if cmp -s expected.txt whole.txt; then echo "SAME with our ${own[*]}"; else diff expected.txt whole.txt | head -20; exit 1; fi
fi
awk -F'\t' 'FNR == NR {n = split($1, p, "/"); name[FNR - 1] = p[n]; next} name[$1] ~ /^use/ && $2 != "module" && $2 != "file" {print name[$1] "\t" $2 " " $3 ": " substr($8, 1, 150)}' batch.tsv report | sort -u > why.txt
cut -f2 why.txt | sort | uniq -c | sort -rn | head -40
