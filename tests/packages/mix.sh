#!/bin/bash
# mix.sh <out> <package>     every file that our compiler wrote in the survey takes the place of stock's object in the package's own test bundle.
# The bundle is linked again and its tests run. The same tests have to pass as with stock's objects alone (which is tried first, by the same way).
# When they do not, the modules are tried one by one, and in a bad module the files one by one. Called by whole.sh.
# Writes <out>/mix/<package>: state, faults.tsv (module, number of the file in it, what happened). A file is named by its number only.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/results.sh"
. "$HERE/objects.sh"
OUT=$1 NAME=$2; from=$OUT/stock/$NAME; sur=$OUT/survey/$NAME; to=$OUT/mix/$NAME; TOOLS=$(dirname "$(xcrun --find swiftc)")
P=$(xcrun --sdk macosx --show-sdk-platform-path)/Developer; HELPER=$TOOLS/../libexec/swift/pm/swiftpm-testing-helper; LIMIT=${TEST_LIMIT:-240}
rm -rf "$to"; mkdir -p "$to"; : > "$to/faults.tsv"
link=
for d in "$from"/cmd/*/; do
  tr '\0' '\n' < "$d/args" | grep -qx -- -bundle || continue
  if [ -n "$link" ] || [ ! -f "$d/Objects.LinkFileList" ]; then
    echo "unsupported bundle layout" > "$to/state"; exit
  fi
  link=$d
done
[ -n "$link" ] || { echo "no test bundle" > "$to/state"; exit; }
# module, number, stock's object, ours: only files that ours wrote and that the bundle links
for w in "$sur"/run/*/; do
  [ -s "$w/written" ] || continue
  awk -F'\t' -v m="$(cut -f1 "$w/done")" -v base="$w" '
    NR == FNR {n[$2] = NR; next}
    $2 in n && index($2,base)==1 {print m "\t" n[$2] "\t" substr($2,length(base)+1) "\t" $2}
  ' "$w/batch" "$w/written"
done > "$to/written"
awk -F'\t' -v from="$from" 'NR == FNR {p = $0; gsub(/^"|"$/, "", p); have[p] = 1; next} {for (p in have) if (substr(p, length(p) - length("/" $1 ".build/" $3) + 1) == "/" $1 ".build/" $3) print $1 "\t" $2 "\t" p "\t" $4}' \
  "$link/Objects.LinkFileList" "$to/written" > "$to/swap"
