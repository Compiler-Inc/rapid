#!/bin/bash
# Usage: compare.sh <one_test> <name> [frontend flags]   Order of hops and calls in <name>.tt against stock raw SIL of
# <name>.swift, and the actors that closures carry, for every function that the trees have. Without a <name>.tt the source
# itself is lowered, by P22/test_whole. Exit status 1: a difference, or something was refused.
# Two spellings of the same thing are made one: the library of the test is not built as part of module Swift, so its names
# are longer, and we take the address of a lazy global in one instruction. What stock's name of a closure says of
# @Sendable and of a global actor follows from more than its type, and nobody sees such a name: it is left out.
here=$(cd "$(dirname "$0")" && pwd); tool=$1; name=$2; shift 2; out=$(mktemp -d) || exit 1
if [ -f "$here/$name.tt" ]; then
    bash "$here/run.sh" "$tool" "$here/$name.tt" > "$out/ours.ir" 2> "$out/ours.err"
else
    # What only the real library says, as in run.sh.
    awk '/^\/\/ module: _StringProcessing/ { print "public protocol TaskExecutor: AnyObject {}"; print "extension MainActor: Actor {}" } { print }' \
        "$here/../prelude.swift" > "$out/library.swift"
    "$(dirname "$tool")/tests/one/P22/test_whole" "$here/$name.swift" ir-raw "$out/library.swift" > "$out/ours.ir" 2> "$out/ours.err"
    grep '^// tree, \|^// lower, \|^// verify, ' "$out/ours.ir" | sed 's,^// ,x: ,' >> "$out/ours.err"
fi
flags=$(sed -n 's,^// flags: ,,p' "$here/$name.swift")
bash "$here/stock.sh" "$here/$name.swift" "$out/stock.sil" $flags "$@"
lines() {
    awk -f "$here/hops.awk" "$1" | sed -E 's/12_Concurrency013UnownedSerialC0V/Sce/g; s/[^ ]*12_Concurrency[^ ]*BecfC/$sSceySceBecfC/g; s/12_Concurrency9MainActorCYc/ScMYc/g; s/12_Concurrency5Actor/ScA/g; s/\$s[a-zA-Z0-9_]*22_checkExpectedExecutor.*/_checkExpectedExecutor/
        s/12_Concurrency9MainActorC6sharedAC/ScM6sharedScM/g; s/global_init_addr/pointer_to_address/g
        /^  apply [^ ]*vau$/d; s/(begin|try_get|get|end)_async_let/child/g; s/swift_asyncLet_[a-z_]*/child/g
        s/(builtin create)Async/\1/; s/\$sSo4exitys5NeverOs5Int32VFTo/exit/; s/(apply .*)5\$main/\14main/; s/^  (try_)?(apply )?(try_)?child/  child/; s/thin_to_thick_function/thin_to_thick/; s/unchecked_inplace_enum_data_addr/parameter/
        s/ScMYc(c|XE)fU/\1fU/g; s/Yb(c|XE)fU/\1fU/g; s/on convert_escape_to_noescape/on partial_apply/g; s/^  apply convert_function( |$)/  apply thin_to_thick\1/; s/ $//' | awk -f "$here/by_name.awk"
}
carried() { awk -f "$here/carried.awk" "$1" | sed -E 's/ScMYc(c|XE)fU/\1fU/g; s/Yb(c|XE)fU/\1fU/g' | sort; }
# `async_Main` may call main() itself instead of `$main`, which does nothing else.
# Stock runs the initializer of a lazy global in a hop of its own; the place of a global (lw_place.c) does not do so yet.
# Stock leaves out the init of a struct that nobody calls.
known='readsTitle|VACycfC'
lines "$out/ours.ir" | grep -Ev "$known" > "$out/ours"; lines "$out/stock.sil" > "$out/all"
awk 'NR == FNR { ours[$1] = 1; next } $1 in ours' "$out/ours" "$out/all" > "$out/stock"
sed 's/^[^ ]* //; s/:[0-9]*:[0-9]*:/ /' "$out/ours.err" | sort | uniq -c
[ -s "$out/ours" ] || { echo "$name FAILED: nothing was lowered"; rm -r "$out"; exit 1; }
refused=$(grep -cE ': (tree|lower|verify), ' "$out/ours.err")
diff "$out/ours" "$out/stock"; status=$?
carried "$out/ours.ir" > "$out/ours.carried"
carried "$out/stock.sil" | awk 'NR == FNR { ours[$1] = 1; next } $1 in ours' "$out/ours" - > "$out/stock.carried"
diff "$out/ours.carried" "$out/stock.carried" || status=1
[ "$refused" = 0 ] || status=1
[ $status = 0 ] && echo "all $(wc -l < "$out/ours" | tr -d ' ') functions of $name agree; not compared: $known" ||
    echo "$name FAILED: $refused refused, the lines above differ"
rm -r "$out"
exit $status
