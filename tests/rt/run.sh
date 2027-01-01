#!/bin/sh
# Builds the tests of compiler/rt_*.c with the sanitizers and runs them: sh tests/rt/run.sh, from anywhere.
# They compare layouts, symbol names and type records with what the installed swiftc writes.
cd "$(dirname "$0")/../.." || exit 1
out=$(mktemp -d) || exit 1
trap 'rm -rf "$out"' EXIT
flags="-std=c11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Icompiler -Isdk -Iswiftui"
srcs="compiler/arena.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/parser.c compiler/codegen_abi.c"
printf '%s\n' $srcs compiler/rt_*.c | FLAGS="$flags" OUT="$out" xargs -P 4 -I {} \
    sh -c 'clang $FLAGS -c {} -o "$OUT/$(basename {} .c).o"' || exit 1
status=0
for t in layout mangle records class std; do
    if clang $flags "tests/test_rt_$t.c" "$out"/*.o -o "$out/$t" && "$out/$t"; then :; else
        echo "FAILED test_rt_$t"
        status=1
    fi
done
exit $status