"$HERE/build-arguments.sh" "$to/arguments" || { echo "incomplete adapter" > "$to/state"; exit 1; }
try() { # <name> <swap lines>: links and runs; prints link, crash, or the number of tests with another result
  local b=$to/$1 a=() x exe= t= key val kind= host other=$to/stock; rm -rf "$b"; mkdir -p "$b"
  awk -F'\t' -v swap="$2" 'FILENAME == swap {s[$3] = $4; next} {p = $0; gsub(/^"|"$/, "", p); print (p in s) ? "\"" s[p] "\"" : $0}' "$2" "$link/Objects.LinkFileList" > "$b/list"
  while IFS= read -r -d '' x; do case $x in @*LinkFileList) x=@$b/list;; */Contents/MacOS/*) exe=$x; t=$b/$(basename "$x").xctest; x=$t/Contents/MacOS/$(basename "$x"); mkdir -p "$(dirname "$x")";; esac; a+=("$x"); done < "$link/args"
  [ -n "$exe" ] && [ -n "$t" ] || { echo "unsupported bundle path"; return; }
  ( cd "$(cat "$link/pwd")" && "$to/arguments" "${a[@]}" ) > "$b/expanded" || { echo "unsupported link"; return; }
  a=(); : > "$b/inputs"
  while IFS= read -r -d '' key && IFS= read -r -d '' val; do
    case $key in
      job) kind=$val;;
      object) a+=("$val"); printf '%s\n' "$val" >> "$b/inputs";;
      arg) a+=("$val");;
      -I|-L|-sdk|-module-name|-o) a+=("$key" "$val");;
      *) echo "unsupported link"; return;;
    esac
  done < "$b/expanded"
  [ "$kind" = link ] || { echo "unsupported link"; return; }
  awk -F'\t' 'FILENAME == ARGV[1] {if (old[$3]++ || new[$4]++) bad=1; next}
    $0 in old {bad=1} $0 in new {new[$0]--}
    END {for (f in new) if (new[f]) bad=1; exit bad}' "$2" "$b/inputs" ||
    { echo "incomplete substitution"; return; }
  cp -R "$(dirname "$(dirname "$exe")")/." "$t/Contents/" 2> /dev/null || { echo "incomplete bundle"; return; }
  rm -f "$t/Contents/MacOS/$(basename "$exe")"
  ( cd "$(cat "$link/pwd")" && "$TOOLS/swiftc" "${a[@]}" ) > "$b/link" 2>&1 || { echo "link: $(grep -cE '^ *"' "$b/link") symbols"; return; }
  codesign -s - -f "$t" > /dev/null 2>&1
  # one after the other: two processes of one package may use the same files or ports
  ( cd "$(cat "$link/pwd")"
    SWIFT_TESTING_ENABLED=0 perl -e 'alarm shift; exec @ARGV' "$LIMIT" xcrun xctest "$t" > "$b/xct" 2>&1; echo $? > "$b/xct.code"
    perl -e 'alarm shift; exec @ARGV' "$LIMIT" env DYLD_FRAMEWORK_PATH="$P/Library/Frameworks" DYLD_LIBRARY_PATH="$P/usr/lib" "$HELPER" --test-bundle-path "$t/Contents/MacOS/$(basename "$exe")" "$t/Contents/MacOS/$(basename "$exe")" --testing-library swift-testing > "$b/swt" 2>&1; echo $? > "$b/swt.code" )
  for host in xct swt; do
    results "$b/$host" > "$b/$host.results" || { echo "missing results"; return; }
  done
  LC_ALL=C sort "$b/xct.results" "$b/swt.results" > "$b/results"
  [ "$1" != stock ] || return 0
  for host in xct swt; do
    if ! cmp -s "$b/$host.code" "$other/$host.code" || ! cmp -s "$b/$host.results" "$other/$host.results"; then
      echo "differs: $host missing $(LC_ALL=C comm -23 "$other/$host.results" "$b/$host.results" | wc -l | tr -d ' ') extra $(LC_ALL=C comm -13 "$other/$host.results" "$b/$host.results" | wc -l | tr -d ' ') exit $(cat "$b/$host.code")"
      return
    fi
  done
  echo same
}
: > "$to/none"; try stock "$to/none"
# This helper returns 69 when no tests belong to it. Require its explicit
# empty summary as well as an exact code match in every subsequent run.
stock_helper() {
  case $(read_code "$to/stock/swt.code") in
    0) return 0;;
    69) [ ! -s "$to/stock/swt.results" ] &&
          grep -Eq '^.+ Test run with 0 tests( in 0 suites)? passed after ' "$to/stock/swt";;
    *) return 1;;
  esac
}
results "$from/test.log" > "$to/reference" && [ "$(read_code "$from/test.code")" = 0 ] &&
  [ "$(read_code "$to/stock/xct.code")" = 0 ] && stock_helper &&
  [ "$(compare_results "$to/reference" "$to/stock/results" 0 0)" = same ] ||
  { echo "stock's own tests did not pass this way" > "$to/state"; exit; }
n=$(grep -c ^passed "$to/stock/results"); all=$(wc -l < "$link/Objects.LinkFileList" | tr -d ' '); s=$(wc -l < "$to/swap" | tr -d ' ')
[ "$s" -gt 0 ] || { echo "nothing of ours" > "$to/state"; exit; }
cut -f4 "$to/swap" > "$to/objects"
check_objects "$sur/run" "$to/objects" written || { echo "unverified objects" > "$to/state"; exit; }
r=$(try all "$to/swap"); echo "$r, $s of $all objects ours, $n tests" > "$to/state"; [ "$r" = same ] && exit
for m in $(cut -f1 "$to/swap" | sort -u); do awk -F'\t' -v m="$m" '$1 == m' "$to/swap" > "$to/of.$m"; r=$(try "m.$m" "$to/of.$m"); [ "$r" = same ] && continue
  printf '%s\t-\t%s\n' "$m" "$r" >> "$to/faults.tsv"
  [ -n "${FAST:-}" ] || while IFS=$'\t' read -r a k p o <&4; do printf '%s\t%s\t%s\t%s\n' "$a" "$k" "$p" "$o" > "$to/one"; r=$(try "f.$m.$k" "$to/one"); [ "$r" = same ] || printf '%s\t%s\t%s\n' "$m" "$k" "$r" >> "$to/faults.tsv"
    [ "$r" = same ] && rm -rf "$to/f.$m.$k"; done 4< "$to/of.$m"; done
[ -s "$to/faults.tsv" ] || printf 'all\t-\tonly together\n' >> "$to/faults.tsv"
