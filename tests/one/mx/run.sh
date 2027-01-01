#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [work folder]: use.swift with the macros of Demo.swift, which are built with the
# stock compiler's own SwiftSyntax. The program has to print what stock's prints, and to have the same symbols, whichever
# option names the plugin, in modes 6 and 5; what a plugin reports has to be shown; a wrong use has to be an error at its line.
set -uo pipefail
[ $# -ge 3 ] || { sed -n 2,4p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd) || exit 1
compiler=$1 table=$2 image=$3
if [ $# -ge 4 ]; then work=$4; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
cd "$work" && work=$PWD || exit 1
tools=$(dirname "$(dirname "$(xcrun -f swiftc)")") sdk=$(xcrun --sdk macosx --show-sdk-path) target=arm64-apple-macosx15.0
server=$tools/bin/swift-plugin-server host=$tools/lib/swift/host
mkdir -p lib
[ lib/libDemo.dylib -nt "$here/Demo.swift" ] || xcrun swiftc -emit-library -o lib/libDemo.dylib -module-name Demo -parse-as-library \
    -sdk "$sdk" -target $target -I "$host" -L "$host" -lSwiftSyntax -lSwiftSyntaxMacros -lSwiftSyntaxBuilder -lSwiftDiagnostics \
    -Xlinker -rpath -Xlinker "$host" "$here/Demo.swift" || exit 1
cc -std=c11 -target $target -isysroot "$sdk" -c -o relay.o "$here/relay.c" || exit 1
xcrun swiftc -o relay -module-name Demo -parse-as-library -sdk "$sdk" -target $target -I "$host" -L "$host" \
    -lSwiftSyntax -lSwiftSyntaxMacros -lSwiftSyntaxBuilder -lSwiftDiagnostics -lSwiftParser -lSwiftSyntaxMacroExpansion \
    -Xlinker -rpath -Xlinker "$host" "$here/Demo.swift" "$here/Plugin.swift" relay.o || exit 1
bad=0
fail() { bad=$((bad + 1)); echo "FAIL $*"; }
cp "$here/use.swift" .
# Keep the recorded replay input intact. These two uses must select different implementations in either order.
cat >>use.swift <<'SWIFT'

@attached(body) macro Pick(body: Int) = #externalMacro(module: "Demo", type: "Bod")
@attached(peer, names: suffixed(Twice)) macro Pick(peer: Int) = #externalMacro(module: "Demo", type: "Peer")
@Pick(body: 1) func first() -> Int { 2 }
@Pick(peer: 1) func second() -> Int { 3 }
print(first(), second(), secondTwice())
SWIFT
for mode in 6 5; do
    xcrun swiftc -c -module-name M -swift-version $mode -sdk "$sdk" -target $target -external-plugin-path "$work/lib#$server" \
        -o stock$mode.o use.swift 2> stock$mode.log && xcrun swiftc -target $target stock$mode.o -o stock$mode || { grep error: stock$mode.log; exit 1; }
    perl -e 'alarm 20; exec @ARGV' ./stock$mode > stock$mode.txt || exit 1
    nm stock$mode.o | awk '{print $NF}' | sort > stock$mode.sym
    printf '%s\t%s\n' "$work/use.swift" "$work/ours.o" > batch.tsv
    for way in "-external-plugin-path $work/lib#$server" "-plugin-path $work/lib" "-load-plugin-library $work/lib/libDemo.dylib" \
               "-load-resolved-plugin $work/lib/libDemo.dylib#$server#Demo" "-load-plugin-executable $work/relay#Demo"; do
        rm -f ours.o ours report
        perl -e 'alarm 100; exec @ARGV' "$compiler" --batch batch.tsv --target macos --minos 15.0 --sdk 27.3 --module-name M \
            -swift-version $mode --sdk-table "$table" --sdk-image "$image" -sdk "$sdk" --one=only --one-open=all \
            --one-report="$work/report" $way > ours.log 2>&1 < /dev/null
        [ -s ours.o ] || { fail "mode $mode, ${way%% *}: refused"; awk -F"\t" "\$2 != \"file\" && \$2 != \"module\"" report | cut -c1-300 | head -4; continue; }
        xcrun swiftc -target $target ours.o -o ours > link.log 2>&1 || { fail "mode $mode, ${way%% *}: does not link"; head -6 link.log; continue; }
        perl -e 'alarm 20; exec @ARGV' ./ours > ours.txt 2> errors.txt < /dev/null || fail "mode $mode, ${way%% *}: exit $?"
        cmp -s ours.txt stock$mode.txt || { fail "mode $mode, ${way%% *}: prints something else"; diff ours.txt stock$mode.txt | head -10; }
        grep -q 'warning: careful' ours.log || fail "mode $mode, ${way%% *}: the plugin's warning is not shown"
        nm ours.o | awk '{print $NF}' | grep -E 'f(MX|M[a-z])' | sort > ours.sym
        grep -E 'f(MX|M[a-z])' stock$mode.sym | cmp -s - ours.sym || { fail "mode $mode, ${way%% *}: other symbols"; diff ours.sym <(grep -E 'f(MX|M[a-z])' stock$mode.sym) | head; }
    done
done
[ $bad = 0 ] && echo "mx: all the same"
exit $((bad != 0))
