#!/bin/bash
# Usage: run.sh <folder of one/> <compiler/> <sdk/> [test|edge|speed|huge ...]   Tests the IR with the stand-ins of
# world.c for declarations and lowering: `test` and `edge` with the sanitizers, `speed` and `huge` for the time. All four
# if none is named. The folder needs the types (ty_*.c), one.c, rq.c and the stubs.
set -u
here=$(cd "$(dirname "$0")" && pwd); one=$1; compiler=$2; sdk=$3; shift 3
[ $# = 0 ] && set -- test edge speed huge
out=$(mktemp -d) || exit 1
trap 'rm -rf "$out"' EXIT
sources="$one/ir_build.c $one/ir_edit.c $one/ir_module.c $one/ir_ops.c $one/ir_parse.c $one/ir_print.c $one/ir_ref.c
         $one/ir_sig.c $(ls "$one"/ty_*.c) $one/one.c $one/rq.c $one/rq_table.c $(ls "$one"/*_stubs.c)
         $compiler/arena.c $compiler/lexer.c $compiler/text_*.c $compiler/number_literal.c $compiler/parser.c $compiler/ast.c"
build() {                                       # <program> <flags>
    local program=$1; shift
    # shellcheck disable=SC2086
    clang -std=c11 -g "$@" -I"$one" -I"$compiler" -I"$sdk" "$here/$program.c" "$here/world.c" $sources \
        -o "$out/$program" 2> "$out/build.txt" ||
        { grep -E 'error|Undefined|"_' "$out/build.txt" | head -20; exit 1; }
}
bad=0
for what in "$@"; do
    case $what in
    test)  build ir_test -fsanitize=address,undefined; "$out/ir_test" "$here/ops.ir" || bad=1;;
    edge)  build edge_test -O1 -fsanitize=address,undefined; "$out/edge_test" "$here/ops.ir" || bad=1;;
    speed) build ir_test -O2; "$out/ir_test" "$here/ops.ir" 1000000 || bad=1;;
    huge)  build edge_test -O2; "$out/edge_test" "$here/ops.ir" 200000 || bad=1;;
    *)     echo "run.sh: $what?" >&2; exit 2;;
    esac
done
exit $bad
