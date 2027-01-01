#!/bin/bash
# run_runtime.sh [programs]: what the Objective-C runtime reports for our records and for those of the stock compiler.
# Needs the objects of run.sh in $OUT/records. The methods of our objects have no code yet, so each gets a "ret".
# Both objects are marked as built for macOS first, to run without a simulator device.
cd "$(dirname "$0")" || exit 1
out=${OUT:-/tmp/p35}; dir=$out/runtime; rm -rf "$dir"; mkdir -p "$dir"
target=arm64-apple-macos26.0; bad=0; cflags="-std=c11 -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes"
clang -x objective-c $cflags -target $target -c tools/runtime_list.c -o "$dir/list.o" && clang $cflags -o "$dir/for_mac" tools/for_mac.c || exit 1
# There is no UIKit for macOS.
[ $# -gt 0 ] || set -- $(grep -L "import UIKit" programs/*.swift)
link() { swiftc -target $target "$dir/list.o" "$@" -framework Foundation -lswiftCore; }
for p in "$@"; do
    n=$(basename "$p" .swift)
    "$dir/for_mac" "$out/records/$n.o" "$dir/$n.o" && "$dir/for_mac" "$out/records/$n.stock.o" "$dir/$n.stock.o" || { bad=1; continue; }
    { echo ".subsections_via_symbols"; nm -u "$dir/$n.o" | awk '/^_\$s/ && /Wvd$/ {print ".data\n.globl " $1 "\n.p2align 3\n" $1 ": .quad 0"; next}
        /^_\$s/ {print ".text\n.globl " $1 "\n.p2align 2\n" $1 ": ret"}'; } > "$dir/$n.s"
    clang -target $target -c "$dir/$n.s" -o "$dir/$n.code.o" || { bad=1; continue; }
    link "$dir/$n.o" "$dir/$n.code.o" -o "$dir/$n" 2>"$dir/$n.err" && link "$dir/$n.stock.o" -o "$dir/$n.stock" 2>"$dir/$n.err" ||
        { echo "$n: does not link"; head -${LINES_MAX:-8} "$dir/$n.err"; bad=1; continue; }
    for k in "$n" "$n.stock"; do
        perl -e 'alarm 20; exec @ARGV' "$dir/$k" > "$dir/$k.txt" 2>"$dir/$k.err" || { echo "$k: exit $?"; head -4 "$dir/$k.err"; bad=1; }
    done
    if [ ! -s "$dir/$n.txt" ]; then echo "$n: nothing listed"; bad=1
    elif diff "$dir/$n.stock.txt" "$dir/$n.txt" > "$dir/$n.diff"; then echo "$n: the runtime says the same ($(grep -c . "$dir/$n.txt") lines)"
    else echo "$n: $(grep -c '^[<>]' "$dir/$n.diff") lines differ"; head -${LINES_MAX:-12} "$dir/$n.diff"; bad=1; fi
done
exit $bad
