#!/bin/bash
# make_expected.sh [check]: the types, overloads and errors that the stock compiler gives.
cd "$(dirname "$0")" || exit 1
work=$(mktemp -d) || exit 1
trap 'rm -r "$work"' EXIT

types() { perl -ne 'print "$1 $2\n" if /^  \(var_decl .*?"(\w+)" interface_type="([^"]*)"/' "$1"; }

# The operator's name is the first declaration that the tree of its expression mentions.
operators() {
    perl -ne 'push @w, $1 if /[(=](?:binary|prefix_unary|postfix_unary)_expr .*?location=\S+?:(\d+:\d+)/;
              if (@w && /\(declref_expr .*?decl="([^"]*)"/) { $l = pop @w; ($d = $1) =~ s/\@.*//; print "$l $d\n" }' "$1" |
        sort -t: -k1,1n -k2,2n -u
}

for mode in 6 5; do
    mkdir "$work/$mode"
    for f in numbers own own_plus own_int; do
        swiftc -swift-version $mode -dump-ast $f.swift > "$work/ast" 2> "$work/err" || { cat "$work/err"; exit 1; }
        types "$work/ast" > "$work/$mode/$f.expected"
        operators "$work/ast" > "$work/$mode/$f.operators"
    done
    for f in wrong wrong_own; do
        swiftc -swift-version $mode -typecheck $f.swift 2>&1 |
            perl -ne 'print "$1\n" if /^\S+\.swift:(\d+):\d+: error:/' | sort -nu > "$work/$mode/$f.expected"
    done
done
diff -r "$work/6" "$work/5" || { echo "the language modes differ"; exit 1; }
for f in "$work"/6/*; do
    [ -s "$f" ] || { echo "$(basename "$f") is empty"; exit 1; }
    if [ "$1" = check ]; then diff "$f" "$(basename "$f")" || exit 1; else cp "$f" .; fi
done
echo "$(cat "$work"/6/* | wc -l | tr -d ' ') facts, equal in both language modes"
