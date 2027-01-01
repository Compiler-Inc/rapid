#!/bin/bash
# run.sh values|running [programs..]    in a source tree whose compiler is built: compiles programs with -g by the stock
# compiler and by ours and compares what a debugger is told. No debugger is used.
#   values    the objects: which function has which variables of which type (tests/debug_vars.c). Also that dwarfdump finds
#             no fault, that -g changes no code, that -gline-tables-only has no variables, and that the program prints the same.
#   running   the programs call sync() and tests/debug_probe.c reads every visible variable out of the running program.
# Results are in $DEBUG_OUT; what the stock compiler makes of a program is kept there by its text.
set -u
WHAT=${1:?values or running}; shift
export T=$PWD H=$PWD/tests/debug WHAT O=${DEBUG_OUT:-${RAPID_DEBUG_OUT:-$HOME/.cache/rapid/debug-out/$(basename "$PWD")}}; mkdir -p "$O/stock" "$O/$WHAT"
v=$(sed -n 's/^#define SDK_IMG_VERSION \([0-9]*\)u.*/\1/p' sdk/sdk_image_format.h)
export SDK=$(xcrun --sdk macosx --show-sdk-path) IMAGE=${SDK_IMAGE:-${RAPID_SDK_IMAGE:-$HOME/.cache/rapid/sdk-macos-format$v.img}} TABLE=${SDK_TABLE:-${RAPID_SDK_TABLE:-$T/sdk/ios_sim_swift_sdk_full.bin}}
[ -f "$IMAGE" ] || { echo "no SDK image $IMAGE"; exit 2; }
clang -std=c11 -O1 -Itests -o "$O/debug_vars" tests/debug_vars.c || exit 2
limit() { local s=$1; shift; perl -e 'alarm shift; exec @ARGV' "$s" "$@"; }
ours() { # name, kind, options..
  local n=$1 k=$2; shift 2; rm -f "$O/$WHAT/$n.$k.o"; printf '%s\t%s\n' "$H/$WHAT/$n.swift" "$O/$WHAT/$n.$k.o" > "$O/$WHAT/$n.$k.tsv"
  limit 100 "$T/compiler/rapidc_v6" --batch "$O/$WHAT/$n.$k.tsv" --target macos --minos 26.0 --sdk 27.3 --module-name App --sdk-table "$TABLE" \
    --sdk-image "$IMAGE" -swift-version 5 "$@" -sdk "$SDK" --one=only -parse-as-library --one-open=all > "$O/$WHAT/$n.$k.log" 2>&1; }
stock() { # source, object
  local key; key=$(cat "$1" <(xcrun swiftc --version 2>/dev/null) | shasum | cut -c1-16); local kept=$O/stock/$key.o
  [ -f "$kept" ] || { limit 200 xcrun swiftc -g -Onone -c -parse-as-library -module-name App -swift-version 5 -target arm64-apple-macos26.0 "$1" -o "$kept.$$" > "$2.log" 2>&1 && mv "$kept.$$" "$kept"; }
  [ -f "$kept" ] && cp "$kept" "$2"; }
