#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [mode 6 or 5] [folder]: calls whose type arguments may come from the place
# around them. Each line of forms.txt is a function in a file of its own that prints the type arguments it got. The files
# that the compiler under test writes, linked with stock's for the others, must print what stock's print.
# With "stock" as the compiler it only prints what stock gives.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd) || exit 1
[ $# -ge 3 ] || [ "${1:-}" = stock ] || { sed -n 2,5p "$0"; exit 2; }
compiler=$1 table=${2:-} image=${3:-} mode=${4:-6}
case $mode in 5|6) ;; *) echo "the mode is 6 or 5, not $mode"; exit 2 ;; esac
if [ $# -ge 5 ]; then work=$5/mode$mode; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
cd "$work" || exit 1
target="-target arm64-apple-macos26.0"
rm -rf ./*.swift ./*.o mine report; mkdir mine
cp "$here/types.swift" .
params="_ e: Int8, _ o: Int8?, _ xs: [Int8], _ de: Derived, _ pf: Pair<Int8>, _ q: Holder?, _ n: Holder?"
awk -v params="$params" '{
    f = sprintf("form_%03d", NR); g = f ".swift"
    print "func " f "(" params ") {\n    " $0 "\n}" > g; close(g)
    quoted = $0; gsub(/\\/, "\\\\", quoted); gsub(/"/, "\\\"", quoted)
    calls = calls "    print(\"" NR ": " quoted "\")\n    " f "(e, o, xs, de, pf, q, n)\n"
} END {
    print "func all(" params ") {\n" calls "}\nall(5, 6, [7, 8], Derived(), Pair(9), Holder(), nil)" > "main.swift"
}' "$here/forms.txt"
xcrun swiftc -swift-version "$mode" $target -module-name M -c ./*.swift > stock.log 2>&1 || { grep error: stock.log; exit 1; }
xcrun swiftc $target ./*.o -o stock || exit 1
perl -e 'alarm 20; exec @ARGV' ./stock > expected.txt < /dev/null || { echo "stock's program failed"; exit 1; }
[ "$compiler" = stock ] && { cat expected.txt; exit 0; }
for f in *.swift; do printf '%s\t%s\n' "$PWD/$f" "$PWD/mine/${f%.swift}.o"; done > batch.tsv
"$compiler" --batch batch.tsv --target macos --minos 26.0 --sdk 27.3 --module-name M -swift-version "$mode" --sdk-table "$table" \
    --sdk-image "$image" --one=only --one-open=all --one-report="$PWD/report" > compile.log 2>&1 < /dev/null
written=0 all=0 objects=(main.o types.o)
for f in form_*.swift; do
    o=${f%.swift}.o all=$((all + 1))
    [ -s "mine/$o" ] && { written=$((written + 1)); o=mine/$o; }
    objects+=("$o")
done
echo "written $written of $all"
xcrun swiftc $target "${objects[@]}" -o mixed > link.log 2>&1 || { head -12 link.log; exit 1; }
perl -e 'alarm 20; exec @ARGV' ./mixed > got.txt 2> errors.txt < /dev/null
echo "exit $?"
if cmp -s expected.txt got.txt; then echo "SAME: $(wc -l < got.txt | tr -d ' ') lines"; else diff expected.txt got.txt | head -40; exit 1; fi
awk -F'\t' 'FNR == NR {n = split($1, p, "/"); name[FNR - 1] = p[n]; next} name[$1] ~ /^form/ && $2 != "module" && $2 != "file" {
    t = $8; sub(/.*first: /, "", t); print name[$1] "\t" substr(t, 1, 150)}' batch.tsv report | sort -u > why.txt
cut -f2 why.txt | sort | uniq -c | sort -rn | head -40
