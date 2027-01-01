#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [mode 6 or 5]: each other file, tests written with the library for tests, compiled by
# the compiler under test and run by stock's main.swift, must report the same as when the stock compiler has made it.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd) || exit 1
[ $# -ge 3 ] || { sed -n 2,3p "$0"; exit 2; }
compiler=$1 table=$2 image=$3 mode=${4:-6}
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; cd "$work" || exit 1; mkdir mine
platform=$(xcrun --sdk macosx --show-sdk-platform-path)/Developer
sdk=$(xcrun --sdk macosx --show-sdk-path)
tools=$(dirname "$(dirname "$(xcrun -f swiftc)")")
flags=(-target arm64-apple-macos26.0 -F "$platform/Library/Frameworks" -plugin-path "$tools/lib/swift/host/plugins/testing")
link=(-target arm64-apple-macos26.0 -F "$platform/Library/Frameworks" -L "$platform/usr/lib")
for p in "$platform/Library/Frameworks" "$platform/usr/lib"; do link+=(-Xlinker -rpath -Xlinker "$p"); done
bad=0
# Names, results and reasons, in any order; not the times and not the signs in front.
run() {
    xcrun swiftc "${link[@]}" "$1" main.o -o "$2" || return 1
    perl -e 'alarm 30; exec @ARGV' "./$2" 2>&1 < /dev/null | sed -E 's/^[^A-Za-z]*//; s/ (after|in) [0-9.]+ seconds//' | grep -v 'Testing Library\|Target Platform' | sort
}
check() {
    local n=$1
    cp "$here/$n.swift" "$here/main.swift" . && rm -f mine/* report
    xcrun swiftc -swift-version "$mode" "${flags[@]}" -module-name M -c "$n.swift" main.swift 2> stock.log || { grep error: stock.log; return 1; }
    printf '%s\t%s\n' "$PWD/$n.swift" "$PWD/mine/$n.o" "$PWD/main.swift" "$PWD/mine/main.o" > batch.tsv
    "$compiler" --batch batch.tsv -module-name M -target arm64-apple-macosx26.0 -sdk "$sdk" -F "$platform/Library/Frameworks" \
        -I "$platform/usr/lib" -swift-version "$mode" --sdk-table "$table" --sdk-image "$image" --one=only --one-open=all --one-report="$PWD/report" > compile.log 2>&1 < /dev/null
    [ -s "mine/$n.o" ] || { echo "$n: REFUSED"; awk -F'\t' '$1 == 0 && $2 != "file" {print $2, $3, $5 ":" $6, $8}' report | cut -c1-220 | sort | uniq -c | head -20; return 1; }
    run "$n.o" stock > expected.txt; run "mine/$n.o" mixed > got.txt
    [ "$(wc -l < expected.txt)" -gt 15 ] || { echo "$n: stock's tests did not run"; cat expected.txt; return 1; }
    if cmp -s expected.txt got.txt; then echo "$n: SAME, $(wc -l < got.txt | tr -d ' ') lines"; else echo "$n: DIFFERENT"; diff expected.txt got.txt | head -20; return 1; fi
}
for n in checks forms places operators; do check "$n" || bad=1; done
exit $bad
