#!/bin/bash
# survey.sh <out> <package> <half>     gives each compile that the stock build of a package made to our compiler, in the same order, and goes on
# after a refusal. Writes <out>/survey/<package>: modules.tsv (module, files, written, exit, seconds), reasons.tsv (how many files, reason).
# Called by whole.sh. It finds causes and proves nothing about the programs; mix.sh runs what was written.
set -u
OUT=$1 NAME=$2 HALF=$3; HERE=$(cd "$(dirname "$0")" && pwd); from=$OUT/stock/$NAME; to=$OUT/survey/$NAME
[ "$(cut -d' ' -f1 "$from/state" 2>/dev/null)" = built ] || { mkdir -p "$to"; echo "no stock build" > "$to/state"; exit; }
rm -rf "$to"; mkdir -p "$to/run"; cp "$RAPIDC" "$to/rapidc"; export RAPIDC=$to/rapidc RECORD_TO=$to IMAGE TABLE STOCK=/usr/bin/false
export PACKAGE_ARGS=$to/arguments
"$HERE/build-arguments.sh" "$PACKAGE_ARGS" || { echo "incomplete adapter" > "$to/state"; exit 1; }
i=0
for d in "$from"/cmd/*/; do
  tr '\0' '\n' < "$d/args" | grep -Eqx -- '-c|-emit-object' || continue
  i=$((i + 1)); w=$to/run/$(printf %03d $i); mkdir -p "$w"; a=()
  # Everything that the recorded command writes or reads below the stock build folder goes to a folder of this run, except its sources.
  while IFS= read -r -d '' x; do case $x in
    @*) x=@$d$(basename "$x");;
    "$from"/build/*/output-file-map.json) jq --arg w "$w" 'to_entries | map(select(.key != "") | .value = {object: ($w + "/" + (.value.object | split(".build/")[1:] | join(".build/")))}) | from_entries' "$x" > "$w/map.json"; x=$w/map.json;;
    "$from"/build/*.swiftmodule|"$from"/build/*/Modules|"$from"/build/*/Modules-tool) x=$to/modules/${x#"$from"/build/};;
    "$from"/build/*-Swift.h) x=$w/$(basename "$x");;
  esac; a+=("$x"); done < "$d/args"
  # objects in folders of their own, as the map names them
  jq -r '.[].object // empty' "$w/map.json" | while IFS= read -r o; do mkdir -p "$(dirname "$o")"; done
  ( cd "$(cat "$d/pwd")" && WORK=$w perl -e 'alarm shift; exec @ARGV' "${MODULE_LIMIT:-300}" "$HERE/as-swiftc.sh" "${a[@]}" ) > "$w/log" 2>&1
  [ -f "$w/done" ] || printf '%s\t%s\t0\t%s\t0\n' "$(tr '\0' '\n' < "$d/args" | grep -A1 -x -- -module-name | tail -1)" "$(grep -c . "$d/sources" 2>/dev/null)" "$(tail -1 "$w/log" | cut -c1-80)" > "$w/done"
done
cat "$to"/run/*/done > "$to/modules.tsv"
# The first reason of each file that is one of its own, with numbers and quoted names taken out, so that equal causes count together.
"$HERE/reasons.sh" "$to"/run/*/one.tsv > "$to/reasons.tsv"
awk -F'\t' '{m++; f += $2; w += $3; if ($2 == $3 && $4 == 0) v++; if ($4 ~ /^[0-9]+$/ && $4 > 1) x++} END {printf "modules %d of %d, files %d of %d, %d ended badly\n", v, m, w, f, x}' "$to/modules.tsv" > "$to/state"
