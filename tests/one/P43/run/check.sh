#!/bin/sh
# check.sh <test_object>, from the top of the tree on a Mac with a booted simulator of iOS 27.
# Makes objects from the thunks in our IR, links them before a stock object that calls them, and runs that on a system
# above the version (the library has the functions) and below it (the version is 99, and the library lacks them). Both have
# to print what the stock compiler's own thunks give.
set -e
here=tests/one/P43/run; out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
swift() { xcrun --sdk iphonesimulator swiftc -target arm64-apple-ios26.0-simulator -swift-version 5 "$@"; }
library() { swift -enable-library-evolution -parse-as-library -module-name Lib -Xlinker -install_name -Xlinker @rpath/libLib.dylib "$@"; }
bad=0
for since in 27.0 99.0; do
    dir=$out/$since; mkdir -p "$dir/module" "$dir/library"
    sed "s/VERSION/$since/" $here/Lib.swift > "$dir/Lib.swift"
    library -emit-module -emit-module-path "$dir/module/Lib.swiftmodule" -emit-library -o "$dir/module/libLib.dylib" "$dir/Lib.swift"
    [ $since = 99.0 ] && flag=OLD || flag=LIBRARY
    library -emit-library -D $flag -o "$dir/library/libLib.dylib" "$dir/Lib.swift"
    "$1" "$dir/ours.o" $since
    swift -I "$dir/module" -module-name Use -emit-object -D OURS -o "$dir/caller.o" $here/main.swift
    swift -I "$dir/module" -module-name Use -emit-object -o "$dir/stock.o" $here/main.swift
    for who in ours stock; do
        [ $who = ours ] && files="$dir/ours.o $dir/caller.o" || files=$dir/stock.o
        swift $files -Xlinker -weak_library -Xlinker "$dir/module/libLib.dylib" -Xlinker -rpath -Xlinker "$dir/library" -o "$dir/$who"
        xcrun simctl spawn booted "$dir/$who" > "$dir/$who.txt" 2>&1 || echo "$who ended with $?" >> "$dir/$who.txt"
    done
    # Our thunk calls the library for the version, the stock one a copy of that function: so one can see which was linked.
    xcrun otool -tV "$dir/ours" | awk '/Twb:$/{p = 1; next} /^_/{p = 0} p && /AtLeast_AEIC/' > "$dir/kept"
    [ ! -s "$dir/kept" ] || echo "iOS $since: the linker kept $(grep -c . "$dir/kept") thunks of the stock compiler"
    [ $since = 99.0 ] && side=copy: || side=library:
    grep -q "$side" "$dir/ours.txt" || { echo "iOS $since: the wrong side was called"; bad=1; }
    if cmp -s "$dir/ours.txt" "$dir/stock.txt"; then echo "iOS $since: like stock, $(grep -c . "$dir/ours.txt") lines"
    else echo "iOS $since: differs from stock"; diff "$dir/ours.txt" "$dir/stock.txt" | head -20; bad=1; fi
done
exit $bad
