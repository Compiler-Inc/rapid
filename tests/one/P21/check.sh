#!/bin/sh
# usage: check.sh <one_test> [--write] : lowers every example and compares it with the .ir beside it; refuse_*.tt has to be
# refused with the reason in its .err. --write makes these files anew: compare them with probes/ before keeping them.
T=$1; W=$2; bad=0 count=0
cd "$(dirname "$0")" || exit 1
O=$(mktemp -d) || exit 1
trap 'rm -rf "$O"' EXIT
for f in *.tt; do
    n=${f%.tt} count=$((count + 1))
    library=$(sed -n "1s|^// library: ||p" "$f")
    "$T" tt-to-ir --prelude "${library:-prelude.swift}" "$f" > "$O/out" 2> "$O/all"
    status=$?
    case $n in
    refuse_*) want=1 kind=err; sed -n '1s/^[^ ]* //; 1s/ in \$s.*//; 1s/ \[.*//; 1p' "$O/all" > "$O/out" ;;
    *) want=0 kind=ir ;;
    esac
    [ -z "$W" ] || cp "$O/out" "$n.$kind"
    if [ $status != $want ]; then echo "$n: ended with $status"; head -2 "$O/all"; bad=$((bad + 1)); continue; fi
    cmp -s "$O/out" "$n.$kind" || { echo "$n: another result"; diff "$n.$kind" "$O/out" | head -5; bad=$((bad + 1)); }
done
echo "P21: $count examples, $bad wrong"
[ $bad = 0 ]
