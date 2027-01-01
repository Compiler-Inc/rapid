#!/bin/sh
# Links what test_emit writes with stock code that calls it and is called by it, and runs that.
# On a build machine, from the top of the repository:
#     sh tests/one/P44/run.sh <test_emit> [folder for the results [only these: builder expansions holders loops owned hard]]
T=tests/one/P44 EMIT=${1:?} O=${2:-build/one-p44} failed=0
[ $# -gt 2 ] && { shift 2; ONLY=$*; } || ONLY="builder expansions holders loops owned hard"
mkdir -p "$O" || exit 1
clang -std=c11 -c $T/run/places.c -o "$O/places.o" || exit 1
one() { # <file.ir> <program> [-D flags and one more source]
    ir=$1 program=$2; shift 2
    "$EMIT" "$O/ours.o" "$ir" || { failed=1; return; }
    for level in -Onone -O; do
        swiftc $level -swift-version 5 -parse-as-library -module-name M "$@" $T/run/shared.swift $T/run/$program.swift \
            "$O/ours.o" "$O/places.o" -o "$O/program" || { failed=1; continue; }
        (ulimit -t 20; MallocScribble=1 "$O/program") || { echo "$ir with $level: failed"; failed=1; }
    done
}
built() { # <file.ir> <number of children> [-D ROW]
    ir=$1 n=$2; shift 2
    list=Text i=1
    while [ $i -lt "$n" ]; do list="$list, Text" i=$((i + 1)); done
    if [ $# -gt 0 ]; then echo "typealias Built = Row<$list>"; else echo "typealias Built = Row<($list)>"; fi > "$O/built.swift"
    echo "let N = $n" >> "$O/built.swift"
    one "$ir" builder "$@" "$O/built.swift"
}
for p in $ONLY; do
    if [ $p != builder ]; then one $T/waiting/$p.ir $p; continue; fi
    built $T/tt/builder_row.ir 2 -D ROW
    for n in 2 3 10; do built $T/waiting/builder$n.ir $n; done
done
exit $failed
