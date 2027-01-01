#!/bin/sh
# Builds and runs the tests of this package: run.sh <tree> [--accept] [case ...]. A tree has compiler/ and one/.
# --accept writes the trees as the expected ones: look at them.
set -e
tree=$1; shift
accept=; if [ "$1" = --accept ]; then accept=1; shift; fi
cd "$(dirname "$0")"
flags="-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -D_DARWIN_C_SOURCE -I$tree/one -I$tree/compiler"
mkdir -p .out
headers=$(find "$tree/one" "$tree/compiler" . -name '*.h' -o -name '*.def')
for s in *.c "$tree"/one/*.c "$tree"/compiler/arena.c "$tree"/compiler/ast.c "$tree"/compiler/lexer.c "$tree"/compiler/text_*.c \
         "$tree"/compiler/parser.c "$tree"/compiler/desugar*.c; do
    o=.out/$(basename "$s" .c).o
    fresh=; if [ "$o" -nt "$s" ]; then fresh=1; for h in $headers; do if [ "$h" -nt "$o" ]; then fresh=; fi; done; fi
    if [ ! $fresh ]; then echo "$s $o"; fi
done | xargs -P 6 -L 1 sh -c 'xcrun clang '"$flags"' -c "$0" -o "$1"'
xcrun clang -fsanitize=address,undefined .out/*.o -o .out/P13
if [ $# = 0 ]; then set -- $(ls cases/*.swift | sed 's/\.swift$//;s/^cases.//'); fi
bad=0
for c in "$@"; do
    .out/P13 prelude.swift "cases/$c" > ".out/$c.tt" 2> ".out/$c.err" || { bad=$((bad + 1)); head -20 ".out/$c.err"; tail -3 ".out/$c.tt"; }
    if [ $accept ]; then cp ".out/$c.tt" "cases/$c.tt"; fi
    if cmp -s ".out/$c.tt" "cases/$c.tt"; then echo "ok $c"; else echo "DIFFERENT $c"; bad=$((bad + 1)); fi
done
[ $bad = 0 ]
