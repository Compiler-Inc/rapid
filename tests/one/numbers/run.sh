#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <macOS SDK image>: numbers that do not fit and arithmetic that can only trap. Each line of
# part*.swift is one question; "// no: ..." at its end is what stock 6.4.4 says to it (-emit-sil, the same in modes 5 and
# 6), a line without it is accepted. The compiler has to refuse the same lines. "// open" marks what it answers in another
# way for now: arithmetic that traps when the program runs (.min and .max, prefix operators, values known in a loop), and
# numbers that do not fit in code that is never reached.
set -uo pipefail
[ $# = 3 ] || { sed -n 2,7p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd) work=$(mktemp -d) bad=0
trap 'rm -rf "$work"' EXIT
for f in "$here"/part*.swift; do
    n=$(basename "$f" .swift)
    perl -e 'alarm 60; exec @ARGV' "$1" -c "$f" -o "$work/o" --target macos --minos 15.0 --sdk 27.3 --module-name q -swift-version 6 \
        --sdk-table "$2" --sdk-image "$3" --one=only --one-open=all --one-report="$work/$n" > "$work/log" 2>&1
    [ -s "$work/$n" ] || { echo "$n: no report"; head -3 "$work/log"; bad=1; continue; }
    awk -F'\t' -v n="$n" '
        NR == FNR { if ($2 == "tree" || $2 == "lower") { if ($3 == "source" || $8 ~ /checker reports an error/) no[$5] = $8; else if (!($5 in open)) open[$5] = $8 }; next }
        { asked++; stock = index($0, "// no: ") > 0 || index($0, "// open, yes") > 0; ours = FNR in no; open_now += index($0, "// open") > 0
          if (!ours && FNR in open) { stopped++; print n ":" FNR ": not known: " open[FNR] "    " $0 }
          else if (stock != ours) { wrong++; print n ":" FNR ": " (stock ? "accepted    " : "refused: " no[FNR] "    ") $0 } }
        END { print n ": " asked " lines, " wrong + 0 " unlike stock, " stopped + 0 " not known, " open_now + 0 " open"; exit wrong > 0 }' "$work/$n" "$f" || bad=1
done
exit $bad
