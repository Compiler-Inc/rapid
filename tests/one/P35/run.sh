#!/bin/sh
# Compares our Objective-C records with those of the stock compiler: run.sh <tree> [program...]
# <tree> is a checkout. Same records in any order count as equal.
# programs/waiting: known differences that come from the declaration package. programs/refused: must be refused.
tree=$1; shift
here=$(cd "$(dirname "$0")" && pwd); cd "$here" || exit 1
out=${OUT:-/tmp/p35-$$}; mkdir -p "$out" || exit 1
san=${SAN--fsanitize=address,undefined}
flags="-std=c11 ${FLAGS:--O1 -g} -Wall -Wextra -Werror $san"
flags="$flags -I$tree/one -I$tree/compiler -I$tree/sdk -I$tree/tools"
# The header facts of the test and its one thunk take the place of the real ones.
sources=$(cd "$tree" && printf 'include Makefile\nlist:\n\t@echo $(ONE_SRCS)\n' | make -s -f - list | tr ' ' '\n' | sed "s,^,$tree/,")
for f in records.c image.c layout.c $sources; do
    object="$out/$(basename "$f" .c).o"
    [ "$object" -nt "$f" ] && continue
    extra=
    case $f in */dcl_known.c) extra=-Ddcl_foreign=real_dcl_foreign;; */rq.c) extra=-Drq_objc_thunk=real_rq_objc_thunk;;
              */tl_info.c) extra=-Dtl_info=real_tl_info;; */dcl_image.c) extra=-Ddcl_image_conformance=real_dcl_image_conformance;; esac
    case $f in $tree/one/*|records.c|image.c|layout.c) extra="$extra -Wpedantic -Wmissing-prototypes";; esac
    echo "$flags $extra -c $f -o $object"
done | xargs -P 6 -L 1 xcrun clang || exit 1
xcrun clang $san "$out"/*.o -o "$out/P35" || exit 1
xcrun clang -std=c11 -Wall -Wextra -Werror -Wpedantic tools/objc_list.c -o "$out/objc_list" || exit 1
[ "$1" = build ] && exit 0

# One record in one line, sorted. The stock compiler reaches a class of its own through its full metadata.
flat() {
    sed -E 's/CMf\+24/CN/g; s/(pWvd) = [0-9]+$/\1/' "$1" | awk '/^[a-z_]/ { if (n) print n; n = $0; next } { n = n "\001" $0 } END { print n }' |
        grep -v '^__objc_' | sort -u | tr '\001' '\n'
}
# Section, visibility and name of each symbol of a record: the linker merges the records of two objects by them.
# The stock compiler writes the protocol list of a class twice, the second time with a number behind its name.
symbols() {
    nm -m "$1" | sed -E 's/^[0-9a-f]* *//; s/ \[no dead strip\]//; s/(PROTOCOLS_.*)\.[0-9]+$/\1/' | grep -v undefined | sort -u |
        grep -E ' (_OBJC_METACLASS_|l_OBJC_LABEL_|__OBJC_LABEL|__(DATA|METACLASS_DATA|IVARS|PROTOCOLS?|CATEGORY|(CATEGORY_)?(INSTANCE|CLASS)_(METHODS|PROPERTIES)|PROPERTIES)_)'
}
bad=0; tools=$out; out=$out/records; mkdir -p "$out"
sdk=$(xcrun --sdk iphonesimulator --show-sdk-path)
[ $# -gt 0 ] || set -- programs/*.swift programs/waiting/*.swift
for p in "$@"; do
    n=$(basename "$p" .swift)
    [ "$out/$n.stock.o" -nt "$p" ] || xcrun swiftc -c -parse-as-library -module-name M -target arm64-apple-ios26.0-simulator -sdk "$sdk" \
        "$p" -o "$out/$n.stock.o" 2>"$out/$n.err" || { echo "$n: stock compiler: $(grep error: "$out/$n.err" | head -3)"; bad=1; continue; }
    "$tools/P35" $tree/tests/one/prelude.swift library.swift "$p" "$out/$n.o" 2>"$out/$n.log" || { echo "$n: failed"; head -5 "$out/$n.log"; bad=1; continue; }
    [ -s "$out/$n.log" ] && { echo "$n: refused"; head -${LINES_MAX:-12} "$out/$n.log"; bad=1; }
    "$tools/objc_list" "$out/$n.stock.o" class category protocol > "$out/$n.stock.txt"; "$tools/objc_list" "$out/$n.o" class category protocol > "$out/$n.txt"
    flat "$out/$n.stock.txt" > "$out/$n.a"; flat "$out/$n.txt" > "$out/$n.b"
    symbols "$out/$n.stock.o" >> "$out/$n.a"; symbols "$out/$n.o" >> "$out/$n.b"
    if diff "$out/$n.a" "$out/$n.b" > "$out/$n.diff"; then echo "$n: same ($(grep -c . "$out/$n.a") lines)"
    elif [ "${p%/waiting/*}" != "$p" ]; then echo "$n: $(grep -c "^[<>]" "$out/$n.diff") lines differ, waits for the declaration package"
    else echo "$n: $(grep -c '^[<>]' "$out/$n.diff") lines differ"; head -${LINES_MAX:-30} "$out/$n.diff"; bad=1; fi
done
for p in programs/refused/*.swift; do
    n=$(basename "$p" .swift)
    "$tools/P35" $tree/tests/one/prelude.swift library.swift "$p" "$out/$n.o" 2>"$out/$n.log"
    if grep -q " is not known\| are not known\| has no declaration\|is not marked\| not known in full" "$out/$n.log"; then echo "$n: refused as expected"
    else echo "$n: not refused"; head -3 "$out/$n.log"; bad=1; fi
done
exit $bad