run() { limit 30 "$1" > "$1.out" 2> "$1.err"; echo "exit $?" >> "$1.out"; }
code() { otool -s __TEXT __text "$1" | tail -n +2 | shasum; }
dump() { "$O/debug_vars" dump "$1" 2> "$1.err" | xcrun swift-demangle -simplified > "$1.txt"; }
values() {
  local n=$1 b=$O/$WHAT/$1 r; r="$n"
  stock "$H/$WHAT/$n.swift" "$b.stock.o" || { echo "$n BAD the stock compiler refuses it" > "$b.sum"; return; }
  ours "$n" plain; ours "$n" g -g; ours "$n" lines -gline-tables-only
  [ -f "$b.g.o" ] || { [ -f "$b.plain.o" ] && r="$r BAD refused only with -g" || r="$r refused"; echo "$r: $(grep -m1 -v '^$' "$b.g.log" | cut -c1-200)" > "$b.sum"; return; }
  xcrun dwarfdump --verify "$b.g.o" > "$b.verify" 2>&1 || r="$r BAD verify"
  [ "$(code "$b.g.o")" = "$(code "$b.plain.o")" ] || r="$r BAD other code with -g"
  dump "$b.stock.o"; dump "$b.g.o"; dump "$b.lines.o"
  [ -s "$b.lines.o.txt" ] && r="$r BAD variables with -gline-tables-only"
  "$O/debug_vars" compare "$b.stock.o.txt" "$b.g.o.txt" > "$b.cmp"; r="$r $(tail -1 "$b.cmp")"
  xcrun swiftc "$b.g.o" -o "$b.gx" > "$b.link" 2>&1 && xcrun swiftc "$b.stock.o" -o "$b.sx" >> "$b.link" 2>&1 || r="$r BAD link"
  run "$b.gx"; run "$b.sx"; cmp -s "$b.gx.out" "$b.sx.out" || r="$r BAD prints something else"
  echo "$r" > "$b.sum"; }
running() {
  local n=$1 b=$O/$WHAT/$1 k; stock "$H/$WHAT/$n.swift" "$b.stock.o"; ours "$n" ours -g
  for k in stock ours; do rm -f "$b.$k.err"
    [ -f "$b.$k.o" ] || { echo "$n BAD $k writes nothing: $(grep -m1 -v '^$' "$b.$k.log" | cut -c1-200)" > "$b.sum"; return; }
    xcrun swiftc -target arm64-apple-macos26.0 "$b.$k.o" "$O/probe.o" "$O/describe.o" -o "$b.$k" > "$b.$k.link" 2>&1 && xcrun dsymutil "$b.$k" -o "$b.$k.dSYM" >> "$b.$k.link" 2>&1
    DEBUG_PROBE_INFO=$b.$k.dSYM/Contents/Resources/DWARF/$n.$k run "$b.$k"; done
  cmp -s "$b.stock.out" "$b.ours.out" || { echo "$n BAD prints something else" > "$b.sum"; return; }
  awk -f "$H/values.awk" "$b.stock.err" "$b.ours.err" > "$b.cmp"; echo "$n $(tail -1 "$b.cmp")" > "$b.sum"; }
export -f limit ours stock run code dump values running
if [ "$WHAT" = running ]; then
  clang -std=c11 -O0 -Itests -Dprobe=sync -c tests/debug_probe.c -o "$O/probe.o" && xcrun swiftc -parse-as-library -module-name Describe -target arm64-apple-macos26.0 -c "$H/support/describe.swift" -o "$O/describe.o" || exit 2
fi
names=("$@"); [ ${#names[@]} -gt 0 ] || for f in "$H/$WHAT"/*.swift; do names+=("$(basename "$f" .swift)"); done
for n in "${names[@]}"; do rm -f "$O/$WHAT/$n.sum"; done
printf '%s\n' "${names[@]}" | xargs -P 6 -I{} bash -c "$WHAT {}"
bad=0; for n in "${names[@]}"; do s=$(cat "$O/$WHAT/$n.sum" 2>/dev/null || echo "$n BAD no answer"); [[ $s == *BAD* ]] && bad=$((bad + 1)); echo "$s"; done
if [ "$WHAT" = values ]; then for k in MISSING TYPE NOPLACE EXTRA; do for n in "${names[@]}"; do cat "$O/$WHAT/$n.cmp" 2>/dev/null; done | grep "^$k" | sort | uniq -c | sort -rn; done; fi
if [ "$WHAT" = running ]; then for n in "${names[@]}"; do sed "\$d; s/^/$n /" "$O/$WHAT/$n.cmp" 2>/dev/null; done; fi
echo "DEBUG $WHAT programs=${#names[@]} bad=$bad"; [ $bad = 0 ]
