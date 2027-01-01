#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [folder]: a file that imports one module names the same libraries as stock's,
# and has the same pointers to libraries that are always loaded. `modules` has the imports.
# `known` has the differences that are left. Not counted: SwiftOnoneSupport, whose symbols we do not use, and frameworks
# that have no library in the SDK.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd) || exit 1
[ $# -ge 3 ] || { sed -n 2,5p "$0"; exit 2; }
compiler=$1 table=$2 image=$3
if [ $# -ge 4 ]; then work=$4; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
cd "$work" || exit 1
sdk=$(xcrun --sdk macosx --show-sdk-path)
rm -rf src mine; mkdir -p src stock mine
while read -r m; do printf 'import %s\npublic func f() {}\n' "$m" > "src/$m.swift"; done < "$here/modules"
stock() {
    [ -s "stock/$1.o" ] || xcrun swiftc -swift-version 6 -module-name M -target arm64-apple-macos15.0 -sdk "$2" -module-cache-path cache \
        -parse-as-library -c "src/$1.swift" -o "stock/$1.o" 2> "stock/$1.err" || echo "STOCK REFUSES $1"
}
export -f stock
xargs -P 4 -I{} bash -c 'stock {} '"$sdk" < "$here/modules"
has_library() { [ -e "$sdk/System/Library/Frameworks/$1.framework/$1.tbd" ] || [ -e "$sdk/System/Library/SubFrameworks/$1.framework/$1.tbd" ]; }
asked() {
    otool -l "$1" | awk '/LC_LINKER_OPTION/ {on=1} on && /^ *string #/ {s=s (s?" ":"") $3} /^Load command/ {if (s) print s; s=""; on=0} END {if (s) print s}' |
        grep -v SwiftOnoneSupport | sort -u | while read -r kind name; do [ "$kind" != -framework ] || has_library "$name" || continue; echo "$kind $name"; done
    nm -m "$1" | awk '/FORCE_LOAD/ {if ($1 ~ /^[0-9a-f]+$/) $1=""; print}' | sort
}
count=0 other=0
: > found
while read -r m; do
    printf '%s\t%s\n' "$PWD/src/$m.swift" "$PWD/mine/$m.o" > batch.tsv
    "$compiler" --batch batch.tsv --target macos --minos 15.0 --sdk 27.3 -sdk "$sdk" --module-name M -swift-version 6 --sdk-table "$table" \
        --sdk-image "$image" --one=only --one-open=all --one-report="$PWD/report" > "mine/$m.log" 2>&1 < /dev/null
    [ -s "mine/$m.o" ] || { echo "NOT WRITTEN $m"; other=$((other + 1)); continue; }
    count=$((count + 1))
    diff <(asked "stock/$m.o") <(asked "mine/$m.o") > d || { other=$((other + 1)); grep '^[<>]' d | sed "s|^|$m |" >> found; }
done < "$here/modules"
echo "links: $count objects, $other other than stock's"
diff "$here/known" found
