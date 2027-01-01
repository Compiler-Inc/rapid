    [ -s "$d/item.o" ] || [ ! -f "$d/report" ] || awk#!/usr/bin/env bash
# items.sh <folder> <compiler> <SDK table> <SDK image> [mode 6 or 5] [work folder]: each item of <folder>/uses.swift, which
# begins with `// ---- name`, is compiled by the compiler under test together with types.swift only, so that a refused item
# holds back no other. Linked with stock's main.swift, and with stock's object for a refused item, the program must print
# what stock's prints. With "stock" as the compiler it only prints what stock gives.
set -uo pipefail
[ $# -ge 4 ] || [ "${2:-}" = stock ] || { sed -n 2,5p "$0"; exit 2; }
here=$(cd "$1" && pwd) || exit 1
compiler=$2 table=${3:-} image=${4:-} mode=${5:-6}
case $mode in 5|6) ;; *) echo "the mode is 6 or 5, not $mode"; exit 2 ;; esac
if [ $# -ge 6 ]; then work=$6/mode$mode; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
cd "$work" || exit 1
target="-target arm64-apple-macos26.0"
sources="$here/types.swift $here/uses.swift $here/main.swift"
if [ -n "$(find $sources -newer expected.txt 2>&1)" ]; then
    rm -f ./*.swift ./*.o expected.txt
    cp "$here/types.swift" "$here/main.swift" .
    awk '/^\/\/ ---- /{if (f) close(f); f="use_" $3 ".swift"; print "import Foundation" > f; next} f{print > f}' "$here/uses.swift"
    xcrun swiftc -swift-version "$mode" $target -module-name M -c ./*.swift > stock.log 2>&1 || { grep error: stock.log; exit 1; }
    xcrun swiftc $target ./*.o -o stock || exit 1
    perl -e 'alarm 20; exec @ARGV' ./stock > made.txt < /dev/null || { echo "stock's program failed"; exit 1; }
    mv made.txt expected.txt
fi
[ "$compiler" = stock ] && { cat expected.txt; exit 0; }
rm -rf mine; mkdir mine
export compiler table image mode
one() {
    d=mine/$1; mkdir "$d"
    printf '%s\t%s\n' "$PWD/types.swift" "$PWD/$d/types.o" "$PWD/$1.swift" "$PWD/$d/item.o" > "$d/batch.tsv"
    perl -e 'alarm 60; exec @ARGV' "$compiler" --batch "$d/batch.tsv" --target macos --minos 26.0 --sdk 27.3 --module-name M \
        -swift-version "$mode" --sdk-table "$table" --sdk-image "$image" --one=only --one-open=all --one-report="$PWD/$d/report" \
        > "$d/log" 2>&1 < /dev/null
}
export -f one
printf '%s\n' use_*.swift | sed 's/\.swift$//' | xargs -P 4 -I{} bash -c 'one {}'
written=0 all=0 objects=(types.o main.o)
for f in use_*.swift; do
    n=${f%.swift}; all=$((all + 1))
    if [ -s "mine/$n/item.o" ]; then written=$((written + 1)); objects+=("mine/$n/item.o"); else objects+=("$n.o"); fi
done
echo "written $written of $all"
xcrun swiftc $target "${objects[@]}" -o mixed > link.log 2>&1 || { head -12 link.log; exit 1; }
perl -e 'alarm 20; exec @ARGV' ./mixed > got.txt 2> errors.txt < /dev/null
echo "exit $?"
if cmp -s expected.txt got.txt; then echo "SAME: $(wc -l < got.txt | tr -d ' ') lines"; same=0; else diff expected.txt got.txt | head -20; same=1; fi
alone() { # with only this item from the compiler under test
    n=${1#mine/}; others=(); for o in use_*.o; do [ "$o" = "$n.o" ] || others+=("$o"); done
    xcrun swiftc $target types.o main.o "${others[@]}" "$1/item.o" -o "$1/alone" > "$1/link.log" 2>&1
    perl -e 'alarm 20; exec @ARGV' "$1/alone" > "$1/got.txt" 2> "$1/errors.txt" < /dev/null
    code=$?; cmp -s expected.txt "$1/got.txt" || echo "WRONG: ${n#use_} (exit $code)"
}
export target; export -f alone
[ $same = 0 ] || for d in mine/use_*; do [ -s "$d/item.o" ] && echo "$d"; done | xargs -P 4 -I{} bash -c 'alone {}' 2> /dev/null
for d in mine/use_*; do
    [ -s "$d/item.o" ] || awk -F'\t' -v n="${d#mine/use_}" '$2 != "module" && $2 != "file" {
        print n "\t" ($1 ? "" : "types.swift: ") $2 " " $3 ": " substr($8, 1, 150)}' "$d/report" | sort -u
done > why.txt
cut -f2 why.txt | sort | uniq -c | sort -rn | head -40
exit $same
