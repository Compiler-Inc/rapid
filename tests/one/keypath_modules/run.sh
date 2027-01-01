#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image>: key paths of B.swift to stored properties in classes of another module, which
# the stock compiler has built. The program has to print what it prints when stock compiles B.swift too.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd) || exit 1
[ $# = 3 ] || { sed -n 2,3p "$0"; exit 2; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; cd "$work" || exit 1
target=arm64-apple-macos26.0
xcrun swiftc -swift-version 6 -target $target -parse-as-library -module-name A -emit-module -emit-object "$here/A.swift" -o A.o &&
    xcrun swiftc -swift-version 6 -target $target -module-name M -I . -c "$here/B.swift" "$here/main.swift" || exit 1
mkdir ours; printf '%s\t%s\n' "$here/A.swift" "$PWD/ours/A.o" > a.tsv
flags=(--target macos --minos 26.0 --sdk 27.3 -sdk "$(xcrun --sdk macosx --show-sdk-path)" -swift-version 6 --sdk-table "$2" --sdk-image "$3" --one=only --one-open=all)
"$1" --batch a.tsv --module-name A --emit-module-image "$PWD/A.rmi" --one-report="$PWD/report" "${flags[@]}" > log 2>&1 < /dev/null
[ -s A.rmi ] || { echo "the image of A is not written"; grep -v 'file	ok' report | head -5; tail -3 log; exit 1; }
printf '%s\t%s\n' "$here/B.swift" "$PWD/ours/B.o" "$here/main.swift" "$PWD/ours/main.o" > batch.tsv
"$1" --batch batch.tsv --module-name M --module-image "$PWD/A.rmi" --one-report="$PWD/report" "${flags[@]}" > log 2>&1 < /dev/null
[ -s ours/B.o ] || { echo "B.swift is not written"; grep -v 'file	ok' report | head -5; tail -3 log; exit 1; }
xcrun swiftc -target $target A.o B.o main.o -o stock && xcrun swiftc -target $target A.o ours/B.o main.o -o mixed || exit 1
perl -e 'alarm 20; exec @ARGV' ./stock > expected || exit 1
perl -e 'alarm 20; exec @ARGV' ./mixed > got 2>&1 || echo "ended with $?" >> got
diff expected got && echo "keypath_modules: $(grep -c . got) lines equal"
