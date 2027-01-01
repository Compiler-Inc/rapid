#!/bin/sh
# Writes <name>.expected for every <name>.swift here from the objects of the stock compiler.
#     tests/one/P34/stock.sh <test_records>        from the top of the repository
test=$1; dir=tests/one/P34; tmp=$(mktemp -d) || exit 1
for f in "$dir"/*.swift; do
    n=${f#"$dir"/}; n=${n%.swift}
    [ -f "$dir/$n.refused" ] && continue
    xcrun swiftc -swift-version 6 -parse-as-library -target arm64-apple-macosx15.0 -module-name M -c "$f" -o "$tmp/object" &&
        "$test" show "$tmp/object" > "$dir/$n.expected" || echo "$n: failed"
done
rm -rf "$tmp"
