#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [folder]: files of apps/ import the module Lib of the same build. Each one is
# compiled by us against the module image of Lib, linked with stock's object of Lib and with ours, and has to print what
# it prints when stock compiles all of it. `known` names the files that we still refuse. The folder keeps what stock made.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd) || exit 1
[ $# -ge 3 ] || { sed -n 2,4p "$0"; exit 2; }
full() { case $1 in /*) echo "$1";; *) echo "$PWD/$1";; esac; }
compiler=$(full "$1") table=$(full "$2") image=$(full "$3")
if [ $# -ge 4 ]; then work=$4; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
cd "$work" || exit 1
work=$PWD sdk=$(xcrun --sdk macosx --show-sdk-path)
lib=$work/stock/$(md5 -q "$here/Lib.swift")
rm -rf mine; mkdir -p mine "$lib"
ours() {     # <source> <object> <module> <report> [option...]
    printf '%s\t%s\n' "$1" "$2" > "$4.tsv"
    local report=$4 module=$3; shift 4
    perl -e 'alarm 60; exec @ARGV' "$compiler" --batch "$report.tsv" --target macos --minos 26.0 --sdk 27.3 -sdk "$sdk" -swift-version 6 -package-name pack \
        --sdk-table "$table" --sdk-image "$image" --one=only --one-open=all --module-name "$module" -parse-as-library \
        --one-report="$report" "$@" > "$report.log" 2>&1 < /dev/null
}
stock() { xcrun swiftc -target arm64-apple-macosx26.0 -swift-version 6 -package-name pack -sdk "$sdk" "$@"; }
run() { perl -e 'alarm 20; exec @ARGV' "$1" > "$2" 2>&1; }
[ -s "$lib/Lib.o" ] || (cd "$lib" && stock -module-name Lib -parse-as-library -emit-module -emit-object "$here/Lib.swift" -o Lib.o) || exit 1
ours "$here/Lib.swift" "$work/mine/Lib.o" Lib "$work/mine/Lib.txt" --emit-module-image "$work/mine/Lib.rmi"
[ -s mine/Lib.o ] || { echo "REFUSED Lib"; cat mine/Lib.txt; exit 1; }
one() {
    local name=$1 mine=$work/mine/$1 kept object
    kept=$lib/$name-$(md5 -q "$here/apps/$name.swift")
    mkdir -p "$mine" "$kept"
    { echo 'import Lib'; cat "$here/apps/$name.swift"; } > "$mine/$name.swift"
    if [ ! -s "$kept/out" ]; then
        cp "$mine/$name.swift" "$kept"; echo 'run()' > "$kept/main.swift"
        (cd "$kept" && stock -module-name App -I "$lib" -c "$name.swift" main.swift && stock "$lib/Lib.o" "$name.o" main.o -o program) > "$kept/log" 2>&1 ||
            { echo "STOCK REFUSES $name"; return; }
        run "$kept/program" "$kept/out" || { echo "STOCK FAILS $name"; rm "$kept/out"; return; }
    fi
    ours "$mine/$name.swift" "$mine/$name.o" App "$mine/report" --module-image "$work/mine/Lib.rmi"
    [ -s "$mine/$name.o" ] || { echo "REFUSED $name"; return; }
    for object in "$lib/Lib.o" "$work/mine/Lib.o"; do
        stock "$object" "$mine/$name.o" "$kept/main.o" -o "$mine/program" > "$mine/log" 2>&1 || { echo "DOES NOT LINK $name"; return; }
        run "$mine/program" "$mine/out"
        cmp -s "$mine/out" "$kept/out" || { echo "WRONG $name"; return; }
    done
    echo "ok $name"
}
export -f ours stock run one; export here work lib compiler table image sdk
(cd "$here/apps" && ls ./*.swift) | sed 's|^\./||; s|\.swift$||' | xargs -P 6 -I{} bash -c 'one {}' | sort > found
echo "siblings: $(grep -c '^ok' found) of $(wc -l < found | tr -d ' ') files are right"
diff "$here/known" <(grep -v '^ok' found)
