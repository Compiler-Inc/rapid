#!/bin/sh
# Compares the trees of run.sh with those of the stock compiler: compare.sh <tree> [case ...], after run.sh.
# <tree> has one/, compiler/ and tools/. Every difference has to stand in differences.txt with its reason, and what
# stands there has to be found. The details are in .out/stock/differences.
tree=$1; shift
cd "$(dirname "$0")" || exit 1
flags="-std=c11 -O1 -D_DARWIN_C_SOURCE -fsanitize=address,undefined -I$tree/one -I$tree/compiler -I$tree/sdk"
objects=".out/one.o .out/rq*.o .out/ty_*.o .out/dcl_*.o .out/tt_*.o .out/cast_*.o .out/tb_*.o .out/*_stubs.o
    .out/arena.o .out/ast.o .out/lexer.o .out/text_*.o .out/number_literal.o .out/parser.o .out/desugar*.o"
for tool in ast_to_tt tt_compare; do
    [ .out/$tool -nt "$tree/tools/$tool.c" ] && continue
    xcrun clang $flags "$tree/tools/$tool.c" $objects -o .out/$tool 2> .out/$tool.log ||
        { head -20 .out/$tool.log; exit 1; }
done
if [ $# = 0 ]; then set -- $(ls cases/*.swift | sed 's/\.swift$//;s/^cases.//' | grep -v -e '^refused$' -e '^builtin$' -e '^waits$' -e '^ticks$'); fi
sdk=$(xcrun --sdk iphonesimulator --show-sdk-path)
out=.out/stock
mkdir -p $out
# What the converter or the printer always writes in another way, so that it does not hide a real difference.
# Ours: text="" of nil, how a conformance is known, `let` of a parameter, and in both the type and actor of main.
ours='s/^main .*\{$/main {/
s/(nil ty="[^"]*"( loc=[0-9:]*)?) text=""/\1/g
s/ abstract"/"/g
s/(\(param @"[^"]*" ty="[^"]*"( loc=[0-9:]*)?) let/\1/g'
# Theirs: the `return` that the stock compiler adds to an init,
ends='/^body / { init = /^body @"[^"]*\.init\(/ }
/^  \(return\)$/ && init { next }
{ print }'
# the detour of a key path over `any Sendable & KeyPath`, `iso=none` and `params={ }` of an autoclosure,
# and all parameters of the init of a string literal instead of the first.
theirs='s/^main .*\{$/main {/
s/\(open ty="[^"]*KeyPath<[^"]*" hole=[0-9]+ opened=[0-9]+ value=\(convert ty="any Swift.Sendable & [^"]*" how=erase confs=\{ "[^"]*" \} (.*)\) body=\(convert ty="[^"]*" how=upcast \(placeholder ty="@opened[^"]*" hole=[0-9]+\)\)\)/\1/
s/ auto iso=none( params=\{ \})?/ auto/g
s/raw="\(Builtin.RawPointer, Builtin.Word, Builtin.Int1\)"/raw="Builtin.RawPointer"/g'
: > $out/differences
: > $out/found
for c in "$@"; do
    library=; if head -1 "cases/$c.swift" | grep -q '^// library'; then library=-parse-as-library; fi
    dump="xcrun --sdk iphonesimulator swiftc -frontend -dump-ast -module-name M -swift-version 6 -sdk $sdk
        -target arm64-apple-ios26.0-simulator $library"
    $dump -dump-ast-format json "cases/$c.swift" > "$out/$c.json" 2> "$out/$c.err"
    $dump "cases/$c.swift" > "$out/$c.txt" 2>> "$out/$c.err"
    if grep -q ' error: ' "$out/$c.err"; then
        echo "$c: the stock compiler refuses it"; grep ' error: ' "$out/$c.err" | head -3; exit 1
    fi
    .out/ast_to_tt --module M --out $out "cases/$c.swift" "$out/$c.json" "$out/$c.txt" 2>> "$out/$c.err" ||
        { echo "$c: not converted"; tail -2 "$out/$c.err"; exit 1; }
    sed -E "$ours" ".out/$c.tt" > "$out/$c.ours"
    awk "$ends" "$out/$c.tt" | sed -E "$theirs" > "$out/$c.stock"
    # The converter does not write places in the source, `direct`, nor `allocating` for the init of a literal.
    .out/tt_compare --ignore end --ignore from --ignore direct --ignore allocating \
        "$out/$c.ours" "$out/$c.stock" > "$out/$c.diff"
    [ $? = 2 ] && { echo "$c: cannot be compared"; exit 1; }
    { echo "== $c"; cat "$out/$c.diff"; } >> $out/differences
    tail -1 "$out/$c.diff" | sed "s/^/$c: /"
    awk -v c="$c" '/^[a-z]/ { what = $0 }
        /^  / && what != "" { print c "\t" what; what = "" }' "$out/$c.diff" >> $out/found
done
listed=$out/listed
grep -v '^#' differences.txt | cut -f1,2 | awk -F'\t' -v only="$*" 'index(" " only " ", " " $1 " ")' | sort > $listed
sort $out/found | diff $listed - > $out/unlisted && { echo "nothing unlisted"; exit 0; }
echo "not as listed (< not found any more, > new):"; grep '^[<>]' $out/unlisted; exit 1
