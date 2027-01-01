#!/bin/sh
# Builds and runs the tests of this package: run.sh <tree> [--accept] [case ...]. A tree has compiler/ and one/.
# --accept writes the trees as the expected ones: look at them.
set -e
tree=$1; shift
accept=; if [ "$1" = --accept ]; then accept=1; shift; fi
here=$(cd "$(dirname "$0")" && pwd)
cd "$here"
flags="-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -fsanitize=address,undefined"
sources=
# Declarations, types, checker answers and trees; nothing that reads C headers, nothing that reads or writes images,
# and no stage behind the tree.
one=$tree/one front=$tree/compiler
for s in main.c "$one"/one.c "$one"/rq*.c "$one"/*_stubs.c "$one"/ty_*.c "$one"/dcl_*.c "$one"/tt_*.c \
         "$one"/tq_script.c "$one"/cast_*.c "$one"/tb_*.c "$front"/arena.c "$front"/ast.c "$front"/lexer.c "$front"/text_*.c "$front"/number_literal.c "$front"/parser.c \
         "$front"/desugar*.c; do
    case $s in *image*|*dcl_headers*) continue;; esac
    if [ -f "$s" ]; then sources="$sources $s"; fi
done
mkdir -p .out
pids=
for s in $sources; do
    o=.out/$(basename "$s" .c).o
    if [ "$o" -nt "$s" ] && [ -z "$(find "$tree"/one -name "*.h" -newer "$o" | head -1)" ]; then continue; fi
    xcrun clang $flags -D_DARWIN_C_SOURCE -I"$tree/one" -I"$tree/compiler" -I"$tree/sdk" -c "$s" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p"; done
xcrun clang -fsanitize=address,undefined .out/*.o -o .out/P12
if [ $# = 0 ]; then set -- $(ls cases/*.swift | sed 's/\.swift$//;s/^cases.//'); fi
bad=0
for c in "$@"; do
    .out/P12 prelude.swift "cases/$c" > ".out/$c.tt" 2> ".out/$c.err" ||
        { bad=$((bad + 1)); tail -1 ".out/$c.tt"; head -12 ".out/$c.err"; }
    if [ $accept ]; then cp ".out/$c.tt" "cases/$c.tt"; fi
    if cmp -s ".out/$c.tt" "cases/$c.tt"; then echo "ok $c"; else echo "DIFFERENT $c"; bad=$((bad + 1)); fi
done
[ $bad = 0 ]
