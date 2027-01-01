#!/bin/bash
# run.sh: compiles the functions of cases.m, or of a preprocessed header, on the real way to machine code and compares what
# they do with the interpreter, which test_all compares with the C compiler. In the folder of rapidc, on a Mac that may build:
#     tests/one/P41/real/run.sh [cases.i]
set -euo pipefail
D=$(mktemp -d "${TMPDIR:-/tmp}/p41real.XXXXXX"); trap 'rm -rf "$D"' EXIT
CLANG="xcrun clang -std=gnu11 -fblocks -fobjc-arc -w -target arm64-apple-macosx14.0"
MAC=$(xcrun --sdk macosx --show-sdk-path)
P=build/obj/tests/one/P41
if [ $# = 0 ]; then $CLANG -x objective-c -E tests/one/P41/cases.m -o "$D/cases.h"; else cp "$1" "$D/cases.h"; fi
make -j4 $P/test_all build/obj/one_test > /dev/null
objects=$(make -pn build/obj/one_test 2> /dev/null | sed -n 's/^build\/obj\/one_test: //p' | tr ' ' '\n' | grep '\.o$' | grep -v one_test.o)
xcrun clang -std=c11 -Icompiler -Isdk -Iswiftui -Ione tests/one/P41/real/object.c $objects -o "$D/object"
"$D/object" "$D/cases.h" "$D/ours.o" "$MAC" > "$D/report"
grep '^+' "$D/report" | cut -c3- > "$D/names"
if grep "^bad_" "$D/names"; then echo "these have to be refused, but were compiled"; missed=1; fi
$P/test_all gen "$D/cases.h" "$D/wrap.inc" > /dev/null
# Only the wrappers of what was compiled, and in them our function instead of the one in the header.
awk 'NR == FNR { ours[$1] = 1; next }
     FNR == 1 { file++ }
     file == 1 { if (match($0, /^\{"[^"]*", p41_[0-9]+\}/)) { split($0, part, "\""); n = part[3]; gsub(/[^0-9]*p41_|\}.*/, "", n); if (part[2] in ours) keep[n] = 1 } next }
     /^static void p41_/ { n = $3; sub(/p41_/, "", n); sub(/\(.*/, "", n); inside = 1 }
     inside { if (n in keep) print; if (/;\}$/) inside = 0; next }
     /^\{"/ { split($0, part, "\""); if (part[2] in ours) print; next }
     { print }' "$D/names" "$D/wrap.inc" "$D/wrap.inc" > "$D/ours.inc"
{ cat "$D/cases.h"; echo '#define P41_CALL(f) ours_##f'
  while read -r f; do echo "extern __typeof__($f) ours_$f __asm__(\"_$f\");"; done < "$D/names"; cat "$D/ours.inc"; } > "$D/ours.m"
$CLANG -x objective-c -dynamiclib -Wl,-undefined,dynamic_lookup "$D/ours.m" -x none "$D/ours.o" -lobjc -o "$D/ours.dylib"
[ -z "${REASONS:-}" ] || grep -v '^[+-] ' "$D/report"
$P/test_all run "$D/cases.h" "$D/ours.dylib" "${INPUTS:-300}" | grep -v "^not run"
exit ${missed:-0}
