#!/usr/bin/env bash
# run.sh <compiler> <SDK image> [case]...: the data races that the compiler finds in each <case>.swift, by line, column and
# the stock compiler's id, have to be those of <case>.expected, no fewer and no more.
# With "stock -" for the first two: writes the .expected files anew, from the stock compiler.
# Where we still differ from the stock compiler stands in <case>.open, line by line; whatever else differs is a failure, and
# so is a line there that is cured.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd) || exit 1
[ $# -ge 2 ] || [ "${1:-}" = stock ] || { sed -n 2,4p "$0"; exit 2; }
compiler=$1 image=${2:-} bad=0
shift; [ $# -gt 0 ] && shift
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
[ $# -gt 0 ] || set -- $(cd "$here" && ls *.swift | sed 's/\.swift$//')
for name in "$@"; do
    source=$here/$name.swift want=$here/$name.expected
    if [ "$compiler" = stock ]; then
        perl -e 'alarm 60; exec @ARGV' "$(xcrun -f swift-frontend)" -emit-sil -primary-file "$source" -parse-as-library -module-name M \
            -target arm64-apple-macosx15.0 -sdk "$(xcrun --show-sdk-path)" -swift-version 6 -diagnostic-style llvm \
            -debug-diagnostic-names -o /dev/null 2>&1 | grep -E '^[^ ]*:[0-9]+:[0-9]+: error: ' |
            sed -E 's/^[^:]*:([0-9]+:[0-9]+): error: .*\[([A-Za-z_0-9]+)\]( \[#.*)?$/\1 \2/' | sort -u | sort -t: -k1,1n -k2,2n -s > "$want"
        continue
    fi
    printf '%s\t%s\n' "$source" "$work/$name.o" > "$work/batch"
    rm -f "$work/report"
    perl -e 'alarm 60; exec @ARGV' "$compiler" --batch "$work/batch" --target macos --minos 15.0 --sdk 27.0 --module-name M \
        --sdk-image "$image" -swift-version 6 -parse-as-library --one=only --one-open=all --one-report="$work/report" > "$work/log" 2>&1
    grep -q $'\tfile\t' "$work/report" 2>/dev/null || { echo "$name: no report"; head -3 "$work/log"; bad=1; continue; }
    awk -F'\t' '$3 == "source" {id = $8; sub(/.*\[/, "", id); sub(/\].*/, "", id); print $5 ":" $6 " " id}' "$work/report" |
        sort -u | sort -t: -k1,1n -k2,2n -s > "$work/got"
    # What is refused for another reason was not judged, and nobody may take it for right.
    awk -F'\t' '$1 != "-" && $2 != "file" && $3 != "source" {print $5 ":" $6 " " $2 " " $3 " " $4 ": " $8}' "$work/report" | sort -u > "$work/other"
    if cmp -s "$want" "$work/got" && [ ! -s "$work/other" ]; then echo "$name: $(wc -l < "$want" | tr -d ' ') races, all as expected"; continue; fi
    { diff "$want" "$work/got" | grep "^[<>]"; sed "s/^/not judged: /" "$work/other"; } > "$work/open"
    if cmp -s "$here/$name.open" "$work/open"; then echo "$name: $(wc -l < "$want" | tr -d " ") races, open as noted: $(wc -l < "$work/open" | tr -d " ")"; continue; fi
    bad=1
    echo "$name: expected $(wc -l < "$want" | tr -d ' '), missing $(comm -23 <(sort "$want") <(sort "$work/got") | wc -l | tr -d ' '), too many $(comm -13 <(sort "$want") <(sort "$work/got") | wc -l | tr -d ' '), not judged $(wc -l < "$work/other" | tr -d ' ')"
    diff <(cat "$here/$name.open" 2>/dev/null) "$work/open" | grep "^[<>]" | sed "s/^</cured or changed:/; s/^>/new:/" | head -40
    [ -n "${OPEN:-}" ] && cp "$work/open" "$OPEN/$name.open"
done
exit $bad
